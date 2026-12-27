/* A semaphore for two threads of the host, on the Vita and on the PC. */
#pragma once
#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
typedef SceUID gate;
static inline void gate_new(gate *s, int value) { *s = sceKernelCreateSema("gate", 0, value, 1000000, NULL); }
static inline void gate_wait(gate *s) { while (sceKernelWaitSema(*s, 1, NULL) < 0) sceKernelDelayThread(1000); }
static inline void gate_open(gate *s) { sceKernelSignalSema(*s, 1); }
#else
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
typedef sem_t gate;
static inline void gate_new(gate *s, int value) { sem_init(s, 0, (unsigned)value); }
static inline void gate_wait(gate *s) { while (sem_wait(s) && errno == EINTR); }
static inline void gate_open(gate *s) { sem_post(s); }
#endif
