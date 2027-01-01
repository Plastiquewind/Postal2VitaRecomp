/* A test, only in builds with WORLD_TEST: how long the fixed world takes when code of our own draws it on the second core, while the game's thread updates.
 *
 * The engine shows the renderer a whole level once after loading it (its UsePrecaching), in six directions. Every draw from a buffer that does not change is
 * kept here as a piece: the buffers, the place, a ball around it, and its look (Direct3D's state). Later world_test_draw_all() takes only a camera, picks the
 * pieces that are in view and nearer than the end of the fog, and gives them to the renderer sorted by look.
 *
 * Left out: people, weapons, what the game changes in each frame, and moving textures. What was movable stays where it was at the start. */
#include "later.h"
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
#define LIT 640u                            /* different sets of lights that shine on objects; the most found was 387 */
#define LAMPS 8u                            /* in a set, the brightest; the shaders take no more */
#define HEAD offsetof(d3d_state, light)     /* a look is the state without the lights */
#define FAR_AWAY 60000.0f                   /* a ball larger than this is no piece of a street */
#define INDEX_ROOM (6u << 20)              /* bytes for the indices of walls and streets, which the engine sends anew for every draw */
#define SKY_ROOM 20000.0f                   /* pieces nearer than this to the sky's middle are the sky */
#define BLOCK 2400.0f                      /* walls with one material are cut into blocks of 30 m */

#define BALL 10                             /* of a piece: its middle and radius; then the middle and half the size of the box by which the game leaves it out */
typedef struct {
    d3d_buffer *stream[D3D_STREAMS], *indices;
    uint32_t primitive, count, first, low, used, base, look, place, run, mark, pass, section, solid, copied;      /* solid: the first pass over these triangles lets nothing through; copied: the indices are a buffer of their own */
} piece;
static struct {
    piece piece[PIECES];
    float ball[BALL][PIECES], world[PLACES][16];
    uint16_t order[PIECES];
    uint32_t table[65536], look_hash[LOOKS];
    uint8_t look[LOOKS][HEAD];
    uint16_t lit_by[PLACES];                /* 0: no light, else a set and one */
    struct { uint32_t count; d3d_light lamp[LAMPS]; } lit[LIT];
} *all;
/* ball: middle, radius, and half of the box's size */
static uint32_t pieces, looks, fixed_pieces, places, draws, run_number, left_out[4], ready;
static uint64_t collecting;
static d3d_buffer own_indices;
static uint32_t own_used;
static float last_view[16];
static uint32_t lits;
static uint32_t fog_color;                  /* of the level when the pieces were collected */
static int unseen_left_out, precached;      /* precached: this frame shows the whole level */
static float sky_of[3];                     /* the sky's middle that the list of its pieces is for */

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
    static uint32_t region, sky_zone, location, pawn;
    if (!region) {
        region = object_variable("Actor", "Region"); location = object_variable("Actor", "Location"); pawn = object_variable("Controller", "Pawn");
        sky_zone = object_variable("ZoneInfo", "SkyZone");
    }
    if (ready && !unseen_left_out) { unseen_left_out = 1; leave_out_unseen(MEM32(scene + 0x1BC)); }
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
extern int d3d8_unfinished;                 /* d3d8.c: the picture that puts everything on the card is not shown */
void __real_sub_98B84B40(void);             /* SetPrecacheMode(0: only vertices, 1: all) */
void __wrap_sub_98B84B40(void);
void __real_sub_98B88A40(void);             /* the renderer's texture.(the engine's): loads it */
void __wrap_sub_98B88A40(void);
void __wrap_sub_98B84B40(void)
{
    renderer = g_ecx;
    collecting_materials = !ready && !ARG(0);
    if (collecting_materials) { ARG(0) = 1; precached = 1; }
    d3d8_unfinished = 1;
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

/* The box by which the game leaves out a mesh or a part of the ground: that of the whole mesh, which has its vertices for itself, and around that box again
 * once it is turned. So it is mostly larger than what is drawn. The parts of the ground share their vertices: there it is the box of what is drawn. */
#define MESH_STRIDE 24u
static void measure_box(uint32_t n, const d3d_state *s, const d3d_buffer *b, uint32_t offset, uint32_t stride, uint32_t from, uint32_t used)
{
    static struct { const d3d_buffer *of; uint32_t loads; float low[3], high[3]; } known[256];
    const uint32_t at = ADDRESS(b) / sizeof *b % 256;
    const int mesh = stride == MESH_STRIDE;
    if (!mesh || known[at].of != b || known[at].loads != host_level_loads) {
        float *low = known[at].low, *high = known[at].high;
        for (int k = 0; k < 3; ++k) { low[k] = 1e30f; high[k] = -1e30f; }
        for (uint32_t i = mesh ? 0 : from; (i + 1) * stride <= b->length && (mesh || i < from + used); ++i) {
            const float *p = (const float *)(const void *)(b->data + i * stride + offset);
            for (int k = 0; k < 3; ++k) { if (p[k] < low[k]) low[k] = p[k]; if (p[k] > high[k]) high[k] = p[k]; }
        }
        known[at].of = mesh ? b : NULL; known[at].loads = host_level_loads;
    }
    for (int k = 0; k < 3; ++k) {
        float c = s->world[12 + k], half = 0;
        for (int d = 0; d < 3; ++d) {
            c += s->world[4 * d + k] * (known[at].low[d] + known[at].high[d]) / 2;
            half += fabsf(s->world[4 * d + k]) * (known[at].high[d] - known[at].low[d]) / 2;
        }
        all->ball[4 + k][n] = c; all->ball[7 + k][n] = half;
    }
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
    measure_box(n, s, b, e->offset, stride, from, used);
}

static uint32_t learning;                   /* how many objects are waited for in this frame */
static void learn_draw(const d3d_state *s, const d3d_draw *d);
static void moves_match(void);
static uint32_t body_waits(void);
static void body_draw(const d3d_state *s, const d3d_draw *d);
/* Some of the six directions of the whole-level frame are mirrored, and the engine then turns around which side of a triangle is left out. */
static int mirrored(const d3d_state *s)
{
    const float *v = s->view, *p = s->projection;
    const float turn = v[0] * (v[5] * v[10] - v[6] * v[9]) - v[1] * (v[4] * v[10] - v[6] * v[8]) + v[2] * (v[4] * v[9] - v[5] * v[8]);
    return turn * p[0] * p[5] < 0;
}
/* A texture that is laid over the world, as on terrain, or that reflects it gets its coordinates from the place or the reflection as the camera sees it, and a matrix that
 * leads back from the camera to the world. A look keeps the way from the world to the texture; with_camera() puts that of the camera in front again. */
static uint32_t by_camera(const d3d_state *l, int stage)
{
    const uint32_t kind = l->stage[stage][TS_TEXCOORD] >> 16;
    return l->stage[stage][TS_TRANSFORM] && kind >= 1 && kind <= 3 ? kind : 0;
}
static struct { uint32_t kind; float m[16]; } laid[256];
static uint32_t laid_count;
static void without_camera(d3d_state *l, const float *view)
{
    for (int i = 0; i < D3D_STAGES; ++i) {
        const uint32_t kind = by_camera(l, i), flags = l->stage[i][TS_TRANSFORM];
        float m[16];
        uint32_t k = 0;
        if (!kind) continue;
        for (int row = 0; row < 4; ++row) for (int c = 0; c < 4; ++c) {
            m[4 * row + c] = 0;
            if ((!(flags & 256) && c >= (int)(flags & 7)) || (kind != 2 && row == 3)) continue;     /* not used */
            for (int q = 0; q < (kind == 2 ? 4 : 3); ++q) m[4 * row + c] += (q == 3 ? row == 3 : view[4 * row + q]) * l->texture_matrix[i][4 * q + c];
        }
        /* From another direction the same comes out a little different. */
        for (; k < laid_count; ++k) {
            int same = laid[k].kind == kind;
            for (int e = 0; e < 16 && same; ++e) same = fabsf(laid[k].m[e] - m[e]) <= (e < 12 ? (kind == 2 ? 1e-6f : 1e-4f) : 4e-3f);
            if (same) break;
        }
        if (k == laid_count && laid_count < 256) { laid[k].kind = kind; memcpy(laid[k].m, m, 64); ++laid_count; }
        memcpy(l->texture_matrix[i], k < laid_count ? laid[k].m : m, 64);
    }
}
static void with_camera(d3d_state *l, const float *view)
{
    for (int i = 0; i < D3D_STAGES; ++i) {
        const uint32_t kind = by_camera(l, i);
        float m[16];
        if (!kind) continue;
        memcpy(m, l->texture_matrix[i], 64);
        for (int c = 0; c < 4; ++c) {
            float moved = m[12 + c];
            for (int row = 0; row < 3; ++row) {
                const float q = view[row] * m[c] + view[4 + row] * m[4 + c] + view[8 + row] * m[8 + c];     /* turned back */
                l->texture_matrix[i][4 * row + c] = q;
                if (kind == 2) moved -= view[12 + row] * q;
            }
            l->texture_matrix[i][12 + c] = moved;
        }
    }
}
/* Takes out of a look what changes nothing, or belongs only to the direction it was collected in. The engine marks the parts of a view that lie behind a portal in the
 * stencil and tests for them; stages after the last one, and matrices that are not used, keep what an earlier draw left there. */
static void tidy(d3d_state *l, const d3d_state *s)
{
    const int turned = mirrored(s);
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
    without_camera(l, s->view);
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

/* At the start of the program: once suburbs-3 is loaded there is no room left for it (run 267). */
void world_test_install(void) { if (!all) all = memory(sizeof *all); }
void world_test_draw(const d3d_state *s, const d3d_draw *d)
{
    ++draws;
    if (learning) learn_draw(s, d);
    if (body_waits()) body_draw(s, d);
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
    tidy(l, s);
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
    uint32_t *const seen = calloc(ROOM, sizeof *seen), before = 0, dropped = 0, kept = 0, twice = 0;
    if (!seen) { host_log("WORLD no room to look for repeated walls\n"); return; }
    uint16_t *const in = (uint16_t *)(void *)own_indices.data;
    for (uint32_t n = 0; n < pieces; ++n) {
        piece *const p = &all->piece[n];
        /* A see-through mesh, as a window or a painted sign, comes with its own indices from some directions and with sorted ones from others. */
        if (p->indices == &own_indices) {
            uint32_t q = 0;
            while (q < pieces && (all->piece[q].count != p->count || all->piece[q].indices == &own_indices || all->piece[q].place != p->place || all->piece[q].look != p->look || all->piece[q].base != p->base
                                  || all->piece[q].stream[0] != p->stream[0])) ++q;
            if (q < pieces) { ++twice; continue; }
        }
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
        if (kept != n) { all->piece[kept] = *p; for (int d = 0; d < BALL; ++d) all->ball[d][kept] = all->ball[d][n]; }
        all->piece[kept].section = kept;
        ++kept;
    }
    free(seen);
    host_log("WORLD %u of %u triangles of walls came more than once, %u of %u pieces are left; %u meshes had come with other indices too\n", (unsigned)dropped, (unsigned)before, (unsigned)kept, (unsigned)pieces, (unsigned)twice);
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
            float box[BALL];
            for (int d = 4; d < BALL; ++d) box[d] = all->ball[d][n];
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
                for (int d = 4; d < BALL; ++d) all->ball[d][to] = box[d];       /* the game leaves out the whole, or nothing of it */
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
    memset(asked, 0, sizeof asked); memset(hit, 0, sizeof hit);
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
        float ball[BALL];
        for (int i = 0; i < BALL; ++i) ball[i] = all->ball[i][start];
        uint32_t to = start;
        for (;;) {
            const uint32_t from = order[to];
            order[to] = (uint16_t)to;
            if (from == start) break;
            all->piece[to] = all->piece[from];
            for (int i = 0; i < BALL; ++i) all->ball[i][to] = all->ball[i][from];
            to = from;
        }
        all->piece[to] = kept;
        for (int i = 0; i < BALL; ++i) all->ball[i][to] = ball[i];
    }
}
/* Two pieces that differ only in where their indices lie, one behind the other. */
static int goes_on(const piece *p, const piece *q)
{
    return p->look == q->look && p->place == q->place && p->base == q->base && p->indices == q->indices && p->primitive == 4 && q->primitive == 4
        && q->first == p->first + 3 * p->count && !memcmp(p->stream, q->stream, sizeof p->stream);
}
/* The game never leaves out a wall for being behind the fog, as it does with meshes and the ground: a wall gets a box that is never behind it. The indices of the ground are
 * sent anew for every draw too, but its vertices are smaller. */
#define WALL_STRIDE 40u
#define NO_BOX 1e9f
static void walls_stay(void)
{
    for (uint32_t i = 0; i < pieces; ++i) {
        const d3d_state *l = (const d3d_state *)(const void *)all->look[all->piece[i].look];
        if (all->piece[i].indices == &own_indices && l->stream[0].stride == WALL_STRIDE) all->ball[7][i] = NO_BOX;
    }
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
#define RAW_INDICES 4u                      /* in an index buffer of the engine: the list */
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
static void puff_new(uint32_t actor);
static void glow_new(uint32_t actor);
static uint32_t puffs, lamp_glows;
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
    for (uint32_t i = 2; i < count; ++i) { thing_new(MEM32(list + 4 * i), 0); puff_new(MEM32(list + 4 * i)); glow_new(MEM32(list + 4 * i)); }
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
                /* In the order in which the game draws them: each pane of a window with its reflection before the next pane. */
                uint32_t to = model_pieces + n++;
                for (; to > model_pieces && all->piece[model_piece[to - 1]].section > all->piece[k].section; --to) model_piece[to] = model_piece[to - 1];
                model_piece[to] = (uint16_t)k;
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
    memset(owned, 0, sizeof owned);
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
static struct { uint32_t thing, count, first; float reach; uint16_t lit; const d3d_buffer *corners; } learnt[LEARNT];
static uint32_t frame_number;
static void learn_draw(const d3d_state *s, const d3d_draw *d)
{
    static uint8_t look[HEAD] __attribute__((aligned(8)));
    uint32_t n = 0, k = 0;
    /* Two things on one bone have the same matrix. Each has its own vertices, and the game draws them in the order in which they are waited for. */
    while (n < learning && (memcmp(thing[learnt[n].thing].world, s->world, 64) || (learnt[n].corners && learnt[n].corners != s->stream[0].buffer))) ++n;
    for (uint32_t i = n + 1; i < learning; ++i) if (learnt[i].corners == s->stream[0].buffer && !memcmp(thing[learnt[i].thing].world, s->world, 64)) n = i;
    if (n == learning || d->vertices || s->layout.transformed || !d->index || !s->indices || d->index != s->indices->data || !s->layout.element[VR_POSITION].present) return;
    if (pieces == PIECES || model_pieces == MODEL_PIECES) return;
    for (int i = 0; i < D3D_STREAMS; ++i) if (s->stream[i].buffer && (s->stream[i].buffer->o.usage & 0x200 || s->stream[i].buffer->o.pool == 2)) return;
    if (learnt[n].count && learnt[n].first + learnt[n].count != model_pieces) return;        /* another one came between; next time */
    d3d_state *l = (d3d_state *)(void *)look;
    memcpy(look, s, HEAD);
    memset(l->view, 0, 64); memset(l->world, 0, 64); memset(l->projection, 0, 64);
    tidy(l, s);
    for (int i = 0; i < D3D_STREAMS; ++i) l->stream[i].buffer = NULL;
    l->indices = NULL; l->base_vertex = 0; l->render[RS_AMBIENT] = 0;
    const uint32_t lh = mix(77, look, HEAD / 4);
    while (k < looks && all->look_hash[k] != lh) ++k;
    if (k == looks) {
        if (looks == LOOKS) return;
        memcpy(all->look[k], look, HEAD); all->look_hash[looks++] = lh;
    }
    d3d_buffer *indices = s->indices;
    uint32_t first = d->first, copied = 0;
    if (indices->o.usage & 0x200 || indices->o.pool == 2) {         /* they are written anew all the time: a copy */
        if (d->primitive != 4 || d->index_size != 2 || !(indices = calloc(1, sizeof *indices))) return;
        *indices = (d3d_buffer){.o = {.kind = 7, .format = F_INDEX16, .usage = 8, .pool = 1}, .length = 6 * d->count};
        if (!gpu_buffer_new(indices)) { free(indices); return; }
        memcpy(indices->data, (const uint8_t *)d->index + 2 * first, 6 * d->count);
        first = 0; copied = 1;
    }
    learnt[n].corners = s->stream[0].buffer;
    piece *p = &all->piece[pieces];
    memset(p, 0, sizeof *p);
    for (int i = 0; i < D3D_STREAMS; ++i) p->stream[i] = s->stream[i].buffer;
    p->indices = indices; p->primitive = d->primitive; p->count = d->count; p->first = first; p->low = d->low; p->used = d->used; p->base = s->base_vertex;
    p->look = k; p->pass = learnt[n].count; p->section = pieces; p->copied = copied;
    measure_ball(pieces, s, d);
    float far = 0;
    for (int x = 0; x < 3; ++x) far += (all->ball[x][pieces] - s->world[12 + x]) * (all->ball[x][pieces] - s->world[12 + x]);
    far = sqrtf(far) + all->ball[3][pieces];
    if (far > learnt[n].reach) learnt[n].reach = far;
    if (!learnt[n].count++) { learnt[n].first = model_pieces; learnt[n].lit = s->render[RS_LIGHTING] ? lit_as(s) : 0; }
    model_piece[model_pieces++] = (uint16_t)pieces++;
}
static void bodies_learnt(void);
int world_test_learn_every;                 /* for tests ("do learn N"): one frame in so many as if there were something to learn */
int world_test_learning(void) { return learning || body_waits() || (world_test_learn_every && frame_number % (uint32_t)world_test_learn_every == 0); }
static const d3d_surface *muted;
void world_test_mute(int on) { muted = on ? d3d8_state.target : NULL; }
int world_test_muted(const d3d_state *s) { return muted && s->target == muted; }
void world_test_learnt(void)
{
    moves_match();
    bodies_learnt();
    if (!learning) return;
    uint32_t got = 0;
    for (uint32_t n = 0; n < learning; ++n) {
        thing_kept *t = &thing[learnt[n].thing];
        if (!learnt[n].count) {
            char name[64];
            object_name(name, t->mesh);
            host_log("WORLD not learnt: %s of actor %u, try %u, at %.0f %.0f %.0f\n", name, (unsigned)t->number, (unsigned)t->tries + 1, (double)t->world[12], (double)t->world[13], (double)t->world[14]);
            ++t->tries; t->try_at = frame_number + (30u << (t->tries < 6 ? t->tries : 6)); continue; }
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
static void thing_show(const thing_kept *t)
{
    uint32_t color = 0;
    object_light(t->actor, &color);
    color = color >> 1 & 0x7F7F7F;                          /* the materials count light twice, so the game gives half */
    shown[shown_things].model = t->model; shown[shown_things].lit = t->lit; shown[shown_things].ambient = color | 0xFF000000u; shown[shown_things].reach = t->reach;
    memcpy(shown[shown_things++].world, t->world, 64);
}
/* The place is given from the eye on. */
static int in_picture(const world_camera *c, float x, float y, float z, float r)
{
    const float *v = c->view, a = c->projection[0], b = c->projection[5];
    const float depth = x * v[2] + y * v[6] + z * v[10], side = fabsf(x * v[0] + y * v[4] + z * v[8]) * a, up = fabsf(x * v[1] + y * v[5] + z * v[9]) * b;
    return depth >= -r && side - depth <= r * sqrtf(a * a + 1) && up - depth <= r * sqrtf(b * b + 1);
}
/* The game is to draw this one itself in this frame, so that its model becomes known. */
static void thing_wanted(uint32_t i)
{
    const thing_kept *t = &thing[i];
    if (frame_number < t->try_at || learning == LEARNT) return;
    for (uint32_t n = 0; n < learning; ++n) if (thing[learnt[n].thing].mesh == t->mesh && thing[learnt[n].thing].skin == t->skin) return;
    memset(&learnt[learning], 0, sizeof learnt[0]);
    learnt[learning++].thing = i;
}

/* ---- people
 * Everything with bones. The game's thread lets the game pose each one in view (98497A90), as its drawing would, and copies the bones, the matrix and the light. The second
 * core moves the vertices (skin.c) into a buffer of ours and draws them. What hangs on a bone, a head or a weapon, is put into place by the game's own function and then
 * treated like a person or a thing. The looks are learnt as those of things: the game draws a frame, and what it draws with that matrix is held against the sections of the
 * mesh. A look belongs to a material of the mesh, so it is good for all levels of detail. */
#define FOLK 256u
#define BODIES 128u
#define PASSES 8u                           /* in a body: draws of all its materials */
#define SEEN 48u                            /* bodies and heads in a frame */
#define BONES 8192u                         /* in a frame */
#define SHAPES 256u
#define CORNERS 24576u                      /* vertices in a frame */
#define ON_BONE 0x138u                      /* AActor.AttachmentBone; 0: none */
#define ATTACHED 0x114u
#define MESH 0x14Cu
#define DRAWN_AT 0x44u                      /* LastRenderTime */
#define INSTANCE 0x8Cu                      /* UMesh's method: the instance for an actor */
#define POSE 0x110u                         /* the instance's methods */
#define MESH_TO_WORLD 0x114u
#define PERSON_POSE 0x98227856u
#define HANG 0x984A21B0u                    /* USkeletalMesh: (actor, what hangs on it) puts the latter to its bone */
#define FILTER 0x24u                        /* FSceneNode's method: may this actor be seen */
static uint32_t folk[FOLK], folk_number[FOLK], folks;
static struct { uint32_t mesh, skin, passes, tries, try_at; struct { uint16_t look, material; } pass[PASSES]; } body[BODIES];
static uint32_t bodies;
static struct { uint32_t body, mesh, lod, count, ambient, lamps; float *bones; float world[16]; d3d_light lamp[LAMPS]; } seen[SEEN];
static uint32_t seens;
static float bones_kept[BONES][12] __attribute__((aligned(16)));
static uint32_t bones_used;
static struct { uint32_t lod; d3d_buffer indices; } shape[SHAPES];
static uint32_t shapes;
static struct { uint32_t body, lod, matched, start; float world[16]; } body_learnt[LEARNT];
static uint32_t body_learning;

static uint32_t method(uint32_t object, uint32_t which) { return MEM32(MEM32(object) + which); }
static void folk_new(uint32_t a)
{
    if (!a || MEM8(a + DRAWN_AS) != 2 || !MEM32(a + MESH) || folks == FOLK) return;
    const uint32_t number = MEM32(a + 4);
    if (number >= sizeof known * 8 || known[number >> 5] >> (number & 31) & 1) return;
    known[number >> 5] |= 1u << (number & 31);
    folk[folks] = a; folk_number[folks++] = number;
}
/* The level of detail, as in 9849F440. */
static uint32_t detail(uint32_t a, uint32_t mesh, uint32_t instance, uint32_t scene, float depth)
{
    const uint32_t port = MEM32(scene + 4), first = MEM32(mesh + 0x1A8), count = MEM32(mesh + 0x1AC), forced = MEM32(instance + 0x190);
    const float wide = (float)(int32_t)MEM32(port + 0x84) * .7f / 640 + .3f, open = tanf(MEMF(MEM32(port + 0x30) + 0x270) * .008726646f);
    const float fine = (float)(int32_t)MEM32(first + 0x18) * .75f / 250 + .25f, far = depth - MEMF(mesh + 0xE8);
    const float x = fabsf(MEMF(a + 0x160)), y = fabsf(MEMF(a + 0x164)), z = fabsf(MEMF(a + 0x168)), size = x > y ? x > z ? x : z : y > z ? y : z;
    const float worth = size * wide * 420 * MEMF(a + 0x15C) * MEMF(a + 0x70) * MEMF(mesh + 0xD8) / (MEMF(mesh + 0xDC) * open * (far > 1 ? far : 1) * fine);
    uint32_t n = 0, now = MEM32(instance + 0xEC);
    MEMF(instance + 0xF0) = worth;
    if ((int32_t)forced > 0 && forced <= count) n = forced - 1;
    else if (count > 1) {
        while (n < count - 1 && MEMF(first + n * 0x11C + 0x104) >= worth) ++n;
        if (now < n && MEMF(first + now * 0x11C + 0x108) + worth >= MEMF(first + now * 0x11C + 0x104)) n = now;
    } else n = now;
    MEM32(instance + 0xEC) = n;
    return first + n * 0x11C;
}
/* The indices of one level of detail, in memory of the graphics chip. */
static uint32_t shape_of(uint32_t lod)
{
    uint32_t n = 0;
    while (n < shapes && shape[n].lod != lod) ++n;
    if (n < shapes) return n;
    const uint32_t from = MEM32(lod + 0x34 + RAW_INDICES), count = MEM32(lod + 0x34 + RAW_INDICES + 4);
    if (shapes == SHAPES || !from || !count || count > 65536) {
        static int said;
        if (said++ < 3) for (uint32_t k = 0; k < 48; k += 4) host_log("WORLD a mesh without indices; at +%X: %X\n", (unsigned)(0x34 + k), (unsigned)MEM32(lod + 0x34 + k));
        return UNKNOWN;
    }
    shape[n].lod = lod;
    shape[n].indices = (d3d_buffer){.o = {.kind = 7, .format = F_INDEX16, .usage = 8, .pool = 1}, .length = 2 * count};
    if (!gpu_buffer_new(&shape[n].indices)) return UNKNOWN;
    memcpy(shape[n].indices.data, GPTR(from), 2 * count);
    return shapes++;
}
/* What the engine makes of an actor before it draws it (98459420): the ball around it is at 64, the light without lamps at 74. */
#define DRAWN_ACTOR 0x98459420u
/* How bright a lamp is at a part of its reach (98B85630). */
static float shine(float t) { return t > 1 ? 0 : 2 * (2 * t * t * t - 3 * t * t + 1); }
/* Whether a lamp reaches someone with bones: nothing of the level stands between the two, as the game asks (984771C3). It asks in every frame; here the answer is kept while
 * neither has moved. Only the level's own walls count, and those stay; after 16 frames it is asked again all the same, since another level uses the numbers again. */
#define LINE_CHECK 0x984026B0u              /* ULevel::SingleLineCheck(result, source, end, start, flags, extent) */
#define ANSWERS 1024u
static uint32_t lines_asked, lines_kept;
static int lamp_reaches(uint32_t level, uint32_t a, uint32_t light, int sun)
{
    static struct { uint32_t number, light, frame; float at[3], from[3]; int lit; } answer[ANSWERS];
    static uint32_t result[16] __attribute__((aligned(16)));
    static float ends[6];
    const float *at = GPTR(a + PLACE);
    const uint32_t number = MEM32(a + 4), h = (number * 31 + (light >> 4) * 17) % ANSWERS;
    for (uint32_t k = 0; k < 3; ++k) ends[k] = sun ? at[k] - MEMF(light + 0x20 + 4 * k) * 65536 : MEMF(light + 0x14 + 4 * k);
    memcpy(ends + 3, at, 12);
    if (answer[h].number == number && answer[h].light == light && frame_number - answer[h].frame < 16 && !memcmp(answer[h].at, at, 12) && !memcmp(answer[h].from, ends, 12)) { ++lines_kept; return answer[h].lit; }
    ++lines_asked;
    memset(result, 0, sizeof result);
    g_ecx = level;
    const int lit = guest_call(LINE_CHECK, 8, (uint32_t[]){ADDRESS(result), a, ADDRESS(ends), ADDRESS(ends + 3), 0x304, 0, 0, 0}, 1) != 0;
    answer[h].number = number; answer[h].light = light; answer[h].frame = frame_number; answer[h].lit = lit;
    memcpy(answer[h].at, at, 12); memcpy(answer[h].from, ends, 12);
    return lit;
}
/* The lamps of the rooms that an actor is in, the strongest first (as 98476FF0), given to the graphics chip as by SetLight (98B83A90): its fall-off is only a constant and a
 * share of the distance, so that it is fitted to the near and the far side of the ball. Lamps that come and go, as the flash of a shot, are not in the lists of the rooms. */
static uint32_t lamps_of(uint32_t a, uint32_t level, uint32_t model, const float *ball, d3d_light *to)
{
    enum { NEAR_LAMPS = 32 };
    uint32_t found[NEAR_LAMPS], n = 0, lit = 0, most = MEM8(a + 0x185);
    float best[NEAR_LAMPS];
    if (MEM8(a + 0x19C) & 1) return 0;
    if (most > LAMPS) most = LAMPS;
    for (uint32_t q = 0; q < MEM32(a + 0xB0); ++q) {
        const uint32_t first = MEM32(MEM32(model + 0xC0) + 20 * MEM32(MEM32(a + 0xAC) + 4 * q) + 4);
        if (first == UINT32_MAX) continue;
        /* from the last on, as the game's own lists of the rooms: suns are all equally strong, and of equals the last found comes first */
        uint32_t from = MEM32(model + 0xCC) + 4 * first, i = from;
        while (MEM32(i)) i += 4;
        while (i > from) {
            i -= 4;
            const uint32_t actor = MEM32(i), light = MEM32(actor + 0xD0);
            if (!light || (MEM32(actor + 0x1DC) ^ MEM32(a + 0x1DC)) & 1) continue;
            const float x = MEMF(light + 0x14) - ball[0], y = MEMF(light + 0x18) - ball[1], z = MEMF(light + 0x1C) - ball[2], d = x * x + y * y + z * z, reach = MEMF(light + 0x2C);
            const int sun = MEM8(actor + 0x1CA) == 0x14;
            uint32_t k = 0;
            if (!sun && d > (reach + ball[3]) * (reach + ball[3])) continue;
            while (k < n && found[k] != light) ++k;
            if (k < n) continue;
            const float worth = sun ? 1e30f : (1 - d / (reach * reach)) * MEMF(actor + 0x1CC);
            for (k = n < NEAR_LAMPS ? n++ : NEAR_LAMPS; k && best[k - 1] <= worth; --k) if (k < NEAR_LAMPS) { best[k] = best[k - 1]; found[k] = found[k - 1]; }
            if (k < NEAR_LAMPS) { best[k] = worth; found[k] = light; }
        }
    }
    const int asks_walls = MEM8(a + DRAWN_AS) == 2;
    for (uint32_t k = 0; k < n && lit < most; ++k) {
        const uint32_t light = found[k], kind = MEM8(MEM32(light) + 0x1CA);
        const int sun = kind == 0x14, cone = kind == 8 || kind == 12;
        if (asks_walls && !lamp_reaches(level, a, light, sun)) continue;
        d3d_light *l = &to[lit++];
        memset(l, 0, sizeof *l);
        l->type = sun ? 3 : cone ? 2 : 1;
        for (int i = 0; i < 3; ++i) l->diffuse[i] = MEMF(light + 4 + 4 * i) * (sun ? .875f : cone ? .1f : .5f);
        if (sun || cone) memcpy(l->direction, GPTR(light + 0x20), 12);
        if (sun) continue;
        memcpy(l->position, GPTR(light + 0x14), 12);
        l->range = MEMF(light + 0x2C);
        if (cone) l->phi = 1.5707964f;
        const float x = l->position[0] - ball[0], y = l->position[1] - ball[1], z = l->position[2] - ball[2], d = sqrtf(x * x + y * y + z * z), reach = l->range;
        const float near = (d > ball[3] ? d - ball[3] : 0) + 1, far = (d + ball[3] < reach ? d + ball[3] : reach) - 1, at_near = 1 / shine(near / reach), at_far = 1 / shine(far / reach);
        const float even = at_near - (at_far - at_near) / (far - near) * near;
        l->attenuation[0] = even > 0 ? even : 0;
        l->attenuation[1] = (at_near - l->attenuation[0]) / near;
        l->diffuse[3] = 1;
    }
    return lit;
}
static uint32_t version = 0x40000000u;
/* ---- who can be seen
 * To pose a person takes 0.3 ms, and most of those in the direction of view stand behind walls. So the graphics chip is asked: after the world is drawn, a box around each of
 * them is drawn that changes nothing, and the chip counts its pixels that nothing hides. The answer is read three pictures later. Someone near, or not asked about, counts as
 * seen. A PC test sees everybody. */
#define ASKED 64u
#define NEAR_ENOUGH 250.f
static struct { uint32_t number; float at[3]; } ask[3][ASKED];
static uint32_t asks[3], ask_turn, ask_drawn[3];
static struct { uint32_t number, frame; } behind[1024];     /* by the number of the object: when it was last found hidden */
static uint32_t people_hidden;
static int can_be_seen(uint32_t number, const float *at, float distance2)
{
    if (distance2 < NEAR_ENOUGH * NEAR_ENOUGH || asks[ask_turn] == ASKED) return 1;
    ask[ask_turn][asks[ask_turn]].number = number;
    memcpy(ask[ask_turn][asks[ask_turn]++].at, at, 12);
    /* An older answer is from before the view turned away. */
    return behind[number & 1023].number != number || frame_number - behind[number & 1023].frame > 4;
}
#ifdef __vita__
/* On the second core, once all that hides is drawn. */
static void draw_asked(const float *v, const float *projection, const d3d_state *whole)
{
    static d3d_state s;
    static const uint16_t box[36] = {0, 1, 3, 0, 3, 2, 4, 6, 7, 4, 7, 5, 0, 4, 5, 0, 5, 1, 2, 3, 7, 2, 7, 6, 0, 2, 6, 0, 6, 4, 1, 5, 7, 1, 7, 3};
    memset(&s, 0, sizeof s);
    s.render[RS_ZENABLE] = 1; s.render[RS_ZFUNC] = 4; s.render[RS_CULL] = 1; s.render[RS_FILLMODE] = 3; s.render[RS_SHADEMODE] = 2;
    for (int i = 0; i < D3D_STAGES; ++i) {
        s.stage[i][TS_COLOROP] = s.stage[i][TS_ALPHAOP] = 1;
        for (int k = 0; k < 16; k += 5) s.texture_matrix[i][k] = 1;
    }
    s.layout.element[VR_POSITION].type = VT_FLOAT3; s.layout.element[VR_POSITION].present = 1;
    memcpy(s.view, v, 64); memcpy(s.projection, projection, 64);
    for (int k = 0; k < 16; k += 5) s.world[k] = 1;
    s.target = whole->target; s.depth = whole->depth; s.viewport = whole->viewport;
    s.version.shaders = s.version.vertex = s.version.fragment = s.version.layout = ++version;
    for (uint32_t i = 0; i < asks[ask_turn]; ++i) {
        float corner[8][3];
        const float *at = ask[ask_turn][i].at;
        for (int k = 0; k < 8; ++k) { corner[k][0] = at[0] + (k & 1 ? 70 : -70); corner[k][1] = at[1] + (k & 2 ? 70 : -70); corner[k][2] = at[2] + (k & 4 ? 100 : -90); }
        const d3d_draw d = {4, 12, 0, box, 2, (const uint8_t *)corner, 12, 0, 8};
        gpu_count(1, ask_turn * ASKED + i);
        gpu_draw(&s, &d);
    }
    gpu_count(0, 0);
    ask_drawn[ask_turn] = 1;
}
#endif
/* On the game's thread, before the next ones are asked about. */
static void read_asked(void)
{
    ask_turn = (ask_turn + 1) % 3;
    for (uint32_t i = 0; i < asks[ask_turn]; ++i) {
        const uint32_t number = ask[ask_turn][i].number;
        int seen_now = 1;
#ifdef __vita__
        seen_now = gpu_counted(ask_turn * ASKED + i) || !ask_drawn[ask_turn];       /* the game may have drawn that picture itself */
#endif
        if (!seen_now) { behind[number & 1023].number = number; behind[number & 1023].frame = frame_number; }
        else if (behind[number & 1023].number == number) behind[number & 1023].number = 0;
    }
    asks[ask_turn] = ask_drawn[ask_turn] = 0;
}
static uint32_t people_near, people_posed, people_worn, people_frames, people_late;
static uint64_t people_time, pose_time;
static void person_show(uint32_t a, uint32_t scene, const world_camera *c, int deep)
{
    static float matrix[16];
    static uint32_t size;
    const uint32_t mesh = MEM32(a + MESH), skins = MEM32(a + of.skins + 4), skin = skins && skins < 32 ? mix(9, GPTR(MEM32(a + of.skins)), skins) : 0;
    uint32_t b = 0;
    while (b < bodies && (body[b].mesh != mesh || body[b].skin != skin)) ++b;
    if (b < bodies && !body[b].passes && frame_number < body[b].try_at) { ++people_late; return; }      /* not known, and not to be learnt now: no pose is needed */
    g_ecx = mesh;
    const uint32_t instance = guest_call(method(mesh, INSTANCE), 1, (uint32_t[]){a}, 1);
    if (!instance || method(instance, POSE) != PERSON_POSE || (int32_t)MEM32(mesh + 0x1AC) <= 0) return;
    const uint64_t began = host_ticks_us();
    MEM32(instance + 0x19C) = 0;
    g_ecx = instance;
    guest_call(PERSON_POSE, 6, (uint32_t[]){a, scene, 0, 0, ADDRESS(&size), 0}, 1);
    g_ecx = instance;
    guest_call(method(instance, MESH_TO_WORLD), 1, (uint32_t[]){ADDRESS(matrix)}, 1);
    pose_time += host_ticks_us() - began;
    ++people_posed;
    MEMF(a + DRAWN_AT) = MEMF(MEM32(a + 0x80) + 0x2C4);
    const uint32_t count = MEM32(instance + 0xB4);
    const float *from = GPTR(MEM32(instance + 0xB0)), *v = c->view;
    float world[16], at[3];
    memcpy(world, matrix, 64);
    if (!count || seens == SEEN || bones_used + count > BONES) return;
    for (int k = 0; k < 3; ++k) at[k] = from[0] * world[k] + from[1] * world[4 + k] + from[2] * world[8 + k] + world[12 + k];
    const uint32_t lod = detail(a, mesh, instance, scene, at[0] * v[2] + at[1] * v[6] + at[2] * v[10] + v[14]);
    if (b == bodies && bodies < BODIES) { memset(&body[b], 0, sizeof body[b]); body[b].mesh = mesh; body[b].skin = skin; ++bodies; }
    if (b < BODIES && !body[b].passes) {
        uint32_t n = 0;
        ++people_late;
        while (n < body_learning && body_learnt[n].body != b) ++n;
        if (n == body_learning && n < LEARNT && frame_number >= body[b].try_at) {
            body_learnt[n].body = b; body_learnt[n].lod = lod; body_learnt[n].matched = 0;
            memcpy(body_learnt[n].world, world, 64);
            ++body_learning;
        }
    } else if (b < BODIES) {
        static uint32_t record[0x20];
        g_ecx = ADDRESS(record);
        guest_call(DRAWN_ACTOR, 1, &a, 1);
        const uint32_t color = record[0x74 / 4] >> 1 & 0x7F7F7F;                /* the lamps and this count twice for people */
        seen[seens].body = b; seen[seens].mesh = mesh; seen[seens].lod = shape_of(lod); seen[seens].count = count; seen[seens].ambient = color | 0xFF000000u;
        seen[seens].lamps = lamps_of(a, MEM32(a + 0x84), MEM32(scene + 0x1BC), (const float *)(const void *)&record[0x64 / 4], seen[seens].lamp);
        seen[seens].bones = bones_kept[bones_used];
        memcpy(seen[seens].bones, from, 48 * count);
        memcpy(seen[seens].world, world, 64);
        bones_used += count;
        if (seen[seens].lod != UNKNOWN) ++seens;
    }
    if (deep > 3) return;
    for (uint32_t i = 0; i < MEM32(a + ATTACHED + 4); ++i) {
        const uint32_t w = MEM32(MEM32(a + ATTACHED) + 4 * i), bone = w ? MEM32(w + ON_BONE) : 0;
        if (!bone || MEM8(w + 0x28) & 0x10) continue;
        MEM32(w + ON_BONE) = 0;                             /* or it would be refused, as in 9845EE60 */
        g_ecx = scene;
        const uint32_t may = guest_call(method(scene, FILTER), 1, &w, 1);
        MEM32(w + ON_BONE) = bone;
        if (!may) continue;
        g_ecx = mesh;
        if (!guest_call(HANG, 2, (uint32_t[]){a, w}, 1)) continue;
        ++people_worn;
        if (MEM8(w + DRAWN_AS) == 2 && MEM32(w + MESH)) { person_show(w, scene, c, deep + 1); continue; }
        if (MEM8(w + DRAWN_AS) != 8 || !MEM32(w + STATIC_MESH)) continue;
        uint32_t t = 0;
        while (t < things && thing[t].actor != w) ++t;
        if (t == things) { thing_new(w, 0); if (t == things) continue; }
        thing_look(&thing[t]);
        MEMF(w + DRAWN_AT) = MEMF(MEM32(w + 0x80) + 0x2C4);
        if (thing[t].model == UNKNOWN) thing_wanted(t);
        else if (shown_things < SHOWN) thing_show(&thing[t]);
    }
}
static uint32_t folk_next, folk_before, thing_next, thing_before;       /* how far the list of the level's actors was looked through */
static void people_copy(uint32_t level, const world_camera *c, uint32_t scene, const float *eye)
{
    const uint64_t began = host_ticks_us();
    const uint32_t list = MEM32(level + 0x2C), count = MEM32(level + 0x30), objects = MEM32(GOBJECTS), last = MEM32(GOBJECTS + 4);
    const float end = (c->fog.end > 0 ? c->fog.end : 65536) + 150;
    for (uint32_t i = folk_before && folk_before < count ? folk_before : folk_before ? count : 2; i < count; ++i) folk_new(MEM32(list + 4 * i));
    folk_before = count;
    for (uint32_t i = 0; i < 64; ++i) { if (++folk_next >= count) folk_next = 2; if (folk_next < count) folk_new(MEM32(list + 4 * folk_next)); }
    seens = bones_used = body_learning = 0;
    read_asked();
    for (uint32_t i = 0; i < folks; ++i) {
        const uint32_t a = folk[i];
        if (folk_number[i] >= last || MEM32(objects + 4 * folk_number[i]) != a || MEM32(a + of.gone) & of.gone_bit) {
            known[folk_number[i] >> 5] &= ~(1u << (folk_number[i] & 31));
            --folks; folk[i] = folk[folks]; folk_number[i] = folk_number[folks]; --i;
            continue;
        }
        if (MEM32(a + of.hidden) & of.hidden_bit || MEM8(a + DRAWN_AS) != 2 || !MEM32(a + MESH) || (MEM32(a + BASE) && MEM32(a + ON_BONE))) continue;
        const float x = MEMF(a + PLACE) - eye[0], y = MEMF(a + PLACE + 4) - eye[1], z = MEMF(a + PLACE + 8) - eye[2];
        if (x * x + y * y + z * z > end * end || !in_picture(c, x, y, z, 120)) continue;
        ++people_near;
        g_ecx = scene;
        if (!guest_call(method(scene, FILTER), 1, &a, 1)) continue;
        if (!can_be_seen(folk_number[i], GPTR(a + PLACE), x * x + y * y + z * z)) { ++people_hidden; continue; }
        person_show(a, scene, c, 0);
    }
    people_time += host_ticks_us() - began;
    if (++people_frames == 200) {
        host_log("WORLD lamps on people: %u lines asked in 100 frames, %u answers kept\n", (unsigned)lines_asked, (unsigned)lines_kept); lines_asked = lines_kept = 0;
        host_log("WORLD people: %u known, in 100 frames %u near, %u of them hidden, %u posed, %u things on bones, %u without a look; %u bodies, %u shapes; %u us a frame, %u of them to pose\n", (unsigned)folks, (unsigned)(people_near / 2), (unsigned)(people_hidden / 2),
                 (unsigned)(people_posed / 2), (unsigned)(people_worn / 2), (unsigned)(people_late / 2), (unsigned)bodies, (unsigned)shapes, (unsigned)(people_time / 200), (unsigned)(pose_time / 200));
        people_near = people_hidden = people_posed = people_worn = people_late = people_frames = 0; people_time = pose_time = 0;
    }
}
/* A draw of the game itself, with the matrix of a body that is waited for. */
static void body_draw(const d3d_state *s, const d3d_draw *d)
{
    static uint8_t look[HEAD] __attribute__((aligned(8)));
    uint32_t n = 0, k = 0, first = 0, q = 0;
    while (n < body_learning && memcmp(body_learnt[n].world, s->world, 64)) ++n;
    if (n == body_learning || d->primitive != 4) return;
    const uint32_t lod = body_learnt[n].lod, sections = MEM32(lod + 0x1C), count = MEM32(lod + 0x20), b = body_learnt[n].body;
    /* The indices of several meshes may share a buffer, so the first draw tells where this one's begin. */
    for (; k < count; first += 3 * MEM16(sections + 20 * k++ + 0x12))
        if (MEM16(sections + 20 * k + 0x12) == d->count && (!body_learnt[n].matched || first + body_learnt[n].start == d->first)) break;
    if (k == count) {
        host_log("WORLD a draw of a body that fits no section: %u triangles from %u on, its first section has %u, there are %u\n", (unsigned)d->count, (unsigned)d->first, count ? (unsigned)MEM16(sections + 0x12) : 0, (unsigned)count);
        return;
    }
    if (!body_learnt[n].matched) { body_learnt[n].matched = 1; body_learnt[n].start = d->first - first; }
    if (body[b].passes == PASSES) return;
    d3d_state *l = (d3d_state *)(void *)look;
    memcpy(look, s, HEAD);
    memset(l->view, 0, 64); memset(l->world, 0, 64); memset(l->projection, 0, 64);
    tidy(l, s);
    for (int i = 0; i < D3D_STREAMS; ++i) l->stream[i].buffer = NULL;
    l->indices = NULL; l->base_vertex = 0; l->render[RS_AMBIENT] = 0;
    const uint32_t lh = mix(77, look, HEAD / 4);
    while (q < looks && all->look_hash[q] != lh) ++q;
    if (q == looks) {
        if (looks == LOOKS) return;
        memcpy(all->look[q], look, HEAD); all->look_hash[looks++] = lh;
    }
    body[b].pass[body[b].passes].look = (uint16_t)q; body[b].pass[body[b].passes++].material = MEM16(sections + 20 * k);
}
static uint32_t body_waits(void) { return body_learning; }
static void bodies_learnt(void)
{
    if (!body_learning) return;
    uint32_t got = 0, draws_got = 0;
    for (uint32_t n = 0; n < body_learning; ++n) {
        const uint32_t b = body_learnt[n].body;
        got += body[b].passes != 0; draws_got += body[b].passes;
        if (!body[b].passes) {
            char name[64];
            object_name(name, body[b].mesh);
            host_log("WORLD not learnt: body %s, try %u, at %.0f %.0f %.0f\n", name, (unsigned)body[b].tries + 1, (double)body_learnt[n].world[12], (double)body_learnt[n].world[13], (double)body_learnt[n].world[14]);
            ++body[b].tries; body[b].try_at = frame_number + (30u << (body[b].tries < 6 ? body[b].tries : 6)); }
    }
    host_log("WORLD frame %u: %u of %u bodies learnt, with %u draws; %u bodies, %u looks\n", (unsigned)frame_number, (unsigned)got, (unsigned)body_learning, (unsigned)draws_got, (unsigned)bodies, (unsigned)looks);
    body_learning = 0;
}
/* ---- textures that move by themselves, as clouds
 * The engine gives such a texture a matrix made of the time by a material around it (UTexModifier.GetMatrix). When a look is new, its matrix is held against those of all
 * such materials at that moment; the one with the same matrix makes it anew for each frame. */
#define MOVES 128u
#define GET_MATRIX 0x90u
static const uint32_t moving_kinds[3] = {0x9856CA6Cu, 0x9856C844u, 0x9856C8FCu};      /* the methods of UTexPanner, UTexOscillator, UTexRotator */
static struct { uint32_t object, number; float now[16], past[3][16]; } moves[MOVES];
static uint32_t moves_found, moves_known, looks_asked;
static uint8_t look_move[LOOKS], look_stage[LOOKS];     /* 1 + number of the move; and the stage it is for */
static int moves_kind(uint32_t object)
{
    const uint32_t methods = MEM32(object);
    return methods == moving_kinds[0] || methods == moving_kinds[1] || methods == moving_kinds[2];
}
static void moves_now(uint32_t level)
{
    const uint32_t objects = MEM32(GOBJECTS), last = MEM32(GOBJECTS + 4), actor = MEM32(MEM32(level + 0x2C)), info = actor ? MEM32(actor + 0x80) : 0;
    if (!moves_found) {
        moves_found = 1;
        for (uint32_t i = 0; i < last && moves_known < MOVES; ++i) {
            const uint32_t o = MEM32(objects + 4 * i);
            if (o && moves_kind(o)) { moves[moves_known].object = o; moves[moves_known++].number = i; }
        }
    }
    if (!info) return;
    float time = MEMF(info + 0x2C4);
    uint32_t word;
    memcpy(&word, &time, 4);
    for (uint32_t i = 0; i < moves_known; ++i) {
        const uint32_t o = moves[i].object;
        if (moves[i].number >= last || MEM32(objects + 4 * moves[i].number) != o || !moves_kind(o)) continue;
        g_ecx = o;
        const uint32_t m = guest_call(MEM32(MEM32(o) + GET_MATRIX), 1, &word, 1);
        memmove(moves[i].past[1], moves[i].past[0], 128);            /* the second core may be a picture behind while the level is collected */
        memcpy(moves[i].past[0], moves[i].now, 64);
        if (m) memcpy(moves[i].now, GPTR(m), 64);
    }
}
/* For the looks that came since the last time, in the frame they came in. */
static void moves_match(void)
{
    for (; looks_asked < looks; ++looks_asked) {
        const d3d_state *l = (const d3d_state *)(const void *)all->look[looks_asked];
        for (int stage = 0; stage < D3D_STAGES && !look_move[looks_asked]; ++stage) {
            const float *m = l->texture_matrix[stage];
            static const float still[6] = {1, 0, 0, 1, 0, 0};
            const float has[6] = {m[0], m[1], m[4], m[5], m[8], m[9]};
            if (!l->stage[stage][TS_TRANSFORM] || l->stage[stage][TS_TEXCOORD] >> 16 || !memcmp(has, still, sizeof has)) continue;
            float best = 1e-6f;
            for (uint32_t t = 0; t < 4 * moves_known; ++t) {
                const uint32_t i = t / 4;
                const float *n = t % 4 ? moves[i].past[t % 4 - 1] : moves[i].now, is[6] = {n[0], n[1], n[4], n[5], n[8], n[9]};
                float off = 0;
                for (int k = 0; k < 6; ++k) if (fabsf(is[k] - has[k]) > off) off = fabsf(is[k] - has[k]);
                if (off < best) { best = off; look_move[looks_asked] = (uint8_t)(i + 1); look_stage[looks_asked] = (uint8_t)stage; }
            }
            host_log("WORLD look %u moves its texture: %g %g, made by %d of %u (off by %g)\n", (unsigned)looks_asked, (double)m[8], (double)m[9], look_move[looks_asked] - 1, (unsigned)moves_known, (double)best);
        }
    }
}
/* What the second core will draw of them. */
static void things_copy(uint32_t level, const world_camera *c, uint32_t scene)
{
    static uint32_t frames, looked, without, copied;
    static uint64_t time;
    const uint64_t began = host_ticks_us();
    const uint32_t list = MEM32(level + 0x2C), count = MEM32(level + 0x30), objects = MEM32(GOBJECTS), last = MEM32(GOBJECTS + 4);
    const float *v = c->view, end = c->fog.end > 0 ? c->fog.end : 65536;
    float eye[3];
    for (int k = 0; k < 3; ++k) eye[k] = -(v[12] * v[4 * k] + v[13] * v[4 * k + 1] + v[14] * v[4 * k + 2]);
    /* new ones come at the end of the list; a part of the rest is looked through in each frame, for those that got a mesh later */
    for (uint32_t i = thing_before < count ? thing_before : count; i < count; ++i) { thing_new(MEM32(list + 4 * i), 0); puff_new(MEM32(list + 4 * i)); glow_new(MEM32(list + 4 * i)); }
    thing_before = count;
    for (uint32_t i = 0; i < 64; ++i) { if (++thing_next >= count) thing_next = 2; if (thing_next < count) { thing_new(MEM32(list + 4 * thing_next), 0); puff_new(MEM32(list + 4 * thing_next)); glow_new(MEM32(list + 4 * thing_next)); } }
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
            ++without;
            if (in_picture(c, x, y, z, 0)) thing_wanted(i);
            continue;
        }
        if (shown_things == SHOWN) break;
        thing_show(t);
    }
    people_copy(level, c, scene, eye);
    qsort(shown, shown_things, sizeof *shown, by_model);
    copied += shown_things;
    time += host_ticks_us() - began;
    if (++frames == 200) {
        host_log("WORLD objects: %u known, %u near, %u written down, %u without a model, in %u us a frame\n", (unsigned)things, (unsigned)(looked / 200), (unsigned)(copied / 200), (unsigned)(without / 200), (unsigned)(time / 200));
        frames = looked = without = copied = 0; time = 0;
    }
}
/* ---- smoke, blood, fire and other particles
 * The game draws them itself, over the world from here and before weapon and HUD, each as its scene would (984788xx, 98476FF0): the farthest first. The world on the
 * screen was drawn with the camera of the update before, so they are placed with that one. */
#define PUFFS 512u
#define SPRITE 1u
#define PARTICLES 10u
#define FLUID 12u
#define OBJECT_DRAW 0x9822113Bu             /* FDynamicActor.(scene, lights, renderer) */
#define SET_TRANSFORM 0x38u                 /* methods of the renderer: (which, matrix) */
#define SET_CULLING 0x1Cu
static struct { uint32_t actor, number; } puff[PUFFS];
static int is_puff(uint32_t a) { const uint32_t as = MEM8(a + DRAWN_AS); return as == PARTICLES || as == SPRITE || as == FLUID; }
static void puff_new(uint32_t a)
{
    if (!a || !is_puff(a) || puffs == PUFFS) return;
    if (MEM8(a + DRAWN_AS) == SPRITE && MEM32(a + of.hidden) & of.hidden_bit) return;       /* hundreds that only the editor shows: lamps, places to walk to */
    const uint32_t number = MEM32(a + 4);
    for (uint32_t i = 0; i < puffs; ++i) if (puff[i].number == number) { puff[i].actor = a; return; }
    puff[puffs].actor = a; puff[puffs++].number = number;
}
/* The glow around lamps. While the game walks through a scene it puts lamps in view on a list (98475A8B); at the end of the scene one function asks which of them the
 * eye sees, lets the glows come and go softly, and draws them. Here the list is filled from the lamps of the level that have a glow. */
#define GLOWS 0x9884E480u
#define GLOW_ADD 0x982231FCu                /* GLOWS.(lamp) */
#define GLOW_DRAW 0x9822303Fu               /* GLOWS.(scene, renderer) */
#define HAS_GLOW 0x1DCu                     /* bit 4 */
#define GLOW_SKINS 0x17Cu
#define GLOW_LIMITED 0x1D4u                 /* 0: seen from everywhere, else only within the lamp's radius */
#define RADIUS 0x70u                        /* AActor's method */
static struct { uint32_t actor, number; } lamp_glow[256];
static void glow_new(uint32_t a)
{
    if (!a || !(MEM8(a + HAS_GLOW) & 4) || !MEM32(a + GLOW_SKINS) || lamp_glows == 256) return;
    for (uint32_t i = 0; i < lamp_glows; ++i) if (lamp_glow[i].actor == a) return;
    lamp_glow[lamp_glows].actor = a; lamp_glow[lamp_glows++].number = MEM32(a + 4);
}
static uint32_t glows_add(uint32_t scene, const world_camera *c)
{
    const uint32_t objects = MEM32(GOBJECTS), last = MEM32(GOBJECTS + 4);
    const float *eye = (const float *)GPTR(scene + 0x190);
    uint32_t n = 0;
    for (uint32_t i = 0; i < lamp_glows; ++i) {
        const uint32_t a = lamp_glow[i].actor;
        if (lamp_glow[i].number >= last || MEM32(objects + 4 * lamp_glow[i].number) != a || MEM32(a + of.gone) & of.gone_bit) { lamp_glow[i--] = lamp_glow[--lamp_glows]; continue; }
        const float x = MEMF(a + PLACE) - eye[0], y = MEMF(a + PLACE + 4) - eye[1], z = MEMF(a + PLACE + 8) - eye[2], far = x * x + y * y + z * z;
        if (!(MEM8(a + HAS_GLOW) & 4) || !in_picture(c, x, y, z, 0)) continue;
        if (MEMF(a + GLOW_LIMITED) != 0) {
            g_ecx = a;
            guest_call(method(a, RADIUS), 0, NULL, 1);
            const float radius = (float)st_pop();
            if (far >= radius * radius) continue;
        }
        if (n++ == 64) break;
        g_ecx = GLOWS;
        guest_call(GLOW_ADD, 1, &a, 1);
    }
    return n;
}
static void camera_set(uint32_t to, uint32_t which, const float *matrix)
{
    uint32_t a[17] = {which};
    memcpy(a + 1, matrix, 64);
    g_ecx = to;
    guest_call(MEM32(MEM32(to) + SET_TRANSFORM), 17, a, 1);
}
/* ---- marks of bullets, splashes of blood, and light or shadow thrown on walls: projectors
 * A projector hands a note (FProjectorRenderInfo) to each part of a wall, each object and each part of the ground that it falls on. The game draws the notes when it walks
 * through a scene. Here the three functions that hand them out tell who has some, and the game's own functions draw them, over the world from here and before the smoke.
 * People with notes are counted only. */
#define MARK_ALIVE 0x98419760u              /* note.(): 0 once its time is over; it is then to be taken off the list, as this has let go of it */
#define MARK_MATERIAL 0x98454860u           /* note.(scene, material below) */
#define MARK_WALLS 0x98464020u              /* FBspProjectorDrawList.Render(scene, renderer) */
#define MARK_MESH 0x9846DE70u               /* (mesh, section, material, renderer), the caller cleans up */
#define NODE_MARKS 0x84u                    /* of a wall's part, 16 bytes each: the note, and a list of corners if it was cut to size */
#define ACTOR_MARKS 0x13Cu                  /* the notes */
#define GROUND_MARKS 0x80u                  /* of a part of the ground, 0x2C bytes each */
#define SET_LIGHTING 0x24u                  /* methods of the renderer */
#define SET_MATERIAL 0x3Cu
#define SET_STREAMS 0x4Cu
#define SET_INDICES 0x54u
#define SET_NEW_INDICES 0x58u
#define DRAW_PART 0x5Cu
#define MARKED 512u
static struct { uint32_t model, node; } wall_marked[MARKED];
static struct { uint32_t actor, number; } actor_marked[MARKED];
static uint32_t ground_marked[MARKED], walls_marked, actors_marked, grounds_marked;
void __real_sub_98417890(void);
void __real_sub_9847F3B0(void);
void __real_sub_984D7340(void);
void __wrap_sub_98417890(void);
void __wrap_sub_9847F3B0(void);
void __wrap_sub_984D7340(void);
void __wrap_sub_98417890(void)              /* UModel.AttachProjector(part, note, planes) */
{
    const uint32_t model = g_ecx, node = MEM32(g_esp + 4);
    uint32_t i = 0;
    while (i < walls_marked && (wall_marked[i].node != node || wall_marked[i].model != model)) ++i;
    if (i == walls_marked && i < MARKED) { wall_marked[i].model = model; wall_marked[i].node = node; ++walls_marked; }
    __real_sub_98417890();
}
void __wrap_sub_9847F3B0(void)              /* AActor.AttachProjector(projector) */
{
    const uint32_t a = g_ecx;
    uint32_t i = 0;
    while (i < actors_marked && actor_marked[i].actor != a) ++i;
    if (i < MARKED) { actor_marked[i].actor = a; actor_marked[i].number = MEM32(a + 4); if (i == actors_marked) ++actors_marked; }
    __real_sub_9847F3B0();
}
void __wrap_sub_984D7340(void)              /* UTerrainSector.AttachProjector(projector, note) */
{
    const uint32_t part = g_ecx;
    uint32_t i = 0;
    while (i < grounds_marked && ground_marked[i] != part) ++i;
    if (i == grounds_marked && i < MARKED) ground_marked[grounds_marked++] = part;
    __real_sub_984D7340();
}
/* Takes the notes whose time is over off a list, and says how many are left. */
static uint32_t marks_left(uint32_t list, uint32_t size, uint32_t take_off)
{
    for (uint32_t i = 0; i < MEM32(list + 4);) {
        g_ecx = MEM32(MEM32(list) + size * i);
        if (guest_call(MARK_ALIVE, 0, NULL, 1)) { ++i; continue; }
        g_ecx = list;
        guest_call(take_off, 2, (uint32_t[]){i, 1}, 1);
    }
    return MEM32(list + 4);
}
static uint32_t ask_renderer(uint32_t to, uint32_t which, uint32_t count, const uint32_t *args)
{
    g_ecx = to;
    return guest_call(MEM32(MEM32(to) + which), count, args, 1);
}
static int ball_in_view(const world_camera *c, const float *ball)
{
    const float *v = c->view, r = ball[3], a = c->projection[0], b = c->projection[5], end = c->fog.end > 0 ? c->fog.end : 65536;
    const float depth = ball[0] * v[2] + ball[1] * v[6] + ball[2] * v[10] + v[14];
    const float side = fabsf(ball[0] * v[0] + ball[1] * v[4] + ball[2] * v[8] + v[12]), up = fabsf(ball[0] * v[1] + ball[1] * v[5] + ball[2] * v[9] + v[13]);
    return depth >= -r && depth <= end + r && side * a - depth <= r * sqrtf(a * a + 1) && up * b - depth <= r * sqrtf(b * b + 1);
}
static void marks_on_walls(uint32_t scene, uint32_t to, const world_camera *c, uint32_t *drawn)
{
    enum { LISTS = 32, PARTS = 64 };
    /* FBspProjectorDrawList: model, section, number of parts, triangles, parts, note, their places in the lists, whether they are cut to size */
    static uint32_t list[LISTS][8] __attribute__((aligned(16))), part[LISTS][PARTS], place[LISTS][PARTS];
    const uint32_t model = MEM32(scene + 0x1BC);
    uint32_t lists = 0;
    for (uint32_t i = 0; i < walls_marked; ++i) {
        if (wall_marked[i].model != model) continue;
        const uint32_t node = MEM32(model + 0x58) + 0x90 * wall_marked[i].node;
        if (!marks_left(node + NODE_MARKS, 16, 0x98227D65u)) { wall_marked[i--] = wall_marked[--walls_marked]; continue; }
        if (MEM32(node + 0x7C) == UINT32_MAX || !ball_in_view(c, (const float *)GPTR(node + 0x44))) continue;
        for (uint32_t k = 0; k < MEM32(node + NODE_MARKS + 4); ++k) {
            const uint32_t mark = MEM32(node + NODE_MARKS) + 16 * k, cut = (int32_t)MEM32(mark + 8) > 0, section = MEM32(node + 0x78);
            const uint32_t triangles = cut ? MEM32(mark + 8) - 2 : MEM8(node + 0x6E) - 2u;
            uint32_t n = 0;
            while (n < lists && (list[n][1] != section || list[n][5] != MEM32(mark) || list[n][7] != cut || list[n][2] == PARTS)) ++n;
            if (n == LISTS) continue;
            if (n == lists) {
                ++lists;
                list[n][0] = model; list[n][1] = section; list[n][2] = list[n][3] = 0; list[n][4] = ADDRESS(part[n]); list[n][5] = MEM32(mark); list[n][6] = ADDRESS(place[n]); list[n][7] = cut;
            }
            part[n][list[n][2]] = wall_marked[i].node; place[n][list[n][2]++] = mark; list[n][3] += triangles;
        }
    }
    for (uint32_t n = 0; n < lists; ++n) { g_ecx = ADDRESS(list[n]); guest_call(MARK_WALLS, 2, (uint32_t[]){scene, to}, 1); }
    *drawn += lists;
}
static void marks_on_things(uint32_t scene, uint32_t to, const world_camera *c, uint32_t *drawn, uint32_t *people)
{
    static uint32_t record[0x24] __attribute__((aligned(16))), stream[8];
    static const uint32_t dark[9];
    const uint32_t objects = MEM32(GOBJECTS), last = MEM32(GOBJECTS + 4);
    for (uint32_t i = 0; i < actors_marked; ++i) {
        const uint32_t a = actor_marked[i].actor;
        if (actor_marked[i].number >= last || MEM32(objects + 4 * actor_marked[i].number) != a || MEM32(a + of.gone) & of.gone_bit || !marks_left(a + ACTOR_MARKS, 4, 0x982F72C0u)) {
            actor_marked[i--] = actor_marked[--actors_marked]; continue; }
        const uint32_t mesh = MEM32(a + STATIC_MESH);
        if (MEM32(a + of.hidden) & of.hidden_bit) continue;
        if (MEM8(a + DRAWN_AS) != 8 || !mesh) { ++*people; continue; }
        g_ecx = ADDRESS(record);
        guest_call(DRAWN_ACTOR, 1, &a, 1);
        if (!MEM32(mesh + 0x68) || !ball_in_view(c, (const float *)(const void *)&record[0x64 / 4])) continue;
        ask_renderer(to, 0, 0, NULL);
        ask_renderer(to, SET_CULLING, 1, (uint32_t[]){0.0f > MEMF(scene + 0x1B4) * MEMF(ADDRESS(record) + 0x44)});
        camera_set(to, 0, (const float *)(const void *)&record[1]);
        uint32_t n = 0;
        stream[n++] = mesh + 0x60;
        stream[n++] = MEM32(mesh + 0x128) ? mesh + 0x7C : mesh + 0x98;
        for (uint32_t k = 0; k < MEM32(mesh + 0xB8) && n < 4; ++k) stream[n++] = MEM32(mesh + 0xB4) + 32 * k;
        ask_renderer(to, SET_STREAMS, 3, (uint32_t[]){0, ADDRESS(stream), n});
        ask_renderer(to, SET_INDICES, 2, (uint32_t[]){mesh + 0xC0, 0});
        for (uint32_t k = 0; k < MEM32(a + ACTOR_MARKS + 4); ++k) for (uint32_t s = 0; s < MEM32(mesh + 0x58); ++s) {
            if (!MEM16(MEM32(mesh + 0x54) + 20 * s + 0x10)) continue;
            g_ecx = a;
            uint32_t below = guest_call(MEM32(MEM32(a) + 0x98), 1, &s, 1);
            if (!below) below = MEM32(MEM32(mesh + 0xF8) + 12 * s);
            if (!below) continue;
            ask_renderer(to, SET_LIGHTING, 9, dark);
            g_ecx = MEM32(MEM32(a + ACTOR_MARKS) + 4 * k);
            const uint32_t material = guest_call(MARK_MATERIAL, 2, (uint32_t[]){scene, below}, 1);
            guest_call(MARK_MESH, 4, (uint32_t[]){mesh, s, material, to}, 0);
            ++*drawn;
        }
        ask_renderer(to, 4, 0, NULL);
    }
}
static void marks_on_ground(uint32_t scene, uint32_t to, const world_camera *c, uint32_t *drawn)
{
    static uint32_t stream;
    static const uint32_t dark[9];
    for (uint32_t i = 0; i < grounds_marked; ++i) {
        const uint32_t part = ground_marked[i];
        if (!marks_left(part + GROUND_MARKS, 0x2C, 0x98383950u)) { ground_marked[i--] = ground_marked[--grounds_marked]; continue; }
        const float *box = (const float *)GPTR(part + 0x44);
        float ball[4], r = 0;
        for (int k = 0; k < 3; ++k) { const float half = (box[3 + k] - box[k]) * .5f; ball[k] = (box[k] + box[3 + k]) * .5f; r += half * half; }
        ball[3] = sqrtf(r);
        if (!ball_in_view(c, ball)) continue;
        ask_renderer(to, 0, 0, NULL);
        stream = MEM32(MEM32(part + 0x40) + 0x1268) + 0x1C * MEM32(part + 0x8C);
        for (uint32_t k = 0; k < MEM32(part + GROUND_MARKS + 4); ++k) {
            const uint32_t mark = MEM32(part + GROUND_MARKS) + 0x2C * k;
            if (!MEM32(mark + 0x20)) continue;
            ask_renderer(to, SET_STREAMS, 3, (uint32_t[]){0, ADDRESS(&stream), 1});
            ask_renderer(to, SET_LIGHTING, 9, dark);
            g_ecx = MEM32(mark);
            const uint32_t material = guest_call(MARK_MATERIAL, 2, (uint32_t[]){scene, 0}, 1);
            ask_renderer(to, SET_MATERIAL, 4, (uint32_t[]){material, 0, 0, 0});
            const uint32_t first = ask_renderer(to, SET_NEW_INDICES, 2, (uint32_t[]){mark + 4, 0});
            ask_renderer(to, DRAW_PART, 5, (uint32_t[]){0, first, MEM32(mark + 0x20), MEM32(mark + 0x24), MEM32(mark + 0x28)});
            ++*drawn;
        }
        ask_renderer(to, 4, 0, NULL);
    }
}
static void marks_show(uint32_t scene, uint32_t to, const world_camera *c)
{
    static const float still[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    static uint32_t frames, drawn[3], people;
    static uint64_t time;
    const uint64_t began = host_ticks_us();
    camera_set(to, 0, still);
    marks_on_walls(scene, to, c, &drawn[0]);
    marks_on_things(scene, to, c, &drawn[1], &people);
    marks_on_ground(scene, to, c, &drawn[2]);
    time += host_ticks_us() - began;
    ++frames;
#ifdef __vita__
    if (frames < 200) return;
#endif
    host_log("WORLD marks: on %u walls, %u objects, %u parts of the ground; in %u frames %u, %u and %u draws, %u on people left out; %u us a frame\n", (unsigned)walls_marked, (unsigned)actors_marked,
             (unsigned)grounds_marked, (unsigned)frames, (unsigned)drawn[0], (unsigned)drawn[1], (unsigned)drawn[2], (unsigned)people, (unsigned)(time / frames));
    frames = drawn[0] = drawn[1] = drawn[2] = people = 0; time = 0;
}
void world_test_particles(uint32_t scene, uint32_t to, const world_camera *c)
{
    static uint32_t record[256][0x24] __attribute__((aligned(16)));
    static uint32_t frames, drawn, most, lamps_added;
    static uint64_t time;
    const uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx, objects = MEM32(GOBJECTS), last = MEM32(GOBJECTS + 4);
    const uint64_t began = host_ticks_us();
    struct { float depth; uint32_t record; } list[256], x;
    const float *v = c->view, end = c->fog.end > 0 ? c->fog.end : 65536;
    uint32_t n = 0;
    for (uint32_t i = 0; i < puffs && n < 256; ++i) {
        const uint32_t a = puff[i].actor;
        if (puff[i].number >= last || MEM32(objects + 4 * puff[i].number) != a || MEM32(a + of.gone) & of.gone_bit) { puff[i--] = puff[--puffs]; continue; }
        if (MEM32(a + of.hidden) & of.hidden_bit || !is_puff(a)) continue;
        g_ecx = scene;
        if (!guest_call(method(scene, FILTER), 1, &a, 1)) continue;
        g_ecx = ADDRESS(record[n]);
        guest_call(DRAWN_ACTOR, 1, &a, 1);
        const float *ball = (const float *)(const void *)&record[n][0x64 / 4];
        const float depth = ball[0] * v[2] + ball[1] * v[6] + ball[2] * v[10] + v[14];
        if (depth - ball[3] > end || depth + ball[3] < 0) continue;
        list[n].depth = depth; list[n].record = ADDRESS(record[n]); ++n;
    }
    for (uint32_t i = 1; i < n; ++i) { uint32_t k = i; for (x = list[i]; k && list[k - 1].depth < x.depth; --k) list[k] = list[k - 1]; list[k] = x; }
    {
        g_ecx = to; guest_call(MEM32(MEM32(to)), 0, NULL, 1);
        camera_set(to, 1, c->view); camera_set(to, 2, c->projection);
        marks_show(scene, to, c);
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t turned = 0.0f > MEMF(scene + 0x1B4) * MEMF(list[i].record + 0x44), a[3] = {scene, 0, to};
            g_ecx = to; guest_call(MEM32(MEM32(to)), 0, NULL, 1);
            g_ecx = to; guest_call(MEM32(MEM32(to) + SET_CULLING), 1, &turned, 1);
            g_ecx = list[i].record; guest_call(OBJECT_DRAW, 3, a, 1);
            g_ecx = to; guest_call(MEM32(MEM32(to) + 4), 0, NULL, 1);
        }
#ifndef __vita__
        MEM32(GLOWS + 0x410) = 0;           /* the game's own scene of this frame has filled the list */
        for (uint32_t i = 0; i < 64; ++i) MEM32(GLOWS + 0x304 + 4 * i) = 0;
#endif
        const uint32_t glowing = glows_add(scene, c), a[2] = {scene, to};
#ifndef __vita__
        host_log("WORLD %u of %u lamps have their glow in the picture\n", (unsigned)glowing, (unsigned)lamp_glows);
#endif
        lamps_added += glowing;
        g_ecx = to; guest_call(MEM32(MEM32(to)), 0, NULL, 1);
        g_ecx = GLOWS; guest_call(GLOW_DRAW, 2, a, 1);      /* also without a lamp in view: glows fade */
        g_ecx = to; guest_call(MEM32(MEM32(to) + 4), 0, NULL, 1);
        g_ecx = to; guest_call(MEM32(MEM32(to) + 4), 0, NULL, 1);
    }
#ifndef __vita__
    uint32_t near = 0;
    for (uint32_t i = 0; i < puffs; ++i) near += !(MEM32(puff[i].actor + of.hidden) & of.hidden_bit);
    host_log("WORLD particles: %u known, %u not hidden, %u drawn; camera %g %g %g\n", (unsigned)puffs, (unsigned)near, (unsigned)n, (double)v[12], (double)v[13], (double)v[14]);
#endif
    g_eax = eax; g_ecx = ecx; g_edx = edx;
    drawn += n; time += host_ticks_us() - began;
    if (n > most) most = n;
    if (++frames == 200) { host_log("WORLD particles: %u known, %u drawn a frame, at most %u, %u of %u glows, in %u us\n", (unsigned)puffs, (unsigned)(drawn / 200), (unsigned)most, (unsigned)(lamps_added / 200), (unsigned)lamp_glows, (unsigned)(time / 200)); frames = drawn = most = lamps_added = 0; time = 0; }
}
/* "do poses N": where some bones of the nearest people were in the last drawing, by whichever way it was drawn, for so many frames; to find jumps. */
int world_test_poses;
void world_test_poses_note(void)
{
    if (world_test_poses <= 0 || !level_noted) return;
    --world_test_poses;
    const uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx, objects = MEM32(GOBJECTS), last = MEM32(GOBJECTS + 4);
    uint32_t told = 0;
    for (uint32_t i = 0; i < folks && told < 6; ++i) {
        const uint32_t a = folk[i];
        if (folk_number[i] >= last || MEM32(objects + 4 * folk_number[i]) != a || MEM8(a + DRAWN_AS) != 2 || !MEM32(a + MESH) || (MEM32(a + BASE) && MEM32(a + ON_BONE))) continue;
        const float now = MEMF(MEM32(a + 0x80) + 0x2C4);
        if (now - MEMF(a + DRAWN_AT) > .1f) continue;
        g_ecx = MEM32(a + MESH);
        const uint32_t instance = guest_call(method(MEM32(a + MESH), INSTANCE), 1, (uint32_t[]){a}, 1);
        if (!instance || method(instance, POSE) != PERSON_POSE || MEM32(instance + 0xB4) < 10) continue;
        const float *b = GPTR(MEM32(instance + 0xB0));
        ++told;
        host_log("POSE %u %.4f bones %.2f %.2f %.2f, %.2f %.2f %.2f at %.1f %.1f %.1f\n", (unsigned)folk_number[i], (double)now, (double)b[0], (double)b[1], (double)b[2], (double)b[108], (double)b[109], (double)b[110],
                 (double)MEMF(a + PLACE), (double)MEMF(a + PLACE + 4), (double)MEMF(a + PLACE + 8));
    }
    g_eax = eax; g_ecx = ecx; g_edx = edx;
}
/* Whether the game draws projectors itself (a bit of the player's ShowFlags). Not while our renderer learns the level or an object from its draws: they would be taken for
 * fixed parts, be drawn twice and never go away. */
void world_test_marks_drawn(uint32_t scene, int yes)
{
    const uint32_t flags = MEM32(MEM32(scene + 4) + 0x30) + 0x3F8;
    MEM32(flags) = yes ? MEM32(flags) | 0x10000000u : MEM32(flags) & ~0x10000000u;
}
/* For the game's thread, before each drawing of the main scene. */
void world_test_scene(world_camera *c, uint32_t scene)
{
    const uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx, level = MEM32(MEM32(MEM32(MEM32(scene + 4) + 0x30) + 0x80) + 0x84);
    if (!ready && !things_noted) things_note(level);         /* whether this is the frame that shows the whole level, only the second core knows */
    world_camera_of(c, scene);
    moves_now(level);
    if (ready && pieces) things_copy(level, c, scene);
    g_eax = eax; g_ecx = ecx; g_edx = edx;
}

#ifdef __vita__
static void drawing_ends(void);
#else
/* For tools/ready_shaders.py: every look of the level as it will be drawn from here, also where nobody goes in the test. With P2_KEYS a draw only notes its shaders. */
static void note_look(uint32_t look, uint32_t lit)
{
    static d3d_state s;
    const d3d_draw d = {.primitive = 4};
    memset(&s, 0, sizeof s);
    memcpy(&s, all->look[look], HEAD);
    for (uint32_t q = 0; lit && q < all->lit[lit - 1].count; ++q) { s.light_on[q] = 1; s.light[q] = all->lit[lit - 1].lamp[q]; }
    gpu_draw(&s, &d);
}
static void note_keys(void)
{
    for (uint32_t i = 0; i < pieces; ++i) note_look(all->piece[i].look, 0);
    for (uint32_t i = 0; i < things; ++i) {
        if (thing[i].model == UNKNOWN) continue;
        for (uint32_t k = 0; k < model[thing[i].model].count; ++k) note_look(all->piece[model_piece[model[thing[i].model].first + k]].look, thing[i].lit);
    }
}
#endif
static void frame_over(void)
{
    if (!ready && all && precached && pieces) {
        uint32_t triangles = 0;
        drop_repeated();
        cut_walls();
        for (uint32_t i = 0; i < pieces; ++i) { all->order[i] = (uint16_t)i; triangles += all->piece[i].count; }
        qsort(all->order, pieces, sizeof *all->order, by_look);
        lay_out();
        fixed_pieces = pieces;
        walls_stay();
        for (split = 0; split < pieces && rank_of(&all->piece[split]) <= 50; ++split) { }
        things_find_models();
        moves_match();
        ready = 1;
        uint32_t most = 0;                  /* the fog's color of the level: the one of what hides */
        for (uint32_t i = 0; i < looks; ++i) {
            const d3d_state *l = (const d3d_state *)(const void *)all->look[i];
            uint32_t n = 0;
            if (l->render[RS_ALPHABLEND] || !l->render[RS_FOG]) continue;
            for (uint32_t k = 0; k < pieces; ++k) n += all->piece[k].look == i;
            if (n > most) { most = n; fog_color = l->render[RS_FOGCOLOR]; }
        }
        host_log("WORLD %u textures\n", (unsigned)textures);
        host_log("WORLD %u pieces with %u triangles, %u looks, %u places from %u draws in %u ms; %u KB and %u KB of indices\n", (unsigned)pieces, (unsigned)triangles, (unsigned)looks,
                 (unsigned)places, (unsigned)draws, (unsigned)(collecting / 1000), (unsigned)(sizeof *all >> 10), (unsigned)(own_used >> 10));
        host_log("WORLD left out: %u without buffers, %u changing, %u seen before, %u without room\n", (unsigned)left_out[0], (unsigned)left_out[1], (unsigned)left_out[2], (unsigned)left_out[3]);
    } else if (!ready && all) {
        memset(all->table, 0, sizeof all->table);
        pieces = looks = places = own_used = lits = 0;
    }
#ifndef __vita__
    if (precached && ready && getenv("P2_KEYS")) note_keys();
#endif
    if (precached) textures_taken_back();
    precached = 0;
    if (!ready) { things = things_noted = folks = puffs = lamp_glows = 0; memset(known, 0, sizeof known); }
    draws = 0;
}

/* The level is about to go, and its buffers, textures and objects with it: nothing of them may be used again. The next level is collected like the first. For the game's
 * thread, when the renderer's has nothing left to do. */
void world_test_forget(void)
{
#ifdef __vita__
    drawing_ends();
#endif
    if (ready) host_log("WORLD the level goes: %u pieces, %u looks, %u objects, %u models, %u bodies, %u shapes, %u textures\n", (unsigned)pieces, (unsigned)looks, (unsigned)things, (unsigned)models, (unsigned)bodies, (unsigned)shapes, (unsigned)textures);
    textures_taken_back();
    for (uint32_t i = fixed_pieces; all && i < pieces; ++i) if (all->piece[i].copied) { gpu_buffer_free(all->piece[i].indices); free(all->piece[i].indices); }
    for (uint32_t i = 0; i < shapes; ++i) gpu_buffer_free(&shape[i].indices);
    memset(shape, 0, sizeof shape);
    walls_marked = actors_marked = grounds_marked = 0;
    if (all) memset(all, 0, sizeof *all);
    pieces = looks = fixed_pieces = places = lits = own_used = draws = ready = laid_count = split = 0;
    unseen_left_out = collecting_materials = precached = 0;
    collecting = 0; fog_color = 0;
    memset(left_out, 0, sizeof left_out); memset(last_view, 0, sizeof last_view); memset(sky_of, 0xFF, sizeof sky_of);
    /* The stand-ins themselves stay: Direct3D's state may still hold one, and lets go of it later. */
    for (uint32_t i = 0; i < textures; ++i) { texture[i].engine = texture[i].renderer_texture = texture[i].wanted = 0; texture[i].real = NULL; }
    textures = textures_wanted = textures_got = 0;
    things = models = model_pieces = shown_things = things_noted = level_noted = learning = puffs = lamp_glows = 0;
    memset(known, 0, sizeof known);
    folks = bodies = seens = bones_used = shapes = body_learning = 0;
    memset(asks, 0, sizeof asks); memset(ask_drawn, 0, sizeof ask_drawn); memset(behind, 0, sizeof behind);
    folk_next = folk_before = thing_next = thing_before = 0;
    moves_found = moves_known = looks_asked = 0;
    memset(moves, 0, sizeof moves); memset(look_move, 0, sizeof look_move); memset(look_stage, 0, sizeof look_stage);
}

void world_test_parts_go(void)
{
    if (!ready && !pieces) return;
    host_log("WORLD the renderer throws its parts away\n");
    world_test_forget();
}
static struct { uint32_t frames, draws, triangles, looks, sky; uint64_t picking, drawing, most; } sums;
static uint32_t bits_of(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

static int take_look(d3d_state *s, uint32_t look, const float *v, const float *projection, const world_fog *fog, const d3d_state *whole)
{
    ++sums.looks;
    memcpy(s, all->look[look], HEAD);
    memcpy(s->view, v, 64);
    memcpy(s->projection, projection, 64);
    with_camera(s, v);
    if (look_move[look]) memcpy(s->texture_matrix[look_stage[look]], moves[look_move[look] - 1].now, 64);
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

/* People and heads. The vertices of three frames are kept, as the graphics chip may still read those of the last two. */
static uint32_t body_draws, body_corners;
static uint64_t skin_time, body_time;
static void draw_people(const float *v, const float *projection, const world_fog *fog, const d3d_state *whole, int over)
{
    static d3d_state s;
    static d3d_buffer corners = {.o = {.kind = 6, .usage = 8, .pool = 1}, .length = 3 * CORNERS * 32};
    static uint32_t turn, at[SEEN];
    if (!corners.data && !gpu_buffer_new(&corners)) return;
    const uint64_t began = host_ticks_us();
    if (!over) {
        turn = (turn + 1) % 3;
        for (uint32_t i = 0, used = 0; i < seens; ++i) {
            const uint32_t lod = shape[seen[i].lod].lod, count = MEM32(lod + 0x18);
            at[i] = UINT32_MAX;
            if (used + count > CORNERS) continue;
            at[i] = turn * CORNERS + used;
            skin_later(3, lod, seen[i].mesh, seen[i].bones, seen[i].count, corners.data + 32 * at[i]);
            used += count; body_corners += count;
        }
        ++corners.version;
        skin_time += host_ticks_us() - began;
    }
    for (uint32_t i = 0; i < seens; ++i) {
        const uint32_t b = seen[i].body, lod = shape[seen[i].lod].lod, sections = MEM32(lod + 0x1C), count = MEM32(lod + 0x20);
        if (at[i] == UINT32_MAX) continue;
        for (uint32_t n = 0; n < body[b].passes; ++n) {
            const d3d_state *l = (const d3d_state *)(const void *)all->look[body[b].pass[n].look];
            if ((l->render[RS_ALPHABLEND] != 0) != over || !take_look(&s, body[b].pass[n].look, v, projection, fog, whole)) continue;
            for (int q = 0; q < D3D_STREAMS; ++q) s.stream[q].buffer = q ? NULL : &corners;
            s.indices = &shape[seen[i].lod].indices; s.base_vertex = at[i];
            memcpy(s.world, seen[i].world, 64);
            s.render[RS_AMBIENT] = seen[i].ambient;
            for (uint32_t q = 0; q < LAMPS; ++q) { s.light_on[q] = q < seen[i].lamps; if (q < seen[i].lamps) s.light[q] = seen[i].lamp[q]; }
            for (uint32_t k = 0, first = 0; k < count; first += 3 * MEM16(sections + 20 * k++ + 0x12)) {
                const uint32_t triangles = MEM16(sections + 20 * k + 0x12), low = MEM16(sections + 20 * k + 4), high = MEM16(sections + 20 * k + 6);
                if (!triangles || MEM16(sections + 20 * k) != body[b].pass[n].material) continue;
                const d3d_draw d = {4, triangles, first, s.indices->data, 2, NULL, 0, low, high - low + 1};
                gpu_draw(&s, &d);
                ++body_draws; sums.triangles += triangles;
            }
        }
    }
    body_time += host_ticks_us() - began;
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
        if (depth < -r || r > FAR_AWAY || (all->ball[7][i] == NO_BOX && depth > end + r)) continue;
        const float side = fabsf(x * v[0] + y * v[4] + z * v[8] + v[12]), up = fabsf(x * v[1] + y * v[5] + z * v[9] + v[13]);
        if (side * a - depth > r * la || up * b - depth > r * lb) continue;
        /* The game leaves out a mesh or a part of the ground once its box lies behind the end of the fog. */
        if (all->ball[4][i] * v[2] + all->ball[5][i] * v[6] + all->ball[6][i] * v[10] + v[14]
            - fabsf(v[2]) * all->ball[7][i] - fabsf(v[6]) * all->ball[8][i] - fabsf(v[10]) * all->ball[9][i] > end && all->ball[7][i] != NO_BOX) continue;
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
        if (memcmp(sky_of, c->sky_at, sizeof sky_of)) {
            memcpy(sky_of, c->sky_at, sizeof sky_of);
            skies = 0;
            /* Here the game draws all walls before the meshes, see-through ones too: the upper clouds are a wall, and hide what the lower ones cover. */
            for (uint32_t group = 0; group < 3; ++group) for (uint32_t i = 0; i < fixed_pieces && skies < 1024; ++i) {
                if (group != (all->piece[i].indices != &own_indices ? 2u : stage_of(&all->piece[i]) ? 1u : 0u)) continue;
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
    draw_people(c->view, c->projection, &c->fog, &whole, 0);
#ifdef __vita__
    draw_asked(c->view, c->projection, &whole);
#endif
    sums.draws += draw_view(c->view, c->projection, &c->fog, NULL, split, fixed_pieces - split, &whole);
    draw_things(c->view, c->projection, &c->fog, &whole, 1);
    draw_people(c->view, c->projection, &c->fog, &whole, 1);
    const uint64_t took = host_ticks_us() - began;
    if (took > sums.most) sums.most = took;
    if (++sums.frames == 100) {
        host_log("WORLD drawn: %u us to pick, %u us to draw a frame, at most %u together; %u draws and %u for the sky, %u triangles, %u looks; fog ends at %u\n", (unsigned)(sums.picking / 100),
                 (unsigned)(sums.drawing / 100), (unsigned)sums.most, (unsigned)(sums.draws / 100), (unsigned)(sums.sky / 100), (unsigned)(sums.triangles / 100), (unsigned)(sums.looks / 100), (unsigned)c->fog.end);
        host_log("WORLD objects: %u in view and %u draws a frame, in %u us\n", (unsigned)(things_in_view / 100), (unsigned)(thing_draws / 100), (unsigned)(things_time / 100));
        things_in_view = thing_draws = 0; things_time = 0;
        host_log("WORLD people drawn: %u draws and %u vertices a frame, %u us to move them, %u us together\n", (unsigned)(body_draws / 100), (unsigned)(body_corners / 100), (unsigned)(skin_time / 100), (unsigned)(body_time / 100));
        body_draws = body_corners = 0; skin_time = body_time = 0;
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
/* Waits for the thread, and the picture it drew on belongs to the game again. */
static void drawing_ends(void)
{
    if (busy) sceKernelWaitSema(over, 1, NULL);
    busy = inside = 0;
}
int world_test_inside(void) { return inside; }
const world_camera *world_test_camera(void) { return &at; }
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
/* On a PC, to look at it: with P2_OURS, all from that number on are drawn over by the test. With P2_PAIR="FOLDER,EVERY" one frame in so many is drawn as the game does,
 * from here without particles, and from here with them, all at the same moment of the game: NUMBER_game.ppm, NUMBER_bare.ppm, NUMBER_ours.ppm. */
static world_camera of_scene;
/* With P2_KEEP_MARKS the marks in the lists stay: they last some seconds by the clock, and a picture takes longer here. */
static void marks_stay(void)
{
    for (uint32_t i = 0; i < walls_marked; ++i) {
        const uint32_t node = MEM32(wall_marked[i].model + 0x58) + 0x90 * wall_marked[i].node;
        for (uint32_t k = 0; k < MEM32(node + NODE_MARKS + 4); ++k) memset(GPTR(MEM32(MEM32(node + NODE_MARKS) + 16 * k) + 0xC), 0, 8);
    }
    for (uint32_t i = 0; i < grounds_marked; ++i)
        for (uint32_t k = 0; k < MEM32(ground_marked[i] + GROUND_MARKS + 4); ++k) memset(GPTR(MEM32(MEM32(ground_marked[i] + GROUND_MARKS) + 0x2C * k) + 0xC), 0, 8);
    for (uint32_t i = 0; i < actors_marked; ++i) {
        const uint32_t a = actor_marked[i].actor, objects = MEM32(GOBJECTS);
        if (actor_marked[i].number >= MEM32(GOBJECTS + 4) || MEM32(objects + 4 * actor_marked[i].number) != a) continue;
        for (uint32_t k = 0; k < MEM32(a + ACTOR_MARKS + 4); ++k) memset(GPTR(MEM32(MEM32(a + ACTOR_MARKS) + 4 * k) + 0xC), 0, 8);
    }
}
#include <stdio.h>
void soft3d_shot(const char *name);
static void pair_save(const char *kind)
{
    char folder[200] = "", name[260];
    const d3d_surface *t = d3d8_state.target;
    const uint32_t w = t->texture->width, h = t->texture->height, row = d3d_row(t->texture->o.format, w);
    const uint8_t *p = t->texture->data + t->face * t->texture->size + t->texture->offset[t->level];
    sscanf(getenv("P2_PAIR"), "%199[^,]", folder);
    snprintf(name, sizeof name, "%s/%04u_%s.ppm", folder, (unsigned)d3d8_frames, kind);
    FILE *f = fopen(name, "wb");
    if (!f) { host_log("PAIR cannot write %s\n", name); return; }
    fprintf(f, "P6 %u %u 255\n", (unsigned)w, (unsigned)h);
    for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) { const uint8_t *c = p + y * row + 4 * x; fputc(c[2], f); fputc(c[1], f); fputc(c[0], f); }
    fclose(f);
}
static int pair_due(uint32_t frame)
{
    const char *every = getenv("P2_PAIR") ? strchr(getenv("P2_PAIR"), ',') : NULL;
    return every && frame > 12 && frame % (uint32_t)atoi(every + 1) == 0;
}
void __real_sub_984774B0(void);
void second_core_wait(void);
void __wrap_sub_984774B0(void);
void __wrap_sub_984774B0(void)
{
    const uint32_t scene = MEM32(g_esp + 4), to = MEM32(g_esp + 8);
    if (!MEM32(scene + 8)) { if (getenv("P2_KEEP_MARKS")) marks_stay(); world_test_marks_drawn(scene, ready); world_test_scene(&of_scene, scene); }
    __real_sub_984774B0();
    if (MEM32(scene + 8)) return;
    second_core_wait(); world_test_learnt();
    if (ready && pair_due(d3d8_frames)) {
        pair_save("game");
        textures_load(); world_test_draw_all(&of_scene); pair_save("bare");
        world_test_particles(scene, to, &of_scene); second_core_wait(); pair_save("ours");
    }
    if (ready && d3d8_frames >= 10 && getenv("P2_OURS") && (int)d3d8_frames >= atoi(getenv("P2_OURS"))) {
        textures_load();
        world_test_draw_all(&of_scene);
        if (!getenv("P2_NO_PARTICLES")) world_test_particles(scene, to, &of_scene);
    }
}
void world_test_present(void)
{
    frame_over();
    if (pair_due(d3d8_frames) || pair_due(d3d8_frames + 1)) soft3d_shot("pair");       /* pictures are only drawn when one is wanted */
}
#endif
#endif
