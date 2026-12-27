/* Vita Port Probe: a toolchain test that also measures what the port needs to know. It writes its results to
 * ux0:data/portprobe/log.txt before it touches the GPU, so they survive a missing libshacccg.suprx.
 *
 *   1. free memory as the system reports it, and what can really be allocated;
 *   2. speed of integer, float and memory work on one core, and on three;
 *   3. a spinning triangle through vitaGL's fixed-function path, with the frame rate in the log.
 *
 *   4. after START: memory at the fixed address the game's modules were lifted for. This needs the kubridge plugin
 *      and comes last, because it may close the app when the plugin is missing. */
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <psp2/ctrl.h>
#include <psp2/io/devctl.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <kubridge.h>
#include <vitaGL.h>

/* Keep newlib's heap small: the allocation test below wants everything else. */
int _newlib_heap_size_user = 8 * 1024 * 1024;

#define MB (1024 * 1024)
#define BENCH_WORDS (2 * MB / 4)

static SceUID log_file = -1;

static void say(const char *format, ...)
{
    char line[256];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(line, sizeof line, format, args);
    va_end(args);
    if (n >= (int)sizeof line) n = sizeof line - 1;
    if (n > 0 && log_file >= 0) sceIoWrite(log_file, line, n);
}

static void report_free(const char *when)
{
    SceKernelFreeMemorySizeInfo info = { .size = sizeof info };
    int r = sceKernelGetFreeMemorySize(&info);
    if (r < 0) { say("free memory (%s): error %08X\n", when, r); return; }
    say("free memory (%s): main %.1f MB, cdram %.1f MB, phycont %.1f MB\n", when,
        info.size_user / (float)MB, info.size_cdram / (float)MB, info.size_phycont / (float)MB);
}

/* What the port needs besides memory: the storage, the shader compiler and the plugins. Only reads. */
static void report_system(void)
{
    static const char *const devices[] = {"ux0:", "ur0:", "uma0:", "imc0:", "xmc0:"};
    static const char *const files[] = {"ur0:data/libshacccg.suprx", "ur0:data/external/libshacccg.suprx", "ur0:tai/kubridge.skprx",
                                        "ux0:tai/kubridge.skprx", "ur0:tai/fd_fix.skprx", "ur0:tai/CapUnlocker.skprx"};
    static const char *const configs[] = {"ur0:tai/config.txt", "ux0:tai/config.txt"};
    SceKernelSystemSwVersion version;
    memset(&version, 0, sizeof version);
    version.size = sizeof version;
    int r = sceKernelGetSystemSwVersion(&version);
    say("firmware %s (%08X), model %08X\n", r < 0 ? "?" : version.versionString, r, sceKernelGetModel());
    for (unsigned i = 0; i < sizeof devices / sizeof *devices; ++i) {
        SceIoDevInfo info;
        memset(&info, 0, sizeof info);
        r = sceIoDevctl(devices[i], 0x3001, NULL, 0, &info, sizeof info);
        if (r < 0) say("storage %s none (%08X)\n", devices[i], r);
        else say("storage %s %u MB, %u MB free\n", devices[i], (unsigned)(info.max_size / MB), (unsigned)(info.free_size / MB));
    }
    for (unsigned i = 0; i < sizeof files / sizeof *files; ++i) {
        SceIoStat stat;
        r = sceIoGetstat(files[i], &stat);
        if (r < 0) say("file %s missing (%08X)\n", files[i], r);
        else say("file %s %u bytes\n", files[i], (unsigned)stat.st_size);
    }
    for (unsigned i = 0; i < 2; ++i) {
        static char text[8192];
        SceUID f = sceIoOpen(configs[i], SCE_O_RDONLY, 0);
        if (f < 0) { say("plugins %s missing (%08X)\n", configs[i], f); continue; }
        int n = sceIoRead(f, text, sizeof text);
        sceIoClose(f);
        say("plugins %s:\n", configs[i]);
        if (n > 0 && log_file >= 0) sceIoWrite(log_file, text, n);
        say("\n--- end of plugins\n");
    }
}

/* Allocate blocks of falling size until nothing more fits, write to each, then free them all. */
static void probe_type(const char *name, SceKernelMemBlockType type, const unsigned *steps, int count)
{
    static SceUID blocks[512];
    int used = 0;
    unsigned total = 0, largest = 0;
    for (int i = 0; i < count; ++i) {
        while (used < 512) {
            SceUID id = sceKernelAllocMemBlock("probe", type, steps[i], NULL);
            if (id < 0) break;
            void *base = NULL;
            if (sceKernelGetMemBlockBase(id, &base) >= 0 && base) {
                *(volatile uint32_t *)base = 0x50524F42u;
                *(volatile uint32_t *)((char *)base + steps[i] - 4) = 0x50524F42u;
            }
            blocks[used++] = id;
            total += steps[i];
            if (steps[i] > largest) largest = steps[i];
        }
    }
    while (used) sceKernelFreeMemBlock(blocks[--used]);
    say("allocatable %s: %.2f MB in total, largest block tried that fits %.2f MB\n", name, total / (float)MB,
        largest / (float)MB);
}

typedef struct { uint32_t *memory; volatile uint32_t sink; volatile float fsink; uint32_t us[3]; } bench_t;

/* Shapes that matter for recompiled code: dependent integer work with branches, scalar float, memory writes. */
static void bench(bench_t *b)
{
    uint64_t t0 = sceKernelGetProcessTimeWide();
    uint32_t x = 1, sum = 0;
    for (int i = 0; i < 10000000; ++i) {
        x = x * 1664525u + 1013904223u;
        if (x & 0x10000u) sum += x >> 7; else sum ^= x;
    }
    b->sink = sum;
    uint64_t t1 = sceKernelGetProcessTimeWide();
    volatile float seed = 1.0001f;
    float a = seed, f = 0.5f;
    for (int i = 0; i < 10000000; ++i) f = f * a - (f * f) * 0.0001f + 0.00001f;
    b->fsink = f;
    uint64_t t2 = sceKernelGetProcessTimeWide();
    for (int pass = 0; pass < 32; ++pass) memset(b->memory, pass, BENCH_WORDS * 4);
    b->sink += b->memory[b->sink % BENCH_WORDS];
    uint64_t t3 = sceKernelGetProcessTimeWide();
    b->us[0] = (uint32_t)(t1 - t0);
    b->us[1] = (uint32_t)(t2 - t1);
    b->us[2] = (uint32_t)(t3 - t2);
}

static int bench_thread(SceSize size, void *argument)
{
    (void)size;
    bench(*(bench_t **)argument);
    return 0;
}

static void run_benches(void)
{
    static bench_t results[3];
    static const int cores[3] = { SCE_KERNEL_CPU_MASK_USER_0, SCE_KERNEL_CPU_MASK_USER_1, SCE_KERNEL_CPU_MASK_USER_2 };
    SceUID memory = sceKernelAllocMemBlock("bench", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, 3 * BENCH_WORDS * 4, NULL);
    void *base = NULL;
    if (memory < 0 || sceKernelGetMemBlockBase(memory, &base) < 0) { say("bench: no memory (%08X)\n", memory); return; }
    for (int i = 0; i < 3; ++i) results[i].memory = (uint32_t *)base + i * BENCH_WORDS;

    for (int threads = 1; threads <= 3; threads += 2) {
        SceUID ids[3];
        for (int i = 0; i < threads; ++i) {
            bench_t *argument = &results[i];
            ids[i] = sceKernelCreateThread("bench", bench_thread, 0x10000100, 0x10000, 0, cores[i], NULL);
            if (ids[i] < 0) { say("bench: thread %d failed (%08X)\n", i, ids[i]); continue; }
            sceKernelStartThread(ids[i], sizeof argument, &argument);
        }
        for (int i = 0; i < threads; ++i) {
            if (ids[i] < 0) continue;
            sceKernelWaitThreadEnd(ids[i], NULL, NULL);
            sceKernelDeleteThread(ids[i]);
            say("bench %d thread(s), core %d: integer %u us, float %u us (10M rounds each), fill %.0f MB/s\n", threads, i,
                (unsigned)results[i].us[0], (unsigned)results[i].us[1],
                results[i].us[2] ? 64.0f * 1e6f / results[i].us[2] : 0.0f);
        }
    }
    sceKernelFreeMemBlock(memory);
}

static void draw_loop(void)
{
    static const GLfloat corners[] = { 0.0f, 0.7f, 0.0f, -0.7f, -0.5f, 0.0f, 0.7f, -0.5f, 0.0f };
    static const GLfloat colors[] = { 1, 0.6f, 0.1f, 1, 0.1f, 0.6f, 1, 1, 0.3f, 0.9f, 0.4f, 1 };
    glClearColor(0.05f, 0.05f, 0.08f, 1.0f);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrthof(-960.0f / 544.0f, 960.0f / 544.0f, -1, 1, -2, 2);
    glMatrixMode(GL_MODELVIEW);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);

    uint64_t since = sceKernelGetProcessTimeWide();
    int frames = 0, reports = 0;
    float angle = 0;
    for (;;) {
        SceCtrlData pad;
        memset(&pad, 0, sizeof pad);
        sceCtrlPeekBufferPositive(0, &pad, 1);
        if (pad.buttons & SCE_CTRL_START) return;
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glLoadIdentity();
        glRotatef(angle, 0, 0, 1);
        glVertexPointer(3, GL_FLOAT, 0, corners);
        glColorPointer(4, GL_FLOAT, 0, colors);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        vglSwapBuffers(GL_FALSE);
        angle += 1.0f;
        ++frames;
        uint64_t now = sceKernelGetProcessTimeWide();
        if (now - since >= 5000000) {
            if (reports++ < 12) say("drawing: %.1f fps\n", frames * 1e6 / (double)(now - since));
            if (reports == 1) report_free("while drawing");
            since = now;
            frames = 0;
        }
    }
}

static void probe_fixed_address(void)
{
    const uint32_t address = 0x98000000u, size = 0xD10000u;
    SceKernelAllocMemBlockKernelOpt option;
    memset(&option, 0, sizeof option);
    option.size = sizeof option;
    option.attr = 1;            /* field_C holds the address */
    option.field_C = address;
    say("trying 13 MB at %08X (the app closes here if kubridge is not installed)\n", (unsigned)address);
    SceUID block = kuKernelAllocMemBlock("fixed", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, size, &option);
    void *base = NULL;
    if (block >= 0) sceKernelGetMemBlockBase(block, &base);
    say("fixed address: result %08X, base %08X\n", (unsigned)block, (unsigned)(uintptr_t)base);
    if (base) {
        ((volatile uint32_t *)base)[0] = 1;
        ((volatile uint32_t *)base)[size / 4 - 1] = 1;
        say("fixed address: written at both ends\n");
    }
}

int main(void)
{
    static const unsigned main_steps[] = { 64 * MB, 16 * MB, 4 * MB, MB, 64 * 1024 };
    static const unsigned gpu_steps[] = { 64 * MB, 16 * MB, 4 * MB, MB, 256 * 1024 };
    static const unsigned phycont_steps[] = { 16 * MB, 4 * MB, MB };

    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir("ux0:data/portprobe", 0777);
    log_file = sceIoOpen("ux0:data/portprobe/log.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    say("Vita Port Probe, built " __DATE__ " " __TIME__ "\n");

    report_system();

    scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);
    say("clocks: cpu %d, bus %d, gpu %d MHz\n", scePowerGetArmClockFrequency(), scePowerGetBusClockFrequency(),
        scePowerGetGpuClockFrequency());

    report_free("at start");
    probe_type("main", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, main_steps, 5);
    probe_type("cdram", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, gpu_steps, 5);
    probe_type("phycont", SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_RW, phycont_steps, 3);
    run_benches();

    say("starting vitaGL (needs ur0:data/libshacccg.suprx)\n");
    vglInitExtended(0, 960, 544, 16 * MB, SCE_GXM_MULTISAMPLE_NONE);
    say("vitaGL started: %s / %s\n", (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION));
    draw_loop();
    say("closed with START\n");
    probe_fixed_address();
    say("done\n");
    if (log_file >= 0) sceIoClose(log_file);
    sceKernelExitProcess(0);
    return 0;
}
