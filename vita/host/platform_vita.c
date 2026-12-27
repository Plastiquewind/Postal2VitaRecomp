/* The platform layer for the PS Vita. Memory at a chosen address needs the kubridge plugin. */
#include "host.h"
#include <kubridge.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LOG_PATH "ux0:data/postal2/log.txt"

/* Lines wait in memory. Once the program runs, only its watching thread (vita_main.c) writes them to the card, every second: a write waits up to
 * 50 ms while the card is busy, and in the game's own thread that was a stutter. Before that, and when the program ends or crashes,
 * they are written at once. */
#define WAITING (256u * 1024u)
static char waiting[WAITING];
static volatile uint32_t put, taken;        /* bytes so far */
static volatile int text_lock, file_lock;
int host_log_waits;                         /* set by the watching thread when it runs */

/* A thread that was stopped by a crash may hold a lock for good, so nobody waits forever. */
static int lock(volatile int *l)
{
    for (int i = 0; i < 2000; ++i) {
        if (!__atomic_exchange_n(l, 1, __ATOMIC_ACQUIRE)) return 1;
        sceKernelDelayThread(i < 20 ? 10 : 100);
    }
    return 0;
}
static void unlock(volatile int *l) { __atomic_store_n(l, 0, __ATOMIC_RELEASE); }

static SceUID log_file = -1;
static void write_waiting(void)
{
    const int mine = lock(&file_lock);
    if (log_file < 0) {                     /* the logs of the two runs before stay */
        sceIoRemove(LOG_PATH ".2");
        sceIoRename(LOG_PATH ".1", LOG_PATH ".2");
        sceIoRename(LOG_PATH, LOG_PATH ".1");
        log_file = sceIoOpen(LOG_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    }
    for (uint32_t end = __atomic_load_n(&put, __ATOMIC_ACQUIRE); taken != end;) {
        const uint32_t at = taken % WAITING, all = end - taken, size = all < WAITING - at ? all : WAITING - at;
        if (log_file >= 0) sceIoWrite(log_file, waiting + at, size);
        __atomic_store_n(&taken, taken + size, __ATOMIC_RELEASE);
    }
    if (mine) unlock(&file_lock);
}

void host_log_sync(void)
{
    write_waiting();
    if (log_file >= 0) sceIoSyncByFd(log_file, 0);      /* the last lines matter most when the console hangs */
}

#ifdef PHASES
uint32_t host_log_us, host_log_lines;        /* phases.c */
#endif
void host_log(const char *format, ...)
{
#ifdef PHASES
    const uint64_t began = host_ticks_us();
#endif
    char line[512];
    va_list args;
    va_start(args, format);
    int length = vsnprintf(line, sizeof line, format, args);
    va_end(args);
    if (length <= 0) return;
    if (length >= (int)sizeof line) length = sizeof line - 1;
    if (put - taken > WAITING - 2 * sizeof line) write_waiting();
    const int mine = lock(&text_lock);
    const uint32_t from = put;
    for (int i = 0; i < length; ++i) waiting[(from + (uint32_t)i) % WAITING] = line[i];
    __atomic_store_n(&put, from + (uint32_t)length, __ATOMIC_RELEASE);
    if (mine) unlock(&text_lock);
    if (!host_log_waits) write_waiting();
#ifdef PHASES
    host_log_us += (uint32_t)(host_ticks_us() - began); ++host_log_lines;
#endif
}

uint64_t host_ticks_us(void) { return sceKernelGetProcessTimeWide(); }

int host_map_fixed(uint32_t address, uint32_t size)
{
    SceKernelAllocMemBlockKernelOpt option;
    memset(&option, 0, sizeof option);
    option.size = sizeof option;
    option.attr = 1;            /* field_C holds the address */
    option.field_C = address;
    size = (size + 0xFFFu) & ~0xFFFu;
    SceUID block = kuKernelAllocMemBlock("guest", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, size, &option);
    void *base = NULL;
    if (block < 0) { host_log("no memory at %08X (%u bytes): %08X\n", (unsigned)address, (unsigned)size, (unsigned)block); return -1; }
    if (sceKernelGetMemBlockBase(block, &base) < 0 || (uint32_t)(uintptr_t)base != address) {
        sceKernelFreeMemBlock(block);
        return -1;
    }
    memset(base, 0, size);
    return 0;
}

/* Only tests need it: the game's own data must stay writable. */
void host_protect_readonly(uint32_t address, uint32_t size) { (void)address; (void)size; }

uint8_t *host_read_file(const char *path, uint32_t *size)
{
    SceUID file = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (file < 0) return NULL;
    SceOff length = sceIoLseek(file, 0, SCE_SEEK_END);
    sceIoLseek(file, 0, SCE_SEEK_SET);
    uint8_t *data = length > 0 && length < 0x10000000 ? malloc((size_t)length) : NULL;
    uint32_t done = 0;
    while (data && done < length) {
        int n = sceIoRead(file, data + done, (SceSize)(length - done));
        if (n <= 0) { free(data); data = NULL; break; }
        done += (uint32_t)n;
    }
    sceIoClose(file);
    if (data) *size = done;
    return data;
}
