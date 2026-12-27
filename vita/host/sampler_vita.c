/* Finds out where the game spends its time on the Vita, which has no profiler of its own for apps like this.
 *
 * A thread beside the game takes away, every few milliseconds, the right to touch the page with the guest's registers.
 * Translated code uses that page at every call and return, so the game soon faults there; the fault's handler notes where it
 * was and who called, and gives the page back. Time spent inside the host or a loop counts for where the page is next used.
 * tools/vita_profile.py starts it and names what it wrote. */
#include "shim.h"
#include "sampler.h"
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#define PAGE 4096u
#define WORDS 24                            /* where it was, the return address, then callers from the stack */
#define MOST 3000
#define EVERY 4000                          /* microseconds */
#define READ_WRITE (KU_KERNEL_PROT_READ | KU_KERNEL_PROT_WRITE)

static uint32_t (*samples)[WORDS];
static volatile uint32_t count, armed;
static uint32_t code_low, code_high, stack_high;
uint64_t sampler_spent[SPENT_KINDS];
volatile uint32_t sampler_on;

/* Called first by the fault handler: 1 when the fault was asked for and the game can go on. */
int sampler_fault(const KuKernelExceptionContext *c)
{
    if (c->exceptionType != KU_KERNEL_EXCEPTION_TYPE_DATA_ABORT || (c->FAR & ~(PAGE - 1)) != ADDRESS(&recomp_machine) || !samples) return 0;
    kuKernelMemProtect(&recomp_machine, PAGE, READ_WRITE);
    if (armed && count < MOST) {
        uint32_t *out = samples[count], n = 2;
        out[0] = c->pc; out[1] = c->lr;
        for (uint32_t at = c->sp; at < stack_high && at < c->sp + 0x4000 && n < WORDS; at += 4) {
            uint32_t word = MEM32(at);
            if (!(word & 1) || word <= code_low + 4 || word >= code_high) continue;
            /* only what follows a call: BL or BLX with a constant, or BLX with a register */
            const uint16_t *after = (const uint16_t *)(uintptr_t)(word & ~1u);
            if (((after[-2] & 0xF800) == 0xF000 && (after[-1] & 0xC000) == 0xC000) || (after[-1] & 0xFF80) == 0x4780) out[n++] = word;
        }
        while (n < WORDS) out[n++] = 0;
        ++count;
    }
    armed = 0;
    return 1;
}

void sampler_run(uint32_t low, uint32_t high, uint32_t stack_end, uint32_t frames_shown(void))
{
    code_low = low; code_high = high; stack_high = stack_end;
    if (!samples && !(samples = calloc(MOST, sizeof *samples))) { host_log("PROFILE no memory\n"); return; }
    uint64_t began = host_ticks_us(), spent[SPENT_KINDS];
    memcpy(spent, sampler_spent, sizeof spent);
    uint32_t frames = frames_shown(), missed = 0;
    count = 0;
    /* While the page's protection changes, the megabyte around it is gone for a moment. The threads for sound run on another processor and would end the
     * game there (a translation fault, status F5), so they sleep: there is no sound meanwhile. */
    sampler_on = 1;
    sceKernelDelayThread(100000);
    while (host_ticks_us() - began < 12000000u && count < MOST) {
        if (armed) ++missed;                /* the game has not used the page since */
        else {
            armed = 1;
            int r = kuKernelMemProtect(&recomp_machine, PAGE, KU_KERNEL_PROT_NONE);
            if (r < 0) { armed = 0; host_log("PROFILE cannot protect %08X: %08X\n", (unsigned)ADDRESS(&recomp_machine), (unsigned)r); break; }
        }
        sceKernelDelayThread(EVERY);
    }
    kuKernelMemProtect(&recomp_machine, PAGE, READ_WRITE);
    armed = 0;
    sampler_on = 0;
    uint32_t us = (uint32_t)(host_ticks_us() - began);
    frames = frames_shown() - frames;
    host_log("PROFILE %u samples, %u times late, %u frames in %u ms; for each frame, in microseconds:", (unsigned)count, (unsigned)missed, (unsigned)frames,
             (unsigned)(us / 1000));
    static const char *const names[SPENT_KINDS] = {"draws", "clears", "showing", "waiting for the chip", "copying vertices"};
    for (int i = 0; i < SPENT_KINDS; ++i)
        host_log(" %s %u%s", names[i], (unsigned)((sampler_spent[i] - spent[i]) / (frames ? frames : 1)), i + 1 < SPENT_KINDS ? "," : "\n");
    SceUID file = sceIoOpen("ux0:data/postal2/profile.bin", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (file < 0) return;
    const uint32_t head[2] = {low, count};
    sceIoWrite(file, head, sizeof head);
    sceIoWrite(file, samples, count * sizeof *samples);
    sceIoClose(file);
}
