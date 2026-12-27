/* Runs functions of the game's modules on made-up inputs and prints what they did. Built twice: for x86 it calls the
 * original machine code, for ARM the lifted C. tools/difftest.py compares the two outputs.
 *
 * usage: difftest <folder with the images> <file of the module> <list of function addresses> <inputs per function>
 *                 <values on the x87 stack>
 * From input 9 on, half of the pointers are not aligned.
 *
 * A function gets registers, stack arguments and a scratch area filled from a generator seeded with its address, so
 * both builds see the same bytes. Pages of the module's data that a function writes are compared and put back. */
#define _GNU_SOURCE
#include "host.h"
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>

/* Places where tools/tune.py lets the host go first: here it does nothing. */
void scene_objects(void);
void scene_objects(void) {}

#define SCRATCH 0x30000000u
#define SCRATCH_SIZE 0x4000u
#define STACK 0x31000000u
#define STACK_SIZE 0x8000u
#define ENTRY_ESP (STACK + 0x6000u)
#define ARGUMENTS 12

typedef struct { uint32_t eax, ecx, edx, ebx, esi, edi, ebp, esp; uint32_t xmm[8][4]; int depth; double st0; } state_t;

static sigjmp_buf escape;
static char reason[80];

/* ------------------------------------------- the module's data pages */
#define PAGE 4096u
#define DIRTY_MAX 64
#ifdef __i386__
#define IMAGE_PROTECTION (PROT_READ | PROT_EXEC)
#else
#define IMAGE_PROTECTION PROT_READ
#endif
static pe_image image;
static struct { uint32_t address; uint8_t before[PAGE]; } dirty[DIRTY_MAX];
static volatile int dirty_count;

static int writable(uint32_t address)
{
    uint32_t nt = image.base + MEM32(image.base + 0x3C), section = nt + 24 + MEM16(nt + 20);
    for (uint32_t i = 0; i < MEM16(nt + 6); ++i, section += 40)
        if (address - (image.base + MEM32(section + 12)) < MEM32(section + 8)) return MEM32(section + 36) >> 31;
    return 0;
}

/* The first write to a data page: keep a copy and let the write happen. */
static int open_page(uint32_t address)
{
    uint32_t page = address & ~(PAGE - 1);
    if (address - image.base >= image.size || !writable(address) || dirty_count == DIRTY_MAX) return 0;
    for (int i = 0; i < dirty_count; ++i) if (dirty[i].address == page) return 0;
    memcpy(dirty[dirty_count].before, (void *)(uintptr_t)page, PAGE);
    dirty[dirty_count++].address = page;
    return !mprotect((void *)(uintptr_t)page, PAGE, IMAGE_PROTECTION | PROT_WRITE);
}

static void restore_pages(void)
{
    for (int i = 0; i < dirty_count; ++i) {
        memcpy((void *)(uintptr_t)dirty[i].address, dirty[i].before, PAGE);
        mprotect((void *)(uintptr_t)dirty[i].address, PAGE, IMAGE_PROTECTION);
    }
    dirty_count = 0;
}

/* ------------------------------------------------------------- inputs */
static uint64_t seed_state;
static int unaligned, x87_inputs;
static uint32_t next(void)
{
    seed_state += 0x9E3779B97F4A7C15ull;
    uint64_t z = seed_state;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return (uint32_t)((z ^ (z >> 31)) >> 16);
}

static double x87_values[2];

/* What the game's words look like: pointers to more data, small integers, floats, and a few odd ones. */
static uint32_t word(unsigned pointers)
{
    uint32_t r = next(), v = next();
    if (r % 100 < pointers) return SCRATCH + 0x1000 + (v % 0x2000 & (unaligned && (v & 0x10000) ? ~0u : ~3u));
    switch (r >> 8 & 7) {
    case 0: case 1: return v % 17;
    case 2: return (uint32_t)-(int32_t)(v % 9);
    case 3: return v;
    case 4: return 0;
    default: { float f = (float)((int32_t)(v % 20001) - 10000) / ((r >> 16 & 1) ? 16.0f : 1000.0f); uint32_t b; memcpy(&b, &f, 4); return b; }
    }
}

static void prepare(uint32_t function, uint32_t index, state_t *s)
{
    seed_state = (uint64_t)function << 32 | (index * 2654435761u);
    unaligned = index >= 9;
    uint32_t *scratch = (uint32_t *)(uintptr_t)SCRATCH, *stack = (uint32_t *)(uintptr_t)STACK;
    for (uint32_t i = 0; i < SCRATCH_SIZE / 4; ++i) scratch[i] = word(35);
    memset(stack, 0, STACK_SIZE);
    for (uint32_t i = 1; i <= ARGUMENTS; ++i) stack[(ENTRY_ESP - STACK) / 4 + i] = word(50);
    s->eax = word(30); s->ecx = word(90); s->edx = word(40);
    s->ebx = word(40); s->esi = word(60); s->edi = word(60); s->ebp = word(60); s->esp = ENTRY_ESP;
    for (int i = 0; i < 8; ++i) for (int k = 0; k < 4; ++k) s->xmm[i][k] = word(0);
    s->depth = 0; s->st0 = 0;
    for (int i = 0; i < 2; ++i) {
        uint32_t v = next();
        x87_values[i] = (v & 3) ? ((int32_t)(v >> 4 & 0xFFFFF) - 0x80000) / 256.0 : (double)(v >> 2 & 0xFF);
    }
}

#ifdef __i386__
extern char native_return[];
#define RETURN_ADDRESS ((uint32_t)(uintptr_t)native_return)
#else
#define RETURN_ADDRESS RECOMP_RETADDR
#endif
/* The return address differs between the builds, and the stack probe helper leaves it in eax. */
static uint32_t plain(uint32_t v) { return v == RETURN_ADDRESS ? 0xDEAD0000u : v; }

/* Which NaN an invalid operation makes is the processor's choice: x86 sets its sign, ARM does not. The game may store
 * it at any address, so the default ones are looked for at each byte, and others at each word. */
static uint32_t hash(uint32_t from, uint32_t to)
{
    static uint8_t copy[STACK_SIZE];
    static const uint8_t nan4[4] = {0, 0, 0xC0, 0xFF}, nan8[8] = {0, 0, 0, 0, 0, 0, 0xF8, 0xFF};
    uint32_t h = 2166136261u, size = to - from;
    memcpy(copy, (const void *)(uintptr_t)from, size);
    for (uint32_t i = 0; i + 4 <= size; ++i) {
        if (copy[i + 3] == 0xFF && !memcmp(copy + i, nan4, 4)) copy[i + 3] = 0x7F;
        if (i + 8 <= size && copy[i + 7] == 0xFF && !memcmp(copy + i, nan8, 8)) copy[i + 7] = 0x7F;
    }
    for (uint32_t i = 0; i < size; i += 4) {
        uint32_t v;
        memcpy(&v, copy + i, 4);
        v = plain(v);
        if ((v & 0x7F800000u) == 0x7F800000u && (v & 0x7FFFFFu)) v = 0x7FC00000u;
        h = (h ^ v) * 16777619u;
        h ^= h >> 15;
    }
    return h;
}

/* Independent of the order in which pages were first written. */
static uint32_t hash_pages(void)
{
    uint32_t h = 0;
    for (int i = 0; i < dirty_count; ++i) h += (hash(dirty[i].address, dirty[i].address + PAGE) ^ dirty[i].address) * 2654435761u;
    return h;
}

/* --------------------------------------------------------------- run */
static void timer(int us)
{
    struct itimerval t = {{0, 0}, {0, us}};
    setitimer(ITIMER_REAL, &t, NULL);
}

#ifdef __i386__
/* Not static: the assembly below names them. */
uint32_t saved_esp, target;
struct { uint32_t eax, ecx, edx, ebx, esi, edi, ebp, esp; } in, out;
uint8_t fx[512] __attribute__((aligned(16)));
uint16_t windows_cw = 0x027F, host_cw = 0x037F;
uint32_t windows_mxcsr = 0x1F80;
float xmm_in[8][4] __attribute__((aligned(16)));
double x87_in[2];
int x87_count;
void call_native(void);
__asm__(
    ".text\ncall_native:\n"
    "  pushal\n  movl %esp, saved_esp\n"
    "  fninit\n  fldcw windows_cw\n  ldmxcsr windows_mxcsr\n"
    "  cmpl $0, x87_count\n  je 1f\n  fldl x87_in+8\n  fldl x87_in\n1:\n"
    "  movaps xmm_in, %xmm0\n movaps xmm_in+16, %xmm1\n movaps xmm_in+32, %xmm2\n movaps xmm_in+48, %xmm3\n"
    "  movaps xmm_in+64, %xmm4\n movaps xmm_in+80, %xmm5\n movaps xmm_in+96, %xmm6\n movaps xmm_in+112, %xmm7\n"
    "  movl in+0, %eax\n movl in+4, %ecx\n movl in+8, %edx\n movl in+12, %ebx\n"
    "  movl in+16, %esi\n movl in+20, %edi\n movl in+24, %ebp\n movl in+28, %esp\n"
    "  cld\n  jmp *target\n"
    ".globl native_return\nnative_return:\n"
    "  movl %eax, out+0\n movl %ecx, out+4\n movl %edx, out+8\n movl %ebx, out+12\n"
    "  movl %esi, out+16\n movl %edi, out+20\n movl %ebp, out+24\n movl %esp, out+28\n"
    "  fxsave fx\n  fninit\n  fldcw host_cw\n  cld\n  movl saved_esp, %esp\n  popal\n  ret\n");

static void run(uint32_t function, state_t *s)
{
    memcpy(&in, s, sizeof in);
    memcpy(xmm_in, s->xmm, sizeof xmm_in);
    *(uint32_t *)(uintptr_t)s->esp = (uint32_t)(uintptr_t)native_return;
    target = function;
    x87_count = x87_inputs;
    memcpy(x87_in, x87_values, sizeof x87_in);
    timer(200000);
    call_native();
    timer(0);
    memcpy(s, &out, sizeof out);
    memcpy(s->xmm, fx + 160, sizeof s->xmm);
    s->depth = __builtin_popcount(fx[4]);
    if (s->depth) __asm__ volatile("fldt %1; fstpl %0" : "=m"(s->st0) : "m"(*(const char (*)[10])(fx + 32)));
}
uint32_t host_import_address(const char *dll, const char *name, int *ok) { (void)dll; (void)name; *ok = 0; return 0; }
_Noreturn void void_lift_trap(uint32_t a, const char *w) { fprintf(stderr, "%08X %s\n", a, w); abort(); }
#else
static uint32_t loops;
static void on_loop(void)
{
    if (++loops > 40) { snprintf(reason, sizeof reason, "T loop"); siglongjmp(escape, 1); }
}

static void run(uint32_t function, state_t *s)
{
    g_eax = s->eax; g_ecx = s->ecx; g_edx = s->edx; g_ebx = s->ebx;
    g_esi = s->esi; g_edi = s->edi; g_ebp = s->ebp; g_esp = s->esp;
    memcpy(g_xmm, s->xmm, sizeof s->xmm);
    memset(g_st, 0, sizeof g_st); memset(g_st_i64, 0, sizeof g_st_i64); memset(g_mm, 0, sizeof g_mm);
    g_fp_top = x87_inputs;
    if (x87_inputs) memcpy(g_st, x87_values, sizeof x87_values);
    void_fpu_cmp = 1; g_fpu_cw = 0x027F; g_fp_round_mask = g_fp_store_mask = ~0ull; g_mxcsr = 0x1F80;
    g_flag_k = g_flag_a = g_flag_b = g_flag_cf = 0; g_backedges = 0; loops = 0;
    recomp_yield_hook = on_loop;
    host_eh_reset();
    MEM32(s->esp) = RECOMP_RETADDR;
    timer(500000);   /* for loops that never pass a counted backward branch */
    void_resolve(function)();
    timer(0);
    s->eax = g_eax; s->ecx = g_ecx; s->edx = g_edx; s->ebx = g_ebx;
    s->esi = g_esi; s->edi = g_edi; s->ebp = g_ebp; s->esp = g_esp;
    memcpy(s->xmm, g_xmm, sizeof s->xmm);
    s->depth = g_fp_top; s->st0 = s->depth ? g_st[0] : 0;
}
_Noreturn void void_lift_trap(uint32_t address, const char *what)
{
    snprintf(reason, sizeof reason, "X %08X %s", address, what);
    siglongjmp(escape, 1);
}
const host_import host_imports[] = {{0}};
#endif

static void on_signal(int number, siginfo_t *info, void *context)
{
    (void)context;
    uint32_t address = (uint32_t)(uintptr_t)info->si_addr;
    if (number == SIGSEGV && open_page(address)) return;
    if (number == SIGALRM) snprintf(reason, sizeof reason, "T time");
    else {
        int ours = address - SCRATCH < SCRATCH_SIZE || address - STACK < STACK_SIZE || address - image.base < image.size;
        snprintf(reason, sizeof reason, "F %d %08X %s", number, address, ours ? "known" : "wild");
    }
    siglongjmp(escape, 1);
}

int main(int argc, char **argv)
{
    if (argc != 6) return 2;
    x87_inputs = atoi(argv[5]) ? 2 : 0;
    char path[512];
    uint32_t size;
    snprintf(path, sizeof path, "%s/%s", argv[1], argv[2]);
    uint8_t *raw = host_read_file(path, &size);
    int r = raw ? pe_map(&image, argv[2], raw, size) : -9;
    if (r) { fprintf(stderr, "%s: cannot map (%d)\n", path, r); return 3; }
    free(raw);
    mprotect((void *)(uintptr_t)image.base, image.size, IMAGE_PROTECTION);
    if (host_map_fixed(SCRATCH, SCRATCH_SIZE) || host_map_fixed(STACK, STACK_SIZE)) return 4;

    static uint8_t signal_stack[65536];
    stack_t alternate = { .ss_sp = signal_stack, .ss_size = sizeof signal_stack };
    sigaltstack(&alternate, NULL);
    struct sigaction action = { .sa_flags = SA_SIGINFO | SA_ONSTACK };
    action.sa_sigaction = on_signal;
    int signals[] = { SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGTRAP, SIGALRM };
    for (unsigned i = 0; i < sizeof signals / sizeof *signals; ++i) sigaction(signals[i], &action, NULL);

    FILE *list = fopen(argv[3], "r");
    if (!list) return 5;
    static char buffer[1 << 16];
    setvbuf(stdout, buffer, _IOFBF, sizeof buffer);
    unsigned function;
    static state_t s;
    while (fscanf(list, "%x", &function) == 1) {
        for (volatile int index = 0; index < atoi(argv[4]); ++index) {
            prepare(function, (uint32_t)index, &s);
            printf("%08X %d ", function, index);
            if (sigsetjmp(escape, 1)) {
#ifdef __i386__
                __asm__ volatile("fninit; cld");
#endif
                timer(0);
                printf("%s\n", reason);
                restore_pages();
                continue;
            }
            run(function, &s);
            printf("R %08X %08X %08X %08X %08X %08X %08X %08X %d %a %08X%08X%08X%08X %08X %08X %08X\n", plain(s.eax), s.ecx, s.edx,
                s.ebx, s.esi, s.edi, s.ebp, s.esp - ENTRY_ESP, s.depth, s.st0, s.xmm[0][3], s.xmm[0][2], s.xmm[0][1],
                s.xmm[0][0], hash(SCRATCH, SCRATCH + SCRATCH_SIZE), hash(ENTRY_ESP + 4, STACK + STACK_SIZE), hash_pages());
            if (getenv("DUMP")) {      /* for tools/show_difference.py */
                printf("D %d", index);
                for (uint32_t a = SCRATCH; a < SCRATCH + SCRATCH_SIZE; a += 4) printf(" %08X", MEM32(a));
                for (uint32_t a = ENTRY_ESP + 4; a < STACK + STACK_SIZE; a += 4) printf(" %08X", MEM32(a));
                printf("\n");
            }
            restore_pages();
        }
        fflush(stdout);
    }
    return 0;
}
