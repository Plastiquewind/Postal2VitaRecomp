/* Two things that scripts ask often and mostly for nothing.
 *
 * The script's RadiusActors(class, actor, radius, place) goes through all 4,300 actors of a level, 4 to 5 ms on the Vita, and each shot asks twice or more for one kind
 * of device that hardly any level has. Here it is known which numbers in the level's list belong to actors of a class. tools/tune.py puts a call at the head of the
 * original's search (98488D00), which passes over the others; the original still looks at each one that is left.
 *
 * The engine tells the scripts in every frame where each stick is (UInteractionMaster::MasterProcessKeyEvent), 0.13 ms each time, also when it rests in the middle. That
 * a stick is at zero is passed on once; if no script wanted it, it is not said again until the stick moves. */
#include "shim.h"
#include "objects.h"
#include "dead_actors.h"

extern int fights_as_before;                /* line_checks.c */
#define ACTORS 16384u
#define CLASSES 8
static uint32_t seen[ACTORS], seen_count, of_level, loads, freed;
static struct { uint32_t class, bits[ACTORS / 32]; } kinds[CLASSES];
static int kind_count;

static int is(uint32_t actor, uint32_t class)
{
    for (uint32_t c = CLASS(actor); c; c = MEM32(c + 0x28)) if (c == class) return 1;
    return 0;
}
static inline void mark(int k, uint32_t i, uint32_t actor)
{
    if (actor && is(actor, kinds[k].class)) kinds[k].bits[i >> 5] |= 1u << (i & 31); else kinds[k].bits[i >> 5] &= ~(1u << (i & 31));
}
/* The bits of a class, or NULL if the original has to look at all. The list is gone through at the start of a search only; actors that come later stand behind seen_count. */
static const uint32_t *of(uint32_t level, uint32_t class, int starts)
{
    if (!starts) {
        if (of_level != level || loads != host_level_loads || freed != dead_actors_freed) return NULL;
        for (int k = 0; k < kind_count; ++k) if (kinds[k].class == class) return kinds[k].bits;
        return NULL;
    }
    const uint32_t list = MEM32(level + 0x2C), count = MEM32(level + 0x30);
    if (count > ACTORS) return NULL;
    /* the memory of a freed actor may hold another one by now, with the same number */
    if (of_level != level || loads != host_level_loads || freed != dead_actors_freed) {
        of_level = level; loads = host_level_loads; freed = dead_actors_freed;
        seen_count = 0; kind_count = 0;
    }
    int k = 0;
    while (k < kind_count && kinds[k].class != class) ++k;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t actor = MEM32(list + 4 * i);
        if (i < seen_count && seen[i] == actor) continue;
        seen[i] = actor;
        for (int j = 0; j < kind_count; ++j) mark(j, i, actor);
    }
    seen_count = count;
    if (k == kind_count) {
        if (kind_count == CLASSES) k = (int)(class >> 6) % CLASSES; else ++kind_count;
        kinds[k].class = class;
        for (uint32_t i = 0; i < count; ++i) {
            if (i + 8 < count) __builtin_prefetch(GPTR(seen[i + 8] + 0x24));
            mark(k, i, seen[i]);
        }
    }
    return kinds[k].bits;
}
/* EBX is the number that comes next, ESI where the answer goes; the actor that asks at EBP - 34, the class at EBP - 28 */
void radius_actors(void);
void radius_actors(void)
{
    if (fights_as_before || MEM32(g_esi)) return;
    const uint32_t level = MEM32(MEM32(g_ebp - 0x34) + 0x84), count = MEM32(level + 0x30);
    uint32_t i = g_ebx;
    if (i >= count) return;
    const uint32_t *const bits = of(level, MEM32(g_ebp - 0x28), !i);
    if (!bits) return;
    while (i < count - 1 && i < seen_count && !(bits[i >> 5] >> (i & 31) & 1)) i = bits[i >> 5] >> (i & 31) ? i + 1 : ((i >> 5) + 1) << 5;
#ifdef P2_SCENE_CHECK_BUILD
    static uint32_t asked, passed, wrong;
    for (uint32_t k = g_ebx; k < i && k < count - 1; ++k) { const uint32_t a = MEM32(MEM32(level + 0x2C) + 4 * k); ++passed; wrong += a && is(a, MEM32(g_ebp - 0x28)); }
    if (++asked % 100 == 0) host_log("CHECK radius actors: %u times, %u passed over, %u wrong\n", (unsigned)asked, (unsigned)passed, (unsigned)wrong);
#endif
    g_ebx = i < count - 1 ? i : count - 1;  /* the last one is always looked at: the original reads it before it sees that the list ends */
}

/* (key, action, how far); the function takes them off */
void __real_sub_983FB350(void);
void __wrap_sub_983FB350(void);
#define AXIS 4u
uint32_t key_events[8];                     /* by action, for the log of a measuring build */
void __wrap_sub_983FB350(void)
{
    static struct { uint32_t master, loads; } rests[256];
    const uint32_t master = g_ecx, key = ARG(0) & 0xFF, action = ARG(1) & 0xFF;
    ++key_events[action & 7];
    if (action != AXIS || (ARG(2) & 0x7FFFFFFFu)) {
        if (action == AXIS) rests[key].master = 0;
        __real_sub_983FB350();
        return;
    }
    if (!fights_as_before && rests[key].master == master && rests[key].loads == host_level_loads) { g_eax = 0; g_esp += 16; return; }
    __real_sub_983FB350();
    rests[key].master = g_eax ? 0 : master;
    rests[key].loads = host_level_loads;
}
