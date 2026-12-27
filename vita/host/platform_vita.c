/* The platform layer for the PS Vita. Memory at a chosen address needs the kubridge plugin. */
#include "host.h"
#include <kubridge.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LOG_PATH "ux0:data/postal2/log.txt"

static SceUID log_file = -1;
static uint64_t log_synced;
void host_log_sync(void)
{
    log_synced = host_ticks_us();
    if (log_file >= 0) sceIoSyncByFd(log_file, 0);
}

#ifdef PHASES
uint32_t host_log_us, host_log_lines;        /* phases.c */
#endif
void host_log(const char *format, ...)
{
#ifdef PHASES
    const uint64_t began = host_ticks_us();
#endif
    static SceUID file = -1;
    char line[512];
    va_list args;
    va_start(args, format);
    int length = vsnprintf(line, sizeof line, format, args);
    va_end(args);
    if (length <= 0) return;
    if (length >= (int)sizeof line) length = sizeof line - 1;
    if (file < 0) {                         /* the logs of the two runs before stay */
        sceIoRemove(LOG_PATH ".2");
        sceIoRename(LOG_PATH ".1", LOG_PATH ".2");
        sceIoRename(LOG_PATH, LOG_PATH ".1");
    }
    if (file < 0) file = sceIoOpen(LOG_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (file < 0) return;
    sceIoWrite(file, line, (SceSize)length);
    /* The last lines matter most when the console hangs, but writing them through to the card takes a while each time. */
    log_file = file;
    /* A thread of its own does it every second (watch in vita_main.c); this is for the time before that runs. */
    if (host_ticks_us() - log_synced > 5000000u) host_log_sync();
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
