/* Where the mixed sound goes: the console's speakers, or on the PC a file (P2_SOUND names it) at the pace of a sound card. */
#include "host.h"
#include "sound.h"
#include "shim.h"
#include <stdlib.h>
#include <string.h>

#ifdef __vita__
#include "sampler.h"
#include <psp2/audioout.h>
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>

/* About 42 MB of main memory are free beside the game's heap in a level (docs/MEMORY.md), but only 18 while the game starts and blocks.c reads
 * ahead. So the memory comes in pieces, each when the ones before are full: sounds have needed one or two so far, and the shader
 * compiler (gxm.c) wants 20 MB when a shader is missing. A large sound has a block of its own and gives it back: a film's is one sound,
 * 17 MB for the intro. */
#define PIECE (8u * 1024u * 1024u)
#define PIECES 3
#define LARGE (PIECE / 4)
#define LARGE_ONES 4
static struct { void *base; SceUID id; } large[LARGE_ONES];
static void *large_new(uint32_t size)
{
    int at = 0;
    while (at < LARGE_ONES && large[at].base) ++at;
    if (at == LARGE_ONES) return NULL;
    const SceUID id = sceKernelAllocMemBlock("sound", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, (size + 4095u) & ~4095u, NULL);
    if (id < 0) return NULL;
    if (sceKernelGetMemBlockBase(id, &large[at].base) < 0) { large[at].base = NULL; sceKernelFreeMemBlock(id); return NULL; }
    large[at].id = id;
    return large[at].base;
}

static struct { uint8_t *base; SceClibMspace space; } pieces[PIECES];
void *sound_memory(uint32_t size)           /* only the game's thread asks */
{
    static int failed;
    if (size > LARGE) return large_new(size);
    for (int i = 0; i < PIECES; ++i) {
        if (!pieces[i].space) {
            void *base = NULL;
            const SceUID id = sceKernelAllocMemBlock("sound", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, PIECE, NULL);
            if (id < 0 || sceKernelGetMemBlockBase(id, &base) < 0) {
                if (!failed++) host_log("sound: no memory for piece %d now (%08X)\n", i, (unsigned)id);
                return NULL;                /* the next call asks again */
            }
            pieces[i].base = base;
            pieces[i].space = sceClibMspaceCreate(base, PIECE);
            host_log("sound: piece %d of memory\n", i);
            if (!pieces[i].space) return NULL;
        }
        void *p = sceClibMspaceMalloc(pieces[i].space, size);
        if (p) return p;
    }
    return NULL;
}
void sound_memory_free(void *p)
{
    for (int i = 0; p && i < LARGE_ONES; ++i)
        if (large[i].base == p) { large[i].base = NULL; sceKernelFreeMemBlock(large[i].id); return; }
    for (int i = 0; p && i < PIECES; ++i)
        if (pieces[i].space && (uint32_t)((uint8_t *)p - pieces[i].base) < PIECE) { sceClibMspaceFree(pieces[i].space, p); return; }
}

/* The long waits are those of the threads here, which sleep while the profiler runs (sampler_vita.c). */
void sound_wait(uint32_t microseconds) { do sceKernelDelayThread(microseconds); while (microseconds >= 20000 && sampler_on); }

/* The fourth processor belongs to the system. The plugin CapUnlocker lets programs use it; then all threads of sound run there, and the third has
 * more time for the helpers of the game. Without the plugin they run on the third. A thread that is tried there says whether it works. */
static int where_am_i(SceSize size, void *arguments) { (void)size; (void)arguments; return sceKernelGetCpuId(); }
static int sound_core(void)
{
    static int mask;
    if (mask) return mask;
    mask = SCE_KERNEL_CPU_MASK_USER_2;
    if (guest_command_line && strstr(guest_command_line, "-threecores")) return mask;
    int core = -1, r = sceKernelCreateThread("fourth core", where_am_i, 0x10000100 - 30, 0x1000, 0, SCE_KERNEL_CPU_MASK_SYSTEM, NULL);
    if (r >= 0) {
        const SceUID id = r;
        SceUInt timeout = 200000;
        r = sceKernelStartThread(id, 0, NULL);
        if (r >= 0) r = sceKernelWaitThreadEnd(id, &core, &timeout);
        if (r >= 0 && core == 3) mask = SCE_KERNEL_CPU_MASK_SYSTEM;
        sceKernelDeleteThread(id);
    }
    host_log("sound: on the %s processor (%08X, %d)\n", mask == SCE_KERNEL_CPU_MASK_SYSTEM ? "fourth" : "third", (unsigned)r, core);
    return mask;
}
#ifdef PHASES
static SceUID threads[8];
static volatile int on_third;
static struct { uint32_t times, us, most, over_1, over_5; } waited[2];
void sound_lock_waited(uint32_t us)
{
    if (sceKernelGetCpuId()) return;        /* only the game's thread is on the first */
    const int k = on_third || sound_core() != SCE_KERNEL_CPU_MASK_SYSTEM;
    ++waited[k].times; waited[k].us += us; waited[k].over_1 += us >= 1000; waited[k].over_5 += us >= 5000;
    if (us > waited[k].most) waited[k].most = us;
}
void sound_core_third(int third)            /* the trial in phases.c */
{
    if (sound_core() != SCE_KERNEL_CPU_MASK_SYSTEM || third == on_third) return;
    for (int i = 0; i < 8; ++i) {
        const int r = threads[i] > 0 ? sceKernelChangeThreadCpuAffinityMask(threads[i], third ? SCE_KERNEL_CPU_MASK_USER_2 : SCE_KERNEL_CPU_MASK_SYSTEM) : 0;
        if (r < 0) host_log("sound: a thread stays where it is: %08X\n", (unsigned)r);
    }
    on_third = third;
}
#endif

static int enter(SceSize size, void *arguments) { (void)size; (*(void (**)(void))arguments)(); return 0; }
int sound_thread(const char *name, void (*run)(void), int above)
{
    /* The system takes at most 32 above or below the usual priority. */
    SceUID id = sceKernelCreateThread(name, enter, 0x10000100 - (above ? 30 : 2), 0x10000, 0, sound_core(), NULL);
    if (id >= 0 && sceKernelStartThread(id, sizeof run, &run) >= 0) {
#ifdef PHASES
        for (int i = 0; i < 8; ++i) if (!threads[i]) { threads[i] = id; break; }
#endif
        return 1;
    }
    host_log("sound: no thread %s (%08X)\n", name, (unsigned)id);
    return 0;
}

static int port;
static void play(void)
{
    static int16_t mixed[2][SOUND_FRAMES * 2] __attribute__((aligned(64)));
    for (int i = 0;; i ^= 1) {
        if (sampler_on) sound_wait(20000);
#ifdef PHASES
        /* how long a mix takes on each processor, with what comes between; later than the 23 ms of a buffer it is heard as a gap */
        static struct { uint32_t times, us, most, late; } core[4];
        static uint32_t rounds;
        const uint64_t began = host_ticks_us();
#endif
        sound_mix(mixed[i]);
#ifdef PHASES
        const uint32_t took = (uint32_t)(host_ticks_us() - began);
        const int c = sceKernelGetCpuId() & 3;
        ++core[c].times; core[c].us += took;
        if (took > core[c].most) core[c].most = took;
        core[c].late += took > SOUND_FRAMES * 1000000ull / SOUND_RATE;
        if (++rounds % 430 == 0) {
            for (int k = 0; k < 4; ++k) if (core[k].times)
                host_log("MIX on core %d: %u times, %u us, at most %u, %u late\n", k, (unsigned)core[k].times, (unsigned)(core[k].us / core[k].times), (unsigned)core[k].most, (unsigned)core[k].late);
            memset(core, 0, sizeof core);
            for (int k = 0; k < 2; ++k)
                host_log("LOCK sound on the %s: the game waited %u times, %u us in all, at most %u, %u over 1 ms, %u over 5 ms\n", k ? "third" : "fourth", (unsigned)waited[k].times,
                         (unsigned)waited[k].us, (unsigned)waited[k].most, (unsigned)waited[k].over_1, (unsigned)waited[k].over_5);
            memset(waited, 0, sizeof waited);
        }
#endif
        if (sceAudioOutOutput(port, mixed[i]) < 0) sound_wait(20000);      /* waits until the buffer before has been played */
    }
}
int sound_out_start(void)
{
    port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, SOUND_FRAMES, SOUND_RATE, SCE_AUDIO_OUT_MODE_STEREO);
    if (port < 0) { host_log("sound: no output (%08X)\n", (unsigned)port); return 0; }
    /* -silent: the same work, but nothing is heard. For measurements, above all at night. */
    const int loud = guest_command_line && strstr(guest_command_line, "-silent") ? 0 : SCE_AUDIO_VOLUME_0DB;
    int volume[2] = {loud, loud};
    sceAudioOutSetVolume(port, SCE_AUDIO_VOLUME_FLAG_L_CH | SCE_AUDIO_VOLUME_FLAG_R_CH, volume);
    return sound_thread("sound", play, 1);
}

#else
#include <malloc.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>

static uint32_t used;
void *sound_memory(uint32_t size)
{
    static uint32_t limit;
    if (!limit) { const char *mb = getenv("P2_SOUND_MB"); limit = (uint32_t)((mb ? atof(mb) : 24) * 1048576); }
    if (used + size > limit) return NULL;
    uint32_t *p = malloc(size + 16);
    if (!p) return NULL;
    *p = size;
    used += size;
    return p + 4;
}
void sound_memory_free(void *p) { if (p) { uint32_t *start = (uint32_t *)p - 4; used -= *start; free(start); } }
void sound_wait(uint32_t microseconds) { usleep(microseconds); }
static void *enter(void *run)
{
    sigset_t end;                           /* the time limit's report is about the stack of the game's thread */
    sigemptyset(&end);
    sigaddset(&end, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &end, NULL);
    ((void (*)(void))run)();
    return NULL;
}
int sound_thread(const char *name, void (*run)(void), int above)
{
    pthread_t id;
    (void)name; (void)above;
    return !pthread_create(&id, NULL, enter, (void *)run) && !pthread_detach(id);
}
static void play(void)
{
    static int16_t mixed[SOUND_FRAMES * 2];
    const char *name = getenv("P2_SOUND");
    FILE *out = name && *name ? fopen(name, "wb") : NULL;
    const uint64_t began = host_ticks_us();
    for (uint64_t n = 1;; ++n) {
        sound_mix(mixed);
        if (out) { fwrite(mixed, 1, sizeof mixed, out); fflush(out); }
        const uint64_t due = began + n * SOUND_FRAMES * 1000000 / SOUND_RATE, now = host_ticks_us();
        if (due > now) usleep((useconds_t)(due - now));
        if (n % 400 == 0) sound_report();
    }
}
int sound_out_start(void) { return sound_thread("sound", play, 1); }
#endif
