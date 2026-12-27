/* The platform layer for tests on a PC (32-bit Linux programs, run under WSL). */
#define _GNU_SOURCE
#include "host.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>

void host_log(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
}

uint64_t host_ticks_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

int host_map_fixed(uint32_t address, uint32_t size)
{
    void *want = (void *)(uintptr_t)address;
    void *got = mmap(want, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | 0x100000 /* FIXED_NOREPLACE */, -1, 0);
    if (got == want) return 0;
    if (got != MAP_FAILED) munmap(got, size);
    return -1;
}

void host_protect_readonly(uint32_t address, uint32_t size)
{
    mprotect((void *)(uintptr_t)address, size, PROT_READ);
}

uint8_t *host_read_file(const char *path, uint32_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long length = ftell(f);
    rewind(f);
    uint8_t *data = length > 0 ? malloc((size_t)length) : NULL;
    if (data && fread(data, 1, (size_t)length, f) != (size_t)length) { free(data); data = NULL; }
    fclose(f);
    if (data) *size = (uint32_t)length;
    return data;
}
