/* One thread each on the processors of the renderer and of the sound. They sleep until helpers_call(). */
#include "shim.h"
#include "helpers.h"
#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
static SceUID bell[2] = {-1, -1};
static void sleep_until(int i) { while (sceKernelWaitSema(bell[i], 1, NULL) < 0) sceKernelDelayThread(10000); }
static void ring_bell(int i) { sceKernelSignalSema(bell[i], 1); }
#else
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
static sem_t bell[2];
static void sleep_until(int i) { while (sem_wait(&bell[i]) && errno == EINTR); }
static void ring_bell(int i) { sem_post(&bell[i]); }
#endif

static void (*work_now[2])(void);
static void serve(int i)
{
    for (;;) {
        sleep_until(i);
        __atomic_load_n(&work_now[i], __ATOMIC_ACQUIRE)();
    }
}
#ifdef __vita__
static int thread(SceSize size, void *which) { (void)size; serve(*(int *)which); return 0; }
static int start(int i)
{
    bell[i] = sceKernelCreateSema("helper", 0, 0, 1, NULL);         /* rung twice is as good as once */
    const SceUID id = sceKernelCreateThread("helper", thread, 0x10000100, 0x8000, 0, i ? SCE_KERNEL_CPU_MASK_USER_2 : SCE_KERNEL_CPU_MASK_USER_1, NULL);
    return bell[i] >= 0 && id >= 0 && sceKernelStartThread(id, sizeof i, &i) >= 0;
}
#else
static void *thread(void *which) { serve((int)(intptr_t)which); return NULL; }
static int start(int i)
{
    pthread_t id;
    sem_init(&bell[i], 0, 0);
    return !pthread_create(&id, NULL, thread, (void *)(intptr_t)i) && !pthread_detach(id);
}
#endif

static void call_one(int i, void (*work)(void))
{
    static int started[2];                  /* 1: yes, -1: it could not be */
    __atomic_store_n(&work_now[i], work, __ATOMIC_RELEASE);
    if (!started[i]) started[i] = start(i) ? 1 : -1;
    if (started[i] > 0) ring_bell(i);
}
void helpers_call(void (*work)(void)) { call_one(0, work); call_one(1, work); }
void helpers_call_third(void (*work)(void)) { call_one(1, work); }
