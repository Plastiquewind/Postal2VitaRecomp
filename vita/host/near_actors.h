/* The actors that can be found by place, in one table (near_actors.c). */
#ifndef P2_NEAR_ACTORS_H
#define P2_NEAR_ACTORS_H
#include <stdint.h>
/* All nearer than `radius` that touch the cells `from` to `to`, in the game's order, at most 16,384; -1: no table. */
int near_actors_search(uint32_t search, const float place[3], float radius, const int32_t from[3], const int32_t to[3], uint32_t *actors);
#endif
