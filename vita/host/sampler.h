/* Where the time goes on the Vita: sampler_vita.c. */
#ifndef P2_SAMPLER_H
#define P2_SAMPLER_H
#include <kubridge.h>
#include <stdint.h>

enum { SPENT_DRAWS, SPENT_CLEARS, SPENT_SHOWING, SPENT_WAITING, SPENT_COPYING, SPENT_KINDS };
extern uint64_t sampler_spent[SPENT_KINDS]; /* microseconds, counted while sampler_on */
extern volatile uint32_t sampler_on;

int sampler_fault(const KuKernelExceptionContext *c);
void sampler_run(uint32_t code_low, uint32_t code_high, uint32_t stack_end, uint32_t frames_shown(void));
#endif
