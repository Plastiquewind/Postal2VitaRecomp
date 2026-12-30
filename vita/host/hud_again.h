#ifndef P2_HUD_AGAIN_H
#define P2_HUD_AGAIN_H
#include <stdint.h>
/* The call of a script function (fast_scripts.c): 1 if it was done here. */
int hud_call(uint32_t object, uint32_t frame, uint32_t function);
uint32_t script_parameter(uint32_t frame, void *value);         /* fast_scripts.c: the next parameter, worked out */
void script_parameters_end(uint32_t frame);
extern int hud_edges_as_before;             /* and that of what moves in a fight */
extern int hud_as_before;                   /* the trial in phases.c */
#endif
