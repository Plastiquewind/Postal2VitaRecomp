/* The app on the Vita: starts the game, and writes what went wrong into ux0:data/postal2/log.txt. tools/vita_log.py
 * turns the addresses there into names. */
#include "shim.h"
#include "d3d8.h"
#include "input.h"
#include "phases.h"
#include "sampler.h"
#include "shared_keys.h"
#include "sound.h"
#include "splash.h"
#include <kubridge.h>
#include <malloc.h>
#include <psp2/ctrl.h>
#include <psp2/io/stat.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <psp2/rtc.h>
#include <stdio.h>

#define FOLDER "ux0:data/postal2/"
/* The engine's memory comes from the C library. The rest of the 358 MB: the code, the game's modules, stacks, and what
 * the graphics chip needs in main memory. */
int _newlib_heap_size_user = 260 * 1024 * 1024;
unsigned int sceUserMainThreadStackSize = 4 * 1024 * 1024;

int boot(const char *system);
static uint32_t code_start, code_end;

static void find_code(void)
{
    SceKernelModuleInfo info = {.size = sizeof info};
    SceUID module = sceKernelGetModuleIdByAddr((void *)(uintptr_t)find_code);
    if (module < 0 || sceKernelGetModuleInfo(module, &info) < 0) return;
    code_start = ADDRESS(info.segments[0].vaddr);
    code_end = code_start + info.segments[0].memsz;
    host_log("CODE %08X, %u KB, data %u KB\n", (unsigned)code_start, (unsigned)(info.segments[0].memsz >> 10),
             (unsigned)(info.segments[1].memsz >> 10));
}

static void memory_line(const char *when)
{
    SceKernelFreeMemorySizeInfo left = {.size = sizeof left};
    struct mallinfo heap = mallinfo();
    sceKernelGetFreeMemorySize(&left);
    host_log("%s: free main %d KB, video %d KB, contiguous %d KB; heap taken %u KB, in use %u KB\n", when, left.size_user >> 10,
             left.size_cdram >> 10, left.size_phycont >> 10, (unsigned)heap.arena >> 10, (unsigned)heap.uordblks >> 10);
    host_log("  engine %u KB, at most %u KB; from Windows %u KB; textures %u KB, targets %u KB, buffers %u KB\n",
             (unsigned)host_allocated >> 10, (unsigned)host_allocated_peak >> 10, (unsigned)guest_memory_used >> 10,
             (unsigned)d3d_texture_bytes >> 10, (unsigned)d3d_target_bytes >> 10, (unsigned)d3d_buffer_bytes >> 10);
    shared_report(0);
    sound_report();
}

/* The words on the stack that point after a call: the callers, with some leftovers. */
static void report(uint32_t pc, uint32_t lr, uint32_t sp)
{
    SceKernelThreadInfo thread = {.size = sizeof thread};
    uint32_t end = sceKernelGetThreadInfo(sceKernelGetThreadId(), &thread) < 0 ? sp : ADDRESS(thread.stack) + (uint32_t)thread.stackSize;
    host_log("TRACE %08X %08X", (unsigned)pc, (unsigned)lr);
    int found = 0;
    for (uint32_t at = sp & ~3u; at < end && found < 60; at += 4) {
        uint32_t word = MEM32(at);
        if (word > code_start && word < code_end && (word & 1)) { host_log(" %08X", (unsigned)word); ++found; }
    }
    host_log("\nregisters eax %08X ecx %08X edx %08X ebx %08X esp %08X ebp %08X esi %08X edi %08X, x87 depth %d\n",
             (unsigned)g_eax, (unsigned)g_ecx, (unsigned)g_edx, (unsigned)g_ebx, (unsigned)g_esp, (unsigned)g_ebp, (unsigned)g_esi,
             (unsigned)g_edi, g_fp_top);
    memory_line("memory");
    host_log_sync();
}

void host_trace(void)
{
    uint32_t here;
    report(0, ADDRESS(__builtin_return_address(0)), ADDRESS(&here));
}

_Noreturn static void leave(int code)
{
    host_log_waits = 0;
    host_log_sync();
    files_finish();                         /* a file left open would lose what was written last */
    sceKernelExitProcess(code);
    for (;;) sceKernelDelayThread(1000000);
}

_Noreturn void void_lift_trap(uint32_t address, const char *what)
{
    uint32_t here;
    host_log_waits = 0;
    host_log("TRAP %08X %s\n", (unsigned)address, what);
    report(0, ADDRESS(__builtin_return_address(0)), ADDRESS(&here));
    leave(9);
}

_Noreturn void host_exit(int code)
{
    memory_line("the game ends");
    leave(code);
}

static void on_fault(KuKernelExceptionContext *c)
{
    if (sampler_fault(c)) return;
    static volatile int again;
    if (again++) leave(7);
    const SceUInt32 *r = &c->r0;
    host_log_waits = 0;                     /* from here on each line goes to the card at once */
    host_log("FAULT type %u, status %08X, at address %08X\n", (unsigned)c->exceptionType, (unsigned)c->FSR, (unsigned)c->FAR);
    for (int i = 0; i < 13; ++i) host_log("r%d %08X%s", i, (unsigned)r[i], i == 12 ? "\n" : " ");
    report(c->pc, c->lr, c->sp);
    leave(8);
}

/* Runs beside the game, and writes its log to the card. Keeps the console awake: it goes to standby after minutes without a button, and loading takes that
 * long. Every ten seconds the log gets the time by the clock and by the process, which stands still in standby. */
static volatile uint32_t frames_shown;
extern int gpu_picture_wanted;            /* gxm.c */
void gpu_make_shaders(void);                    /* gxm.c */
static SceUID main_thread;
uint32_t files_progress(void);

/* No frame and no file since the last line: writes where the game's first thread is, from the outermost caller inwards.
 * The innermost entries may be left over from earlier calls. */
static void standstill(void)
{
    SceKernelThreadInfo thread = {.size = sizeof thread};
    if (sceKernelGetThreadInfo(main_thread, &thread) < 0) return;
    uint32_t low = ADDRESS(thread.stack), at = low + (uint32_t)thread.stackSize;
    threads_line();
    host_log("STANDSTILL status %X, waits for %X, id %08X, processor time %u ms\nTRACE %08X", (unsigned)thread.status, (unsigned)thread.waitType, (unsigned)thread.waitId,
             (unsigned)(thread.runClocks / 1000u), 0u);
    for (int found = 0; found < 90 && at > low;) {
        at -= 4;
        uint32_t word = MEM32(at);
        if (word > code_start && word < code_end && (word & 1)) { host_log(" %08X", (unsigned)word); ++found; }
    }
    host_log("\n");
}
static uint32_t shown_so_far(void) { return frames_shown; }
#ifdef PHASES
uint64_t phases_frame_began(void);
/* Where the game is when a frame lasts longer than usual (phases.c). */
static int pauses(SceSize size, void *arguments)
{
    (void)size; (void)arguments;
    uint64_t told = 0;
    for (int left = 40; left;) {
        sceKernelDelayThread(30000);
        const uint64_t began = phases_frame_began();
        if (!began || began == told || host_ticks_us() - began < 380000u) continue;
        told = began; --left;
        host_log("PAUSE\n");
        standstill();
    }
    return 0;
}
#endif
static int watch(SceSize size, void *arguments)
{
    (void)size; (void)arguments;
    host_log_waits = 1;
    for (uint32_t n = 0;; ++n) {
        sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DISABLE_AUTO_SUSPEND);
        sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DISABLE_OLED_OFF);
        if (n % 10 == 0) {
            SceDateTime now;
            char when[60] = "watch";
            if (sceRtcGetCurrentClockLocalTime(&now) >= 0)
                snprintf(when, sizeof when, "watch %02u:%02u:%02u, frame %u", now.hour, now.minute, now.second, (unsigned)frames_shown);
            files_line(when);
            static uint32_t last, still;
            uint32_t now_at = files_progress() + frames_shown;
            still = now_at == last ? still + 1 : 0;
            last = now_at;
            if (still == 2 || still == 4 || still == 12) standstill();
        }
        sceKernelDelayThread(1000000);
        host_log_sync();
        /* tools/vita_remote.py puts this file there to see a picture. */
        if (sceIoRemove(FOLDER "shot.txt") >= 0) gpu_picture_wanted = 2;
#ifdef PHASES
        uint32_t length;
        char *place = (char *)host_read_file(FOLDER "go.txt", &length);
        if (place && sceIoRemove(FOLDER "go.txt") >= 0) {
            char text[100] = "";
            snprintf(text, sizeof text, "%.*s", (int)length, place);
            phases_place(text);
        }
        free(place);
#endif
        if (sceIoRemove(FOLDER "profile.txt") >= 0) {
            SceKernelThreadInfo thread = {.size = sizeof thread};
            if (sceKernelGetThreadInfo(main_thread, &thread) >= 0)
                sampler_run(code_start, code_end, ADDRESS(thread.stack) + (uint32_t)thread.stackSize, shown_so_far);
        }
    }
    return 0;
}

/* Called for each shown frame. START and SELECT together end the game. */
void host_frame(void)
{
    static uint32_t frames, last;
    static uint64_t since;
    uint64_t now = host_ticks_us();
    SceCtrlData pad;
    if (!frames++) since = now;
    frames_shown = frames;
    if (now - since > 10000000u) {
        host_log("frame %u, %u ms a frame\n", (unsigned)frames, (unsigned)((now - since) / 1000 / (frames - last)));
        memory_line("memory");
        since = now; last = frames;
    }
    const uint32_t both = SCE_CTRL_START | SCE_CTRL_SELECT;
    if (sceCtrlPeekBufferPositive(0, &pad, 1) > 0 && (pad.buttons & both) == both) host_exit(0);
}

/* The game keeps the size of its picture when it ends, and in the menu that is the menu's: the next start, and the levels,
 * would have it too. So each start puts the screen's size back. */
static void screen_size(const char *path)
{
    static const struct { const char *name, *value; } sizes[] = {{"\nWindowedViewportX=", "960"}, {"\nWindowedViewportY=", "544"}};
    uint32_t size = 0;
    int changed = 0;
    char *old = (char *)host_read_file(path, &size), *out = old ? malloc(size + 256) : NULL;
    uint32_t from = 0, to = 0;
    while (out && from < size && to < size + 200) {
        int i = 0;
        for (; i < 2; ++i) if (size - from > strlen(sizes[i].name) && !memcmp(old + from, sizes[i].name, strlen(sizes[i].name))) break;
        if (i == 2) { out[to++] = old[from++]; continue; }
        uint32_t name = (uint32_t)strlen(sizes[i].name), end = from + name;
        while (end < size && old[end] >= '0' && old[end] <= '9') ++end;
        changed |= end - from - name != 3 || memcmp(old + from + name, sizes[i].value, 3);
        memcpy(out + to, old + from, name);
        memcpy(out + to + name, sizes[i].value, 3);
        to += name + 3;
        from = end;
    }
    if (changed && from == size) {
        SceUID file = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        if (file >= 0) { sceIoWrite(file, out, to); sceIoClose(file); }
        host_log("the picture's size is 960 x 544 again\n");
    }
    free(out);
    free(old);
}

int main(void)
{
    static char line[300] = "Postal2.exe ";
    uint32_t size = 0;
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir("ux0:data/postal2", 0777);
    host_log("POSTAL 2, built " __DATE__ " " __TIME__ "\n");
    find_code();
    for (SceUInt32 type = 0; type < 3; ++type) {
        int r = kuKernelRegisterExceptionHandler(type, on_fault, NULL, NULL);
        if (r < 0) host_log("no handler for faults of type %u: %08X\n", (unsigned)type, (unsigned)r);
    }
    scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);
    main_thread = sceKernelGetThreadId();
    /* The game has a processor of its own. The renderer's thread is tied to the second one and sound to the third; left to the system, the game was
     * moved to the renderer's processor whenever sound was mixed, and the renderer waited until the game did (docs/SOUND.md). */
    const int tied = sceKernelChangeThreadCpuAffinityMask(main_thread, SCE_KERNEL_CPU_MASK_USER_0);
    if (tied < 0) host_log("the game's thread is not tied to a processor: %08X\n", (unsigned)tied);
#ifdef PHASES
    SceUID pausing = sceKernelCreateThread("pauses", pauses, 0x10000100 - 11, 0x10000, 0, 0, NULL);
    if (pausing >= 0) sceKernelStartThread(pausing, 0, NULL);
#endif
    SceUID watcher = sceKernelCreateThread("watch", watch, 0x10000100 - 10, 0x10000, 0, 0, NULL);
    if (watcher < 0 || sceKernelStartThread(watcher, 0, NULL) < 0) host_log("no thread to keep the console awake: %08X\n", (unsigned)watcher);
    memory_line("at the start");
    host_pad_start();
    splash_show(FOLDER "game/System/Postal2Splash.bmp");
    screen_size(FOLDER "save/System/Postal2.ini");
    gpu_make_shaders();
    /* args.txt: more words for the command line, such as a map's name. */
    char *more = (char *)host_read_file(FOLDER "args.txt", &size);
    if (more) {
        size_t at = strlen(line);
        for (uint32_t i = 0; i < size && more[i] >= ' ' && at < sizeof line - 40; ++i) line[at++] = more[i];
        free(more);
    }
    /* After the words above: the game takes a map only as the first. -norunaway: the engine ends itself when a frame runs a million steps of
     * scripts, and starting a level with many people (LowerParadise3) takes more. */
    strcat(line, " -lazy -norunaway");
    guest_command_line = line;
    host_log("command line: %s\n", line);
    files_init(FOLDER "game", FOLDER "save", line);
    host_exit(boot(FOLDER "system"));
}
