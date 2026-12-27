/* The keys of animations, each content once (shared_keys.c). */
#ifndef P2_SHARED_KEYS_H
#define P2_SHARED_KEYS_H
#include <stdint.h>

extern uint32_t host_allocated, host_allocated_peak;
int shared_has(uint32_t address);
uint32_t shared_size(uint32_t address);
void shared_free(uint32_t address);
void shared_report(int check);

#endif
