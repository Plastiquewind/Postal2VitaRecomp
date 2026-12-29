"""Writes build/runtime/recomp_types.h: the shared ARM64 machine model of android-win32-d3d9-host, changed for a
32-bit ARM process in which a guest address is a native address. The shared repository is only read.

Every change must match exactly once, so an update of the shared header that moves one of them stops the build here.
"""
import os
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUNTIME = Path(os.environ.get("ANDROID_HOST_RUNTIME", "C:/AndroidPorts/android-win32-d3d9-host/runtime"))
OUT = ROOT / "build/runtime"

CHANGES = (
    # The guard against other CPUs, and NEON on 32-bit ARM too.
    ("#if defined(_MSC_VER) || !defined(__aarch64__)", "#if !defined(__arm__)"),
    ('#error "This header is the ARM64 runtime model; x86 builds use native/recomp_types.h"',
     '#error "This header is the 32-bit ARM runtime model"'),
    ("#if defined(__aarch64__)\n#include <arm_neon.h>", "#if defined(__ARM_NEON)\n#include <arm_neon.h>"),
    # Guest addresses are native addresses.
    ("#define VOID_GUEST_BASE 0x2000000000ull", "#define VOID_GUEST_BASE 0u"),
    # The time stamp counter comes from the host (vita/host/cpu.c).
    ('    uint64_t ticks, freq = __atomic_load_n(&void_counter_hz, __ATOMIC_ACQUIRE);\n'
     '    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(ticks));\n'
     '    if (__builtin_expect(!freq, 0)) freq = void_counter_frequency();\n'
     '    return freq ? (uint64_t)(((unsigned __int128)ticks * 3400000000u) / freq) : ticks;\n',
     '    uint64_t void_rdtsc(void);\n    return void_rdtsc();\n'),
    # x86 reads a float at any address; vldr, ldrd and ldm fault on 32-bit ARM unless it is a multiple of 4. Telling
    # the compiler that guest data has no alignment makes it load such values through a core register. The stack
    # (SMEM) is always aligned. RECOMP_ALIGNED_DATA brings the faster loads back, to measure what this costs.
    ("#define MEM16(addr)  (*(RECOMP_MEM_QUAL uint16_t *)RECOMP_MEM_ADDR(addr))\n"
     "#define MEM32(addr)  (*(RECOMP_MEM_QUAL uint32_t *)RECOMP_MEM_ADDR(addr))\n"
     "#define MEM64(addr)  (*(RECOMP_MEM_QUAL uint64_t *)RECOMP_MEM_ADDR(addr))\n"
     "#define MEMF(addr)   (*(RECOMP_MEM_QUAL float    *)RECOMP_MEM_ADDR(addr))\n"
     "#define MEMD(addr)   (*(RECOMP_MEM_QUAL double   *)RECOMP_MEM_ADDR(addr))\n",
     "#ifdef RECOMP_ALIGNED_DATA\n#define RECOMP_ANY\n#else\n#define RECOMP_ANY __attribute__((aligned(1)))\n#endif\n"
     "typedef uint16_t RECOMP_ANY guest_u16;\ntypedef uint32_t RECOMP_ANY guest_u32;\n"
     "typedef uint64_t RECOMP_ANY guest_u64;\ntypedef float RECOMP_ANY guest_f32;\n"
     "typedef double RECOMP_ANY guest_f64;\n"
     "#define MEM16(addr)  (*(RECOMP_MEM_QUAL guest_u16 *)RECOMP_MEM_ADDR(addr))\n"
     "#define MEM32(addr)  (*(RECOMP_MEM_QUAL guest_u32 *)RECOMP_MEM_ADDR(addr))\n"
     "#define MEM64(addr)  (*(RECOMP_MEM_QUAL guest_u64 *)RECOMP_MEM_ADDR(addr))\n"
     "#define MEMF(addr)   (*(RECOMP_MEM_QUAL guest_f32 *)RECOMP_MEM_ADDR(addr))\n"
     "#define MEMD(addr)   (*(RECOMP_MEM_QUAL guest_f64 *)RECOMP_MEM_ADDR(addr))\n"),
    # newlib has no _setjmp; its setjmp does not save the signal mask either.
    ("    if (_setjmp(_ehf.jb))", "    if (RECOMP_SETJMP(_ehf.jb))"),
    ("#include <setjmp.h>\n",
     "#include <setjmp.h>\n#ifdef __vita__\n#define RECOMP_SETJMP setjmp\n#else\n#define RECOMP_SETJMP _setjmp\n#endif\n"),
    # All registers in one block per thread. Its address is in the thread register that programs may write (TPIDRURW),
    # which the Vita keeps for each thread: reading it takes one cycle more than a constant address.
    ("#if defined(RECOMP_THREADED) && defined(__aarch64__) && !defined(RECOMP_CPU_SLOT_OFF)", "#if defined(__arm__)"),
    ('#ifndef RECOMP_X87_WINDOW\n#error "RECOMP_CPU_SLOT keeps the x87 window (RECOMP_X87_WINDOW)"\n#endif\n', ""),
    ("    double r_st_win[RECOMP_X87_SLOTS];\n    int64_t r_st_i64_win[RECOMP_X87_SLOTS];\n} recomp_cpu_t;\n"
     "VOID_HIDDEN recomp_cpu_t *recomp_cpu_create(void);\n",
     "    double r_st[8];\n    int64_t r_st_i64[8];\n} recomp_cpu_t;\nextern VOID_HIDDEN recomp_cpu_t recomp_machine;\n"),
    ('    recomp_cpu_t *cpu;\n'
     '    __asm__("mrs %0, tpidr_el0\\n\\tldur %0, [%0, #%c1]" : "=r"(cpu) : "i"(RECOMP_CPU_TP_SLOT * 8));\n', ""),
    ("    __builtin_assume(cpu != 0);\n#else\n"
     "    if (__builtin_expect(cpu == 0, 0)) cpu = recomp_cpu_create();\n#endif\n    return cpu;\n",
     "#endif\n    recomp_cpu_t *cpu;\n    __asm__(\"mrc p15, 0, %0, c13, c0, 2\" : \"=r\"(cpu));\n    __builtin_assume(cpu != 0);\n    return cpu;\n"),
    ("#define g_eax (recomp_cpu()->r_eax)\n",
     "static inline void recomp_cpu_set(recomp_cpu_t *cpu) { __asm__ volatile(\"mcr p15, 0, %0, c13, c0, 2\" :: \"r\"(cpu) : \"memory\"); }\n"
     "#define g_eax (recomp_cpu()->r_eax)\n"),
    # Pushing and popping move the whole x87 stack, 16 values of 8 bytes. A function that gives a number finds it empty, and then there is nothing to move.
    ("static inline void fp_push_impl(double* st, int* top, double val) {\n",
     "static inline __attribute__((always_inline)) void fp_push_impl(double* st, int* top, double val) {\n"
     "    if (__builtin_expect(*top == 0, 1)) { st[0] = val; g_st_i64[0] = 0; *top = 1; return; }\n"),
    ("static inline double fp_pop_impl(double* st, int* top) {\n    double val = st[0];\n",
     "static inline __attribute__((always_inline)) double fp_pop_impl(double* st, int* top) {\n    double val = st[0];\n"
     "    if (__builtin_expect(*top == 1, 1)) { *top = 0; return val; }\n"),
    # An entry within one cache line.
    ("    recomp_func_t fn;\n} recomp_icache_t;\n", "    recomp_func_t fn;\n} __attribute__((aligned(16))) recomp_icache_t;\n"),
    # A place that calls through a pointer, in the functions that tune.py chooses (RECOMP_RESOLVE_SITE), remembers what it called last, as the place of an entry in recomp_calls (cpu.c). An
    # entry never changes once it is there and the place is one word, so both threads may use and change it at any time. The check is in
    # a function of its own: the recorded counts of the calling function stay valid.
    ("#define RECOMP_RESOLVE(va) RECOMP_RESOLVE_PLAIN(va)\n",
     "typedef struct { uint32_t va; recomp_func_t fn; } recomp_call_t;\n"
     "extern VOID_HIDDEN recomp_call_t recomp_calls[];\n"
     "recomp_func_t void_resolve_at(uint32_t *site, uint32_t va);\n"
     "static inline __attribute__((always_inline)) recomp_func_t recomp_resolve_at(uint32_t *site, uint32_t va)\n{\n"
     "    const recomp_call_t *const call = (const recomp_call_t *)((const char *)recomp_calls + __atomic_load_n(site, __ATOMIC_RELAXED));\n"
     "    if (__builtin_expect(call->va == va, 1)) return call->fn;\n"
     "    return void_resolve_at(site, va);\n}\n"
     "#define RECOMP_RESOLVE RECOMP_RESOLVE_PLAIN\n"
     "#ifdef RECOMP_PLAIN_LOOKUP\n#define RECOMP_RESOLVE_SITE(va) RECOMP_RESOLVE_PLAIN(va)\n#else\n"
     "#define RECOMP_RESOLVE_SITE(va) ({ static uint32_t _site; recomp_resolve_at(&_site, (va)); })\n#endif\n"),
    ("#define g_st_win (recomp_cpu()->r_st_win)\n#define g_st_i64_win (recomp_cpu()->r_st_i64_win)\n",
     "#define g_st (recomp_cpu()->r_st)\n#define g_st_i64 (recomp_cpu()->r_st_i64)\n"),
    ("extern VOID_HIDDEN RECOMP_TLS double   g_st[8];\n", ""),
    ("extern VOID_HIDDEN RECOMP_TLS int64_t g_st_i64[8];\n", ""),
)


# A lifted function that calls _setjmp3 has to be the one that sets the native landing pad; vita/host/eh.c does the rest.
SETJMP = """#pragma once
#include <setjmp.h>
__attribute__((weak)) void *host_setjmp(uint32_t guest_buffer);
#define RECOMP_GUEST_SETJMP() do { \\
    RECOMP_FLAGS_OUT(); \\
    RECOMP_REGS_OUT(); \\
    (void)RECOMP_SETJMP(*(jmp_buf *)host_setjmp(MEM32(g_esp))); \\
    RECOMP_REGS_IN(); \\
} while(0)
"""


def write():
    text = (RUNTIME / "recomp_types.h").read_text(encoding="utf-8")
    for old, new in CHANGES:
        if text.count(old) != 1:
            raise SystemExit(f"recomp_types.h: expected once, found {text.count(old)} times: {old[:70]!r}")
        text = text.replace(old, new)
    OUT.mkdir(parents=True, exist_ok=True)
    target = OUT / "recomp_types.h"
    if not target.exists() or target.read_text(encoding="utf-8") != text:
        target.write_text(text, encoding="utf-8")
    target = OUT / "guest_setjmp.h"
    if not target.exists() or target.read_text(encoding="utf-8") != SETJMP:
        target.write_text(SETJMP, encoding="utf-8")
    return OUT


if __name__ == "__main__":
    print(write())
