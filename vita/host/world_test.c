/* A test, only in builds with WORLD_TEST: how long the fixed world takes when code of our own draws it on the second core, while the game's thread updates.
 *
 * The engine shows the renderer a whole level once after loading it (its UsePrecaching), in six directions. Every draw from a buffer that does not change is
 * kept here as a piece: the buffers, the place, a ball around it, and its look (Direct3D's state). Later world_test_draw_all() takes only a camera, picks the
 * pieces that are in view and nearer than the end of the fog, and gives them to the renderer sorted by look.
 *
 * Left out: people, weapons, what the game changes in each frame, and moving textures. What was movable stays where it was at the start. */
#include "shim.h"
#include "shaders.h"
#include "world_test.h"
#include "objects.h"
#ifdef WORLD_TEST
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#ifdef __vita__
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#endif

#define PIECES 14336u                       /* suburbs-3 has 5,765 before walls are cut, 6,781 after, 683 looks and 1,733 places */
#define LOOKS 1280u
#define PLACES 4096u
#define LIT 256u                            /* different sets of lights that shine on objects */
#define LAMPS 4u                            /* in a set, the brightest */
#define HEAD offsetof(d3d_state, light)     /* a look is the state without the lights */
#define FAR_AWAY 60000.0f                   /* a ball larger than this is no piece of a street */
#define INDEX_ROOM (6u << 20)              /* bytes for the indices of walls and streets, which the engine sends anew for every draw */
#define SKY_ROOM 20000.0f                   /* pieces nearer than this to the sky's middle are the sky */
#define BLOCK 2400.0f                      /* walls with one material are cut into blocks of 30 m */
#define NEEDED_MOST 5000u                   /* draws in a frame that shows the whole level */

typedef struct {
    d3d_buffer *stream[D3D_STREAMS], *indices;
    uint32_t primitive, count, first, low, used, base, look, place, run, mark, pass, section, solid;      /* solid: the first pass over these triangles lets nothing through */
} piece;
static struct {
    piece piece[PIECES];
    float ball[4][PIECES], world[PLACES][16];
    uint16_t order[PIECES];
    uint32_t table[65536], look_hash[LOOKS];
    uint8_t look[LOOKS][HEAD];
    uint16_t lit_by[PLACES];                /* 0: no light, else a set and one */
    struct { uint32_t count; d3d_light lamp[LAMPS]; } lit[LIT];
} *all;
static uint32_t pieces, looks, fixed_pieces, places, draws, run_number, left_out[4], ready;
static uint64_t collecting;
static d3d_buffer own_indices;
static uint32_t own_used;
static float last_view[16];
static uint32_t lits;
static uint32_t fog_color;                  /* of the level when the pieces were collected */

/* The camera's own zone has the fog, and names the zone whose room is the sky; that one is seen from its own place, turned like the camera. */
static void leave_out_unseen(uint32_t model);
static int mirrored(const d3d_state *s);
static world_fog fog_of(uint32_t zone)
{
    static uint32_t color, start, end, on, bit;
    if (!color) {
        color = object_variable("ZoneInfo", "DistanceFogColor"); start = object_variable("ZoneInfo", "DistanceFogStart"); end = object_variable("ZoneInfo", "DistanceFogEnd");
        on = object_variable("ZoneInfo", "bDistanceFog"); bit = object_switch("ZoneInfo", "bDistanceFog");
    }
    if (!zone || !(MEM32(zone + on) & bit)) return (world_fog){0, 0, 0};
    return (world_fog){MEM32(zone + color), MEMF(zone + start), MEMF(zone + end)};
}
static void world_camera_of(world_camera *c, uint32_t scene)
{
    static uint32_t region, sky_zone, location, pawn, checked;
    if (!region) {
        region = object_variable("Actor", "Region"); location = object_variable("Actor", "Location"); pawn = object_variable("Controller", "Pawn");
        sky_zone = object_variable("ZoneInfo", "SkyZone");
    }
    if (ready && !checked) { checked = 1;
        leave_out_unseen(MEM32(scene + 0x1BC)); }
    memcpy(c->view, GPTR(scene + 0x10), 64);
    memcpy(c->projection, GPTR(scene + 0x90), 64);
    const uint32_t player = MEM32(MEM32(scene + 4) + 0x30), who = player && MEM32(player + pawn) ? MEM32(player + pawn) : player, zone = who ? MEM32(who + region) : 0;
    const uint32_t sky = zone ? MEM32(zone + sky_zone) : 0;
    c->fog = fog_of(zone);
    c->sky = sky != 0;
    if (!sky) return;
    c->sky_fog = fog_of(sky);
    memcpy(c->sky_view, c->view, 64);
    for (int k = 0; k < 3; ++k) c->sky_at[k] = MEMF(sky + location + 4 * (uint32_t)k);
    for (int k = 0; k < 3; ++k) c->sky_view[12 + k] = -(c->sky_at[0] * c->view[k] + c->sky_at[1] * c->view[4 + k] + c->sky_at[2] * c->view[8 + k]);
}

static void *memory(uint32_t size)
{
#ifdef __vita__
    void *p = NULL;
    const SceUID block = sceKernelAllocMemBlock("world test", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, (size + 0xFFFu) & ~0xFFFu, NULL);
    if (block < 0 || sceKernelGetMemBlockBase(block, &p) < 0) { host_log("WORLD no room for %u KB: %08X\n", (unsigned)(size >> 10), (unsigned)block); return NULL; }
    memset(p, 0, size);
    return p;
#else
    return calloc(1, size);
#endif
}

static uint32_t mix(uint32_t h, const void *data, uint32_t words)
{
    const uint32_t *w = data;
    for (uint32_t i = 0; i < words; ++i) { h = (h ^ w[i]) * 0x9E3779B1u; h ^= h >> 15; }
    return h;
}

/* ---- the textures of the pieces
 * While the engine shows the level it asks the renderer to replace every material by a plain one, as only the vertices matter to it. Here the materials stay, but
 * their textures are not loaded, since those of a whole level do not fit: each gets a stand-in that knows which one it is. The real one is asked for when a piece
 * with it comes into view for the first time, which is when the game loads it too. */
#define GET_TEXTURE 0x98B81910u             /* the renderer's texture for one of the engine */
#define ON_CARD 0x2Cu                       /* in the renderer's texture: Direct3D's */
#define TEXTURES 2048u
static struct { d3d_texture stand_in; uint32_t engine, renderer_texture, wanted; d3d_texture *real; } texture[TEXTURES];
static uint32_t textures, renderer, textures_wanted, textures_got;
static int collecting_materials;
void __real_sub_98B84B40(void);             /* SetPrecacheMode(0: only vertices, 1: all) */
void __wrap_sub_98B84B40(void);
void __real_sub_98B88A40(void);             /* the renderer's texture.(the engine's): loads it */
void __wrap_sub_98B88A40(void);
void __wrap_sub_98B84B40(void)
{
    renderer = g_ecx;
    collecting_materials = !ready && !ARG(0);
    if (collecting_materials) ARG(0) = 1;
    __real_sub_98B84B40();
}
void __wrap_sub_98B88A40(void)
{
    const uint32_t mine = g_ecx, engine = ARG(0);
    if (!collecting_materials) { __real_sub_98B88A40(); return; }
    if (MEM32(mine + ON_CARD) || textures == TEXTURES) {
        if (textures == TEXTURES) __real_sub_98B88A40(); else { g_eax = 0; g_esp += 8; }
        return;
    }
    g_ecx = engine;
    if (!guest_call(MEM32(MEM32(engine) + 0xC), 0, NULL, 1)) { g_ecx = mine; __real_sub_98B88A40(); return; }      /* six sides, or drawn into */
    d3d_texture *t = &texture[textures].stand_in;
    t->o = d3d8_state.texture[0] ? d3d8_state.texture[0]->o : (d3d_object){0};
    t->o.references = t->o.bound = 1u << 20; t->o.kind = 3; t->o.usage = 0;
    t->width = t->height = t->levels = t->faces = 1;
    texture[textures].engine = engine; texture[textures].renderer_texture = mine;
    ++textures;
    MEM32(mine + ON_CARD) = ADDRESS(t);
    g_eax = 0; g_esp += 8;
}
static int stands_in(const d3d_texture *t) { return (const uint8_t *)t >= (const uint8_t *)texture && (const uint8_t *)t < (const uint8_t *)(texture + textures); }
static void textures_taken_back(void)
{
    for (uint32_t i = 0; i < textures; ++i) if (MEM32(texture[i].renderer_texture + ON_CARD) == ADDRESS(&texture[i].stand_in)) MEM32(texture[i].renderer_texture + ON_CARD) = 0;
}
/* Loads what the last picture lacked. For the thread that has the renderer for itself. */
static void textures_load(void)
{
    if (!textures_wanted) return;
    const uint64_t began = host_ticks_us();
    const uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx;       /* a function of the game is about to start, and takes its object from there */
    uint32_t n = 0;
    textures_wanted = 0;
    for (uint32_t i = 0; i < textures; ++i) {
        if (!texture[i].wanted || texture[i].real) continue;
        g_ecx = renderer;
        const uint32_t mine = guest_call(GET_TEXTURE, 1, &texture[i].engine, 1);
        texture[i].real = mine ? GPTR(MEM32(mine + ON_CARD)) : NULL;
        if (!texture[i].real) texture[i].wanted = 0;
        else ++n;
    }
    g_eax = eax; g_ecx = ecx; g_edx = edx;
    textures_got += n;
    if (n) host_log("WORLD %u textures loaded in %u us, %u of %u so far\n", (unsigned)n, (unsigned)(host_ticks_us() - began), (unsigned)textures_got, (unsigned)textures);
}
/* The real textures of a look; 0: some are not there yet. */
static int with_textures(d3d_state *s)
{
    int all_there = 1;
    for (int i = 0; i < D3D_STAGES; ++i) {
        if (!stands_in(s->texture[i])) continue;
        const uint32_t n = (uint32_t)(((const uint8_t *)s->texture[i] - (const uint8_t *)texture) / sizeof *texture);
        s->texture[i] = texture[n].real;
        if (!texture[n].real) { texture[n].wanted = 1; textures_wanted = 1; all_there = 0; }
    }
    return all_there;
}

static void measure_ball(uint32_t n, const d3d_state *s, const d3d_draw *d)
{
    const d3d_element *e = &s->layout.element[VR_POSITION];
    const d3d_buffer *b = s->stream[e->stream].buffer;
    const uint32_t stride = s->stream[e->stream].stride, from = s->base_vertex + d->low;
    uint32_t used = d->used;
    float low[3] = {1e30f, 1e30f, 1e30f}, high[3] = {-1e30f, -1e30f, -1e30f}, r = 0;
    if ((from + used) * stride > b->length) used = b->length / stride - from;
    for (uint32_t i = 0; i < used; ++i) {
        const float *p = (const float *)(const void *)(b->data + (from + i) * stride + e->offset), x = p[0], y = p[1], z = p[2];
        for (int k = 0; k < 3; ++k) {
            const float v = x * s->world[k] + y * s->world[4 + k] + z * s->world[8 + k] + s->world[12 + k];
            if (v < low[k]) low[k] = v;
            if (v > high[k]) high[k] = v;
        }
    }
    for (int k = 0; k < 3; ++k) {
        const float c = (low[k] + high[k]) / 2;
        r += (high[k] - c) * (high[k] - c);
        all->ball[k][n] = c;
    }
    all->ball[3][n] = sqrtf(r);
}

static uint32_t learning;                   /* how many objects are waited for in this frame */
static void learn_draw(const d3d_state *s, const d3d_draw *d);
/* Some of the six directions of the whole-level frame are mirrored, and the engine then turns around which side of a triangle is left out. */
static int mirrored(const d3d_state *s)
{
    const float *v = s->view, *p = s->projection;
    const float turn = v[0] * (v[5] * v[10] - v[6] * v[9]) - v[1] * (v[4] * v[10] - v[6] * v[8]) + v[2] * (v[4] * v[9] - v[5] * v[8]);
    return turn * p[0] * p[5] < 0;
}
/* Takes out of a look what changes nothing, or belongs only to the direction it was collected in. The engine marks the parts of a view that lie behind a portal in the
 * stencil and tests for them; stages after the last one, and matrices that are not used, keep what an earlier draw left there. */
static void tidy(d3d_state *l, int turned)
{
    if (turned && l->render[RS_CULL] > 1) l->render[RS_CULL] ^= 1;
    l->render[RS_STENCIL] = 0;
    memset(&l->render[RS_STENCIL + 1], 0, 7 * sizeof l->render[0]);         /* its operations, comparison, value and masks */
    int last = 0;
    while (last < D3D_STAGES && l->stage[last][TS_COLOROP] != 1) ++last;
    for (int i = 0; i < D3D_STAGES; ++i) {
        if (i >= last) { memset(l->stage[i], 0, sizeof l->stage[i]); l->stage[i][TS_COLOROP] = 1; l->stage[i][TS_ALPHAOP] = 1; l->texture[i] = NULL; }
        if (l->stage[i][TS_TRANSFORM]) continue;
        memset(l->texture_matrix[i], 0, 64);
        for (int k = 0; k < 16; k += 5) l->texture_matrix[i][k] = 1;
    }
    memset(&l->viewport, 0, sizeof l->viewport);
}
/* The lights that are on, the brightest come first from the engine. */
static uint16_t lit_as(const d3d_state *s)
{
    d3d_light lamp[LAMPS];
    uint32_t n = 0, i = 0;
    memset(lamp, 0, sizeof lamp);
    for (uint32_t k = 0; k < D3D_LIGHTS && n < LAMPS; ++k) if (s->light_on[k]) lamp[n++] = s->light[k];
    if (!n) return 0;
    while (i < lits && (all->lit[i].count != n || memcmp(all->lit[i].lamp, lamp, sizeof lamp))) ++i;
    if (i == LIT) return 0;
    if (i == lits) { ++lits; all->lit[i].count = n; memcpy(all->lit[i].lamp, lamp, sizeof lamp); }
    return (uint16_t)(i + 1);
}

void world_test_draw(const d3d_state *s, const d3d_draw *d)
{
    ++draws;
    if (learning) learn_draw(s, d);
    if (ready || !collecting_materials) return;           /* the same frame starts with an ordinary picture, whose walls are parts of the ones that follow */
    const uint64_t began = host_ticks_us();
    if (!all && !(all = memory(sizeof *all))) { ready = 1; return; }
    if (memcmp(last_view, s->view, 64)) {
        memcpy(last_view, s->view, 64); ++run_number;
    }
    if (d->vertices || s->layout.transformed || !d->index || !s->indices || d->index != s->indices->data) { ++left_out[0]; return; }
    if (!s->layout.element[VR_POSITION].present) { ++left_out[1]; return; }
    const int sent = s->indices->o.usage & 0x200 || s->indices->o.pool == 2;       /* the indices are gone after the draw */
    const uint32_t corners = d->primitive == 4 ? 3 * d->count : d->count + 2;
    uint32_t h = 0x1234567u;
    for (int i = 0; i < D3D_STREAMS; ++i) if (s->stream[i].buffer) {
        if (s->stream[i].buffer->o.usage & 0x200 || s->stream[i].buffer->o.pool == 2) { ++left_out[1]; return; }
        h = mix(h, &s->stream[i].buffer, 1);
    }
    const uint16_t *const index = (const uint16_t *)d->index + d->first;
    if (sent && d->index_size != 2) { ++left_out[1]; return; }
    const uint32_t mark = sent ? mix(5, index, corners / 2) : d->first;
    const uint32_t what[6] = {d->primitive, d->count, mark, d->low, s->base_vertex, sent ? 0 : (uint32_t)(uintptr_t)s->indices};
    h = mix(mix(h, what, 6), s->world, 16);
    /* the look: what the shaders, the chip's modes and the textures are made of */
    static uint8_t look[HEAD] __attribute__((aligned(8)));
    d3d_state *l = (d3d_state *)(void *)look;
    memcpy(look, s, HEAD);
    memset(l->view, 0, 64); memset(l->world, 0, 64); memset(l->projection, 0, 64);
    tidy(l, mirrored(s));
    for (int i = 0; i < D3D_STREAMS; ++i) l->stream[i].buffer = NULL;
    l->indices = NULL;
    l->base_vertex = 0;
    const uint32_t lh = mix(77, look, HEAD / 4);
    uint32_t k = 0, at = h & 65535, pass = 0, solid = !l->render[RS_ALPHABLEND];
    while (k < looks && all->look_hash[k] != lh) ++k;
    for (; all->table[at]; at = (at + 1) & 65535) {
        const piece *p = &all->piece[all->table[at] - 1];
        if ((!sent && p->indices != s->indices) || p->count != d->count || p->mark != mark || p->base != s->base_vertex || p->stream[0] != s->stream[0].buffer
            || memcmp(all->world[p->place], s->world, 64)) continue;
        if (p->run != run_number || p->look == k) { ++left_out[2]; return; }        /* seen in another direction, or the same again */
        ++pass; solid = p->solid;
    }
    if (sent && !own_indices.data) {
        own_indices = (d3d_buffer){.o = {.kind = 7, .format = F_INDEX16, .usage = 8, .pool = 1}, .length = INDEX_ROOM};
        if (!gpu_buffer_new(&own_indices)) { host_log("WORLD no room for indices\n"); ready = 1; return; }
    }
    if (pieces == PIECES || places == PLACES || (k == looks && looks == LOOKS) || (sent && own_used + 2 * corners > INDEX_ROOM)) { ++left_out[3]; return; }
    if (k == looks) { memcpy(all->look[k], look, HEAD); all->look_hash[looks++] = lh; }
    piece *p = &all->piece[pieces];
    for (int i = 0; i < D3D_STREAMS; ++i) p->stream[i] = s->stream[i].buffer;
    if (sent) { memcpy(own_indices.data + own_used, index, 2 * corners); }
    p->indices = sent ? &own_indices : s->indices; p->mark = mark; p->primitive = d->primitive; p->count = d->count; p->first = sent ? own_used / 2 : d->first;
    if (sent) own_used += 2 * corners;
    p->low = d->low; p->used = d->used; p->base = s->base_vertex; p->look = k; p->run = run_number; p->pass = pass; p->solid = solid; p->section = pieces;
    uint32_t q = places;
    while (q && memcmp(all->world[q - 1], s->world, 64)) --q;
    if (!q) {
        all->lit_by[places] = s->render[RS_LIGHTING] ? lit_as(s) : 0;
        memcpy(all->world[places++], s->world, 64);
        q = places;
    }
    p->place = q - 1;
    measure_ball(pieces, s, d);
    all->table[at] = ++pieces;
    collecting += host_ticks_us() - began;
}

/* ---- walls
 * The engine keeps all walls with one material and one light map as one section, however far apart they are. */
static const float *corner(const piece *p, uint32_t index)
{
    const d3d_state *l = (const d3d_state *)(const void *)all->look[p->look];
    const d3d_element *e = &l->layout.element[VR_POSITION];
    return (const float *)(const void *)(p->stream[e->stream]->data + (p->base + index) * l->stream[e->stream].stride + e->offset);
}
/* In each direction the engine sends the triangles of a section that it thinks are in view, so most walls arrive several times in different company. Keeps the first of
 * each triangle. A place in the table and what is written there are together 51 bits of a number made from the triangle: for 250,000 triangles a mistake is unlikely. */
static void drop_repeated(void)
{
    enum { ROOM = 1 << 19 };
    uint32_t *const seen = calloc(ROOM, sizeof *seen), before = 0, dropped = 0, kept = 0;
    if (!seen) { host_log("WORLD no room to look for repeated walls\n"); return; }
    uint16_t *const in = (uint16_t *)(void *)own_indices.data;
    for (uint32_t n = 0; n < pieces; ++n) {
        piece *const p = &all->piece[n];
        if (p->indices == &own_indices && p->primitive == 4) {
            uint32_t to = 0;
            for (uint32_t t = 0; t < p->count; ++t) {
                const uint16_t *const c = in + p->first + 3 * t;
                const uint32_t what[8] = {p->look, p->place, p->base, (uint32_t)(uintptr_t)p->stream[0], c[0], c[1], c[2], 0};
                const uint32_t mark = mix(0x9E3779B9u, what, 7) | 1;
                uint32_t at = mix(0x51ED270Bu, what, 7) & (ROOM - 1);
                while (seen[at] && seen[at] != mark) at = (at + 1) & (ROOM - 1);
                ++before;
                if (seen[at]) { ++dropped; continue; }
                if (before - dropped < ROOM / 8 * 7) seen[at] = mark;
                if (to != t) memmove(in + p->first + 3 * to, c, 6);
                ++to;
            }
            p->count = to;
            if (!to) continue;
        }
        if (kept != n) { all->piece[kept] = *p; for (int d = 0; d < 4; ++d) all->ball[d][kept] = all->ball[d][n]; }
        all->piece[kept].section = kept;
        ++kept;
    }
    free(seen);
    host_log("WORLD %u of %u triangles of walls came more than once, %u of %u pieces are left\n", (unsigned)dropped, (unsigned)before, (unsigned)kept, (unsigned)pieces);
    pieces = kept;
}

static void cut_walls(void)
{
    enum { CELLS = 1024 };
    static struct { int32_t x, y; uint32_t count, at; } cell[CELLS];
    const uint32_t before = pieces;
    uint16_t *const in = (uint16_t *)(void *)own_indices.data;
    for (uint32_t n = 0; n < before; ++n) {
        piece *const p = &all->piece[n];
        if (p->indices != &own_indices || p->primitive != 4 || all->ball[3][n] < BLOCK / 2 || p->count < 2) continue;
        const float *const m = all->world[p->place];
        uint32_t cells = 0, at = 0;
        uint16_t *const of = malloc(2 * p->count), *const sorted = malloc(6 * p->count);
        for (uint32_t t = 0; of && sorted && t < p->count && cells < CELLS; ++t) {
            float x = 0, y = 0;
            for (uint32_t k = 0; k < 3; ++k) {
                const float *v = corner(p, in[p->first + 3 * t + k]), a = v[0], b = v[1], c = v[2];
                x += a * m[0] + b * m[4] + c * m[8] + m[12]; y += a * m[1] + b * m[5] + c * m[9] + m[13];
            }
            const int32_t cx = (int32_t)floorf(x / BLOCK), cy = (int32_t)floorf(y / BLOCK);
            uint32_t c = 0;
            while (c < cells && (cell[c].x != cx || cell[c].y != cy)) ++c;
            if (c == cells) { if (cells == CELLS) break; cell[cells].x = cx; cell[cells].y = cy; cell[cells++].count = 0; }
            ++cell[c].count;
            of[t] = (uint16_t)c;
        }
        if (of && sorted && cells > 1 && cells < CELLS && pieces + cells < PIECES) {
            for (uint32_t c = 0; c < cells; ++c) { cell[c].at = at; at += cell[c].count; }
            for (uint32_t t = 0; t < p->count; ++t) memcpy(sorted + 3 * cell[of[t]].at++, in + p->first + 3 * t, 6);
            memcpy(in + p->first, sorted, 6 * p->count);
            const piece whole = *p;
            for (uint32_t c = 0, first = whole.first; c < cells; first += 3 * cell[c++].count) {
                const uint32_t to = c ? pieces++ : n;
                float low[3] = {1e30f, 1e30f, 1e30f}, high[3] = {-1e30f, -1e30f, -1e30f}, q = 0;
                uint32_t least = 65535, most = 0;
                all->piece[to] = whole;
                all->piece[to].first = first; all->piece[to].count = cell[c].count;
                for (uint32_t k = 0; k < 3 * cell[c].count; ++k) {
                    const uint32_t i = in[first + k];
                    const float *v = corner(&whole, i), x = v[0], y = v[1], z = v[2];
                    if (i < least) least = i;
                    if (i > most) most = i;
                    for (int d = 0; d < 3; ++d) {
                        const float w = x * m[d] + y * m[4 + d] + z * m[8 + d] + m[12 + d];
                        if (w < low[d]) low[d] = w;
                        if (w > high[d]) high[d] = w;
                    }
                }
                all->piece[to].low = least; all->piece[to].used = most - least + 1;
                for (int d = 0; d < 3; ++d) { const float half = (high[d] - low[d]) / 2; all->ball[d][to] = low[d] + half; q += half * half; }
                all->ball[3][to] = sqrtf(q);
            }
        }
        free(of); free(sorted);
    }
    host_log("WORLD %u pieces after cutting, %u before\n", (unsigned)pieces, (unsigned)before);
}

/* Some surfaces of a level are never drawn: windows to the sky, and walls that only stop people. The frame that shows the whole level draws them like others.
 * A section's surfaces have the same flags, so some of its triangles are held against the planes of all such surfaces. For the game's thread. */
#define NEVER_DRAWN 0x81u                   /* sky, invisible */
static void leave_out_unseen(uint32_t model)
{
    static float flat[8192][8];
    static uint8_t asked[PIECES], hit[PIECES];
    const uint32_t nodes = MEM32(model + 0x58), count = MEM32(model + 0x5C), surfaces = MEM32(model + 0x98);
    uint32_t n = 0, gone = 0;
    for (uint32_t i = 0; i < count && n < 8192; ++i) {
        const uint32_t node = nodes + i * 0x90;
        if (!(MEM32(surfaces + (MEM32(node + 0x34) << 6) + 4) & NEVER_DRAWN) || !MEM8(node + 0x6E)) continue;
        memcpy(flat[n], GPTR(node), 16);
        memcpy(flat[n++] + 4, GPTR(node + 0x44), 16);
    }
    const uint16_t *const in = (const uint16_t *)(const void *)own_indices.data;
    for (uint32_t k = 0; k < pieces; ++k) {
        const piece *const p = &all->piece[k];
        if (p->indices != &own_indices || p->primitive != 4) continue;
        for (uint32_t t = 0; t < p->count && t < 4 && asked[p->section] < 40; ++t) {
            float c[3][3];
            for (uint32_t i = 0; i < 3; ++i) memcpy(c[i], corner(p, in[p->first + 3 * t + i]), 12);
            const float x = (c[0][0] + c[1][0] + c[2][0]) / 3, y = (c[0][1] + c[1][1] + c[2][1]) / 3, z = (c[0][2] + c[1][2] + c[2][2]) / 3;
            ++asked[p->section];
            for (uint32_t i = 0; i < n; ++i) {
                const float *f = flat[i], a = x - f[4], b = y - f[5], d = z - f[6];
                if (a * a + b * b + d * d > f[7] * f[7]) continue;
                int on = 1;
                for (int q = 0; q < 3; ++q) on &= fabsf(c[q][0] * f[0] + c[q][1] * f[1] + c[q][2] * f[2] - f[3]) < .5f;
                if (on) { ++hit[p->section]; break; }
            }
        }
    }
    for (uint32_t k = 0; k < pieces; ++k) {
        const uint32_t of = all->piece[k].section;
        if (asked[of] && 10 * hit[of] >= 9 * asked[of]) { all->ball[3][k] = 2 * FAR_AWAY; ++gone; }
    }
    host_log("WORLD %u of %u nodes are never drawn, %u pieces left out\n", (unsigned)n, (unsigned)count, (unsigned)gone);
}

/* First what hides, then what lies over the same triangles once more, pass by pass, then what lets something through. */
static uint32_t stage_of(const piece *p)
{
    const uint32_t *x = ((const d3d_state *)(const void *)all->look[p->look])->render;
    return !x[RS_ALPHABLEND] ? 0 : !x[RS_ZWRITE] ? 1 + p->pass : 100;
}
/* As in the game: first the walls with all their passes, then meshes. A poster is a mesh in the very plane of its wall, and a later pass of the wall would cover it. */
static uint32_t rank_of(const piece *p)
{
    const uint32_t stage = stage_of(p), wall = p->indices == &own_indices;
    if (wall && p->solid) return stage ? 1 + (p->pass < 40 ? p->pass : 40) : 0;
    return stage ? 100 + stage : 50;
}
static int by_look(const void *a, const void *b)
{
    const piece *p = &all->piece[*(const uint16_t *)a], *q = &all->piece[*(const uint16_t *)b];
    const uint32_t x = rank_of(p), y = rank_of(q);
    if (x != y) return x < y ? -1 : 1;
    if (p->look != q->look) return p->look < q->look ? -1 : 1;
    if (p->place != q->place) return p->place < q->place ? -1 : 1;
    if (p->stream[0] != q->stream[0]) return p->stream[0] < q->stream[0] ? -1 : 1;
    if (p->indices != q->indices) return p->indices < q->indices ? -1 : 1;
    return p->first < q->first ? -1 : p->first > q->first;
}
/* Puts the pieces and their balls into the order in which they are drawn, so that a view is read from front to back. */
static void lay_out(void)
{
    uint16_t *const order = all->order;             /* order[k]: the piece that belongs to place k */
    for (uint32_t start = 0; start < pieces; ++start) {
        if (order[start] == start) continue;
        const piece kept = all->piece[start];
        const float ball[4] = {all->ball[0][start], all->ball[1][start], all->ball[2][start], all->ball[3][start]};
        uint32_t to = start;
        for (;;) {
            const uint32_t from = order[to];
            order[to] = (uint16_t)to;
            if (from == start) break;
            all->piece[to] = all->piece[from];
            for (int i = 0; i < 4; ++i) all->ball[i][to] = all->ball[i][from];
            to = from;
        }
        all->piece[to] = kept;
        for (int i = 0; i < 4; ++i) all->ball[i][to] = ball[i];
    }
}
/* Two pieces that differ only in where their indices lie, one behind the other. */
static int goes_on(const piece *p, const piece *q)
{
    return p->look == q->look && p->place == q->place && p->base == q->base && p->indices == q->indices && p->primitive == 4 && q->primitive == 4
        && q->first == p->first + 3 * p->count && !memcmp(p->stream, q->stream, sizeof p->stream);
}
/* ---- objects that may move
 * Doors, bottles, pickups, windows: all with a static mesh. In the frame that shows the whole level each is drawn at its place, so its matrix leads to its pieces. They
 * are taken out of the world and become a model, one for each mesh and set of skins. From then on the game's thread writes down in each frame what is near enough: where it
 * is and how it is lit. The lights stay those of the first frame. */
#define THINGS 1536u
#define MODELS 512u
#define MODEL_PIECES 2048u
#define SHOWN 384u
#define UNKNOWN 0xFFFFu
#define LEARNT 8u                           /* objects in one frame */
#define TO_WORLD 0xA4u                      /* AActor's method: LocalToWorld(result) */
#define DRAWN_AS 0x3Fu                      /* its DrawType; 8: a static mesh, 2: a mesh with bones */
#define BASE 0x9Cu
#define PLACE 0xE0u
#define STATIC_MESH 0x150u
#define SIZE 0x15Cu
int object_light(uint32_t object, uint32_t *color);         /* drawn_objects.c */
typedef struct { uint32_t actor, number, mesh, skin, place[6], size[7]; uint16_t model, lit, tries; float reach, world[16]; uint32_t try_at; } thing_kept;
static thing_kept thing[THINGS];
static struct { uint32_t mesh, skin, first, count; float reach; } model[MODELS];
static uint16_t model_piece[MODEL_PIECES];
static struct { uint16_t model, lit; uint32_t ambient, in_view; float reach, world[16]; } shown[SHOWN];
static uint32_t things, models, model_pieces, shown_things, split, things_in_view, thing_draws, things_noted;
static uint64_t things_time;
static uint32_t level_noted;
static uint32_t known[1u << 14];            /* one bit for the number of each object that is in thing[] */
static struct { uint32_t fixed, fixed_bit, hidden, hidden_bit, gone, gone_bit, skins; } of;

static uint32_t skin_of(uint32_t actor)
{
    if (MEM32(actor + of.fixed) & of.fixed_bit) return actor;       /* its light is in vertices of its own */
    const uint32_t list = MEM32(actor + of.skins), count = MEM32(actor + of.skins + 4);
    return count && count < 32 ? mix(9, GPTR(list), count) : 0;
}
static float largest(const float *m)
{
    float most = 0;
    for (int k = 0; k < 3; ++k) { const float q = m[4 * k] * m[4 * k] + m[4 * k + 1] * m[4 * k + 1] + m[4 * k + 2] * m[4 * k + 2]; if (q > most) most = q; }
    return sqrtf(most);
}
static uint32_t model_of(uint32_t mesh, uint32_t skin)
{
    uint32_t m = 0;
    while (m < models && (model[m].mesh != mesh || model[m].skin != skin)) ++m;
    return m < models ? m : UNKNOWN;
}
/* Place, size and mesh; the matrix comes from the game when one of them is new. */
static void thing_look(thing_kept *t)
{
    static float matrix[16];
    const uint32_t a = t->actor, mesh = MEM32(a + STATIC_MESH);
    if (mesh != t->mesh) { t->mesh = mesh; t->skin = skin_of(a); t->model = (uint16_t)model_of(mesh, t->skin); t->place[0] = ~t->place[0]; }
    if (!memcmp(t->place, GPTR(a + PLACE), sizeof t->place) && !memcmp(t->size, GPTR(a + SIZE), sizeof t->size)) return;
    memcpy(t->place, GPTR(a + PLACE), sizeof t->place);
    memcpy(t->size, GPTR(a + SIZE), sizeof t->size);
    g_ecx = a;
    guest_call(MEM32(MEM32(a) + TO_WORLD), 1, (uint32_t[]){ADDRESS(matrix)}, 1);
    memcpy(t->world, matrix, 64);
    t->reach = t->model != UNKNOWN ? model[t->model].reach * largest(matrix) : 0;
}
static void thing_new(uint32_t a, int also_fixed)
{
    if (!a || MEM8(a + DRAWN_AS) != 8 || !MEM32(a + STATIC_MESH) || (!also_fixed && MEM32(a + of.fixed) & of.fixed_bit) || things == THINGS) return;
    const uint32_t number = MEM32(a + 4);
    if (number >= sizeof known * 8 || known[number >> 5] >> (number & 31) & 1) return;
    known[number >> 5] |= 1u << (number & 31);
    thing_kept *t = &thing[things++];
    memset(t, 0, sizeof *t);
    t->actor = a; t->number = number;
    thing_look(t);
}
static void things_note(uint32_t level)
{
    if (!of.fixed) {
        of.fixed = object_variable("Actor", "bStatic"); of.fixed_bit = object_switch("Actor", "bStatic");
        of.hidden = object_variable("Actor", "bHidden"); of.hidden_bit = object_switch("Actor", "bHidden");
        of.gone = object_variable("Actor", "bDeleteMe"); of.gone_bit = object_switch("Actor", "bDeleteMe");
        of.skins = object_variable("Actor", "Skins");
    }
    const uint32_t list = MEM32(level + 0x2C), count = MEM32(level + 0x30);
    for (uint32_t i = 2; i < count; ++i) thing_new(MEM32(list + 4 * i), 0);
    things_noted = 1; level_noted = level;
}
static void things_find_models(void)
{
    const uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx;
    uint32_t found = 0;
    for (uint32_t i = 0; i < things; ++i) {
        thing_kept *t = &thing[i];
        uint32_t q = 0, n = 0;
        while (q < places && memcmp(all->world[q], t->world, 64)) ++q;
        const uint32_t m = models;
        const int fresh = model_of(t->mesh, t->skin) == UNKNOWN && models < MODELS;
        if (q == places) continue;
        ++found;
        t->lit = all->lit_by[q];
        float reach = 0;
        for (uint32_t k = 0; k < pieces; ++k) {
            if (all->piece[k].place != q) continue;
            if (fresh && model_pieces + n < MODEL_PIECES) {
                float d = 0;
                for (int x = 0; x < 3; ++x) d += (all->ball[x][k] - t->world[12 + x]) * (all->ball[x][k] - t->world[12 + x]);
                d = sqrtf(d) + all->ball[3][k];
                if (d > reach && d < FAR_AWAY) reach = d;
                model_piece[model_pieces + n++] = (uint16_t)k;
            }
            all->ball[3][k] = 2 * FAR_AWAY;             /* no longer part of the world */
        }
        if (!fresh || !n) continue;
        model[m].mesh = t->mesh; model[m].skin = t->skin; model[m].first = model_pieces; model[m].count = n; model[m].reach = reach / largest(t->world);
        model_pieces += n; ++models;
    }
    /* what never moves and was too small to be drawn */
    const uint32_t list = MEM32(level_noted + 0x2C), count = MEM32(level_noted + 0x30);
    static uint8_t owned[PLACES];
    uint32_t fixed = 0;
    for (uint32_t i = 2; i < count; ++i) {
        static float matrix[16];
        const uint32_t a = MEM32(list + 4 * i);
        uint32_t q = 0;
        if (!a || !(MEM32(a + of.fixed) & of.fixed_bit) || MEM8(a + DRAWN_AS) != 8 || !MEM32(a + STATIC_MESH) || MEM32(a + of.hidden) & of.hidden_bit) continue;
        g_ecx = a;
        guest_call(MEM32(MEM32(a) + TO_WORLD), 1, (uint32_t[]){ADDRESS(matrix)}, 1);
        while (q < places && memcmp(all->world[q], matrix, 64)) ++q;
        if (q == places) { thing_new(a, 1); ++fixed; }
        else owned[q] = 1;
    }
    /* What is left belongs to no object of the level that has a mesh: weapons and hats of people, who are somewhere else by now. Walls and ground lie at 0. */
    uint32_t nobody = 0;
    for (uint32_t k = 0; k < pieces; ++k) {
        const float *m = all->world[all->piece[k].place];
        if (owned[all->piece[k].place] || all->ball[3][k] > FAR_AWAY || (m[12] == 0 && m[13] == 0 && m[14] == 0)) continue;
        all->ball[3][k] = 2 * FAR_AWAY; ++nobody;
    }
    host_log("WORLD %u pieces belong to no object\n", (unsigned)nobody);
    g_eax = eax; g_ecx = ecx; g_edx = edx;
    for (uint32_t i = 0; i < things; ++i) { thing_kept *t = &thing[i]; t->model = (uint16_t)model_of(t->mesh, t->skin); t->reach = t->model != UNKNOWN ? model[t->model].reach * largest(t->world) : 0; }
    host_log("WORLD %u objects, %u of them found in the picture, %u models with %u pieces, %u sets of lights; %u that never move were not drawn\n", (unsigned)things, (unsigned)found, (unsigned)models, (unsigned)model_pieces, (unsigned)lits, (unsigned)fixed);
}
/* The engine leaves out small things that are far away, also in the frame that shows the whole level, and others come into being later. When one without a model
 * comes into view, the game draws one frame itself, and what it draws with that object's matrix becomes the model. */
static struct { uint32_t thing, count, first; float reach; uint16_t lit; } learnt[LEARNT];
static uint32_t frame_number;
static void learn_draw(const d3d_state *s, const d3d_draw *d)
{
    static uint8_t look[HEAD] __attribute__((aligned(8)));
    uint32_t n = 0, k = 0;
    while (n < learning && memcmp(thing[learnt[n].thing].world, s->world, 64)) ++n;
    if (n == learning || d->vertices || s->layout.transformed || !d->index || !s->indices || d->index != s->indices->data || !s->layout.element[VR_POSITION].present) return;
    if (s->indices->o.usage & 0x200 || s->indices->o.pool == 2 || pieces == PIECES || model_pieces == MODEL_PIECES) return;
    for (int i = 0; i < D3D_STREAMS; ++i) if (s->stream[i].buffer && (s->stream[i].buffer->o.usage & 0x200 || s->stream[i].buffer->o.pool == 2)) return;
    if (learnt[n].count && learnt[n].first + learnt[n].count != model_pieces) return;        /* another one came between; next time */
    d3d_state *l = (d3d_state *)(void *)look;
    memcpy(look, s, HEAD);
    memset(l->view, 0, 64); memset(l->world, 0, 64); memset(l->projection, 0, 64);
    tidy(l, mirrored(s));
    for (int i = 0; i < D3D_STREAMS; ++i) l->stream[i].buffer = NULL;
    l->indices = NULL; l->base_vertex = 0; l->render[RS_AMBIENT] = 0;
    const uint32_t lh = mix(77, look, HEAD / 4);
    while (k < looks && all->look_hash[k] != lh) ++k;
    if (k == looks) {
        if (looks == LOOKS) return;
        memcpy(all->look[k], look, HEAD); all->look_hash[looks++] = lh;
    }
    piece *p = &all->piece[pieces];
    memset(p, 0, sizeof *p);
    for (int i = 0; i < D3D_STREAMS; ++i) p->stream[i] = s->stream[i].buffer;
    p->indices = s->indices; p->primitive = d->primitive; p->count = d->count; p->first = d->first; p->low = d->low; p->used = d->used; p->base = s->base_vertex;
    p->look = k; p->pass = learnt[n].count; p->section = pieces;
    measure_ball(pieces, s, d);
    float far = 0;
    for (int x = 0; x < 3; ++x) far += (all->ball[x][pieces] - s->world[12 + x]) * (all->ball[x][pieces] - s->world[12 + x]);
    far = sqrtf(far) + all->ball[3][pieces];
    if (far > learnt[n].reach) learnt[n].reach = far;
    if (!learnt[n].count++) { learnt[n].first = model_pieces; learnt[n].lit = s->render[RS_LIGHTING] ? lit_as(s) : 0; }
    model_piece[model_pieces++] = (uint16_t)pieces++;
}
int world_test_learning(void) { return learning != 0; }
void world_test_learnt(void)
{
    if (!learning) return;
    uint32_t got = 0;
    for (uint32_t n = 0; n < learning; ++n) {
        thing_kept *t = &thing[learnt[n].thing];
        if (!learnt[n].count) { ++t->tries; t->try_at = frame_number + (30u << (t->tries < 6 ? t->tries : 6)); continue; }
        ++got;
        t->lit = learnt[n].lit;
        if (models == MODELS || model_of(t->mesh, t->skin) != UNKNOWN) continue;
        model[models].mesh = t->mesh; model[models].skin = t->skin; model[models].first = learnt[n].first; model[models].count = learnt[n].count;
        model[models++].reach = learnt[n].reach / largest(t->world);
    }
    if (got) for (uint32_t i = 0; i < things; ++i) if (thing[i].model == UNKNOWN) {
        thing_kept *t = &thing[i];
        t->model = (uint16_t)model_of(t->mesh, t->skin);
        if (t->model != UNKNOWN) t->reach = model[t->model].reach * largest(t->world);
    }
    host_log("WORLD frame %u: %u of %u objects learnt from the game's own picture; %u models, %u looks\n", (unsigned)frame_number, (unsigned)got, (unsigned)learning, (unsigned)models, (unsigned)looks);
    learning = 0;
}
static int by_model(const void *a, const void *b) { return (int)*(const uint16_t *)a - (int)*(const uint16_t *)b; }
/* What the second core will draw of them. */
static void things_copy(uint32_t level, const world_camera *c)
{
    static uint32_t next, count_before, frames, looked, without, copied;
    static uint64_t time;
    const uint64_t began = host_ticks_us();
    const uint32_t list = MEM32(level + 0x2C), count = MEM32(level + 0x30), objects = MEM32(GOBJECTS), last = MEM32(GOBJECTS + 4);
    const float *v = c->view, end = c->fog.end > 0 ? c->fog.end : 65536;
    float eye[3];
    for (int k = 0; k < 3; ++k) eye[k] = -(v[12] * v[4 * k] + v[13] * v[4 * k + 1] + v[14] * v[4 * k + 2]);
    /* new ones come at the end of the list; a part of the rest is looked through in each frame, for those that got a mesh later */
    for (uint32_t i = count_before < count ? count_before : count; i < count; ++i) thing_new(MEM32(list + 4 * i), 0);
    count_before = count;
    for (uint32_t i = 0; i < 64; ++i) { if (++next >= count) next = 2; if (next < count) thing_new(MEM32(list + 4 * next), 0); }
    shown_things = 0; learning = 0; ++frame_number;
    for (uint32_t i = 0; i < things; ++i) {
        thing_kept *t = &thing[i];
        const uint32_t a = t->actor;
        if (t->number >= last || MEM32(objects + 4 * t->number) != a || MEM32(a + of.gone) & of.gone_bit) {
            known[t->number >> 5] &= ~(1u << (t->number & 31));
            *t = thing[--things]; --i;
            continue;
        }
        const float x = MEMF(a + PLACE) - eye[0], y = MEMF(a + PLACE + 4) - eye[1], z = MEMF(a + PLACE + 8) - eye[2], far = end + t->reach + 200;
        if (x * x + y * y + z * z > far * far) continue;
        ++looked;
        if (MEM32(a + of.hidden) & of.hidden_bit || MEM8(a + DRAWN_AS) != 8 || !MEM32(a + STATIC_MESH)) continue;
        if (MEM32(a + BASE) && MEM8(MEM32(a + BASE) + DRAWN_AS) == 2) continue;         /* worn by someone; comes with the people */
        thing_look(t);
        if (t->model == UNKNOWN) {
            const float depth = x * v[2] + y * v[6] + z * v[10], side = fabsf(x * v[0] + y * v[4] + z * v[8]) * c->projection[0], up = fabsf(x * v[1] + y * v[5] + z * v[9]) * c->projection[5];
            ++without;
            if (frame_number < t->try_at || learning == LEARNT || depth < 0 || side > depth || up > depth) continue;
            uint32_t n = 0;
            while (n < learning && (thing[learnt[n].thing].mesh != t->mesh || thing[learnt[n].thing].skin != t->skin)) ++n;
            if (n < learning) continue;
            memset(&learnt[n], 0, sizeof learnt[n]);
            learnt[learning++].thing = i;
            continue;
        }
        if (shown_things == SHOWN) break;
        uint32_t color = 0;
        object_light(a, &color);
        shown[shown_things].model = t->model; shown[shown_things].lit = t->lit; shown[shown_things].ambient = color | 0xFF000000u; shown[shown_things].reach = t->reach;
        memcpy(shown[shown_things++].world, t->world, 64);
    }
    qsort(shown, shown_things, sizeof *shown, by_model);
    copied += shown_things;
    time += host_ticks_us() - began;
    if (++frames == 200) {
        host_log("WORLD objects: %u known, %u near, %u written down, %u without a model, in %u us a frame\n", (unsigned)things, (unsigned)(looked / 200), (unsigned)(copied / 200), (unsigned)(without / 200), (unsigned)(time / 200));
        frames = looked = without = copied = 0; time = 0;
    }
}
/* For the game's thread, before each drawing of the main scene. */
void world_test_scene(world_camera *c, uint32_t scene)
{
    const uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx, level = MEM32(MEM32(MEM32(MEM32(scene + 4) + 0x30) + 0x80) + 0x84);
    if (!ready && !things_noted) things_note(level);         /* whether this is the frame that shows the whole level, only the second core knows */
    world_camera_of(c, scene);
    if (ready && pieces) things_copy(level, c);
    g_eax = eax; g_ecx = ecx; g_edx = edx;
}

static void frame_over(void)
{
    if (!ready && all && draws > NEEDED_MOST) {
        uint32_t triangles = 0;
        drop_repeated();
        cut_walls();
        for (uint32_t i = 0; i < pieces; ++i) { all->order[i] = (uint16_t)i; triangles += all->piece[i].count; }
        qsort(all->order, pieces, sizeof *all->order, by_look);
        lay_out();
        fixed_pieces = pieces;
        for (split = 0; split < pieces && rank_of(&all->piece[split]) <= 50; ++split) { }
        things_find_models();
        ready = 1;
        uint32_t most = 0;                  /* the fog's color of the level: the one of what hides */
        for (uint32_t i = 0; i < looks; ++i) {
            const d3d_state *l = (const d3d_state *)(const void *)all->look[i];
            uint32_t n = 0;
            if (l->render[RS_ALPHABLEND] || !l->render[RS_FOG]) continue;
            for (uint32_t k = 0; k < pieces; ++k) n += all->piece[k].look == i;
            if (n > most) { most = n; fog_color = l->render[RS_FOGCOLOR]; }
        }
        textures_taken_back();
        host_log("WORLD %u textures\n", (unsigned)textures);
        host_log("WORLD %u pieces with %u triangles, %u looks, %u places from %u draws in %u ms; %u KB and %u KB of indices\n", (unsigned)pieces, (unsigned)triangles, (unsigned)looks,
                 (unsigned)places, (unsigned)draws, (unsigned)(collecting / 1000), (unsigned)(sizeof *all >> 10), (unsigned)(own_used >> 10));
        host_log("WORLD left out: %u without buffers, %u changing, %u seen before, %u without room\n", (unsigned)left_out[0], (unsigned)left_out[1], (unsigned)left_out[2], (unsigned)left_out[3]);
    } else if (!ready && all) {
        memset(all->table, 0, sizeof all->table);
        pieces = looks = places = own_used = lits = 0;
    }
    if (!ready) { things = things_noted = 0; memset(known, 0, sizeof known); }
    draws = 0;
}

static struct { uint32_t frames, draws, triangles, looks, sky; uint64_t picking, drawing, most; } sums;
static uint32_t bits_of(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

static uint32_t version = 0x40000000u;
static int take_look(d3d_state *s, uint32_t look, const float *v, const float *projection, const world_fog *fog, const d3d_state *whole)
{
    ++sums.looks;
    memcpy(s, all->look[look], HEAD);
    memcpy(s->view, v, 64);
    memcpy(s->projection, projection, 64);
    /* What adds light or darkens has a fog color of its own, which changes nothing. */
    if (s->render[RS_FOGCOLOR] == fog_color) s->render[RS_FOGCOLOR] = fog->color;
    s->render[RS_FOGSTART] = bits_of(fog->end > 0 ? fog->start : 1e6f);
    s->render[RS_FOGEND] = bits_of(fog->end > 0 ? fog->end : 2e6f);
    s->target = whole->target; s->depth = whole->depth; s->viewport = whole->viewport;
    s->version.shaders = s->version.vertex = s->version.fragment = s->version.layout = ++version;
    return with_textures(s);
}

/* The objects in view. `over`: what lies over others or lets something through, else what hides. */
static void draw_things(const float *v, const float *projection, const world_fog *fog, const d3d_state *whole, int over)
{
    static d3d_state s;
    const float a = projection[0], b = projection[5], la = sqrtf(a * a + 1), lb = sqrtf(b * b + 1), end = fog->end > 0 ? fog->end : 65536;
    const uint64_t began = host_ticks_us();
    if (!over) for (uint32_t i = 0; i < shown_things; ++i) {
        const float *m = shown[i].world, r = shown[i].reach, depth = m[12] * v[2] + m[13] * v[6] + m[14] * v[10] + v[14];
        const float side = fabsf(m[12] * v[0] + m[13] * v[4] + m[14] * v[8] + v[12]), up = fabsf(m[12] * v[1] + m[13] * v[5] + m[14] * v[9] + v[13]);
        shown[i].in_view = !(depth < -r || depth > end + r || side * a - depth > r * la || up * b - depth > r * lb);
        things_in_view += shown[i].in_view;
    }
    for (uint32_t i = 0, next; i < shown_things; i = next) {        /* sorted by model */
        const uint32_t m = shown[i].model;
        for (next = i; next < shown_things && shown[next].model == m; ++next) { }
        for (uint32_t k = 0; k < model[m].count; ++k) {
            const piece *p = &all->piece[model_piece[model[m].first + k]];
            int taken = 0;
            if ((stage_of(p) != 0) != over) continue;
            for (uint32_t t = i; t < next; ++t) {
                if (!shown[t].in_view) continue;
                if (!taken) {
                    if (!take_look(&s, p->look, v, projection, fog, whole)) break;
                    for (int q = 0; q < D3D_STREAMS; ++q) s.stream[q].buffer = p->stream[q];
                    s.indices = p->indices; s.base_vertex = p->base;
                    taken = 1;
                }
                memcpy(s.world, shown[t].world, 64);
                s.render[RS_AMBIENT] = shown[t].ambient;
                const uint32_t lit = shown[t].lit, lamps = lit ? all->lit[lit - 1].count : 0;
                for (uint32_t q = 0; q < LAMPS; ++q) { s.light_on[q] = q < lamps; if (q < lamps) s.light[q] = all->lit[lit - 1].lamp[q]; }
                s.version.shaders = s.version.vertex = s.version.fragment = ++version;
                const d3d_draw d = {p->primitive, p->count, p->first, p->indices->data, p->indices->o.format == F_INDEX32 ? 4 : 2, NULL, 0, p->low, p->used};
                gpu_draw(&s, &d);
                ++thing_draws; sums.triangles += p->count;
            }
        }
    }
    things_time += host_ticks_us() - began;
}

/* Draws the pieces that `v` shows, up to the end of the fog; with `only` those of that list. */
static uint32_t draw_view(const float *v, const float *projection, const world_fog *fog, const uint16_t *only, uint32_t from, uint32_t count, const d3d_state *whole)
{
    static d3d_state s;
    static uint16_t in_view[PIECES];
    const uint64_t began = host_ticks_us();
    /* the planes of the sides, from the camera's own numbers: x and y of a point against its depth */
    const float a = projection[0], b = projection[5], la = sqrtf(a * a + 1), lb = sqrtf(b * b + 1), end = fog->end > 0 ? fog->end : 65536;
    uint32_t n = 0;
    for (uint32_t k = 0; k < count; ++k) {
        const uint32_t i = only ? only[k] : from + k;
        const float x = all->ball[0][i], y = all->ball[1][i], z = all->ball[2][i], r = all->ball[3][i];
        const float depth = x * v[2] + y * v[6] + z * v[10] + v[14];
        if (depth < -r || depth > end + r || r > FAR_AWAY) continue;
        const float side = fabsf(x * v[0] + y * v[4] + z * v[8] + v[12]), up = fabsf(x * v[1] + y * v[5] + z * v[9] + v[13]);
        if (side * a - depth > r * la || up * b - depth > r * lb) continue;
        in_view[n++] = (uint16_t)i;
    }
    const uint64_t picked = host_ticks_us();
    uint32_t look = ~0u, place = ~0u, drawn = 0;
    int there = 1;
    for (uint32_t k = 0; k < n; ++k) {
        const piece *p = &all->piece[in_view[k]];
        if (p->look == look && !there) continue;
        if (p->look != look) {
            look = p->look; place = ~0u;
            there = take_look(&s, look, v, projection, fog, whole);
            if (!there) continue;
        }
        if (p->place != place) { place = p->place; memcpy(s.world, all->world[place], 64); s.version.vertex = ++version; }
        for (int i = 0; i < D3D_STREAMS; ++i) s.stream[i].buffer = p->stream[i];
        s.indices = p->indices; s.base_vertex = p->base;
        uint32_t triangles = p->count, low = p->low, end_of = p->low + p->used;
        while (k + 1 < n && goes_on(&all->piece[in_view[k]], &all->piece[in_view[k + 1]])) {
            const piece *q = &all->piece[in_view[++k]];
            triangles += q->count;
            if (q->low < low) low = q->low;
            if (q->low + q->used > end_of) end_of = q->low + q->used;
        }
        const d3d_draw d = {p->primitive, triangles, p->first, p->indices->data, p->indices->o.format == F_INDEX32 ? 4 : 2, NULL, 0, low, end_of - low};
        gpu_draw(&s, &d);
        sums.triangles += triangles; ++drawn;
    }
    sums.picking += picked - began; sums.drawing += host_ticks_us() - picked;
    return drawn;
}
void world_test_draw_all(const world_camera *c)
{
    static d3d_state whole;
    if (!ready || !pieces || !d3d8_state.target) return;
    const uint64_t began = host_ticks_us();
    whole.target = d3d8_state.target; whole.depth = d3d8_state.depth;
    whole.viewport.width = whole.target->texture->width; whole.viewport.height = whole.target->texture->height; whole.viewport.far = 1;
    gpu_clear(&whole, 0, NULL, 3, c->fog.color, 1, 0);
    if (c->sky) {
        static uint16_t sky[1024];
        static uint32_t skies;
        static float sky_of[3];
        if (memcmp(sky_of, c->sky_at, sizeof sky_of)) {
            memcpy(sky_of, c->sky_at, sizeof sky_of);
            skies = 0;
            for (uint32_t i = 0; i < fixed_pieces && skies < 1024; ++i) {
                float q = 0;
                for (int k = 0; k < 3; ++k) q += (all->ball[k][i] - sky_of[k]) * (all->ball[k][i] - sky_of[k]);
                if (q < SKY_ROOM * SKY_ROOM) sky[skies++] = (uint16_t)i;
            }
        }
        sums.sky += draw_view(c->sky_view, c->projection, &c->sky_fog, sky, 0, skies, &whole);
        gpu_clear(&whole, 0, NULL, 2, 0, 1, 0);
    }
    sums.draws += draw_view(c->view, c->projection, &c->fog, NULL, 0, split, &whole);
    draw_things(c->view, c->projection, &c->fog, &whole, 0);
    sums.draws += draw_view(c->view, c->projection, &c->fog, NULL, split, fixed_pieces - split, &whole);
    draw_things(c->view, c->projection, &c->fog, &whole, 1);
    const uint64_t took = host_ticks_us() - began;
    if (took > sums.most) sums.most = took;
    if (++sums.frames == 100) {
        host_log("WORLD drawn: %u us to pick, %u us to draw a frame, at most %u together; %u draws and %u for the sky, %u triangles, %u looks; fog ends at %u\n", (unsigned)(sums.picking / 100),
                 (unsigned)(sums.drawing / 100), (unsigned)sums.most, (unsigned)(sums.draws / 100), (unsigned)(sums.sky / 100), (unsigned)(sums.triangles / 100), (unsigned)(sums.looks / 100), (unsigned)c->fog.end);
        host_log("WORLD objects: %u in view and %u draws a frame, in %u us\n", (unsigned)(things_in_view / 100), (unsigned)(thing_draws / 100), (unsigned)(things_time / 100));
        things_in_view = thing_draws = 0; things_time = 0;
        memset(&sums, 0, sizeof sums);
    }
}

#ifdef __vita__
static SceUID go, over;
static int busy, asked, inside;
static world_camera at;
static struct { uint32_t frames; uint64_t waited; } waiting;
static int thread(SceSize size, void *data)
{
    (void)size; (void)data;
    for (;;) {
        sceKernelWaitSema(go, 1, NULL);
        world_test_draw_all(&at);
        sceKernelSignalSema(over, 1);
    }
    return 0;
}
void world_test_go(const world_camera *c)
{
    if (!ready || !pieces) return;
    if (!asked) {
        asked = 1;
        go = sceKernelCreateSema("world go", 0, 0, 1, NULL);
        over = sceKernelCreateSema("world over", 0, 0, 1, NULL);
        const SceUID id = sceKernelCreateThread("world", thread, 0x10000100 - 10, 0x10000, 0, SCE_KERNEL_CPU_MASK_USER_1, NULL);
        host_log("WORLD thread %08X, starts %08X\n", (unsigned)id, (unsigned)(id < 0 ? id : sceKernelStartThread(id, 0, NULL)));
    }
    at = *c;
    busy = inside = 1;
    sceKernelSignalSema(go, 1);
}
int world_test_inside(void) { return inside; }
void world_test_draw_over(int without_scene)
{
    if (inside && without_scene) d3d8_show();
    inside = 0;
}
void world_test_wait(void)
{
    if (!busy) return;
    const uint64_t began = host_ticks_us();
    sceKernelWaitSema(over, 1, NULL);
    busy = 0;
    textures_load();
    waiting.waited += host_ticks_us() - began;
    if (++waiting.frames == 100) {
        host_log("WORLD the game waited %u us a frame for it\n", (unsigned)(waiting.waited / 100));
        memset(&waiting, 0, sizeof waiting);
    }
}
void world_test_present(void) { frame_over(); }
int world_test_ready(void) { return ready && pieces; }
#else
/* On a PC, to look at it: with P2_OURS, all from that number on are drawn over by the test. */
static world_camera of_scene;
void __real_sub_984774B0(void);
void __wrap_sub_984774B0(void);
void __wrap_sub_984774B0(void)
{
    const uint32_t scene = MEM32(g_esp + 4);
    if (!MEM32(scene + 8)) world_test_scene(&of_scene, scene);
    __real_sub_984774B0();
    if (!MEM32(MEM32(g_esp) + 8)) world_test_learnt();
}
void world_test_present(void)
{
    frame_over();
    if (d3d8_frames >= 10 && getenv("P2_OURS") && (int)d3d8_frames >= atoi(getenv("P2_OURS"))) {
        const uint32_t before = sums.draws;
        if (d3d8_frames == 10) host_log("WORLD fog %06X %g to %g; sky %d at %g %g %g, fog %06X %g to %g\n", (unsigned)of_scene.fog.color, (double)of_scene.fog.start, (double)of_scene.fog.end, of_scene.sky,
            (double)of_scene.sky_at[0], (double)of_scene.sky_at[1], (double)of_scene.sky_at[2], (unsigned)of_scene.sky_fog.color, (double)of_scene.sky_fog.start, (double)of_scene.sky_fog.end);
        textures_load();
        world_test_draw_all(&of_scene);
        host_log("WORLD frame %u: %u draws of ours, %u for the sky, %u triangles, %u looks\n", (unsigned)d3d8_frames, (unsigned)(sums.draws - before), (unsigned)sums.sky, (unsigned)sums.triangles, (unsigned)sums.looks);
    }
}
#endif
#endif
