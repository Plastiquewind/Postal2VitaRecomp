/* Which data would the game and its renderer both touch, if the renderer (D3DDrv) worked on another core and lagged behind?
 * Built and run by tools/touch_record.py, on the PC only.
 *
 * Clang calls the functions here for every load and store of the translated code and the host's. For each word of memory the
 * last read and write inside one of the renderer's methods is kept. When the game touches the word afterwards, the order matters:
 *   late-read    the renderer read it, then the game wrote it: a renderer that lags would read the new value
 *   late-write   the renderer wrote it, then the game wrote it
 *   answer       the renderer wrote it, then the game read it: the game would have to wait
 * What the game does before a method is called is harmless: the call comes after it. A drawing begins a new page: by then the
 * renderer has caught up.
 *
 * With TOUCH_SCENE (touch_record.py --scene) the whole drawing of the camera's view takes the place of the renderer: what would clash if it still ran, on another
 * core, while the game does its next update? TOUCH_THING lines then say in which object of the level the words lie, by class and place in the object.
 *
 * Not seen: copies of whole structures that clang writes without memcpy, and answers in eax. */
#include "shim.h"
#include "d3d8.h"
#include "objects.h"
#include "far_ticks.h"
#include <stdio.h>

#define SITE __builtin_return_address(0)
#ifdef TOUCH_SCENE
#define METHODS(X) X(0, 9845DC30)
#else
#define METHODS(X) \
    X(0, 98B82F00) X(1, 98B82730) X(2, 98B84B50) X(3, 98B85390) X(4, 98B81A00) X(5, 98B82BF0) X(6, 98B822F0) X(7, 98B83130) \
    X(8, 98B83040) X(9, 98B81F40) X(10, 98B83A90) X(11, 98B84A60) X(12, 98B831F0) X(13, 98B83800) X(14, 98B84EE0) X(15, 98B83EB0) \
    X(16, 98B84D60) X(17, 98B84B40) X(18, 98B85490) X(19, 98B85060) X(20, 98B83560) X(21, 98B838C0) X(22, 98B83390) X(23, 98B81B40) \
    X(24, 98B820E0) X(25, 98B82050) X(26, 98B7E8F0) X(27, 98B80A90) X(28, 98B7EC50) X(29, 98B7F1C0) X(30, 98B80CC0)
#endif
#define ALL 31

typedef struct { uint32_t page, method; const void *reader, *writer; } word;
static word *pages[1u << 20];
static uint32_t drawing = 1, on, recorded;
static int method = -1, in_drawing;
static uint32_t entry_esp;
static uint32_t calls[ALL];

typedef struct { uint32_t kind, method, in_drawing, where; const void *game, *renderer; uint32_t count, drawings, last, example; } clash;
static clash clashes[1u << 14];
static uint32_t clash_count, lost;

#ifdef TOUCH_SCENE
/* The objects of the level by address, noted when a drawing begins, and what clashes in them. */
#define THINGS 16384u
static struct { uint32_t at, size, class; } things[THINGS];
static uint32_t thing_count, level_seen;
typedef struct { uint32_t kind, class, place, count, drawings, last; const void *game, *renderer; } thing_clash;
static thing_clash thing_clashes[1u << 15];
static uint32_t thing_kinds, things_lost;
static int by_address(const void *a, const void *b) { const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b; return x < y ? -1 : x > y; }
static void note_things(void)
{
    thing_count = 0;
    if (!level_seen) return;
    const uint32_t actors = MEM32(level_seen + 0x2C), count = MEM32(level_seen + 0x30);
    for (uint32_t i = 0; i < count && thing_count < THINGS; ++i) {
        const uint32_t actor = MEM32(actors + 4 * i);
        if (!actor) continue;
        things[thing_count].at = actor; things[thing_count].class = CLASS(actor); things[thing_count++].size = OBJECT_SIZE(CLASS(actor));
    }
    qsort(things, thing_count, sizeof *things, by_address);
}
static void thing_note(uint32_t kind, uint32_t address, const void *game, const void *renderer)
{
    uint32_t low = 0, high = thing_count;
    while (low < high) { const uint32_t middle = (low + high) / 2; if (things[middle].at <= address) low = middle + 1; else high = middle; }
    const int in = low && address - things[low - 1].at < things[low - 1].size;
    const uint32_t class = in ? things[low - 1].class : 0, place = in ? address - things[low - 1].at : 0;
    uint32_t at = (class * 31 + place * 7 + kind + ADDRESS(game) * 3 + (in ? 0 : ADDRESS(renderer))) * 0x9E3779B1u >> 17;
    for (;; at = (at + 1) & 0x7FFF) {
        thing_clash *c = &thing_clashes[at];
        if (!c->count) {
            if (thing_kinds > 0x7000) { ++things_lost; return; }
            ++thing_kinds;
            *c = (thing_clash){kind, class, place, 0, 0, 0, game, renderer};
        }
        if (c->kind != kind || c->class != class || c->place != place || c->game != game || (!in && c->renderer != renderer)) continue;
        ++c->count;
        if (c->last != drawing) { c->last = drawing; ++c->drawings; }
        return;
    }
}
static void report_things(void)
{
    host_log("TOUCH things %u, kinds %u, lost %u\n", (unsigned)thing_count, (unsigned)thing_kinds, (unsigned)things_lost);
    for (uint32_t i = 0; i < 1u << 15; ++i) {
        const thing_clash *c = &thing_clashes[i];
        if (!c->count) continue;
        char name[64] = "-";
        if (c->class) object_name(name, c->class);
        host_log("TOUCH_THING %u %s %X %08X %08X %u %u\n", (unsigned)c->kind, name, (unsigned)c->place, (unsigned)ADDRESS(c->game), (unsigned)ADDRESS(c->renderer), (unsigned)c->count, (unsigned)c->drawings);
    }
}
#endif

static word *word_at(uint32_t address, int make)
{
    word **page = &pages[address >> 12];
    if (!*page) {
        if (!make) return NULL;
        on = 0;                                 /* calloc's own memset comes through here too */
        *page = calloc(1024, sizeof(word));
        on = 1;
    }
    return *page + (address >> 2 & 1023);
}
enum { HEAP, STACK };
static void note(uint32_t kind, const word *w, const void *game, const void *renderer, uint32_t address)
{
    const uint32_t where = address >= g_esp - 64 && address - g_esp < 0x20000 ? STACK : HEAP;
#ifdef TOUCH_SCENE
    if (where == HEAP) thing_note(kind, address, game, renderer);
#endif
    uint32_t at = (ADDRESS(game) * 31 + ADDRESS(renderer) * 7 + kind + w->method * 101 + where) * 0x9E3779B1u >> 18;
    for (;; at = (at + 1) & 0x3FFF) {
        clash *c = &clashes[at];
        if (!c->count) {
            if (clash_count > 0x3800) { ++lost; return; }
            ++clash_count;
            *c = (clash){kind, w->method, (uint32_t)in_drawing, where, game, renderer, 0, 0, 0, address};
        }
        if (c->kind != kind || c->method != w->method || c->in_drawing != (uint32_t)in_drawing || c->where != where || c->game != game || c->renderer != renderer) continue;
        ++c->count;
        if (c->last != drawing) { c->last = drawing; ++c->drawings; }
        return;
    }
}
#ifdef TOUCH_SCENE
#define GAME_STACK 0x800000u                /* to both sides of where a drawing began */
static uint32_t game_stack;
#endif
static inline int ours(uint32_t address, const void *frame)
{
    return address - (uint32_t)(uintptr_t)frame < 0x100000 || address - ADDRESS(&recomp_machine) < 0x1000;      /* C's stack, the registers */
}
static void touch(uint32_t address, uint32_t size, int write, const void *site)
{
    if (ours(address, __builtin_frame_address(0))) return;
#ifdef TOUCH_SCENE
    /* Another thread is left out. No variable of the thread for this: making one allocates memory, which comes through here again. */
    if (ADDRESS(__builtin_frame_address(0)) - game_stack >= 2 * GAME_STACK) return;
#endif
    for (uint32_t a = address & ~3u; a < address + size; a += 4) {
        if (method >= 0) {
            if (a < entry_esp && entry_esp - a < 0x40000) continue;     /* its own part of the stack */
            word *w = word_at(a, 1);
            if (w->page != drawing) { w->page = drawing; w->reader = w->writer = NULL; }
            w->method = (uint32_t)method;
            if (write) w->writer = site; else w->reader = site;
        } else {
            word *w = word_at(a, 0);
            if (!w || w->page != drawing) continue;
            if (!write) { if (w->writer) note(2, w, site, w->writer, a); continue; }
            if (w->reader) note(0, w, site, w->reader, a);
            if (w->writer) note(1, w, site, w->writer, a);
            w->reader = w->writer = NULL;
        }
    }
}
void touch_range(const void *p, uint32_t size, int write);
void touch_range(const void *p, uint32_t size, int write) { if (on) touch(ADDRESS(p), size, write, SITE); }

#define HOOK(n) \
    void __sanitizer_cov_load##n(void *p); void __sanitizer_cov_load##n(void *p) { if (on) touch(ADDRESS(p), n, 0, SITE); } \
    void __sanitizer_cov_store##n(void *p); void __sanitizer_cov_store##n(void *p) { if (on) touch(ADDRESS(p), n, 1, SITE); }
HOOK(1) HOOK(2) HOOK(4) HOOK(8) HOOK(16)

void *__real_memcpy(void *, const void *, size_t); void *__wrap_memcpy(void *, const void *, size_t);
void *__real_memmove(void *, const void *, size_t); void *__wrap_memmove(void *, const void *, size_t);
void *__real_memset(void *, int, size_t); void *__wrap_memset(void *, int, size_t);
void *__wrap_memcpy(void *to, const void *from, size_t n)
{
    if (on) { touch(ADDRESS(from), n, 0, SITE); touch(ADDRESS(to), n, 1, SITE); }
    return __real_memcpy(to, from, n);
}
void *__wrap_memmove(void *to, const void *from, size_t n)
{
    if (on) { touch(ADDRESS(from), n, 0, SITE); touch(ADDRESS(to), n, 1, SITE); }
    return __real_memmove(to, from, n);
}
void *__wrap_memset(void *to, int v, size_t n) { if (on) touch(ADDRESS(to), n, 1, SITE); return __real_memset(to, v, n); }

/* Every function begins with a call of this: those the renderer runs are listed once. */
static const void *functions[8192];
static uint32_t function_count;
void __sanitizer_cov_trace_pc_guard_init(uint32_t *from, uint32_t *to);
void __sanitizer_cov_trace_pc_guard_init(uint32_t *from, uint32_t *to) { for (; from < to; ++from) *from = 1; }
void __sanitizer_cov_trace_pc_guard(uint32_t *guard);
void __sanitizer_cov_trace_pc_guard(uint32_t *guard)
{
    if (!on || method < 0 || *guard != 1 || function_count == 8192) return;
    *guard = 2;
    functions[function_count++] = SITE;
}

/* A draw reads its vertices and indices. Nothing is drawn, which saves time. */
void __wrap_gpu_draw(const d3d_state *s, const d3d_draw *d);
void __wrap_gpu_draw(const d3d_state *s, const d3d_draw *d)
{
    if (!on) return;
    const uint32_t corners = d->primitive == 4 ? 3 * d->count : d->count + 2, low = d->index ? d->low : 0, used = d->index ? d->used : corners;
    if (d->index) touch(ADDRESS(d->index) + d->first * d->index_size, corners * d->index_size, 0, SITE);
    if (d->vertices) { touch(ADDRESS(d->vertices) + low * d->stride, used * d->stride, 0, SITE); return; }
    const uint32_t base = d->index ? s->base_vertex : d->first;
    for (uint32_t i = 0; i < D3D_STREAMS; ++i) {
        const d3d_buffer *b = s->stream[i].buffer;
        if (b && s->stream[i].stride) touch(ADDRESS(b->data) + (base + low) * s->stream[i].stride, used * s->stream[i].stride, 0, SITE);
    }
}

static void run(int which, recomp_func_t original)
{
    if (!on || method >= 0) { original(); return; }
    ++calls[which];
    method = which;
    entry_esp = g_esp;
    original();
    method = -1;
}
#ifdef TOUCH_SCENE
void __real_sub_9845DC30(void);
void __wrap_sub_9845DC30(void);
void __wrap_sub_9845DC30(void) { run(0, __real_sub_9845DC30); }
#else
#define DEFINE(i, name) void sub_##name(void); static void method_##i(void) { run(i, sub_##name); }
METHODS(DEFINE)
#endif

void sub_983E3DE0(void);
static void report(void)
{
    static const char *const kinds[] = {"late-read", "late-write", "answer"};
    const uint32_t was = on;
    on = 0;
    host_log("TOUCH drawings %u, kinds of clashes %u, lost %u\n", (unsigned)recorded, (unsigned)clash_count, (unsigned)lost);
#define NAMED(i, name) if (calls[i]) host_log("TOUCH_CALLS %d %s %u\n", i, #name, (unsigned)calls[i]);
    METHODS(NAMED)
    for (uint32_t i = 0; i < function_count; ++i) host_log("TOUCH_RUNS %08X\n", (unsigned)ADDRESS(functions[i]));
    for (uint32_t i = 0; i < 1u << 14; ++i) {
        const clash *c = &clashes[i];
        if (c->count) host_log("TOUCH_CLASH %s %u %s %s %08X %08X %u %u %08X\n", kinds[c->kind], (unsigned)c->method, c->in_drawing ? "drawing" : "update", c->where == STACK ? "stack" : "heap",
                               (unsigned)ADDRESS(c->game), (unsigned)ADDRESS(c->renderer), (unsigned)c->count, (unsigned)c->drawings, (unsigned)c->example);
    }
#ifdef TOUCH_SCENE
    report_things();
#endif
    on = was;
}
static uint32_t wanted;
static void draw(void)
{
    if (wanted && !on) on = 1;
    if (on) {
        if (recorded == wanted || recorded == wanted / 2) report();     /* a run may not get to the end */
        if (recorded++ == wanted) wanted = on = 0;
    }
    ++drawing;
#ifdef TOUCH_SCENE
    game_stack = ADDRESS(__builtin_frame_address(0)) - GAME_STACK;
    { const uint32_t was = on, eax = g_eax, ecx = g_ecx, edx = g_edx; on = 0; uint32_t level = 0; if (far_ticks_player(&level) && level) level_seen = level; note_things(); g_eax = eax; g_ecx = ecx; g_edx = edx; on = was; }
#endif
    in_drawing = 1;
    sub_983E3DE0();
    in_drawing = 0;
}
void touch_start(uint32_t drawings);
void touch_start(uint32_t drawings) { wanted = drawings; }
void touch_install(void);
void touch_install(void)
{
    static int done;
    if (done++) return;
#ifndef TOUCH_SCENE
#define INSTALL(i, name) host_replace(0x##name##u, method_##i);
    METHODS(INSTALL)
#endif
    host_replace(0x9822317Fu, draw);
}
