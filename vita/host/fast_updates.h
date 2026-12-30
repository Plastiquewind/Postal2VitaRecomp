#ifndef P2_FAST_UPDATES_H
#define P2_FAST_UPDATES_H
#include <stdint.h>
extern int updates_as_before, trees_as_before, rooms_as_before;      /* the trials in phases.c */
void fast_updates_install(void);
void fast_updates_nobody_died(int same);    /* the checking build */
/* fast_view.c: the planes of a volume in the world. They lie there until volume_trees changes. */
typedef struct { const void *tree; uint32_t outside; } volume_shape;
extern uint32_t volume_trees;
void volume_shape_of(uint32_t volume, volume_shape *shape);
int volume_shape_has(const volume_shape *shape, const float place[3]);      /* -1: the engine has to say */
#endif
