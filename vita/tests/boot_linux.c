/* Runs the game in a 32-bit ARM Linux process. tools/boot.py builds and starts it and names the functions in reports.
 * usage: boot <rebased modules> <the game's folder> <data folder> [command line] */
#define _GNU_SOURCE
#include "shim.h"
#include "shared_keys.h"
#include "picture_size.h"
uint32_t newlib_taken(void);            /* newlib_heap.c */
#include <signal.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <ucontext.h>
#include <unistd.h>

int boot(const char *system);
extern char __executable_start, etext;

/* The words on the native stack that point after a call: the callers, with some leftovers. boot.py adds names. */
static void report(uint32_t pc, uint32_t lr, const uint32_t *sp)
{
    uint32_t low = ADDRESS(&__executable_start), high = ADDRESS(&etext);
    fprintf(stderr, "TRACE %08X %08X", (unsigned)pc, (unsigned)lr);
    for (int i = 0, found = 0; i < 20000 && found < 60; ++i) {
        unsigned char resident;
        if (((uint32_t)(uintptr_t)(sp + i) & 0xFFF) == 0 && mincore((void *)(sp + i), 0x1000, &resident)) break;
        if (sp[i] > low && sp[i] < high && (sp[i] & 1)) { fprintf(stderr, " %08X", (unsigned)sp[i]); ++found; }
    }
    fprintf(stderr, "\nregisters eax %08X ecx %08X edx %08X ebx %08X esp %08X ebp %08X esi %08X edi %08X, x87 depth %d\n",
            g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi, g_fp_top);
    fprintf(stderr, "memory %u KB now, %u KB at most, and %u KB from Windows\n", host_allocated / 1024,
            host_allocated_peak / 1024, guest_memory_used / 1024);
    fflush(NULL);
}

void host_trace(void)
{
    uint32_t here;
    report(0, ADDRESS(__builtin_return_address(0)), &here);
}

_Noreturn void void_lift_trap(uint32_t address, const char *what)
{
    fprintf(stderr, "TRAP %08X %s\n", (unsigned)address, what);
    uint32_t here;
    report(0, ADDRESS(__builtin_return_address(0)), &here);
    _exit(9);
}

static void write_samples(void);
int __llvm_profile_write_file(void) __attribute__((weak));     /* there in a build of tools/record.py */
_Noreturn void host_exit(int code)
{
    write_samples();
    shared_report(1);
    fprintf(stderr, "heap as on the Vita: %u KB taken\n", newlib_taken() >> 10);
    fprintf(stderr, "memory %u KB now, %u KB at most, and %u KB from Windows\n", host_allocated / 1024,
            host_allocated_peak / 1024, guest_memory_used / 1024);
    if (__llvm_profile_write_file) fprintf(stderr, "RECORD written: %d\n", __llvm_profile_write_file());
    fflush(NULL);
    _exit(code);
}

static void on_fault(int signal, siginfo_t *info, void *context)
{
    const mcontext_t *m = &((ucontext_t *)context)->uc_mcontext;
    if (signal == SIGTERM) fprintf(stderr, "stopped by the time limit\n");
    else fprintf(stderr, "FAULT signal %d at address %08X\n", signal, (unsigned)ADDRESS(info->si_addr));
    fprintf(stderr, "at %08X, called from %08X; on the stack", (unsigned)m->arm_pc, (unsigned)m->arm_lr);     /* for llvm-symbolizer */
    for (uint32_t i = 0, n = 0; i < 400 && n < 24; ++i) {
        const uint32_t v = ((const uint32_t *)(uintptr_t)m->arm_sp)[i];
        if ((v & 1) && v > ADDRESS(&__executable_start) && v < ADDRESS(&etext)) { fprintf(stderr, " %08X", (unsigned)v); ++n; }
    }
    fputc('\n', stderr);
    report(m->arm_pc, m->arm_lr, (const uint32_t *)(uintptr_t)m->arm_sp);
    _exit(8);
}

/* The Vita's memory for programs lies above 2 GB, where an address is negative as a signed number. Filling what is free
 * below puts the heap of this process there too, up to the game's modules. P2_LOW leaves it below, as on Windows. */
static void heap_above_2gb(void)
{
    for (uint32_t at = 0x10000000u; at < 0x84000000u; at += 0x40000u)
        mmap((void *)(uintptr_t)at, 0x40000u, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | 0x100000 /* FIXED_NOREPLACE */, -1, 0);
}

/* P2_SAMPLE=FILE: notes every few milliseconds of processor time where the program is. boot.py counts them by function. */
static uint32_t samples[1 << 18];
static volatile uint32_t sample_count;
static void on_sample(int signal, siginfo_t *info, void *context)
{
    (void)signal; (void)info;
    const mcontext_t *m = &((ucontext_t *)context)->uc_mcontext;
    uint32_t n = __atomic_fetch_add(&sample_count, 1, __ATOMIC_RELAXED);
    if (n < sizeof samples / 4) samples[n] = m->arm_pc;
}
static void start_samples(void)
{
    if (!getenv("P2_SAMPLE")) return;
    struct sigaction action = {.sa_sigaction = on_sample, .sa_flags = SA_SIGINFO | SA_RESTART | SA_ONSTACK};
    const struct itimerval every = {{0, 2000}, {0, 2000}};
    sigaction(SIGPROF, &action, NULL);
    setitimer(ITIMER_PROF, &every, NULL);
}
static void write_samples(void)
{
    const char *path = getenv("P2_SAMPLE");
    FILE *f = path ? fopen(path, "wb") : NULL;
    if (!f) return;
    fwrite(samples, 4, sample_count < sizeof samples / 4 ? sample_count : sizeof samples / 4, f);
    fclose(f);
}

int main(int argc, char **argv)
{
    if (!getenv("P2_LOW")) heap_above_2gb();
    static uint8_t other_stack[0x10000];
    if (argc < 4) return 2;
    stack_t stack = {.ss_sp = other_stack, .ss_size = sizeof other_stack};
    struct sigaction action = {.sa_sigaction = on_fault, .sa_flags = SA_SIGINFO | SA_ONSTACK};
    sigaltstack(&stack, NULL);
    const int signals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTERM};
    for (unsigned i = 0; i < sizeof signals / sizeof *signals; ++i) sigaction(signals[i], &action, NULL);
    files_init(argv[2], argv[3], argc > 4 ? argv[4] : "");
    picture_size_start(argv[3]);
    start_samples();
    if (argc > 4) guest_command_line = argv[4];
    host_exit(boot(argv[1]));
}
