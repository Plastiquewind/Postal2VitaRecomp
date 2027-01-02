/* The renderer on the Vita's graphics chip (SceGxm), behind d3d8.h.
 *
 * Video memory is one block with a small allocator: textures, render targets, depth, and vertex and index buffers the
 * game fills once. Buffers it keeps changing stay in main memory; each draw copies what it uses into a ring the chip reads.
 * Something the chip may still read is given back only after the scene that used it last has ended.
 *
 * Shaders are written by shaders.c, compiled on the console by Sony's compiler (ur0:data/libshacccg.suprx, which the owner
 * installs). The app brings along those the game is known to need (shaders.bin, tools/ready_shaders.py); any other is compiled
 * the first time it is needed and kept in ux0:data/postal2/shaders. */
#include "world_test.h"
#include "shim.h"
#include "sampler.h"
#include "second_core.h"
#include "shaders.h"
#include "splash.h"
#include <psp2/kernel/clib.h>
#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/shacccg.h>
#include <psp2/appmgr.h>
#include <stdio.h>

#define SCREENS 3
#define STRIDE 960
#define FOLDER "ux0:data/postal2/"
#define ROUND(n, to) (((n) + (to) - 1) / (to) * (to))

#define CHECK(call) ({ int r_ = (call); if (r_ < 0) { static int told_; if (told_++ < 5) host_log("graphics: %s: %08X\n", #call, (unsigned)r_); } r_; })
#define MUST(call) ({ int m_ = (call); if (m_ < 0) { host_log("graphics: %s: %08X\n", #call, (unsigned)m_); void_lift_trap(0, "the graphics chip does not start"); } m_; })
#define ONCE(...) do { static int told_; if (!told_++) host_log(__VA_ARGS__); } while (0)

static SceGxmContext *context;
static SceGxmShaderPatcher *patcher;

/* ---- scenes, and what the chip has finished */
static volatile unsigned int *finished;     /* the last scene it ended */
static uint32_t scene = 1;                  /* the one being recorded, or the next */
static int in_scene, to_screen;             /* to_screen: the scene is drawn into the next screen itself */
static struct { d3d_texture *target, *depth; uint32_t width, height; int plain; float part; } now;    /* part: of the width and height that is drawn into */
static uint32_t frame = 1;
static uint64_t blocked;                    /* what this frame has waited for the chip so far */

static int scene_done(uint32_t n) { return (int32_t)(*finished - n) >= 0; }
static void scene_wait(uint32_t n)
{
    if (scene_done(n)) return;
    uint64_t began = host_ticks_us();
    /* The library waits for one exact value, which an earlier scene's may already have given way to: only good for the last. */
    const SceGxmNotification last = {finished, n};
    while (!scene_done(n)) if (n != scene - 1 || CHECK(sceGxmNotificationWait(&last)) < 0) sceKernelDelayThread(200);
    began = host_ticks_us() - began;
    sampler_spent[SPENT_WAITING] += began;
    blocked += began;
}

#ifdef PHASES
/* How long the chip works, for the tour of a level (survey.c). A thread looks every 200 us which scenes have ended. A scene's time begins when it was handed over, when the
 * one before it ended, or when the screen it is drawn into was no longer shown, whichever came last: so waiting for the screen does not count as work. */
#include "phases.h"
static struct { uint64_t given; int screen; } handed[64];       /* by scene; screen: -1 is none */
static uint64_t screen_free[SCREENS];       /* since when it is not shown */
static int watching;
static uint32_t chip_us, waited_us;         /* sums; they may run over */
static void chip_given(uint32_t n, int to)
{
    handed[n % 64].screen = to;
    __atomic_store_n(&handed[n % 64].given, host_ticks_us(), __ATOMIC_RELEASE);
}
static int chip_watch(SceSize size, void *nothing)
{
    (void)size; (void)nothing;
    uint32_t seen = 0;
    uint64_t ended = 0;
    int on = 0;
    for (;;) {
        if (!__atomic_load_n(&watching, __ATOMIC_ACQUIRE)) { on = 0; sceKernelDelayThread(20000); continue; }
        const uint32_t last = *finished;
        const uint64_t now_us = host_ticks_us();
        if (!on) { on = 1; seen = last; ended = now_us; }
        while (seen != last) {
            ++seen;
            uint64_t from = __atomic_load_n(&handed[seen % 64].given, __ATOMIC_ACQUIRE);
            const int to = handed[seen % 64].screen;
            if (from < ended) from = ended;
            if (to >= 0) { const uint64_t free = __atomic_load_n(&screen_free[to], __ATOMIC_ACQUIRE); if (from < free) from = free; }
            if (from < now_us) __atomic_fetch_add(&chip_us, (uint32_t)(now_us - from), __ATOMIC_RELAXED);
            ended = now_us;
        }
        sceKernelDelayThread(200);
    }
    return 0;
}
void gpu_watch(int on)
{
    static SceUID thread = -1;
    if (on && thread < 0) {
        thread = CHECK(sceKernelCreateThread("chip watch", chip_watch, 0x10000100 - 12, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL));
        if (thread >= 0) CHECK(sceKernelStartThread(thread, 0, NULL));
    }
    __atomic_store_n(&watching, on, __ATOMIC_RELEASE);
}
#else
#define chip_given(n, to) ((void)0)
#endif

/* ---- video memory */
typedef struct block { struct block *next; uint32_t at, size, used, last; } block;     /* last: a freed block's last scene */
static block *blocks;
static uint8_t *video;
static uint32_t video_size, video_used;

static void merge(void)
{
    for (block *b = blocks; b; b = b->next) {
        if (b->used == 2 && scene_done(b->last)) b->used = 0;
        while (!b->used && b->next && (!b->next->used || (b->next->used == 2 && scene_done(b->next->last)))) {
            block *gone = b->next;
            b->size += gone->size;
            b->next = gone->next;
            free(gone);
        }
    }
}
static void *take(uint32_t size)
{
    size = ROUND(size, 256);
    for (block *b = blocks; b; b = b->next) {
        if (b->used || b->size < size) continue;
        if (b->size > size) {
            block *rest = malloc(sizeof *rest);
            *rest = (block){b->next, b->at + size, b->size - size, 0, 0};
            b->next = rest;
            b->size = size;
        }
        b->used = 1;
        video_used += size;
        return video + b->at;
    }
    return NULL;
}
static void end_scene(void);
static void *video_new(uint32_t size)
{
    void *p = take(size);
    if (!p) { merge(); p = take(size); }
    if (!p) { end_scene(); scene_wait(scene - 1); merge(); p = take(size); }
    if (!p) { static int told; if (told++ < 20) host_log("graphics: no video memory for %u bytes, %u KB in use\n", (unsigned)size, (unsigned)(video_used >> 10)); }
    return p;
}
static void video_free(void *p)
{
    if (!p) return;
    uint32_t at = (uint32_t)((uint8_t *)p - video);
    for (block *b = blocks; b; b = b->next)
        if (b->at == at && b->used == 1) { b->used = 2; b->last = scene; video_used -= b->size; return; }
    ONCE("graphics: an unknown block is freed\n");
}

/* ---- main memory the chip reads: a ring for what changes from draw to draw */
#define RING (14u << 20)
static uint8_t *ring;
static uint32_t ring_head, ring_tail;       /* count bytes and never go back */
static struct { uint32_t scene, head; } ring_mark[256];
static uint32_t mark_first, mark_count;

static void *chip_memory(uint32_t size, SceKernelMemBlockType type, SceGxmMemoryAttribFlags access)
{
    void *p = NULL;
    size = ROUND(size, type == SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW ? 0x40000 : type == SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW ? 0x100000 : 0x1000);
    SceUID id = sceKernelAllocMemBlock("graphics", type, size, NULL);
    if (id < 0 && type == SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW) id = sceKernelAllocMemBlock("graphics", SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_NC_RW, size, NULL);
    MUST(id);
    MUST(sceKernelGetMemBlockBase(id, &p));
    MUST(sceGxmMapMemory(p, size, access));
    return p;
}
static void *code_memory(uint32_t size, unsigned int *offset, int vertex)
{
    void *p = NULL;
    SceUID id = MUST(sceKernelAllocMemBlock("shaders", SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_NC_RW, size, NULL));
    MUST(sceKernelGetMemBlockBase(id, &p));
    MUST(vertex ? sceGxmMapVertexUsseMemory(p, size, offset) : sceGxmMapFragmentUsseMemory(p, size, offset));
    return p;
}
static void *ring_new(uint32_t size)
{
    size = ROUND(size, 16);
    if (size > RING / 2) { ONCE("graphics: %u bytes in one draw\n", (unsigned)size); return NULL; }
    uint32_t skip = ring_head % RING + size > RING ? RING - ring_head % RING : 0;
    while (ring_head + skip + size - ring_tail > RING) {
        if (!mark_count) { ONCE("graphics: one scene fills the ring\n"); return NULL; }
        scene_wait(ring_mark[mark_first].scene);
        ring_tail = ring_mark[mark_first].head;
        mark_first = (mark_first + 1) % 256;
        --mark_count;
    }
    ring_head += skip + size;
    return ring + (ring_head - size) % RING;
}

/* ---- the screen */
typedef struct { void *memory; } shown;
static void *screen[SCREENS];
static SceGxmColorSurface screen_surface[SCREENS];
static SceGxmSyncObject *screen_sync[SCREENS];
static uint32_t back, front = SCREENS - 1;

/* When the chip falls behind, as behind thick smoke, the frame is drawn smaller, into the corner of a picture of its own, and stretched over the screen. In eighths of the
 * screen's width and height. */
int gpu_eighths_fixed;                      /* a test: always this size; 0: as the chip needs it */
static uint32_t eighths = 8;                /* of the frame being drawn */
#ifdef PHASES
void gpu_watched(uint32_t *chip, uint32_t *waited, uint32_t *size)
{
    *chip = __atomic_load_n(&chip_us, __ATOMIC_RELAXED);
    *waited = __atomic_load_n(&waited_us, __ATOMIC_RELAXED);
    *size = eighths;
}
#endif
static uint8_t *coarse;
static SceGxmColorSurface coarse_surface;
static SceGxmTexture coarse_texture;
static SceGxmSyncObject *coarse_sync;

void scene_choose_smallest(uint32_t us);     /* scene_walk.c: the same for the game's side */
static void choose_size(void)
{
    enum { LEAST = 5, SLOW = 28000, BEHIND = 3500, LATE = 3, CALM = 90, LONGEST_CALM = 1440 };
    static uint64_t before;
    static uint32_t late, quiet, calm = CALM, since_raised = LONGEST_CALM;
    const uint64_t now_us = host_ticks_us(), whole = now_us - before, waited = blocked;
    const uint32_t old = eighths;
    before = now_us; blocked = 0;
#ifdef PHASES
    __atomic_fetch_add(&waited_us, (uint32_t)waited, __ATOMIC_RELAXED);
#endif
    scene_choose_smallest((uint32_t)(whole < 1000000 ? whole : 1000000));
    if (gpu_eighths_fixed) eighths = (uint32_t)gpu_eighths_fixed;
    else if (whole < 500000) {              /* not after loading */
        ++since_raised;
        late = whole > SLOW && waited > BEHIND ? late + 1 : 0;
        quiet = waited < 1000 || whole < SLOW ? quiet + 1 : 0;
        if (late >= LATE && eighths > LEAST) {
            if (since_raised < CALM) { calm *= 2; if (calm > LONGEST_CALM) calm = LONGEST_CALM; }      /* it was too early: the next try waits longer */
            --eighths; late = quiet = 0;
        } else if (quiet >= calm && eighths < 8) { ++eighths; quiet = 0; since_raised = 0; }
        else if (quiet >= LONGEST_CALM) calm = CALM;
    }
    if (eighths < 8 && !coarse_sync) eighths = 8;
    if (eighths != old) host_log("graphics: the picture is %u/8 of the screen now; the chip was %u us behind in a frame of %u\n", (unsigned)eighths, (unsigned)waited, (unsigned)whole);
}

static void show(const void *data)
{
#ifdef PHASES
    static int before = -1;
    int is = -1;
    for (int k = 0; k < SCREENS; ++k) if (screen[k] == ((const shown *)data)->memory) is = k;
#endif
    const SceDisplayFrameBuf buffer = {sizeof buffer, ((const shown *)data)->memory, STRIDE, SCE_DISPLAY_PIXELFORMAT_A8B8G8R8, SCREEN_WIDTH, SCREEN_HEIGHT};
    sceDisplaySetFrameBuf(&buffer, SCE_DISPLAY_SETBUF_NEXTFRAME);
    sceDisplayWaitVblankStart();
#ifdef PHASES
    if (before >= 0 && before != is) __atomic_store_n(&screen_free[before], host_ticks_us(), __ATOMIC_RELEASE);
    before = is;
#endif
}

/* ---- images: textures, render targets, depth */
typedef struct {
    void *memory;
    SceGxmTexture texture;
    SceGxmColorSurface color;
    SceGxmDepthStencilSurface depth;
    SceGxmSyncObject *sync;
    uint32_t face_size;                     /* from one face of a cube to the next */
    uint16_t written[6];                    /* levels with something in them */
    struct { uint32_t sampling[6]; SceGxmTexture from, texture; } made;     /* the last answer of texture_for() */
    uint32_t drawn;                         /* the frame it was drawn into last */
} image;
static SceGxmTexture white;

static uint32_t unit_bytes(uint32_t format)
{
    switch (format) {
    case F_DXT1: return 8;
    case F_DXT3: case F_DXT5: return 16;
    case F_A8R8G8B8: case F_X8R8G8B8: case F_D24S8: case F_D24X8: return 4;
    case F_A8: case F_L8: return 1;
    }
    return 2;
}
static int packed(uint32_t format) { return format == F_DXT1 || format == F_DXT3 || format == F_DXT5; }
static uint32_t units(uint32_t format, uint32_t size, uint32_t level) { size = d3d_level(size, level); return packed(format) ? (size + 3) / 4 : size; }
static int power_of_two(uint32_t n) { return !(n & (n - 1)); }

static SceGxmTextureFormat texture_format(uint32_t format)
{
    switch (format) {
    case F_DXT1: return SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR;
    case F_DXT3: return SCE_GXM_TEXTURE_FORMAT_UBC2_ABGR;
    case F_DXT5: return SCE_GXM_TEXTURE_FORMAT_UBC3_ABGR;
    case F_X8R8G8B8: return SCE_GXM_TEXTURE_FORMAT_X8U8U8U8_1RGB;
    case F_R5G6B5: return SCE_GXM_TEXTURE_FORMAT_U5U6U5_RGB;
    case F_X1R5G5B5: return SCE_GXM_TEXTURE_FORMAT_X1U5U5U5_1RGB;
    case F_A1R5G5B5: return SCE_GXM_TEXTURE_FORMAT_U1U5U5U5_ARGB;
    case F_A4R4G4B4: return SCE_GXM_TEXTURE_FORMAT_U4U4U4U4_ARGB;
    case F_A8: return SCE_GXM_TEXTURE_FORMAT_U8_R000;
    case F_L8: return SCE_GXM_TEXTURE_FORMAT_U8_1RRR;
    case F_A8L8: return SCE_GXM_TEXTURE_FORMAT_U8U8_GRRR;
    default: return SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ARGB;
    }
}

/* Textures lie in the chip's order: the bits of x and y take turns, y first; along the longer side squares follow. */
static uint32_t spread(uint32_t v)
{
    v = (v | v << 8) & 0x00FF00FF; v = (v | v << 4) & 0x0F0F0F0F;
    v = (v | v << 2) & 0x33333333; return (v | v << 1) & 0x55555555;
}
static void reorder(uint8_t *chip, uint8_t *rows, uint32_t pitch, uint32_t width, uint32_t height, uint32_t bytes, int to_chip)
{
    uint32_t side = width < height ? width : height, bits = 0;
    while (1u << bits < side) ++bits;
#define COPY(type) for (uint32_t x = 0; x < width; ++x) { \
        type *a = (type *)(void *)chip + (row | spread(x & (side - 1)) << 1 | (width > height ? x >> bits << (2 * bits) : 0)), *b = (type *)(void *)line + x; \
        if (to_chip) *a = *b; else *b = *a; }
    typedef struct { uint64_t half[2]; } sixteen;
    for (uint32_t y = 0; y < height; ++y) {
        uint8_t *line = rows + y * pitch;
        uint32_t row = spread(y & (side - 1)) | (width > height ? 0 : y >> bits << (2 * bits));
        switch (bytes) {
        case 1: COPY(uint8_t) break;
        case 2: COPY(uint16_t) break;
        case 4: COPY(uint32_t) break;
        case 8: COPY(uint64_t) break;
        default: COPY(sixteen)
        }
    }
#undef COPY
}
static uint32_t level_at(const d3d_texture *t, uint32_t level)
{
    uint32_t at = 0;
    for (uint32_t i = 0; i < level; ++i) at += units(t->o.format, t->width, i) * units(t->o.format, t->height, i) * unit_bytes(t->o.format);
    return at;
}

static void start(void);
int gpu_texture_new(d3d_texture *t)
{
    if (!context) start();
    if (t->o.pool == 2) return (t->data = calloc(t->faces, t->size)) != NULL;       /* stays in main memory */
    image *i = calloc(1, sizeof *i);
    t->gpu = i;
    if (t->o.usage & D3D_SCREEN && t->width == SCREEN_WIDTH && t->height == SCREEN_HEIGHT) return 1;
    if (t->o.usage & 2) {
        uint32_t w = ROUND(t->width, SCE_GXM_TILE_SIZEX), h = ROUND(t->height, SCE_GXM_TILE_SIZEY);
        if (!(i->memory = video_new(4 * w * h))) return 1;
        CHECK(sceGxmDepthStencilSurfaceInit(&i->depth, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, w, i->memory, NULL));
        return 1;
    }
    if (t->o.usage & 1) {
        uint32_t w = ROUND(t->width, 8);
        if (!(i->memory = video_new(4 * w * t->height))) return 1;
        memset(i->memory, 0, 4 * w * t->height);
        CHECK(sceGxmColorSurfaceInit(&i->color, SCE_GXM_COLOR_FORMAT_A8R8G8B8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                     SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, t->width, t->height, w, i->memory));
        CHECK(sceGxmTextureInitLinear(&i->texture, i->memory, t->o.format == F_A8R8G8B8 ? SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ARGB : SCE_GXM_TEXTURE_FORMAT_X8U8U8U8_1RGB,
                                      t->width, t->height, 1));
        CHECK(sceGxmSyncObjectCreate(&i->sync));
        return 1;
    }
    if (!power_of_two(t->width) || !power_of_two(t->height)) { host_log("graphics: a texture of %u x %u stays white\n", (unsigned)t->width, (unsigned)t->height); return 1; }
    /* A cube with smaller levels has all of them, whatever the game asked for, and its larger faces start at multiples of 2 KB. */
    uint32_t levels = t->levels;
    if (t->faces == 6 && levels > 1) for (levels = 1; t->width >> levels; ++levels);
    i->face_size = level_at(t, levels);
    if (t->faces == 6 && levels > 1 && i->face_size > 512) i->face_size = ROUND(i->face_size, 2048);
    if (!(i->memory = video_new(t->faces * i->face_size))) return 1;
    if (t->faces == 6) CHECK(sceGxmTextureInitCube(&i->texture, i->memory, texture_format(t->o.format), t->width, t->height, levels > 1 ? levels : 0));
    else CHECK(sceGxmTextureInitSwizzled(&i->texture, i->memory, texture_format(t->o.format), t->width, t->height, levels));
    return 1;
}
void gpu_texture_free(d3d_texture *t)
{
    image *i = t->gpu;
    free(t->data);
    if (!i) return;
    if (in_scene && (now.target == t || now.depth == t)) end_scene();
    video_free(i->memory);
    if (i->sync) { scene_wait(scene - 1); CHECK(sceGxmSyncObjectDestroy(i->sync)); }
    free(i);
}

/* The game writes a level in rows; they go to video memory in the chip's order when it is done. */
static struct { d3d_texture *texture; uint32_t face, level; uint8_t *rows; int read_only, there; } locked[32];     /* there: the chip has the new pixels already */
int gpu_whole_levels;

uint8_t *gpu_texture_lock(d3d_texture *t, uint32_t face, uint32_t level, uint32_t flags)
{
    if (t->data) return t->data + face * t->size + t->offset[level];
    image *i = t->gpu;
    uint32_t w = d3d_level(t->width, level), pitch = d3d_row(t->o.format, w), n = 0;
    for (n = 0; n < 32; ++n) if (locked[n].texture == t && locked[n].face == face && locked[n].level == level) return locked[n].rows;
    for (n = 0; n < 32 && locked[n].texture; ++n);
    if (n == 32) void_lift_trap(0, "too many locked textures");
    uint8_t *rows = calloc(1, pitch * d3d_rows(t->o.format, d3d_level(t->height, level)));
    if (!rows) void_lift_trap(0, "no memory for a texture's rows");
    if (t->o.usage & 3) ONCE("graphics: the game reads a surface it draws into; it gets zeros\n");
    else if (i->memory && i->written[face] >> level & 1 && !(flags & 0x2000) && !gpu_whole_levels)
        reorder((uint8_t *)i->memory + face * i->face_size + level_at(t, level), rows, pitch, units(t->o.format, t->width, level),
                units(t->o.format, t->height, level), unit_bytes(t->o.format), 0);
    locked[n].texture = t; locked[n].face = face; locked[n].level = level; locked[n].rows = rows; locked[n].read_only = (flags & 0x10) != 0; locked[n].there = 0;
    return rows;
}
/* Writes a level of 32 bits a pixel from palette numbers straight into the chip's memory. `rows` is what the lock gave. The
 * pixels of eight by eight are next to each other there, and are gathered first: that memory takes long writes well only. */
int gpu_texture_from_palette(const uint8_t *rows, const uint8_t *numbers, const uint32_t *palette, uint32_t width, uint32_t height)
{
    uint32_t n = 0;
    while (n < 32 && !(locked[n].texture && locked[n].rows == rows)) ++n;
    if (n == 32 || locked[n].read_only) return 0;
    d3d_texture *t = locked[n].texture;
    image *i = t->gpu;
    const uint32_t level = locked[n].level, side = width < height ? width : height;
    if (!i->memory || t->o.usage & 3 || unit_bytes(t->o.format) != 4 || side < 8 || side & (side - 1) ||
        width != units(t->o.format, t->width, level) || height != units(t->o.format, t->height, level)) return 0;
    uint32_t bits = 0;
    while (1u << bits < side) ++bits;
    static uint8_t place[64];
    if (!place[63]) for (uint32_t k = 0; k < 64; ++k) place[k] = (uint8_t)(spread(k >> 3) | spread(k & 7) << 1);
    uint32_t *chip = (uint32_t *)(void *)((uint8_t *)i->memory + locked[n].face * i->face_size + level_at(t, level));
    for (uint32_t y = 0; y < height; y += 8) {
        const uint32_t row = spread(y & (side - 1)) | (width > height ? 0 : y >> bits << (2 * bits));
        for (uint32_t x = 0; x < width; x += 8) {
            uint32_t some[64] __attribute__((aligned(16)));
            const uint8_t *from = numbers + y * width + x, *to = place;
            for (uint32_t k = 0; k < 8; ++k, from += width, to += 8)
                for (uint32_t q = 0; q < 8; ++q) some[to[q]] = palette[from[q]];
            memcpy(chip + (row | spread(x & (side - 1)) << 1 | (width > height ? x >> bits << (2 * bits) : 0)), some, sizeof some);
        }
    }
#ifdef PHASES
    static uint32_t compared;
    if (compared < 12) {
        uint32_t *back = malloc(4 * width * height), wrong = 0;
        if (back) {
            reorder((uint8_t *)chip, (uint8_t *)back, 4 * width, width, height, 4, 0);
            for (uint32_t k = 0; k < width * height; ++k) wrong += back[k] != palette[numbers[k]];
            host_log("CHECK palette texture %ux%u level %u: %u pixels wrong\n", (unsigned)width, (unsigned)height, (unsigned)level, (unsigned)wrong);
            free(back);
            ++compared;
        }
    }
#endif
    locked[n].there = 1;
    return 1;
}
void gpu_texture_unlock(d3d_texture *t, uint32_t face, uint32_t level)
{
    image *i = t->gpu;
    for (uint32_t n = 0; n < 32; ++n) {
        if (locked[n].texture != t || locked[n].face != face || locked[n].level != level) continue;
        if (i->memory && !(t->o.usage & 3) && !locked[n].read_only) {
            if (!locked[n].there) reorder((uint8_t *)i->memory + face * i->face_size + level_at(t, level), locked[n].rows, d3d_row(t->o.format, d3d_level(t->width, level)),
                    units(t->o.format, t->width, level), units(t->o.format, t->height, level), unit_bytes(t->o.format), 1);
            i->written[face] |= (uint16_t)(1u << level);
        }
        free(locked[n].rows);
        locked[n].texture = NULL;
        return;
    }
}

/* Notes the time that something takes while the profiler runs. Reading the clock is a call of the system. */
#if defined P2_TRIAL && !defined P2_TRIAL_GAME
#define SPENT_WANTED (sampler_on || !(renderer_trial & 1))
#else
#define SPENT_WANTED sampler_on
#endif
#define TIMED(kind, call) const uint64_t began = SPENT_WANTED ? host_ticks_us() : 0; call; if (began) sampler_spent[kind] += host_ticks_us() - began

/* ---- buffers */
typedef struct { uint32_t version, scene, low, high; uint8_t *copy; } copied;      /* the last copy in the ring */
static int keeps_changing(const d3d_buffer *b) { return b->o.usage & 0x200 || b->o.pool == 2; }

int gpu_buffer_new(d3d_buffer *b)
{
    if (!context) start();
    uint32_t size = b->length ? b->length : 1;
    if (!keeps_changing(b) && (b->data = video_new(size))) { memset(b->data, 0, size); return 1; }
    b->o.usage |= 0x200;
    b->gpu = calloc(1, sizeof(copied));
    return (b->data = calloc(1, size)) != NULL;
}
void gpu_buffer_free(d3d_buffer *b)
{
    if (keeps_changing(b)) { free(b->data); free(b->gpu); }
    else video_free(b->data);
}
/* Where the chip finds these bytes of the buffer, minus `low`: the address of the buffer's start, as it were. */
static const uint8_t *buffer_for_chip(const d3d_buffer *b, uint32_t low, uint32_t high)
{
    if (!keeps_changing(b)) return b->data;
    copied *c = b->gpu;
    if (high > b->length) high = b->length;
    if (low >= high) return NULL;
    low &= ~15u;
    if (c->copy && c->version == b->version && c->scene == scene && c->low <= low && c->high >= high) return c->copy - c->low;
    uint8_t *p = ring_new(high - low);
    if (!p) return NULL;
    TIMED(SPENT_COPYING, memcpy(p, b->data + low, high - low));
    *c = (copied){b->version, scene, low, high, p};
    return p - low;
}

/* ---- shaders */
typedef struct { uint32_t hash; SceGxmShaderPatcherId id; const SceGxmProgram *program; const SceGxmProgramParameter *uniforms; uint32_t most, at, size, plain; } shader;
static shader shaders[2][512];              /* vertex, fragment */
static uint32_t shader_counts[2];

static const char *compiling;
static SceShaccCgSourceFile *open_source(const char *name, const SceShaccCgSourceLocation *from, const SceShaccCgCompileOptions *options, const char **error)
{
    static SceShaccCgSourceFile file;
    (void)from; (void)options; (void)error;
    file.fileName = name; file.text = compiling; file.size = strlen(compiling);
    return &file;
}
/* The compiler takes many megabytes, which the game's heap does not have in a level. It gets memory of its own when there
 * is some; while the game starts there is not, but then the heap has room. */
#define COMPILER_MEMORY (20u << 20)
static SceClibMspace compiler_space;
static uint8_t *compiler_memory;
static uint32_t compiler_live, compiler_most;
static void compiler_room(void)
{
    if (compiler_space) return;
    void *p = NULL;
    SceUID id = sceKernelAllocMemBlock("compiler", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, COMPILER_MEMORY, NULL);
    if (id < 0 || sceKernelGetMemBlockBase(id, &p) < 0) return;
    compiler_memory = p;
    compiler_space = sceClibMspaceCreate(p, COMPILER_MEMORY);
}
static void *compiler_malloc(unsigned int size)
{
    void *p = compiler_space ? sceClibMspaceMalloc(compiler_space, size) : NULL;
    if (!p) return malloc(size);
    compiler_live += sceClibMspaceMallocUsableSize(p);
    if (compiler_live > compiler_most) compiler_most = compiler_live;
    return p;
}
static void compiler_free(void *p)
{
    if (!p) return;
    if (!compiler_space || (uint32_t)((uint8_t *)p - compiler_memory) >= COMPILER_MEMORY) { free(p); return; }
    compiler_live -= sceClibMspaceMallocUsableSize(p);
    sceClibMspaceFree(compiler_space, p);
}

static int compiler_ready(void)
{
    static int state;                       /* 1 ready, -1 missing */
    if (state) return state > 0;
    static const char *const places[] = {"ur0:data/libshacccg.suprx", "ur0:data/external/libshacccg.suprx"};
    SceUID module = -1;
    for (int i = 0; i < 2 && module < 0; ++i) {
        module = sceKernelLoadStartModule(places[i], 0, NULL, 0, NULL, NULL);
        if (module < 0) host_log("graphics: %s: %08X\n", places[i], (unsigned)module);
    }
    state = module < 0 ? -1 : 1;
    if (module < 0) { host_log("graphics: no shader compiler; install libshacccg.suprx in ur0:data\n"); return 0; }
    compiler_room();                        /* afterwards: the module needs some of the same memory */
    sceShaccCgSetDefaultAllocator(compiler_malloc, compiler_free);
    host_log("graphics: shader compiler %s\n", sceShaccCgGetVersionString());
    return 1;
}
static SceGxmProgram *compile(const char *text, int fragment, uint32_t *size)
{
    if (!compiler_ready()) return NULL;
    SceShaccCgCompileOptions options;
    SceShaccCgCallbackList callbacks;
    MUST(sceShaccCgInitializeCompileOptions(&options));
    sceShaccCgInitializeCallbackList(&callbacks, SCE_SHACCCG_TRIVIAL);
    callbacks.openFile = open_source;
    options.mainSourceFile = "shader.cg";
    options.targetProfile = fragment ? SCE_SHACCCG_PROFILE_FP : SCE_SHACCCG_PROFILE_VP;
    options.entryFunctionName = "main";
    options.optimizationLevel = 3;
    options.useFx = 1;
    options.useFastmath = 1;
    options.warningLevel = 0;
    compiling = text;
    const SceShaccCgCompileOutput *output = sceShaccCgCompileProgram(&options, &callbacks, 0);
    if (!output) { host_log("graphics: the compiler gives nothing back\n"); return NULL; }
    for (int i = 0; i < output->diagnosticCount; ++i) {
        const SceShaccCgDiagnosticMessage *d = &output->diagnostics[i];
        if (d->level == SCE_SHACCCG_DIAGNOSTIC_LEVEL_ERROR) host_log("graphics: line %u: %s\n", d->location ? (unsigned)d->location->lineNumber : 0, d->message);
    }
    SceGxmProgram *program = NULL;
    if (output->programData && (program = malloc(output->programSize))) { memcpy(program, output->programData, output->programSize); *size = output->programSize; }
    sceShaccCgDestroyCompileOutput(output);
    return program;
}
/* The app's own shaders, found by the hash of their text. In the file: "P2SH", how many, that many entries by rising kind and
 * hash, the programs. */
typedef struct { uint32_t kind, hash, at, size; } pack_entry;
static struct { SceUID file; uint32_t count; pack_entry *entries; } pack = {-1, 0, NULL};
static void pack_open(void)
{
    uint32_t head[2] = {0, 0};
    pack.file = sceIoOpen("app0:shaders.bin", SCE_O_RDONLY, 0);
    if (pack.file < 0) { host_log("graphics: no shaders in the app\n"); return; }
    if (sceIoRead(pack.file, head, 8) != 8 || head[0] != 0x48533250u || head[1] > 100000) { host_log("graphics: the app's shaders are damaged\n"); return; }
    const uint32_t size = head[1] * (uint32_t)sizeof *pack.entries;
    pack.entries = malloc(size);
    if (!pack.entries || sceIoRead(pack.file, pack.entries, size) != (int)size) { host_log("graphics: the app's shaders are damaged\n"); return; }
    pack.count = head[1];
    host_log("graphics: %u shaders in the app\n", (unsigned)pack.count);
}
static SceGxmProgram *pack_find(uint32_t kind, uint32_t hash)
{
    uint32_t low = 0, high = pack.count;
    while (low < high) {
        const uint32_t middle = (low + high) / 2;
        const pack_entry *e = &pack.entries[middle];
        if (e->kind < kind || (e->kind == kind && e->hash < hash)) low = middle + 1; else high = middle;
    }
    if (low == pack.count) return NULL;
    const pack_entry *e = &pack.entries[low];
    if (e->kind != kind || e->hash != hash) return NULL;
    SceGxmProgram *program = malloc(e->size);
    if (program && (sceIoPread(pack.file, program, e->size, e->at) != (int)e->size || sceGxmProgramCheck(program) < 0)) { free(program); return NULL; }
    return program;
}

/* When the PC has put a list of texts here (todo.bin, tools/ready_shaders.py), all of them are compiled into made.bin instead
 * of playing. Both are rows of kind, hash, size and content. What made.bin has already is left out, so it can be interrupted.
 * After some 440 large shaders the compiler answers everything with "fatal internal error", though it has given its memory back,
 * and sceShaccCgReleaseCompiler() breaks it. So the app starts itself anew before that. Called before the game is loaded. */
#define MADE_IN_ONE_RUN 300
void gpu_make_shaders(void)
{
    SceUID todo = sceIoOpen(FOLDER "shaders/todo.bin", SCE_O_RDONLY, 0);
    if (todo < 0) return;
    static char text[SHADER_TEXT + 1000];
    uint32_t row[3], done_count = 0, made = 0, failed = 0, failed_now = 0, left_out = 0, most = 0;
    uint32_t (*done)[2] = malloc(20000 * sizeof *done);
    SceUID out = sceIoOpen(FOLDER "shaders/made.bin", SCE_O_RDWR | SCE_O_CREAT, 0666);
    if (!done || out < 0) { host_log("graphics: cannot write made.bin\n"); host_exit(1); }
    const uint32_t length = (uint32_t)sceIoLseek32(out, 0, SCE_SEEK_END);
    uint32_t at = 0;
    while (at + 12 <= length && sceIoPread(out, row, 12, at) == 12 && at + 12 + row[2] <= length && done_count < 20000) {
        done[done_count][0] = row[0]; done[done_count++][1] = row[1];
        at += 12 + row[2];
    }
    sceIoLseek32(out, (int)at, SCE_SEEK_SET);                       /* over a row that was cut off */
    const uint64_t began = host_ticks_us();
    while (sceIoRead(todo, row, 12) == 12 && row[2] < sizeof text && sceIoRead(todo, text, row[2]) == (int)row[2]) {
        text[row[2]] = 0;
        uint32_t i = 0;
        while (i < done_count && (done[i][0] != row[0] || done[i][1] != row[1])) ++i;
        if (i < done_count) { ++left_out; continue; }
        const uint64_t t = host_ticks_us();
        uint32_t size = 0;
        SceGxmProgram *program = compile(text, (int)row[0], &size);
        const uint32_t took = (uint32_t)((host_ticks_us() - t) / 1000);
        if (took > most) most = took;
        if (program && sceGxmProgramCheck(program) >= 0) {
            row[2] = size;
            if (sceIoWrite(out, row, 12) != 12 || sceIoWrite(out, program, size) != (int)size) { host_log("graphics: made.bin cannot be written\n"); host_exit(1); }
            ++made;
        } else if (!made) {                                        /* the first in this run, so it is its own fault: size 0 says so */
            row[2] = 0;
            sceIoWrite(out, row, 12);
            ++failed; ++failed_now;                                /* after one of these the compiler refuses all others too */
            host_log("MAKE %c_%08X is refused\n", row[0] ? 'f' : 'v', (unsigned)row[1]);
        } else { ++failed_now; host_log("MAKE %c_%08X failed\n", row[0] ? 'f' : 'v', (unsigned)row[1]); }
        free(program);
        if (made == MADE_IN_ONE_RUN || failed_now) {
            host_log("MAKE %u made, %u failed, %u were there, %u s, longest %u ms; %s\n", (unsigned)made, (unsigned)failed, (unsigned)left_out,
                     (unsigned)((host_ticks_us() - began) / 1000000), (unsigned)most, "goes on in a new run");
            host_log_sync();
            sceIoClose(out);
            sceIoClose(todo);
            host_log("no new run: %08X\n", (unsigned)sceAppMgrLoadExec("app0:eboot.bin", NULL, NULL));
            host_exit(1);
        }
        if ((made + failed) % 25 == 0)
            host_log("MAKE %u made, %u failed, %u were there, %u s, longest %u ms, the compiler keeps %u KB\n", (unsigned)made, (unsigned)failed, (unsigned)left_out,
                     (unsigned)((host_ticks_us() - began) / 1000000), (unsigned)most, (unsigned)(compiler_live >> 10));
    }
    sceIoClose(out);
    sceIoClose(todo);
    sceIoRemove(FOLDER "shaders/todo.bin");
    host_log("MAKE ready: %u made, %u failed, %u were there, %u s\n", (unsigned)made, (unsigned)failed, (unsigned)left_out, (unsigned)((host_ticks_us() - began) / 1000000));
    host_exit(0);
}

/* `body`: what shaders.c wrote. The compiled program's file is named after the text, so a changed text makes a new one. */
static shader *shader_from(const char *body, int fragment, uint32_t hash)
{
    if (shader_counts[fragment] == 512) { ONCE("graphics: too many shaders\n"); return NULL; }
    shader *s = &shaders[fragment][shader_counts[fragment]++];
    memset(s, 0, sizeof *s);
    s->hash = hash;
    char path[80], *text = malloc(strlen(shader_preamble) + strlen(body) + 1);
    strcpy(text, shader_preamble);
    strcat(text, body);
    const uint32_t text_hash = shader_hash(text, strlen(text));
    snprintf(path, sizeof path, FOLDER "shaders/%c_%08X.gxp", fragment ? 'f' : 'v', (unsigned)text_hash);
    uint32_t size = 0;
    SceGxmProgram *program = pack_find((uint32_t)fragment, text_hash);
    const int packed = program != NULL;
    if (!program) program = (SceGxmProgram *)host_read_file(path, &size);
    if (!packed && program && (size < 64 || sceGxmProgramCheck(program) < 0)) { free(program); program = NULL; }
    if (!packed && program) host_log("graphics: %s was on the card, not in the app\n", path + sizeof FOLDER - 1);
    if (!program) {
        uint64_t began = host_ticks_us();
        program = compile(text, fragment, &size);
        host_log("graphics: %s, %u bytes, %u ms; the compiler keeps %u KB, at most %u KB\n", path + sizeof FOLDER - 1, (unsigned)size,
                 (unsigned)((host_ticks_us() - began) / 1000), (unsigned)(compiler_live >> 10), (unsigned)(compiler_most >> 10));
        SceUID file = program ? sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666) : -1;
        if (file >= 0) { sceIoWrite(file, program, size); sceIoClose(file); }
        strcpy(path + strlen(path) - 3, program ? "txt" : "cg");            /* the text: for the next list, or to look at */
        file = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        if (file >= 0) { sceIoWrite(file, text, strlen(text)); sceIoClose(file); }
    }
    free(text);
    if (!program || CHECK(sceGxmProgramCheck(program)) < 0 || CHECK(sceGxmShaderPatcherRegisterProgram(patcher, program, &s->id)) < 0) return s;
    s->program = program;
    s->uniforms = sceGxmProgramFindParameterByName(program, fragment ? "f" : "v");
    s->most = s->uniforms ? sceGxmProgramParameterGetArraySize(s->uniforms) : 0;
    s->size = sceGxmProgramGetDefaultUniformBufferSize(program);
    s->at = s->uniforms ? 4 * sceGxmProgramParameterGetResourceIndex(s->uniforms) : 0;
    s->plain = s->uniforms && sceGxmProgramParameterGetType(s->uniforms) == SCE_GXM_PARAMETER_TYPE_F32 && s->at + 16 * s->most <= s->size;
    return s;
}
static shader *shader_find(int fragment, uint32_t hash)
{
    for (uint32_t i = 0; i < shader_counts[fragment]; ++i) if (shaders[fragment][i].hash == hash) return &shaders[fragment][i];
    return NULL;
}

/* For tables in memory only. */
static uint32_t quick_hash(const void *data, uint32_t size)
{
    uint32_t hash = 0x2545F491u, word = 0;
    for (; size >= 4; size -= 4, data = (const uint8_t *)data + 4) { memcpy(&word, data, 4); hash = (hash ^ word) * 0x9E3779B1u; hash ^= hash >> 15; }
    if (size) { word = 0; memcpy(&word, data, size); hash = (hash ^ word) * 0x9E3779B1u; hash ^= hash >> 15; }
    return hash;
}
typedef struct {
    shader *vertex;
    struct { uint8_t stream, type, offset, present; } element[VR_COUNT];
    uint16_t stride[D3D_STREAMS], wide;
} vertex_link;
typedef struct { shader *fragment, *vertex; uint32_t blend; } fragment_link;
static struct { uint32_t hash; vertex_link key; SceGxmVertexProgram *program; } vertex_links[1024];
static struct { uint32_t hash; fragment_link key; SceGxmFragmentProgram *program; } fragment_links[1024];

static SceGxmVertexProgram *link_vertex(const vertex_link *key)
{
    uint32_t hash = quick_hash(key, sizeof *key) | 1, at = hash >> 1 & 1023, tries = 0;
    for (; vertex_links[at].hash; at = (at + 1) % 1024) {
        if (vertex_links[at].hash == hash && !memcmp(&vertex_links[at].key, key, sizeof *key)) return vertex_links[at].program;
        if (++tries == 1000) return NULL;
    }
    static const struct { uint8_t format, count; } types[8] = {
        {SCE_GXM_ATTRIBUTE_FORMAT_F32, 1}, {SCE_GXM_ATTRIBUTE_FORMAT_F32, 2}, {SCE_GXM_ATTRIBUTE_FORMAT_F32, 3}, {SCE_GXM_ATTRIBUTE_FORMAT_F32, 4},
        {SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4}, {SCE_GXM_ATTRIBUTE_FORMAT_U8, 4}, {SCE_GXM_ATTRIBUTE_FORMAT_S16, 2}, {SCE_GXM_ATTRIBUTE_FORMAT_S16, 4}};
    SceGxmVertexAttribute attributes[VR_COUNT];
    SceGxmVertexStream streams[D3D_STREAMS];
    uint32_t count = 0;
    for (uint32_t i = 0; i < VR_COUNT; ++i) {
        char name[12];
        if (!key->element[i].present) continue;
        if (i == VR_POSITION) strcpy(name, "aPosition");
        else if (i == VR_NORMAL) strcpy(name, "aNormal");
        else if (i == VR_DIFFUSE || i == VR_SPECULAR) snprintf(name, sizeof name, "aColor%u", (unsigned)(i - VR_DIFFUSE));
        else snprintf(name, sizeof name, "aTex%u", (unsigned)(i - VR_TEXCOORD));
        const SceGxmProgramParameter *p = sceGxmProgramFindParameterByName(key->vertex->program, name);
        if (!p) continue;                   /* the compiler found it unused */
        attributes[count++] = (SceGxmVertexAttribute){key->element[i].stream, key->element[i].offset, types[key->element[i].type].format,
                                                      types[key->element[i].type].count, (uint16_t)sceGxmProgramParameterGetResourceIndex(p)};
    }
    uint32_t stream_count = 0;
    for (uint32_t i = 0; i < count; ++i) if (attributes[i].streamIndex >= stream_count) stream_count = attributes[i].streamIndex + 1u;
    for (uint32_t i = 0; i < stream_count; ++i) streams[i] = (SceGxmVertexStream){key->stride[i], key->wide ? SCE_GXM_INDEX_SOURCE_INDEX_32BIT : SCE_GXM_INDEX_SOURCE_INDEX_16BIT};
    SceGxmVertexProgram *program = NULL;
    CHECK(sceGxmShaderPatcherCreateVertexProgram(patcher, key->vertex->id, attributes, count, streams, stream_count, &program));
    vertex_links[at].hash = hash; vertex_links[at].key = *key; vertex_links[at].program = program;
    return program;
}

static SceGxmBlendFactor factor(uint32_t f, int opaque_target, int alpha)
{
    switch (f) {
    case 1: return SCE_GXM_BLEND_FACTOR_ZERO;
    case 3: return alpha ? SCE_GXM_BLEND_FACTOR_SRC_ALPHA : SCE_GXM_BLEND_FACTOR_SRC_COLOR;
    case 4: return alpha ? SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA : SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 5: return SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
    case 6: return SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case 7: return opaque_target ? SCE_GXM_BLEND_FACTOR_ONE : SCE_GXM_BLEND_FACTOR_DST_ALPHA;
    case 8: return opaque_target ? SCE_GXM_BLEND_FACTOR_ZERO : SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case 9: return alpha ? SCE_GXM_BLEND_FACTOR_DST_ALPHA : SCE_GXM_BLEND_FACTOR_DST_COLOR;
    case 10: return alpha ? SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_ALPHA : SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case 11: return alpha ? SCE_GXM_BLEND_FACTOR_ONE : opaque_target ? SCE_GXM_BLEND_FACTOR_ZERO : SCE_GXM_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    default: return SCE_GXM_BLEND_FACTOR_ONE;
    }
}
int gpu_w_clamp;                            /* a test, "do wclamp 1": as the chip's library has it, with a smallest w */
int gpu_no_fade;                            /* a test */
#ifdef PHASES
int gpu_tell_draws;                         /* 2: at the next picture, 1: in this one; the command `draws` */
static int told_draws;
#endif
/* Bits of `blend`: 0-3 color mask, 4 blending, 5-8 source, 9-12 destination, 13-15 operation, 16 the target has no alpha. Zero with
 * all four mask bits set means the pixel goes in as it is, which lets the chip skip what lies behind. */
static uint32_t blend_of(const d3d_state *s)
{
    const uint32_t *r = s->render;
    uint32_t opaque = s->target->o.format != F_A8R8G8B8, mask = (r[RS_COLORWRITE] & 15) | (opaque && (r[RS_COLORWRITE] & 7) == 7 ? 8 : 0);
    if (!r[RS_ALPHABLEND]) return mask;
    uint32_t from = r[RS_SRCBLEND] & 15, to = r[RS_DESTBLEND] & 15, op = r[RS_BLENDOP] & 7;
    if (from == 12) { from = 5; to = 6; }
    if (from == 13) { from = 6; to = 5; }
    if (from == 2 && to == 1 && op <= 1) return mask;
    return mask | 16 | from << 5 | to << 9 | op << 13 | opaque << 16;
}
static SceGxmFragmentProgram *link_fragment(const fragment_link *key)
{
    uint32_t hash = quick_hash(key, sizeof *key) | 1, at = hash >> 1 & 1023, tries = 0;
    for (; fragment_links[at].hash; at = (at + 1) % 1024) {
        if (fragment_links[at].hash == hash && !memcmp(&fragment_links[at].key, key, sizeof *key)) return fragment_links[at].program;
        if (++tries == 1000) return NULL;
    }
    static const SceGxmBlendFunc functions[8] = {SCE_GXM_BLEND_FUNC_ADD, SCE_GXM_BLEND_FUNC_ADD, SCE_GXM_BLEND_FUNC_SUBTRACT, SCE_GXM_BLEND_FUNC_REVERSE_SUBTRACT,
                                                 SCE_GXM_BLEND_FUNC_MIN, SCE_GXM_BLEND_FUNC_MAX, SCE_GXM_BLEND_FUNC_ADD, SCE_GXM_BLEND_FUNC_ADD};
    uint32_t b = key->blend, from = b & 16 ? b >> 5 & 15 : 2, to = b & 16 ? b >> 9 & 15 : 1;
    int opaque = b >> 16 & 1;
    SceGxmBlendInfo info;
    info.colorMask = (uint8_t)((b & 1 ? SCE_GXM_COLOR_MASK_R : 0) | (b & 2 ? SCE_GXM_COLOR_MASK_G : 0) | (b & 4 ? SCE_GXM_COLOR_MASK_B : 0) | (b & 8 ? SCE_GXM_COLOR_MASK_A : 0));
    info.colorFunc = info.alphaFunc = functions[b & 16 ? b >> 13 & 7 : 1];
    info.colorSrc = factor(from, opaque, 0); info.colorDst = factor(to, opaque, 0);
    info.alphaSrc = factor(from, opaque, 1); info.alphaDst = factor(to, opaque, 1);
    SceGxmFragmentProgram *program = NULL;
    CHECK(sceGxmShaderPatcherCreateFragmentProgram(patcher, key->fragment->id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE,
                                                   b == 15 ? NULL : &info, key->vertex->program, &program));
    fragment_links[at].hash = hash; fragment_links[at].key = *key; fragment_links[at].program = program;
    return program;
}

/* ---- start */
static uint16_t *running;                   /* 0, 1, 2 ... for draws without indices */
static shader *clear_vertex, *clear_fragment, *fit_vertex, *fit_fragment;

static void *patcher_new(void *user, SceSize size) { (void)user; return malloc(size); }
static void patcher_free(void *user, void *p) { (void)user; free(p); }

static void start(void)
{
    SceKernelFreeMemorySizeInfo left = {.size = sizeof left};
    const SceGxmInitializeParams first = {.displayQueueMaxPendingCount = SCREENS - 1, .displayQueueCallback = show, .displayQueueCallbackDataSize = sizeof(shown),
                                          .parameterBufferSize = SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE};
    MUST(sceGxmInitialize(&first));
    sceKernelGetFreeMemorySize(&left);
    const uint32_t vdm = SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE, vertices = 4u << 20, fragments = 1u << 20, code = SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE,
                   patch = 512u << 10, patch_code = 1u << 20;
    uint8_t *shared = chip_memory(RING + vertices + fragments + vdm + patch + 0x20000, SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW, SCE_GXM_MEMORY_ATTRIB_RW);
    ring = shared; shared += RING;
    SceGxmContextParams p = {.hostMem = malloc(SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE), .hostMemSize = SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE};
    p.vertexRingBufferMem = shared; p.vertexRingBufferMemSize = vertices; shared += vertices;
    p.fragmentRingBufferMem = shared; p.fragmentRingBufferMemSize = fragments; shared += fragments;
    p.vdmRingBufferMem = shared; p.vdmRingBufferMemSize = vdm; shared += vdm;
    p.fragmentUsseRingBufferMem = code_memory(code, &p.fragmentUsseRingBufferOffset, 0); p.fragmentUsseRingBufferMemSize = code;
    MUST(sceGxmCreateContext(&p, &context));

    SceGxmShaderPatcherParams q = {.hostAllocCallback = patcher_new, .hostFreeCallback = patcher_free, .bufferMem = shared, .bufferMemSize = patch};
    shared += patch;
    q.vertexUsseMem = code_memory(patch_code, &q.vertexUsseOffset, 1); q.vertexUsseMemSize = patch_code;
    q.fragmentUsseMem = code_memory(patch_code, &q.fragmentUsseOffset, 0); q.fragmentUsseMemSize = patch_code;
    MUST(sceGxmShaderPatcherCreate(&q, &patcher));

    running = (uint16_t *)(void *)shared;
    for (uint32_t i = 0; i < 0x10000; ++i) running[i] = (uint16_t)i;

    video_size = (uint32_t)left.size_cdram & ~0x3FFFFu;
    video = chip_memory(video_size, SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, SCE_GXM_MEMORY_ATTRIB_RW);
    blocks = malloc(sizeof *blocks);
    *blocks = (block){NULL, 0, video_size, 0, 0};
    finished = sceGxmGetNotificationRegion();
    *finished = 0;
    for (uint32_t i = 0; i < SCREENS; ++i) {
        screen[i] = video_new(4 * STRIDE * SCREEN_HEIGHT);
        memset(screen[i], 0, 4 * STRIDE * SCREEN_HEIGHT);
        MUST(sceGxmColorSurfaceInit(&screen_surface[i], SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                    SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, SCREEN_WIDTH, SCREEN_HEIGHT, STRIDE, screen[i]));
        MUST(sceGxmSyncObjectCreate(&screen_sync[i]));
    }
    if ((coarse = video_new(4 * STRIDE * SCREEN_HEIGHT))) {
        memset(coarse, 0, 4 * STRIDE * SCREEN_HEIGHT);
        MUST(sceGxmColorSurfaceInit(&coarse_surface, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                    SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, SCREEN_WIDTH, SCREEN_HEIGHT, STRIDE, coarse));
        MUST(sceGxmTextureInitLinear(&coarse_texture, coarse, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, SCREEN_WIDTH, SCREEN_HEIGHT, 1));
        MUST(sceGxmSyncObjectCreate(&coarse_sync));
    }
    uint32_t *pixels = video_new(8 * 8 * 4);
    memset(pixels, 0xFF, 8 * 8 * 4);
    MUST(sceGxmTextureInitSwizzled(&white, pixels, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ARGB, 8, 8, 1));
    sceIoMkdir(FOLDER "shaders", 0777);
    pack_open();
    clear_vertex = shader_from(shader_fixed[0], 0, 0);
    clear_fragment = shader_from(shader_fixed[1], 1, 0);
    fit_vertex = shader_from(shader_fixed[2], 0, 1);
    fit_fragment = shader_from(shader_fixed[3], 1, 1);
    SceKernelFreeMemorySizeInfo rest = {.size = sizeof rest};
    sceKernelGetFreeMemorySize(&rest);
    host_log("graphics: ready, %u KB of video memory; free main %d KB\n", (unsigned)(video_size >> 10), rest.size_user >> 10);
}

/* ---- scenes */
static SceGxmRenderTarget *render_target(uint32_t width, uint32_t height)
{
    static struct { uint32_t width, height; SceGxmRenderTarget *target; } known[24];
    uint32_t i = 0;
    for (; i < 24 && known[i].target; ++i) if (known[i].width == width && known[i].height == height) return known[i].target;
    if (i == 24) { ONCE("graphics: too many sizes to draw into\n"); return NULL; }
    const SceGxmRenderTargetParams p = {.width = (uint16_t)width, .height = (uint16_t)height, .scenesPerFrame = 8, .multisampleMode = SCE_GXM_MULTISAMPLE_NONE, .driverMemBlock = -1};
    if (CHECK(sceGxmCreateRenderTarget(&p, &known[i].target)) < 0) return known[i].target = NULL;
    known[i].width = width; known[i].height = height;
    return known[i].target;
}
static void end_scene(void)
{
    if (!in_scene) return;
    const SceGxmNotification done = {finished, scene};
    in_scene = 0;
    chip_given(scene, to_screen ? (int)back : -1);
    CHECK(sceGxmEndScene(context, NULL, &done));
    if (mark_count == 256) { scene_wait(ring_mark[mark_first].scene); ring_tail = ring_mark[mark_first].head; mark_first = (mark_first + 1) % 256; --mark_count; }
    ring_mark[(mark_first + mark_count) % 256].scene = scene;
    ring_mark[(mark_first + mark_count++) % 256].head = ring_head;
    ++scene;
}
/* What the chip's context has been told in this scene, so that a draw only tells what changed. */
static struct {
    int valid;
    SceGxmVertexProgram *vertex;
    SceGxmFragmentProgram *fragment;
    uint32_t vertex_version, fragment_version;      /* of the state that the uniforms were made of */
    const shader *vertex_shader, *fragment_shader;  /* and for which shaders */
    const void *stream[D3D_STREAMS];
    SceGxmTexture texture[D3D_STAGES];
    float viewport[6];
    uint32_t modes, stencil[7];
} told;
#ifdef WORLD_TEST
/* The chip counts the pixels of a draw that nothing drawn before hides. Each of its four cores has counts of its own. */
#define COUNTS_APART 4096u
static uint8_t *counts;
void gpu_count(int on, uint32_t which)
{
    if (!counts || !in_scene) return;
    if (on) {
        sceGxmSetFrontVisibilityTestIndex(context, which);
        sceGxmSetFrontVisibilityTestOp(context, SCE_GXM_VISIBILITY_TEST_OP_INCREMENT);
    }
    sceGxmSetFrontVisibilityTestEnable(context, on ? SCE_GXM_VISIBILITY_TEST_ENABLED : SCE_GXM_VISIBILITY_TEST_DISABLED);
}
uint32_t gpu_counted(uint32_t which)
{
    uint32_t sum = 0;
    if (!counts) return 1;
    for (int core = 0; core < 4; ++core) {
        volatile uint32_t *c = (volatile uint32_t *)(void *)(counts + core * COUNTS_APART) + which;
        sum += *c; *c = 0;
    }
    return sum;
}
#endif
static int begin_scene(const d3d_state *s)
{
    if (!s->target || !context) return 0;
    d3d_texture *t = s->target->texture, *z = s->depth ? s->depth->texture : NULL;
    if (z && (z->width < t->width || z->height < t->height)) z = NULL;
    if (in_scene && now.target == t && now.depth == z) return 1;
    end_scene();
    image *color = t->gpu, *depth = z ? z->gpu : NULL;
    if (!color || s->target->level || s->target->face) { ONCE("graphics: drawing into a level or face is not there yet\n"); return 0; }
    int plain = !color->memory;             /* the screen itself */
    if (plain && !(t->o.usage & D3D_SCREEN)) return 0;
    SceGxmRenderTarget *target = render_target(t->width, t->height);
    SceGxmDepthStencilSurface surface;
    if (depth && !depth->memory) depth = NULL;
    if (depth) {
        surface = depth->depth;
        sceGxmDepthStencilSurfaceSetBackgroundDepth(&surface, 1);
        sceGxmDepthStencilSurfaceSetBackgroundStencil(&surface, 0);
        sceGxmDepthStencilSurfaceSetForceLoadMode(&surface, depth->drawn == frame ? SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED : SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
        sceGxmDepthStencilSurfaceSetForceStoreMode(&surface, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED);
        depth->drawn = frame;
    }
#ifdef WORLD_TEST
    if (!counts) {
        counts = chip_memory(4 * COUNTS_APART, SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_NC_RW, SCE_GXM_MEMORY_ATTRIB_RW);
        memset(counts, 0, 4 * COUNTS_APART);
        CHECK(sceGxmSetVisibilityBuffer(context, counts, COUNTS_APART));
    }
#endif
    const uint32_t part = plain ? eighths : 8, small = part < 8;
    if (!target || CHECK(sceGxmBeginScene(context, 0, target, NULL, NULL, small ? coarse_sync : plain ? screen_sync[back] : color->sync,
                                          small ? &coarse_surface : plain ? &screen_surface[back] : &color->color,
                                          depth ? &surface : NULL)) < 0) return 0;
    in_scene = 1;
    to_screen = plain && !small;
    told.valid = 0;
    now.target = t; now.depth = z; now.width = t->width; now.height = t->height; now.plain = plain; now.part = (float)part / 8;
    color->drawn = frame;
    sceGxmSetViewportEnable(context, SCE_GXM_VIEWPORT_ENABLED);
    sceGxmSetRegionClip(context, SCE_GXM_REGION_CLIP_NONE, 0, 0, t->width * part / 8 - 1, t->height * part / 8 - 1);
    sceGxmSetTwoSidedEnable(context, SCE_GXM_TWO_SIDED_DISABLED);
    /* The library starts with a smallest w, to which the chip raises that of corners behind the eye. Large triangles of ceilings and floors that reach past
     * the eye then lost a wedge. Without it the chip cuts them rightly. */
    sceGxmSetWClampEnable(context, gpu_w_clamp ? SCE_GXM_WCLAMP_MODE_ENABLED : SCE_GXM_WCLAMP_MODE_DISABLED);
    return 1;
}

/* for the few draws of our own */
static void set_uniforms(int fragment, const shader *s, const float (*values)[4], uint32_t count)
{
    void *buffer = NULL;
    if (!s->uniforms) return;
    if (CHECK(fragment ? sceGxmReserveFragmentDefaultUniformBuffer(context, &buffer) : sceGxmReserveVertexDefaultUniformBuffer(context, &buffer)) < 0) return;
    CHECK(sceGxmSetUniformDataF(buffer, s->uniforms, 0, 4 * (count < s->most ? count : s->most), values[0]));
}

static void gpu_clear_untimed(const d3d_state *s, uint32_t count, const int32_t *rects, uint32_t flags, uint32_t color, float z, uint32_t stencil)
{
    if (!begin_scene(s) || !clear_vertex->program || !clear_fragment->program) return;
    vertex_link v = {.vertex = clear_vertex, .stride = {12}};
    v.element[VR_POSITION].type = VT_FLOAT3; v.element[VR_POSITION].present = 1;
    const fragment_link f = {clear_fragment, clear_vertex, flags & 1 ? 15 : 0};
    SceGxmVertexProgram *vertex = link_vertex(&v);
    SceGxmFragmentProgram *fragment = link_fragment(&f);
    if (!vertex || !fragment) return;
    told.valid = 0;
    const float w = (float)now.width, h = (float)now.height;
    const float value[1][4] = {{(float)(color >> 16 & 255) / 255, (float)(color >> 8 & 255) / 255, (float)(color & 255) / 255, (float)(color >> 24) / 255}};
    sceGxmSetVertexProgram(context, vertex);
    sceGxmSetFragmentProgram(context, fragment);
    sceGxmSetViewport(context, w / 2 * now.part, w / 2 * now.part, h / 2 * now.part, -h / 2 * now.part, 0, 1);
    sceGxmSetCullMode(context, SCE_GXM_CULL_NONE);
    sceGxmSetFrontDepthFunc(context, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(context, flags & 2 ? SCE_GXM_DEPTH_WRITE_ENABLED : SCE_GXM_DEPTH_WRITE_DISABLED);
    SceGxmStencilOp op = flags & 4 ? SCE_GXM_STENCIL_OP_REPLACE : SCE_GXM_STENCIL_OP_KEEP;
    sceGxmSetFrontStencilFunc(context, SCE_GXM_STENCIL_FUNC_ALWAYS, op, op, op, 0xFF, 0xFF);
    sceGxmSetFrontStencilRef(context, stencil & 255);
    const int32_t left = (int32_t)s->viewport.x, top = (int32_t)s->viewport.y, right = left + (int32_t)s->viewport.width, bottom = top + (int32_t)s->viewport.height;
    for (uint32_t n = 0; n < (count ? count : 1); ++n) {
        int32_t r[4] = {left, top, right, bottom};
        if (count) for (int i = 0; i < 4; ++i) { int32_t c = rects[4 * n + (uint32_t)i]; if (i < 2 ? c > r[i] : c < r[i]) r[i] = c; }
        if (r[0] >= r[2] || r[1] >= r[3]) continue;
        float (*corner)[3] = ring_new(4 * 12);
        if (!corner) return;
        for (int i = 0; i < 4; ++i) {
            corner[i][0] = (float)r[i & 1 ? 2 : 0] / w * 2 - 1;
            corner[i][1] = 1 - (float)r[i & 2 ? 3 : 1] / h * 2;
            corner[i][2] = z;
        }
        set_uniforms(1, clear_fragment, value, 1);
        CHECK(sceGxmSetVertexStream(context, 0, corner));
        CHECK(sceGxmDraw(context, SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, SCE_GXM_INDEX_FORMAT_U16, running, 4));
    }
}

/* The chip's description of a texture and how to look at it. */
static const SceGxmTexture *texture_for(uint32_t unit, const d3d_state *s)
{
    const uint32_t *t = s->stage[unit];
    const d3d_texture *texture = s->texture[unit];
    image *i = texture->gpu;
    if (!i || !i->memory || (!(texture->o.usage & 1) && !i->written[0])) return &white;
    const uint32_t sampling[6] = {t[TS_ADDRESSU], t[TS_ADDRESSV], t[TS_MAGFILTER], t[TS_MINFILTER], t[TS_MIPFILTER], t[TS_LODBIAS]};
    if (!memcmp(i->made.sampling, sampling, sizeof sampling) && !memcmp(&i->made.from, &i->texture, sizeof i->texture)) return &i->made.texture;
    SceGxmTexture c = i->texture;
    if (texture->faces != 6) {
        static const uint8_t modes[6] = {SCE_GXM_TEXTURE_ADDR_REPEAT, SCE_GXM_TEXTURE_ADDR_REPEAT, SCE_GXM_TEXTURE_ADDR_MIRROR, SCE_GXM_TEXTURE_ADDR_CLAMP,
                                         SCE_GXM_TEXTURE_ADDR_CLAMP, SCE_GXM_TEXTURE_ADDR_MIRROR_CLAMP};
        int any = power_of_two(texture->width) && power_of_two(texture->height);
        sceGxmTextureSetUAddrMode(&c, any && t[TS_ADDRESSU] < 6 ? modes[t[TS_ADDRESSU]] : SCE_GXM_TEXTURE_ADDR_CLAMP);
        sceGxmTextureSetVAddrMode(&c, any && t[TS_ADDRESSV] < 6 ? modes[t[TS_ADDRESSV]] : SCE_GXM_TEXTURE_ADDR_CLAMP);
    }
    sceGxmTextureSetMinFilter(&c, t[TS_MINFILTER] >= 2 ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT);
    sceGxmTextureSetMagFilter(&c, t[TS_MAGFILTER] >= 2 ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT);
    if (!(texture->o.usage & 1)) {
        float bias;
        memcpy(&bias, &t[TS_LODBIAS], 4);
        int steps = (int)(bias * 8) + 31;
        sceGxmTextureSetLodBias(&c, (unsigned)(steps < 0 ? 0 : steps > 63 ? 63 : steps));
        if (texture->levels > 1) {
            if (!t[TS_MIPFILTER] && texture->faces != 6) sceGxmTextureSetMipmapCount(&c, 1);
            sceGxmTextureSetMipFilter(&c, t[TS_MIPFILTER] == 2 ? SCE_GXM_TEXTURE_MIP_FILTER_ENABLED : SCE_GXM_TEXTURE_MIP_FILTER_DISABLED);
        }
    }
    memcpy(i->made.sampling, sampling, sizeof sampling);
    i->made.from = i->texture;
    i->made.texture = c;
    return &i->made.texture;
}

static void set_depth_and_stencil(const d3d_state *s)
{
    const uint32_t *r = s->render;
    uint32_t function = r[RS_ZENABLE] && r[RS_ZFUNC] - 1 < 8 ? r[RS_ZFUNC] - 1 : 7;
    sceGxmSetFrontDepthFunc(context, (SceGxmDepthFunc)(function << 22));
    sceGxmSetFrontDepthWriteEnable(context, r[RS_ZENABLE] && r[RS_ZWRITE] ? SCE_GXM_DEPTH_WRITE_ENABLED : SCE_GXM_DEPTH_WRITE_DISABLED);
    if (r[RS_STENCIL]) {
        static const uint8_t steps[9] = {SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_ZERO, SCE_GXM_STENCIL_OP_REPLACE, SCE_GXM_STENCIL_OP_INCR,
                                         SCE_GXM_STENCIL_OP_DECR, SCE_GXM_STENCIL_OP_INVERT, SCE_GXM_STENCIL_OP_INCR_WRAP, SCE_GXM_STENCIL_OP_DECR_WRAP};
        uint32_t test = r[RS_STENCILFUNC] - 1 < 8 ? r[RS_STENCILFUNC] - 1 : 7;
#define STEP(state) ((SceGxmStencilOp)steps[r[state] < 9 ? r[state] : 1])
        sceGxmSetFrontStencilFunc(context, (SceGxmStencilFunc)(test << 25), STEP(RS_STENCILFAIL), STEP(RS_STENCILZFAIL), STEP(RS_STENCILPASS),
                                  (uint8_t)r[RS_STENCILMASK], (uint8_t)r[RS_STENCILWRITE]);
#undef STEP
        sceGxmSetFrontStencilRef(context, r[RS_STENCILREF] & 255);
    } else sceGxmSetFrontStencilFunc(context, SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0xFF, 0xFF);
}

static uint32_t draws, triangles;
/* Times the steps of a draw, when built with DRAW_STEPS; nothing prints them now. */
#ifdef DRAW_STEPS
uint64_t draw_spent[8];
static uint64_t draw_began;
#define STEP_BEGINS() (draw_began = host_ticks_us())
#define STEP_DONE(n) do { uint64_t t_ = host_ticks_us(); draw_spent[n] += t_ - draw_began; draw_began = t_; } while (0)
#else
#define STEP_BEGINS() ((void)0)
#define STEP_DONE(n) ((void)0)
#endif

/* A mesh is left out once all of it lies behind the end of the fog, and one that comes in would stand up suddenly against the sky, which has other colors than the fog. So where
 * the fog ends its pixels dissolve in a fine pattern (shader_fragment_text). They are really left out: the game draws the sky after the level, and only where nothing stands
 * in front, so blending would show what an earlier picture left there. Walls and terrain are not left out and stay whole: their vertices are in the world's own coordinates. Leaving
 * out pixels costs time, so meshes near the eye keep the usual shader. Only with the general fog (fog_slides.c). */
#define DISSOLVES_FROM 0.4f                 /* of the way to the fog's end */
static int dissolves(const d3d_state *s)
{
    const uint32_t *r = s->render, table = r[RS_FOGTABLE] & 3;
    float start, end;
    if (world_draws()) return 0;            /* it draws far enough */
    if (!r[RS_FOG] || table == 1 || table == 2 || gpu_no_fade || !now.plain || !r[RS_ZENABLE] || (!s->world[12] && !s->world[13] && !s->world[14])) return 0;
    if (r[RS_ALPHABLEND] && !(r[RS_SRCBLEND] == 5 && r[RS_DESTBLEND] == 6) && !(r[RS_SRCBLEND] == 2 && r[RS_DESTBLEND] == 1)) return 0;
    memcpy(&start, &r[RS_FOGSTART], 4); memcpy(&end, &r[RS_FOGEND], 4);
    if (end < 1599 || end > 3201 || start < .15f * end - 2 || start > .5f * end + 2) return 0;
    const float *w = s->world, *v = s->view;
    float away = 0;
    for (int i = 0; i < 3; ++i) { const float d = w[12] * v[i] + w[13] * v[4 + i] + w[14] * v[8 + i] + v[12 + i]; away += d * d; }
    return away > DISSOLVES_FROM * DISSOLVES_FROM * end * end;
}

/* The shaders for the state now. Those for the last state are kept, and all pairs of keys seen so far. */
static struct { uint32_t version; int valid, dissolves; vertex_key vk; fragment_key fk; shader *vs, *fs; } wanted;
static void find_shaders(const d3d_state *s)
{
    static struct { uint32_t hash; vertex_key vk; fragment_key fk; shader *vs, *fs; } pairs[512];
    static uint32_t pair_count;
    static char text[SHADER_TEXT];
    const int away = dissolves(s);
    if (wanted.valid && wanted.version == s->version.shaders && wanted.dissolves == away) return;
    wanted.dissolves = away;
    wanted.version = s->version.shaders;
    wanted.valid = 1;
    shader_keys(&wanted.vk, &wanted.fk, s);
    if (away && wanted.fk.fog == 1) wanted.fk.fog = SHADER_DISSOLVES;
    uint32_t hash = (quick_hash(&wanted.vk, sizeof wanted.vk) * 31 + quick_hash(&wanted.fk, sizeof wanted.fk)) | 1, at = hash >> 1 & 511;
    for (; pairs[at].hash; at = (at + 1) & 511)
        if (pairs[at].hash == hash && !memcmp(&pairs[at].vk, &wanted.vk, sizeof wanted.vk) && !memcmp(&pairs[at].fk, &wanted.fk, sizeof wanted.fk)) {
            wanted.vs = pairs[at].vs; wanted.fs = pairs[at].fs;
            return;
        }
    uint32_t vh = shader_hash(&wanted.vk, sizeof wanted.vk), fh = shader_hash(&wanted.fk, sizeof wanted.fk);
    wanted.vs = shader_find(0, vh); wanted.fs = shader_find(1, fh);
    if (!wanted.vs) wanted.vs = shader_vertex_text(text, &wanted.vk) ? shader_from(text, 0, vh) : NULL;
    if (!wanted.fs) wanted.fs = shader_fragment_text(text, &wanted.fk) ? shader_from(text, 1, fh) : NULL;
    if (pair_count == 480) return;
    ++pair_count;
    pairs[at].hash = hash; pairs[at].vk = wanted.vk; pairs[at].fk = wanted.fk; pairs[at].vs = wanted.vs; pairs[at].fs = wanted.fs;
}

/* A shader's numbers go into the ring; they stay in force until others do. */
static void give_uniforms(int fragment, const shader *s, const float (*values)[4], uint32_t count)
{
    if (!s->uniforms) return;
    uint8_t *buffer = ring_new(s->size);
    if (!buffer) return;
    if (count > s->most) count = s->most;
    if (s->plain) memcpy(buffer + s->at, values, 16 * count);
    else CHECK(sceGxmSetUniformDataF(buffer, s->uniforms, 0, 4 * count, values[0]));
    CHECK(fragment ? sceGxmSetFragmentDefaultUniformBuffer(context, buffer) : sceGxmSetVertexDefaultUniformBuffer(context, buffer));
}

#ifdef DRAW_CHECK
/* Everything that is kept from the draw before is made anew and compared. */
static void kept_right(int which, int same)
{
    static const char *const names[] = {"shader keys", "vertex layout", "vertex program", "vertex uniforms", "pixel uniforms", "textures"};
    static uint32_t checked[6], wrong[6];
    wrong[which] += !same;
    if (!(++checked[which] & 0x7FFFu) || (!same && wrong[which] < 5))
        host_log("CHECK %s: %u checked, %u wrong\n", names[which], (unsigned)checked[which], (unsigned)wrong[which]);
}
#endif

static void gpu_draw_untimed(const d3d_state *s, const d3d_draw *d)
{
    static float uniforms[SHADER_UNIFORMS][4];
    if (!d->count) return;
    if (d->primitive < 4) { ONCE("graphics: points and lines are not there yet\n"); return; }
    STEP_BEGINS();
    if (!begin_scene(s)) return;
    STEP_DONE(0);
    find_shaders(s);
    shader *vs = wanted.vs, *fs = wanted.fs;
    if (!vs || !fs || !vs->program || !fs->program) return;
    const vertex_key *vk = &wanted.vk;
    const fragment_key *fk = &wanted.fk;
    STEP_DONE(1);

    /* how the vertices lie */
    static vertex_link vl;
    static SceGxmVertexProgram *vertex;
    static uint32_t layout_version, streams_used;
    if (vl.vertex != vs || layout_version != s->version.layout) {
        memset(&vl, 0, sizeof vl);
        vl.vertex = vs;
        layout_version = s->version.layout;
        streams_used = 0;
        for (uint32_t i = 0; i < VR_COUNT; ++i) {
            const d3d_element *e = &s->layout.element[i];
            if (!e->present || e->type > VT_SHORT4) continue;
            vl.element[i].stream = e->stream; vl.element[i].type = e->type; vl.element[i].offset = e->offset; vl.element[i].present = 1;
            streams_used |= 1u << e->stream;
        }
        vertex = NULL;
    }
    const uint32_t wide = d->index && d->index_size == 4;
    if (vl.wide != wide) { vl.wide = (uint16_t)wide; vertex = NULL; }

    /* vertices */
    const uint32_t corners = d->primitive == 4 ? 3 * d->count : d->count + 2;
    const uint8_t *streams[D3D_STREAMS] = {0};
    const uint32_t base = d->vertices ? 0 : d->index ? s->base_vertex : d->first, low = d->index ? d->low : 0, used = d->index ? d->used : corners;
    for (uint32_t i = 0; i < D3D_STREAMS; ++i) {
        if (!(streams_used >> i & 1)) continue;
        const uint32_t stride = d->vertices ? d->stride : s->stream[i].stride;
        if (vl.stride[i] != (uint16_t)stride) { vl.stride[i] = (uint16_t)stride; vertex = NULL; }
        if (d->vertices) {
            uint8_t *p = ring_new((low + used) * stride);
            if (!p) return;
            memcpy(p, d->vertices, (low + used) * stride);
            streams[i] = p;
        } else {
            const d3d_buffer *b = s->stream[i].buffer;
            const uint8_t *p = b ? buffer_for_chip(b, (base + low) * stride, (base + low + used) * stride) : NULL;
            if (!p) return;
            streams[i] = p + base * stride;
        }
    }
    /* indices */
    const void *indices = running;
    if (d->index) {
        uint32_t from = d->first * d->index_size, size = corners * d->index_size;
        if (d->vertices || !s->indices) {               /* not in a buffer: sorted for this picture (world_test.c) */
            void *p = ring_new(size);
            if (!p) return;
            memcpy(p, (const uint8_t *)d->index + from, size);
            indices = p;
        } else {
            const uint8_t *p = buffer_for_chip(s->indices, from, from + size);
            if (!p) return;
            indices = p + from;
        }
    } else if (corners > 0x10000) { ONCE("graphics: %u vertices without indices\n", (unsigned)corners); return; }
    STEP_DONE(2);

    /* programs */
    static fragment_link fl;
    static SceGxmFragmentProgram *fragment;
#ifdef PHASES
    if (gpu_tell_draws == 1) {
        const uint32_t *r = s->render;
        float end; memcpy(&end, &r[RS_FOGEND], 4);
        host_log("DRAW %d: fog %d end %.0f color %06X, blend %u %u %u, z %u writes %u, mask %u, near %.2f far %.2f, stages %u ops %u %u, texture %ux%u, %u triangles, world %.0f %.0f %.0f\n", told_draws++, fk->fog, (double)end, (unsigned)r[RS_FOGCOLOR] & 0xFFFFFF,
                 (unsigned)r[RS_ALPHABLEND], (unsigned)r[RS_SRCBLEND], (unsigned)r[RS_DESTBLEND], (unsigned)r[RS_ZENABLE], (unsigned)r[RS_ZWRITE], (unsigned)r[RS_COLORWRITE], (double)s->viewport.near, (double)s->viewport.far,
                 fk->stages, fk->stage[0].color, fk->stage[1].color, s->texture[0] ? (unsigned)s->texture[0]->width : 0, s->texture[0] ? (unsigned)s->texture[0]->height : 0, (unsigned)d->count, (double)s->world[12], (double)s->world[13], (double)s->world[14]);
    }
#endif
    const uint32_t blend = blend_of(s);
    if (!vertex) vertex = link_vertex(&vl);
    if (!fragment || fl.fragment != fs || fl.vertex != vs || fl.blend != blend) { fl = (fragment_link){fs, vs, blend}; fragment = link_fragment(&fl); }
    if (!vertex || !fragment) return;
    const int all = !told.valid;
    told.valid = 1;
    if (all || told.vertex != vertex) sceGxmSetVertexProgram(context, told.vertex = vertex);
    if (all || told.fragment != fragment) sceGxmSetFragmentProgram(context, told.fragment = fragment);
    STEP_DONE(3);

    /* uniforms */
    if (all || told.vertex_shader != vs || told.vertex_version != s->version.vertex) {
        told.vertex_shader = vs; told.vertex_version = s->version.vertex;
        give_uniforms(0, vs, (const float (*)[4])uniforms, (uint32_t)shader_vertex_uniforms(uniforms, vk, s));
    }
#ifdef DRAW_CHECK
    {
        static vertex_key cvk; static fragment_key cfk; static float again[SHADER_UNIFORMS][4]; static vertex_link cvl;
        shader_keys(&cvk, &cfk, s);
        if (wanted.dissolves && cfk.fog == 1) cfk.fog = SHADER_DISSOLVES;
        kept_right(0, !memcmp(&cvk, vk, sizeof cvk) && !memcmp(&cfk, fk, sizeof cfk));
        memset(&cvl, 0, sizeof cvl);
        cvl.vertex = vs; cvl.wide = d->index && d->index_size == 4;
        for (uint32_t i = 0; i < VR_COUNT; ++i) {
            const d3d_element *e = &s->layout.element[i];
            if (!e->present || e->type > VT_SHORT4) continue;
            cvl.element[i].stream = e->stream; cvl.element[i].type = e->type; cvl.element[i].offset = e->offset; cvl.element[i].present = 1;
            cvl.stride[e->stream] = (uint16_t)(d->vertices ? d->stride : s->stream[e->stream].stride);
        }
        kept_right(1, !memcmp(&cvl, &vl, sizeof cvl));
        kept_right(2, link_vertex(&cvl) == vertex);
        memset(again, 0, sizeof again);
        uint32_t n = (uint32_t)shader_vertex_uniforms(again, vk, s);
        kept_right(3, !memcmp(again, uniforms, 16 * n));
    }
#endif
    if (all || told.fragment_shader != fs || told.fragment_version != s->version.fragment) {
        float two[2][4];
        told.fragment_shader = fs; told.fragment_version = s->version.fragment;
        give_uniforms(1, fs, (const float (*)[4])two, (uint32_t)shader_fragment_uniforms(two, fk, s));
    }
    STEP_DONE(4);

    for (uint32_t i = 0; i < D3D_STREAMS; ++i)
        if (streams[i] && (all || told.stream[i] != streams[i])) CHECK(sceGxmSetVertexStream(context, i, told.stream[i] = streams[i]));
    if (all) memset(told.texture, 0, sizeof told.texture);
    for (uint32_t i = 0; i < fk->stages; ++i) {
        if (!fk->stage[i].texture) continue;
        const SceGxmTexture *t = texture_for(i, s);
        if (memcmp(t, &told.texture[i], sizeof *t)) { told.texture[i] = *t; CHECK(sceGxmSetFragmentTexture(context, i, t)); }
    }
    STEP_DONE(5);

    /* Direct3D's pixels have their centers at whole numbers. The depth bias moves things towards the eye. */
    const float w = (float)s->viewport.width / 2, h = (float)s->viewport.height / 2;
    const float part = now.part, viewport[6] = {((float)s->viewport.x + w) * part + .5f, w * part, ((float)s->viewport.y + h) * part + .5f, -h * part, s->viewport.near - (float)s->render[RS_ZBIAS] * 1e-5f,
                               s->viewport.far - s->viewport.near};
    if (all || memcmp(viewport, told.viewport, sizeof viewport)) {
        memcpy(told.viewport, viewport, sizeof viewport);
        sceGxmSetViewport(context, viewport[0], viewport[1], viewport[2], viewport[3], viewport[4], viewport[5]);
    }
    const uint32_t *r = s->render;
    const uint32_t modes = (r[RS_CULL] & 255) | (r[RS_ZENABLE] != 0) << 8 | (r[RS_ZWRITE] != 0) << 9 | (r[RS_STENCIL] != 0) << 10 | (r[RS_ZFUNC] & 255) << 16;
    if (all || modes != told.modes || (r[RS_STENCIL] && memcmp(told.stencil, r + RS_STENCILFAIL, sizeof told.stencil))) {
        told.modes = modes;
        memcpy(told.stencil, r + RS_STENCILFAIL, sizeof told.stencil);
        sceGxmSetCullMode(context, r[RS_CULL] == 2 ? SCE_GXM_CULL_CW : r[RS_CULL] == 3 ? SCE_GXM_CULL_CCW : SCE_GXM_CULL_NONE);
        set_depth_and_stencil(s);
    }
    STEP_DONE(6);
    static const SceGxmPrimitiveType primitives[3] = {SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, SCE_GXM_PRIMITIVE_TRIANGLE_FAN};
    CHECK(sceGxmDraw(context, primitives[(d->primitive - 4) % 3], wide ? SCE_GXM_INDEX_FORMAT_U32 : SCE_GXM_INDEX_FORMAT_U16, indices, corners));
    STEP_DONE(7);
    ++draws;
    triangles += d->count;
}

int gpu_picture_wanted;                     /* the next frame is saved; 2: as shots/now.bmp */
/* The frame just drawn, as shots/NUMBER.bmp: to see on a PC what the console shows. */
static void save_picture(const uint8_t *pixels)
{
    char path[64];
    uint8_t head[54] = {'B', 'M'};
    const uint32_t size = 4 * SCREEN_WIDTH * SCREEN_HEIGHT, fields[][2] = {{2, 54 + size}, {10, 54}, {14, 40}, {18, SCREEN_WIDTH}, {22, (uint32_t)-SCREEN_HEIGHT},
                                                                          {26, 1 | 32 << 16}, {34, size}};
    for (uint32_t i = 0; i < sizeof fields / sizeof *fields; ++i) memcpy(head + fields[i][0], &fields[i][1], 4);
    uint8_t *out = malloc(size);
    if (!out) return;
    memcpy(out, pixels, size);
    for (uint32_t i = 0; i < size; i += 4) { uint8_t red = out[i]; out[i] = out[i + 2]; out[i + 2] = red; }
    sceIoMkdir(FOLDER "shots", 0777);
    if (gpu_picture_wanted == 2) strcpy(path, FOLDER "shots/now.bmp");
    else snprintf(path, sizeof path, FOLDER "shots/%05u.bmp", (unsigned)frame);
    SceUID file = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (file >= 0) { sceIoWrite(file, head, sizeof head); sceIoWrite(file, out, size); sceIoClose(file); }
    free(out);
}

#ifdef PHASES
/* "do burst 1": the next BURST frames, each second pixel each way, are kept in memory and then written to shots/burst.bin, to see what flickers: tools that save one
 * picture stop the game for so long that two in a row are far apart. */
enum { BURST = 24, ACROSS = SCREEN_WIDTH / 2, DOWN = SCREEN_HEIGHT / 2 };
int gpu_burst;
static void burst(const uint32_t *pixels)
{
    static uint32_t *kept, count, times[BURST];
    if (!kept) { count = 0; if (!(kept = malloc(4 * BURST * ACROSS * DOWN))) { gpu_burst = 0; host_log("BURST no memory\n"); return; } }
    static uint32_t line[SCREEN_WIDTH];
    uint32_t *to = kept + count * ACROSS * DOWN;
    times[count] = (uint32_t)host_ticks_us();
    for (uint32_t y = 0; y < DOWN; ++y) { memcpy(line, pixels + 2 * y * STRIDE, sizeof line); for (uint32_t x = 0; x < ACROSS; ++x) *to++ = line[2 * x]; }
    if (++count < BURST) return;
    sceIoMkdir(FOLDER "shots", 0777);
    SceUID file = sceIoOpen(FOLDER "shots/burst.bin", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (file >= 0) { sceIoWrite(file, times, sizeof times); sceIoWrite(file, kept, 4 * BURST * ACROSS * DOWN); sceIoClose(file); }
    free(kept); kept = NULL; gpu_burst = 0;
    host_log("BURST written\n");
}
/* "do compare" (survey.c): three pictures, each second pixel each way. */
static uint32_t *held[3];
static int hold_next = -1;
void gpu_keep(int which);
uint32_t gpu_kept_differ(uint32_t box[4]);
void gpu_kept_write(uint32_t number);
void gpu_keep(int which) { hold_next = which; }
static void hold(const uint32_t *pixels)
{
    static uint32_t line[SCREEN_WIDTH];
    uint32_t *to = held[hold_next] ? held[hold_next] : (held[hold_next] = malloc(4 * ACROSS * DOWN));
    hold_next = -1;
    if (!to) { host_log("COMPARE no memory\n"); return; }
    for (uint32_t y = 0; y < DOWN; ++y) { memcpy(line, pixels + 2 * y * STRIDE, sizeof line); for (uint32_t x = 0; x < ACROSS; ++x) *to++ = line[2 * x]; }
}
static uint32_t apart(uint32_t a, uint32_t b)
{
    uint32_t most = 0;
    for (int i = 0; i < 24; i += 8) { const int d = (int)(a >> i & 255) - (int)(b >> i & 255); const uint32_t n = (uint32_t)(d < 0 ? -d : d); if (n > most) most = n; }
    return most;
}
/* Pixels in which 1 differs from 0 and from 2, and those two do not differ. */
uint32_t gpu_kept_differ(uint32_t box[4])
{
    uint32_t n = 0;
    box[0] = ACROSS; box[1] = DOWN; box[2] = box[3] = 0;
    if (!held[0] || !held[1] || !held[2]) return 0;
    for (uint32_t i = 0; i < ACROSS * DOWN; ++i) {
        if (apart(held[1][i], held[0][i]) <= 32 || apart(held[1][i], held[2][i]) <= 32 || apart(held[0][i], held[2][i]) > 12) continue;
        const uint32_t x = i % ACROSS, y = i / ACROSS;
        ++n;
        if (x < box[0]) box[0] = x;
        if (y < box[1]) box[1] = y;
        if (x > box[2]) box[2] = x;
        if (y > box[3]) box[3] = y;
    }
    return n;
}
void gpu_kept_write(uint32_t number)
{
    char name[100];
    snprintf(name, sizeof name, FOLDER "shots/compare_%04u.bin", (unsigned)number);
    sceIoMkdir(FOLDER "shots", 0777);
    SceUID file = sceIoOpen(name, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (file < 0) return;
    sceIoWrite(file, held[1], 4 * ACROSS * DOWN); sceIoWrite(file, held[0], 4 * ACROSS * DOWN); sceIoClose(file);
}
#endif

/* The game's menu is 1024 x 768 whatever the screen is: such a picture goes to the screen scaled, with its own proportions. */
static int show_stretched(const SceGxmTexture *from, float wide, float high, float part)
{
    SceGxmRenderTarget *target = render_target(SCREEN_WIDTH, SCREEN_HEIGHT);
    vertex_link v = {.vertex = fit_vertex, .stride = {20}};
    v.element[VR_POSITION].type = VT_FLOAT3; v.element[VR_POSITION].present = 1;
    v.element[VR_TEXCOORD].type = VT_FLOAT2; v.element[VR_TEXCOORD].offset = 12; v.element[VR_TEXCOORD].present = 1;
    const fragment_link f = {fit_fragment, fit_vertex, 15};
    if (!target || !fit_vertex->program || !fit_fragment->program) return 0;
    SceGxmVertexProgram *vertex = link_vertex(&v);
    SceGxmFragmentProgram *fragment = link_fragment(&f);
    float (*corner)[5] = ring_new(8 * 20);
    if (!vertex || !fragment || !corner) return 0;
    if (CHECK(sceGxmBeginScene(context, 0, target, NULL, NULL, screen_sync[back], &screen_surface[back], NULL)) < 0) return 0;
    in_scene = to_screen = 1;
    told.valid = 0;
    now.target = now.depth = NULL;
    /* First a black picture over everything, then the game's. */
    float across = wide * SCREEN_HEIGHT / (high * SCREEN_WIDTH), down = 1;
    if (across > 1) { down = 1 / across; across = 1; }
    for (int i = 0; i < 8; ++i) {
        float x = i & 1 ? 1 : -1, y = i & 2 ? -1 : 1;
        corner[i][0] = i < 4 ? x : x * across; corner[i][1] = i < 4 ? y : y * down; corner[i][2] = .5f;
        corner[i][3] = x > 0 ? part : 0; corner[i][4] = y < 0 ? part : 0;
        if (part < 1) {                     /* what lies beside the part is of another frame: stay off its last row and column */
            corner[i][3] += (x > 0 ? -.5f : .5f) / wide; corner[i][4] += (y < 0 ? -.5f : .5f) / high;
        }
    }
    SceGxmTexture c = *from;
    sceGxmTextureSetUAddrMode(&c, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetVAddrMode(&c, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetMinFilter(&c, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetMagFilter(&c, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmSetViewportEnable(context, SCE_GXM_VIEWPORT_ENABLED);
    sceGxmSetViewport(context, SCREEN_WIDTH / 2.f, SCREEN_WIDTH / 2.f, SCREEN_HEIGHT / 2.f, -SCREEN_HEIGHT / 2.f, 0, 1);
    sceGxmSetRegionClip(context, SCE_GXM_REGION_CLIP_NONE, 0, 0, SCREEN_WIDTH - 1, SCREEN_HEIGHT - 1);
    sceGxmSetTwoSidedEnable(context, SCE_GXM_TWO_SIDED_DISABLED);
    sceGxmSetCullMode(context, SCE_GXM_CULL_NONE);
    sceGxmSetFrontDepthFunc(context, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(context, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetFrontStencilFunc(context, SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0xFF, 0xFF);
    sceGxmSetVertexProgram(context, vertex);
    sceGxmSetFragmentProgram(context, fragment);
    CHECK(sceGxmSetFragmentTexture(context, 0, &c));
    for (int i = 0; i < 2; ++i) {
        const float shade[1][4] = {{(float)i, (float)i, (float)i, 1}};
        set_uniforms(1, fit_fragment, shade, 1);
        CHECK(sceGxmSetVertexStream(context, 0, corner + 4 * i));
        CHECK(sceGxmDraw(context, SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, SCE_GXM_INDEX_FORMAT_U16, running, 4));
    }
    end_scene();
    return 1;
}

static int show_scaled(const d3d_texture *t) { return show_stretched(&((const image *)t->gpu)->texture, (float)t->width, (float)t->height, 1); }

static void gpu_present_untimed(const d3d_surface *surface)
{
    const image *i = surface->texture->gpu;
    int whole = i && !i->memory && i->drawn == frame;
    static uint32_t scaled;
    if (!context) return;
    end_scene();
    if (i && i->memory && i->drawn == frame && show_scaled(surface->texture)) {
        whole = 1;
        if (++scaled == 30 || scaled == 300) gpu_picture_wanted = 1;
    }
    if (frame <= 5 || frame == 60 || frame % 600 == 0)
        host_log("graphics: frame %u, %u draws, %u triangles, %u + %u shaders, video memory %u of %u KB\n", (unsigned)frame, (unsigned)draws, (unsigned)triangles,
                 (unsigned)shader_counts[0], (unsigned)shader_counts[1], (unsigned)(video_used >> 10), (unsigned)(video_size >> 10));
    if (whole && eighths < 8 && !(i && i->memory) && !show_stretched(&coarse_texture, SCREEN_WIDTH, SCREEN_HEIGHT, (float)eighths / 8)) whole = 0;
    if (splash_is_up() && !draws) whole = 0;        /* an empty picture: the splash stays */
    extern int d3d8_unfinished;
    if (d3d8_unfinished && whole) { whole = 0; host_log("graphics: frame %u is not shown, %u draws put things on the card\n", (unsigned)frame, (unsigned)draws); }
    if (whole) {
        const shown data = {screen[back]};
        if (gpu_picture_wanted || frame == 60 || frame == 600) { scene_wait(scene - 1); save_picture(screen[back]); gpu_picture_wanted = 0; }
#ifdef PHASES
        if (gpu_tell_draws) { --gpu_tell_draws; told_draws = 0; }
        if (hold_next >= 0) hold(screen[(back + 1) % SCREENS]);
        if (gpu_burst) burst(screen[(back + 1) % SCREENS]);      /* the oldest one, long finished: waiting for the chip here would hide what comes from its being late */
#endif
        CHECK(sceGxmPadHeartbeat(&screen_surface[back], screen_sync[back]));
        const uint64_t began = host_ticks_us();
        CHECK(sceGxmDisplayQueueAddEntry(screen_sync[front], screen_sync[back], &data));
        blocked += host_ticks_us() - began;
        front = back;
        back = (back + 1) % SCREENS;
        if (splash_is_up()) { sceGxmDisplayQueueFinish(); splash_end(); }
    }
    draws = triangles = 0;
    ++frame;
    choose_size();
}

/* The same with the time they take. */
void gpu_draw(const d3d_state *s, const d3d_draw *d) { TIMED(SPENT_DRAWS, gpu_draw_untimed(s, d)); }
void gpu_clear(const d3d_state *s, uint32_t count, const int32_t *rects, uint32_t flags, uint32_t color, float z, uint32_t stencil)
{
    TIMED(SPENT_CLEARS, gpu_clear_untimed(s, count, rects, flags, color, z, stencil));
}
void gpu_present(const d3d_surface *surface) { TIMED(SPENT_SHOWING, gpu_present_untimed(surface)); }
