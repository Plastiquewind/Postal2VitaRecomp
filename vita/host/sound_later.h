#ifndef P2_SOUND_LATER_H
#define P2_SOUND_LATER_H
#include <stdint.h>
/* files.c: while the game reads a sound, only what stands around its samples is read at once. */
typedef struct {
    char path[900];
    int64_t at;                             /* in the file */
    uint32_t to, size;                      /* in the game's memory: nothing was read there */
    uint8_t *check;                         /* the checking build: what should be there */
} files_gap;
void files_gap_allow(uint32_t array);       /* the game's TArray that the sound is read into; 0: no more gaps */
files_gap *files_gap_left(void);            /* the gap, or NULL */

/* sound_later.c: the samples come from the card in a thread. */
extern int shots_as_before;                 /* the trial in phases.c */
void sound_later_install(void);
/* `samples` gets `bytes` of the game's data from `data`, with the gap in it, as 16 bit samples. *waits goes back to 0 when all is there. */
void sound_later_read(const files_gap *gap, int16_t *samples, uint32_t data, uint32_t bytes, int width, int channels, volatile int *waits);
void sound_later_report(void);
#endif
