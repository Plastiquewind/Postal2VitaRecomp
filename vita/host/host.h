/* The Vita host: what lifted code and the parts of the host share. A guest address is a native address. */
#ifndef P2_HOST_H
#define P2_HOST_H

#include "recomp_types.h"
#include <stdint.h>

/* ---- platform (platform_linux.c for tests on a PC, platform_vita.c) */
void host_log(const char *format, ...) __attribute__((format(printf, 1, 2)));
extern int host_log_waits;                     /* lines wait in memory for the next host_log_sync (Vita) */
void host_log_sync(void);                      /* writes the log through to the card (Vita) */
uint64_t host_ticks_us(void);
/* Memory at exactly this address, readable and writable, zeroed. 0 on success. */
int host_map_fixed(uint32_t address, uint32_t size);
void host_protect_readonly(uint32_t address, uint32_t size);
/* The whole file in malloc'ed memory, or NULL. */
uint8_t *host_read_file(const char *path, uint32_t *size);

/* ---- the guest processor (cpu.c). Threads that take turns (threads.c) share one; the renderer's thread (second_core.c) has
 * its own. A thread that runs lifted code calls recomp_cpu_set first, in a function that does nothing else with it. */
typedef struct { uint32_t va, call; } host_known;  /* call: in bytes from the start of recomp_calls */
typedef struct {
    recomp_cpu_t cpu;                      /* first: recomp_cpu() is the address of the whole */
    recomp_ehframe_t *frames;
    host_known *known;                     /* functions found before, 1 << known_bits */
    uint32_t known_bits;
} host_processor;
extern host_processor host_main_processor;
#define HOST_PROCESSOR ((host_processor *)recomp_cpu())
#define ON_MAIN_PROCESSOR (recomp_cpu() == &host_main_processor.cpu)

/* ---- called for a guest event the lift cannot continue from. Does not return. */
_Noreturn void void_lift_trap(uint32_t address, const char *instruction);

/* ---- modules (pe_image.c) */
typedef struct {
    const char *file;          /* the name other modules import it by */
    uint32_t base, size, entry;
    uint32_t exports;          /* address of its export directory, 0 if it has none */
} pe_image;

/* Maps a PE32 image whose preferred base is where it was lifted, headers and sections, without binding imports. */
int pe_map(pe_image *image, const char *file, const uint8_t *raw, uint32_t raw_size);
/* The address of an export by name, or by ordinal when name is NULL; 0 if there is none. */
uint32_t pe_export(const pe_image *image, const char *name, uint32_t ordinal);
/* Fills the import tables of every image: from the other images first, else from the host. Returns the number of
 * imports nobody implements; each of those gets an address that traps with its name when it is called. */
int pe_bind(pe_image *images, int count);

/* ---- functions of Windows DLLs that the host provides (imports.c and the files with SHIMs in them) */
typedef struct {
    const char *name;          /* the export's name, or "dll.dll#ordinal" */
    recomp_func_t fn;
    void *data;                /* for an exported variable: where it is */
} host_import;
uint32_t host_import_address(const char *dll, const char *name, int *implemented);
recomp_func_t host_import_function(uint32_t address);
void host_replace(uint32_t va, recomp_func_t fn);
const char *host_import_name(uint32_t address);

/* ---- the game's memory (memory.c): zeroed blocks of whole pages, each starting at a multiple of 64 KB */
uint32_t guest_reserve(uint32_t size);
int guest_release(uint32_t address);
uint32_t guest_block_size(uint32_t address);   /* 0 when no block starts there */
extern uint32_t guest_memory_used, guest_memory_peak;
int guest_heap_has(uint32_t address);
/* The engine's allocator on the C library's heap (allocator.c): bytes in use. */
extern uint32_t host_allocated, host_allocated_peak;
void host_allocator_install(void);
/* Releases the old level before the next one loads (level_change.c). */
void host_level_change_install(void);
extern uint32_t host_level_loads;
uint32_t guest_memory_units(void);             /* units of 64 KB in use */
/* For measurements on the PC (vita/tests/memory_profile.c). */
__attribute__((weak)) void host_memory_watch(void);
__attribute__((weak)) void host_frame(void);

/* ---- calls into the game (boot.c) */
/* threads.c: a new stack with a thread's block (fs) at its end, which is returned. */
uint32_t guest_thread_block(uint32_t stack_size, uint32_t id);
uint32_t guest_call(uint32_t function, int count, const uint32_t *arguments, int stdcall_pops);
uint32_t guest_module(const char *name);       /* a loaded module's base by file name, or 0 */
const pe_image *guest_module_at(uint32_t base);
int guest_load(const char *name, uint32_t *base);   /* runs its DllMain the first time */
_Noreturn void host_exit(int code);
void guest_throw(uint32_t object, uint32_t info);   /* eh.c; returns only when nobody catches it */

recomp_ehframe_t *host_eh_frames(void);
void host_eh_reset(void);
void host_eh_set(recomp_ehframe_t *frame);
#ifdef __vita__
#define host_longjmp(buffer) longjmp(buffer, 1)
#else
#define host_longjmp(buffer) _longjmp(buffer, 1)
#endif
const char *guest_exception_type(uint32_t info);

#endif
