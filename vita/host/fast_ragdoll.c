/* The physics of things that fall and of the dead (Karma, 9825E5A0 in Engine) keeps the boxes of all its shapes sorted: on each axis a chain of their ends, low and high.
 * When a box changes, its ends move along the chains, and for each other box that they pass a counter of the pair goes up or down: on as many axes as there are, the two overlap, and
 * the pair is noted. A new shape comes from the far end, past thousands of others: 0.5 ms for each of the 12 of a dead body, most of it waiting for memory. Here the same is written
 * by hand, and a new shape looks through the list of all boxes instead (placed): that says with whom it overlaps, and next to whom its ends belong.
 *
 * tools/tune.py calls ragdoll_sorted at the head of the original's loop over the axes. With P2_SCENE_CHECK_BUILD the original does the work first, and this repeats it. */
#include "shim.h"
#include "sound_later.h"
#include <arm_neon.h>
#include <float.h>
#include <string.h>

/* An end: the next one, the one before, where it is, its shape, and whether it is the low (0) or the high one (1), or the end of the chain (FF) */
#define NEXT 0u
#define BEFORE 4u
#define PLACE 8u
#define SHAPE 0xCu
#define KIND 0x10u
#define END_SIZE 0x14u
/* A shape's entry */
#define ENTRY 0x98u
#define NUMBER 8u
#define MODEL 0xCu
#define GROUP 0x14u                         /* a table of bits: which of a group are never paired */
#define GROUP_KIND 0x18u
#define IN_GROUP 0x1Cu
#define ENDS 0x20u
/* All of them */
#define AXES 4u                             /* byte: how many axes make a pair */
#define USED 5u                             /* byte: bits of the axes in use */
#define ENTRIES 0xCu
#define FREE_NUMBERS 0x10u                 /* a list, and how many */
#define ROOM 0x18u
#define FREE_COUNT 0x1Cu
#define COUNTERS 0x24u                      /* half a byte for each pair */
#define PAIRS 0x2Cu
#define PAIR_BEGINS 0x982C7AF0u             /* (pairs, model, model) */
#define PAIR_ENDS 0x982C7C20u

#ifdef P2_SCENE_CHECK_BUILD
enum { NOTED = 8192 };
static struct { uint32_t a, b; int begins; } noted[NOTED];
static uint32_t noted_count;
#endif
static void pair(uint32_t all, uint32_t low, uint32_t high, int begins)
{
    const uint32_t entries = MEM32(all + ENTRIES), arguments[3] = {MEM32(all + PAIRS), MEM32(entries + low * ENTRY + MODEL), MEM32(entries + high * ENTRY + MODEL)};
#ifdef P2_SCENE_CHECK_BUILD
    if (noted_count < NOTED) { noted[noted_count].a = arguments[1]; noted[noted_count].b = arguments[2]; noted[noted_count].begins = begins; }
    ++noted_count;
#else
    guest_call(begins ? PAIR_BEGINS : PAIR_ENDS, 3, arguments, 1);
#endif
}
static int never(uint32_t mine, uint32_t other)
{
    const uint32_t group = MEM32(mine + GROUP);
    if (!group || group != MEM32(other + GROUP) || MEM32(mine + GROUP_KIND) != MEM32(other + GROUP_KIND)) return 0;
    const uint32_t i = MEM32(mine + IN_GROUP), j = MEM32(other + IN_GROUP), high = (int32_t)(j - i) < 0 ? i : j, low = (int32_t)(j - i) < 0 ? j : i;
    const uint32_t bit = (high * (high + 1) >> 1) + low;
    return MEM32(group + 8 + 4 * (bit >> 5)) >> (bit & 31) & 1;
}
/* An end of a box moves to its new place. The low ends count the high ones they pass, and the other way round. */
static void moved(uint32_t all, uint32_t end, float before)
{
    const uint32_t mine = MEM32(end + SHAPE);
    const int32_t number = (int32_t)MEM32(mine + NUMBER), room = (int32_t)MEM32(all + ROOM);
    uint8_t *counters = GPTR(MEM32(all + COUNTERS));
    const uint8_t full = MEM8(all + AXES), counted = MEM8(end + KIND) ? 0 : 1;
    const float place = MEMF(end + PLACE);
    if (place == before) return;
    const int up = place > before;
    const uint32_t link = up ? NEXT : BEFORE;
    const int begins = up ? !counted : counted;                     /* a high end going up, a low one going down */
    uint32_t at = MEM32(end + link);
#define PASSES(v) (up ? (counted ? (v) < place : (v) <= place) : (counted ? (v) >= place : (v) > place))
    if (!PASSES(MEMF(at + PLACE)) || MEM8(at + KIND) == 0xFF) return;
    do {
        const uint32_t following = MEM32(at + link);
        __builtin_prefetch(GPTR(following));
        if (MEM8(at + KIND) == counted) {
            const uint32_t other = MEM32(at + SHAPE);
            const int32_t n = (int32_t)MEM32(other + NUMBER), low = n < number ? n : number, high = n < number ? number : n;
            const int32_t i = room * low - ((low + 1) * (low + 2) >> 1) + high;
            uint8_t *c = counters + (i >> 1);
            const int shift = (i & 1) * 4;
            const uint8_t old = *c >> shift & 15, now = begins ? (uint8_t)(old + 1) : (uint8_t)(old - 1);
            *c = (uint8_t)((*c & (0xF0 >> shift)) | (uint8_t)(now << shift));
            if ((begins ? now : old) == full && !never(mine, other)) pair(all, (uint32_t)low, (uint32_t)high, begins);
        }
        at = following;
    } while (PASSES(MEMF(at + PLACE)) && MEM8(at + KIND) != 0xFF);
    MEM32(MEM32(end + NEXT) + BEFORE) = MEM32(end + BEFORE);
    MEM32(MEM32(end + BEFORE) + NEXT) = MEM32(end + NEXT);
    const uint32_t after = up ? at : MEM32(at + NEXT), ahead = up ? MEM32(at + BEFORE) : at;
    MEM32(end + NEXT) = after; MEM32(end + BEFORE) = ahead;
    MEM32(after + BEFORE) = end; MEM32(ahead + NEXT) = end;
}
/* A shape that is new, all its ends at the far end. 0: this is another case, and nothing was done. */
static int placed(uint32_t all, uint32_t entry, const float *low, const float *high)
{
    enum { MOST = 4096, OVERLAPS = 512 };
    static uint32_t free_bits[MOST / 32];
    static struct { uint16_t number; float high; } full[OVERLAPS];
    static struct { uint16_t number; int8_t axes; } some[MOST];
    const uint32_t room = MEM32(all + ROOM), entries = MEM32(all + ENTRIES), number = MEM32(entry + NUMBER), free_count = MEM32(all + FREE_COUNT);
    if (room > MOST || free_count > room || MEM8(all + AXES) != 3 || (MEM8(all + USED) & 7) != 7) return 0;
    for (uint32_t axis = 0; axis < 3; ++axis) {
        const uint32_t a = entry + ENDS + 2 * END_SIZE * axis;
        if (MEMF(a + PLACE) != FLT_MAX || MEMF(a + END_SIZE + PLACE) != FLT_MAX || !(low[axis] <= high[axis]) || !(high[axis] < FLT_MAX)) return 0;
    }
    memset(free_bits, 0, room / 8 + 4);
    const uint32_t *numbers = GPTR(MEM32(all + FREE_NUMBERS));
    for (uint32_t i = 0; i < free_count; ++i) if (numbers[i] < room) free_bits[numbers[i] >> 5] |= 1u << (numbers[i] & 31);
    const float32x4_t far = vdupq_n_f32(FLT_MAX), l = {low[0], low[1], low[2], FLT_MAX}, h = {high[0], high[1], high[2], FLT_MAX};
    float32x4_t near_low = far, near_high = far;            /* the nearest end above each of ours */
    uint32x4_t who_low = vdupq_n_u32(0), who_high = who_low;
    uint32_t some_count = 0, full_count = 0;
    for (uint32_t k = 0; k < room; ++k) {
        const uint32_t ahead = k + 5, e = entries + k * ENTRY;
        if (ahead < room && !(free_bits[ahead >> 5] >> (ahead & 31) & 1))
            for (uint32_t line = ENDS + PLACE; line < ENTRY; line += 32) __builtin_prefetch(GPTR(entries + ahead * ENTRY + line));
        if (k == number || free_bits[k >> 5] >> (k & 31) & 1) continue;
        const float *at = GPTR(e + ENDS + PLACE);
        const float32x4_t lows = {at[0], at[10], at[20], FLT_MAX}, highs = {at[5], at[15], at[25], FLT_MAX};
        const uint32x4_t high_far = vcgeq_f32(highs, far), low_far = vcgeq_f32(lows, far), odd = veorq_u32(high_far, low_far);
        if (vget_lane_u64(vreinterpret_u64_u32(vorr_u32(vget_low_u32(odd), vget_high_u32(odd))), 0)) return 0;      /* only one end so far away: which of us is first? */
        const uint32x4_t lows_who = vdupq_n_u32(2 * k), highs_who = vdupq_n_u32(2 * k + 1);
#define NEARER(v, mine, passes, near, who, name) do { const uint32x4_t m = vandq_u32(passes(v, mine), vcltq_f32(v, near)); near = vbslq_f32(m, v, near); who = vbslq_u32(m, name, who); } while (0)
        NEARER(lows, l, vcgeq_f32, near_low, who_low, lows_who);
        NEARER(highs, l, vcgeq_f32, near_low, who_low, highs_who);
        NEARER(lows, h, vcgtq_f32, near_high, who_high, lows_who);
        NEARER(highs, h, vcgtq_f32, near_high, who_high, highs_who);
        /* on each axis one more if its high end is above our low one, and one less if its low end is above our high one */
        const uint32x4_t more = vbicq_u32(vcgeq_f32(highs, l), high_far), less = vbicq_u32(vcgtq_f32(lows, h), low_far);
        const uint32x4_t inside_out = vbicq_u32(less, more);
        if (vget_lane_u64(vreinterpret_u64_u32(vorr_u32(vget_low_u32(inside_out), vget_high_u32(inside_out))), 0)) return 0;      /* below 0 the original's counters spill into their neighbours, in the order of its steps */
        const int32x4_t sum = vreinterpretq_s32_u32(vsubq_u32(less, more));
        const int axes = vgetq_lane_s32(sum, 0) + vgetq_lane_s32(sum, 1) + vgetq_lane_s32(sum, 2);
        if (!axes) continue;
        some[some_count].number = (uint16_t)k; some[some_count++].axes = (int8_t)axes;
        if (axes < 3) continue;
        if (full_count == OVERLAPS) return 0;
        uint32_t to = full_count++;                         /* in the order in which the original meets them */
        for (; to > 0 && full[to - 1].high < at[25]; --to) full[to] = full[to - 1];
        full[to].number = (uint16_t)k; full[to].high = at[25];
    }
    float nearest[2][4];
    uint32_t who[2][4];
    vst1q_f32(nearest[0], near_low); vst1q_f32(nearest[1], near_high);
    vst1q_u32(who[0], who_low); vst1q_u32(who[1], who_high);
    for (int i = 0; i < 3; ++i) if (nearest[0][i] == FLT_MAX || nearest[1][i] == FLT_MAX) return 0;

    for (uint32_t axis = 0; axis < 3; ++axis)
        for (uint32_t kind = 0; kind < 2; ++kind) {
            const uint32_t end = entry + ENDS + 2 * END_SIZE * axis + END_SIZE * kind, w = who[kind][axis];
            const float place = kind ? high[axis] : low[axis];
            MEMF(end + PLACE) = place;
            uint32_t at = entries + (w >> 1) * ENTRY + ENDS + 2 * END_SIZE * axis + END_SIZE * (w & 1);
            while ((kind ? MEMF(at + PLACE) > place : MEMF(at + PLACE) >= place) && MEM8(at + KIND) != 0xFF) at = MEM32(at + BEFORE);
            MEM32(MEM32(end + NEXT) + BEFORE) = MEM32(end + BEFORE);
            MEM32(MEM32(end + BEFORE) + NEXT) = MEM32(end + NEXT);
            const uint32_t after = MEM32(at + NEXT);
            MEM32(end + NEXT) = after; MEM32(end + BEFORE) = at;
            MEM32(after + BEFORE) = end; MEM32(at + NEXT) = end;
        }
    uint8_t *counters = GPTR(MEM32(all + COUNTERS));
#define COUNTER(n) const uint32_t a = (n) < number ? (n) : number, b = (n) < number ? number : (n), c = room * a - ((a + 1) * (a + 2) >> 1) + b, shift = (c & 1) * 4
    for (uint32_t i = 0; i < some_count; ++i) {
        const uint32_t n = some[i].number;
        COUNTER(n);
        counters[c >> 1] = (uint8_t)(counters[c >> 1] + some[i].axes * (1 << shift));
    }
    for (uint32_t i = 0; i < full_count; ++i) {
        const uint32_t n = full[i].number;
        COUNTER(n);
        if ((counters[c >> 1] >> shift & 15) != 3) continue;    /* the engine lets a counter begin above 0 when two are never to meet */
        if (!never(entry, entries + n * ENTRY)) pair(all, a, b, 1);
    }
    return 1;
}
#ifdef P2_SCENE_CHECK_BUILD
static uint32_t new_ones;
#endif
static void sorted(uint32_t all, uint32_t entry, const float *low, const float *high)
{
    if (placed(all, entry, low, high)) {
#ifdef P2_SCENE_CHECK_BUILD
        ++new_ones;
#endif
        return;
    }
    for (uint32_t axis = 0; axis < 3; ++axis) {
        if (!(MEM8(all + USED) >> axis & 1)) continue;
        const uint32_t a = entry + ENDS + 2 * END_SIZE * axis, b = a + END_SIZE;
        const float low_before = MEMF(a + PLACE), high_before = MEMF(b + PLACE);
        MEMF(a + PLACE) = low[axis];
        MEMF(b + PLACE) = high[axis];
        /* the box stays a box on the way: the low end goes first when the box moves down, unless it would pass the old high end */
        if (low[axis] >= high_before) { moved(all, b, high_before); moved(all, a, low_before); }
        else { moved(all, a, low_before); moved(all, b, high_before); }
    }
}

#ifdef P2_SCENE_CHECK_BUILD
static uint32_t find_pair(uint32_t pairs, uint32_t a, uint32_t b)       /* its state, or 0 */
{
    const uint32_t i = MEM32(a + 0x1C), j = MEM32(b + 0x1C), key = (i < j ? i : j) << 16 | (i < j ? j : i), other = (i < j ? j : i) << 16 | (i < j ? i : j);
    const uint32_t table = MEM32(pairs + 0x28), keys[2] = {key, other};
    for (int k = 0; k < 2; ++k)
        for (uint32_t p = MEM32(MEM32(table) + 4 * (((keys[k] >> 16) ^ (keys[k] & 0xFFFF)) & (MEM32(table + 8) - 1))); p; p = MEM32(p + 0x10))
            if (MEM32(p + 8) == keys[k]) return MEM32(MEM32(p + 0xC) + 8);
    return 0;
}
static void compare(uint32_t all, uint32_t entry, const float *low, const float *high)
{
    static uint32_t calls, wrong, pairs;
    static uint8_t *was, *became;
    static uint32_t room;
    if (++calls > 2000 && calls % 64 && MEMF(entry + ENDS + PLACE) != FLT_MAX) { const uint32_t a[3] = {(entry - MEM32(all + ENTRIES)) / ENTRY, ADDRESS(low), ADDRESS(high)}; g_ecx = all; guest_call(0x9825E5A0u, 3, a, 1); return; }
    const uint32_t n = MEM32(all + ROOM), entries = MEM32(all + ENTRIES), counters = MEM32(all + COUNTERS), nodes = n * ENTRY, bytes = (n * (n - 1) / 2 + 1) / 2, size = nodes + bytes + 0x100;
    if (size > room) { free(was); free(became); was = malloc(size); became = malloc(size); room = size; }
#define COPY(to) (memcpy(to, GPTR(entries), nodes), memcpy((to) + nodes, GPTR(counters), bytes), memcpy((to) + nodes + bytes, GPTR(all), 0x100))
#define BACK(from) (memcpy(GPTR(entries), from, nodes), memcpy(GPTR(counters), (from) + nodes, bytes), memcpy(GPTR(all), (from) + nodes + bytes, 0x100))
    COPY(was);
    const uint32_t arguments[3] = {(entry - entries) / ENTRY, ADDRESS(low), ADDRESS(high)};
    g_ecx = all;
    guest_call(0x9825E5A0u, 3, arguments, 1);
    COPY(became);
    BACK(was);
    noted_count = 0;
    sorted(all, entry, low, high);
    int bad = memcmp(GPTR(entries), became, nodes) || memcmp(GPTR(counters), became + nodes, bytes) || memcmp(GPTR(all), became + nodes + bytes, 0x100);
    BACK(became);
    if (noted_count < NOTED)
        for (uint32_t i = 0; i < noted_count; ++i) {
            uint32_t k = i + 1;
            while (k < noted_count && (noted[k].a != noted[i].a || noted[k].b != noted[i].b)) ++k;
            if (k < noted_count) continue;                              /* the last word on this pair comes later */
            const uint32_t state = find_pair(MEM32(all + PAIRS), noted[i].a, noted[i].b);
            bad |= noted[i].begins ? state != 1 && state != 2 : state != 0 && state != 3;
            ++pairs;
        }
    wrong += (uint32_t)bad;
    if (calls % 500 == 0 || (bad && wrong < 10)) host_log("CHECK sorted boxes: %u, %u of them new, of %u shapes, %u pairs, %u wrong\n", (unsigned)calls, (unsigned)new_ones, (unsigned)(n - MEM32(all + FREE_COUNT)), (unsigned)pairs, (unsigned)wrong);
}
#endif

void ragdoll_sorted(void);                  /* 9825E5D0: EBX all, ESI the first high end's place, EDI the high corner, EBP from there to the low one, ECX the axis */
void ragdoll_sorted(void)
{
    if (shots_as_before || g_ecx) return;
    const uint32_t all = g_ebx, entry = g_esi - PLACE - END_SIZE - ENDS;
    const float *high = GPTR(g_edi), *low = GPTR(g_edi + g_ebp);
#ifdef P2_SCENE_CHECK_BUILD
    static int within;
    if (within) return;
    within = 1;
    const uint32_t s[6] = {g_ebx, g_esi, g_edi, g_ebp, g_eax, g_edx};
    compare(all, entry, low, high);
    g_ebx = s[0]; g_esi = s[1]; g_edi = s[2]; g_ebp = s[3]; g_eax = s[4]; g_edx = s[5];
    within = 0;
#else
    sorted(all, entry, low, high);
#endif
    MEM32(g_esp + 0x10) = 2;                /* the original goes on to the last axis, and finds that it is not in use */
    g_ecx = 31;
}
