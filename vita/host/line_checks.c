/* Line checks: what lies between two points. ULevel::MultiLineCheck (984003C0 in Engine) and the walk through a model's tree
 * without extent (984F25A0) by hand, with the same sums in the same order.
 *
 * The original first prepares room for 256 answers (12 KB), and asks a function for each of the 256 zones whether terrain
 * lies there (18 KB of memory), in every check. Here an answer is prepared when it is needed, and the zones past the
 * model's own number are passed over: those have no actor and stand for the level's settings, which are looked at once.
 *
 * Below them the check of a square of terrain and the search for actors near a place, which waste time in a like manner.
 *
 * The linker leads the calls here (--wrap). With LINE_CHECK_CHECK defined, each call also does the original and compares. */
#include "shim.h"
#include "near_actors.h"
#include <math.h>
#include <string.h>

void __real_sub_984003C0(void);
void __wrap_sub_984003C0(void);
void __real_sub_984F25A0(void);
void __real_sub_984DD110(void);
void __wrap_sub_984DD110(void);
void __real_sub_983A7C60(void);
void __wrap_sub_983A7C60(void);
void __wrap_sub_984F25A0(void);

/* Functions of the engine and slots of its imports */
#define TERRAIN_LINE_CHECK 0x9822302Bu      /* ATerrainInfo::LineCheck(result, end, start, extent, 0) */
#define POINT_REGION 0x98226E51u            /* UModel::PointRegion(result, level info, place) */
#define COMPARE 0x98226901u                 /* for the sort: by time */
#define SORT 0x9886B8C4u                    /* appQsort */
#define PUSH_BYTES 0x9886B388u
#define NOT_SOLID_HIT 0x9885DD80u           /* set once a walk ends in the solid part */

/* The level */
#define FLAGS 0x1Cu
#define ACTORS 0x2Cu                        /* list; the first is the level's settings */
#define MODEL 0x8Cu
#define HASH 0xF4u
#define SHOWS_LINES 0x10114u                /* two switches for drawing the checked lines */
#define SHOWS_BOXES 0x10118u
/* The model */
#define NODES 0x58u
#define ZONE_COUNT 0x118u
#define ZONES 0x11Cu
#define ZONE_SIZE 72u
/* A zone's actor */
#define ZONE_FLAGS 0x280u
#define HAS_TERRAIN 4u
#define TERRAINS 0x284u                     /* list, number */

#define MOST 256u
typedef struct { uint32_t next, actor; float place[3], normal[3]; uint32_t primitive; float time; uint32_t item, material; } answer;
_Static_assert(sizeof(answer) == 48, "FCheckResult");

typedef struct { float x, y, z; } point;

static inline float length(float x, float y, float z) { return sqrtf((x * x + y * y) + z * z); }

typedef struct { point end, start, extent, first_end; float scale; } line;

/* The line ends a little behind what it met. */
static void shorten(line *l, answer *a, float margin)
{
    a->time = a->time * l->scale;
    const float d = length(a->place[0] - l->start.x, a->place[1] - l->start.y, a->place[2] - l->start.z);
    l->scale = (d + margin) * a->time / (d + 9.99999974737875163555e-05f);
    if (l->scale >= 1.0f) l->scale = 1.0f;
    l->end.x = (l->first_end.x - l->start.x) * l->scale + l->start.x;
    l->end.y = (l->first_end.y - l->start.y) * l->scale + l->start.y;
    l->end.z = (l->first_end.z - l->start.z) * l->scale + l->start.z;
}

/* The original only clears the material. Terrain sets neither primitive nor item, and a model no item for a line
 * with extent. What then stood there was left over from other calls; here they are 0 and "none", as in the game's own FCheckResult(time). */
static inline void prepare(answer *a)
{
    memset(a, 0, sizeof *a);
    a->item = 0xFFFFFFFFu;
}

static uint32_t terrains(uint32_t level, line *l, answer *found, uint32_t n, uint32_t *ready)
{
    const uint32_t model = MEM32(level + MODEL), info = MEM32(MEM32(level + ACTORS));
    /* When the settings themselves have terrain, each zone without an actor counts. */
    const uint32_t count = MEM8(info + ZONE_FLAGS) & HAS_TERRAIN ? MOST : MEM32(model + ZONE_COUNT);
    for (uint32_t i = 0; i < count && i < MOST; ++i) {
        uint32_t zone = MEM32(model + ZONES + i * ZONE_SIZE);
        if (!zone) zone = info;
        if (!(MEM8(zone + ZONE_FLAGS) & HAS_TERRAIN)) continue;
        for (int32_t j = 0; j < (int32_t)MEM32(zone + TERRAINS + 4); ++j) {
            answer *a = found + n;
            if (n == *ready) { prepare(a); ++*ready; }
            uint32_t to_check[11] = {ADDRESS(a)};
            memcpy(to_check + 1, &l->end, 12);
            memcpy(to_check + 4, &l->start, 12);
            memcpy(to_check + 7, &l->extent, 12);
            g_ecx = MEM32(MEM32(zone + TERRAINS) + 4 * (uint32_t)j);
            if (!guest_call(TERRAIN_LINE_CHECK, 11, to_check, 1)) continue;
            uint32_t region[3], where[5] = {ADDRESS(region), info};
            memcpy(where + 2, a->place, 12);
            g_ecx = model;
            guest_call(POINT_REGION, 5, where, 1);
            if (region[0] != zone) continue;
            a->actor = MEM32(MEM32(zone + TERRAINS) + 4 * (uint32_t)j);
            shorten(l, a, 20.0f);
            ++n;
        }
    }
    return n;
}

/* (memory, end, start, extent, level info, flags, source); the level in ecx */
static uint32_t check(uint32_t level, const uint32_t *arguments)
{
    answer found[MOST];                     /* not prepared: see `ready` */
    uint32_t n = 0, ready = 0;
    const uint32_t memory = arguments[0], info = arguments[10], flags = arguments[11];
    line l = {.scale = 1.0f};
    memcpy(&l.end, arguments + 1, 36);
    l.first_end = l.end;

    if ((flags & 4) && !(flags & 0x100)) n = terrains(level, &l, found, n, &ready);
    if ((flags & 4) && info && !(n && (flags & 0x200))) {
        const uint32_t model = MEM32(MEM32(info + 0x84) + MODEL);
        answer *a = found + n;
        if (n == ready) { prepare(a); ++ready; }
        uint32_t to_check[13] = {ADDRESS(a), 0};
        memcpy(to_check + 2, &l.end, 36);
        to_check[11] = 0;
        to_check[12] = flags;
        g_ecx = model;
        if (!guest_call(MEM32(MEM32(model) + 0x6C), 13, to_check, 1)) {
            a->actor = info;
            shorten(&l, a, 5.0f);
            ++n;
        }
    }
    const uint32_t hash = MEM32(level + HASH);
    if ((flags & 0x9B) && hash && !(n && (flags & 0x200))) {
        uint32_t to_check[13] = {memory};
        memcpy(to_check + 1, &l.end, 36);
        to_check[10] = flags;
        to_check[11] = 0;
        to_check[12] = arguments[12];
        g_ecx = hash;
        for (uint32_t a = guest_call(MEM32(MEM32(hash) + 0x10), 13, to_check, 1); a && n < MOST; a = MEM32(a)) {
            MEMF(a + 0x24) = MEMF(a + 0x24) * l.scale;
            memcpy(found + n++, GPTR(a), sizeof(answer));
        }
    }
    if (!n) return 0;
    if (n > 1) {
        const uint32_t sort[4] = {ADDRESS(found), n, sizeof(answer), COMPARE};
        guest_call(MEM32(SORT), 4, sort, 0);
    }
    const uint32_t piece[2] = {n * (uint32_t)sizeof(answer), 8};
    g_ecx = memory;
    const uint32_t to = guest_call(MEM32(PUSH_BYTES), 2, piece, 1);
    for (uint32_t i = 0; i < n; ++i) found[i].next = i + 1 < n ? to + (i + 1) * (uint32_t)sizeof(answer) : 0;
    memcpy(GPTR(to), found, n * sizeof(answer));
    return to;
}

#ifdef LINE_CHECK_CHECK
static uint32_t compared[4], wrong[4];
static void verdict(int which, int same)
{
    static const char *const names[] = {"MULTI", "TREE", "SQUARE", "NEAR"};
    if (!same && ++wrong[which] <= 5) host_log("LINE %s differs\n", names[which]);
    if (!(++compared[which] % (which == 3 ? 200 : which ? 20000 : 2000))) host_log("LINE CHECK %s: %u compared, %u wrong\n", names[which], (unsigned)compared[which], (unsigned)wrong[which]);
}
#endif

void __wrap_sub_984003C0(void)
{
    const uint32_t level = g_ecx, esp = g_esp + 4 + 0x34;
    uint32_t arguments[13];
    if (MEM32(level + SHOWS_LINES) || MEM32(level + SHOWS_BOXES)) { __real_sub_984003C0(); return; }
    if (MEM32(level + FLAGS) & 2) { g_eax = 0; g_esp = esp; return; }
    memcpy(arguments, GPTR(g_esp + 4), sizeof arguments);
#ifdef LINE_CHECK_CHECK
    /* The answers of the first go are put aside, as a chain of copies. */
    static answer mine[MOST];
    static int inside;
    if (inside) { __real_sub_984003C0(); return; }
    inside = 1;
    uint32_t n = 0;
    g_esp -= 0x100;
    for (uint32_t a = check(level, arguments); a; a = MEM32(a)) memcpy(mine + n++, GPTR(a), sizeof *mine);
    g_esp += 0x100;
    g_ecx = level;
    memset(GPTR(g_esp - 0x3400), 0xAA, 0x3400);
    __real_sub_984003C0();
    inside = 0;
    uint32_t k = 0, a = g_eax;
    int same = 1;
    for (uint32_t b = a, i = 0; b && i < n; b = MEM32(b), ++i)
        {
            /* what the original never set shows the mark */
            if (mine[i].item == 0xFFFFFFFFu && MEM32(b + 0x28) == 0xAAAAAAAAu) mine[i].item = 0xAAAAAAAAu;
            if (!mine[i].primitive && MEM32(b + 0x20) == 0xAAAAAAAAu) mine[i].primitive = 0xAAAAAAAAu;
        }
    for (; a && k < n; a = MEM32(a), ++k) same &= !memcmp(&mine[k].actor, GPTR(a + 4), sizeof *mine - 4);
    if (!(same && !a && k == n) && wrong[0] < 5) {
        host_log("LINE MULTI flags %X, %u answers, at %u\n", (unsigned)arguments[11], (unsigned)n, (unsigned)k);
        for (uint32_t i = 0, b = g_eax; b && i < n; b = MEM32(b), ++i)
            for (int w = 1; w < 12; ++w) if (((uint32_t *)(mine + i))[w] != MEM32(b + 4 * w)) host_log("  %u word %d: %08X, not %08X\n", (unsigned)i, w, (unsigned)((uint32_t *)(mine + i))[w], (unsigned)MEM32(b + 4 * w));
    }
    verdict(0, same && !a && k == n && g_esp == esp);
#else
    g_eax = check(level, arguments);
    g_esp = esp;
#endif
}

/* ------------------------------------------------------------ what is at a place */
/* ULevel::MultiPointCheck (984010B0): (memory, place, extent, more flags, level info, actors too, only the world, one answer is enough). It too asked for all 256 zones, some
 * 0.4 ms a check on the Vita, and somebody who looks for a way to run makes fifty or more at once. */
#define TERRAIN_POINT_CHECK 0x9822B7B2u     /* ATerrainInfo::PointCheck(result, place, extent, 0) */
#define DRAWS_POINTS 0x1011Cu               /* level: a switch for drawing the checked boxes */
void __real_sub_984010B0(void);
void __wrap_sub_984010B0(void);
int fights_as_before;                       /* the trial in phases.c */

static uint32_t kept_answer(uint32_t memory, answer *a, uint32_t next, uint32_t actor)
{
    a->next = next; a->actor = actor;
    g_ecx = memory;
    const uint32_t to = guest_call(MEM32(PUSH_BYTES), 2, (uint32_t[]){sizeof *a, 8}, 1);
    memcpy(GPTR(to), a, sizeof *a);
    return to;
}
static uint32_t check_place(uint32_t level, const uint32_t *arguments)
{
    const uint32_t memory = arguments[0], info = arguments[8], single = arguments[11];
    uint32_t list = 0;
    answer a;
    if (info) {
        const uint32_t model = MEM32(MEM32(info + 0x84) + MODEL);
        uint32_t to_check[9] = {ADDRESS(&a), 0};
        prepare(&a);
        a.time = 1.0f;
        memcpy(to_check + 2, arguments + 1, 24);
        to_check[8] = 0;
        g_ecx = model;
        if (!guest_call(MEM32(MEM32(model) + 0x68), 9, to_check, 1)) {
            list = kept_answer(memory, &a, 0, info);
            if (single) return list;
        }
    }
    const uint32_t model = MEM32(level + MODEL), settings = MEM32(MEM32(level + ACTORS));
    const uint32_t count = MEM8(settings + ZONE_FLAGS) & HAS_TERRAIN ? MOST : MEM32(model + ZONE_COUNT);
    for (uint32_t i = 0; i < count && i < MOST; ++i) {
        uint32_t zone = MEM32(model + ZONES + i * ZONE_SIZE);
        if (!zone) zone = settings;
        if (!(MEM8(zone + ZONE_FLAGS) & HAS_TERRAIN)) continue;
        for (int32_t j = 0; j < (int32_t)MEM32(zone + TERRAINS + 4); ++j) {
            const uint32_t terrain = MEM32(MEM32(zone + TERRAINS) + 4 * (uint32_t)j);
            uint32_t to_check[8] = {ADDRESS(&a)}, region[3], where[5] = {ADDRESS(region), settings};
            prepare(&a);
            a.time = 1.0f;
            memcpy(to_check + 1, arguments + 1, 24);
            to_check[7] = 0;
            g_ecx = terrain;
            if (!guest_call(TERRAIN_POINT_CHECK, 8, to_check, 1)) continue;
            memcpy(where + 2, a.place, 12);
            g_ecx = model;
            guest_call(POINT_REGION, 5, where, 1);
            if (region[0] != zone) continue;
            list = kept_answer(memory, &a, list, terrain);
            if (single) return list;
        }
    }
    const uint32_t hash = MEM32(level + HASH);
    if (arguments[9] && hash) {
        uint32_t to_check[10] = {memory};
        memcpy(to_check + 1, arguments + 1, 24);
        to_check[7] = arguments[10] ? 0x86 : 0x9F;
        to_check[8] = arguments[7];
        to_check[9] = single;
        g_ecx = hash;
        list = guest_call(MEM32(MEM32(hash) + 0x14), 10, to_check, 1);
    }
    return list;
}
void __wrap_sub_984010B0(void)
{
    const uint32_t level = g_ecx, esp = g_esp + 4 + 0x30;
    uint32_t arguments[12];
    if (fights_as_before || MEM32(level + DRAWS_POINTS)) { __real_sub_984010B0(); return; }
    memcpy(arguments, GPTR(g_esp + 4), sizeof arguments);
#ifdef LINE_CHECK_CHECK
    static uint32_t runs, bad, hits;
    static answer mine[64];
    uint32_t n = 0, k = 0;
    for (uint32_t a = check_place(level, arguments); a && n < 64; a = MEM32(a)) memcpy(mine + n++, GPTR(a), sizeof *mine);
    g_ecx = level;
    __real_sub_984010B0();
    uint32_t b = g_eax;
    for (; b && k < n && !memcmp(&mine[k].actor, GPTR(b + 4), sizeof *mine - 4); b = MEM32(b)) ++k;
    hits += n;
    if ((b || k != n) && n < 64 && ++bad < 10) {
        host_log("LINE POINT: %u answers, differs at %u\n", (unsigned)n, (unsigned)k);
        if (b && k < n) for (int w = 1; w < 12; ++w) if (((uint32_t *)(mine + k))[w] != MEM32(b + 4 * w)) host_log("  word %d: %08X, not %08X\n", w, (unsigned)((uint32_t *)(mine + k))[w], (unsigned)MEM32(b + 4 * w));
    }
    if (++runs % 50 == 0) host_log("LINE CHECK POINT: %u compared, %u answers, %u wrong\n", (unsigned)runs, (unsigned)hits, (unsigned)bad);
#else
    g_eax = check_place(level, arguments);
    g_esp = esp;
#endif
    (void)esp;
}

/* ------------------------------------------------------------ a model's tree */
typedef struct { float plane[4]; uint32_t before[10]; int32_t child[2]; uint32_t between[11]; uint8_t zones[2], corners, flags; uint32_t after[8]; } node;
_Static_assert(sizeof(node) == 0x90 && __builtin_offsetof(node, child) == 0x38 && __builtin_offsetof(node, corners) == 0x6E, "FBspNode");

typedef struct { uint32_t result, model, flags; const node *nodes; const float *turn; float origin[3]; } walk;

/* FPlane::TransformPlaneByOrtho: sums in double, as on the x87 stack */
static inline float turned(const float *row, const float *v) { return (float)((double)v[0] * row[0] + (double)v[1] * row[1] + (double)v[2] * row[2]); }

static inline float from_plane(const float *p, const point *a) { return (a->y * p[1] + a->x * p[0]) + a->z * p[2] - p[3]; }

static uint32_t follow(const walk *w, int32_t parent, int32_t at, point end, point start, uint32_t outside)
{
    const uint32_t not_solid = (w->flags & 0xEFu) | 0x21u, not_solid_across = (w->flags | 0x21u) & 0xFFu;
    while (at != -1) {
        const node *n = w->nodes + at;
        float changed[4];
        const float *plane = n->plane;
        if (w->turn) {
            for (int i = 0; i < 3; ++i) changed[i] = turned(w->turn + 3 + 3 * i, n->plane);
            changed[3] = n->plane[3] - ((w->origin[0] * changed[0] + w->origin[1] * changed[1]) + w->origin[2] * changed[2]);
            plane = changed;
        }
        const float a = from_plane(plane, &start), b = from_plane(plane, &end);
        if (a > -0.0010000000474974513f && b > -0.0010000000474974513f) {
            outside |= n->corners && !(n->flags & not_solid);
            at = n->child[1];
        } else if (0.0010000000474974513f > a && 0.0010000000474974513f > b) {
            outside &= !(n->corners && !(n->flags & not_solid));
            at = n->child[0];
        } else {
            const float t = a / (b - a);
            const point middle = {(start.x - end.x) * t + start.x, (start.y - end.y) * t + start.y, (start.z - end.z) * t + start.z};
            const int front = a > 0.0f, solid = n->corners && !(n->flags & not_solid_across);
            const uint32_t in_front = outside || solid, behind = outside && !solid;
            if (!follow(w, parent, n->child[front], middle, start, front ? in_front : behind)) return 0;
            outside = front ? behind : in_front;
            parent = at;
            at = n->child[!front];
            start = middle;
        }
    }
    if (outside) { MEM32(NOT_SOLID_HIT) = 1; return outside; }
    if (!MEM32(NOT_SOLID_HIT) && (w->flags & 0x10)) return 1;
    memcpy(GPTR(w->result + 8), &start, 12);
    memcpy(GPTR(w->result + 0x14), w->nodes[parent].plane, 12);
    MEM32(w->result + 0x20) = w->model;
    MEM32(w->result + 0x28) = (uint32_t)parent;
    return 0;
}

/* (result, model, coordinates or 0, parent, node, end, start, whether outside, flags), the caller pops */
void __wrap_sub_984F25A0(void)
{
    walk w = {.result = ARG(0), .model = ARG(1), .flags = ARG(12)};
    point end, start;
    memcpy(&end, GPTR(g_esp + 24), 12);
    memcpy(&start, GPTR(g_esp + 36), 12);
    w.nodes = (const node *)GPTR(MEM32(w.model + NODES));
    if (ARG(2)) {
        w.turn = (const float *)GPTR(ARG(2));
        for (int i = 0; i < 3; ++i) w.origin[i] = turned(w.turn + 3 + 3 * i, w.turn);
    }
#ifdef LINE_CHECK_CHECK
    answer before, mine;
    const uint32_t solid = MEM32(NOT_SOLID_HIT);
    memcpy(&before, GPTR(w.result), sizeof before);
    const uint32_t r = follow(&w, (int32_t)ARG(3), (int32_t)ARG(4), end, start, ARG(11)), solid_mine = MEM32(NOT_SOLID_HIT);
    memcpy(&mine, GPTR(w.result), sizeof mine);
    memcpy(GPTR(w.result), &before, sizeof before);
    MEM32(NOT_SOLID_HIT) = solid;
    const uint32_t result = w.result;
    __real_sub_984F25A0();
    verdict(1, r == g_eax && !memcmp(&mine, GPTR(result), sizeof mine) && MEM32(NOT_SOLID_HIT) == solid_mine);
#else
    g_eax = follow(&w, (int32_t)ARG(3), (int32_t)ARG(4), end, start, ARG(11));
    g_esp += 4;
#endif
}

/* ------------------------------------------------------------ is a lamp in sight */
/* ULevel::SingleLineCheck(result, source, end, start, flags, extent) as drawing asks it: for each figure and each lamp near it (98476FF0), whether the
 * level lies between them, 180 to 620 times a frame in a fight. Only the level's own walls count there (flags 304), and they never change, so the answer to
 * the same two points is kept. For others the tree is walked at once; only when something is in the way the original has to tell where. */
#define SINGLE_FLAGS 0x304u
#define OUTSIDE_ALL 0x108u                  /* of a model: whether the space without walls is open */
typedef struct { point end, start; uint32_t model, loads, clear; answer a; } sight;
#define SIGHTS 4096u
static sight sights[SIGHTS];

void __real_sub_984026B0(void);
void __wrap_sub_984026B0(void);

/* The glow around a lamp (9845AFB0) asks in every frame whether the eye sees the lamp, through all that lies between: 14 to 27 lamps in a shop, 114 us each. The
 * glow comes and goes softly anyway, so an answer holds for 0.1 to 0.15 s, or until the eye has moved by 1.5 m. Only yes or no is wanted. */
#define GLOW_FLAGS 0x2286u
int glows_as_before;                        /* the trial in phases.c */
#ifndef LINE_CHECK_CHECK
static void glow(void)
{
    static struct { uint32_t lamp, loads, answer; uint64_t until; float eye[3]; } glows[256];
    const uint32_t lamp = ARG(2), at = (lamp * 0x9E3779B1u) >> 24;
    const float *const eye = (const float *)GPTR(ARG(3));
    const uint64_t now = host_ticks_us();
    float d = 0;
    for (int k = 0; k < 3; ++k) d += (eye[k] - glows[at].eye[k]) * (eye[k] - glows[at].eye[k]);
    if (glows[at].lamp == lamp && glows[at].loads == host_level_loads && now < glows[at].until && d < 120.0f * 120.0f) {
        g_eax = glows[at].answer;
        g_esp += 4 + 0x20;
        return;
    }
    glows[at].lamp = lamp; glows[at].loads = host_level_loads; glows[at].until = now + 100000u + (at & 3) * 16000u;
    memcpy(glows[at].eye, eye, sizeof glows[at].eye);
    __real_sub_984026B0();
    glows[at].answer = g_eax;
}
#endif

void __wrap_sub_984026B0(void)
{
#ifndef LINE_CHECK_CHECK
    if (ARG(4) == GLOW_FLAGS && !glows_as_before) { glow(); return; }
#endif
    const uint32_t level = g_ecx, result = ARG(0), esp = g_esp + 4 + 0x20;
    const uint32_t info = MEM32(MEM32(level + ACTORS));
    if ((ARG(4) & ~0x400u) != SINGLE_FLAGS || (MEM32(level + FLAGS) & 2) || !info || MEMF(g_esp + 24) != 0.0f || MEMF(g_esp + 28) != 0.0f || MEMF(g_esp + 32) != 0.0f ||
        MEM32(level + SHOWS_LINES) || MEM32(level + SHOWS_BOXES)) { __real_sub_984026B0(); return; }
    uint32_t owner = ARG(1);
    while (owner && owner != info) owner = MEM32(owner + 0x74);
    const uint32_t model = MEM32(MEM32(info + 0x84) + MODEL);
    if (owner || !MEM32(model + NODES + 4)) { __real_sub_984026B0(); return; }
    point end, start;
    memcpy(&end, GPTR(ARG(2)), 12);
    memcpy(&start, GPTR(ARG(3)), 12);
    uint32_t words[6], at = 0;
    memcpy(words, &end, 12); memcpy(words + 3, &start, 12);
    for (int i = 0; i < 6; ++i) at = (at ^ words[i]) * 0x9E3779B1u, at ^= at >> 15;
    sight *s = &sights[at & (SIGHTS - 1)];
    const int known = !memcmp(&s->end, &end, 12) && !memcmp(&s->start, &start, 12) && s->model == model && s->loads == host_level_loads;
    int clear = known && s->clear;
    if (!known) {
        answer scratch;
        const walk w = {.result = ADDRESS(&scratch), .model = model, .flags = 0, .nodes = (const node *)GPTR(MEM32(model + NODES))};
        const uint32_t before = MEM32(NOT_SOLID_HIT);
        MEM32(NOT_SOLID_HIT) = 0;
        clear = follow(&w, 0, 0, end, start, MEM32(model + OUTSIDE_ALL)) != 0;
        MEM32(NOT_SOLID_HIT) = before;
    }
#ifdef LINE_CHECK_CHECK
    static uint32_t looked, off, remembered;
    const int full = known;
    answer mine = s->a;
    __real_sub_984026B0();
    int same = !(clear || full) || (g_eax != 0) == clear;     /* a hit that was not known is left to the original: hits on the sky do not count */
    if (same && full && !clear) same = !memcmp(&mine.actor, GPTR(result + 4), sizeof mine - 4);
    remembered += (uint32_t)known;
    if (!same && ++off <= 5) host_log("LINE SIGHT differs\n");
    if (!(++looked % 5000)) host_log("LINE CHECK SIGHT: %u compared, %u wrong, %u of them remembered\n", (unsigned)looked, (unsigned)off, (unsigned)remembered);
#else
    if (clear) {
        MEMF(result + 0x24) = 1.0f;
        MEM32(result + 4) = 0;
        g_eax = 1;
        g_esp = esp;
    } else if (known) {
        memcpy(GPTR(result), &s->a, sizeof s->a);
        g_eax = 0;
        g_esp = esp;
        return;
    } else __real_sub_984026B0();
#endif
    if (known) return;
    s->end = end; s->start = start; s->model = model; s->loads = host_level_loads; s->clear = g_eax != 0;
    if (!s->clear) memcpy(&s->a, GPTR(result), sizeof s->a);
}

/* ------------------------------------------------------------ terrain */
/* ATerrainInfo::LineCheckWithQuad(x, y, result, end, start, extent, flag) looks for the line in the two triangles of a
 * square, some 900 instructions, and a long line passes over dozens of squares. A line without extent that stays above or
 * below all four corners cannot meet them. The original takes hits from a little before the start of the line; the
 * margin covers that and what rounding may do. */
#define CORNERS 0x11A8u                     /* list of places in the world */
#define CORNERS_X 0x11B4u                   /* number of corners in a row */
void __wrap_sub_984DD110(void)
{
    const float *end = (const float *)GPTR(g_esp + 16), *start = end + 3, *extent = end + 6;
    if (extent[0] == 0.0f && extent[1] == 0.0f && extent[2] == 0.0f) {
        const uint32_t row = MEM32(g_ecx + CORNERS_X), at = MEM32(g_ecx + CORNERS) + 12 * (ARG(0) + ARG(1) * row) + 8;
        const float a = MEMF(at), b = MEMF(at + 12), c = MEMF(at + 12 * row), d = MEMF(at + 12 * row + 12);
        const float low = fminf(fminf(a, b), fminf(c, d)), high = fmaxf(fmaxf(a, b), fmaxf(c, d));
        const float margin = 8.0f + 0.02f * fabsf(end[2] - start[2]);
        if ((start[2] > high + margin && end[2] > high + margin) || (start[2] < low - margin && end[2] < low - margin)) {
#ifdef LINE_CHECK_CHECK
            __real_sub_984DD110();
            verdict(2, g_eax == 0);
#else
            g_eax = 0;
            g_esp += 4 + 0x34;
#endif
            return;
        }
    }
    __real_sub_984DD110();
}

/* ------------------------------------------------------------ who is near */
/* FCollisionHash::ActorRadiusCheck(memory, place, radius, more): all actors nearer than radius. The hash has cells of 256
 * units; an actor hangs in each cell that it touches, and cells share 16,384 lists. A wide radius means thousands of
 * cells, most of them empty, and each costs a look at another piece of memory: those ahead are fetched meanwhile. */
#define ROUND 0x9869AF94u                   /* number of the search; an actor keeps that of the last one that saw it */
#define X_KEYS 0x9869AF98u
#define Y_KEYS 0x986AAF98u
#define Z_KEYS 0x986BAF98u
#define ACTOR_ROUND 0xCCu
#define ACTOR_PLACE 0xE0u
#define MEMORY_FOR_ALL 0x9886B394u          /* import: GMem */
#define CELLS_AHEAD 6

static int32_t cell(float v)
{
    const float f = (float)(((double)v + 262144.0) * 0.00390625);
    const int32_t i = (int32_t)floor((double)f + 0.5);
    return i < 0 ? 0 : i < 0x3FFF ? i : 0x3FFF;
}

int near_actors_original;                   /* phases.c */
static uint32_t answered(uint32_t actor, uint32_t next)
{
    const uint32_t piece[2] = {48, 8};
    g_ecx = MEM32(MEMORY_FOR_ALL);
    const uint32_t a = guest_call(MEM32(PUSH_BYTES), 2, piece, 1);
    MEM32(a + 0x2C) = 0;
    MEM32(a + 4) = actor;
    MEM32(a) = next;
    return a;
}
static uint32_t near_ones(uint32_t hash, point p, float radius, uint32_t class)
{
    const int32_t x0 = cell(p.x - radius), y0 = cell(p.y - radius), z0 = cell(p.z - radius);
    const int32_t x1 = cell(p.x + radius), y1 = cell(p.y + radius), z1 = cell(p.z + radius);
    const uint32_t round = ++MEM32(ROUND), *lists = (const uint32_t *)GPTR(hash + 4);
    const uint32_t *xs = (const uint32_t *)GPTR(X_KEYS), *ys = (const uint32_t *)GPTR(Y_KEYS), *zs = (const uint32_t *)GPTR(Z_KEYS);
    const float most = radius * radius;
    uint32_t found = 0;
    if ((x1 - x0 + 1) * (y1 - y0 + 1) * (z1 - z0 + 1) > 27 && !near_actors_original) {      /* near_actors.c */
        static uint32_t actors[16384];
        const float place[3] = {p.x, p.y, p.z};
        const int32_t from[3] = {x0, y0, z0}, to[3] = {x1, y1, z1};
        const int n = near_actors_search(hash, place, radius, from, to, actors, class);
        if (n >= 0) {
            if (!n) return 0;
            /* room for all at once */
            g_ecx = MEM32(MEMORY_FOR_ALL);
            const uint32_t room = guest_call(MEM32(PUSH_BYTES), 2, (uint32_t[]){48u * (uint32_t)n, 8}, 1);
            for (int i = 0; i < n; ++i) {
                const uint32_t a = room + 48u * (uint32_t)i;
                MEM32(a) = found; MEM32(a + 4) = actors[i]; MEM32(a + 0x2C) = 0;
                found = a;
            }
            return found;
        }
    }
    for (int32_t x = x0; x <= x1; ++x)
        for (int32_t y = y0; y <= y1; ++y) {
            const uint32_t xy = xs[x] ^ ys[y];
            for (int32_t z = z0; z <= z1; ++z) {
                if (z + CELLS_AHEAD <= z1) __builtin_prefetch(lists + (xy ^ zs[z + CELLS_AHEAD]));
                const uint32_t key = ((((uint32_t)z << 10) + (uint32_t)y) << 10) + (uint32_t)x;
                for (uint32_t link = lists[xy ^ zs[z]]; link; link = MEM32(link + 4)) {
                    if (MEM32(link + 8) != key) continue;
                    const uint32_t actor = MEM32(link);
                    if (MEM32(actor + ACTOR_ROUND) == round) continue;
                    MEM32(actor + ACTOR_ROUND) = round;
                    const float dx = MEMF(actor + ACTOR_PLACE) - p.x, dy = MEMF(actor + ACTOR_PLACE + 4) - p.y, dz = MEMF(actor + ACTOR_PLACE + 8) - p.z;
                    if (!(most > (dx * dx + dy * dy) + dz * dz)) continue;
                    found = answered(actor, found);
                }
            }
        }
    return found;
}

/* The script's CollidingActors(class, actor, radius, place) wants one class only, mostly people, and gets hundreds of things to pass over. tools/tune.py puts this at the
 * head of that function (984821F0); its class stands at a known place of its frame when it makes the search. */
#define FRAME_CLASS 0x2Cu                   /* below the stack at the function's start */
#define FRAME_SEARCH (4u + 0x50u + 12u + 24u + 4u)
#define ANY_ACTOR 0x986D4938u               /* the class AActor */
static uint32_t searching;                  /* the stack at its start */
void colliding_actors(void);
void colliding_actors(void) { searching = g_esp; }
static uint32_t class_wanted(void)
{
    if (!searching || searching - g_esp != FRAME_SEARCH || fights_as_before) return 0;
    const uint32_t class = MEM32(searching - FRAME_CLASS);
    searching = 0;
    return class == ANY_ACTOR ? 0 : class;
}
void __wrap_sub_983A7C60(void)
{
    const uint32_t class = class_wanted();
    const uint32_t hash = g_ecx, esp = g_esp + 4 + 0x18;
    point p;
    memcpy(&p, GPTR(g_esp + 8), 12);
    const float radius = MEMF(g_esp + 20);
#ifdef LINE_CHECK_CHECK
    static uint32_t mine[4096];
    uint32_t n = 0;
    for (uint32_t a = near_ones(hash, p, radius, class); a && n < 4096; a = MEM32(a)) mine[n++] = MEM32(a + 4);
    g_ecx = hash;
    __real_sub_983A7C60();
    uint32_t k = 0, a = g_eax;
    static uint32_t of_class;
    of_class += class != 0;
    for (; a; a = MEM32(a)) {
        uint32_t c = MEM32(MEM32(a + 4) + 0x24);
        while (class && c && c != class) c = MEM32(c + 0x28);
        if (class && !c && !(k < n && mine[k] == MEM32(a + 4))) continue;       /* the original's caller passes over it */
        if (k < n && mine[k] == MEM32(a + 4)) ++k; else break;
    }
    if (of_class && !(of_class & 15) && class) host_log("LINE CHECK NEAR: %u for one class\n", (unsigned)of_class);
    static uint32_t told;
    if (told++ < 4) host_log("LINE NEAR radius %.0f, %u found\n", (double)radius, (unsigned)n);
    verdict(3, !a && k == n && g_esp == esp);
#else
    g_eax = near_ones(hash, p, radius, class);
    g_esp = esp;
#endif
}
