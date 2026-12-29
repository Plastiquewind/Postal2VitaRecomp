/* The actors that wait to be freed (dead_actors.c). */
#ifndef P2_DEAD_ACTORS_H
#define P2_DEAD_ACTORS_H
#include <stdint.h>
int dead_actors_collect(uint32_t level);    /* 0: the list is not as expected */
int dead_actors_has(uint32_t actor);        /* of those collected last */
extern int dead_actors_original;
extern uint32_t dead_actors_freed;          /* stale_links.c: how often dead actors were freed */
#endif
