/* The little of the machine model the loader needs, for the x86 build of the difference test. It runs the original
 * code, so there is no lifted state. */
#ifndef RECOMP_TYPES_H
#define RECOMP_TYPES_H
#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
typedef void (*recomp_func_t)(void);
typedef struct { uint32_t none; } recomp_cpu_t;       /* host.h names it; the original code has the processor itself */
typedef struct recomp_ehframe { struct recomp_ehframe *prev; } recomp_ehframe_t;
#define MEM16(a) (*(volatile uint16_t *)(uintptr_t)(a))
#define MEM32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#endif
