/* The Vita's allocator in the PC's runs: newlib's own object files from VitaSDK's libc.a, with a heap of the size the app
 * has. So blocks lie as they do on the Vita, and memory runs out where it does there. */

#include <malloc.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

#define HEAP (P2_HEAP_MB * 1024u * 1024u)
/* newlib's functions follow the calling convention for hard floats, which is the same for these. */
void *_malloc_r(void *r, size_t size);
void *_calloc_r(void *r, size_t count, size_t size);
void *_realloc_r(void *r, void *p, size_t size);
void *_memalign_r(void *r, size_t boundary, size_t size);
void _free_r(void *r, void *p);
size_t _malloc_usable_size_r(void *r, void *p);

static uint32_t reent[1024];                /* struct _reent: only its error number is used */
void *_impure_ptr = reent;
static uint8_t *heap;
static uint32_t end;
void host_trace(void), frames_line(void);
uint32_t newlib_taken(void) { return end; }

/* Before the system's library spreads out. */
__attribute__((constructor(101))) static void place(void)
{
    heap = mmap((void *)0x84000000u, HEAP, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | 0x100000 /* FIXED_NOREPLACE */, -1, 0);
    if (heap != (uint8_t *)0x84000000u) { static const char text[] = "TRAP no place for the Vita's heap\n"; write(2, text, sizeof text - 1); _exit(9); }
}

void *_sbrk_r(void *r, ptrdiff_t more)
{
    (void)r;
    if ((int64_t)end + more > (int64_t)HEAP || (int64_t)end + more < 0) return (void *)-1;
    end += (uint32_t)more;
    if (more >= 1 << 20 && getenv("P2_GROWS")) { fprintf(stderr, "GREW by %u KB to %u KB\n", (unsigned)more >> 10, (unsigned)end >> 10); host_trace(); frames_line(); }
    return heap + end - more;
}

static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
void __malloc_lock(void *r) { (void)r; pthread_mutex_lock(&lock); }
void __malloc_unlock(void *r) { (void)r; pthread_mutex_unlock(&lock); }

static int ours(const void *p) { return heap && (uint32_t)((const uint8_t *)p - heap) < HEAP; }
void *nl_malloc(size_t size) { return _malloc_r(reent, size); }
void *nl_calloc(size_t count, size_t size) { return _calloc_r(reent, count, size); }
void *nl_memalign(size_t boundary, size_t size) { return _memalign_r(reent, boundary, size); }
/* What the system's library made itself, as strdup does, goes back to it. */
void *nl_realloc(void *p, size_t size) { return p && !ours(p) ? realloc(p, size) : _realloc_r(reent, p, size); }
void nl_free(void *p) { if (p && !ours(p)) free(p); else _free_r(reent, p); }
size_t nl_usable(const void *p) { return p && !ours(p) ? malloc_usable_size(p) : _malloc_usable_size_r(reent, (void *)p); }
