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

#define PIECES 24576u
#define LOOKS 1536u
#define HEAD offsetof(d3d_state, light)     /* a look is the state without the lights */
#define FAR_AWAY 60000.0f                   /* a ball larger than this is no piece of a street */
#define INDEX_ROOM (6u << 20)              /* bytes for the indices of walls and streets, which the engine sends anew for every draw */
#define NEEDED_MOST 5000u                   /* draws in a frame that shows the whole level */

typedef struct {
    d3d_buffer *stream[D3D_STREAMS], *indices;
    uint32_t primitive, count, first, low, used, base, look, place, run, mark;
} piece;
static struct {
    piece piece[PIECES];
    float ball[4][PIECES], world[PIECES][16];
    uint16_t order[PIECES];
    uint32_t table[65536], look_hash[LOOKS];
    uint8_t look[LOOKS][HEAD];
} *all;
static uint32_t pieces, looks, places, draws, run_number, left_out[4], ready;
static uint64_t collecting;
static d3d_buffer own_indices;
static uint32_t own_used;
static float last_view[16];
static int fog_of_frame;
world_camera world_seen;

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

void world_test_draw(const d3d_state *s, const d3d_draw *d)
{
    ++draws;
    static const float nowhere[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    if (d->index && !d->vertices && !s->layout.transformed && s->stream[0].buffer && !(s->stream[0].buffer->o.usage & 0x200) && !memcmp(s->world, nowhere, 64)) {     /* a wall: the camera */
        memcpy(world_seen.view, s->view, 64);
        memcpy(world_seen.projection, s->projection, 64);
        /* The sky has a scene with a camera and fog of its own: the nearer fog of a frame is the level's. */
        float end, before;
        memcpy(&end, &s->render[RS_FOGEND], 4); memcpy(&before, &world_seen.fog[3], 4);
        if (s->render[RS_FOG] && end > 0 && (!fog_of_frame || end < before)) {
            fog_of_frame = 1;
            memcpy(world_seen.fog, &s->render[RS_FOGCOLOR], sizeof world_seen.fog);
            world_seen.fog_on = 1;
        }
    }
    if (ready) return;
    const uint64_t began = host_ticks_us();
    if (!all && !(all = memory(sizeof *all))) { ready = 1; return; }
    if (memcmp(last_view, s->view, 64)) { memcpy(last_view, s->view, 64); ++run_number; }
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
    for (int i = 0; i < D3D_STREAMS; ++i) l->stream[i].buffer = NULL;
    l->indices = NULL;
    l->base_vertex = 0;
    const uint32_t lh = mix(77, look, HEAD / 4);
    uint32_t k = 0, at = h & 65535;
    while (k < looks && all->look_hash[k] != lh) ++k;
    for (; all->table[at]; at = (at + 1) & 65535) {
        const piece *p = &all->piece[all->table[at] - 1];
        if ((!sent && p->indices != s->indices) || p->count != d->count || p->mark != mark || p->base != s->base_vertex || p->stream[0] != s->stream[0].buffer
            || memcmp(all->world[p->place], s->world, 64)) continue;
        if (p->run != run_number || p->look == k) { ++left_out[2]; return; }        /* seen in another direction, or the same again */
    }
    if (sent && !own_indices.data) {
        own_indices = (d3d_buffer){.o = {.kind = 7, .format = F_INDEX16, .usage = 8, .pool = 1}, .length = INDEX_ROOM};
        if (!gpu_buffer_new(&own_indices)) { host_log("WORLD no room for indices\n"); ready = 1; return; }
    }
    if (pieces == PIECES || (k == looks && looks == LOOKS) || (sent && own_used + 2 * corners > INDEX_ROOM)) { ++left_out[3]; return; }
    if (k == looks) { memcpy(all->look[k], look, HEAD); all->look_hash[looks++] = lh; }
    piece *p = &all->piece[pieces];
    for (int i = 0; i < D3D_STREAMS; ++i) p->stream[i] = s->stream[i].buffer;
    if (sent) { memcpy(own_indices.data + own_used, index, 2 * corners); }
    p->indices = sent ? &own_indices : s->indices; p->mark = mark; p->primitive = d->primitive; p->count = d->count; p->first = sent ? own_used / 2 : d->first;
    if (sent) own_used += 2 * corners;
    p->low = d->low; p->used = d->used; p->base = s->base_vertex; p->look = k; p->run = run_number;
    if (!places || memcmp(all->world[places - 1], s->world, 64)) memcpy(all->world[places++], s->world, 64);
    p->place = places - 1;
    measure_ball(pieces, s, d);
    all->table[at] = ++pieces;
    collecting += host_ticks_us() - began;
}

static int blended(const piece *p) { return ((const d3d_state *)(const void *)all->look[p->look])->render[RS_ALPHABLEND] != 0; }
static int by_look(const void *a, const void *b)
{
    const piece *p = &all->piece[*(const uint16_t *)a], *q = &all->piece[*(const uint16_t *)b];
    const int x = blended(p), y = blended(q);
    if (x != y) return x - y;
    if (p->look != q->look) return p->look < q->look ? -1 : 1;
    if (p->place != q->place) return p->place < q->place ? -1 : 1;
    return p->stream[0] < q->stream[0] ? -1 : p->stream[0] > q->stream[0];
}
static void frame_over(void)
{
    if (!ready && all && draws > NEEDED_MOST) {
        uint32_t triangles = 0;
        for (uint32_t i = 0; i < pieces; ++i) { all->order[i] = (uint16_t)i; triangles += all->piece[i].count; }
        qsort(all->order, pieces, sizeof *all->order, by_look);
        ready = 1;
        host_log("WORLD %u pieces with %u triangles, %u looks, %u places from %u draws in %u ms; %u KB and %u KB of indices\n", (unsigned)pieces, (unsigned)triangles, (unsigned)looks,
                 (unsigned)places, (unsigned)draws, (unsigned)(collecting / 1000), (unsigned)(sizeof *all >> 10), (unsigned)(own_used >> 10));
        host_log("WORLD left out: %u without buffers, %u changing, %u seen before, %u without room\n", (unsigned)left_out[0], (unsigned)left_out[1], (unsigned)left_out[2], (unsigned)left_out[3]);
    } else if (!ready && all) {
        memset(all->table, 0, sizeof all->table);
        pieces = looks = places = own_used = 0;
    }
    draws = 0;
    fog_of_frame = 0;
}

static struct { uint32_t frames, draws, triangles, looks; uint64_t picking, drawing, most; } sums;
void world_test_draw_all(const world_camera *c)
{
    static d3d_state s, clear;
    static uint16_t in_view[PIECES];
    static uint32_t version = 0x40000000u;
    if (!ready || !pieces || !d3d8_state.target) return;
    const uint64_t began = host_ticks_us();
    /* the planes of the sides, from the camera's own numbers: x and y of a point against its depth */
    const float *v = c->view, a = c->projection[0], b = c->projection[5], la = sqrtf(a * a + 1), lb = sqrtf(b * b + 1);
    float end;
    memcpy(&end, &c->fog[3], 4);
    if (!c->fog_on || !(end > 0)) end = 8000;
    uint32_t n = 0;
    for (uint32_t k = 0; k < pieces; ++k) {
        const uint32_t i = all->order[k];
        const float x = all->ball[0][i], y = all->ball[1][i], z = all->ball[2][i], r = all->ball[3][i];
        const float depth = x * v[2] + y * v[6] + z * v[10] + v[14];
        if (depth < -r || depth > end + r || r > FAR_AWAY) continue;
        const float side = fabsf(x * v[0] + y * v[4] + z * v[8] + v[12]), up = fabsf(x * v[1] + y * v[5] + z * v[9] + v[13]);
        if (side * a - depth > r * la || up * b - depth > r * lb) continue;
        in_view[n++] = (uint16_t)i;
    }
    const uint64_t picked = host_ticks_us();
    clear.target = d3d8_state.target; clear.depth = d3d8_state.depth;
    clear.viewport.width = clear.target->texture->width; clear.viewport.height = clear.target->texture->height; clear.viewport.far = 1;
    gpu_clear(&clear, 0, NULL, 3, c->fog[0], 1, 0);
    uint32_t look = ~0u, place = ~0u, triangles = 0, changes = 0;
    for (uint32_t k = 0; k < n; ++k) {
        const piece *p = &all->piece[in_view[k]];
        if (p->look != look) {
            look = p->look; place = ~0u; ++changes;
            memcpy(&s, all->look[look], HEAD);
            memcpy(s.view, c->view, 64);
            memcpy(s.projection, c->projection, 64);
            memcpy(&s.render[RS_FOGCOLOR], c->fog, sizeof c->fog);
            s.target = clear.target; s.depth = clear.depth; s.viewport = clear.viewport;
            s.version.shaders = s.version.vertex = s.version.fragment = s.version.layout = ++version;
        }
        if (p->place != place) { place = p->place; memcpy(s.world, all->world[place], 64); s.version.vertex = ++version; }
        for (int i = 0; i < D3D_STREAMS; ++i) s.stream[i].buffer = p->stream[i];
        s.indices = p->indices; s.base_vertex = p->base;
        const d3d_draw d = {p->primitive, p->count, p->first, p->indices->data, p->indices->o.format == F_INDEX32 ? 4 : 2, NULL, 0, p->low, p->used};
        gpu_draw(&s, &d);
        triangles += p->count;
    }
    const uint64_t done = host_ticks_us();
    sums.draws += n; sums.triangles += triangles; sums.looks += changes; sums.picking += picked - began; sums.drawing += done - picked;
    if (done - began > sums.most) sums.most = done - began;
    if (++sums.frames == 100) {
        host_log("WORLD drawn: %u us to pick, %u us to draw a frame, at most %u together; %u draws, %u triangles, %u looks; fog ends at %u\n", (unsigned)(sums.picking / 100),
                 (unsigned)(sums.drawing / 100), (unsigned)sums.most, (unsigned)(sums.draws / 100), (unsigned)(sums.triangles / 100), (unsigned)(sums.looks / 100), (unsigned)end);
        memset(&sums, 0, sizeof sums);
    }
}

#ifdef __vita__
static SceUID go, over;
static int busy, asked;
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
    busy = 1;
    sceKernelSignalSema(go, 1);
}
void world_test_wait(void)
{
    if (!busy) return;
    const uint64_t began = host_ticks_us();
    sceKernelWaitSema(over, 1, NULL);
    busy = 0;
    waiting.waited += host_ticks_us() - began;
    if (++waiting.frames == 100) {
        host_log("WORLD the game waited %u us a frame for it\n", (unsigned)(waiting.waited / 100));
        memset(&waiting, 0, sizeof waiting);
    }
}
void world_test_present(void) { frame_over(); }
#else
/* On a PC, to look at it: from the tenth frame on, every second one is drawn over by the test. */
static world_camera of_scene;
void __real_sub_984774B0(void);
void __wrap_sub_984774B0(void);
void __wrap_sub_984774B0(void)
{
    const uint32_t scene = MEM32(g_esp + 4);
    static uint32_t told;
    if (d3d8_frames > 8 && told < 0) {
        ++told;
        host_log("WORLD scene %08X, parent %08X, eye %g %g %g\n", (unsigned)scene, (unsigned)MEM32(scene + 8), MEMF(scene + 0x190), MEMF(scene + 0x194), MEMF(scene + 0x198));
        for (uint32_t o = 0x10; o < 0x190; o += 16) host_log("WORLD   %3X: %g %g %g %g\n", (unsigned)o, MEMF(scene + o), MEMF(scene + o + 4), MEMF(scene + o + 8), MEMF(scene + o + 12));
        for (int o = 0; o < 16; o += 4) host_log("WORLD   last view: %g %g %g %g   projection: %g %g %g %g\n", world_seen.view[o], world_seen.view[o + 1], world_seen.view[o + 2], world_seen.view[o + 3],
            world_seen.projection[o], world_seen.projection[o + 1], world_seen.projection[o + 2], world_seen.projection[o + 3]);
    }
    if (!MEM32(scene + 8)) { memcpy(of_scene.view, GPTR(scene + 0x10), 64); memcpy(of_scene.projection, GPTR(scene + 0x90), 64); }
    __real_sub_984774B0();
}
void world_test_present(void)
{
    frame_over();
    if (d3d8_frames >= 10 && d3d8_frames % 2 == 0) {
        const uint32_t before = sums.draws;
        memcpy(of_scene.fog, world_seen.fog, sizeof of_scene.fog); of_scene.fog_on = world_seen.fog_on;
        world_test_draw_all(&of_scene);
        host_log("WORLD frame %u: %u draws of ours\n", (unsigned)d3d8_frames, (unsigned)(sums.draws - before));
    }
}
#endif
#endif
