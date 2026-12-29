/* The engine's allocator, replaced by the C library's. The engine's own takes memory from Windows in pages of one size
 * class and larger blocks one by one, each at a multiple of 64 KB, which wastes about a tenth of the memory.
 *
 * The engine calls its allocator through the C++ object that Core's GMalloc points to. host_allocator_install gives
 * the object another table; blocks from before that stay with the old one. */
#include "shim.h"
#include "far_ticks.h"
void fast_interpreter_install(void);        /* fast_interpreter.c */
void scene_walk_install(void);              /* scene_walk.c */
#include "phases.h"
#include "second_core.h"
#include "shared_keys.h"
#include <malloc.h>

#define GMALLOC 0x980F000Cu                 /* Core's ?GMalloc@@3PAVFMalloc@@A */
enum { MALLOC, REALLOC, FREE, METHODS = 8 };
static uint32_t original[METHODS], table[METHODS];
uint32_t host_allocated, host_allocated_peak;

static uint32_t count(void *p)
{
    if (!p) return 0;
    const uint32_t now = __atomic_add_fetch(&host_allocated, (uint32_t)malloc_usable_size(p), __ATOMIC_RELAXED);
    if (now > host_allocated_peak) host_allocated_peak = now;
    return ADDRESS(p);
}
#ifdef TOUCH_RECORD                         /* vita/tests/touch.c: a block that is given back counts as written */
void touch_range(const void *p, uint32_t size, int write);
void touch_install(void);
#else
#define touch_range(p, size, write) ((void)0)
#define touch_install() ((void)0)
#endif
static void uncount(uint32_t address)
{
    touch_range(GPTR(address), (uint32_t)malloc_usable_size(GPTR(address)), 1);
    __atomic_sub_fetch(&host_allocated, (uint32_t)malloc_usable_size(GPTR(address)), __ATOMIC_RELAXED);
}

static void failed(uint32_t size)
{
    host_log("out of memory: the engine wants %u bytes, has %u\n", (unsigned)size, (unsigned)host_allocated);
}

static uint32_t allocate(uint32_t size)
{
    /* Zeroed: fresh pages from Windows were, and code may rely on it without knowing. */
    uint32_t p = count(calloc(1, size ? size : 1));
    if (!p) failed(size);
    return p;
}

/* thiscall: the object is in ecx. The last argument of the first two is a name for reports. */
WINAPI_(engine_Malloc, 2) { return allocate(ARG(0)); }

WINAPI_(engine_Free, 1)
{
    uint32_t address = ARG(0);
    if (!address) return 0;
    if (guest_heap_has(address)) return guest_call(original[FREE], 1, &address, 1);
    if (shared_has(address)) { shared_free(address); return 0; }
    uncount(address);
    free(GPTR(address));
    return 0;
}

WINAPI_(engine_Realloc, 3)
{
    uint32_t arguments[3] = {ARG(0), ARG(1), ARG(2)}, address = arguments[0], size = arguments[1];
    if (!address) return size ? allocate(size) : 0;
    if (guest_heap_has(address)) return guest_call(original[REALLOC], 3, arguments, 1);
    if (shared_has(address)) {
        uint32_t had = shared_size(address), fresh = size ? allocate(size) : 0;
        if (size && !fresh) return 0;
        if (fresh) memcpy(GPTR(fresh), GPTR(address), had < size ? had : size);
        shared_free(address);
        return fresh;
    }
    uncount(address);
    if (!size) { free(GPTR(address)); return 0; }
    void *p = realloc(GPTR(address), size);
    if (!p) failed(size);
    return count(p);
}

/* Karma's hash of a pointer is its remainder, as a signed number. Windows gives a program addresses below 2 GB; the Vita's
 * are above, which makes them negative there and the place in the table too. */
#define POINTER_HASH 0x982C9280u            /* in Engine */
WINAPI_(engine_PointerHash, 2) { return ARG(0) % ARG(1); }

void host_allocator_install(void)
{
    static int installed;
    if (installed || !MEM32(GMALLOC)) return;
    uint32_t object = MEM32(GMALLOC);
    int implemented;
    installed = 1;
    host_replace(POINTER_HASH, engine_PointerHash_api_entry);
    far_ticks_install();
    fast_interpreter_install();
    scene_walk_install();
    stale_links_install();
#ifndef TOUCH_RECORD
    second_core_install();
#endif
    phases_install();
    touch_install();
    memcpy(original, GPTR(MEM32(object)), sizeof original);
    memcpy(table, original, sizeof table);
    table[MALLOC] = host_import_address("engine", "engine_Malloc", &implemented);
    table[REALLOC] = host_import_address("engine", "engine_Realloc", &implemented);
    table[FREE] = host_import_address("engine", "engine_Free", &implemented);
    MEM32(object) = ADDRESS(table);
}
