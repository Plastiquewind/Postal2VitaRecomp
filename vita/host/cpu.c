/* The guest CPU's state, call dispatch and the few instructions the lifter leaves to the host.
 * The game's threads take turns with one state. The renderer's thread (second_core.c) has another. */
#include "host.h"
#include <math.h>

/* On a page of its own: sampler_vita.c takes the page away for moments. */
#define CACHE_BITS 14
static host_known cache[1u << CACHE_BITS];
static union { host_processor machine; char page[4096]; } machine_page __attribute__((aligned(4096), used)) = {.machine = {
    .known = cache, .known_bits = CACHE_BITS, .cpu = {
    .r_seg_cs = 0x23, .r_seg_ds = 0x2B, .r_seg_es = 0x2B, .r_seg_fs = 0x53, .r_seg_gs = 0x2B, .r_seg_ss = 0x2B,
    .r_fpu_cw = 0x027F, .r_fp_round_mask = ~0ull, .r_fp_store_mask = ~0ull,     /* what fp_cw_masks gives for 0x027F */
    .r_fpu_cmp = 1, .r_mxcsr = 0x1F80}}};
extern host_processor host_main_processor __attribute__((alias("machine_page")));
extern recomp_cpu_t recomp_machine __attribute__((alias("machine_page")));
ptrdiff_t g_mem_base;
uint32_t g_icall_trace[ICALL_TRACE_SIZE], g_icall_from[ICALL_TRACE_SIZE], g_icall_trace_idx, g_icall_count;
void (*recomp_yield_hook)(void);
volatile int recomp_unaligned_atomic_lock;
__attribute__((constructor(101))) static void first_thread(void) { recomp_cpu_set(&host_main_processor.cpu); }

/* ------------------------------------------------------------ dispatch */

static recomp_func_t lifted(uint32_t va)
{
    uint32_t lo = 0, hi = recomp_dispatch_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (recomp_dispatch_table[mid].address < va) lo = mid + 1; else hi = mid;
    }
    return lo < recomp_dispatch_count && recomp_dispatch_table[lo].address == va ? recomp_dispatch_table[lo].func : NULL;
}

/* Functions of the game that the host does itself, when they are called through a pointer. */
#define REPLACED 160
static struct { uint32_t va; recomp_func_t fn; } replaced[REPLACED];
void host_replace(uint32_t va, recomp_func_t fn)
{
    for (int i = 0; i < REPLACED; ++i) if (!replaced[i].va) { replaced[i].va = va; replaced[i].fn = fn; return; }
    host_log("host_replace: no room for %08X\n", va);
}

#ifdef PHASES
uint32_t resolved, resolved_slowly;         /* by the game's thread: phases.c */
#define COUNT(which) (which += ON_MAIN_PROCESSOR)
#else
#define COUNT(which) ((void)0)
#endif
/* Every function that was called through a pointer. An entry stays as it is once it is there; the first one is no function. */
#define CALLS 16384u
recomp_call_t recomp_calls[CALLS];
static uint32_t calls = 1;
__attribute__((constructor(101))) static void no_function(void) { *(volatile uint32_t *)&recomp_calls[0].va = 1; }     /* volatile: else the whole table goes into the file */

/* Where the entry is, or 0 if there is no more room; the function itself. */
static inline __attribute__((always_inline)) uint32_t entry_of(uint32_t va, recomp_func_t *out)
{
    host_processor *const processor = HOST_PROCESSOR;
    COUNT(resolved);
    const uint32_t first = (va * 0x9E3779B1u) >> (32 - processor->known_bits), last = (1u << processor->known_bits) - 1;
    host_known *slot = processor->known + first;
    if (__builtin_expect(slot->va == va && va, 1)) { *out = recomp_calls[slot->call / sizeof(recomp_call_t)].fn; return slot->call; }
    COUNT(resolved_slowly);
    for (uint32_t i = 1; i < 8 && slot->va; ++i) {
        slot = processor->known + ((first + i) & last);
        if (slot->va == va && va) { *out = recomp_calls[slot->call / sizeof(recomp_call_t)].fn; return slot->call; }
    }
    recomp_func_t fn = NULL;
    for (int i = 0; i < REPLACED && replaced[i].va && !fn; ++i) if (replaced[i].va == va) fn = replaced[i].fn;
    if (!fn) fn = lifted(va);
    if (!fn) fn = host_import_function(va);
    if (!fn) void_lift_trap(va, va == RECOMP_RETADDR ? "return marker used as a call target"
                                                     : "call target is neither lifted nor an import");
    *out = fn;
    const uint32_t at = __atomic_fetch_add(&calls, 1, __ATOMIC_RELAXED);
    if (at >= CALLS) {
        __atomic_store_n(&calls, CALLS, __ATOMIC_RELAXED);
        static int told;
        if (!told++) host_log("calls: no room for %08X\n", (unsigned)va);
        return 0;
    }
    recomp_calls[at] = (recomp_call_t){va, fn};
    __atomic_thread_fence(__ATOMIC_SEQ_CST);        /* the other thread sees the entry before any word that leads to it */
    *slot = (host_known){va, at * (uint32_t)sizeof(recomp_call_t)};
    return slot->call;
}

#ifdef PHASES
/* The old way for a while, to compare: no entry fits, so each call looks its target up. The places keep what they remember. */
static int memory_off;
void calls_memory(int on)
{
    static uint32_t kept[CALLS], count;
    if (on == !memory_off) return;
    memory_off = !on;
    if (!on) {
        count = calls < CALLS ? calls : CALLS;
        for (uint32_t i = 1; i < count; ++i) { kept[i] = recomp_calls[i].va; recomp_calls[i].va = 1; }
    } else for (uint32_t i = 1; i < count; ++i) recomp_calls[i].va = kept[i];
}
#endif

recomp_func_t void_resolve(uint32_t va)
{
    recomp_func_t fn;
    entry_of(va, &fn);
    return fn;
}

/* For a place in the code (RECOMP_RESOLVE in recomp_types.h) that called something else last. */
recomp_func_t void_resolve_at(uint32_t *site, uint32_t va)
{
#ifdef PHASES
    if (memory_off) return void_resolve(va);
#endif
    recomp_func_t fn;
    __atomic_store_n(site, entry_of(va, &fn), __ATOMIC_RELAXED);
    return fn;
}

/* The shared model's own way, which nothing here uses. */
recomp_func_t void_resolve_site(recomp_icache_t *site, uint32_t va) { (void)site; return void_resolve(va); }

/* ----------------------------------------------------------- instructions */
/* An Intel processor with MMX, SSE and SSE2: the MSVC runtime needs SSE2, and the game's 3DNow! code (never
 * lifted) is only used on AMD ones. */
void void_cpuid(uint32_t leaf, uint32_t subleaf)
{
    (void)subleaf;
    g_eax = g_ebx = g_ecx = g_edx = 0;
    if (leaf == 0) { g_eax = 1; g_ebx = 0x756E6547u; g_edx = 0x49656E69u; g_ecx = 0x6C65746Eu; }
    else if (leaf == 1) { g_eax = 0x000006B1u; g_ebx = 0x00010000u; g_edx = 0x0783A97Fu; }
    else if (leaf == 0x80000000u) g_eax = 0x80000000u;
}

#ifdef P2_TRIAL
uint32_t clock_readings;                    /* by the game's thread: second_core.c */
uint64_t void_rdtsc(void) { clock_readings += ON_MAIN_PROCESSOR; return host_ticks_us() * 1000u; }
#else
uint64_t void_rdtsc(void) { return host_ticks_us() * 1000u; }   /* a 1 GHz counter */
#endif

uint64_t void_cmpxchg8b(uint32_t address, uint64_t expected, uint64_t replacement, uint32_t instruction)
{
    (void)instruction;
    uint64_t old;
    memcpy(&old, GPTR(address), 8);
    uint64_t value = old == expected ? replacement : old;
    memcpy(GPTR(address), &value, 8);
    return old;
}

void void_fpu_clear_exceptions(uint32_t address)
{
    if (void_fpu_cmp >= 0x10000 && void_fpu_cmp <= 0x1FFFF) void_fpu_cmp &= ~0x80FF;
    else if (void_fpu_cmp < -1 || void_fpu_cmp > 2) void_lift_trap(address, "invalid x87 status at fnclex");
}

/* fprem / fprem1 on doubles. IEEE fmod and remainder are exact, so the result is the processor's; the low three
 * quotient bits go to C0, C3 and C1. A gap of 64 or more binary orders is reduced in steps, with C2 set. */
void void_fpu_remainder(uint32_t address, int nearest)
{
    if (g_fp_top < 2 || g_fp_top > 8) void_lift_trap(address, "fprem without two operands");
    double x = g_st[0], y = g_st[1], result;
    uint32_t status = 0;
    int ex, ey;
    g_st_i64[0] = 0;
    if (isnan(x) || isnan(y) || isinf(x) || y == 0.0) { g_st[0] = NAN; void_fpu_cmp = 0x10000; return; }
    if (isinf(y) || x == 0.0) { void_fpu_cmp = 0x10000; return; }
    frexp(x, &ex);
    frexp(y, &ey);
    if (ex - ey >= 64) {
        result = fmod(x, ldexp(y, ex - ey - 32));
        status = 0x0400;
    } else {
        double truncated = fmod(x, y), wide = isinf(8.0 * y) ? x : fmod(x, 8.0 * y);
        uint32_t quotient = (uint32_t)nearbyint(fabs((wide - truncated) / y)) & 7u;
        result = truncated;
        if (nearest) {
            result = remainder(x, y);
            if (result != truncated) quotient = (quotient + 1) & 7u;
        }
        status = (quotient & 1u ? 0x0200u : 0) | (quotient & 2u ? 0x4000u : 0) | (quotient & 4u ? 0x0100u : 0);
    }
    g_st[0] = result;
    void_fpu_cmp = (int)(0x10000u | status);
}

/* ------------------------------------------------- C++ exception frames */
#define eh_frames (HOST_PROCESSOR->frames)

void recomp_eh_push(recomp_ehframe_t *f) { f->prev = eh_frames; eh_frames = f; }

void recomp_eh_pop(recomp_ehframe_t *f)
{
    for (recomp_ehframe_t *p = eh_frames; p; p = p->prev)
        if (p == f) { eh_frames = f->prev; return; }
}

recomp_ehframe_t *host_eh_frames(void) { return eh_frames; }
void host_eh_reset(void) { eh_frames = NULL; }
void host_eh_set(recomp_ehframe_t *frame) { eh_frames = frame; }
