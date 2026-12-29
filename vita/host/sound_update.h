/* The update of the voices, and who has a sound of his own (sound_update.c). */
#ifndef P2_SOUND_UPDATE_H
#define P2_SOUND_UPDATE_H
#include <stdint.h>
extern int sound_update_as_before;
void sound_look_ahead(uint32_t level);      /* the updates of a frame begin */
int sound_update_is_next(void);             /* sound_actors.c: the next drawing will probably update the voices */
#ifdef P2_SCENE_CHECK_BUILD
/* sound.c: pitch, loudness, reference, rolloff, place, speed */
void sound_source_numbers(uint32_t name, uint32_t numbers[10]);
void sound_source_restore(uint32_t name, const uint32_t numbers[10]);
#endif
#endif
