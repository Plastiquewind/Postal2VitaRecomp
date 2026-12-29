/* The clean-up of dead actors, ULevel::CleanupDestroyed (983FD680 in Engine). Once 128 have died, every variable of every actor in the level that
 * refers to one of them is cleared, and they are freed. The original asks each variable of each class to do that, through pointers, and each object
 * referred to whether it is dead: 570 ms at once on the Vita, every few seconds of a fight.
 *
 * Here a class has a list of the places where its objects keep references, made once in a level, and what they hold is looked up among the
 * dead: the objects referred to are not touched. A class with something unknown in it is left to the original.
 *
 * With P2_SCENE_CHECK_BUILD the original does the work, and what it changed is compared with what this would have. */
#include "shim.h"
#include "objects.h"
#include "dead_actors.h"
#include "fast_updates.h"
#include "far_ticks.h"
#include <string.h>

void __real_sub_983FD680(void);
void __wrap_sub_983FD680(void);

/* The level */
#define ACTORS 0x2Cu                        /* list, number */
#define DELETED_LIST 0xF8u                  /* the first, and in each actor the next */
#define NEXT_DELETED 0xC8u
#define COMPACT 0x90u                       /* method */
#define EDITOR 0x9886B2F4u                  /* import: GIsEditor */
#define ENOUGH 128u
/* An actor */
#define FLAGS 0x28u
#define DELETED 0x10u
#define RENDER_DATA 0x6Cu
/* An object's methods */
#define DESTRUCTOR 0x0Cu
#define MODIFY 0x24u
/* UStruct and UProperty */
#define NO_REFERENCES_LISTED 0x980F7EE8u    /* while it is set, the original goes through all variables */
#define ABOVE 0x28u                         /* UStruct: the one it extends */
#define FIRST_REFERENCE 0x60u
#define NEXT_REFERENCE 0x58u
#define COUNT 0x34u
#define SIZE 0x38u
#define PLACE 0x48u
#define INNER 0x6Cu
#define FIXED_COUNT 0x70u
#define CLEAN_VARIABLE 0x7Cu                /* methods: CleanupDestroyed */
#define CLEAN_STRUCT 0x8Cu
#define OF_STRUCT 0x98001D7Au
#define OF_VARIABLE 0x980029AAu             /* does nothing */
#define OF_OBJECT 0x980014DDu
#define OF_DELEGATE 0x9800400Cu
#define OF_ARRAY 0x98001609u
#define OF_FIXED_ARRAY 0x9800303Fu
#define OF_STRUCT_VARIABLE 0x980018F7u

int dead_actors_original;

/* ------------------------------------------------------------ the dead */
enum { DEAD = 4096, BITS = 65536 };
static uint32_t dead[DEAD], dead_count, bits[BITS / 32];
static inline uint32_t bit_of(uint32_t a) { return ((a >> 4) * 0x9E3779B1u) >> 16; }
int dead_actors_collect(uint32_t level)
{
    memset(dead, 0, sizeof dead);
    memset(bits, 0, sizeof bits);
    dead_count = 0;
    for (uint32_t a = MEM32(level + DELETED_LIST); a; a = MEM32(a + NEXT_DELETED)) {
        if (++dead_count > DEAD / 2 || !(MEM32(a + FLAGS) & DELETED)) return 0;
        const uint32_t b = bit_of(a);
        bits[b >> 5] |= 1u << (b & 31);
        uint32_t i = b & (DEAD - 1);
        while (dead[i]) i = (i + 1) & (DEAD - 1);
        dead[i] = a;
    }
    return 1;
}
static int surely(uint32_t a)
{
    for (uint32_t i = bit_of(a) & (DEAD - 1); dead[i]; i = (i + 1) & (DEAD - 1)) if (dead[i] == a) return 1;
    return 0;
}
int dead_actors_has(uint32_t a)
{
    const uint32_t b = bit_of(a);
    return (bits[b >> 5] >> (b & 31) & 1) && surely(a);
}

/* ------------------------------------------------------------ where a class keeps references */
enum { PLAIN, DELEGATE, LIST };
typedef struct { uint32_t at; uint16_t kind, stride; int32_t inner; } reference;    /* inner: the plan for what a list holds */
typedef struct { uint32_t first, count; int32_t inherited; } plan;      /* inherited: the plan of the class above, or -1 */
enum { REFERENCES = 60000, PLANS = 6000, KNOWN = 4096 };
static reference *references;
static plan plans[PLANS];
static uint32_t reference_count, plan_count;
static struct { uint32_t class; int32_t plan; } known[KNOWN];
static uint32_t known_count, loads;

typedef struct { reference *at; uint32_t count, room; } draft;
static int add(draft *d, uint32_t at, uint32_t kind, uint32_t stride, int32_t inner)
{
    if (d->count == d->room || stride > 0xFFFF) return 0;
    d->at[d->count++] = (reference){at, (uint16_t)kind, (uint16_t)stride, inner};
    return 1;
}
static int32_t keep(const draft *d, int32_t inherited)
{
    if (reference_count + d->count > REFERENCES || plan_count == PLANS) return -1;
    memcpy(references + reference_count, d->at, d->count * sizeof *d->at);
    plans[plan_count] = (plan){reference_count, d->count, inherited};
    reference_count += d->count;
    return (int32_t)plan_count++;
}
static int of_struct(draft *d, uint32_t structure, uint32_t at, int depth);
static int of_variable(draft *d, uint32_t v, uint32_t at, int depth)
{
    const uint32_t kind = MEM32(MEM32(v) + CLEAN_VARIABLE), count = MEM32(v + COUNT), size = MEM32(v + SIZE);
    if (depth > 8 || count > 4096) return 0;
    switch (kind) {
    case OF_VARIABLE: return 1;
    case OF_OBJECT: case OF_DELEGATE:
        for (uint32_t i = 0; i < count; ++i) if (!add(d, at + i * size, kind == OF_OBJECT ? PLAIN : DELEGATE, 0, 0)) return 0;
        return 1;
    case OF_STRUCT_VARIABLE:
        for (uint32_t i = 0; i < count; ++i) if (!of_struct(d, MEM32(v + INNER), at + i * size, depth + 1)) return 0;
        return 1;
    case OF_FIXED_ARRAY:
        for (uint32_t i = 0; i < MEM32(v + FIXED_COUNT); ++i) if (!of_variable(d, MEM32(v + INNER), at + i * size * count, depth + 1)) return 0;
        return 1;
    case OF_ARRAY: {
        const uint32_t inner = MEM32(v + INNER);
        reference room[256];
        draft of_inner = {room, 0, 256};
        if (!of_variable(&of_inner, inner, 0, depth + 1)) return 0;
        if (!of_inner.count) return 1;
        const int32_t p = keep(&of_inner, -1);
        if (p < 0) return 0;
        for (uint32_t i = 0; i < count; ++i) if (!add(d, at + i * size, LIST, MEM32(inner + SIZE) * MEM32(inner + COUNT), p)) return 0;
        return 1;
    }
    default: return 0;
    }
}
/* Up to the variable `until`, where the list of the class above begins. */
static int of_struct_until(draft *d, uint32_t structure, uint32_t at, int depth, uint32_t until)
{
    if (MEM32(MEM32(structure) + CLEAN_STRUCT) != OF_STRUCT) return 0;
    for (uint32_t v = MEM32(structure + FIRST_REFERENCE); v && v != until; v = MEM32(v + NEXT_REFERENCE)) if (!of_variable(d, v, at + MEM32(v + PLACE), depth)) return 0;
    return 1;
}
static int of_struct(draft *d, uint32_t structure, uint32_t at, int depth) { return of_struct_until(d, structure, at, depth, 0); }
/* -1: the original has to do it. */
static int32_t plan_of(uint32_t class)
{
    uint32_t i = bit_of(class) & (KNOWN - 1);
    const uint32_t start = i;
    for (; known[i].class; i = (i + 1) & (KNOWN - 1)) if (known[i].class == class) return known[i].plan;
    if (known_count > KNOWN / 2) return -1;
    /* the end of the list may be the list of the class above */
    const uint32_t above = MEM32(class + ABOVE), shared = above ? MEM32(above + FIRST_REFERENCE) : 0;
    uint32_t v = MEM32(class + FIRST_REFERENCE);
    while (shared && v && v != shared) v = MEM32(v + NEXT_REFERENCE);
    const int32_t inherited = shared && v ? plan_of(above) : -1;
    static reference room[2048];
    draft d = {room, 0, 2048};
    const int32_t p = shared && v && inherited < 0 ? -1 : of_struct_until(&d, class, 0, 0, shared && v ? shared : 0) ? keep(&d, inherited) : -1;
    for (i = start; known[i].class; i = (i + 1) & (KNOWN - 1)) {}       /* those above have taken places */
    known[i].class = class; known[i].plan = p;
    ++known_count;
    if (p < 0) { char name[64]; object_name(name, class); host_log("dead actors: class %s is left to the original\n", name); }
    return p;
}
static int ready(void)
{
    if (!references && !(references = malloc(REFERENCES * sizeof *references))) return 0;
    if (loads != host_level_loads) {        /* classes may have gone with the last level */
        loads = host_level_loads;
        memset(known, 0, sizeof known);
        known_count = plan_count = reference_count = 0;
    }
    return 1;
}

/* ------------------------------------------------------------ clearing */
#ifdef P2_SCENE_CHECK_BUILD
static uint32_t would[20000], would_count;
#endif
static void clear_one(uint32_t at, uint32_t kind)
{
#ifdef P2_SCENE_CHECK_BUILD
    if (would_count + 2 <= 20000) { would[would_count++] = at; if (kind == DELEGATE) would[would_count++] = at + 4; }
#else
    g_ecx = MEM32(at);
    guest_call(MEM32(MEM32(g_ecx) + MODIFY), 0, NULL, 1);
    MEM32(at) = 0;
    if (kind == DELEGATE) MEM32(at + 4) = 0;
#endif
}
static void follow(int32_t p, uint32_t base)
{
    for (; p >= 0; p = plans[p].inherited) {
        const reference *r = references + plans[p].first, *end = r + plans[p].count;
        for (; r < end; ++r) {
            const uint32_t at = base + r->at, held = MEM32(at);
            if (!held) continue;
            if (r->kind != LIST) {
                const uint32_t b = bit_of(held);
                if ((bits[b >> 5] >> (b & 31) & 1) && surely(held)) clear_one(at, r->kind);
                continue;
            }
            const int32_t n = (int32_t)MEM32(at + 4);
            for (int32_t i = 0; i < n; ++i) follow(r->inner, held + (uint32_t)i * r->stride);
        }
    }
}
static void original_for(uint32_t actor)
{
    const uint32_t class = CLASS(actor);
    g_ecx = class;
    guest_call(MEM32(MEM32(class) + CLEAN_STRUCT), 1, &actor, 1);
}
#ifdef P2_SCENE_CHECK_BUILD
/* Once for each class: an object made up of nothing but references to a dead actor, lists with two such things in them. The original and the plan have to
 * clear the same words. In play this hardly happens: a dying actor has its references taken back at once. */
static uint32_t made_up[8192], in_lists[2048], other[8192];
static void fill(int32_t p, uint32_t words, uint32_t a)
{
    for (uint32_t i = 0; i < words; ++i) made_up[i] = a;
    for (uint32_t i = 0; i < 2048; ++i) in_lists[i] = a;
    for (; p >= 0; p = plans[p].inherited)
        for (uint32_t i = 0; i < plans[p].count; ++i) {
            const reference *r = &references[plans[p].first + i];
            if (r->kind == LIST) { made_up[r->at / 4] = ADDRESS(in_lists); made_up[r->at / 4 + 1] = 2; }
        }
}
static void try_class(uint32_t class, int32_t p, uint32_t words)
{
    static uint32_t seen[2048], classes, all, wrong, list_words[2048];
    uint32_t i = bit_of(class) & 2047;
    while (seen[i] && seen[i] != class) i = (i + 1) & 2047;
    if (seen[i] || classes > 1000) return;
    seen[i] = class;
    uint32_t a = 0;
    for (int k = 0; k < DEAD && !a; ++k) a = dead[k];
    if (!a) return;
    fill(p, words, a);
    would_count = 0;
    follow(p, ADDRESS(made_up));
    for (uint32_t k = 0; k < would_count; ++k) MEM32(would[k]) = 0;
    memcpy(other, made_up, words * 4);
    memcpy(list_words, in_lists, sizeof in_lists);
    const uint32_t cleared = would_count;
    fill(p, words, a);
    const uint32_t data = ADDRESS(made_up);
    g_ecx = class;
    guest_call(MEM32(MEM32(class) + CLEAN_STRUCT), 1, &data, 1);
    char name[64];
    object_name(name, class);
    if (memcmp(other, made_up, words * 4) || memcmp(list_words, in_lists, sizeof in_lists)) { ++wrong; host_log("CHECK dead actors: class %s differs\n", name); }
    all += cleared;
    if (++classes % 50 == 0) host_log("CHECK dead actors: %u classes with made-up objects, %u words cleared, %u wrong\n", (unsigned)classes, (unsigned)all, (unsigned)wrong);
}
/* The object's own words before and after, and all places that would have been cleared. */
static void compare(uint32_t actor)
{
    static uint32_t before[8192], actors, cleared, wrong;
    const uint32_t words = OBJECT_SIZE(CLASS(actor)) / 4;
    const int32_t p = plan_of(CLASS(actor));
    if (words > 8192) { original_for(actor); return; }
    if (p >= 0) try_class(CLASS(actor), p, words);
    memcpy(before, GPTR(actor), words * 4);
    /* any word that is a dead actor's address, reference or not */
    static uint32_t told, looked, holds;
    looked += words;
    for (uint32_t i = 0; i < words; ++i) if (dead_actors_has(before[i])) {
        ++holds;
        if (told++ < 60) { char name[64], of[64]; object_name(name, actor); object_name(of, before[i]); host_log("CHECK dead actor: %s holds %s at %X%s\n", name, of, (unsigned)(4 * i), MEM32(actor + FLAGS) & DELETED ? ", dead itself" : ""); }
    }
    would_count = 0;
    if (p >= 0) follow(p, actor);
    original_for(actor);
    if (p < 0) return;
    int bad = 0;
    uint32_t inside = 0, changed = 0;
    for (uint32_t i = 0; i < would_count; ++i) {
        if (MEM32(would[i])) bad = 1;
        if (would[i] - actor < words * 4 && before[(would[i] - actor) / 4]) ++inside;
    }
    for (uint32_t i = 0; i < words; ++i) if (before[i] != MEM32(actor + 4 * i)) ++changed;
    if (inside != changed) bad = 1;
    cleared += would_count;
    if (bad && ++wrong < 10) { char name[64]; object_name(name, actor); host_log("CHECK dead actor: %s differs: %u changed, %u expected\n", name, (unsigned)changed, (unsigned)inside); }
    if (++actors % 5000 == 0) host_log("CHECK dead actors: %u actors, %u words of them %u with a dead one, %u places cleared, %u wrong\n", (unsigned)actors, (unsigned)looked, (unsigned)holds, (unsigned)cleared, (unsigned)wrong);
}
#endif

/* The search through all actors only reads, and the game waits for it. So the other two processors, idle during an update, help: 46 ms for one alone. */
#ifndef P2_SCENE_CHECK_BUILD
#define JOBS 16384u
#define HITS 4096u
static struct { uint32_t actor; int32_t plan; } jobs[JOBS];
static volatile uint32_t job_count, next_job, all_there, hit_count, at_work;
static struct { uint32_t at, kind; } hits[HITS];
static void look(int32_t p, uint32_t base)
{
    for (; p >= 0; p = plans[p].inherited) {
        const reference *r = references + plans[p].first, *end = r + plans[p].count;
        for (; r < end; ++r) {
            const uint32_t at = base + r->at, held = MEM32(at);
            if (!held) continue;
            if (r->kind == LIST) {
                const int32_t n = (int32_t)MEM32(at + 4);
                for (int32_t i = 0; i < n; ++i) look(r->inner, held + (uint32_t)i * r->stride);
            } else if (dead_actors_has(held)) {
                const uint32_t h = __atomic_fetch_add(&hit_count, 1, __ATOMIC_RELAXED);
                if (h < HITS) { hits[h].at = at; hits[h].kind = r->kind; }
            }
        }
    }
}
static void work(void)
{
    for (;;) {
        const uint32_t whole = __atomic_load_n(&all_there, __ATOMIC_ACQUIRE), count = __atomic_load_n(&job_count, __ATOMIC_ACQUIRE);
        uint32_t from = __atomic_load_n(&next_job, __ATOMIC_RELAXED);
        if (from >= count) { if (whole) return; continue; }
        const uint32_t to = from + 16 < count ? from + 16 : count;
        if (!__atomic_compare_exchange_n(&next_job, &from, to, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) continue;
        for (uint32_t i = from; i < to; ++i) look(jobs[i].plan, jobs[i].actor);
    }
}
#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
static SceUID start = -1;
static int helper(SceSize size, void *arguments)
{
    (void)size; (void)arguments;
    for (;;) {
        if (sceKernelWaitSema(start, 1, NULL) < 0) { sceKernelDelayThread(10000); continue; }
        work();
        __atomic_sub_fetch(&at_work, 1, __ATOMIC_ACQ_REL);
    }
    return 0;
}
static uint32_t call_helpers(void)
{
    static uint32_t helpers, tried;
    if (!tried++) {
        start = sceKernelCreateSema("dead actors", 0, 0, 2, NULL);
        for (int i = 1; start >= 0 && i < 3; ++i) {
            const SceUID id = sceKernelCreateThread("dead actors", helper, 0x10000100, 0x10000, 0, i == 1 ? SCE_KERNEL_CPU_MASK_USER_1 : SCE_KERNEL_CPU_MASK_USER_2, NULL);
            if (id >= 0 && sceKernelStartThread(id, 0, NULL) >= 0) ++helpers;
        }
    }
    if (!helpers) return 0;
    __atomic_store_n(&at_work, helpers, __ATOMIC_RELEASE);
    sceKernelSignalSema(start, (int)helpers);
    return helpers;
}
static void wait_a_little(void) { sceKernelDelayThread(50); }
#else
static uint32_t call_helpers(void) { return 0; }
static void wait_a_little(void) {}
#endif
/* 0: nothing was changed, and it has to be done one by one. */
static int together(uint32_t level)
{
    const uint32_t list = MEM32(level + ACTORS), count = MEM32(level + ACTORS + 4);
    if (count > JOBS || !dead_actors_collect(level)) return 0;
    uint32_t n = 0;
    job_count = next_job = all_there = hit_count = 0;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    call_helpers();
    int known_all = 1;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t actor = MEM32(list + 4 * i);
        if (i + 6 < count) __builtin_prefetch(GPTR(MEM32(list + 4 * (i + 6)) + 0x24));
        if (!actor) continue;
        const int32_t p = plan_of(CLASS(actor));
        if (p < 0) { known_all = 0; continue; }
        jobs[n].actor = actor; jobs[n].plan = p;
        ++n;
        if (!(n & 15)) __atomic_store_n(&job_count, n, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&job_count, n, __ATOMIC_RELEASE);
    __atomic_store_n(&all_there, 1, __ATOMIC_RELEASE);
    work();
    while (__atomic_load_n(&at_work, __ATOMIC_ACQUIRE)) wait_a_little();
#ifdef PHASES                                /* the first few times once more by one alone */
    static uint32_t times;
    if (times++ < 4) {
        const uint32_t found = hit_count;
        hit_count = 0;
        for (uint32_t i = 0; i < n; ++i) look(jobs[i].plan, jobs[i].actor);
        host_log("dead actors: %u looked at together, %u references; alone %u%s\n", (unsigned)n, (unsigned)found, (unsigned)hit_count, found == hit_count ? "" : " WRONG");
    }
#endif
    if (hit_count > HITS) return 0;
    for (uint32_t i = 0; i < hit_count; ++i) if (MEM32(hits[i].at)) clear_one(hits[i].at, hits[i].kind);
    if (!known_all) for (uint32_t i = 0; i < count; ++i) { const uint32_t actor = MEM32(MEM32(level + ACTORS) + 4 * i); if (actor && plan_of(CLASS(actor)) < 0) original_for(actor); }
    return 1;
}
#else
static int together(uint32_t level) { (void)level; return 0; }
#endif

extern int fights_as_before;                /* line_checks.c */
void __wrap_sub_983FD680(void)
{
    const uint32_t level = g_ecx, now = MEM32(g_esp + 4);
    if (dead_actors_original || MEM32(MEM32(EDITOR)) || MEM32(NO_REFERENCES_LISTED) || !ready()) { __real_sub_983FD680(); return; }
    /* The level's list is only put together when somebody has died since: the dead are on a list of their own, the last one first. */
    static uint32_t level_then, dead_then, loads_then;
    if (!now) {
        const uint32_t dead_now = MEM32(level + DELETED_LIST);
        const int as_it_was = !updates_as_before && level_then == level && dead_then == dead_now && loads_then == host_level_loads;
#ifdef P2_SCENE_CHECK_BUILD
        if (as_it_was) {
            uint32_t gone = 0;
            for (uint32_t i = MEM32(level + 0x108); i < MEM32(level + ACTORS + 4); ++i) { const uint32_t a = MEM32(MEM32(level + ACTORS) + 4 * i); gone += !a || (MEM32(a + FLAGS) & DELETED); }
            fast_updates_nobody_died(!gone);
        }
        if (1) {
#else
        if (!as_it_was) {
#endif
            if (!as_it_was) far_ticks_list_changed();
            g_ecx = level;
            guest_call(MEM32(MEM32(level) + COMPACT), 0, NULL, 1);
        }
        if (far_ticks_level() == level) { level_then = level; dead_then = dead_now; loads_then = host_level_loads; }
    }
    uint32_t count = 0;
    for (uint32_t a = MEM32(level + DELETED_LIST); a && count < ENOUGH; a = MEM32(a + NEXT_DELETED)) ++count;
    if (count && (now || count == ENOUGH)) {
        level_then = 0;                     /* the memory of the dead may be another one's soon */
        const int done = !fights_as_before && together(level), mine = done || dead_actors_collect(level);
        for (uint32_t i = 0; !done && i < MEM32(level + ACTORS + 4); ++i) {
            const uint32_t *list = (const uint32_t *)GPTR(MEM32(level + ACTORS)), actor = list[i];
            if (!actor) continue;
#ifdef P2_SCENE_CHECK_BUILD
            if (mine) compare(actor); else original_for(actor);
#else
            const int32_t p = mine ? plan_of(CLASS(actor)) : -1;
            if (p >= 0) follow(p, actor); else original_for(actor);
#endif
        }
#ifdef P2_SCENE_CHECK_BUILD
        host_log("dead actors: %u classes, %u lists, %u places\n", (unsigned)known_count, (unsigned)plan_count, (unsigned)reference_count);
#endif
        for (uint32_t a; (a = MEM32(level + DELETED_LIST)) != 0;) {
            const uint32_t freed = 1, data = MEM32(a + RENDER_DATA);
            MEM32(level + DELETED_LIST) = MEM32(a + NEXT_DELETED);
            if (data) {
                g_ecx = data;
                guest_call(MEM32(MEM32(data) + DESTRUCTOR), 1, &freed, 1);
                MEM32(a + RENDER_DATA) = 0;
            }
            g_ecx = a;
            guest_call(MEM32(MEM32(a) + DESTRUCTOR), 1, &freed, 1);
        }
    }
    g_esp += 8;
}
