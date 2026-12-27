/* Included before each host file in the PC's runs: its memory comes from the Vita's allocator (newlib_heap.c). */
#ifndef P2_NEWLIB_NAMES_H
#define P2_NEWLIB_NAMES_H
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
void *nl_malloc(size_t size);
void *nl_calloc(size_t count, size_t size);
void *nl_realloc(void *p, size_t size);
void *nl_memalign(size_t boundary, size_t size);
void nl_free(void *p);
size_t nl_usable(const void *p);
#define malloc nl_malloc
#define calloc nl_calloc
#define realloc nl_realloc
#define memalign nl_memalign
#define free nl_free
#define malloc_usable_size nl_usable
#endif
