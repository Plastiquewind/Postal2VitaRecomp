/* Vertices and indices that are worked out on whichever core is free (later.c). */
#ifndef P2_LATER_H
#define P2_LATER_H
#include <stdint.h>
/* `method` is the one of `object` that writes its contents. How many bytes a note about it takes, or 0: it must be done at once. */
uint32_t later_size(uint32_t object, uint32_t method);
void later_note(uint32_t object, uint32_t method, uint32_t *note);
/* The game's thread: the note is written, and `to` has room for the contents. Gives the job's number, from 1 on. */
uint32_t later_add(const uint32_t *note, void *to);
void later_finish(uint32_t job);            /* the renderer's thread, before it uses the contents */
void later_help(void);                      /* the game's thread, before it waits for the renderer: does what nobody has begun */
void later_frame(void);                     /* the game's thread, between two drawings: all jobs are done */
extern int later_off;                       /* the trial in phases.c */

/* skin.c: a mesh moved with bones that were copied; `who` is 0 for the game's thread, 1 for the renderer's, 2 for the helper, 3 for world_test.c */
uint32_t skin_bones(uint32_t instance);
uint32_t skin_keeps(uint32_t instance);
void skin_later(int who, uint32_t lod, uint32_t mesh, const float *bones, uint32_t count, uint8_t *to);
uint32_t skin_lod(uint32_t mesh, uint32_t instance);
#endif
