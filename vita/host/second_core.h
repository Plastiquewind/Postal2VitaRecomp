/* The renderer on a second core (second_core.c). "-onecore" in the command line turns it off. */
#ifndef P2_SECOND_CORE_H
#define P2_SECOND_CORE_H
#include <stdint.h>
void second_core_install(void);
/* The game's thread is about to use something both threads use (files): waits until the renderer has done all it was given. */
extern uint32_t second_core_off;            /* set: the game's thread draws, from the next drawing on */
extern uint32_t second_core_on;             /* between the start and the end of a drawing */
extern uint32_t second_core_trails;         /* after it, while the renderer still ends that drawing */
void second_core_wait(void);
void second_core_run(void (*what)(uint32_t), uint32_t with);      /* a function of the host, in its turn among the renderer's calls */
/* What the renderer is given in place of the engine's vertices and indices: it answers as they would. */
typedef struct {
    uint32_t table, real;                   /* methods; the engine's object */
    uint32_t id[2], revision, stride;       /* for indices the stride is the size of one */
    int32_t size;                           /* below 0: changes often */
    uint32_t has_contents, flags[2], count;
    uint32_t parts[16];                     /* what a vertex is made of, `count` pairs */
    uint32_t contents;
    uint32_t later;                         /* the job of later.c that makes the contents; 0: they are there */
} stand_in;
extern uint32_t stand_in_vertices[8], stand_in_indices[5];      /* their tables of methods */
#ifdef P2_TRIAL
/* A build that measures: the old way (0) and the new one (1) take turns; with 2, each of the renderer's calls is timed.
 * With P2_TRIAL_GAME it is about the game's own clock readings, else about the renderer. */
extern uint32_t renderer_trial;
#endif
static inline void second_core_finish(void) { if (second_core_on | second_core_trails) second_core_wait(); }
#endif
