/* The other two processors, for short work that the game waits for (helpers.c). */
#ifndef P2_HELPERS_H
#define P2_HELPERS_H
/* Wakes them up; each calls `work` once, which must return when there is nothing left. It can also be called late, when all is long done.
 * It must not touch the guest's registers or call translated code. */
void helpers_call(void (*work)(void));
void helpers_call_third(void (*work)(void));     /* only the one on the processor of the sound */
#endif
