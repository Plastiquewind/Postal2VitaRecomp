/* The renderer's (D3DDrv) small calls that the engine makes most: keep and take back the state, give vertices and indices.
 * Written by hand like draw_states.c, with the same results. What is left out: the times and numbers for the game's "stat"
 * pages, the exception frames, and calls through tables of methods where second_core.c's stand-ins know the answer.
 *
 * Whatever is out of the ordinary (a new buffer, a new kind of vertex, another target or viewport, an error) is found
 * before anything is changed, and the original does it. The linker leads the calls here (--wrap). With DRAW_CALLS_CHECK the
 * original does everything too, and the results are compared. */
#include "shim.h"
#include "d3d8.h"
#include "second_core.h"

/* the renderer's interface object */
#define DEVICE 0x4u
#define ENTRIES 0xCu                        /* the states kept, each ENTRY long */
#define ENTRY 0x554u
#define MOST_ENTRIES 0x80
#define DEPTH 0x2AE6Cu
#define NOW 0x2AA0Cu                        /* the entry in force */
#define SPARE_PASSES 0x2AE70u               /* a list of passes to use again: where, how many, room */
/* an entry */
#define E_SHADER 0xF8u
#define E_STREAMS 0xFCu
#define E_STRIDES 0x13Cu
#define E_STREAM_COUNT 0x17Cu
#define E_INDICES 0x180u
#define E_FIRST_VERTEX 0x184u
#define E_PASSES 0x52Cu
#define E_PASS_COUNT 0x54Cu
#define E_PASS_WANTED 0x550u
#define PASS_USES 0x458u
/* the device object */
#define STATES 0x2F6A0u                     /* the wanted settings, as in draw_states.c */
#define RENDER 0x4u
#define MATRICES 0x254u
#define MATRICES_SET 0x514u
#define VERTEX_SHADER 0x518u
#define STREAM 0x520u
#define INDICES 0x5A0u
#define LIGHT 0x5C8u
#define LIGHT_ON 0x908u
#define WHOLE 0x924u
#define RESOURCES 0xC8u                     /* lists by a hash of the number */
#define VERTEX_KINDS 0x40C8u
#define DYNAMIC_INDICES_16 0x40D4u
#define DYNAMIC_INDICES_32 0x40D8u
#define COPIES_FIRST 0x4124u
#define FRAME 0x46B8u
/* what the device keeps of a buffer */
#define R_ID 0x8u
#define R_REVISION 0x10u
#define R_NEXT 0x1Cu
#define R_FRAME 0x20u
#define R_BUFFER 0x24u
#define R_SIZE 0x28u
#define R_AT 0x2Cu

#if defined P2_TRIAL && !defined P2_TRIAL_GAME
#define NEW_WAY (renderer_trial & 1)
#else
#define NEW_WAY 1
#endif

#define CALL(address) void __real_sub_##address(void); void __wrap_sub_##address(void);
CALL(98B82F00) CALL(98B82730) CALL(98B85060) CALL(98B83390)

/* ---- keep the state */
static int push(uint32_t me)
{
    const uint32_t depth = MEM32(me + DEPTH);
    if ((int32_t)depth + 1 >= MOST_ENTRIES) return 0;
    const uint32_t from = me + ENTRIES + depth * ENTRY, to = from + ENTRY;
    memcpy(GPTR(to), GPTR(from), ENTRY);
    MEM32(me + NOW) = to;
    MEM32(me + DEPTH) = depth + 1;
    for (uint32_t i = 0, n = MEM32(to + E_PASS_COUNT); (int32_t)i < (int32_t)n; ++i) ++MEM32(MEM32(to + E_PASSES + 4 * i) + PASS_USES);
    return 1;
}

/* ---- and take it back */
/* This part of an entry goes into the wanted render states as it is, these as yes or no, these as a byte. */
static const struct { uint16_t render, entry; uint8_t how; } restored[] = {
    {0x18, 0x190, 1}, {0x1A, 0x194, 1}, {0x0E, 0x18, 0}, {0x13, 0x1C, 0}, {0x14, 0x2C, 2}, {0x15, 0x30, 2}, {0x10, 0x20, 0}, {0x11, 0x24, 0},
    {0x12, 0x28, 0}, {0x16, 0x34, 2}, {0x05, 0x188, 0}, {0x19, 0x1B4, 0}, {0x0A, 0x518, 1}, {0x0B, 0x524, 0}, {0x0C, 0x51C, 0}, {0x0D, 0x520, 0}, {0x1B, 0x528, 0}};

static int pop(uint32_t me)
{
    const uint32_t depth = MEM32(me + DEPTH), top = me + ENTRIES + depth * ENTRY, back = top - ENTRY;
    if (!depth || memcmp(GPTR(top), GPTR(back), 0x18)) return 0;                     /* the target, the viewport */
    if (MEM32(back + 0x1C) - 1 > 7 || MEM32(back + 0x20) - 1 > 7 || MEM32(back + 0x24) - 1 > 7 || MEM32(back + 0x28) - 1 > 7) return 0;
    if ((int32_t)(MEM32(me + SPARE_PASSES + 4) + MEM32(top + E_PASS_COUNT)) > (int32_t)MEM32(me + SPARE_PASSES + 8)) return 0;      /* no room in the list */
    uint32_t *const wanted = GPTR(MEM32(me + DEVICE) + STATES);
    const uint32_t *const e = GPTR(back);
    MEM32(me + DEPTH) = depth - 1;
    MEM32(me + NOW) = back;
    for (uint32_t i = 0; i < sizeof restored / sizeof *restored; ++i) {
        const uint32_t value = e[restored[i].entry / 4], how = restored[i].how;
        wanted[RENDER / 4 + restored[i].render] = how == 1 ? value != 0 : how == 2 ? value & 0xFF : value;
    }
    memcpy(wanted + MATRICES / 4 + 16 * 10, e + 0x38 / 4, 64);
    memcpy(wanted + MATRICES / 4 + 16 * 8, e + 0x78 / 4, 128);                       /* two that follow each other in both */
    wanted[MATRICES_SET / 4] |= 7u << 8;
    wanted[VERTEX_SHADER / 4] = e[E_SHADER / 4] ? MEM32(e[E_SHADER / 4] + 0x454) : 2;
    const int32_t count = (int32_t)e[E_STREAM_COUNT / 4], were = (int32_t)MEM32(top + E_STREAM_COUNT);
    int32_t i = 0;
    for (; i < count; ++i) {
        wanted[STREAM / 4 + 2 * i] = MEM32(e[E_STREAMS / 4 + i] + R_BUFFER);
        wanted[STREAM / 4 + 2 * i + 1] = e[E_STRIDES / 4 + i];
    }
    for (; i < were; ++i) wanted[STREAM / 4 + 2 * i] = wanted[STREAM / 4 + 2 * i + 1] = 0;
    wanted[INDICES / 4] = e[E_INDICES / 4] ? MEM32(e[E_INDICES / 4] + R_BUFFER) : 0;
    wanted[INDICES / 4 + 1] = e[E_INDICES / 4] ? e[E_FIRST_VERTEX / 4] : 0;
    memcpy(wanted + LIGHT_ON / 4, e + 0x4F8 / 4, 32);                                /* eight of each */
    memcpy(wanted + LIGHT / 4, e + 0x1B8 / 4, 8 * 0x68);
    for (uint32_t k = 0; (int32_t)k < (int32_t)MEM32(top + E_PASS_COUNT); ++k) {
        const uint32_t pass = MEM32(top + E_PASSES + 4 * k);
        if (!--MEM32(pass + PASS_USES)) {
            uint32_t *const list = GPTR(me + SPARE_PASSES);
            MEM32(list[0] + 4 * list[1]++) = pass;
        }
        MEM32(top + E_PASSES + 4 * k) = 0;
    }
    MEM32(back + E_PASS_WANTED) = 0;
    return 1;
}

/* ---- vertices */
static uint32_t resource(uint32_t device, const uint32_t id[2])
{
    const uint32_t low = id[0], hash = ((low >> 4 & 0xFF0) + (low >> 16 & 15)) ^ (low & 0xFFF);
    uint32_t r = MEM32(device + RESOURCES + 4 * hash);
    while (r && (MEM32(r + R_ID) != low || MEM32(r + R_ID + 4) != id[1])) r = MEM32(r + R_NEXT);
    return r;
}
/* The kind of vertex that these streams make. In one: a program, sixteen streams of up to eight parts, their number. */
static uint32_t vertex_kind(uint32_t device, uint32_t program, const stand_in *const *streams, uint32_t count)
{
    for (uint32_t k = MEM32(device + VERTEX_KINDS); k; k = MEM32(k + 0x45C)) {
        if (MEM32(k) != program || MEM32(k + 4 + 0x440) != count) continue;
        uint32_t i = 0;
        for (; i < count; ++i) {
            const uint32_t *stream = GPTR(k + 4 + 0x44 * i);
            if (stream[16] != streams[i]->count || memcmp(stream, streams[i]->parts, 8 * stream[16])) break;
        }
        if (i == count) return k;
    }
    return 0;
}
static int set_streams(uint32_t me, uint32_t program, uint32_t list, uint32_t count)
{
    enum { MOST = 8 };
    if (count > MOST) return 0;
    const uint32_t device = MEM32(me + DEVICE), e = MEM32(me + NOW);
    const stand_in *streams[MOST];
    uint32_t found[MOST];
    for (uint32_t i = 0; i < count; ++i) {
        const stand_in *s = streams[i] = GPTR(MEM32(list + 4 * i));
        if (s->table != ADDRESS(stand_in_vertices) || s->count > 8) return 0;
        found[i] = resource(device, s->id);
        if (!found[i] || MEM32(found[i] + R_REVISION) != s->revision) return 0;
    }
    const uint32_t kind = vertex_kind(device, program, streams, count);
    if (!kind) return 0;
    uint32_t *const wanted = GPTR(device + STATES);
    for (uint32_t i = count; (int32_t)i < (int32_t)MEM32(e + E_STREAM_COUNT); ++i) {
        if (!MEM32(e + E_STREAMS + 4 * i)) continue;
        MEM32(e + E_STREAMS + 4 * i) = 0;
        wanted[STREAM / 4 + 2 * i] = wanted[STREAM / 4 + 2 * i + 1] = 0;
    }
    MEM32(e + E_SHADER) = kind;
    wanted[VERTEX_SHADER / 4] = MEM32(kind + 0x454);
    for (uint32_t i = 0; i < count; ++i) {
        MEM32(found[i] + R_FRAME) = MEM32(device + FRAME);
        wanted[STREAM / 4 + 2 * i] = MEM32(found[i] + R_BUFFER);
        wanted[STREAM / 4 + 2 * i + 1] = streams[i]->stride;
        MEM32(e + E_STREAMS + 4 * i) = found[i];
        MEM32(e + E_STRIDES + 4 * i) = streams[i]->stride;
    }
    MEM32(e + E_STREAM_COUNT) = count;
    return 1;
}

/* ---- indices that change with every call */
static int set_dynamic_indices(uint32_t me, uint32_t given, uint32_t first_vertex, uint32_t *first)
{
    const stand_in *s = GPTR(given);
    if (s->table != ADDRESS(stand_in_indices)) return 0;
    const uint32_t device = MEM32(me + DEVICE), r = MEM32(device + (s->stride == 4 ? DYNAMIC_INDICES_32 : DYNAMIC_INDICES_16)), e = MEM32(me + NOW);
    if (!r || s->size < 0 || !s->stride || s->size > (int32_t)MEM32(r + R_SIZE) || MEM32(device + COPIES_FIRST)) return 0;
    d3d_buffer *b = GPTR(MEM32(r + R_BUFFER));
    uint32_t at = MEM32(r + R_AT);
    if ((int32_t)at + s->size > (int32_t)MEM32(r + R_SIZE)) at = 0;
    ++b->version;
    memcpy(b->data + at, GPTR(s->contents), (size_t)s->size);
    MEM32(r + R_AT) = at + (uint32_t)s->size;
    MEM32(e + E_INDICES) = r;
    MEM32(e + E_FIRST_VERTEX) = first_vertex;
    uint32_t *const wanted = GPTR(device + STATES);
    wanted[INDICES / 4] = MEM32(r + R_BUFFER);
    wanted[INDICES / 4 + 1] = first_vertex;
    *first = at / s->stride;
    return 1;
}

/* ---- the calls, and the comparison with the original */
#ifdef DRAW_CALLS_CHECK
/* What a call may change is noted, the new way runs, its results are put aside, all is put back, and the original runs. */
static struct { void *at; uint32_t size; } region[24];
static uint32_t regions, noted;
static uint32_t before[8192], mine[8192];
static void watch(uint32_t at, uint32_t size) { region[regions].at = GPTR(at); region[regions++].size = size; noted += size; }
static void copy_regions(uint32_t *to) { for (uint32_t i = 0; i < regions; ++i) { memcpy(to, region[i].at, region[i].size); to += region[i].size / 4; } }
static void put_back(const uint32_t *from) { for (uint32_t i = 0; i < regions; ++i) { memcpy(region[i].at, from, region[i].size); from += region[i].size / 4; } }
static void compared(int which, int done, int same_answer)
{
    static const char *const names[] = {"keep", "take back", "vertices", "indices"};
    static uint32_t checked[4], wrong[4], left[4];
    if (!done) { ++left[which]; return; }
    const uint32_t *m = mine;
    uint32_t place = 0, part = 0;
    for (uint32_t i = 0; i < regions && !place; ++i) {
        for (uint32_t k = 0; k < region[i].size / 4; ++k) if (m[k] != ((uint32_t *)region[i].at)[k]) { place = 4 * k + 1; part = i; break; }
        m += region[i].size / 4;
    }
    const int same = same_answer && !place;
    wrong[which] += !same;
    if (!(++checked[which] & 0x3FFFu) || checked[which] == 1000 || (!same && wrong[which] < 12))
        host_log("CHECK call %s: %u checked, %u wrong, %u left to the original; part %u at %X\n", names[which], (unsigned)checked[which], (unsigned)wrong[which],
                 (unsigned)left[which], (unsigned)part, (unsigned)place);
}
static void watch_common(uint32_t me)
{
    regions = noted = 0;
    const uint32_t depth = MEM32(me + DEPTH);
    watch(MEM32(me + DEVICE) + STATES, WHOLE);
    watch(me + ENTRIES + ENTRY * (depth ? depth - 1 : 0), 3 * ENTRY);
    watch(me + NOW, 4);
    watch(me + DEPTH, 4 + 12);
    const uint32_t e = me + ENTRIES + ENTRY * depth;
    for (uint32_t i = 0; i < MEM32(e + E_PASS_COUNT) && i < 8; ++i) watch(MEM32(e + E_PASSES + 4 * i) + PASS_USES, 4);
}
#define RUN(which, address, words, attempt, result) \
    do { \
        const uint32_t ecx = g_ecx, esp = g_esp; \
        copy_regions(before); \
        const int done = attempt; \
        copy_regions(mine); \
        put_back(before); \
        g_ecx = ecx; g_esp = esp; \
        __real_sub_##address(); \
        compared(which, done, (which) < 2 || g_eax == (result)); \
        return; \
    } while (0)
#else
#define watch_common(me) ((void)0)
#define RUN(which, address, words, attempt, result) \
    do { \
        if (!NEW_WAY || !(attempt)) { g_ecx = me; __real_sub_##address(); return; } \
        g_eax = (result); \
        g_esp += 4 + 4 * (words); \
    } while (0)
#endif

void __wrap_sub_98B82F00(void)
{
    const uint32_t me = g_ecx;
    watch_common(me);
    RUN(0, 98B82F00, 0, push(me), 0);
}
void __wrap_sub_98B82730(void)
{
    const uint32_t me = g_ecx;
    watch_common(me);
    RUN(1, 98B82730, 0, pop(me), 0);
}
void __wrap_sub_98B85060(void)
{
    const uint32_t me = g_ecx;
    watch_common(me);
#ifdef DRAW_CALLS_CHECK
    for (uint32_t i = 0; i < ARG(2) && i < 8; ++i) {
        const stand_in *s = GPTR(MEM32(ARG(1) + 4 * i));
        const uint32_t r = s->table == ADDRESS(stand_in_vertices) ? resource(MEM32(me + DEVICE), s->id) : 0;
        if (r) watch(r + R_FRAME, 4);
    }
#endif
    RUN(2, 98B85060, 3, set_streams(me, ARG(0), ARG(1), ARG(2)), 0);
}
void __wrap_sub_98B83390(void)
{
    const uint32_t me = g_ecx;
    uint32_t first = 0;
    watch_common(me);
#ifdef DRAW_CALLS_CHECK
    const stand_in *s = GPTR(ARG(0));
    const uint32_t device = MEM32(me + DEVICE), r = s->table == ADDRESS(stand_in_indices) ? MEM32(device + (s->stride == 4 ? DYNAMIC_INDICES_32 : DYNAMIC_INDICES_16)) : 0;
    if (r) { watch(r + R_AT, 4); watch(MEM32(r + R_BUFFER), sizeof(d3d_buffer)); }
#endif
    RUN(3, 98B83390, 2, set_dynamic_indices(me, ARG(0), ARG(1), &first), first);
}
