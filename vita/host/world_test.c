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
#include "second_core.h"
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
#define NO_BOX 1e9f
#define WALL_STRIDE 40u                     /* bytes of a wall's vertex; those of the ground and of meshes are smaller */
#define NEVER_DRAWN 0x81u                   /* a wall's flags: sky, invisible */
#define PORTAL 0x4000000u
static uint32_t level_model;                /* the walls of the level */
static uint32_t own_used;
static float last_view[16];
static uint32_t lits;
static uint32_t fog_color;                  /* of the level when the pieces were collected */
static int unseen_left_out, precached;      /* precached: this frame shows the whole level */
static float sky_of[3];                     /* the sky's middle that the list of its pieces is for */

/* The camera's own zone has the fog, and names the zone whose room is the sky; that one is seen from its own place, turned like the camera. */
static void leave_out_unseen(uint32_t model);
#ifndef __vita__
static void walls_missing(uint32_t model);
#endif
static void grounds_find(uint32_t level);
static void walls_rooms(void);
static uint32_t doors, grounds;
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
#ifndef __vita__
    if (ready && !unseen_left_out && getenv("P2_WALLS")) walls_missing(MEM32(scene + 0x1BC));
#endif
    if (ready && !unseen_left_out) { unseen_left_out = 1; doors = grounds = 0; leave_out_unseen(MEM32(scene + 0x1BC)); walls_rooms(); grounds_find(MEM32(MEM32(MEM32(MEM32(scene + 4) + 0x30) + 0x80) + 0x84)); }
    level_model = MEM32(scene + 0x1BC);
    memcpy(c->view, GPTR(scene + 0x10), 64);
    memcpy(c->projection, GPTR(scene + 0x90), 64);
    const uint32_t player = MEM32(MEM32(scene + 4) + 0x30), who = player && MEM32(player + pawn) ? MEM32(player + pawn) : player, zone = who ? MEM32(who + region) : 0;
    const uint32_t sky = zone ? MEM32(zone + sky_zone) : 0;
    c->fog = fog_of(zone);
    c->eye_zone = MEM32(scene + 0x1C4);
    c->tags = 0;
    c->ranged = player && MEM32(player + 0x3F8) & 0x2800;           /* flags of the picture: only with one of these the game looks at the distances */
    if (c->ranged) {
        g_ecx = player;
        const uint32_t seen_through = guest_call(MEM32(MEM32(player) + 0x160), 0, NULL, 1);
        if (seen_through) memcpy(c->viewer, GPTR(seen_through + location), 12); else c->ranged = 0;
        const uint32_t tags = seen_through && MEM32(seen_through + 0xDC) ? MEM32(seen_through + 0xDC) + 0x360 : 0;
        for (uint32_t n = 0; tags && n < MEM32(tags + 4) && n < 32; ++n) c->tag[c->tags++] = MEM32(MEM32(tags) + 4 * n);
    }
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
#define SIX_SIDED 0x30u
/* Something finds no room in one of the lists here and will be missing in the picture: the log says so, once for each list and level. */
static uint32_t told_full;
static int full(uint32_t which, const char *what)
{
    if (!(told_full >> which & 1)) { told_full |= 1u << which; host_log("WORLD FULL: no room for more %s\n", what); }
    return 1;
}
#define TEXTURES 2048u
static struct { d3d_texture stand_in; uint32_t engine, renderer_texture, wanted, none; d3d_texture *real; } texture[TEXTURES];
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
/* What the renderer calls a texture is no object of the engine, but a part of one or something that points to one. Slow: for the log. */
static void texture_name(char out[64], uint32_t n)
{
    const uint32_t it = texture[n].engine, next = MEM32(it + 4), objects = MEM32(GOBJECTS), count = MEM32(GOBJECTS + 4);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t o = MEM32(objects + 4 * i);
        if (o && (o == next || (it >= o && it - o < OBJECT_SIZE(CLASS(o))))) { object_name(out, o); return; }
    }
    snprintf(out, 64, "%08X", (unsigned)it);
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
        if (!texture[i].wanted || texture[i].real || texture[i].none) continue;
        g_ecx = renderer;
        const uint32_t mine = guest_call(GET_TEXTURE, 1, &texture[i].engine, 1);
        /* One with six sides lies beside. It was not looked for there, and what shines with one was invisible: the lamps on barriers, for one. */
        const uint32_t it = !mine ? 0 : MEM32(mine + ON_CARD) ? MEM32(mine + ON_CARD) : MEM32(mine + SIX_SIDED);
        texture[i].real = it ? GPTR(it) : NULL;
        /* Where the game gets none at all, it draws without one. */
        if (!texture[i].real) {
            char name[64];
            texture_name(name, i);
            host_log("WORLD texture %s does not come: %08X\n", name, (unsigned)mine);
            texture[i].none = 1;
        }
        ++n;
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
        if (!texture[n].real && !texture[n].none) { texture[n].wanted = 1; textures_wanted = 1; all_there = 0; }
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
#ifndef __vita__
static void tell_draw(const d3d_state *s);
#endif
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
    if (i == LIT && full(10, "sets of lights")) return 0;
    if (i == lits) { ++lits; all->lit[i].count = n; memcpy(all->lit[i].lamp, lamp, sizeof lamp); }
    return (uint16_t)(i + 1);
}

/* At the start of the program: once suburbs-3 is loaded there is no room left for it (run 267). */
void world_test_install(void) { if (!all) all = memory(sizeof *all); }
#ifndef __vita__
static void tell_mirror(const d3d_state *s, const d3d_draw *d);
static void tell_covering(const d3d_state *s, const d3d_draw *d);
static int pair_due(uint32_t frame);
#endif
void world_test_draw(const d3d_state *s, const d3d_draw *d)
{
    ++draws;
#ifndef __vita__
    tell_draw(s);
    tell_mirror(s, d);
    tell_covering(s, d);
#endif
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
    if (pieces == PIECES || places == PLACES || (k == looks && looks == LOOKS) || (sent && own_used + 2 * corners > INDEX_ROOM)) { ++left_out[3]; full(8, "pieces"); return; }
    if (k == looks) { memcpy(all->look[k], look, HEAD); all->look_hash[looks++] = lh; }
    piece *p = &all->piece[pieces];
    for (int i = 0; i < D3D_STREAMS; ++i) p->stream[i] = s->stream[i].buffer;
    if (sent) { memcpy(own_indices.data + own_used, index, 2 * corners); }
    p->indices = sent ? &own_indices : s->indices; p->mark = mark; p->primitive = d->primitive; p->count = d->count; p->first = sent ? own_used / 2 : d->first;
    if (sent) own_used += 2 * corners;
    p->low = d->low; p->used = d->used; p->base = s->base_vertex; p->look = k; p->run = run_number; p->pass = pass; p->solid = solid; p->section = pieces;
    /* A layer of the ground covers only the triangles where it can be seen, so it is not found above as another pass over the same ones. Its vertices tell what it lies on.
     * As something see-through of its own it was sorted by distance, and the gravel of a pond in ElephantPreserve came over the water. */
    if (sent && s->stream[0].stride != WALL_STRIDE && l->render[RS_ALPHABLEND] && !l->render[RS_ZWRITE]) for (uint32_t i = pieces; i--;) {
        const piece *const under = &all->piece[i];
        if (under->indices != &own_indices || under->stream[0] != p->stream[0] || under->base != p->base) continue;
        p->pass = under->pass + 1; p->solid = under->solid;
        break;
    }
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

#ifndef __vita__
/* For tests: the walls of the level of which no triangle was collected. They would be holes. */
static int lies_in(const float (*c)[3], const float *plane, const float *ball);
static void walls_missing(uint32_t model)
{
    const uint32_t nodes = MEM32(model + 0x58), count = MEM32(model + 0x5C), surfaces = MEM32(model + 0x98);
    const uint16_t *const in = (const uint16_t *)(const void *)own_indices.data;
    uint8_t *const has = calloc(count + 1, 1);
    uint32_t missing = 0, all_walls = 0, sections_gone = 0;
    for (uint32_t k = 0; has && k < pieces; ++k) {
        const piece *const p = &all->piece[k];
        const float *const m = all->world[p->place];
        if (p->indices != &own_indices || p->primitive != 4 || m[0] != 1 || m[12] != 0 || m[13] != 0 || m[14] != 0) continue;
        for (uint32_t t = 0; t < p->count; ++t) {
            float c[3][3];
            for (uint32_t i = 0; i < 3; ++i) memcpy(c[i], corner(p, in[p->first + 3 * t + i]), 12);
            for (uint32_t i = 0; i < count; ++i) if (!has[i] && MEM8(nodes + i * 0x90 + 0x6E) && lies_in((const float (*)[3])c, GPTR(nodes + i * 0x90), GPTR(nodes + i * 0x90 + 0x44))) has[i] = 1;
        }
    }
    for (uint32_t i = 0; has && i < count; ++i) {
        const uint32_t node = nodes + i * 0x90, surface = surfaces + (MEM32(node + 0x34) << 6), flags = MEM32(surface + 4);
        const float *const at = GPTR(node + 0x44);
        char name[64] = "none";
        if (!MEM8(node + 0x6E) || flags & (NEVER_DRAWN | PORTAL)) continue;
        ++all_walls;
        if (has[i]) continue;
        ++missing;
        if (MEM32(surface)) object_name(name, MEM32(surface));
        if ((int32_t)MEM32(node + 0x78) < 0) ++sections_gone;
        host_log("WALL missing %u: flags %08X, %s, section %d, %u corners, at %.0f %.0f %.0f radius %.0f, plane %.2f %.2f %.2f, zones %u and %u\n", (unsigned)i, (unsigned)flags, name, (int)MEM32(node + 0x78),
                 MEM8(node + 0x6E), (double)at[0], (double)at[1], (double)at[2], (double)at[3], (double)MEMF(node), (double)MEMF(node + 4), (double)MEMF(node + 8), MEM8(node + 0x6C), MEM8(node + 0x6D));
    }
    host_log("WALLS %u of %u missing, %u of them in no section\n", (unsigned)missing, (unsigned)all_walls, (unsigned)sections_gone);
    free(has);
}
#endif
/* The engine does not send every wall while it shows the whole level: 20 of slaughterhouse were missing, and beside a door one saw the blue wall that holds the sky. Those are
 * taken from the level: each wall knows its section and the first of its corners there, which are drawn as a fan. Which section a piece shows is found from the corners of one of
 * its triangles. A section with several passes gets the walls in each. */
#define NODE_SECTION 0x78u
#define NODE_CORNER 0x7Cu
#define NODE_CORNERS 0x6Eu
static int lies_in(const float (*c)[3], const float *plane, const float *ball);
static void add_walls(void)
{
    enum { GROUPS = 1024 };
    static struct { uint32_t section, piece; } group[GROUPS];
    if (!level_model) { host_log("WORLD the level's walls are not known, so none can be added\n"); return; }
    const uint32_t nodes = MEM32(level_model + 0x58), count = MEM32(level_model + 0x5C), surfaces = MEM32(level_model + 0x98), before = pieces;
    const uint16_t *const in = (const uint16_t *)(const void *)own_indices.data;
    uint16_t *const out = (uint16_t *)(void *)own_indices.data;
    uint32_t most = 0, sections = 0, groups = 0, added = 0, nowhere = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t node = nodes + i * 0x90, section = MEM32(node + NODE_SECTION), end = MEM32(node + NODE_CORNER) + MEM8(node + NODE_CORNERS);
        if (!MEM8(node + NODE_CORNERS) || (int32_t)section < 0 || (int32_t)MEM32(node + NODE_CORNER) < 0) continue;
        if (section >= sections) sections = section + 1;
        if (end > most) most = end;
    }
    uint32_t *const start = calloc(sections + 2, sizeof *start), *const list = calloc(count + 1, sizeof *list), *const owner = calloc(most + 1, sizeof *owner);
    uint8_t *const has = calloc(count + 1, 1);
    if (!start || !list || !owner || !has || most > 1u << 20) { free(start); free(list); free(owner); free(has); return; }
    /* the walls by section */
#define LISTED(node) (MEM8((node) + NODE_CORNERS) && MEM32((node) + NODE_SECTION) < sections && (int32_t)MEM32((node) + NODE_CORNER) >= 0)
    for (uint32_t i = 0; i < count; ++i) if (LISTED(nodes + i * 0x90)) ++start[MEM32(nodes + i * 0x90 + NODE_SECTION) + 2];
    for (uint32_t i = 2; i < sections + 2; ++i) start[i] += start[i - 1];
    for (uint32_t i = 0; i < count; ++i) if (LISTED(nodes + i * 0x90)) list[start[MEM32(nodes + i * 0x90 + NODE_SECTION) + 1]++] = i;
    for (uint32_t k = 0; k < before; ++k) {
        const piece *const p = &all->piece[k];
        const float *const m = all->world[p->place];
        uint32_t section = UINT32_MAX;
        if (p->indices != &own_indices || p->primitive != 4 || !p->count || m[0] != 1 || m[12] != 0 || m[13] != 0 || m[14] != 0) continue;
        for (uint32_t t = 0; t < p->count && t < 4 && section == UINT32_MAX; ++t) {
            float c[3][3];
            uint32_t v[3];
            for (uint32_t i = 0; i < 3; ++i) { v[i] = in[p->first + 3 * t + i]; memcpy(c[i], corner(p, v[i]), 12); v[i] += p->base; }
            for (uint32_t i = 0; i < count; ++i) {
                const uint32_t node = nodes + i * 0x90, first = MEM32(node + NODE_CORNER), n = MEM8(node + NODE_CORNERS);
                if (!LISTED(node) || v[0] - first >= n || v[1] - first >= n || v[2] - first >= n || !lies_in((const float (*)[3])c, GPTR(node), GPTR(node + 0x44))) continue;
                section = MEM32(node + NODE_SECTION);
                break;
            }
        }
        if (section == UINT32_MAX) continue;
        for (uint32_t i = start[section]; i < start[section + 1]; ++i) {
            const uint32_t node = nodes + list[i] * 0x90;
            for (uint32_t n = MEM8(node + NODE_CORNERS), first = MEM32(node + NODE_CORNER); n--;) owner[first + n] = list[i] + 1;
        }
        for (uint32_t t = 0; t < p->count; ++t) {
            const uint32_t v = in[p->first + 3 * t] + p->base, of = v < most ? owner[v] : 0;
            if (of) has[of - 1] = 1;
        }
        for (uint32_t i = start[section]; i < start[section + 1]; ++i) {
            const uint32_t node = nodes + list[i] * 0x90;
            memset(owner + MEM32(node + NODE_CORNER), 0, MEM8(node + NODE_CORNERS) * sizeof *owner);
        }
        uint32_t g = 0;
        while (g < groups && (group[g].section != section || all->piece[group[g].piece].look != p->look)) ++g;
        if (g == groups && groups < GROUPS) { group[groups].section = section; group[groups++].piece = k; }
    }
    for (uint32_t g = 0; g < groups; ++g) {
        const piece *const like = &all->piece[group[g].piece];
        uint32_t low = UINT32_MAX, high = 0, size = 0;
        float least[3] = {1e30f, 1e30f, 1e30f}, top[3] = {-1e30f, -1e30f, -1e30f}, q = 0;
        /* which way round the corners go */
        const uint16_t *const t = in + like->first;
        const uint32_t turned = (t[0] < t[1]) + (t[1] < t[2]) + (t[2] < t[0]) < 2;
        for (uint32_t i = start[group[g].section]; i < start[group[g].section + 1]; ++i) {
            const uint32_t node = nodes + list[i] * 0x90, n = MEM8(node + NODE_CORNERS), first = MEM32(node + NODE_CORNER) - like->base;
            if (has[list[i]] || MEM32(surfaces + (MEM32(node + 0x34) << 6) + 4) & (NEVER_DRAWN | PORTAL) || n < 3) continue;
            if (first + n > 65535 || own_used + 2 * (size + 3 * (n - 2)) > INDEX_ROOM) break;
            for (uint32_t k = 1; k + 1 < n; ++k) {
                out[own_used / 2 + size++] = (uint16_t)first;
                out[own_used / 2 + size++] = (uint16_t)(first + k + turned);
                out[own_used / 2 + size++] = (uint16_t)(first + k + 1 - turned);
            }
            for (uint32_t k = 0; k < n; ++k) {
                const float *const v = corner(like, first + k);
                for (int d = 0; d < 3; ++d) { least[d] = fminf(least[d], v[d]); top[d] = fmaxf(top[d], v[d]); }
            }
            if (first < low) low = first;
            if (first + n - 1 > high) high = first + n - 1;
            ++added;
        }
        if (!size) continue;
        if (pieces == PIECES) { full(8, "pieces"); break; }
        piece *const p = &all->piece[pieces];
        *p = *like;
        p->first = own_used / 2; p->count = size / 3; p->low = low; p->used = high - low + 1; p->section = pieces;
        own_used += 2 * size;
        for (int d = 4; d < BALL; ++d) all->ball[d][pieces] = all->ball[d][group[g].piece];
        for (int d = 0; d < 3; ++d) {
            const float half = (top[d] - least[d]) / 2, middle = all->ball[4 + d][pieces], wide = all->ball[7 + d][pieces];
            all->ball[d][pieces] = least[d] + half; q += half * half;
            if (all->ball[7][group[g].piece] == NO_BOX) continue;
            const float from = fminf(middle - wide, least[d]), to = fmaxf(middle + wide, top[d]);
            all->ball[4 + d][pieces] = (from + to) / 2; all->ball[7 + d][pieces] = (to - from) / 2;
        }
        all->ball[3][pieces++] = sqrtf(q);
    }
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t node = nodes + i * 0x90;
        if (!LISTED(node) || has[i] || MEM32(surfaces + (MEM32(node + 0x34) << 6) + 4) & (NEVER_DRAWN | PORTAL)) continue;
        uint32_t g = 0;
        while (g < groups && group[g].section != MEM32(node + NODE_SECTION)) ++g;
        nowhere += g == groups;
    }
    host_log("WORLD %u walls that the engine did not show were added, in %u pieces; %u more belong to sections that it did not show at all\n", (unsigned)added, (unsigned)(pieces - before), (unsigned)nowhere);
    free(start); free(list); free(owner); free(has);
}
/* The zone of a point: down the tree of the level's walls, as UModel::PointRegion does. */
static uint32_t zone_at(uint32_t model, const float *at)
{
    const uint32_t nodes = MEM32(model + 0x58), count = MEM32(model + 0x5C);
    uint32_t node = 0, side = 0, last = 0;
    for (uint32_t turns = 0; node < count && turns < 4096; ++turns) {
        const float *const plane = GPTR(nodes + node * 0x90);
        side = at[0] * plane[0] + at[1] * plane[1] + at[2] * plane[2] - plane[3] > 0;
        last = node; node = MEM32(nodes + node * 0x90 + 0x38 + 4 * side);
    }
    return count ? MEM8(nodes + last * 0x90 + 0x6C + side) : 0;
}
/* One bit for each zone on either side of a triangle of the walls; 0: in none, or not known. */
static uint64_t triangle_zones(const piece *p, uint32_t t)
{
    const uint16_t *const in = (const uint16_t *)(const void *)own_indices.data;
    float c[3][3], a[3], b[3], away[3], at[3];
    uint64_t here = 0;
    for (uint32_t i = 0; i < 3; ++i) memcpy(c[i], corner(p, in[p->first + 3 * t + i]), 12);
    for (int x = 0; x < 3; ++x) { a[x] = c[1][x] - c[0][x]; b[x] = c[2][x] - c[0][x]; }
    away[0] = a[1] * b[2] - a[2] * b[1]; away[1] = a[2] * b[0] - a[0] * b[2]; away[2] = a[0] * b[1] - a[1] * b[0];
    const float size = sqrtf(away[0] * away[0] + away[1] * away[1] + away[2] * away[2]);
    if (!(size > 0)) return 0;
    for (int side = -2; side <= 2; side += 4) {
        for (int x = 0; x < 3; ++x) at[x] = (c[0][x] + c[1][x] + c[2][x]) / 3 + away[x] / size * (float)side;
        const uint32_t zone = zone_at(level_model, at);
        if (zone >= 64) return 0;
        if (zone) here |= (uint64_t)1 << zone;
    }
    return here;
}
static void cut_walls(void)
{
    enum { CELLS = 1024 };
    static struct { int32_t x, y; uint32_t count, at; uint64_t zones; } cell[CELLS];
    const uint32_t before = pieces;
    uint16_t *const in = (uint16_t *)(void *)own_indices.data;
    for (uint32_t n = 0; n < before; ++n) {
        piece *const p = &all->piece[n];
        if (p->indices != &own_indices || p->primitive != 4 || p->count < 2) continue;
        const int wall = level_model && ((const d3d_state *)(const void *)all->look[p->look])->stream[0].stride == WALL_STRIDE, large = all->ball[3][n] >= BLOCK / 2;
        if (!large && !wall) continue;
        const float *const m = all->world[p->place];
        uint32_t cells = 0, at = 0;
        uint16_t *const of = malloc(2 * p->count), *const sorted = malloc(6 * p->count);
        for (uint32_t t = 0; of && sorted && t < p->count && cells < CELLS; ++t) {
            float x = 0, y = 0;
            for (uint32_t k = 0; k < 3; ++k) {
                const float *v = corner(p, in[p->first + 3 * t + k]), a = v[0], b = v[1], c = v[2];
                x += a * m[0] + b * m[4] + c * m[8] + m[12]; y += a * m[1] + b * m[5] + c * m[9] + m[13];
            }
            const int32_t cx = large ? (int32_t)floorf(x / BLOCK) : 0, cy = large ? (int32_t)floorf(y / BLOCK) : 0;
            const uint64_t zones = wall ? triangle_zones(p, t) : 0;         /* by rooms too, so that in_hidden_rooms can leave out one without the other */
            uint32_t c = 0;
            while (c < cells && (cell[c].x != cx || cell[c].y != cy || cell[c].zones != zones)) ++c;
            if (c == cells) { if (cells == CELLS) break; cell[cells].x = cx; cell[cells].y = cy; cell[cells].zones = zones; cell[cells++].count = 0; }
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
#define MIRRORED 0x20000000u             /* eight surfaces of suburbs-3 have it, those of bathrooms and bars */
#define MIRRORS 64u
static float mirror[MIRRORS][8];            /* the plane, then the middle and the radius */
static uint32_t mirrors;
#ifdef __vita__
static uint32_t larges;                     /* draw_cut */
static uint8_t large_known[2][PIECES];       /* of the large triangles, and of those of middle size */
static float large_reach[2][PIECES];       /* the radius of the largest triangle of a piece; 0: not known yet */
#endif
/* The game draws the ground only when the zone that it belongs to is seen. Ours always drew it, and where it runs through a cellar of suburbs-1, brown planks seemed to lean
 * on the walls. Here one goes from the zone of the eye through all ways between zones that lie in the picture, and within the part of it that the ways before left open. Each
 * way counts as large as the upright rectangle around it on the screen, so that a zone may be taken for seen that is not, but never the other way round. */
#define DOORS 1024u
#define ZONES_MOST 256u
#define DOOR_CORNERS 16u
static struct { float plane[4], ball[4], corner[DOOR_CORNERS][3]; uint8_t behind, front, corners; } door[DOORS];
static uint8_t ground_zone[16];
static float open[ZONES_MOST][4];            /* the part of the picture through which a zone is seen */
static float beyond[ZONES_MOST];             /* and how deep the nearest way into it lies */
static uint8_t zone_seen[ZONES_MOST];
static int zones_look(const world_camera *c)            /* 0: not known */
{
    uint8_t *const seen = zone_seen;
    const uint32_t eye_zone = c->eye_zone;
    const float *const v = c->view;
    float eye[3];
    if (!eye_zone || eye_zone >= ZONES_MOST || !doors || doors == DOORS) return 0;
    for (int k = 0; k < 3; ++k) eye[k] = -(v[12] * v[4 * k] + v[13] * v[4 * k + 1] + v[14] * v[4 * k + 2]);
    memset(seen, 0, ZONES_MOST);
    seen[eye_zone] = 1; open[eye_zone][0] = open[eye_zone][1] = -1; open[eye_zone][2] = open[eye_zone][3] = 1; beyond[eye_zone] = 0;
    for (int again = 1, turns = 0; again; ++turns) {
        if (turns == 64) return 0;
        again = 0;
        for (uint32_t i = 0; i < doors; ++i) {
            const float *const p = door[i].plane, *const b = door[i].ball, side = eye[0] * p[0] + eye[1] * p[1] + eye[2] * p[2] - p[3];
            for (int from_front = 0; from_front < 2; ++from_front) {
                const uint32_t from = from_front ? door[i].front : door[i].behind, to = from_front ? door[i].behind : door[i].front;
                if (!seen[from] || (from_front ? side < -8 : side > 8)) continue;
                const float depth = b[0] * v[2] + b[1] * v[6] + b[2] * v[10] + v[14], r = b[3] + 8;
                float box[4];
                if (depth < -r) continue;
                memcpy(box, open[from], sizeof box);
                float l[2] = {1e9f, 1e9f}, h[2] = {-1e9f, -1e9f};
                /* What of it lies before the eye. Once a way with a corner beside or behind the eye counted as the whole picture, and a hill stuck out of a floor in Compound. */
                uint32_t before = 0;
                float nearest = 1e9f;
                const uint32_t corners = door[i].corners;
                for (uint32_t k = 0; k < corners; ++k) {
                    const float *const q = door[i].corner[k], *const o = door[i].corner[(k + 1) % corners];
                    const float deep = q[0] * v[2] + q[1] * v[6] + q[2] * v[10] + v[14], next = o[0] * v[2] + o[1] * v[6] + o[2] * v[10] + v[14];
                    for (int cut = 0; cut < 2; ++cut) {         /* the corner itself, and where the edge to the next one comes near the eye */
                        float at[3], far = deep;
                        if (cut ? (deep < 1) == (next < 1) : deep < 1) continue;
                        for (int x = 0; x < 3; ++x) at[x] = cut ? q[x] + (o[x] - q[x]) * (1 - deep) / (next - deep) : q[x];
                        if (cut) far = 1;
                        if (far < nearest) nearest = far;
                        ++before;
                        for (int x = 0; x < 2; ++x) {
                            const float on = c->projection[5 * x] * (at[0] * v[x] + at[1] * v[4 + x] + at[2] * v[8 + x] + v[12 + x]) / far;
                            if (on < l[x]) l[x] = on;
                            if (on > h[x]) h[x] = on;
                        }
                    }
                }
                if (corners && !before && fabsf(side) > 8) continue;
                if (before && fabsf(side) > 8) for (int x = 0; x < 2; ++x) {        /* close to its plane: the whole picture */
                    if (l[x] - .01f > box[x]) box[x] = l[x] - .01f;
                    if (h[x] + .01f < box[2 + x]) box[2 + x] = h[x] + .01f;
                }
                if (box[0] >= box[2] || box[1] >= box[3]) continue;
                if (!before || fabsf(side) <= 8) nearest = 0;
                if (nearest < beyond[from]) nearest = beyond[from];
                if (!seen[to]) { seen[to] = 1; memcpy(open[to], box, sizeof box); beyond[to] = nearest; again = 1; continue; }
                if (nearest < beyond[to]) { beyond[to] = nearest; again = 1; }
                for (int x = 0; x < 2; ++x) {
                    if (box[x] < open[to][x]) { open[to][x] = box[x]; again = 1; }
                    if (box[2 + x] > open[to][2 + x]) { open[to][2 + x] = box[2 + x]; again = 1; }
                }
            }
        }
    }
    return 1;
}
static int ground_hidden(world_camera *c)               /* for no_ground */
{
    if (!grounds || !zones_look(c)) return 0;
#ifndef __vita__
    if (getenv("P2_ZONES") && pair_due(d3d8_frames)) for (uint32_t i = 0; i < ZONES_MOST; ++i) if (zone_seen[i])
        host_log("SEEN zone %u through %.2f %.2f to %.2f %.2f, the eye in %u\n", (unsigned)i, (double)open[i][0], (double)open[i][1], (double)open[i][2], (double)open[i][3], (unsigned)c->eye_zone);
#endif
    int seen = 0;
    c->ground[0] = c->ground[1] = 1; c->ground[2] = c->ground[3] = -1; c->ground[4] = 1e9f;
    for (uint32_t i = 0; i < grounds; ++i) if (zone_seen[ground_zone[i]]) {
        const float *const part = open[ground_zone[i]];
        seen = 1;
        if (beyond[ground_zone[i]] < c->ground[4]) c->ground[4] = beyond[ground_zone[i]];
        for (int x = 0; x < 2; ++x) { if (part[x] < c->ground[x]) c->ground[x] = part[x]; if (part[2 + x] > c->ground[2 + x]) c->ground[2 + x] = part[2 + x]; }
    }
    return !seen ? 1 : c->ground[0] > -1 || c->ground[1] > -1 || c->ground[2] < 1 || c->ground[3] < 1 ? 2 : 0;
}
/* The game draws smoke and fire, as all that may move, only when a zone is seen that it reaches into, and the ball around it lies in the part of the picture through which
 * that zone is seen. What is in no room is never drawn: a cloud of smoke in the first scene of Brewery. Behind zones_look. */
static int in_seen_zone(uint32_t a, uint32_t model, const world_camera *c, const float *ball)
{
    const uint32_t count = MEM32(a + 0xB0), list = MEM32(a + 0xAC), rooms = MEM32(model + 0xC0), most = MEM32(model + 0xC4);
    const float *const v = c->view, deep = ball[0] * v[2] + ball[1] * v[6] + ball[2] * v[10] + v[14];
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t room = MEM32(list + 4 * i), zone = room < most ? MEM32(rooms + 20 * room) : 0;
        if (!zone || zone >= ZONES_MOST) return 1;
        if (!zone_seen[zone]) continue;
        if (deep < ball[3] + 8) return 1;
        int in = 1;
        for (int x = 0; x < 2; ++x) {
            const float size = c->projection[5 * x], at = size * (ball[0] * v[x] + ball[1] * v[4 + x] + ball[2] * v[8 + x] + v[12 + x]) / deep, r = 1.1f * size * ball[3] / (deep - ball[3]);
            in &= at + r >= open[zone][x] && at - r <= open[zone][2 + x];
        }
        if (in) return 1;
    }
    return 0;
}
/* Grass and other small things that a ground's layers strew over it. */
#define STREWN_LAYERS 0x1180u               /* ATerrainInfo: how many layers of such things */
static uint32_t strewn[16], strewn_zone[16], strewn_number[16], strewns;
static void grounds_find(uint32_t level)
{
    const uint32_t region = object_variable("Actor", "Region"), list = MEM32(level + 0x2C), count = MEM32(level + 0x30);
    for (uint32_t i = strewns = 0; i < count && strewns < 16; ++i) {
        const uint32_t a = MEM32(list + 4 * i);
        char kind[64];
        if (!a) continue;
        object_name(kind, MEM32(a + 0x24));
        if (strcmp(kind, "TerrainInfo") || (int32_t)MEM32(a + STREWN_LAYERS) <= 0) continue;
        strewn[strewns] = a; strewn_number[strewns] = MEM32(a + 4); strewn_zone[strewns++] = MEM8(a + region + 8);
    }
    if (strewns) host_log("WORLD %u grounds have grass or the like\n", (unsigned)strewns);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t a = MEM32(list + 4 * i);
        char kind[64];
        if (!a) continue;
        object_name(kind, MEM32(a + 0x24));
        if (strcmp(kind, "TerrainInfo")) continue;
        if (grounds == 16 || !MEM8(a + region + 8)) { grounds = 0; return; }        /* not known: always drawn */
        ground_zone[grounds++] = MEM8(a + region + 8);
    }
}
static int lies_in(const float (*c)[3], const float *plane, const float *ball)
{
    for (int q = 0; q < 3; ++q) {
        const float a = c[q][0] - ball[0], b = c[q][1] - ball[1], d = c[q][2] - ball[2], r = ball[3] + 1;
        if (a * a + b * b + d * d > r * r || fabsf(c[q][0] * plane[0] + c[q][1] * plane[1] + c[q][2] * plane[2] - plane[3]) > .5f) return 0;
    }
    return 1;
}
/* Whether all corners of a triangle are corners of this node: then the triangle was made from it. */
static int made_from(const float (*c)[3], uint32_t model, uint32_t node)
{
    const uint32_t corners = MEM8(node + 0x6E), list = MEM32(model + 0x68) + 8 * MEM32(node + 0x30), points = MEM32(model + 0x88), count = MEM32(model + 0x8C);
    for (int q = 0; q < 3; ++q) {
        uint32_t k = 0;
        for (; k < corners; ++k) {
            const uint32_t point = MEM32(list + 8 * k);
            if (point >= count) continue;
            const float *const at = GPTR(points + 12 * point);
            if (fabsf(at[0] - c[q][0]) < .1f && fabsf(at[1] - c[q][1]) < .1f && fabsf(at[2] - c[q][2]) < .1f) break;
        }
        if (k == corners) return 0;
    }
    return 1;
}
/* Whether a triangle that lies in a wall that is never drawn, with a ball of that size, belongs to one that is. An invisible wall lay in the very floor of a room of LowerParadise,
 * and the floor was left out with it. */
static int on_a_drawn_wall(const float (*c)[3], uint32_t model, float least)
{
    const uint32_t nodes = MEM32(model + 0x58), count = MEM32(model + 0x5C), surfaces = MEM32(model + 0x98);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t node = nodes + i * 0x90;
        if (!MEM8(node + 0x6E) || MEM32(surfaces + (MEM32(node + 0x34) << 6) + 4) & NEVER_DRAWN || !lies_in(c, GPTR(node), GPTR(node + 0x44))) continue;
        /* A larger wall counts if the triangle is made from it: the walls beside some doors reach a little into a way between zones, which is never drawn. */
        if (MEMF(node + 0x50) <= least || made_from(c, model, node)) return 1;
    }
    return 0;
}
static void leave_out_unseen(uint32_t model)
{
    static float flat[8192][8];
    static uint8_t asked[PIECES], hit[PIECES];
    const uint32_t nodes = MEM32(model + 0x58), count = MEM32(model + 0x5C), surfaces = MEM32(model + 0x98);
    uint32_t n = 0, gone = 0;
    memset(asked, 0, sizeof asked); memset(hit, 0, sizeof hit);
    for (uint32_t i = 0; i < count && n < 8192; ++i) {
        const uint32_t node = nodes + i * 0x90, flags = MEM32(surfaces + (MEM32(node + 0x34) << 6) + 4);
#ifndef __vita__
        if (getenv("P2_MIRRORS") && flags & 0x2C000000u) {
            char name[64] = "none";
            if (MEM32(surfaces + (MEM32(node + 0x34) << 6))) object_name(name, MEM32(surfaces + (MEM32(node + 0x34) << 6)));
            host_log("NODE %u flags %08X corners %u, %s, at %.0f %.0f %.0f radius %.0f, plane %.2f %.2f %.2f\n", (unsigned)i, (unsigned)flags, MEM8(node + 0x6E), name, (double)MEMF(node + 0x44), (double)MEMF(node + 0x48),
                     (double)MEMF(node + 0x4C), (double)MEMF(node + 0x50), (double)MEMF(node), (double)MEMF(node + 4), (double)MEMF(node + 8));
        }
#endif
        const uint32_t behind = MEM8(node + 0x6C), front = MEM8(node + 0x6D);
        if (flags & PORTAL && behind != front && MEM8(node + 0x6E)) {
            if (doors == DOORS) full(17, "ways between zones");
            else { door[doors].behind = (uint8_t)behind; door[doors].front = (uint8_t)front; memcpy(door[doors].plane, GPTR(node), 16); memcpy(door[doors].ball, GPTR(node + 0x44), 16);
                const uint32_t corners = MEM8(node + 0x6E), list = MEM32(model + 0x68) + 8 * MEM32(node + 0x30);
                door[doors].corners = 0;                /* FVert: the number of a point, and a side */
                if (corners <= DOOR_CORNERS) for (; door[doors].corners < corners; ++door[doors].corners) {
                    const uint32_t point = MEM32(list + 8 * door[doors].corners);
                    if (point >= MEM32(model + 0x8C)) { door[doors].corners = 0; break; }
                    memcpy(door[doors].corner[door[doors].corners], GPTR(MEM32(model + 0x88) + 12 * point), 12);
                }
#ifndef __vita__
                float worst = 0;
                for (uint32_t k = 0; k < door[doors].corners; ++k) {
                    const float *const q = door[doors].corner[k], *const f = door[doors].plane, off = fabsf(q[0] * f[0] + q[1] * f[1] + q[2] * f[2] - f[3]);
                    if (off > worst) worst = off;
                }
                if (getenv("P2_ZONES")) host_log("DOOR %u: zones %u and %u, %u of %u corners, at most %.2f off the plane\n", (unsigned)doors, (unsigned)behind, (unsigned)front, (unsigned)door[doors].corners, (unsigned)corners, (double)worst);
#endif
                ++doors; }
        }
        if (flags & MIRRORED && MEM8(node + 0x6E)) {
            if (mirrors == MIRRORS) full(15, "mirrors");
            else { memcpy(mirror[mirrors], GPTR(node), 16); memcpy(mirror[mirrors++] + 4, GPTR(node + 0x44), 16); }
        }
        if (!(flags & NEVER_DRAWN) || !MEM8(node + 0x6E)) continue;
        memcpy(flat[n], GPTR(node), 16);
        memcpy(flat[n++] + 4, GPTR(node + 0x44), 16);
    }
    const uint16_t *const in = (const uint16_t *)(const void *)own_indices.data;
    for (uint32_t k = 0; k < pieces; ++k) {
        const piece *const p = &all->piece[k];
        /* The ground is no wall: in Greenbelt2 a window to the sky lies in the very plane of a flat part of it, and the ground had holes there. */
        if (p->indices != &own_indices || p->primitive != 4 || ((const d3d_state *)(const void *)all->look[p->look])->stream[0].stride != WALL_STRIDE) continue;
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
                if (on) { hit[p->section] += !on_a_drawn_wall((const float (*)[3])c, model, f[7]); break; }
            }
        }
    }
    for (uint32_t k = 0; k < pieces; ++k) {
        const uint32_t of = all->piece[k].section;
        if (asked[of] && 10 * hit[of] >= 9 * asked[of]) { all->ball[3][k] = 2 * FAR_AWAY; ++gone; }
    }
    /* Before a mirror the game draws its surface once without a material and from both sides, to mark where the reflection goes. Seen from behind, where the game shows the room
     * through it, that was a grey plate: a window of the police station. */
    uint32_t marks_of_mirrors = 0;
    for (uint32_t k = 0; k < pieces && mirrors; ++k) {
        const piece *const p = &all->piece[k];
        if (p->indices != &own_indices || p->primitive != 4 || all->ball[3][k] > FAR_AWAY || ((const d3d_state *)(const void *)all->look[p->look])->render[RS_CULL] != 1) continue;
        uint32_t t = 0;
        for (; t < p->count; ++t) {
            float c[3][3];
            uint32_t i = 0;
            for (; i < 3; ++i) memcpy(c[i], corner(p, in[p->first + 3 * t + i]), 12);
            for (i = 0; i < mirrors && !lies_in((const float (*)[3])c, mirror[i], mirror[i] + 4); ++i) { }
            if (i == mirrors) break;
        }
        if (t == p->count) { all->ball[3][k] = 2 * FAR_AWAY; ++marks_of_mirrors; }
    }
    /* In some levels such surfaces share a section with others, as the windows to the sky of EastMall, which were black. There single triangles are taken out: those for
     * which the smallest wall that they lie in is never drawn. */
    uint16_t *const out = (uint16_t *)(void *)own_indices.data;
    uint32_t single = 0;
    for (uint32_t k = 0; k < pieces && n; ++k) {
        const piece *const p = &all->piece[k];
        static uint16_t close[8192];
        uint32_t m = 0;
        if (p->indices != &own_indices || p->primitive != 4 || all->ball[3][k] > FAR_AWAY || ((const d3d_state *)(const void *)all->look[p->look])->stream[0].stride != WALL_STRIDE) continue;
        for (uint32_t i = 0; i < n; ++i) {
            const float *const f = flat[i], a = f[4] - all->ball[0][k], b = f[5] - all->ball[1][k], d = f[6] - all->ball[2][k], far = f[7] + all->ball[3][k];
            if (a * a + b * b + d * d <= far * far) close[m++] = (uint16_t)i;
        }
        for (uint32_t t = 0; t < p->count && m; ++t) {
            uint16_t *const three = out + p->first + 3 * t;
            float c[3][3], least = 1e30f;
            if (three[0] == three[1]) continue;
            for (uint32_t i = 0; i < 3; ++i) memcpy(c[i], corner(p, three[i]), 12);
            for (uint32_t i = 0; i < m; ++i) if (flat[close[i]][7] < least && lies_in((const float (*)[3])c, flat[close[i]], flat[close[i]] + 4)) least = flat[close[i]][7];
            if (least == 1e30f) continue;
            const int drawn = on_a_drawn_wall((const float (*)[3])c, model, least);
#ifndef __vita__
            if (!drawn && getenv("P2_ZONES")) host_log("SINGLE %.0f %.0f %.0f | %.0f %.0f %.0f | %.0f %.0f %.0f, least %.0f\n", (double)c[0][0], (double)c[0][1], (double)c[0][2], (double)c[1][0], (double)c[1][1], (double)c[1][2],
                                                       (double)c[2][0], (double)c[2][1], (double)c[2][2], (double)least);
            if (!drawn && getenv("P2_KEEP")) continue;
#endif
            if (!drawn) { three[1] = three[2] = three[0]; ++single; }
        }
    }
    host_log("WORLD %u of %u nodes are never drawn, %u pieces and %u single triangles left out; %u mirrors, %u pieces only mark them, %u ways between zones\n", (unsigned)n, (unsigned)count, (unsigned)gone, (unsigned)single, (unsigned)mirrors, (unsigned)marks_of_mirrors, (unsigned)doors);
}

#ifndef __vita__
/* For a test: how the game draws what lies in a mirror. */
static void tell_mirror(const d3d_state *s, const d3d_draw *d)
{
    static uint32_t told;
    if (!getenv("P2_PLATE") || !ready || told >= 60 || d->primitive != 4 || d->index_size != 2 || !d->index || !s->stream[0].buffer || s->world[12] != 0) return;
    const uint16_t *const i = (const uint16_t *)d->index + d->first;
    const d3d_element *const e = &s->layout.element[VR_POSITION];
    if (!e->present || s->layout.transformed || !s->stream[e->stream].buffer) return;
    for (uint32_t t = 0; t < d->count; ++t) {
        float c[3][3];
        for (int q = 0; q < 3; ++q) memcpy(c[q], s->stream[e->stream].buffer->data + (s->base_vertex + i[3 * t + (uint32_t)q]) * s->stream[e->stream].stride + e->offset, 12);
        for (uint32_t m = 0; m < mirrors; ++m) if (lies_in((const float (*)[3])c, mirror[m], mirror[m] + 4)) {
            ++told;
            host_log("PLATE frame %u mirror %u at %.0f %.0f %.0f, %u triangles, blend %u %u %u, test %u, cull %u, write %u, stencil %u, mask %X, ops %u %u (%u %u), textures %d %d, lighting %u, factor %08X, eye %.0f %.0f %.0f\n", (unsigned)d3d8_frames, (unsigned)m,
                     (double)mirror[m][4], (double)mirror[m][5], (double)mirror[m][6], (unsigned)d->count, (unsigned)s->render[RS_ALPHABLEND], (unsigned)s->render[RS_SRCBLEND], (unsigned)s->render[RS_DESTBLEND], (unsigned)s->render[RS_ALPHATEST],
                     (unsigned)s->render[RS_CULL], (unsigned)s->render[RS_ZWRITE], (unsigned)s->render[52], (unsigned)s->render[168], (unsigned)s->stage[0][TS_COLOROP], (unsigned)s->stage[1][TS_COLOROP], (unsigned)s->stage[0][2], (unsigned)s->stage[0][3],
                     s->texture[0] != NULL, s->texture[1] != NULL, (unsigned)s->render[RS_LIGHTING], (unsigned)s->render[60], (double)s->view[12], (double)s->view[13], (double)s->view[14]);
            return;
        }
    }
}
#endif
/* First what hides, then what lies over the same triangles once more, pass by pass, then what lets something through. */
static uint32_t stage_of(const piece *p)
{
    const uint32_t *x = ((const d3d_state *)(const void *)all->look[p->look])->render;
    return !x[RS_ALPHABLEND] ? 0 : !x[RS_ZWRITE] ? 1 + p->pass : 100;
}
/* Within one object: first what is solid, then what lets something through, each in the order of the mesh. In rwsblock the pole of a curtain rack was drawn over the cloth, which
 * hangs in front of it and does not write its depth. */
static int after(const piece *a, const piece *b)
{
    const int over_a = stage_of(a) != 0, over_b = stage_of(b) != 0;
    return over_a != over_b ? over_a : a->section > b->section;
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
#define SHOWN 1024u                         /* a shop of EastMall has more than 384, and boxes of games were missing there */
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
typedef struct { uint32_t actor, number, mesh, skin, place[6], size[7]; uint16_t model, lit, tries, sure, alone; float reach, world[16], ball[4], tried[3]; uint32_t try_at;     uint8_t sorted;
} thing_kept;
static thing_kept thing[THINGS];
#define GOES_TO_LIST (0x7C / 4)            /* in the record that the game makes of an object */
static struct { uint32_t mesh, skin, first, count; float reach; } model[MODELS];
static uint8_t model_sorted[MODELS];       /* the game puts it on the list of what lets something through, even if nothing of it does: the frame of a glass door */
static uint16_t model_piece[MODEL_PIECES];
static struct shown_thing { uint16_t model, lit, own; uint32_t ambient, in_view; float far, reach, world[16]; } shown[SHOWN];
static void puff_new(uint32_t actor);
static void glow_new(uint32_t actor);
static void passing_new(uint32_t actor);
static uint32_t puffs, lamp_glows;
static uint32_t things, models, model_pieces, shown_things, split, things_in_view, thing_draws, things_noted;
static uint64_t things_time;
static uint32_t level_noted;
static uint32_t known[1u << 14];            /* one bit for the number of each object that is in thing[] */
static struct { uint32_t fixed, fixed_bit, hidden, hidden_bit, gone, gone_bit, skins; } of;

/* An object may be drawn without light (bUnlit, or that of its base, 983776F0): white, and with another look, as its texture then counts once and not twice. So the same
 * mesh with and without light are two models. Before, the blue doors of suburbs-3 had the look of one without light, half as bright as they should be. */
static int without_light(uint32_t actor)
{
    if (MEM8(actor + 0x19C) & 8 && MEM32(actor + BASE)) actor = MEM32(actor + BASE);
    return MEM8(actor + 0x19C) & 1;
}
static uint32_t skin_of(uint32_t actor)
{
    if (MEM32(actor + of.fixed) & of.fixed_bit) return actor;       /* its light is in vertices of its own */
    const uint32_t list = MEM32(actor + of.skins), count = MEM32(actor + of.skins + 4);
    return (count && count < 32 ? mix(9, GPTR(list), count) & ~1u : 0) | (uint32_t)without_light(actor);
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
    static uint32_t record[0x24] __attribute__((aligned(16)));
    const uint32_t a = t->actor, mesh = MEM32(a + STATIC_MESH);
    const uint32_t skin = skin_of(a);
    if (mesh != t->mesh || skin != t->skin) { t->mesh = mesh; t->skin = skin; t->model = (uint16_t)model_of(mesh, t->skin); t->place[0] = ~t->place[0]; }
    if (!memcmp(t->place, GPTR(a + PLACE), sizeof t->place) && !memcmp(t->size, GPTR(a + SIZE), sizeof t->size)) return;
    memcpy(t->place, GPTR(a + PLACE), sizeof t->place);
    memcpy(t->size, GPTR(a + SIZE), sizeof t->size);
    g_ecx = a;
    guest_call(MEM32(MEM32(a) + TO_WORLD), 1, (uint32_t[]){ADDRESS(matrix)}, 1);
    memcpy(t->world, matrix, 64);
    t->reach = t->model != UNKNOWN ? model[t->model].reach * largest(matrix) : 0;
    /* the game's ball around it, which need not have its middle where the object is: a long wall, a pole */
    g_ecx = ADDRESS(record);
    guest_call(0x98459420u, 1, &t->actor, 1);
    memcpy(t->ball, &record[0x64 / 4], 16);
    t->sorted = record[GOES_TO_LIST] != 0;
    if (t->model != UNKNOWN && t->sorted) model_sorted[t->model] = 1;
}
static void thing_new(uint32_t a, int also_fixed)
{
    if (!a || MEM8(a + DRAWN_AS) != 8 || !MEM32(a + STATIC_MESH) || (!also_fixed && MEM32(a + of.fixed) & of.fixed_bit) || (things == THINGS && full(1, "objects"))) return;
    const uint32_t number = MEM32(a + 4);
    if (number >= sizeof known * 8 || known[number >> 5] >> (number & 31) & 1) return;
    known[number >> 5] |= 1u << (number & 31);
    thing_kept *t = &thing[things++];
    memset(t, 0, sizeof *t);
    t->actor = a; t->number = number;
    thing_look(t);
}
/* AActor::GetLODStaticMesh(distance): an object may have simpler meshes that stand in for its own from some distance on. What is noted for this renderer is drawn from all
 * distances, so it has to be the full one; the stand-ins also have another number of vertices. */
void __real_sub_983AF030(void);
void __wrap_sub_983AF030(void)
{
    if (ready && !learning && !body_waits()) { __real_sub_983AF030(); return; }
    g_eax = MEM32(g_ecx + STATIC_MESH);
    g_esp += 8;
}
/* Two objects on one bone have the same matrix, as the badge and the belt of an officer, and the belt got the shape of the badge. Each mesh has its vertices for itself, so
 * their number tells whose they are. */
static int corners_of(uint32_t mesh, const d3d_buffer *corners) { return corners && corners->length == MEM32(mesh + 0x68) * MESH_STRIDE; }
static void pane_new(uint32_t a, uint32_t place);
static void things_note(uint32_t level)
{
    if (!of.fixed) {
        of.fixed = object_variable("Actor", "bStatic"); of.fixed_bit = object_switch("Actor", "bStatic");
        of.hidden = object_variable("Actor", "bHidden"); of.hidden_bit = object_switch("Actor", "bHidden");
        of.gone = object_variable("Actor", "bDeleteMe"); of.gone_bit = object_switch("Actor", "bDeleteMe");
        of.skins = object_variable("Actor", "Skins");
    }
    const uint32_t list = MEM32(level + 0x2C), count = MEM32(level + 0x30);
    for (uint32_t i = 2; i < count; ++i) { thing_new(MEM32(list + 4 * i), 0); puff_new(MEM32(list + 4 * i)); glow_new(MEM32(list + 4 * i)); passing_new(MEM32(list + 4 * i)); }
    things_noted = 1; level_noted = level;
}
/* CullDistance: an object is drawn only nearer than that, or, if it is below 0, only farther away. Junkyard has two objects in the place of each pile of tires, one of 828
 * triangles up to 3000 and one of 80 beyond. While the level is collected the game leaves out none of them (fast_view.c), and here each picture chooses. The game measures
 * from the place of whom the player sees through, not from the eye. */
#define CULL_DISTANCE 0x1A4u
#define RANGES 2048u
static uint16_t range_of[PIECES];           /* 0: seen from all distances, else a range and one */
static struct { float at[3], cull; uint32_t tag; } range[RANGES];
static uint32_t ranges;
/* A zone may also name tags: objects that are not drawn while the player is in it. */
#define ZONE_OF 0xDCu                       /* of an actor: its zone */
#define TAG 0x48u
#define ZONE_TAGS 0x360u                    /* a list of the zone */
static uint32_t zone_tag[64], zone_tags;    /* of all zones of the level */
static void zone_tags_find(uint32_t list, uint32_t count)
{
    static uint32_t zone[256];
    uint32_t zones = 0;
    zone_tags = 0;
    for (uint32_t i = 2; i < count; ++i) {
        const uint32_t a = MEM32(list + 4 * i), z = a ? MEM32(a + ZONE_OF) : 0;
        uint32_t q = 0;
        while (q < zones && zone[q] != z) ++q;
        if (!z || q < zones || zones == 256) continue;
        zone[zones++] = z;
        for (uint32_t k = 0; k < MEM32(z + ZONE_TAGS + 4); ++k) {
            const uint32_t tag = MEM32(MEM32(z + ZONE_TAGS) + 4 * k);
            uint32_t n = 0;
            while (n < zone_tags && zone_tag[n] != tag) ++n;
            if (n == zone_tags && (zone_tags < 64 || !full(22, "tags of zones"))) zone_tag[zone_tags++] = tag;
        }
    }
    host_log("WORLD %u zones with objects, which leave out %u tags\n", (unsigned)zones, (unsigned)zone_tags);
}
static uint32_t tag_of(uint32_t a)          /* 0 if no zone leaves it out */
{
    for (uint32_t n = 0; n < zone_tags; ++n) if (zone_tag[n] == MEM32(a + TAG)) return zone_tag[n];
    return 0;
}
static int left_out_here(uint32_t tag, const world_camera *c)
{
    for (uint32_t n = 0; tag && n < c->tags; ++n) if (c->tag[n] == tag) return 1;
    return 0;
}
int world_test_collecting(void) { return !ready; }
static int out_of_range(const float *at, float cull, const world_camera *c)
{
    if (cull == 0 || !c->ranged) return 0;
    const float x = c->viewer[0] - at[0], y = c->viewer[1] - at[1], z = c->viewer[2] - at[2], far = x * x + y * y + z * z;
    return cull > 0 ? far > cull * cull : far < cull * cull;
}
/* The game goes from room to room, unless the eye is in no zone: what is in no room is not drawn. */
static int in_no_room(uint32_t a, const world_camera *c) { return c->eye_zone && !MEM32(a + 0xB0); }
static int actor_out_of_range(uint32_t a, const world_camera *c) { return (c->tags && left_out_here(MEM32(a + TAG), c)) || out_of_range(GPTR(a + PLACE), MEMF(a + CULL_DISTANCE), c); }
static void range_new(uint32_t a, uint32_t place)
{
    const uint32_t mesh = MEM32(a + STATIC_MESH);
    if ((MEMF(a + CULL_DISTANCE) == 0 && !tag_of(a)) || (ranges == RANGES && full(21, "objects with a distance"))) return;
    memcpy(range[ranges].at, GPTR(a + PLACE), 12); range[ranges].tag = tag_of(a); range[ranges++].cull = MEMF(a + CULL_DISTANCE);
    for (uint32_t k = 0; k < pieces; ++k) if (all->piece[k].place == place && !range_of[k] && corners_of(mesh, all->piece[k].stream[0])) range_of[k] = (uint16_t)ranges;
}
/* The game goes from zone to zone through the ways between them, and draws an object only if it reaches into a zone that is seen and lies in the part of the picture through
 * which it is seen. Without that, buildings stood in the sky over the walls of MilitaryBase2, where whoever made the level relied on it. */
#define ROOMED 6144u
static struct { uint64_t zones; float ball[4]; } roomed[ROOMED];
static uint16_t roomed_of[PIECES];          /* 0: always drawn, else the place in roomed[] and one */
static uint32_t roomeds;
int world_rooms = 1;                        /* "do rooms 0": without */
static void rooms_new(uint32_t a, uint32_t place)
{
    const uint32_t mesh = MEM32(a + STATIC_MESH), count = MEM32(a + 0xB0), list = MEM32(a + 0xAC), rooms = level_model ? MEM32(level_model + 0xC0) : 0, most = level_model ? MEM32(level_model + 0xC4) : 0;
    uint64_t zones = 0;
    if (!count || !rooms || (roomeds == ROOMED && full(24, "objects in rooms"))) return;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t room = MEM32(list + 4 * i), zone = room < most ? MEM32(rooms + 20 * room) : 0;
        if (!zone || zone >= 64) return;
        zones |= (uint64_t)1 << zone;
    }
    float *const ball = roomed[roomeds].ball;
    uint32_t n = 0;
    for (int again = 0; again < 2; ++again) for (uint32_t k = 0; k < pieces; ++k) {       /* the middle of its pieces, then how far they reach */
        if (all->piece[k].place != place || all->ball[3][k] > FAR_AWAY || !corners_of(mesh, all->piece[k].stream[0])) continue;
        if (!again) { if (!n++) memset(ball, 0, 16); for (int x = 0; x < 3; ++x) ball[x] += all->ball[x][k]; continue; }
        float d = 0;
        for (int x = 0; x < 3; ++x) d += (all->ball[x][k] - ball[x] / (float)n) * (all->ball[x][k] - ball[x] / (float)n);
        d = sqrtf(d) + all->ball[3][k];
        if (d > ball[3]) ball[3] = d;
        /* two objects in one place: both have to be out of sight, so neither is asked */
        roomed_of[k] = roomed_of[k] ? UINT16_MAX : (uint16_t)(roomeds + 1);
    }
    if (!n) return;
    for (int x = 0; x < 3; ++x) ball[x] /= (float)n;
    roomed[roomeds++].zones = zones;
}
/* The same for walls: the zones on both sides of each triangle. The game draws those of a room only when it sees the room. */
static void walls_rooms(void)
{
    uint32_t known_ones = 0;
    if (!doors || doors == DOORS) return;
    for (uint32_t k = 0; k < pieces; ++k) {
        const piece *const p = &all->piece[k];
        uint64_t zones = 0;
        uint32_t t = 0;
        if (p->indices != &own_indices || p->primitive != 4 || all->ball[3][k] > FAR_AWAY || ((const d3d_state *)(const void *)all->look[p->look])->stream[0].stride != WALL_STRIDE) continue;
        if (roomeds == ROOMED && full(24, "objects in rooms")) break;
        for (; t < p->count; ++t) {
            const uint64_t here = triangle_zones(p, t);
            if (!here) break;                       /* in no room, or in one without a bit: it stays */
            zones |= here;
        }
        if (t < p->count || !zones) continue;
        for (int x = 0; x < 4; ++x) roomed[roomeds].ball[x] = all->ball[x][k];
        roomed[roomeds++].zones = zones; roomed_of[k] = (uint16_t)roomeds; ++known_ones;
    }
    host_log("WORLD %u pieces of walls belong to rooms\n", (unsigned)known_ones);
}
static int in_hidden_rooms(uint32_t which, const world_camera *c)
{
    const float *const ball = roomed[which].ball, *const v = c->view, deep = ball[0] * v[2] + ball[1] * v[6] + ball[2] * v[10] + v[14];
    const uint64_t seen = roomed[which].zones & c->zones;
    if (!seen) return 1;
    if (deep < ball[3] + 8) return 0;
    for (uint32_t z = 1; z < 64; ++z) if (seen >> z & 1) {
        int in = 1;
        for (int x = 0; x < 2; ++x) {
            const float size = c->projection[5 * x], at = size * (ball[0] * v[x] + ball[1] * v[4 + x] + ball[2] * v[8 + x] + v[12 + x]) / deep, r = 1.1f * size * ball[3] / (deep - ball[3]);
            in &= at + r >= c->zone_box[z][x] && at - r <= c->zone_box[z][2 + x];
        }
        if (in) return 0;
    }
    return 1;
}
static uint32_t around_of(const piece *p) { return ((const d3d_state *)(const void *)all->look[p->look])->render[RS_AMBIENT]; }
static void things_find_models(void)
{
    const uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx;
    uint32_t found = 0, strange = 0;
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
        /* A fixed object may stand in the very same place, as the foot of a rack with clothes. The light around tells whose piece it is. */
        uint32_t color = 0, mine = 0;
        object_light(t->actor, &color);
        color = color >> 1 & 0x7F7F7F;
        uint32_t fits = 0;
        for (uint32_t k = 0; k < pieces; ++k) fits += all->piece[k].place == q && corners_of(t->mesh, all->piece[k].stream[0]);
        if (!fits) { ++strange; continue; }
        for (uint32_t k = 0; k < pieces; ++k) mine += all->piece[k].place == q && corners_of(t->mesh, all->piece[k].stream[0]) && (around_of(&all->piece[k]) & 0xFFFFFF) == color;
        for (uint32_t k = 0; k < pieces; ++k) {
            if (all->piece[k].place != q || !corners_of(t->mesh, all->piece[k].stream[0]) || (mine && (around_of(&all->piece[k]) & 0xFFFFFF) != color)) continue;
            if (fresh && model_pieces + n < MODEL_PIECES) {
                float d = 0;
                for (int x = 0; x < 3; ++x) d += (all->ball[x][k] - t->world[12 + x]) * (all->ball[x][k] - t->world[12 + x]);
                d = sqrtf(d) + all->ball[3][k];
                if (d > reach && d < FAR_AWAY) reach = d;
                /* In the order in which the game draws them: each pane of a window with its reflection before the next pane. */
                uint32_t to = model_pieces + n++;
                for (; to > model_pieces && after(&all->piece[model_piece[to - 1]], &all->piece[k]); --to) model_piece[to] = model_piece[to - 1];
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
    zone_tags_find(list, count);
    for (uint32_t i = 2; i < count; ++i) {
        static float matrix[16];
        const uint32_t a = MEM32(list + 4 * i);
        uint32_t q = 0;
        if (!a || !(MEM32(a + of.fixed) & of.fixed_bit) || MEM8(a + DRAWN_AS) != 8 || !MEM32(a + STATIC_MESH) || MEM32(a + of.hidden) & of.hidden_bit) continue;
        g_ecx = a;
        guest_call(MEM32(MEM32(a) + TO_WORLD), 1, (uint32_t[]){ADDRESS(matrix)}, 1);
        while (q < places && memcmp(all->world[q], matrix, 64)) ++q;
        /* The game goes from room to room, so that it never draws what is in none: a facade of EastMall, black, hid a part of the sky. */
        const int nowhere = !MEM32(a + 0xB0);
        if (q < places) { owned[q] = nowhere && owned[q] != 1 ? 2 : 1; range_new(a, q); rooms_new(a, q); pane_new(a, q); }
        else if (!nowhere) { thing_new(a, 1); ++fixed; }
    }
    host_log("WORLD %u objects lie where only others were drawn\n", (unsigned)strange);
    uint32_t roomless = 0;
    for (uint32_t k = 0; k < pieces; ++k) if (owned[all->piece[k].place] == 2 && all->ball[3][k] <= FAR_AWAY) { all->ball[3][k] = 2 * FAR_AWAY; ++roomless; }
    host_log("WORLD %u pieces are in no room\n", (unsigned)roomless);
    host_log("WORLD %u fixed objects are seen only from some distances\n", (unsigned)ranges);
    /* What is left belongs to no object of the level that has a mesh: weapons and hats of people, who are somewhere else by now. Walls and ground lie at 0. */
    uint32_t nobody = 0;
    for (uint32_t k = 0; k < pieces; ++k) {
        const float *m = all->world[all->piece[k].place];
        if (owned[all->piece[k].place] || all->ball[3][k] > FAR_AWAY || (m[12] == 0 && m[13] == 0 && m[14] == 0)) continue;
        all->ball[3][k] = 2 * FAR_AWAY; ++nobody;
    }
    host_log("WORLD %u pieces belong to no object\n", (unsigned)nobody);
    g_eax = eax; g_ecx = ecx; g_edx = edx;
    for (uint32_t i = 0; i < things; ++i) { thing_kept *t = &thing[i]; t->model = (uint16_t)model_of(t->mesh, t->skin); t->reach = t->model != UNKNOWN ? model[t->model].reach * largest(t->world) : 0; if (t->model != UNKNOWN && t->sorted) model_sorted[t->model] = 1; }
    host_log("WORLD %u objects, %u of them found in the picture, %u models with %u pieces, %u sets of lights; %u that never move were not drawn\n", (unsigned)things, (unsigned)found, (unsigned)models, (unsigned)model_pieces, (unsigned)lits, (unsigned)fixed);
}
/* The engine leaves out small things that are far away, also in the frame that shows the whole level, and others come into being later. When one without a model
 * comes into view, the game draws one frame itself, and what it draws with that object's matrix becomes the model. */
static struct { uint32_t thing, count, first; float reach; uint16_t lit, mixed; const d3d_buffer *corners; } learnt[LEARNT];
static uint32_t frame_number;
static void learn_draw(const d3d_state *s, const d3d_draw *d)
{
    static uint8_t look[HEAD] __attribute__((aligned(8)));
    uint32_t n = 0, k = 0;
    /* Two things on one bone have the same matrix. Each has its own vertices, and the game draws them in the order in which they are waited for. */
    while (n < learning && (memcmp(thing[learnt[n].thing].world, s->world, 64) || !corners_of(thing[learnt[n].thing].mesh, s->stream[0].buffer)
                            || (learnt[n].corners && learnt[n].corners != s->stream[0].buffer))) ++n;
    for (uint32_t i = n + 1; i < learning; ++i) if (learnt[i].corners == s->stream[0].buffer && !memcmp(thing[learnt[i].thing].world, s->world, 64)) n = i;
    if (n == learning || d->vertices || s->layout.transformed || !d->index || !s->indices || d->index != s->indices->data || !s->layout.element[VR_POSITION].present) return;
    if ((pieces == PIECES || model_pieces == MODEL_PIECES) && full(8, "pieces")) return;
    for (int i = 0; i < D3D_STREAMS; ++i) if (s->stream[i].buffer && (s->stream[i].buffer->o.usage & 0x200 || s->stream[i].buffer->o.pool == 2)) return;
    if (learnt[n].count && learnt[n].first + learnt[n].count != model_pieces) { learnt[n].mixed = 1; return; }       /* another one came between */
    d3d_state *l = (d3d_state *)(void *)look;
    memcpy(look, s, HEAD);
    memset(l->view, 0, 64); memset(l->world, 0, 64); memset(l->projection, 0, 64);
    tidy(l, s);
    for (int i = 0; i < D3D_STREAMS; ++i) l->stream[i].buffer = NULL;
    l->indices = NULL; l->base_vertex = 0; l->render[RS_AMBIENT] = 0;
    const uint32_t lh = mix(77, look, HEAD / 4);
    while (k < looks && all->look_hash[k] != lh) ++k;
    if (k == looks) {
        if (looks == LOOKS && full(7, "looks")) return;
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
static int in_sight(uint32_t a);
int world_test_learn_every;                 /* for tests ("do learn N"): one frame in so many as if there were something to learn */
int world_test_learning(void) { return learning || body_waits() || (world_test_learn_every && frame_number % (uint32_t)world_test_learn_every == 0); }
static const d3d_surface *muted;
void world_test_mute(int on) { muted = on ? d3d8_state.target : NULL; }
int world_test_muted(const d3d_state *s) { return muted && s->target == muted; }
static void learnt_now(void);
void world_test_learnt(void)
{
    const uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx;       /* the game's drawing has just returned */
    learnt_now();
    g_eax = eax; g_ecx = ecx; g_edx = edx;
}
static float eye_now[3];
static void learnt_now(void)
{
    moves_match();
    bodies_learnt();
    if (!learning) return;
    uint32_t got = 0, mixed = 0;
    for (uint32_t n = 0; n < learning; ++n) {
        thing_kept *t = &thing[learnt[n].thing];
        if (!learnt[n].count) {
            char name[64];
            object_name(name, t->mesh);
            host_log("WORLD not learnt: %s of actor %u, try %u, at %.0f %.0f %.0f\n", name, (unsigned)t->number, (unsigned)t->tries + 1, (double)t->world[12], (double)t->world[13], (double)t->world[14]);
            if (in_sight(t->actor)) ++t->sure;
            memcpy(t->tried, eye_now, sizeof t->tried);
            ++t->tries; t->try_at = frame_number + (30u << (t->tries < 6 ? t->tries : 6)); continue; }
        /* Objects with a see-through part are drawn in two goes, with others between. What was noted then lacks a part: once more, with no other object waited for. */
        if (learnt[n].mixed) { t->alone = 1; ++mixed; continue; }
        ++got;
        t->alone = 0;
        t->lit = learnt[n].lit;
        if ((models == MODELS && full(9, "models")) || model_of(t->mesh, t->skin) != UNKNOWN) continue;
#ifdef PHASES
        {
            char name[64], line[200];
            int at = 0;
            line[0] = 0;
            object_name(name, t->mesh);
            for (uint32_t k = 0; k < learnt[n].count && at < 130; ++k) {
                const piece *const p = &all->piece[model_piece[learnt[n].first + k]];
                const d3d_texture *const x = ((const d3d_state *)(const void *)all->look[p->look])->texture[0];
                char of_texture[64] = "no texture";
                if (stands_in(x)) texture_name(of_texture, (uint32_t)(((const uint8_t *)x - (const uint8_t *)texture) / (ptrdiff_t)sizeof *texture));
                at += snprintf(line + at, sizeof line - (size_t)at, ", %u of %.40s", (unsigned)p->count, of_texture);
            }
            host_log("WORLD model %s: %u draws%s\n", name, (unsigned)learnt[n].count, line);
        }
#endif
        model[models].mesh = t->mesh; model[models].skin = t->skin; model[models].first = learnt[n].first; model[models].count = learnt[n].count;
        model[models++].reach = learnt[n].reach / largest(t->world);
    }
    if (got) for (uint32_t i = 0; i < things; ++i) if (thing[i].model == UNKNOWN) {
        thing_kept *t = &thing[i];
        t->model = (uint16_t)model_of(t->mesh, t->skin);
        if (t->model != UNKNOWN) { t->reach = model[t->model].reach * largest(t->world); model_sorted[t->model] |= t->sorted; }
    }
    host_log("WORLD frame %u: %u of %u objects learnt from the game's own picture, %u mixed; %u models, %u looks\n", (unsigned)frame_number, (unsigned)got, (unsigned)learning, (unsigned)mixed, (unsigned)models, (unsigned)looks);
    learning = 0;
}
static int by_model(const void *a, const void *b) { return (int)*(const uint16_t *)a - (int)*(const uint16_t *)b; }
/* The lamps on an object that is not fixed are found as for people, and again when it has moved and now and then, as lamps go on and off. Before, only the one object
 * in whose picture a model was learnt had its lamps, and the others of the same model stayed dark: every second blue door of suburbs-3. */
#define OWN_LAMPS 2048u
static struct { uint32_t number, frame, count, place[6], passing; float ball[4]; d3d_light lamp[LAMPS]; } own_lamps[OWN_LAMPS];
static uint32_t lamps_of(uint32_t a, uint32_t level, uint32_t model, const float *ball, d3d_light *to);
#define PASSING 64u
static uint32_t passing[PASSING][0x40 / 4] __attribute__((aligned(16))), passing_count;       /* records of lamps that come and go, for this frame */
static int passing_near(const float *ball)
{
    for (uint32_t i = 0; i < passing_count; ++i) {
        const float *const l = (const float *)(const void *)passing[i], x = l[5] - ball[0], y = l[6] - ball[1], z = l[7] - ball[2], reach = l[11] + ball[3];
        if (x * x + y * y + z * z <= reach * reach || MEM8(passing[i][0] + 0x1CA) == 0x14) return 1;
    }
    return 0;
}
static uint32_t own_lamps_of(const thing_kept *t, uint32_t scene)
{
    static uint32_t record[0x20];
    uint32_t h = t->number * 0x9E3779B1u >> 21, n = 0;          /* 2048 places */
    /* its own place, or a free one, or one not used for a while */
    while (n < 16 && own_lamps[(h + n) % OWN_LAMPS].number != t->number) ++n;
    if (n == 16) for (n = 0; n < 16 && own_lamps[(h + n) % OWN_LAMPS].number && frame_number - own_lamps[(h + n) % OWN_LAMPS].frame < 64;) ++n;
    if (n == 16) { full(13, "lamps of objects"); return 0; }
    h = (h + n) % OWN_LAMPS;
    if (own_lamps[h].number == t->number && frame_number - own_lamps[h].frame < 32 && !memcmp(own_lamps[h].place, t->place, sizeof t->place)
        && !own_lamps[h].passing && !passing_near(own_lamps[h].ball)) return h + 1;
    const uint32_t a = t->actor;
    g_ecx = ADDRESS(record);
    guest_call(0x98459420u, 1, &a, 1);      /* DRAWN_ACTOR: the ball around it */
    own_lamps[h].number = t->number; own_lamps[h].frame = frame_number;
    memcpy(own_lamps[h].place, t->place, sizeof t->place);
    memcpy(own_lamps[h].ball, &record[0x64 / 4], 16);
    own_lamps[h].passing = (uint32_t)passing_near(own_lamps[h].ball);
    own_lamps[h].count = lamps_of(a, MEM32(a + 0x84), MEM32(scene + 0x1BC), (const float *)(const void *)&record[0x64 / 4], own_lamps[h].lamp);
    return h + 1;
}
/* ---- the order of what lets something through
 * The game puts such objects on its list by the distance from the eye to the middle of the ball around each, the farthest first (984758xx). Without that order a curtain lay
 * behind the glass of its window. */
#define PANES 1024u
static struct { uint32_t first, count; float ball[4]; } pane[PANES];        /* fixed objects that let something through */
static uint32_t panes, pane_pieces;
static uint16_t pane_piece[PIECES];
static uint8_t in_pane[PIECES];
static struct { float far; uint16_t of; uint8_t fixed; } through[PANES + SHOWN];
static uint32_t throughs;
static float eye_now[3];
static float far_from_eye(const float *ball, const float *eye)
{
    const float x = ball[0] - eye[0], y = ball[1] - eye[1], z = ball[2] - eye[2];
    return x * x + y * y + z * z;
}
/* The game has smoke and fire on that list too. Here the game's own code draws them, after our picture is done. What lets something through, lies before smoke and was
 * drawn already hides it: gratings and window panes write their depth. So what lies before smoke is held back and drawn in their turn between the clouds (held_draw).
 * The smoke is where it was when it was last drawn, hence the larger balls. There are two lists: one is filled while the other is still drawn. */
#define HELD 256u
#define PUFFS_SEEN 256u
static struct { float far; uint16_t of; uint8_t fixed; } held[2][HELD];
static struct shown_thing held_thing[2][HELD];           /* movable ones, as they were */
static uint32_t helds[2], held_filled, held_drawn;
static float puff_ball[PUFFS_SEEN][4];
static uint32_t puff_balls;
static int before_smoke(const float *b, const float *eye, float far)
{
    const float d = sqrtf(far), a[3] = {b[0] - eye[0], b[1] - eye[1], b[2] - eye[2]};
    for (uint32_t i = 0; i < puff_balls; ++i) {
        const float *const q = puff_ball[i], r = 1.15f * q[3] + 16, away = far_from_eye(q, eye), e = sqrtf(away);
        if (away * 1.1f < far) continue;
        if (d <= b[3] || e <= r) return 1;
        const float k = d / e, x = a[0] - k * (q[0] - eye[0]), y = a[1] - k * (q[1] - eye[1]), z = a[2] - k * (q[2] - eye[2]), near = 1.25f * (b[3] + k * r);
        if (x * x + y * y + z * z < near * near) return 1;
    }
    return 0;
}
static int farthest_first(const void *a, const void *b) { const float x = *(const float *)a, y = *(const float *)b; return x < y ? 1 : x > y ? -1 : 0; }
static void thing_show(const thing_kept *t, uint32_t scene)
{
    uint32_t color = 0;
    object_light(t->actor, &color);
    shown[shown_things].own = MEM32(t->actor + of.fixed) & of.fixed_bit ? 0 : (uint16_t)own_lamps_of(t, scene);
    color = without_light(t->actor) ? 0xFFFFFF : color >> 1 & 0x7F7F7F;     /* the materials count light twice, so the game gives half */
    shown[shown_things].model = t->model; shown[shown_things].lit = t->lit; shown[shown_things].ambient = color | 0xFF000000u; shown[shown_things].reach = t->reach;
    shown[shown_things].far = far_from_eye(t->ball, eye_now);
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
/* After a try in which the game did not draw it, the next one waits longer and longer, as it is mostly behind a wall. Where no wall of the level is between the eye and it,
 * it waits 8 frames: else someone who comes into view later would stay invisible for up to 1920 frames. */
#define EAGER 12u                            /* so many tries; then there is another reason */
static uint32_t tries_waited(uint32_t tries, uint32_t try_at) { return tries ? frame_number - (try_at - (30u << (tries < 6 ? tries : 6))) : 0; }
static int point_in_sight(uint32_t a, const float *point)
{
    static uint32_t result[16] __attribute__((aligned(16)));
    static float ends[6];
    memcpy(ends, eye_now, 12); memcpy(ends + 3, point, 12);
    memset(result, 0, sizeof result);
    g_ecx = MEM32(a + 0x84);
    return guest_call(0x984026B0u, 8, (uint32_t[]){ADDRESS(result), a, ADDRESS(ends), ADDRESS(ends + 3), 0x304, 0, 0, 0}, 1) != 0;     /* LINE_CHECK */
}
/* The point lies a little before the middle, as that of a poster lies in the wall. */
static int in_sight(uint32_t a)
{
    const float *const at = GPTR(a + PLACE);
    float d[3], far, point[3];
    for (int k = 0; k < 3; ++k) d[k] = eye_now[k] - at[k];
    far = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (far < 32) return 1;
    for (int k = 0; k < 3; ++k) point[k] = at[k] + d[k] * 8 / far;
    return point_in_sight(a, point);
}
/* Reflections are not drawn here. While a mirror of the level is in view, the game draws the whole picture itself. Five points of each are looked at, as a mirror may be seen
 * past an edge; once seen, it counts for some frames more, so that the two ways do not take turns. For the game's thread. */
static int mirror_seen;
int world_test_mirror(void) { return mirror_seen; }
static void mirrors_look(const world_camera *c, uint32_t player)
{
    static uint32_t seen_at;
    int seen = 0;
    for (uint32_t i = 0; i < mirrors && !seen; ++i) {
        const float *const m = mirror[i], x = m[4] - eye_now[0], y = m[5] - eye_now[1], z = m[6] - eye_now[2];
        if (eye_now[0] * m[0] + eye_now[1] * m[1] + eye_now[2] * m[2] - m[3] <= 0 || x * x + y * y + z * z > 4800.f * 4800.f || !in_picture(c, x, y, z, m[7])) continue;
        /* two directions in the plane */
        const float flat = sqrtf(m[0] * m[0] + m[1] * m[1]), reach = .6f * m[7];
        const float side[3] = {flat > .1f ? -m[1] / flat : 1, flat > .1f ? m[0] / flat : 0, 0};
        const float up[3] = {m[1] * side[2] - m[2] * side[1], m[2] * side[0] - m[0] * side[2], m[0] * side[1] - m[1] * side[0]};
        for (int k = 0; k < 5 && !seen; ++k) {
            const float a = k == 1 ? reach : k == 2 ? -reach : 0, b = k == 3 ? reach : k == 4 ? -reach : 0;
            float point[3];
            for (int q = 0; q < 3; ++q) point[q] = m[4 + q] + 8 * m[q] + a * side[q] + b * up[q];
            seen = point_in_sight(player, point);
        }
    }
    if (seen) seen_at = frame_number;
    const int yes = seen || (mirror_seen && frame_number - seen_at < 8);
    if (yes != mirror_seen) host_log("WORLD mirror %s\n", yes ? "in view: the game draws" : "out of view");
    mirror_seen = yes;
}
/* Only tries with the thing in sight are counted for that (sure). All were once, and a poster that was behind walls twelve times stayed invisible before one's eyes. */
static int may_try(uint32_t a, uint32_t tries, uint32_t sure, uint32_t try_at)
{
    if (frame_number >= try_at) return 1;
    return sure < EAGER && tries_waited(tries, try_at) % 8 == 0 && in_sight(a);
}
/* Half of a bridge in Church was in plain sight twelve times from places where the game did not draw it, and then stayed invisible when one stood before it. So each new
 * place, 6 m from the last try, is worth a try. */
static int from_elsewhere(const thing_kept *t)
{
    const float x = eye_now[0] - t->tried[0], y = eye_now[1] - t->tried[1], z = eye_now[2] - t->tried[2];
    return t->sure >= EAGER && x * x + y * y + z * z > 480.f * 480.f && tries_waited(t->tries, t->try_at) >= 8 && in_sight(t->actor);
}
static void thing_wanted(uint32_t i)
{
    const thing_kept *t = &thing[i];
    if (learning == LEARNT || (learning && (t->alone || thing[learnt[0].thing].alone)) || (!may_try(t->actor, t->tries, t->sure, t->try_at) && !from_elsewhere(t))) return;
    for (uint32_t n = 0; n < learning; ++n) if (thing[learnt[n].thing].mesh == t->mesh && thing[learnt[n].thing].skin == t->skin) return;
    memset(&learnt[learning], 0, sizeof learnt[0]);
    learnt[learning++].thing = i;
}

/* ---- people
 * Everything with bones. The game's thread lets the game pose each one in view (98497A90), as its drawing would, and copies the bones, the matrix and the light. The second
 * core moves the vertices (skin.c) into a buffer of ours and draws them. What hangs on a bone, a head or a weapon, is put into place by the game's own function and then
 * treated like a person or a thing. The looks are learnt as those of things: the game draws a frame, and what it draws with that matrix is held against the sections of the
 * mesh. A look belongs to a material of the mesh, so it is good for all levels of detail. */
#define FOLK 1024u                          /* suburbs-3 has more than 256 people, heads and dead ones with them */
#define BODIES 128u
#define PASSES 8u                           /* in a body: draws of all its materials */
#define SEEN 160u                           /* bodies and heads in a frame; a fight in Brewery had more than 48 */
#define BONES 16384u                        /* in a frame */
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
static struct { uint32_t mesh, skin, passes, tries, sure, try_at; struct { uint16_t look, material; } pass[PASSES]; } body[BODIES];
static uint32_t bodies;
static struct { uint32_t body, mesh, lod, count, ambient, lamps; float *bones; float world[16]; d3d_light lamp[LAMPS]; } seen[SEEN];
static uint32_t seens;
static float bones_kept[BONES][12] __attribute__((aligned(16)));
static uint32_t bones_used;
static struct { uint32_t lod; d3d_buffer indices; } shape[SHAPES];
static uint32_t shapes;
static struct { uint32_t body, lod, matched, start, who; float world[16]; } body_learnt[LEARNT];
static uint32_t body_learning;

static uint32_t method(uint32_t object, uint32_t which) { return MEM32(MEM32(object) + which); }
static void folk_new(uint32_t a)
{
    if (!a || MEM8(a + DRAWN_AS) != 2 || !MEM32(a + MESH)) return;
    const uint32_t number = MEM32(a + 4);
    if (number >= sizeof known * 8 || known[number >> 5] >> (number & 31) & 1) return;
    if (folks == FOLK) { full(0, "people"); return; }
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
    if ((shapes == SHAPES && full(5, "shapes of people")) || !from || !count || count > 65536) {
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
/* The light of a record as the game gives it to the renderer, for an object with this ball around it. */
static void light_from(uint32_t light, const float *ball, d3d_light *l)
{
    const uint32_t kind = MEM8(MEM32(light) + 0x1CA);
    const int sun = kind == 0x14, cone = kind == 8 || kind == 12;
    memset(l, 0, sizeof *l);
    l->type = sun ? 3 : cone ? 2 : 1;
    for (int i = 0; i < 3; ++i) l->diffuse[i] = MEMF(light + 4 + 4 * i) * (sun ? .875f : cone ? .1f : .5f);
    if (sun || cone) memcpy(l->direction, GPTR(light + 0x20), 12);
    if (sun) return;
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
/* The lamps of the rooms that an actor is in, the strongest first (as 98476FF0), given to the graphics chip as by SetLight (98B83A90): its fall-off is only a constant and a
 * share of the distance, so that it is fitted to the near and the far side of the ball. Lamps that come and go, as the flash of a shot, are not in the lists of the rooms: passing_now. */
enum { NEAR_LAMPS = 32 };
static uint32_t lamps_near(uint32_t a, uint32_t model, const float *ball, uint32_t *found)
{
    uint32_t n = 0;
    float best[NEAR_LAMPS];
    if (without_light(a)) return 0;
    const uint32_t rooms = MEM32(a + 0xB0);
    for (uint32_t q = 0; q < rooms + (rooms != 0); ++q) {       /* after the rooms the lamps that come and go */
        const uint32_t first = q < rooms ? MEM32(MEM32(model + 0xC0) + 20 * MEM32(MEM32(a + 0xAC) + 4 * q) + 4) : 0;
        if (first == UINT32_MAX) continue;
        /* from the last on, as the game's own lists of the rooms: suns are all equally strong, and of equals the last found comes first */
        uint32_t from = q < rooms ? MEM32(model + 0xCC) + 4 * first : 0, i = from;
        if (q < rooms) while (MEM32(i)) i += 4;
        else i = 4 * passing_count;
        while (i > from) {
            i -= 4;
            const uint32_t actor = q < rooms ? MEM32(i) : passing[i / 4][0], light = q < rooms ? MEM32(actor + 0xD0) : ADDRESS(passing[i / 4]);
            if (q < rooms && light && (MEM32(light + 0x30) || MEM32(light + 0x34))) continue;      /* its record here is old; it is among those that come and go */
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
    return n;
}
static uint32_t lamps_of(uint32_t a, uint32_t level, uint32_t model, const float *ball, d3d_light *to)
{
    uint32_t found[NEAR_LAMPS], lit = 0, most = MEM8(a + 0x185);
    const uint32_t n = lamps_near(a, model, ball, found);
    /* The actor's limit counts for meshes with bones only: boxes of WestMall with a limit of 4 had 8 lamps in the game, and 4 here. */
    if (most > LAMPS || MEM8(a + DRAWN_AS) == 8) most = LAMPS;
    const int asks_walls = MEM8(a + DRAWN_AS) == 2;
    for (uint32_t k = 0; k < n && lit < most; ++k) {
        const uint32_t light = found[k];
        const int sun = MEM8(MEM32(light) + 0x1CA) == 0x14;
        if (asks_walls && !lamp_reaches(level, a, light, sun)) continue;
        light_from(light, ball, &to[lit++]);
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
static void puff_add(uint32_t a);
static void puff_hung(uint32_t a);
static void person_show(uint32_t a, uint32_t scene, const world_camera *c, int deep)
{
    static float matrix[16];
    static uint32_t size;
    const uint32_t mesh = MEM32(a + MESH), skins = MEM32(a + of.skins + 4), skin = skins && skins < 32 ? mix(9, GPTR(MEM32(a + of.skins)), skins) : 0;
    uint32_t b = 0;
    while (b < bodies && (body[b].mesh != mesh || body[b].skin != skin)) ++b;
    const uint32_t who = MEM32(a + BASE) && MEM32(a + ON_BONE) ? MEM32(a + BASE) : a;
    const int learns = b == bodies || body[b].passes || may_try(who, body[b].tries, body[b].sure, body[b].try_at);
    if (!learns) { ++people_late; return; }      /* not known, and not to be learnt now: no pose is needed */
    g_ecx = mesh;
    const uint32_t instance = guest_call(method(mesh, INSTANCE), 1, (uint32_t[]){a}, 1);
    /* A mesh without bones, which has all its corners for each moment: the flags of suburbs-4. There are few, so the game's own code draws them, with the smoke. */
    if (instance && method(instance, POSE) != PERSON_POSE && who == a) puff_add(a);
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
    if (!count || ((seens == SEEN || bones_used + count > BONES) && full(2, "people in one picture"))) return;
    for (int k = 0; k < 3; ++k) at[k] = from[0] * world[k] + from[1] * world[4 + k] + from[2] * world[8 + k] + world[12 + k];
    const uint32_t lod = detail(a, mesh, instance, scene, at[0] * v[2] + at[1] * v[6] + at[2] * v[10] + v[14]);
    if (b == bodies && (bodies < BODIES || !full(11, "kinds of people"))) { memset(&body[b], 0, sizeof body[b]); body[b].mesh = mesh; body[b].skin = skin; ++bodies; }
    if (b < BODIES && !body[b].passes) {
        uint32_t n = 0;
        ++people_late;
        while (n < body_learning && body_learnt[n].body != b) ++n;
        if (n == body_learning && n < LEARNT) {
            body_learnt[n].body = b; body_learnt[n].lod = lod; body_learnt[n].matched = 0; body_learnt[n].who = who;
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
        puff_hung(w);
        if (MEM8(w + DRAWN_AS) != 8 || !MEM32(w + STATIC_MESH)) continue;
        uint32_t t = 0;
        while (t < things && thing[t].actor != w) ++t;
        if (t == things) { thing_new(w, 0); if (t == things) continue; }
        thing_look(&thing[t]);
        MEMF(w + DRAWN_AT) = MEMF(MEM32(w + 0x80) + 0x2C4);
        if (thing[t].model == UNKNOWN) thing_wanted(t);
        else if (shown_things < SHOWN || !full(3, "objects in one picture")) thing_show(&thing[t], scene);
    }
}
static uint32_t folk_next, folk_before, thing_next, thing_before;       /* how far the list of the level's actors was looked through */
static void people_copy(uint32_t level, const world_camera *c, uint32_t scene, const float *eye)
{
#ifndef __vita__
    if (getenv("P2_THING")) for (uint32_t i = 0; i < things; ++i) {          /* a test: what is known of objects with a name */
        const thing_kept *const t = &thing[i];
        char name[64];
        static uint32_t told;
        object_name(name, t->mesh);
        if (told >= 60 || !strstr(name, getenv("P2_THING"))) continue;
        ++told;
        host_log("THING %s, actor %u, skin %08X, model %d, tries %u, reach %.1f, place %.0f %.0f %.0f\n", name, (unsigned)t->number, (unsigned)t->skin, t->model == UNKNOWN ? -1 : t->model, (unsigned)t->tries, (double)t->reach, (double)t->world[12], (double)t->world[13], (double)t->world[14]);
        if (t->model != UNKNOWN) for (uint32_t k = 0; k < model[t->model].count; ++k) {
            const piece *const p = &all->piece[model_piece[model[t->model].first + k]];
            static d3d_state s;
            memcpy(&s, all->look[p->look], HEAD);
            host_log("THING   %u triangles, ball %.0f, stage %u, textures there %d, blend %u %u %u, cull %u, corners %p\n", (unsigned)p->count, (double)all->ball[3][model_piece[model[t->model].first + k]], (unsigned)stage_of(p), with_textures(&s),
                     (unsigned)s.render[RS_ALPHABLEND], (unsigned)s.render[RS_SRCBLEND], (unsigned)s.render[RS_DESTBLEND], (unsigned)s.render[RS_CULL], (const void *)p->stream[0]);
        }
    }
#endif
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
        if (MEM32(a + of.hidden) & of.hidden_bit || actor_out_of_range(a, c) || in_no_room(a, c) || MEM8(a + DRAWN_AS) != 2 || !MEM32(a + MESH) || (MEM32(a + BASE) && MEM32(a + ON_BONE))) continue;
        const float x = MEMF(a + PLACE) - eye[0], y = MEMF(a + PLACE + 4) - eye[1], z = MEMF(a + PLACE + 8) - eye[2];
        if (x * x + y * y + z * z > end * end || !in_picture(c, x, y, z, 120)) continue;
        if (c->zones && !in_seen_zone(a, level_model, c, (const float[]){MEMF(a + PLACE), MEMF(a + PLACE + 4), MEMF(a + PLACE + 8), 150})) continue;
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
        if (looks == LOOKS && full(7, "looks")) return;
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
            if (in_sight(body_learnt[n].who)) ++body[b].sure;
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
/* Such a material may be around another one, as one that makes a texture smaller around one that moves it; then the matrix is the product of theirs. */
#define CHAIN 4u
static struct { uint32_t object[CHAIN], links, number, turned; float now[16], past[3][16]; } moves[MOVES];
static uint32_t moves_known, looks_asked;
static uint8_t look_move[LOOKS][D3D_STAGES];        /* 1 + number of the move */
static int moves_kind(uint32_t object)
{
    const uint32_t methods = MEM32(object);
    return methods == moving_kinds[0] || methods == moving_kinds[1] || methods == moving_kinds[2];
}
static int changes_texture(uint32_t object)         /* UTexScaler and UTexMatrix, which stay the same, or one of those that move */
{
    const uint32_t m = MEM32(MEM32(object) + GET_MATRIX);
    return moves_kind(object) || m == 0x982231B1u || m == 0x982279EBu;
}
static void move_matrix(uint32_t i, uint32_t time, float *to)
{
    for (uint32_t k = 0; k < moves[i].links; ++k) {
        g_ecx = moves[i].object[k];
        const uint32_t at = guest_call(MEM32(MEM32(g_ecx) + GET_MATRIX), 1, &time, 1);
        if (!at) return;
        const float *const m = GPTR(at);
        float x[16], y[16], z[16];
        if (!k) { memcpy(to, m, 64); continue; }
        memcpy(x, moves[i].turned ? m : to, 64); memcpy(y, moves[i].turned ? to : m, 64);
        for (int a = 0; a < 4; ++a) for (int b = 0; b < 4; ++b) z[4 * a + b] = x[4 * a] * y[b] + x[4 * a + 1] * y[4 + b] + x[4 * a + 2] * y[8 + b] + x[4 * a + 3] * y[12 + b];
        memcpy(to, z, 64);
    }
}
static void moves_now(uint32_t level)
{
    static uint32_t material;
    const uint32_t objects = MEM32(GOBJECTS), last = MEM32(GOBJECTS + 4), actor = MEM32(MEM32(level + 0x2C)), info = actor ? MEM32(actor + 0x80) : 0;
    if (!info) return;
    static uint32_t times[4];               /* now and in the pictures before */
    memmove(times + 1, times, 12);
    times[0] = MEM32(info + 0x2C4);
    if (!material) material = object_variable("Modifier", "Material");
    const uint32_t before = moves_known;
    /* Looked for anew until the level is collected: the first picture comes before the level's own textures are there, and then the waterfall of Napalm stood still. */
    for (uint32_t i = 0; i < last && !ready; ++i) {
        uint32_t o = MEM32(objects + 4 * i), chain[CHAIN], links = 0, k = 0;
        int moving = 0;
        if (!o || !changes_texture(o)) continue;
        for (; o && links < CHAIN && changes_texture(o); o = material ? MEM32(o + material) : 0) { moving |= moves_kind(o); chain[links++] = o; }
        if (!moving) continue;
        while (k < before && moves[k].object[0] != chain[0]) ++k;
        if (k < before) continue;
        for (uint32_t turned = 0; turned < (links > 1 ? 2u : 1u); ++turned) {       /* both ways round; the one that fits is taken */
            if (moves_known == MOVES) { full(23, "textures that move"); break; }
            memcpy(moves[moves_known].object, chain, sizeof chain); moves[moves_known].links = links; moves[moves_known].number = i; moves[moves_known].turned = turned;
            for (uint32_t t = 0; t < 3; ++t) move_matrix(moves_known, times[t + 1], t ? moves[moves_known].past[t - 1] : moves[moves_known].now);       /* the loop below moves them on by one */
            ++moves_known;
        }
    }
    for (uint32_t i = 0; i < moves_known; ++i) {
        const uint32_t o = moves[i].object[0];
        if (moves[i].number >= last || MEM32(objects + 4 * moves[i].number) != o || !changes_texture(o)) continue;
        memmove(moves[i].past[1], moves[i].past[0], 128);            /* the second core may be a picture behind while the level is collected */
        memcpy(moves[i].past[0], moves[i].now, 64);
        move_matrix(i, times[0], moves[i].now);
    }
}
/* For the looks that came since the last time, in the frame they came in. */
static void moves_match(void)
{
    for (; looks_asked < looks; ++looks_asked) {
        const d3d_state *l = (const d3d_state *)(const void *)all->look[looks_asked];
        for (int stage = 0; stage < D3D_STAGES && l->stage[stage][TS_COLOROP] > 1; ++stage) {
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
                if (off < best) { best = off; look_move[looks_asked][stage] = (uint8_t)(i + 1); }
            }
            host_log("WORLD look %u stage %d moves its texture: %g %g, scale %g %g, made by %d of %u (off by %g)\n", (unsigned)looks_asked, stage, (double)m[8], (double)m[9], (double)m[0], (double)m[5], look_move[looks_asked][stage] - 1, (unsigned)moves_known, (double)best);
        }
    }
}
/* ---- lamps that come and go, move or change, as an explosion, a fire or the flash of a shot
 * The game's scene makes the record of such a lamp (at D0 of the actor) anew in every frame (98477804 on). Without that scene there was none, or an old one, and what stood
 * beside an explosion stayed dark. Here the same function of the engine (98467F60) fills records of our own; nothing of the actor is changed. */
#define MAKE_LAMP 0x98467F60u               /* FDynamicLight(actor): only reads, apart from its own record */
#define MAYBE 4096u
static struct { uint32_t actor, number; } maybe[MAYBE];
static uint32_t maybes, maybe_known[1u << 14];     /* numbers go beyond 65536: what comes into being during play */
static void passing_new(uint32_t a)
{
    if (!a) return;
    const uint32_t number = MEM32(a + 4), light = MEM32(a + 0xD0);
    if (number >= sizeof maybe_known * 8 || maybe_known[number >> 5] >> (number & 31) & 1) return;
    /* one that never moves matters only if its light changes */
    if (MEM32(a + of.fixed) & of.fixed_bit && (!MEM8(a + 0x1C9) || !light || (!MEM32(light + 0x30) && !MEM32(light + 0x34)))) return;
    if (maybes == MAYBE && full(18, "objects that may shine")) return;
    maybe[maybes].actor = a; maybe[maybes++].number = number;
    maybe_known[number >> 5] |= 1u << (number & 31);
}
static void passing_now(uint32_t objects, uint32_t last)
{
    static uint32_t most;
    passing_count = 0;
    for (uint32_t i = 0; i < maybes; ++i) {
        const uint32_t a = maybe[i].actor, number = maybe[i].number;
        if (i + 8 < maybes) __builtin_prefetch(GPTR(maybe[i + 8].actor + 0x1C9));
        if (number >= last || MEM32(objects + 4 * number) != a || MEM32(a + of.gone) & of.gone_bit) {
            maybe_known[number >> 5] &= ~(1u << (number & 31));
            maybe[i] = maybe[--maybes]; --i;
            continue;
        }
        if (!MEM8(a + 0x1C9)) continue;
        if (passing_count == PASSING && full(19, "passing lamps")) break;
        uint32_t *const light = passing[passing_count];
        memset(light, 0, sizeof passing[0]);
        g_ecx = ADDRESS(light);
        guest_call(MAKE_LAMP, 1, &a, 1);
        if (light[0x30 / 4] || light[0x34 / 4]) ++passing_count;
    }
    if (passing_count > most) { most = passing_count; host_log("WORLD %u passing lamps, of %u objects that may shine\n", (unsigned)most, (unsigned)maybes); }
}
/* A fixed object at a place that lets something through: all its pieces, in the order in which the game draws them. The game draws such an object whole when its turn comes, so the
 * solid frame of a window covers the pane of the window behind it where both are equally far. */
static void pane_new(uint32_t a, uint32_t place)
{
    static uint32_t record[0x24] __attribute__((aligned(16)));
    const uint32_t mesh = MEM32(a + STATIC_MESH), first = pane_pieces;
    g_ecx = ADDRESS(record);
    guest_call(0x98459420u, 1, &a, 1);      /* DRAWN_ACTOR: the ball around it, and the list */
    int lets = record[GOES_TO_LIST] != 0;
    for (uint32_t k = split; k < pieces && !lets; ++k) lets = all->piece[k].place == place && !in_pane[k] && stage_of(&all->piece[k]) && all->ball[3][k] <= FAR_AWAY && corners_of(mesh, all->piece[k].stream[0]);
    if (!lets || (panes == PANES && full(20, "fixed objects that let something through"))) return;
    for (uint32_t k = 0; k < pieces; ++k) {
        const piece *const p = &all->piece[k];
        if (p->place != place || in_pane[k] || all->ball[3][k] > FAR_AWAY || !corners_of(mesh, p->stream[0])) continue;
        uint32_t to = pane_pieces++;
        for (; to > first && after(&all->piece[pane_piece[to - 1]], p); --to) pane_piece[to] = pane_piece[to - 1];
        pane_piece[to] = (uint16_t)k; in_pane[k] = 1;
    }
    if (pane_pieces == first) return;
    pane[panes].first = first; pane[panes].count = pane_pieces - first;
    memcpy(pane[panes++].ball, &record[0x64 / 4], 16);
}
static int lets_through(uint32_t m)
{
    if (model_sorted[m]) return 1;
    for (uint32_t k = 0; k < model[m].count; ++k) if (stage_of(&all->piece[model_piece[model[m].first + k]])) return 1;
    return 0;
}
static void through_sort(const world_camera *c, const float *eye)
{
    uint32_t of = UNKNOWN;
    int lets = 0;
    throughs = 0;
    held_filled ^= 1; helds[held_filled] = 0;
    for (uint32_t i = 0; i < panes; ++i) {
        const float *const b = pane[i].ball;
        if (!in_picture(c, b[0] - eye[0], b[1] - eye[1], b[2] - eye[2], b[3])) continue;
        const float far = far_from_eye(b, eye);
        if (puff_balls && helds[held_filled] < HELD && before_smoke(b, eye, far)) {
            held[held_filled][helds[held_filled]].far = far; held[held_filled][helds[held_filled]].fixed = 1; held[held_filled][helds[held_filled]++].of = (uint16_t)i;
            continue;
        }
        through[throughs].far = far; through[throughs].of = (uint16_t)i; through[throughs++].fixed = 1;
    }
    for (uint32_t i = 0; i < shown_things; ++i) {
        const uint32_t m = shown[i].model;
        if (m != of) { of = m; lets = lets_through(m); }
        if (!lets) continue;
        const float ball[4] = {shown[i].world[12], shown[i].world[13], shown[i].world[14], shown[i].reach};
        if (puff_balls && helds[held_filled] < HELD && before_smoke(ball, eye, shown[i].far)) {
            const uint32_t h = helds[held_filled]++;
            held_thing[held_filled][h] = shown[i]; held_thing[held_filled][h].in_view = 1;
            held[held_filled][h].far = shown[i].far; held[held_filled][h].fixed = 0; held[held_filled][h].of = (uint16_t)h;
            continue;
        }
        through[throughs].far = shown[i].far; through[throughs].of = (uint16_t)i; through[throughs++].fixed = 0;
    }
    qsort(through, throughs, sizeof *through, farthest_first);
    qsort(held[held_filled], helds[held_filled], sizeof **held, farthest_first);
}
static uint32_t last_one, last_at, lists_packed;      /* the last object in the game's list, and where it was */
/* What the second core will draw of them. */
int world_test_tell_unknown;                /* the log is to name what is in the picture and has no model yet */
static void things_copy(uint32_t level, const world_camera *c, uint32_t scene)
{
    static uint32_t frames, looked, without, copied;
    static uint64_t time;
    const uint64_t began = host_ticks_us();
    const uint32_t list = MEM32(level + 0x2C), count = MEM32(level + 0x30), objects = MEM32(GOBJECTS), last = MEM32(GOBJECTS + 4);
    const float *v = c->view, end = c->fog.end > 0 ? c->fog.end : 65536;
    float eye[3];
    for (int k = 0; k < 3; ++k) eye_now[k] = eye[k] = -(v[12] * v[4 * k] + v[13] * v[4 * k + 1] + v[14] * v[4 * k + 2]);
    /* new ones come at the end of the list; a part of the rest is looked through in each frame, for those that got a mesh later */
    /* From time to time the game closes the gaps in its list. What was added in the same frame is then not behind the old end, and short effects, as the trails of bullets,
     * were over before they were found. An object that is no longer where it was shows it, and the whole list is looked through. */
    if (last_one && (last_at >= count || (MEM32(list + 4 * last_at) && MEM32(list + 4 * last_at) != last_one))) { thing_before = 2; ++lists_packed; }
    for (uint32_t i = thing_before < count ? thing_before : count; i < count; ++i) { thing_new(MEM32(list + 4 * i), 0); puff_new(MEM32(list + 4 * i)); glow_new(MEM32(list + 4 * i)); passing_new(MEM32(list + 4 * i)); }
    thing_before = count;
    for (last_at = count; last_at > 2 && !MEM32(list + 4 * (last_at - 1)); --last_at) {}
    last_one = --last_at >= 2 ? MEM32(list + 4 * last_at) : 0;
    for (uint32_t i = 0; i < 64; ++i) { if (++thing_next >= count) thing_next = 2; if (thing_next < count) { thing_new(MEM32(list + 4 * thing_next), 0); puff_new(MEM32(list + 4 * thing_next)); glow_new(MEM32(list + 4 * thing_next)); passing_new(MEM32(list + 4 * thing_next)); } }
#ifndef __vita__
    if (getenv("P2_FLASH")) {               /* a test: the player shines, as an explosion would */
        const uint32_t player = MEM32(MEM32(scene + 4) + 0x30), who = player ? MEM32(player + object_variable("Controller", "Pawn")) : 0;
        if (who) {
            MEM8(who + 0x1C9) = 1; MEM8(who + 0x1CA) = 0; MEM32(who + 0x28) |= 0x40; MEM8(who + 0x1D0) = 28; MEM8(who + 0x1D1) = 90;
            MEMF(who + object_variable("Actor", "LightBrightness")) = (float)atof(getenv("P2_FLASH")); MEMF(who + object_variable("Actor", "LightRadius")) = 24;
            passing_new(who);
        }
    }
#endif
    passing_now(objects, last);
    shown_things = 0; learning = 0; ++frame_number;
    for (uint32_t i = 0; i < things; ++i) {
        thing_kept *t = &thing[i];
        const uint32_t a = t->actor;
        if (t->number >= last || MEM32(objects + 4 * t->number) != a || MEM32(a + of.gone) & of.gone_bit) {
            known[t->number >> 5] &= ~(1u << (t->number & 31));
            *t = thing[--things]; --i;
            continue;
        }
        const float x = MEMF(a + PLACE) - eye[0], y = MEMF(a + PLACE + 4) - eye[1], z = MEMF(a + PLACE + 8) - eye[2], far = end + t->reach + (t->model == UNKNOWN ? t->ball[3] : 0) + 200;
        if (x * x + y * y + z * z > far * far) continue;
        ++looked;
        if (MEM32(a + of.hidden) & of.hidden_bit || MEM8(a + DRAWN_AS) != 8 || !MEM32(a + STATIC_MESH)) continue;
        if (actor_out_of_range(a, c) || in_no_room(a, c)) continue;
        if (MEM32(a + BASE) && MEM8(MEM32(a + BASE) + DRAWN_AS) == 2) continue;         /* worn by someone; comes with the people */
        thing_look(t);
        if (c->zones) {                     /* the same rule as for what never moves: in_hidden_rooms */
            const int unknown = t->model == UNKNOWN;
            const float ball[4] = {unknown ? t->ball[0] : t->world[12], unknown ? t->ball[1] : t->world[13], unknown ? t->ball[2] : t->world[14], unknown ? t->ball[3] : t->reach + 64};
            if (!in_seen_zone(a, level_model, c, ball)) continue;
        }
        if (t->model == UNKNOWN) {
            ++without;
            if (world_test_tell_unknown) {
                char name[64];
                object_name(name, t->mesh);
                host_log("WORLD without a model: %s of actor %u, tries %u (%u in sight), next at frame %u of %u, in the picture %d, at %.0f %.0f %.0f, ball %.0f %.0f %.0f %.0f\n", name, (unsigned)t->number, (unsigned)t->tries, (unsigned)t->sure, (unsigned)t->try_at,
                         (unsigned)frame_number, in_picture(c, t->ball[0] - eye[0], t->ball[1] - eye[1], t->ball[2] - eye[2], t->ball[3] / 2), (double)t->world[12], (double)t->world[13], (double)t->world[14],
                         (double)t->ball[0], (double)t->ball[1], (double)t->ball[2], (double)t->ball[3]);
            }
            if (in_picture(c, t->ball[0] - eye[0], t->ball[1] - eye[1], t->ball[2] - eye[2], t->ball[3] / 2)) thing_wanted(i);
            continue;
        }
        /* Only what the camera sees: a shop of EastMall has several hundred boxes, and light for all of them took 8 ms a frame. */
        if (!in_picture(c, t->world[12] - eye[0], t->world[13] - eye[1], t->world[14] - eye[2], t->reach + 64)) continue;
        if (shown_things == SHOWN && full(3, "objects in one picture")) break;
        thing_show(t, scene);
    }
    if (world_test_tell_unknown) host_log("WORLD %u objects, %u shown, %u near without a model; the game packed its list %u times\n", (unsigned)things, (unsigned)shown_things, (unsigned)without, (unsigned)lists_packed);
    world_test_tell_unknown = 0;
    people_copy(level, c, scene, eye);
    qsort(shown, shown_things, sizeof *shown, by_model);
#ifndef __vita__
    if (getenv("P2_ORDER") && frame_number > 2) for (uint32_t i = 0; i < shown_things; ++i) {
        const float *const w = shown[i].world;
        for (uint32_t k = 0; k < model[shown[i].model].count; ++k) {
            const piece *const p = &all->piece[model_piece[model[shown[i].model].first + k]];
            host_log("OURS thing at %.0f %.0f %.0f, model %u piece %u: %u triangles from %u, cull %u, corners %p, base %u\n", (double)w[12], (double)w[13], (double)w[14], (unsigned)shown[i].model, (unsigned)k, (unsigned)p->count, (unsigned)p->first,
                     (unsigned)((const d3d_state *)(const void *)all->look[p->look])->render[RS_CULL], (const void *)p->stream[0], (unsigned)p->base);
        }
    }
#endif
    through_sort(c, eye);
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
static struct { uint32_t actor, number, hung; } puff[PUFFS];       /* hung: the frame in which it was last put at the bone that holds it */
static int is_puff(uint32_t a) { const uint32_t as = MEM8(a + DRAWN_AS); return as == PARTICLES || as == SPRITE || as == FLUID; }
static int is_flag(uint32_t a) { return MEM8(a + DRAWN_AS) == 2 && MEM32(a + MESH); }        /* only those come here that person_show sends */
static void puff_new(uint32_t a)
{
    if (!a || !is_puff(a)) return;
    if (MEM8(a + DRAWN_AS) == SPRITE && MEM32(a + of.hidden) & of.hidden_bit) return;       /* hundreds that only the editor shows: lamps, places to walk to */
    puff_add(a);
}
static void puff_add(uint32_t a)
{
    if (puffs == PUFFS && full(4, "smoke")) return;
    const uint32_t number = MEM32(a + 4);
    for (uint32_t i = 0; i < puffs; ++i) if (puff[i].number == number) { puff[i].actor = a; return; }
    puff[puffs].actor = a; puff[puffs].hung = 0; puff[puffs++].number = number;
}
/* Smoke or fire that hangs on a bone, as the flames of the burning cows in Bridge: the game draws it with the one who carries it, and refuses it anywhere else. */
static void puff_hung(uint32_t a)
{
    if (!is_puff(a)) return;
    puff_add(a);
    for (uint32_t i = 0; i < puffs; ++i) if (puff[i].actor == a) { puff[i].hung = frame_number; return; }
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
#define MARKS_OWNER 0x154u                  /* AActor's method: whose notes count for it */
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
    enum { LISTS = 192, PARTS = 64 };
    /* FBspProjectorDrawList: model, section, number of parts, triangles, parts, note, their places in the lists, whether they are cut to size */
    static uint32_t list[LISTS][8] __attribute__((aligned(16))), part[LISTS][PARTS], place[LISTS][PARTS];
    const uint32_t model = MEM32(scene + 0x1BC);
    uint32_t lists = 0;
    for (uint32_t i = 0; i < walls_marked; ++i) {
        if (wall_marked[i].model != model) continue;
        const uint32_t node = MEM32(model + 0x58) + 0x90 * wall_marked[i].node;
        if (!marks_left(node + NODE_MARKS, 16, 0x98227D65u)) { wall_marked[i--] = wall_marked[--walls_marked]; continue; }
        if (MEM32(node + 0x7C) == UINT32_MAX || !ball_in_view(c, (const float *)GPTR(node + 0x44))) continue;
        /* The ways between two zones and invisible walls get notes too: the light of a roof window hung in the doorways of library1. */
        if (MEM32(MEM32(model + 0x98) + (MEM32(node + 0x34) << 6) + 4) & (NEVER_DRAWN | PORTAL)) continue;
#ifndef __vita__
        if (getenv("P2_WHO")) host_log("WHO marked wall %u flags %08X, ball %.0f %.0f %.0f %.0f, corners %u, marks %u cut %d\n", (unsigned)wall_marked[i].node, (unsigned)MEM32(MEM32(model + 0x98) + (MEM32(node + 0x34) << 6) + 4), (double)MEMF(node + 0x44), (double)MEMF(node + 0x48), (double)MEMF(node + 0x4C), (double)MEMF(node + 0x50), MEM8(node + 0x6E), (unsigned)MEM32(node + NODE_MARKS + 4), (int)MEM32(MEM32(node + NODE_MARKS) + 8));
#endif
        for (uint32_t k = 0; k < MEM32(node + NODE_MARKS + 4); ++k) {
            const uint32_t mark = MEM32(node + NODE_MARKS) + 16 * k, cut = (int32_t)MEM32(mark + 8) > 0, section = MEM32(node + 0x78);
            const uint32_t triangles = cut ? MEM32(mark + 8) - 2 : MEM8(node + 0x6E) - 2u;
            uint32_t n = 0;
            while (n < lists && (list[n][1] != section || list[n][5] != MEM32(mark) || list[n][7] != cut || list[n][2] == PARTS)) ++n;
            if (n == LISTS) { full(14, "marks on walls in one picture"); continue; }
            if (n == lists) {
                ++lists;
                list[n][0] = model; list[n][1] = section; list[n][2] = list[n][3] = 0; list[n][4] = ADDRESS(part[n]); list[n][5] = MEM32(mark); list[n][6] = ADDRESS(place[n]); list[n][7] = cut;
            }
            part[n][list[n][2]] = wall_marked[i].node; place[n][list[n][2]++] = mark; list[n][3] += triangles;
        }
    }
    for (uint32_t n = 0; n < lists; ++n) {
        /* A mark that is not cut to size uses the corners of the wall, which the game has just handed over when it draws the wall (984631D0). Without this, writing and
         * pictures sprayed on walls were missing. */
        static uint32_t corners;             /* the game reads it */
        corners = MEM32(model + 0xD8) + 0x2C * list[n][1];
        ask_renderer(to, 0, 0, NULL);
        if (!list[n][7]) ask_renderer(to, SET_STREAMS, 3, (uint32_t[]){0, ADDRESS(&corners), 1});
        g_ecx = ADDRESS(list[n]); guest_call(MARK_WALLS, 2, (uint32_t[]){scene, to}, 1);
        ask_renderer(to, 4, 0, NULL);
    }
#ifndef __vita__
    for (uint32_t n = 0; getenv("P2_WHO") && n < lists; ++n) {
        const uint32_t note = list[n][5], first = MEM32(model + 0x58) + 0x90 * part[n][0], section = MEM32(model + 0xD8) + 0x2C * list[n][1];
        char name[64] = "-", below[64] = "-";
        g_ecx = note;
        const uint32_t material = guest_call(MARK_MATERIAL, 5, (uint32_t[]){scene, MEM32(section + 0x20), 0, 0, 0}, 1);
        if (material) object_name(name, material);
        if (MEM32(section + 0x20)) object_name(below, MEM32(section + 0x20));
        host_log("WHO marks on section %u (%s): %u parts from wall %u on, %u triangles, cut %u, drawn with %s; first wall at %.0f %.0f %.0f\n", (unsigned)list[n][1], below, (unsigned)list[n][2], (unsigned)part[n][0], (unsigned)list[n][3],
                 (unsigned)list[n][7], name, (double)MEMF(first + 0x44), (double)MEMF(first + 0x48), (double)MEMF(first + 0x4C));
    }
#endif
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
        if (MEM32(a + of.hidden) & of.hidden_bit || actor_out_of_range(a, c)) continue;
        if (MEM8(a + DRAWN_AS) != 8 || !mesh) { ++*people; continue; }
#ifndef __vita__
        if (getenv("P2_WHO")) { g_ecx = a; const uint32_t owner = guest_call(method(a, MARKS_OWNER), 0, NULL, 1); char of_what[64]; object_name(of_what, mesh); host_log("NOTES on %s %u at %.0f %.0f %.0f: %u, those of %u count, which has %u\n", of_what, (unsigned)actor_marked[i].number, (double)MEMF(a + PLACE), (double)MEMF(a + PLACE + 4), (double)MEMF(a + PLACE + 8), (unsigned)MEM32(a + ACTOR_MARKS + 4), owner ? (unsigned)MEM32(owner + 4) : 0, owner ? (unsigned)MEM32(owner + ACTOR_MARKS + 4) : 0); }
#endif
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
/* The same lamps as the game's own functions want them: records, each followed by where the next is. Without them liquids are black. */
static uint32_t lamps_list(uint32_t a, uint32_t scene, const float *ball)
{
    static uint32_t link[NEAR_LAMPS][2] __attribute__((aligned(16)));
    uint32_t found[NEAR_LAMPS];
    const uint32_t n = lamps_near(a, MEM32(scene + 0x1BC), ball, found);
    for (uint32_t i = 0; i < n; ++i) { link[i][0] = found[i]; link[i][1] = i + 1 < n ? ADDRESS(link[i + 1]) : 0; }
    return n ? ADDRESS(link[0]) : 0;
}
/* The game draws only what is in its view. Someone behind a wall or half behind the frame of a door was not learnt then, and the next try came later and later, so that he
 * stayed invisible for up to a minute when he stepped out. Now the game's own function draws here what it left out, with nothing shown of it. */
void world_test_learn_unseen(uint32_t scene, uint32_t to)
{
    static uint32_t record[0x24] __attribute__((aligned(16)));
    const uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx;
    const d3d_surface *const before = muted;
    uint32_t n = 0;
    if (!ready || (!learning && !body_learning)) return;
    second_core_wait();
    world_test_mute(1);
    for (uint32_t i = 0; i < body_learning + learning; ++i) {
        const int is_body = i < body_learning;
        if (is_body ? body[body_learnt[i].body].passes != 0 : learnt[i - body_learning].count != 0) continue;
        uint32_t a = is_body ? body_learnt[i].who : thing[learnt[i - body_learning].thing].actor;
        g_ecx = ADDRESS(record); guest_call(DRAWN_ACTOR, 1, &a, 1);
        const uint32_t turned = 0.0f > MEMF(scene + 0x1B4) * MEMF(ADDRESS(record) + 0x44), with[3] = {scene, lamps_list(a, scene, (const float *)(const void *)&record[0x64 / 4]), to};
        g_ecx = to; guest_call(MEM32(MEM32(to)), 0, NULL, 1);
        g_ecx = to; guest_call(MEM32(MEM32(to) + SET_CULLING), 1, &turned, 1);
        g_ecx = ADDRESS(record); guest_call(OBJECT_DRAW, 3, with, 1);
        g_ecx = to; guest_call(MEM32(MEM32(to) + 4), 0, NULL, 1);
        second_core_wait();
        ++n;
    }
    muted = before;
    if (n) host_log("WORLD frame %u: %u drawn to learn them that the game left out\n", (unsigned)frame_number, (unsigned)n);
    g_eax = eax; g_ecx = ecx; g_edx = edx;
}
static void held_draw(uint32_t which);          /* from the first 16 bits to the last, on the renderer's core */
static struct smoke { float far; uint32_t record; } smoke[PUFFS_SEEN];
/* The smoke and fire in the picture, the farthest first. */
static uint32_t smoke_find(uint32_t scene, const world_camera *c)
{
    static uint32_t record[PUFFS_SEEN][0x24] __attribute__((aligned(16)));
    const uint32_t objects = MEM32(GOBJECTS), last = MEM32(GOBJECTS + 4);
    const float *const v = c->view, end = c->fog.end > 0 ? c->fog.end : 65536;
    struct smoke x;
    float eye[3];
    uint32_t n = 0, zones = 2;
    for (int k = 0; k < 3; ++k) eye[k] = -(v[12] * v[4 * k] + v[13] * v[4 * k + 1] + v[14] * v[4 * k + 2]);
    for (uint32_t i = 0; i < puffs && (n < PUFFS_SEEN || !full(12, "smoke in one picture")); ++i) {
        const uint32_t a = puff[i].actor;
        if (puff[i].number >= last || MEM32(objects + 4 * puff[i].number) != a || MEM32(a + of.gone) & of.gone_bit) { puff[i--] = puff[--puffs]; continue; }
        if (MEM32(a + of.hidden) & of.hidden_bit || (!is_puff(a) && !is_flag(a))) continue;
        g_ecx = scene;
        if (MEM32(a + BASE) && MEM32(a + ON_BONE)) { if (!puff[i].hung || frame_number - puff[i].hung > 1) continue; }
        else if (!guest_call(method(scene, FILTER), 1, &a, 1)) continue;
        g_ecx = ADDRESS(record[n]);
        guest_call(DRAWN_ACTOR, 1, &a, 1);
        const float *ball = (const float *)(const void *)&record[n][0x64 / 4];
        const float depth = ball[0] * v[2] + ball[1] * v[6] + ball[2] * v[10] + v[14];
        if (depth - ball[3] > end || depth + ball[3] < 0) continue;
        if (zones == 2) zones = (uint32_t)zones_look(c);
#ifndef __vita__
        if (getenv("P2_PUFFS") && pair_due(d3d8_frames)) {           /* a test: which rooms smoke and fire are in, and whether those are seen */
            const uint32_t rooms = MEM32(MEM32(scene + 0x1BC) + 0xC0);
            char name[64];
            object_name(name, MEM32(a + 0x24));
            host_log("PUFF %s %u type %u, ball %.0f %.0f %.0f %.0f depth %.0f, zones known %u, eye in %u, hidden %u, in %u rooms:", name, (unsigned)MEM32(a + 4), MEM8(a + DRAWN_AS), (double)ball[0], (double)ball[1], (double)ball[2], (double)ball[3],
                     (double)depth, (unsigned)zones, (unsigned)c->eye_zone, (unsigned)!in_seen_zone(a, MEM32(scene + 0x1BC), c, ball), (unsigned)MEM32(a + 0xB0));
            for (uint32_t k = 0; k < MEM32(a + 0xB0) && k < 12; ++k) {
                const uint32_t z = MEM32(rooms + 20 * MEM32(MEM32(a + 0xAC) + 4 * k));
                host_log(" %u(%u %.2f %.2f %.2f %.2f)", (unsigned)z, z < ZONES_MOST ? zone_seen[z] : 9u, z < ZONES_MOST ? (double)open[z][0] : 0, z < ZONES_MOST ? (double)open[z][1] : 0, z < ZONES_MOST ? (double)open[z][2] : 0, z < ZONES_MOST ? (double)open[z][3] : 0);
            }
            host_log("\n");
        }
#endif
        if (zones && !in_seen_zone(a, MEM32(scene + 0x1BC), c, ball)) continue;
        /* what is not see-through, as a pool of something thick, comes before all smoke */
        smoke[n].far = record[n][0x7C / 4] ? far_from_eye(ball, eye) : 1e30f; smoke[n].record = ADDRESS(record[n]); ++n;
    }
    puff_balls = n;
    for (uint32_t i = 0; i < n; ++i) memcpy(puff_ball[i], GPTR(smoke[i].record + 0x64), 16);
    for (uint32_t i = 1; i < n; ++i) { uint32_t k = i; for (x = smoke[i]; k && smoke[k - 1].far < x.far; --k) smoke[k] = smoke[k - 1]; smoke[k] = x; }
    return n;
}
/* For the picture check: what smoke, fire and sprites ours has just drawn. */
static uint32_t last_puff[24], last_puffs;
void world_test_tell_puffs(void);
void world_test_tell_puffs(void)
{
    for (uint32_t i = 0; i < last_puffs; ++i) {
        const uint32_t a = last_puff[i];
        char name[64];
        object_name(name, MEM32(a + 0x24));
        host_log("PUFF %s %u type %u at %.0f %.0f %.0f, %u rooms\n", name, (unsigned)MEM32(a + 4), MEM8(a + DRAWN_AS), (double)MEMF(a + PLACE), (double)MEMF(a + PLACE + 4), (double)MEMF(a + PLACE + 8), (unsigned)MEM32(a + 0xB0));
    }
}
/* The game's own code draws what is strewn over the ground (ATerrainInfo::RenderDecorations). It asks an object, by the third method in its
 * table, whether the box of a part of the ground is in view. */
#define STREWN_DRAW 0x98229511u
static const world_camera *strewn_camera;
WINAPI_(world_box_in_view, 7)
{
    const float *const v = strewn_camera->view, a = strewn_camera->projection[0], b = strewn_camera->projection[5];
    const float low[3] = {MEMF(g_esp + 4), MEMF(g_esp + 8), MEMF(g_esp + 12)}, high[3] = {MEMF(g_esp + 16), MEMF(g_esp + 20), MEMF(g_esp + 24)};
    const float end = strewn_camera->fog.end > 0 ? strewn_camera->fog.end : 65536;
    uint32_t out = 63;                      /* the sides of the view that all corners are beyond */
    for (uint32_t k = 0; k < 8; ++k) {
        const float x = k & 1 ? high[0] : low[0], y = k & 2 ? high[1] : low[1], z = k & 4 ? high[2] : low[2];
        const float sx = (x * v[0] + y * v[4] + z * v[8] + v[12]) * a, sy = (x * v[1] + y * v[5] + z * v[9] + v[13]) * b, d = x * v[2] + y * v[6] + z * v[10] + v[14];
        out &= (uint32_t)(sx < -d) | (uint32_t)(sx > d) << 1 | (uint32_t)(sy < -d) << 2 | (uint32_t)(sy > d) << 3 | (uint32_t)(d < 0) << 4 | (uint32_t)(d > end) << 5;
    }
    return !out;
}
static void strewn_show(uint32_t scene, uint32_t to, const world_camera *c)
{
    static uint32_t table[3], object;
    const uint32_t objects = MEM32(GOBJECTS), last = MEM32(GOBJECTS + 4), known = strewns ? (uint32_t)zones_look(c) : 0, asked[3] = {scene, to, ADDRESS(&object)};
    int there;
    if (!object) { table[2] = host_import_address("world", "world_box_in_view", &there); object = ADDRESS(table); }
    strewn_camera = c;
    for (uint32_t i = 0; i < strewns; ++i) {
        const uint32_t a = strewn[i], turned = 0.0f > MEMF(scene + 0x1B4);
        if (strewn_number[i] >= last || MEM32(objects + 4 * strewn_number[i]) != a || MEM32(a + of.gone) & of.gone_bit) continue;
        if (known && strewn_zone[i] && strewn_zone[i] < ZONES_MOST && !zone_seen[strewn_zone[i]]) continue;
        g_ecx = to; guest_call(MEM32(MEM32(to)), 0, NULL, 1);
        g_ecx = to; guest_call(MEM32(MEM32(to) + SET_CULLING), 1, &turned, 1);
        g_ecx = a; guest_call(STREWN_DRAW, 3, asked, 1);
        g_ecx = to; guest_call(MEM32(MEM32(to) + 4), 0, NULL, 1);
    }
}
void world_test_particles(uint32_t scene, uint32_t to, const world_camera *c)
{
    static uint32_t frames, drawn, most, lamps_added;
    static uint64_t time;
    const uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx;
    const uint64_t began = host_ticks_us();
    const uint32_t n = smoke_find(scene, c), holds = helds[held_drawn];
    uint32_t let = 0;
    {
        g_ecx = to; guest_call(MEM32(MEM32(to)), 0, NULL, 1);
        camera_set(to, 1, c->view); camera_set(to, 2, c->projection);
        marks_show(scene, to, c);
        strewn_show(scene, to, c);
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t first = let;
            while (let < holds && held[held_drawn][let].far > smoke[i].far) ++let;
            if (let > first) second_core_run(held_draw, first << 16 | let);
            const uint32_t turned = 0.0f > MEMF(scene + 0x1B4) * MEMF(smoke[i].record + 0x44), a[3] = {scene, MEM8(MEM32(smoke[i].record) + DRAWN_AS) == SPRITE ? 0 : lamps_list(MEM32(smoke[i].record), scene, GPTR(smoke[i].record + 0x64)), to};
            g_ecx = to; guest_call(MEM32(MEM32(to)), 0, NULL, 1);
            g_ecx = to; guest_call(MEM32(MEM32(to) + SET_CULLING), 1, &turned, 1);
            g_ecx = smoke[i].record; guest_call(OBJECT_DRAW, 3, a, 1);
            g_ecx = to; guest_call(MEM32(MEM32(to) + 4), 0, NULL, 1);
        }
        if (let < holds) second_core_run(held_draw, let << 16 | holds);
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
    host_log("WORLD particles: %u known, %u not hidden, %u drawn; camera %g %g %g\n", (unsigned)puffs, (unsigned)near, (unsigned)n, (double)c->view[12], (double)c->view[13], (double)c->view[14]);
    host_log("WORLD fog %08X from %g to %g, taken to be %08X; %u grounds with grass\n", (unsigned)c->fog.color, (double)c->fog.start, (double)c->fog.end, (unsigned)fog_color, (unsigned)strewns);
#endif
    g_eax = eax; g_ecx = ecx; g_edx = edx;
    drawn += n; time += host_ticks_us() - began;
    for (last_puffs = 0; last_puffs < n && last_puffs < 24; ++last_puffs) last_puff[last_puffs] = MEM32(smoke[last_puffs].record);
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
    c->no_ground = ready && pieces ? ground_hidden(c) : 0;
    c->zones = 0;
    if (ready && roomeds && world_rooms && zones_look(c)) for (uint32_t z = 1; z < 64; ++z) if (zone_seen[z]) { c->zones |= (uint64_t)1 << z; memcpy(c->zone_box[z], open[z], 16); }
#ifndef __vita__
    if (ready && pieces && pair_due(d3d8_frames)) smoke_find(scene, c);          /* the smoke of this very picture */
#endif
    if (ready && pieces) { things_copy(level, c, scene); mirrors_look(c, MEM32(MEM32(scene + 4) + 0x30)); }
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
        add_walls();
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
        if (!most && looks) {
            /* The level began in a place without fog, as CowPasture does: every look was noted with the fog off. Here they all get it, with the colors that the game uses:
             * what adds light or darkens has one that changes nothing. Without fog, take_look puts it too far away to be seen. */
            fog_color = ((const d3d_state *)(const void *)all->look[0])->render[RS_FOGCOLOR];
            for (uint32_t i = 0; i < looks; ++i) {
                uint32_t *const r = ((d3d_state *)(void *)all->look[i])->render;
                const uint32_t from = r[RS_SRCBLEND], to = r[RS_DESTBLEND];
                r[RS_FOG] = 1;
                if (!r[RS_ALPHABLEND] || (from == 5 && to == 6)) r[RS_FOGCOLOR] = fog_color;
                else r[RS_FOGCOLOR] = from == 9 ? 0x7F7F7F : 0;
            }
            host_log("WORLD the level began without fog: %u looks get it\n", (unsigned)looks);
        }
        host_log("WORLD %u textures\n", (unsigned)textures);
#ifndef __vita__
        if (getenv("P2_FOG")) for (uint32_t i = 0; i < looks; ++i) {        /* a test: the fog that each look was collected with */
            const d3d_state *l = (const d3d_state *)(const void *)all->look[i];
            uint32_t n = 0;
            float from, to;
            for (uint32_t k = 0; k < pieces; ++k) n += all->piece[k].look == i;
            memcpy(&from, &l->render[RS_FOGSTART], 4); memcpy(&to, &l->render[RS_FOGEND], 4);
            host_log("FOG on %u table %u vertex %u color %08X from %g to %g, blend %u %u %u, test %u, pieces %u\n", (unsigned)l->render[RS_FOG], (unsigned)l->render[RS_FOGTABLE], (unsigned)l->render[RS_FOGVERTEX],
                     (unsigned)l->render[RS_FOGCOLOR], (double)from, (double)to, (unsigned)l->render[RS_ALPHABLEND], (unsigned)l->render[RS_SRCBLEND], (unsigned)l->render[RS_DESTBLEND], (unsigned)l->render[RS_ALPHATEST], (unsigned)n);
        }
#endif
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
    walls_marked = actors_marked = grounds_marked = strewns = 0;
    if (all) memset(all, 0, sizeof *all);
    told_full = 0;
    pieces = looks = fixed_pieces = places = lits = own_used = draws = ready = laid_count = split = 0;
    unseen_left_out = collecting_materials = precached = 0; level_model = 0;
    mirrors = 0; mirror_seen = 0;
#ifdef __vita__
    larges = 0; memset(large_known, 0, sizeof large_known); memset(large_reach, 0, sizeof large_reach);
#endif
    collecting = 0; fog_color = 0;
    memset(left_out, 0, sizeof left_out); memset(last_view, 0, sizeof last_view); memset(sky_of, 0xFF, sizeof sky_of);
    /* The stand-ins themselves stay: Direct3D's state may still hold one, and lets go of it later. */
    for (uint32_t i = 0; i < textures; ++i) { texture[i].engine = texture[i].renderer_texture = texture[i].wanted = texture[i].none = 0; texture[i].real = NULL; }
    textures = textures_wanted = textures_got = 0;
    last_one = 0;
    ranges = 0; memset(range_of, 0, sizeof range_of);
    roomeds = 0; memset(roomed_of, 0, sizeof roomed_of);
    things = models = model_pieces = shown_things = things_noted = level_noted = learning = puffs = lamp_glows = 0;
    memset(model_sorted, 0, sizeof model_sorted);
    memset(known, 0, sizeof known); memset(own_lamps, 0, sizeof own_lamps); memset(maybe_known, 0, sizeof maybe_known); maybes = passing_count = 0; panes = pane_pieces = throughs = puff_balls = helds[0] = helds[1] = 0; memset(in_pane, 0, sizeof in_pane);
    folks = bodies = seens = bones_used = shapes = body_learning = 0;
    memset(asks, 0, sizeof asks); memset(ask_drawn, 0, sizeof ask_drawn); memset(behind, 0, sizeof behind);
    folk_next = folk_before = thing_next = thing_before = 0;
    moves_known = looks_asked = 0;
    memset(moves, 0, sizeof moves); memset(look_move, 0, sizeof look_move);
}

/* ---- materials that change during play
 * A MaterialSwitch holds several materials, and the level's script says which of them is shown: the walls of the hospital get bloody with the Dude's head injury, the pictures in
 * rwsblock change. What was gathered still has the old ones. Then the level is gathered anew, as after its start: the engine shows all of it once more when the renderer's mark
 * for that (+50) is set. Only the changes of two frames in a row that are the same count, so that several in one go cost one gathering. */
#define SWITCHES 512u
#define RENDERER_OF_VIEWPORT 0x6Cu
#define SHOW_ALL 0x50u
static struct { uint32_t object, now; } switched[SWITCHES];
static uint32_t switches, switches_known, switch_at, switch_list, switch_material;
static void switches_find(void)
{
    const uint32_t objects = MEM32(GOBJECTS), count = MEM32(GOBJECTS + 4);
    uint32_t class = 0;
    if (!switch_at) {
        switch_at = object_variable("MaterialSwitch", "Current"); switch_list = object_variable("MaterialSwitch", "Materials"); switch_material = object_variable("Modifier", "Material");
        if (!switch_at || !switch_list || !switch_material) { host_log("WORLD no switches of materials\n"); switch_at = UNKNOWN; }
    }
    switches = 0; switches_known = 1;
    if (switch_at == UNKNOWN) return;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t o = MEM32(objects + 4 * i), c = o ? CLASS(o) : 0;
        if (!c) continue;
        if (!class) {
            char name[64];
            static uint32_t last_class;
            if (c == last_class) continue;
            last_class = c;
            object_name(name, c);
            if (strcmp(name, "MaterialSwitch")) continue;
            class = c;
        }
        if (c != class || MEM32(o + switch_list + 4) < 2) continue;
        if (switches == SWITCHES) { full(21, "switches of materials"); break; }
        switched[switches].object = o; switched[switches++].now = MEM32(o + switch_at);
    }
    host_log("WORLD %u materials may be switched\n", (unsigned)switches);
}
/* For the game's thread, before it draws a frame and while the renderer's has nothing to do. */
void world_test_switches(uint32_t viewport)
{
    static uint32_t before;
    uint32_t sum = 0, changed = 0;
    if (!ready) { switches_known = 0; return; }
    if (!switches_known) { switches_find(); before = 0; }
#ifndef __vita__
    static int tried;
    if (!tried && getenv("P2_SWITCH") && d3d8_frames >= (uint32_t)atoi(getenv("P2_SWITCH"))) {       /* a test: all go on to their next material */
        tried = 1;
        for (uint32_t i = 0; i < switches; ++i) {
            const uint32_t o = switched[i].object, next = (MEM32(o + switch_at) + 1) % MEM32(o + switch_list + 4);
            MEM32(o + switch_at) = next; MEM32(o + switch_material) = MEM32(MEM32(o + switch_list) + 4 * next);
        }
    }
#endif
    for (uint32_t i = 0; i < switches; ++i) {
        const uint32_t now = MEM32(switched[i].object + switch_at);
        changed += now != switched[i].now;
        sum = sum * 31 + now + 1;
    }
    const int settled = sum == before;
    before = sum;
    if (!changed || !settled) return;
    host_log("WORLD %u materials were switched: the level is gathered anew\n", (unsigned)changed);
    second_core_wait();
    world_test_forget();
    switches_known = 0;
    MEM32(MEM32(viewport + RENDERER_OF_VIEWPORT) + SHOW_ALL) = 1;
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
    for (int stage = 0; stage < D3D_STAGES; ++stage) if (look_move[look][stage]) memcpy(s->texture_matrix[stage], moves[look_move[look][stage] - 1].now, 64);
    /* What adds light or darkens has a fog color of its own, which changes nothing; black, which may be the level's as well. */
    if (s->render[RS_FOGCOLOR] == fog_color && (fog_color || !s->render[RS_ALPHABLEND] || (s->render[RS_SRCBLEND] == 5 && s->render[RS_DESTBLEND] == 6))) s->render[RS_FOGCOLOR] = fog->color;
    s->render[RS_FOGSTART] = bits_of(fog->end > 0 ? fog->start : 1e6f);
    s->render[RS_FOGEND] = bits_of(fog->end > 0 ? fog->end : 2e6f);
    s->target = whole->target; s->depth = whole->depth; s->viewport = whole->viewport;
    s->version.shaders = s->version.vertex = s->version.fragment = s->version.layout = ++version;
    return with_textures(s);
}

/* One mesh serves for both halves of a door, one of them as in a mirror, and then the game leaves out the other side of its triangles. */
static int is_mirrored(const float *m)
{
    return m[0] * (m[5] * m[10] - m[6] * m[9]) - m[1] * (m[4] * m[10] - m[6] * m[8]) + m[2] * (m[4] * m[9] - m[5] * m[8]) < 0;
}
static const world_camera *seen_from;       /* the picture that is being drawn */
/* A mesh that lets something through: the game sorts its triangles anew for each picture, the farthest first. With those of the first picture the glass of half the doors in
 * Gayfish was too clear: both sides of such a pane write their depth, and seen from behind the near one came first and hid the far one. NULL: the order does not matter. */
#define SORTED_MOST 256u
static const uint16_t *farthest_triangles_first(const piece *p, const float *world)
{
    static uint16_t sorted[3 * SORTED_MOST];
    static struct { float far; uint32_t at; } one[SORTED_MOST], x;
    if (p->indices != &own_indices || p->primitive != 4 || p->count > SORTED_MOST || p->count < 2 || !stage_of(p)
        || ((const d3d_state *)(const void *)all->look[p->look])->stream[0].stride != MESH_STRIDE) return NULL;
    const uint16_t *const in = (const uint16_t *)(const void *)own_indices.data + p->first;
    const float *const v = seen_from->view;
    float eye[3];
    for (int k = 0; k < 3; ++k) eye[k] = -(v[12] * v[4 * k] + v[13] * v[4 * k + 1] + v[14] * v[4 * k + 2]);
    for (uint32_t t = 0; t < p->count; ++t) {
        one[t].far = 0; one[t].at = t;
        for (uint32_t i = 0; i < 3; ++i) {              /* by the farthest of its corners, as the game does */
            float c[3], far = 0;
            memcpy(c, corner(p, in[3 * t + i]), 12);
            for (int k = 0; k < 3; ++k) { const float d = c[0] * world[k] + c[1] * world[4 + k] + c[2] * world[8 + k] + world[12 + k] - eye[k]; far += d * d; }
            if (far > one[t].far) one[t].far = far;
        }
    }
    for (uint32_t t = 1; t < p->count; ++t) { uint32_t k = t; for (x.far = one[t].far, x.at = one[t].at; k && one[k - 1].far < x.far; --k) one[k] = one[k - 1]; one[k].far = x.far; one[k].at = x.at; }
    for (uint32_t t = 0; t < p->count; ++t) memcpy(sorted + 3 * t, in + 3 * one[t].at, 6);
    return sorted;
}
/* Objects with one model, from `i` to before `next`. `over`: the parts that lie over others or let something through, else those that hide. */
static void draw_some(const float *v, const float *projection, const world_fog *fog, const d3d_state *whole, int over, const struct shown_thing *i, const struct shown_thing *next)
{
    static d3d_state s;
    const uint32_t m = i->model;
    if (lets_through(m) != over) return;        /* whole in its turn, as pane_new has it */
    for (uint32_t k = 0; k < model[m].count; ++k) {
        const piece *p = &all->piece[model_piece[model[m].first + k]];
        int taken = 0;
        for (const struct shown_thing *t = i; t < next; ++t) {
            if (!t->in_view) continue;
            if (!taken) {
                if (!take_look(&s, p->look, v, projection, fog, whole)) break;
                for (int q = 0; q < D3D_STREAMS; ++q) s.stream[q].buffer = p->stream[q];
                s.indices = p->indices; s.base_vertex = p->base;
                taken = 1;
            }
            memcpy(s.world, t->world, 64);
            s.render[RS_AMBIENT] = t->ambient;
            if (s.render[RS_CULL] != 1) s.render[RS_CULL] = is_mirrored(t->world) ? 3 : 2;
            const uint32_t lit = t->lit, own = t->own, lamps = own ? own_lamps[own - 1].count : lit ? all->lit[lit - 1].count : 0;
            const d3d_light *const lamp = own ? own_lamps[own - 1].lamp : all->lit[lit ? lit - 1 : 0].lamp;
            for (uint32_t q = 0; q < LAMPS; ++q) { s.light_on[q] = q < lamps; if (q < lamps) s.light[q] = lamp[q]; }
            s.version.shaders = s.version.vertex = s.version.fragment = ++version;
            const uint16_t *const sorted = farthest_triangles_first(p, t->world);
            const d3d_draw d = {p->primitive, p->count, sorted ? 0 : p->first, sorted ? (const void *)sorted : p->indices->data, p->indices->o.format == F_INDEX32 ? 4 : 2, NULL, 0, p->low, p->used};
            s.indices = sorted ? NULL : p->indices;
            gpu_draw(&s, &d);
            ++thing_draws; sums.triangles += p->count;
        }
    }
}
/* The objects in view, what hides of them. */
static void draw_things(const float *v, const float *projection, const world_fog *fog, const d3d_state *whole)
{
    const float a = projection[0], b = projection[5], la = sqrtf(a * a + 1), lb = sqrtf(b * b + 1), end = fog->end > 0 ? fog->end : 65536;
    const uint64_t began = host_ticks_us();
    for (uint32_t i = 0; i < shown_things; ++i) {
        const float *m = shown[i].world, r = shown[i].reach, depth = m[12] * v[2] + m[13] * v[6] + m[14] * v[10] + v[14];
        const float side = fabsf(m[12] * v[0] + m[13] * v[4] + m[14] * v[8] + v[12]), up = fabsf(m[12] * v[1] + m[13] * v[5] + m[14] * v[9] + v[13]);
        shown[i].in_view = !(depth < -r || depth > end + r || side * a - depth > r * la || up * b - depth > r * lb);
        things_in_view += shown[i].in_view;
    }
    for (uint32_t i = 0, next; i < shown_things; i = next) {        /* sorted by model */
        const uint32_t m = shown[i].model;
        for (next = i; next < shown_things && shown[next].model == m; ++next) { }
        draw_some(v, projection, fog, whole, 0, shown + i, shown + next);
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
            if (used + count > CORNERS && full(6, "corners of people")) continue;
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
/* The chip leaves out a triangle whose corners, divided by their depth, all lie past the same side of the picture, and does not mind that one behind the eye comes out on the
 * opposite side: a roof or a wall beside the eye then lacks a large triangle. Such triangles are cut here where they come near the eye, and drawn once more. */
#ifdef __vita__
#define CUT_AT 2.0f                         /* the game's pictures begin at a depth of 5 */
int world_cuts = 1;                         /* "do cut 0": without */
static uint32_t cuts, cut_looked;
/* To read the corners out of the chip's memory took 3.3 us a triangle, 3 ms a frame. So each fixed piece keeps those of its large triangles here, in the level's place, from the
 * first time that it lies beside the eye. Small ones cannot reach from behind the eye into the picture: the eye keeps its distance from walls. */
#define LARGE 49152u                        /* 1.7 MB; library1 looked at 28,880 in one picture */
#define LARGE_EDGE 64.0f                    /* large */
#define MIDDLE_EDGE 16.0f                   /* of middle size: matters only within a few metres, so those of far pieces need no room */
typedef struct { int16_t at[3][3]; uint16_t number; } large_one;      /* the corners from the middle of the ball, in 1/32767 of its radius */
static large_one *large;
static float (*large_ball)[4];              /* looked at first: the middle and the radius, close together in memory */
static uint32_t large_first[2][PIECES];
static uint16_t large_count[2][PIECES];
static uint32_t corner_index(const piece *p, uint32_t at)
{
    return p->base + (p->indices->o.format == F_INDEX32 ? ((const uint32_t *)(const void *)p->indices->data)[at] : ((const uint16_t *)(const void *)p->indices->data)[at]);
}
static void large_find(const d3d_state *from, uint32_t c, uint32_t k)
{
    const piece *const p = &all->piece[k];
    const float *const w = from->world;
    large_known[c][k] = 1; large_first[c][k] = larges; large_count[c][k] = 0;
    if (p->primitive != 4 || (!large_ball && (!(large = memory(LARGE * sizeof *large)) || !(large_ball = memory(LARGE * sizeof *large_ball))))) return;
    const d3d_element *const place = &from->layout.element[VR_POSITION];
    const uint8_t *const places = p->stream[place->stream]->data + place->offset;
    const uint32_t stride = from->stream[place->stream].stride;
    float widest = .01f;
    for (uint32_t t = 0; t < p->count; ++t) {
        struct { float at[3][3]; } one;
        float longest = 0;
        if (t > UINT16_MAX) break;
        for (uint32_t i = 0; i < 3; ++i) {
            float f[3];
            memcpy(f, places + corner_index(p, p->first + 3 * t + i) * stride, 12);
            for (int q = 0; q < 3; ++q) one.at[i][q] = f[0] * w[q] + f[1] * w[4 + q] + f[2] * w[8 + q] + w[12 + q];
        }
        for (int i = 0; i < 3; ++i) {
            const float *const a = one.at[i], *const b = one.at[(i + 1) % 3];
            const float edge = (a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]);
            if (edge > longest) longest = edge;
        }
        if (c ? longest < MIDDLE_EDGE * MIDDLE_EDGE || longest >= LARGE_EDGE * LARGE_EDGE : longest < LARGE_EDGE * LARGE_EDGE) continue;
        if (larges == LARGE) {          /* many places were visited: all start anew, and this one is looked at in the next frame */
            static uint32_t emptied;
            if (emptied && frame_number - emptied < 2) { full(16, "large triangles beside the eye"); return; }
            emptied = frame_number;
            larges = 0;
            memset(large_known, 0, sizeof large_known); memset(large_count, 0, sizeof large_count);
            return;
        }
        float *const ball = large_ball[larges], r = 0;
        for (int q = 0; q < 3; ++q) ball[q] = (fminf(one.at[0][q], fminf(one.at[1][q], one.at[2][q])) + fmaxf(one.at[0][q], fmaxf(one.at[1][q], one.at[2][q]))) / 2;
        for (int i = 0; i < 3; ++i) {
            float d = 0;
            for (int q = 0; q < 3; ++q) d += (one.at[i][q] - ball[q]) * (one.at[i][q] - ball[q]);
            if (d > r) r = d;
        }
        ball[3] = sqrtf(r) + 1;
        if (ball[3] > widest) widest = ball[3];
        for (int i = 0; i < 3; ++i) for (int q = 0; q < 3; ++q) large[larges].at[i][q] = (int16_t)((one.at[i][q] - ball[q]) * (32767 / ball[3]));
        large[larges++].number = (uint16_t)t; ++large_count[c][k];
    }
    large_reach[c][k] = widest;
}
/* A triangle that begins behind the eye comes at most its own width before it, and the picture is narrow there. So where the whole piece is farther away than its largest triangle
 * allows, nothing of it is cut, and its triangles need no room. In library1 one picture had more than 28,000 of them beside the eye, and most were small and far to the side. */
static int large_far(uint32_t c, uint32_t k, const float *v, const float *projection)
{
    const float r = large_reach[c][k] > 0 ? large_reach[c][k] : LARGE_EDGE, corner = sqrtf(1 + 1 / (projection[0] * projection[0]) + 1 / (projection[5] * projection[5]));
    const float most = all->ball[3][k] + r + (2 * r + CUT_AT) * corner;
    float d = 0;
    for (int q = 0; q < 3; ++q) {
        const float at = all->ball[0][k] * v[q] + all->ball[1][k] * v[4 + q] + all->ball[2][k] * v[8 + q] + v[12 + q];
        d += at * at;
    }
    return d > most * most;
}
static void draw_cut(const d3d_state *from, uint32_t c_of, uint32_t number, const float *v, const float *projection)
{
    const piece *const p = &all->piece[number];
    static const uint8_t sizes[8] = {4, 8, 12, 16, 4, 4, 4, 8}, floats[8] = {1, 2, 3, 4, 0, 0, 0, 0};
    static const uint8_t order[6] = {0, 1, 2, 0, 2, 3};
    static d3d_state s;
    float all_of[16];
    if ((c_of || large_reach[c_of][number] > 0) && large_far(c_of, number, v, projection)) return;
    if (!large_known[c_of][number]) {
        large_find(from, c_of, number);
        if (large_known[c_of][number] && large_reach[c_of][number] > 0 && large_far(c_of, number, v, projection)) {
            larges = large_first[c_of][number]; large_count[c_of][number] = 0; large_known[c_of][number] = 0;
            return;
        }
    }
    for (int i = 0; i < 4; ++i) for (int k = 0; k < 4; ++k)
        all_of[4 * i + k] = v[4 * i] * projection[k] + v[4 * i + 1] * projection[4 + k] + v[4 * i + 2] * projection[8 + k] + v[4 * i + 3] * projection[12 + k];
    cut_looked += large_count[c_of][number];
    for (uint32_t t = large_first[c_of][number], end = t + large_count[c_of][number]; t < end; ++t) {
        const float *const ball = large_ball[t];
        if (fabsf(ball[0] * v[2] + ball[1] * v[6] + ball[2] * v[10] + v[14]) > ball[3]) continue;
        const large_one *const packed = &large[t];
        float at[3][3];
        for (int i = 0; i < 3; ++i) for (int q = 0; q < 3; ++q) at[i][q] = ball[q] + packed->at[i][q] * (ball[3] / 32767);
        uint32_t index[3];
        float c[3][4];
        for (int i = 0; i < 3; ++i) c[i][3] = at[i][0] * all_of[3] + at[i][1] * all_of[7] + at[i][2] * all_of[11] + all_of[15];
        if (c[0][3] > 0 && c[1][3] > 0 && c[2][3] > 0) continue;
        if (c[0][3] <= CUT_AT && c[1][3] <= CUT_AT && c[2][3] <= CUT_AT) continue;
        for (int i = 0; i < 3; ++i) for (int k = 0; k < 3; ++k) c[i][k] = at[i][0] * all_of[k] + at[i][1] * all_of[4 + k] + at[i][2] * all_of[8 + k] + all_of[12 + k];
        int past = 0;
        for (int k = 0; k < 2; ++k) for (int side = -1; side < 2; side += 2) {
            int n = 0;
            for (int i = 0; i < 3; ++i) n += c[i][3] > 0 ? (float)side * c[i][k] > c[i][3] : (float)side * c[i][k] < c[i][3];
            past |= n == 3;
        }
        if (!past) continue;
        for (uint32_t i = 0; i < 3; ++i) index[i] = corner_index(p, p->first + 3 * packed->number + i);
        /* the corners before the eye, and new ones on the edges that go past it */
        uint8_t corners[4][96], run[6 * 96];
        uint32_t n = 0, size = 0;
        for (uint32_t i = 0; i < 3; ++i) {
            const uint32_t j = (i + 1) % 3;
            const int here = c[i][3] > CUT_AT, there = c[j][3] > CUT_AT;
            for (int cut = 0; cut < 2; ++cut) {
                if (cut ? here == there : !here) continue;
                const float part = cut ? (CUT_AT - c[i][3]) / (c[j][3] - c[i][3]) : 0;
                size = 0;
                for (uint32_t e = 0; e < VR_COUNT; ++e) {
                    const d3d_element *const x = &from->layout.element[e];
                    if (!x->present) continue;
                    if (x->type > 7 || size + sizes[x->type] > sizeof corners[0]) return;
                    const uint8_t *const data = p->stream[x->stream]->data + x->offset;
                    const uint8_t *const a = data + index[i] * from->stream[x->stream].stride, *const b = data + index[j] * from->stream[x->stream].stride;
                    uint8_t *const to = corners[n] + size;
                    if (!cut) memcpy(to, a, sizes[x->type]);
                    else if (floats[x->type]) {
                        for (uint32_t k = 0; k < floats[x->type]; ++k) {
                            float f, g;
                            memcpy(&f, a + 4 * k, 4); memcpy(&g, b + 4 * k, 4);
                            f += (g - f) * part;
                            memcpy(to + 4 * k, &f, 4);
                        }
                    } else if (x->type == VT_COLOR) {
                        for (int k = 0; k < 4; ++k) to[k] = (uint8_t)((float)a[k] + ((float)b[k] - (float)a[k]) * part + .5f);
                    } else memcpy(to, part < .5f ? a : b, sizes[x->type]);
                    size += sizes[x->type];
                }
                ++n;
            }
        }
        if (n < 3) continue;
        memcpy(&s, from, sizeof s);
        for (uint32_t e = 0, at = 0; e < VR_COUNT; ++e) {
            d3d_element *const x = &s.layout.element[e];
            if (!x->present) continue;
            x->stream = 0; x->offset = (uint8_t)at; at += sizes[x->type];
        }
        s.version.layout = ++version;
        for (uint32_t i = 0; i < 3 * (n - 2); ++i) memcpy(run + i * size, corners[order[i]], size);
        const d3d_draw d = {.primitive = 4, .count = n - 2, .vertices = run, .stride = size};
        gpu_draw(&s, &d);
        ++cuts;
    }
}
#endif
static int no_ground;
/* Lamps that come and go shine on an object that never moves too, whose other light lies in its vertices. Says how many do. */
static uint32_t flash_on(d3d_state *s, uint32_t n)
{
    const float ball[4] = {all->ball[0][n], all->ball[1][n], all->ball[2][n], all->ball[3][n]};
    uint32_t lit = 0;
    for (uint32_t i = 0; i < passing_count && lit < LAMPS; ++i) {
        const float *const l = (const float *)(const void *)passing[i], x = l[5] - ball[0], y = l[6] - ball[1], z = l[7] - ball[2], reach = l[11] + ball[3];
        if (MEM8(passing[i][0] + 0x1CA) != 0x14 && x * x + y * y + z * z > reach * reach) continue;
        light_from(ADDRESS(passing[i]), ball, &s->light[lit++]);
    }
    for (uint32_t q = 0; q < LAMPS; ++q) s->light_on[q] = q < lit;
    s->version.shaders = s->version.vertex = ++version;
    return lit;
}
/* Whether the box around a part of the ground reaches into the part of the picture through which its zone is seen. In a dining room of Compound the zone outside is seen through
 * an opening below the ceiling, and a hill under the house stuck out of the floor. */
static int ground_in_sight(uint32_t i, const float *v, const float *projection, const float *part)
{
    const float *const ball[6] = {&all->ball[4][i], &all->ball[5][i], &all->ball[6][i], &all->ball[7][i], &all->ball[8][i], &all->ball[9][i]};
    float deepest = v[14];
    for (int k = 0; k < 3; ++k) deepest += v[4 * k + 2] * *ball[k] + fabsf(v[4 * k + 2]) * *ball[3 + k];
    if (deepest < part[4]) return 0;
    for (int side = 0; side < 4; ++side) {
        const int x = side & 1;
        const float sign = side < 2 ? 1 : -1;       /* sign * (size * across - limit * depth) has to be above 0 somewhere in the box */
        float most = sign * (projection[5 * x] * v[12 + x] - part[side] * v[14]);
        for (int k = 0; k < 3; ++k) {
            const float by = sign * (projection[5 * x] * v[4 * k + x] - part[side] * v[4 * k + 2]);
            most += by * *ball[k] + fabsf(by) * *ball[3 + k];
        }
        if (most < 0) return 0;
        /* A large box around the eye gets through that. What is seen lies beyond the way into the zone, where the limit is at least this far from the middle. */
        if (sign * part[side] <= 0) continue;
        most = sign * (projection[5 * x] * v[12 + x] - part[side] * part[4]);
        for (int k = 0; k < 3; ++k) {
            const float by = projection[5 * x] * v[4 * k + x];
            most += sign * by * *ball[k] + fabsf(by) * *ball[3 + k];
        }
        if (most < 0) return 0;
    }
    return 1;
}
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
        if (!only && in_pane[i]) continue;                  /* draw_through */
        if (range_of[i] && (left_out_here(range[range_of[i] - 1].tag, seen_from) || out_of_range(range[range_of[i] - 1].at, range[range_of[i] - 1].cull, seen_from))) continue;
        if (roomed_of[i] && roomed_of[i] != UINT16_MAX && seen_from->zones && v == seen_from->view && in_hidden_rooms(roomed_of[i] - 1, seen_from)) continue;
        const float x = all->ball[0][i], y = all->ball[1][i], z = all->ball[2][i], r = all->ball[3][i];
        const float depth = x * v[2] + y * v[6] + z * v[10] + v[14];
        /* Behind the end of the fog a wall has the color of the fog. It may hide a sky of another color, as in Bridge, where a brown strip stood in the grey without it. */
        if (depth < -r || r > FAR_AWAY || (!seen_from->sky && all->ball[7][i] == NO_BOX && depth > end + r)) continue;
        const float side = fabsf(x * v[0] + y * v[4] + z * v[8] + v[12]), up = fabsf(x * v[1] + y * v[5] + z * v[9] + v[13]);
        if (side * a - depth > r * la || up * b - depth > r * lb) continue;
        if (no_ground && !only && all->piece[i].indices == &own_indices && all->ball[7][i] != NO_BOX) {
            const float *const m = all->world[all->piece[i].place];
#ifndef __vita__
            if (getenv("P2_GROUND") && m[12] == 0 && m[13] == 0 && m[14] == 0) host_log("GROUND ours %d, piece %u, box %.0f %.0f %.0f half %.0f %.0f %.0f\n", no_ground == 1 ? 0 : ground_in_sight(i, v, projection, seen_from->ground), (unsigned)i,
                (double)all->ball[4][i], (double)all->ball[5][i], (double)all->ball[6][i], (double)all->ball[7][i], (double)all->ball[8][i], (double)all->ball[9][i]);
#endif
            if (m[12] == 0 && m[13] == 0 && m[14] == 0 && (no_ground == 1 || !ground_in_sight(i, v, projection, seen_from->ground))) continue;       /* a part of the ground */
        }
        /* The game leaves out a mesh or a part of the ground once its box lies behind the end of the fog. */
        if (all->ball[4][i] * v[2] + all->ball[5][i] * v[6] + all->ball[6][i] * v[10] + v[14]
            - fabsf(v[2]) * all->ball[7][i] - fabsf(v[6]) * all->ball[8][i] - fabsf(v[10]) * all->ball[9][i] > end && all->ball[7][i] != NO_BOX) continue;
        in_view[n++] = (uint16_t)i;
    }
    /* Walls that let something through come farthest first, as in the game: many write their depth, and a near grating then hid the one behind it. The passes of one wall are equally
     * far and stay in their order. */
    if (!only && from && from == split) {
        static float far[PIECES];
        for (uint32_t k = 0; k < n; ++k) {
            const uint16_t i = in_view[k];
            float d = 0;
            for (int q = 0; q < 3; ++q) { const float e = all->ball[0][i] * v[q] + all->ball[1][i] * v[4 + q] + all->ball[2][i] * v[8 + q] + v[12 + q]; d += e * e; }
            uint32_t to = k;
            for (; to && far[to - 1] < d * .9999f; --to) { far[to] = far[to - 1]; in_view[to] = in_view[to - 1]; }
            far[to] = d; in_view[to] = i;
        }
    }
    const uint64_t picked = host_ticks_us();
    uint32_t look = ~0u, place = ~0u, drawn = 0, flashed = 0;
    int there = 1;
    for (uint32_t k = 0; k < n; ++k) {
        const piece *p = &all->piece[in_view[k]];
        if (p->look == look && !there) continue;
        if (p->look != look) {
            look = p->look; place = ~0u; flashed = 0;
            there = take_look(&s, look, v, projection, fog, whole);
#ifndef __vita__
            if (getenv("P2_PIECE") && look == all->piece[atoi(getenv("P2_PIECE"))].look) {       /* a test: why a piece is not in the picture */
                host_log("PIECE look %u, there %d, is drawn for piece %u\n", (unsigned)look, there, (unsigned)in_view[k]);
                for (int i = 0; i < D3D_STAGES; ++i) if (((const d3d_state *)(const void *)all->look[look])->texture[i]) {
                    const d3d_texture *const t = ((const d3d_state *)(const void *)all->look[look])->texture[i];
                    host_log("PIECE   stage %d: texture %p, %s, now %p, %u x %u\n", i, (const void *)t, stands_in(t) ? "a stand-in" : "its own", (const void *)s.texture[i], s.texture[i] ? (unsigned)s.texture[i]->width : 0, s.texture[i] ? (unsigned)s.texture[i]->height : 0);
                }
            }
#endif
            if (!there) continue;
        }
        if (p->place != place) {
            place = p->place; memcpy(s.world, all->world[place], 64); s.version.vertex = ++version;
            if ((passing_count || flashed) && s.render[RS_LIGHTING] && p->indices != &own_indices) flashed = flash_on(&s, in_view[k]);
        }
        for (int i = 0; i < D3D_STREAMS; ++i) s.stream[i].buffer = p->stream[i];
        s.indices = p->indices; s.base_vertex = p->base;
        const uint32_t first_of = k;
        uint32_t triangles = p->count, low = p->low, end_of = p->low + p->used;
        const uint16_t *const sorted = only ? farthest_triangles_first(p, all->world[place]) : NULL;
        while (!sorted && k + 1 < n && goes_on(&all->piece[in_view[k]], &all->piece[in_view[k + 1]])) {
            const piece *q = &all->piece[in_view[++k]];
            triangles += q->count;
            if (q->low < low) low = q->low;
            if (q->low + q->used > end_of) end_of = q->low + q->used;
        }
        const d3d_draw d = {p->primitive, triangles, sorted ? 0 : p->first, sorted ? (const void *)sorted : p->indices->data, p->indices->o.format == F_INDEX32 ? 4 : 2, NULL, 0, low, end_of - low};
        if (sorted) s.indices = NULL;
#ifndef __vita__
        if (getenv("P2_PIECE") && in_view[first_of] <= atoi(getenv("P2_PIECE")) && in_view[k] >= atoi(getenv("P2_PIECE")))
            host_log("PIECE drawn: pieces %u to %u, %u triangles from %u, corners %u to %u, cull %u, base %u\n", (unsigned)in_view[first_of], (unsigned)in_view[k], (unsigned)triangles, (unsigned)p->first, (unsigned)low, (unsigned)end_of, (unsigned)s.render[RS_CULL], (unsigned)s.base_vertex);
#endif
        gpu_draw(&s, &d);
#ifdef __vita__
        const uint32_t cut_before = cuts;
        /* What lets something through would be seen twice: a pane of light in library1 was twice as bright. */
        for (uint32_t i = first_of; world_cuts && !s.render[RS_ALPHABLEND] && i <= k; ++i) {
            const uint32_t q = in_view[i];
            if (fabsf(all->ball[0][q] * v[2] + all->ball[1][q] * v[6] + all->ball[2][q] * v[10] + v[14]) < all->ball[3][q]) { draw_cut(&s, 0, q, v, projection); draw_cut(&s, 1, q, v, projection); }
        }
        if (cut_before != cuts) s.version.layout = ++version;
#else
        (void)first_of;
#endif
        sums.triangles += triangles; ++drawn;
    }
    sums.picking += picked - began; sums.drawing += host_ticks_us() - picked;
    return drawn;
}
/* Fixed and movable objects that let something through, in the game's order. */
static void draw_through(const float *v, const float *projection, const world_fog *fog, const d3d_state *whole)
{
    static uint16_t some[PIECES];
    uint32_t n = 0;
    for (uint32_t i = 0; i < throughs; ++i) {
        const uint32_t of = through[i].of;
        if (through[i].fixed) { memcpy(some + n, pane_piece + pane[of].first, 2 * pane[of].count); n += pane[of].count; continue; }
        if (!shown[of].in_view) continue;
        if (n) { sums.draws += draw_view(v, projection, fog, some, 0, n, whole); n = 0; }
        uint32_t next = i + 1;
        while (next < throughs && !through[next].fixed && through[next].of == through[next - 1].of + 1 && shown[through[next].of].model == shown[of].model) ++next;
        draw_some(v, projection, fog, whole, 1, shown + of, shown + of + next - i);
        i = next - 1;
    }
    if (n) sums.draws += draw_view(v, projection, fog, some, 0, n, whole);
}
static void held_draw(uint32_t which)
{
    static uint16_t some[PIECES];
    static d3d_state whole;
    const world_camera *const c = seen_from;
    uint32_t n = 0;
    if (!ready || !pieces || !c || !d3d8_state.target) return;
    whole.target = d3d8_state.target; whole.depth = d3d8_state.depth;
    whole.viewport.width = whole.target->texture->width; whole.viewport.height = whole.target->texture->height; whole.viewport.far = 1;
    for (uint32_t i = which >> 16; i < (which & 0xFFFF); ++i) {
        const uint32_t of = held[held_drawn][i].of;
        if (!held[held_drawn][i].fixed) {
            const struct shown_thing *const t = &held_thing[held_drawn][of];
            if (n) { sums.draws += draw_view(c->view, c->projection, &c->fog, some, 0, n, &whole); n = 0; }
            draw_some(c->view, c->projection, &c->fog, &whole, 1, t, t + 1);
            continue;
        }
        memcpy(some + n, pane_piece + pane[of].first, 2 * pane[of].count); n += pane[of].count;
    }
    if (n) sums.draws += draw_view(c->view, c->projection, &c->fog, some, 0, n, &whole);
}
/* Whether wall a lies behind wall b: b is wholly on the eye's side of a's plane, and a not on the eye's side of b's. */
static int on_eyes_side(const piece *of, const piece *what, const float *eye)
{
    const uint16_t *const in = (const uint16_t *)(const void *)own_indices.data;
    float c[3][3], n[3];
    for (uint32_t i = 0; i < 3; ++i) memcpy(c[i], corner(of, in[of->first + i]), 12);
    for (int k = 0; k < 3; ++k) n[k] = (c[1][(k + 1) % 3] - c[0][(k + 1) % 3]) * (c[2][(k + 2) % 3] - c[0][(k + 2) % 3]) - (c[1][(k + 2) % 3] - c[0][(k + 2) % 3]) * (c[2][(k + 1) % 3] - c[0][(k + 1) % 3]);
    const float size = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]), at = n[0] * (eye[0] - c[0][0]) + n[1] * (eye[1] - c[0][1]) + n[2] * (eye[2] - c[0][2]);
    if (size == 0 || fabsf(at) < size) return 0;
    for (uint32_t i = 0; i < 3 * what->count; ++i) {
        float w[3];
        memcpy(w, corner(what, in[what->first + i]), 12);
        const float far = n[0] * (w[0] - c[0][0]) + n[1] * (w[1] - c[0][1]) + n[2] * (w[2] - c[0][2]);
        if ((at > 0 ? far : -far) < -size) return 0;
    }
    return 1;
}
static int lies_behind(const piece *a, const piece *b, const float *eye) { return on_eyes_side(a, b, eye) && !on_eyes_side(b, a, eye); }
void world_test_draw_all(const world_camera *c)
{
    no_ground = c->no_ground; seen_from = c;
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
            /* The room of the sky may lie right beside the level, as in DogPound, where 1024 walls of the level took the place of the clouds: only what reaches into its zone. */
            const uint32_t zone = zone_at(level_model, sky_of);
            const uint64_t here = zone && zone < 64 ? (uint64_t)1 << zone : 0;
            /* Here the game draws all walls before the meshes, see-through ones too: the upper clouds are a wall, and hide what the lower ones cover. */
            for (uint32_t group = 0, before = 0; group < 3; ++group, before = skies) for (uint32_t i = 0; i < fixed_pieces; ++i) {
                if (here && roomed_of[i] && roomed_of[i] != UINT16_MAX && !(roomed[roomed_of[i] - 1].zones & here)) continue;
                if (group != (all->piece[i].indices != &own_indices ? 2u : stage_of(&all->piece[i]) ? 1u : 0u)) continue;
                float q = 0;
                for (int k = 0; k < 3; ++k) q += (all->ball[k][i] - sky_of[k]) * (all->ball[k][i] - sky_of[k]);
                if (q >= SKY_ROOM * SKY_ROOM) continue;
                if (skies == 1024) { full(25, "pieces of the sky"); break; }
                /* Clouds and the glow of the sun write their depth, so the farthest has to come first. They were noted in the order that was right for another eye, and the
                 * glow cut a triangle out of the clouds of Junkyard. */
                uint32_t to = skies++;
                for (; group == 1 && to > before && lies_behind(&all->piece[i], &all->piece[sky[to - 1]], sky_of); --to) sky[to] = sky[to - 1];
                sky[to] = (uint16_t)i;
            }
        }
#ifndef __vita__
        static uint32_t told_skies;
        if (told_skies != skies) { told_skies = skies; host_log("WORLD %u pieces in the sky, zone %u\n", (unsigned)skies, (unsigned)zone_at(level_model, sky_of)); }
        if (getenv("P2_WHO_SKY") && pair_due(d3d8_frames)) for (uint32_t i = 0; i < skies; ++i) {
            const piece *const p = &all->piece[sky[i]];
            host_log("SKY %u: piece %u, look %u, %u triangles, stage %u, rank %u, a wall %d, ball %.0f %.0f %.0f %.0f, move %u, range %u\n", (unsigned)i, (unsigned)sky[i], (unsigned)p->look, (unsigned)p->count, (unsigned)stage_of(p),
                     (unsigned)rank_of(p), p->indices == &own_indices, (double)all->ball[0][sky[i]], (double)all->ball[1][sky[i]], (double)all->ball[2][sky[i]], (double)all->ball[3][sky[i]], look_move[p->look][0], range_of[sky[i]]);
        }
#endif
        sums.sky += draw_view(c->sky_view, c->projection, &c->sky_fog, sky, 0, skies, &whole);
        gpu_clear(&whole, 0, NULL, 2, 0, 1, 0);
    }
    sums.draws += draw_view(c->view, c->projection, &c->fog, NULL, 0, split, &whole);
    draw_things(c->view, c->projection, &c->fog, &whole);
    draw_people(c->view, c->projection, &c->fog, &whole, 0);
#ifdef __vita__
    draw_asked(c->view, c->projection, &whole);
#endif
    sums.draws += draw_view(c->view, c->projection, &c->fog, NULL, split, fixed_pieces - split, &whole);
    held_drawn = held_filled;
    draw_through(c->view, c->projection, &c->fog, &whole);
    draw_people(c->view, c->projection, &c->fog, &whole, 1);
    const uint64_t took = host_ticks_us() - began;
    if (took > sums.most) sums.most = took;
    if (++sums.frames == 100) {
        host_log("WORLD drawn: %u us to pick, %u us to draw a frame, at most %u together; %u draws and %u for the sky, %u triangles, %u looks; fog ends at %u\n", (unsigned)(sums.picking / 100),
                 (unsigned)(sums.drawing / 100), (unsigned)sums.most, (unsigned)(sums.draws / 100), (unsigned)(sums.sky / 100), (unsigned)(sums.triangles / 100), (unsigned)(sums.looks / 100), (unsigned)c->fog.end);
        host_log("WORLD objects: %u in view and %u draws a frame, in %u us\n", (unsigned)(things_in_view / 100), (unsigned)(thing_draws / 100), (unsigned)(things_time / 100));
        things_in_view = thing_draws = 0; things_time = 0;
#ifdef __vita__
        host_log("WORLD cut %u triangles in 100 frames, looked at %u a frame\n", (unsigned)cuts, (unsigned)(cut_looked / 100));
        cuts = cut_looked = 0;
#endif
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
/* With P2_WHO="DoorMover", how the game itself draws the objects of that class within 6 m of the eye, and how they would be drawn from here. */
static void tell_state(const char *who, const d3d_state *s)
{
    uint32_t lamps = 0;
    for (uint32_t k = 0; k < D3D_LIGHTS; ++k) lamps += s->light_on[k] != 0;
    host_log("TELL %s lighting %u, around %08X, %u lamps, colors %u %u, sources %u %u, material %g %g %g and %g %g %g, glow %g %g %g\n", who, (unsigned)s->render[RS_LIGHTING], (unsigned)s->render[RS_AMBIENT], (unsigned)lamps,
             (unsigned)s->stage[0][TS_COLOROP], (unsigned)s->stage[1][TS_COLOROP], (unsigned)s->render[RS_DIFFUSESOURCE], (unsigned)s->render[RS_AMBIENTSOURCE],
             (double)s->material.diffuse[0], (double)s->material.diffuse[1], (double)s->material.diffuse[2], (double)s->material.ambient[0], (double)s->material.ambient[1], (double)s->material.ambient[2],
             (double)s->material.emissive[0], (double)s->material.emissive[1], (double)s->material.emissive[2]);
}
/* With P2_NEAR="X,Y,Z": what differs between the game's own draws of a mesh at that place, and the looks of the pieces that stand for it here. */
/* With P2_WHO_AT: which of the game's own draws cover that point, in their order. */
static void tell_covering(const d3d_state *s, const d3d_draw *d)
{
    if (getenv("P2_GROUND") && ready && pair_due(d3d8_frames)) for (uint32_t k = 0; k < pieces; ++k) {        /* a test: which parts of the ground the game draws */
        const piece *const q = &all->piece[k];
        if (q->indices != &own_indices || all->ball[7][k] == NO_BOX || q->stream[0] != s->stream[0].buffer || q->base != s->base_vertex || d->low != q->low || d->used != q->used) continue;
        host_log("GROUND the game draws piece %u, box %.0f %.0f %.0f half %.0f %.0f %.0f\n", (unsigned)k, (double)all->ball[4][k], (double)all->ball[5][k], (double)all->ball[6][k], (double)all->ball[7][k], (double)all->ball[8][k], (double)all->ball[9][k]);
        break;
    }
    static uint32_t frame, number;
    float px, py;
    if (!ready || !pair_due(d3d8_frames) || !getenv("P2_WHO_AT") || sscanf(getenv("P2_WHO_AT"), "%f,%f", &px, &py) != 2) return;
    if (frame != d3d8_frames) { frame = d3d8_frames; number = 0; }
    ++number;
    const d3d_element *const e = &s->layout.element[VR_POSITION];
    if (s->layout.transformed || !e->present || d->vertices || !d->index || (d->primitive != 4 && d->primitive != 5)) return;
    const float *const w = s->world, *const v = s->view, *const q = s->projection;
    for (uint32_t t = 0; t < d->count; ++t) {
        double m[3][4], part[3], all_of = 0;
        for (uint32_t i = 0; i < 3; ++i) {
            const uint32_t at = d->first + (d->primitive == 4 ? 3 * t : t) + i, n = d->index_size == 2 ? ((const uint16_t *)d->index)[at] : ((const uint32_t *)d->index)[at];
            float c[3];
            double g[3], f[3];
            memcpy(c, s->stream[e->stream].buffer->data + (s->base_vertex + n) * s->stream[e->stream].stride + e->offset, 12);
            for (int x = 0; x < 3; ++x) g[x] = (double)(c[0] * w[x] + c[1] * w[4 + x] + c[2] * w[8 + x] + w[12 + x]);
            for (int x = 0; x < 3; ++x) f[x] = g[0] * (double)v[x] + g[1] * (double)v[4 + x] + g[2] * (double)v[8 + x] + (double)v[12 + x];
            for (int x = 0; x < 4; ++x) m[i][x] = f[0] * (double)q[x] + f[1] * (double)q[4 + x] + f[2] * (double)q[8 + x] + (double)q[12 + x];
        }
        for (int i = 0; i < 3; ++i) {
            const double *const a = m[(i + 1) % 3], *const b = m[(i + 2) % 3];
            part[i] = (a[1] * b[3] - a[3] * b[1]) * (double)px + (a[3] * b[0] - a[0] * b[3]) * (double)py + (a[0] * b[1] - a[1] * b[0]);
            all_of += part[i] * m[i][3];
        }
        if (all_of == 0) continue;
        for (int i = 0; i < 3; ++i) part[i] /= all_of;
        if (part[0] < 0 || part[1] < 0 || part[2] < 0) continue;
        const double depth = 1 / (part[0] + part[1] + part[2]);
        if (depth < 0 || depth > 20000) continue;
        host_log("GAME at: draw %u triangle %u of %u, depth %.1f, turned %d, cull %u, blend %u %u %u, test %u, zfunc %u write %u, at %.0f %.0f %.0f, x %.2f %.2f %.2f, y %.2f %.2f %.2f, texture %p, corners %p\n", (unsigned)number, (unsigned)t, (unsigned)d->count, depth,
                 all_of > 0, (unsigned)s->render[RS_CULL], (unsigned)s->render[RS_ALPHABLEND], (unsigned)s->render[RS_SRCBLEND], (unsigned)s->render[RS_DESTBLEND], (unsigned)s->render[RS_ALPHATEST], (unsigned)s->render[RS_ZFUNC], (unsigned)s->render[RS_ZWRITE],
                 (double)w[12], (double)w[13], (double)w[14], (double)w[0], (double)w[1], (double)w[2], (double)w[4], (double)w[5], (double)w[6], (const void *)s->texture[0], (const void *)s->stream[0].buffer);
    }
}
static void tell_near(const d3d_state *s)
{
    float at[3], near = 60;
    if (!getenv("P2_NEAR") || sscanf(getenv("P2_NEAR"), "%f,%f,%f,%f", at, at + 1, at + 2, &near) < 3 || !ready || !pair_due(d3d8_frames)) return;
    for (int k = 0; k < 3; ++k) if (fabsf(s->world[12 + k] - at[k]) > (k < 2 ? near : 300)) return;
    static uint8_t look[HEAD] __attribute__((aligned(8)));
    d3d_state *const l = (d3d_state *)(void *)look;
    memcpy(look, s, HEAD);
    tidy(l, s);
    tell_state("near, the game", s);
    for (uint32_t k = 0; k < 3; ++k) if (s->light_on[k]) host_log("TELL   lamp %u kind %u, %g %g %g, reach %g\n", (unsigned)k, (unsigned)s->light[k].type, (double)s->light[k].diffuse[0], (double)s->light[k].diffuse[1], (double)s->light[k].diffuse[2], (double)s->light[k].range);
    if (getenv("P2_NEAR_GAME")) {
        host_log("TELL   blend %u %u %u, stage 0 %u %u %u, 1 %u %u %u, 2 %u, zfunc %u write %u, textures %p %p, corners %p\n", (unsigned)s->render[RS_ALPHABLEND], (unsigned)s->render[RS_SRCBLEND], (unsigned)s->render[RS_DESTBLEND],
                 (unsigned)s->stage[0][1], (unsigned)s->stage[0][2], (unsigned)s->stage[0][3], (unsigned)s->stage[1][1], (unsigned)s->stage[1][2], (unsigned)s->stage[1][3], (unsigned)s->stage[2][1],
                 (unsigned)s->render[RS_ZFUNC], (unsigned)s->render[RS_ZWRITE], (const void *)s->texture[0], (const void *)s->texture[1], (const void *)s->stream[0].buffer);
        return;
    }
    for (uint32_t k = 0; k < pieces; ++k) {
        const piece *const p = &all->piece[k];
        if (memcmp(all->world[p->place], s->world, 64)) continue;
        const d3d_state *const o = (const d3d_state *)(const void *)all->look[p->look];
        host_log("TELL   piece %u, pass %u, %u triangles from %u, ball %.0f, lit by %u\n", (unsigned)k, (unsigned)p->pass, (unsigned)p->count, (unsigned)p->first, (double)all->ball[3][k], (unsigned)all->lit_by[p->place]);
        tell_state("near, ours", o);
        for (uint32_t w = 0, told = 0; w < HEAD / 4 && told < 40; ++w) {
            const uint32_t x = ((const uint32_t *)(const void *)l)[w], y = ((const uint32_t *)(const void *)o)[w];
            const size_t b = 4 * (size_t)w;
            if (x == y || (b >= offsetof(d3d_state, texture) && b < offsetof(d3d_state, texture_matrix)) || (b >= offsetof(d3d_state, stream) && b < offsetof(d3d_state, material))) continue;
            ++told;
            if (b < offsetof(d3d_state, stage)) host_log("TELL     render %u: %08X, ours %08X\n", (unsigned)w, (unsigned)x, (unsigned)y);
            else if (b < offsetof(d3d_state, texture)) host_log("TELL     stage %u state %u: %08X, ours %08X\n", (unsigned)((w - 256) / 32), (unsigned)((w - 256) % 32), (unsigned)x, (unsigned)y);
            else host_log("TELL     word at %u: %08X, ours %08X\n", (unsigned)b, (unsigned)x, (unsigned)y);
        }
    }
}
static void tell_draw(const d3d_state *s)
{
    if (getenv("P2_ORDER") && ready && pair_due(d3d8_frames)) {          /* in which order the game draws walls and objects */
        const float *const w = s->world;
        uint32_t q = 0, t = 0;
        while (q < places && memcmp(all->world[q], w, 64)) ++q;
        while (t < things && memcmp(thing[t].world, w, 64)) ++t;
        host_log("ORDER %s, place %d, thing %d, at %.0f %.0f %.0f, blend %u %u %u, test %u, zfunc %u write %u, bias %u, cull %u, corners %p of %u, base %u, x %.1f %.1f %.1f y %.1f %.1f %.1f\n", w[12] == 0 && w[13] == 0 && w[14] == 0 ? "wall" : t < things ? "thing" : q < places ? "fixed" : "other",
                 q < places ? (int)q : -1, t < things ? (int)t : -1, (double)w[12], (double)w[13], (double)w[14], (unsigned)s->render[RS_ALPHABLEND], (unsigned)s->render[RS_SRCBLEND], (unsigned)s->render[RS_DESTBLEND],
                 (unsigned)s->render[RS_ALPHATEST], (unsigned)s->render[RS_ZFUNC], (unsigned)s->render[RS_ZWRITE], (unsigned)s->render[RS_ZBIAS], (unsigned)s->render[RS_CULL], (const void *)s->stream[0].buffer,
                 (unsigned)(s->stream[0].buffer ? s->stream[0].buffer->length : 0), (unsigned)s->base_vertex, (double)w[0], (double)w[1], (double)w[2], (double)w[4], (double)w[5], (double)w[6]);
    }
    tell_near(s);
    const char *const wanted = getenv("P2_WHO");
    if (!wanted || !wanted[1] || !ready || !pair_due(d3d8_frames)) return;
    for (uint32_t i = 0; i < things; ++i) {
        char kind[64];
        if (memcmp(thing[i].world, s->world, 64)) continue;
        object_name(kind, MEM32(thing[i].actor + 0x24));
        if (strcmp(kind, wanted)) continue;
        uint32_t color = 0;
        object_light(thing[i].actor, &color);
        host_log("TELL object %u model %d glow light %08X\n", (unsigned)thing[i].number, (int)thing[i].model, (unsigned)color);
        tell_state("game", s);
        if (thing[i].model != UNKNOWN) tell_state("ours", (const d3d_state *)(const void *)all->look[all->piece[model_piece[model[thing[i].model].first]].look]);
    }
}
/* With P2_WHO, what the level has in the picture goes to the log: where on the screen, how it is drawn, and whether the game drew it just now. */
static void who_is_there(const world_camera *c, uint32_t scene)
{
    const uint32_t level = level_noted, list = MEM32(level + 0x2C), count = MEM32(level + 0x30);
    const float *v = c->view;
    float px, py;
    if (getenv("P2_WHO_AT") && sscanf(getenv("P2_WHO_AT"), "%f,%f", &px, &py) == 2) for (uint32_t i = 2; i < count; ++i) {       /* whose ball covers that point */
        static uint32_t record[0x24] __attribute__((aligned(16)));
        static float matrix[16];
        uint32_t a = MEM32(list + 4 * i), q = 0, t = 0;
        char kind[64], mesh[64] = "-", name[64];
        if (!a || (MEM8(a + DRAWN_AS) != 8 && MEM8(a + DRAWN_AS) != 2) || (MEM8(a + DRAWN_AS) == 8 && !MEM32(a + STATIC_MESH))) continue;
        g_ecx = ADDRESS(record);
        guest_call(DRAWN_ACTOR, 1, &a, 1);
        const float *const b = (const float *)(const void *)&record[0x64 / 4];
        const float depth = b[0] * v[2] + b[1] * v[6] + b[2] * v[10] + v[14], x = b[0] * v[0] + b[1] * v[4] + b[2] * v[8] + v[12], y = b[0] * v[1] + b[1] * v[5] + b[2] * v[9] + v[13];
        if (depth < -b[3] || depth > 5000 || fabsf(x - px * depth / c->projection[0]) > b[3] * 1.3f || fabsf(y - py * depth / c->projection[5]) > b[3] * 1.3f) continue;
        object_name(kind, MEM32(a + 0x24)); object_name(name, a);
        if (MEM8(a + DRAWN_AS) == 8) object_name(mesh, MEM32(a + STATIC_MESH));
        g_ecx = a;
        guest_call(MEM32(MEM32(a) + TO_WORLD), 1, (uint32_t[]){ADDRESS(matrix)}, 1);
        while (q < places && memcmp(all->world[q], matrix, 64)) ++q;
        while (t < things && thing[t].actor != a) ++t;
        host_log("COVER %s %s mesh %s, depth %.0f radius %.0f, %s%u rooms, fixed %u, goes to the list of see-through %u, drawn %.2f s ago, place %d, thing %d model %d, flags %08X %08X\n", kind, name, mesh, (double)depth, (double)b[3],
                 MEM32(a + of.hidden) & of.hidden_bit ? "hidden, " : "", (unsigned)MEM32(a + 0xB0), !!(MEM32(a + of.fixed) & of.fixed_bit), (unsigned)record[0x7C / 4],
                 (double)(MEMF(MEM32(a + 0x80) + 0x2C4) - MEMF(a + DRAWN_AT)), q < places ? (int)q : -1, t < things ? (int)t : -1, t < things && thing[t].model != UNKNOWN ? thing[t].model : -1, (unsigned)MEM32(a + 0x1DC), (unsigned)MEM32(a + 0x28));
        for (uint32_t k = 0; q < places && k < pieces; ++k) if (all->piece[k].place == q) {
            const uint32_t *const state = ((const d3d_state *)(const void *)all->look[all->piece[k].look])->render;
            host_log("COVER   piece %u: %u triangles, ball %.0f, its corners %d, stage %u, blend %u %u %u, in a pane %u\n", (unsigned)k, (unsigned)all->piece[k].count, (double)all->ball[3][k],
                     corners_of(MEM32(a + STATIC_MESH), all->piece[k].stream[0]), (unsigned)stage_of(&all->piece[k]), (unsigned)state[RS_ALPHABLEND], (unsigned)state[RS_SRCBLEND], (unsigned)state[RS_DESTBLEND], in_pane[k]);
        }
    }
    for (uint32_t i = 2; i < count; ++i) {
        const uint32_t a = MEM32(list + 4 * i);
        char kind[64], mesh[64] = "-", name[64];
        if (!a) continue;
        const float x = MEMF(a + PLACE), y = MEMF(a + PLACE + 4), z = MEMF(a + PLACE + 8);
        const float depth = x * v[2] + y * v[6] + z * v[10] + v[14], across = (x * v[0] + y * v[4] + z * v[8] + v[12]) * c->projection[0] / depth, up = (x * v[1] + y * v[5] + z * v[9] + v[13]) * c->projection[5] / depth;
        if (depth < 1 || depth > 5000 || fabsf(across) > 1.1f || fabsf(up) > 1.1f) continue;
        object_name(kind, MEM32(a + 0x24)); object_name(name, a);
        if (MEM8(a + DRAWN_AS) == 8 && MEM32(a + STATIC_MESH)) object_name(mesh, MEM32(a + STATIC_MESH));
        else if (MEM8(a + DRAWN_AS) == 2 && MEM32(a + MESH)) object_name(mesh, MEM32(a + MESH));
        host_log("WHO %4.0f %4.0f depth %5.0f: %s %s as %u mesh %s%s, drawn %.2f s ago\n", (double)(240 + 240 * across), (double)(136 - 136 * up), (double)depth, kind, name, (unsigned)MEM8(a + DRAWN_AS), mesh,
                 MEM32(a + of.hidden) & of.hidden_bit ? " hidden" : "", (double)(MEMF(MEM32(a + 0x80) + 0x2C4) - MEMF(a + DRAWN_AT)));
        if (MEM8(a + DRAWN_AS) == 8 && MEM32(a + STATIC_MESH)) {
            static d3d_light lamp[LAMPS];
            static uint32_t record[0x20];
            uint32_t color = 0, t = 0, mine = a;
            g_ecx = scene;
            const uint32_t may = guest_call(method(scene, FILTER), 1, &mine, 1);
            g_ecx = ADDRESS(record);
            guest_call(DRAWN_ACTOR, 1, &mine, 1);
            object_light(a, &color);
            while (t < things && thing[t].actor != a) ++t;
            for (uint32_t q = 0; q < MEM32(a + 0xB0) && q < 6; ++q) {
                const uint32_t leaf = MEM32(MEM32(a + 0xAC) + 4 * q), at = MEM32(MEM32(scene + 0x1BC) + 0xC0) + 20 * leaf;
                host_log("WHO   in room %u of zone %u; the eye is in zone %u\n", (unsigned)leaf, (unsigned)MEM32(at), (unsigned)MEM8(MEM32(scene + 4) ? scene + 0x1C4 : scene));
            }
            const uint32_t n = lamps_of(a, MEM32(a + 0x84), MEM32(scene + 0x1BC), (const float *)(const void *)&record[0x64 / 4], lamp);
            static float matrix[16];
            uint32_t q = 0;
            g_ecx = a;
            guest_call(MEM32(MEM32(a) + TO_WORLD), 1, (uint32_t[]){ADDRESS(matrix)}, 1);
            while (q < places && memcmp(all->world[q], matrix, 64)) ++q;
            for (uint32_t k = 0; q < places && k < pieces; ++k) if (all->piece[k].place == q)
                host_log("WHO   place %u, piece %u: %u triangles, ball %.0f %.0f %.0f %.0f, box %.0f %.0f %.0f half %.0f %.0f %.0f, its corners %d, pass %u, look %u\n", (unsigned)q, (unsigned)k, (unsigned)all->piece[k].count,
                         (double)all->ball[0][k], (double)all->ball[1][k], (double)all->ball[2][k], (double)all->ball[3][k], (double)all->ball[4][k], (double)all->ball[5][k], (double)all->ball[6][k],
                         (double)all->ball[7][k], (double)all->ball[8][k], (double)all->ball[9][k], corners_of(MEM32(a + STATIC_MESH), all->piece[k].stream[0]), (unsigned)all->piece[k].pass, (unsigned)all->piece[k].look);
            if (q == places) host_log("WHO   no place\n");
            host_log("WHO   may be drawn %u, %u rooms, fixed %u, 19C %X, glow %u, light %X and %X, thing %d model %d lit %d, lamps %u of at most %u, first %g %g %g\n", (unsigned)may, (unsigned)MEM32(a + 0xB0), !!(MEM32(a + of.fixed) & of.fixed_bit),
                     (unsigned)MEM32(a + 0x19C), (unsigned)MEM8(a + 0x184), (unsigned)color, (unsigned)record[0x74 / 4], t < things ? (int)t : -1, t < things ? (int)thing[t].model : -1, t < things ? (int)thing[t].lit : -1,
                     (unsigned)n, (unsigned)MEM8(a + 0x185), (double)lamp[0].diffuse[0], (double)lamp[0].diffuse[1], (double)lamp[0].diffuse[2]);
        }
    }
    const uint32_t model = MEM32(scene + 0x1BC);
    for (uint32_t i = 0; i < MEM32(model + 0x5C); ++i) {
        const uint32_t node = MEM32(model + 0x58) + 0x90 * i, marks = MEM32(node + NODE_MARKS + 4);
        uint32_t k = 0;
        if (!marks || !ball_in_view(c, (const float *)GPTR(node + 0x44))) continue;
        while (k < walls_marked && (wall_marked[k].model != model || wall_marked[k].node != i)) ++k;
        host_log("WHO wall %u has %u marks, section %d of %d, %s\n", (unsigned)i, (unsigned)marks, (int)MEM32(node + 0x78), (int)MEM32(node + 0x7C), k < walls_marked ? "known" : "NOT known");
    }
}
/* With P2_WHO_AT="X,Y", -1 to 1 across and up, the triangles of walls that cover that point: their corners as the graphics chip gets them. */
static void who_is_at(const world_camera *c, uint32_t scene)
{
    if (getenv("P2_ZONES")) {               /* the table of zones in the level's model, and the grounds */
        const uint32_t model = MEM32(scene + 0x1BC), objects = MEM32(GOBJECTS), last = MEM32(GOBJECTS + 4), list = MEM32(level_noted + 0x2C);
        host_log("ZONES eye in %u, model %08X\n", (unsigned)MEM8(scene + 0x1C4), (unsigned)model);
        for (uint32_t o = 0; o < 0x900; o += 4) for (uint32_t n = 0; n < last; ++n) {
            const uint32_t a = MEM32(objects + 4 * n);
            char kind[64];
            if (!a || a != MEM32(model + o)) continue;
            object_name(kind, MEM32(a + 0x24));
            host_log("ZONES model+%X: %s %u, then %08X %08X %08X %08X %08X\n", (unsigned)o, kind, (unsigned)n, (unsigned)MEM32(model + o + 4), (unsigned)MEM32(model + o + 8), (unsigned)MEM32(model + o + 12), (unsigned)MEM32(model + o + 16), (unsigned)MEM32(model + o + 20));
        }
        for (uint32_t n = 0; n < MEM32(level_noted + 0x30); ++n) {
            const uint32_t a = MEM32(list + 4 * n);
            char kind[64];
            static uint32_t region;
            if (!region) region = object_variable("Actor", "Region");
            if (!a) continue;
            object_name(kind, MEM32(a + 0x24));
            if (!strcmp(kind, "TerrainInfo")) host_log("ZONES ground %08X in zone %u, leaf %d, number %u\n", (unsigned)a, (unsigned)MEM8(a + region + 8), (int)MEM32(a + region + 4), (unsigned)MEM32(a + 4));
        }
    }
    float px, py;
    const float *v = getenv("P2_WHO_SKY") ? c->sky_view : c->view, *q = c->projection;       /* P2_WHO_SKY: what lies there in the sky */
    if (!getenv("P2_WHO_AT") || sscanf(getenv("P2_WHO_AT"), "%f,%f", &px, &py) != 2) return;
    for (uint32_t k = 0; k < pieces; ++k) {
        const piece *const p = &all->piece[k];
        if (p->primitive != 4 || all->ball[3][k] > FAR_AWAY) continue;
        for (uint32_t t = 0; t < p->count; ++t) {
            double m[3][4];
            for (uint32_t i = 0; i < 3; ++i) {
                const uint32_t at = p->first + 3 * t + i, n = p->indices->o.format == F_INDEX32 ? ((const uint32_t *)(const void *)p->indices->data)[at] : ((const uint16_t *)(const void *)p->indices->data)[at];
                float w[3];
                double e[3];
                memcpy(w, corner(p, n), 12);
                const float *const to = all->world[p->place], g[3] = {w[0] * to[0] + w[1] * to[4] + w[2] * to[8] + to[12], w[0] * to[1] + w[1] * to[5] + w[2] * to[9] + to[13], w[0] * to[2] + w[1] * to[6] + w[2] * to[10] + to[14]};
                for (int x = 0; x < 3; ++x) e[x] = (double)(g[0] * v[x] + g[1] * v[4 + x] + g[2] * v[8 + x] + v[12 + x]);
                for (int x = 0; x < 4; ++x) m[i][x] = e[0] * (double)q[x] + e[1] * (double)q[4 + x] + e[2] * (double)q[8 + x] + (double)q[12 + x];
            }
            /* the point as a mix of the three corners */
            double part[3], all_of = 0;
            for (int i = 0; i < 3; ++i) {
                const double *a = m[(i + 1) % 3], *b = m[(i + 2) % 3];
                part[i] = (a[1] * b[3] - a[3] * b[1]) * (double)px + (a[3] * b[0] - a[0] * b[3]) * (double)py + (a[0] * b[1] - a[1] * b[0]);
                all_of += part[i] * m[i][3];
            }
            if (all_of == 0) continue;
            for (int i = 0; i < 3; ++i) part[i] /= all_of;
            if (part[0] < 0 || part[1] < 0 || part[2] < 0) continue;
            const double depth = 1 / (part[0] + part[1] + part[2]);
            if (depth < 0 || depth > 20000) continue;
            host_log("WHO at: piece %u triangle %u depth %.0f, x y z w: %.1f %.1f %.1f %.1f | %.1f %.1f %.1f %.1f | %.1f %.1f %.1f %.1f, turned %d\n", (unsigned)k, (unsigned)t, depth, m[0][0], m[0][1], m[0][2], m[0][3],
                     m[1][0], m[1][1], m[1][2], m[1][3], m[2][0], m[2][1], m[2][2], m[2][3], all_of > 0);
            const d3d_state *const l = (const d3d_state *)(const void *)all->look[p->look];
            host_log("WHO at:   %u triangles, a wall %d, section %u, pass %u, place %u, ball %.0f %.0f %.0f %.0f, blend %u %u %u, test %u, colors %u %u, lighting %u\n", (unsigned)p->count, p->indices == &own_indices, (unsigned)p->section,
                     (unsigned)p->pass, (unsigned)p->place, (double)all->ball[0][k], (double)all->ball[1][k], (double)all->ball[2][k], (double)all->ball[3][k], (unsigned)l->render[RS_ALPHABLEND], (unsigned)l->render[RS_SRCBLEND],
                     (unsigned)l->render[RS_DESTBLEND], (unsigned)l->render[RS_ALPHATEST], (unsigned)l->stage[0][TS_COLOROP], (unsigned)l->stage[1][TS_COLOROP], (unsigned)l->render[RS_LIGHTING]);
            {
                static d3d_state t2;
                memcpy(&t2, l, HEAD);
                host_log("WHO at:   textures there %d, ball in the list %.0f, cull %u, zfunc %u, write %u, texture %p of %u, no ground %d\n", with_textures(&t2), (double)all->ball[3][k], (unsigned)l->render[RS_CULL], (unsigned)l->render[23], (unsigned)l->render[RS_ZWRITE],
                         (const void *)l->texture[0], (unsigned)all->look_hash[p->look], no_ground);
            }
            /* the walls of the level that it lies in */
            const uint32_t model = MEM32(scene + 0x1BC), nodes = MEM32(model + 0x58), surfaces = MEM32(model + 0x98);
            float w[3][3];
            for (uint32_t i = 0; i < 3; ++i) {
                const uint32_t at = p->first + 3 * t + i;
                memcpy(w[i], corner(p, p->indices->o.format == F_INDEX32 ? ((const uint32_t *)(const void *)p->indices->data)[at] : ((const uint16_t *)(const void *)p->indices->data)[at]), 12);
            }
            for (uint32_t i = 0, told = 0; i < MEM32(model + 0x5C) && told < 6; ++i) {
                const uint32_t node = nodes + i * 0x90, surface = surfaces + (MEM32(node + 0x34) << 6);
                const float *const f = GPTR(node), *const ball = GPTR(node + 0x44);
                int on = MEM8(node + 0x6E) != 0;
                for (int q = 0; q < 3; ++q) on &= fabsf(w[q][0] * f[0] + w[q][1] * f[1] + w[q][2] * f[2] - f[3]) < 1;
                const float a = (w[0][0] + w[1][0] + w[2][0]) / 3 - ball[0], b = (w[0][1] + w[1][1] + w[2][1]) / 3 - ball[1], d = (w[0][2] + w[1][2] + w[2][2]) / 3 - ball[2];
                if (!on || a * a + b * b + d * d > ball[3] * ball[3]) continue;
                char name[64] = "none";
                if (MEM32(surface)) object_name(name, MEM32(surface));
                ++told;
                host_log("WHO at:   in wall %u, flags %08X, %s, section %d\n", (unsigned)i, (unsigned)MEM32(surface + 4), name, (int)MEM32(node + 0x78));
            }
        }
    }
}
/* For a test: the game's picture without our own parts of the walk through a scene, to tell whether the game or the port leaves something out. */
__attribute__((constructor)) static void originals(void)
{
    extern int scene_walk_original, drawn_objects_original, scene_objects_as_before;
    if (getenv("P2_ORIGINAL")) scene_walk_original = drawn_objects_original = scene_objects_as_before = 1;
}
static int pair_due(uint32_t frame)
{
    const char *every = getenv("P2_PAIR") ? strchr(getenv("P2_PAIR"), ',') : NULL;
    return every && frame > 12 && frame % (uint32_t)atoi(every + 1) == 0;
}
void __real_sub_984774B0(void);
void second_core_wait(void);
void __real_sub_983E3DE0(void);
void __wrap_sub_983E3DE0(void);
void __wrap_sub_983E3DE0(void) { second_core_wait(); world_test_switches(MEM32(g_esp + 4)); __real_sub_983E3DE0(); }        /* UGameEngine::Draw; on the Vita: phases.c */
void __wrap_sub_984774B0(void);
void __wrap_sub_984774B0(void)
{
    const uint32_t scene = MEM32(g_esp + 4), to = MEM32(g_esp + 8);
    if (!MEM32(scene + 8)) { if (getenv("P2_KEEP_MARKS")) marks_stay(); world_test_marks_drawn(scene, ready); world_test_scene(&of_scene, scene); }
    __real_sub_984774B0();
    if (MEM32(scene + 8)) return;
    world_test_learn_unseen(scene, to); second_core_wait(); world_test_learnt();
    if (ready && pair_due(d3d8_frames)) {
        pair_save("game");
        if (getenv("P2_WHO")) who_is_there(&of_scene, scene);
        who_is_at(&of_scene, scene);
        textures_load(); world_test_draw_all(&of_scene);          /* the first time asks for textures that were never in view */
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
