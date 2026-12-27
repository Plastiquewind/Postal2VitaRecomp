/* The game's threads. The lifted code keeps the processor's registers in global variables, so one thread runs at a
 * time: whoever holds the turn. A thread gives it up while it sleeps, while it waits for a critical section, and
 * after many loops when others wait (recomp_yield_hook). Turns are handed out in the order they were asked for. */
#include "shim.h"
#include <pthread.h>
#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#else
#include <errno.h>
#include <semaphore.h>
#include <unistd.h>
#endif

typedef struct {
    uint32_t registers[8], flags[4], fs, exception[2], tls[64];
    double st[8];
    int64_t st_i64[8];
    int fp_top, fpu_cmp;
    uint16_t fpu_cw;
    uint64_t round_mask, store_mask, mm[8];
    xmm_t xmm[8];
    recomp_ehframe_t *frames;
    uint32_t id;
} machine;

static uint32_t current = 1001;            /* Windows' id of the running thread */
static uint32_t next_ticket = 1, served;   /* the first thread starts with ticket 0 */

/* Each ticket waits at the semaphore of its number, so a turn that is given before the other thread waits is not lost.
 * There were a mutex and a condition variable here; on the Vita the game stood still at random moments with them. */
#define SEATS 16                            /* more than the game has threads */
#ifdef __vita__
static SceUID seat[SEATS];
static void make_seat(int i) { seat[i] = sceKernelCreateSema("turn", 0, 0, 100, NULL); }
static void sit(int i) { while (sceKernelWaitSema(seat[i], 1, NULL) < 0) sceKernelDelayThread(1000); }
static void call(int i) { sceKernelSignalSema(seat[i], 1); }
static void pause_for(uint32_t microseconds) { sceKernelDelayThread(microseconds); }
#else
static sem_t seat[SEATS];
static void make_seat(int i) { sem_init(&seat[i], 0, 0); }
static void sit(int i) { while (sem_wait(&seat[i]) && errno == EINTR); }
static void call(int i) { sem_post(&seat[i]); }
static void pause_for(uint32_t microseconds) { usleep(microseconds); }
#endif
__attribute__((constructor)) static void make_seats(void) { for (int i = 0; i < SEATS; ++i) make_seat(i); }

void threads_line(void)
{
    host_log("threads: %u runs, turn %u, tickets up to %u\n", (unsigned)current, (unsigned)served, (unsigned)next_ticket);
}

static void save(machine *m)
{
    const uint32_t r[8] = {g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi};
    const uint32_t f[4] = {g_flag_k, g_flag_a, g_flag_b, g_flag_cf};
    memcpy(m->registers, r, sizeof r);
    memcpy(m->flags, f, sizeof f);
    memcpy(m->exception, host_exception, sizeof host_exception);
    memcpy(m->tls, guest_tls, sizeof guest_tls);
    memcpy(m->st, g_st, sizeof g_st);
    memcpy(m->st_i64, g_st_i64, sizeof g_st_i64);
    memcpy(m->mm, g_mm, sizeof g_mm);
    memcpy(m->xmm, g_xmm, sizeof g_xmm);
    m->fs = g_fs_base; m->fp_top = g_fp_top; m->fpu_cmp = void_fpu_cmp; m->fpu_cw = g_fpu_cw;
    m->round_mask = g_fp_round_mask; m->store_mask = g_fp_store_mask;
    m->frames = host_eh_frames();
    m->id = current;
}

static void restore(const machine *m)
{
    const uint32_t *r = m->registers, *f = m->flags;
    g_eax = r[0]; g_ecx = r[1]; g_edx = r[2]; g_ebx = r[3]; g_esp = r[4]; g_ebp = r[5]; g_esi = r[6]; g_edi = r[7];
    g_flag_k = f[0]; g_flag_a = f[1]; g_flag_b = f[2]; g_flag_cf = f[3];
    memcpy(host_exception, m->exception, sizeof host_exception);
    memcpy(guest_tls, m->tls, sizeof guest_tls);
    memcpy(g_st, m->st, sizeof g_st);
    memcpy(g_st_i64, m->st_i64, sizeof g_st_i64);
    memcpy(g_mm, m->mm, sizeof g_mm);
    memcpy(g_xmm, m->xmm, sizeof g_xmm);
    g_fs_base = m->fs; g_fp_top = m->fp_top; void_fpu_cmp = m->fpu_cmp; g_fpu_cw = m->fpu_cw;
    g_fp_round_mask = m->round_mask; g_fp_store_mask = m->store_mask;
    host_eh_set(m->frames);
    current = m->id;
}

static void take_turn(void)
{
    sit((int)(__atomic_fetch_add(&next_ticket, 1, __ATOMIC_SEQ_CST) % SEATS));
}

static void give_turn(void)
{
    call((int)(__atomic_add_fetch(&served, 1, __ATOMIC_SEQ_CST) % SEATS));
}

/* Lets the others run for this long, or for one turn. */
static void rest(uint32_t microseconds)
{
    machine mine;
    save(&mine);
    give_turn();
    if (microseconds) pause_for(microseconds);
    take_turn();
    restore(&mine);
}

static void yield(void)
{
    if (!ON_MAIN_PROCESSOR) return;         /* the renderer's thread takes no turns */
    if (__atomic_load_n(&next_ticket, __ATOMIC_RELAXED) - __atomic_load_n(&served, __ATOMIC_RELAXED) > 1) rest(0);
}

WINAPI_(Sleep, 1) { if (ON_MAIN_PROCESSOR) rest(ARG(0) * 1000u); return 0; }

/* ------------------------------------------------------- critical sections */
/* RTL_CRITICAL_SECTION: count at 8, owner at 12. */
static uint32_t clear_section(void) { memset(ARGP(void, 0), 0, 24); return 0; }
WINAPI_(InitializeCriticalSection, 1) { return clear_section(); }
WINAPI_(InitializeCriticalSectionAndSpinCount, 2) { clear_section(); return 1; }
WINAPI_(DeleteCriticalSection, 1) { return clear_section(); }
WINAPI_(EnterCriticalSection, 1)
{
    uint32_t section = ARG(0);
    while (MEM32(section + 8) && MEM32(section + 12) != current) rest(200);
    MEM32(section + 12) = current;
    ++MEM32(section + 8);
    return 0;
}
WINAPI_(LeaveCriticalSection, 1)
{
    uint32_t section = ARG(0);
    if (MEM32(section + 8) && !--MEM32(section + 8)) MEM32(section + 12) = 0;
    return 0;
}

/* ----------------------------------------------------------------- threads */
WINAPI_(GetCurrentThreadId, 0) { return current; }

typedef struct { uint32_t function, parameter, id; } start_of;
#define THREAD_STACK 0x40000u
static __thread jmp_buf *leave;

uint32_t guest_thread_block(uint32_t stack_size, uint32_t id)
{
    uint32_t stack = guest_reserve(stack_size);
    if (!stack) void_lift_trap(id, "no memory for a thread's stack");
    uint32_t block = stack + stack_size - 0x1000;
    MEM32(block) = 0xFFFFFFFFu;
    MEM32(block + 4) = block;
    MEM32(block + 8) = stack;
    MEM32(block + 0x18) = block;
    MEM32(block + 0x20) = 1000;
    MEM32(block + 0x24) = id;
    MEM32(block + 0x2C) = block + 0x800;
    MEM32(block + 0x30) = block + 0x400;
    return block;
}

static __attribute__((noinline)) void *run(void *p)
{
    start_of start = *(start_of *)p;
    jmp_buf end;
    machine fresh;
    free(p);
    memset(&fresh, 0, sizeof fresh);
    take_turn();
    const uint32_t block = guest_thread_block(THREAD_STACK, start.id), stack = MEM32(block + 8);
    fresh.fs = block;
    fresh.registers[4] = block - 64;
    fresh.fpu_cw = 0x027F;
    fresh.round_mask = fresh.store_mask = ~0ull;
    fresh.fpu_cmp = 1;
    fresh.id = start.id;
    restore(&fresh);
    leave = &end;
    if (!setjmp(end)) guest_call(start.function, 1, &start.parameter, 1);
    guest_release(stack);
    host_log("thread %u ended\n", (unsigned)start.id);
    give_turn();
    return NULL;
}

static void *with_processor(void *p) { recomp_cpu_set(&host_main_processor.cpu); return run(p); }

WINAPI_(ExitThread, 1)
{
    if (!leave) host_exit((int)ARG(0));
    longjmp(*leave, 1);
}

WINAPI_(CreateThread, 6)
{
    static uint32_t last_id = 1001;
    const pe_image *program = guest_module_at(guest_module(NULL));
    uint32_t function = ARG(2), id = ++last_id;
    if (ARG(5)) MEM32(ARG(5)) = id;
    if (program && function - program->base < program->size) {
        host_log("the splash window's thread does not run\n");
        return host_other_handle();
    }
    start_of *start = malloc(sizeof *start);
    pthread_t thread;
    pthread_attr_t attributes;
    *start = (start_of){function, ARG(3), id};
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, 0x80000);
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    recomp_yield_hook = yield;
    if (pthread_create(&thread, &attributes, with_processor, start)) { free(start); guest_last_error = 8; return 0; }
    host_log("thread %u starts at %08X\n", (unsigned)id, (unsigned)function);
    return host_other_handle();
}
