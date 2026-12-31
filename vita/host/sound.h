/* Sound: OpenAL for ALAudio.dll with a mixer of its own (sound.c), music files (music.c), and where the mix goes (sound_out.c). */
#ifndef P2_SOUND_H
#define P2_SOUND_H
#include <stdint.h>

#define SOUND_RATE 44100                    /* what most of the game's sounds have */
#define SOUND_FRAMES 1024                   /* mixed at once: 23 ms */

/* ---- sound.c */
uint32_t sound_function(const char *name);      /* the address of an OpenAL function for GetProcAddress, or 0 */
void sound_mix(int16_t *out);                   /* SOUND_FRAMES in stereo; called by the output's thread only */
void sound_report(void);                        /* a line for the log */
void *sound_memory_dropping(uint32_t size);     /* sound_memory, for which sounds that were not played for long make room; while the game loads a sound */

/* ---- music.c. A stream is a file that a thread decodes ahead of the mixer. ov_read gives the game notes instead of samples, 16 bytes at
 * the start of each piece; alBufferData finds the stream by them. */
typedef struct music music;
music *music_of(const void *data, uint32_t size);   /* the stream that the note is from, with one more user, or NULL */
int music_is_note(const void *data, uint32_t size);
void music_drop(music *m);                      /* one user fewer; the last one closes the file. The game's thread only */
int music_channels(const music *m);
int music_rate(const music *m);
/* Copies up to `frames` from the start of what is decoded, which stays there until music_took says how much was used. */
int music_look(const music *m, int16_t *out, int frames);
void music_took(music *m, int frames);          /* at most what is there */
int music_ended(const music *m);                /* nothing will come after what is decoded */
void music_report(void);

/* ---- sound_out.c */
int sound_out_start(void);                      /* starts the thread that calls sound_mix */
void *sound_memory(uint32_t size);              /* from memory outside the game's heap; NULL when that is full */
void sound_memory_free(void *p);
int sound_thread(const char *name, void (*run)(void), int above);   /* on the fourth core or the third; above: before others there */
void sound_wait(uint32_t microseconds);

/* A lock for a few microseconds, up to the time of mixing one voice. */
#if defined(PHASES) && defined(__vita__)
uint64_t host_ticks_us(void);
void sound_lock_waited(uint32_t us);            /* sound_out.c: how long the game's thread waits for the mixer */
static inline void sound_lock(volatile int *l)
{
    if (!__atomic_exchange_n(l, 1, __ATOMIC_ACQUIRE)) return;
    const uint64_t began = host_ticks_us();
    do sound_wait(20); while (__atomic_exchange_n(l, 1, __ATOMIC_ACQUIRE));
    sound_lock_waited((uint32_t)(host_ticks_us() - began));
}
#else
static inline void sound_lock(volatile int *l) { while (__atomic_exchange_n(l, 1, __ATOMIC_ACQUIRE)) sound_wait(20); }
#endif
static inline void sound_unlock(volatile int *l) { __atomic_store_n(l, 0, __ATOMIC_RELEASE); }

#endif
