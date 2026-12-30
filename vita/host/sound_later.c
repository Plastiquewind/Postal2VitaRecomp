/* A sound that is heard for the first time was read from the card while the game waited: 5 to 12 ms for some 90 KB, up to four times in the frame of a shot.
 * Here the game gets the head of the file at once (length, rate, loops), and a thread on the third core reads the samples straight to where the mixer wants them. The
 * sound begins when they are there; until then the mixer passes over it.
 *
 * files.c leaves the gap while one of these two asks for a sound:
 *   - UALAudioSubsystem::RegisterSound (sound.c), which hands the data to alBufferData and frees it,
 *   - USound::GetDuration (98377CD0), which looks at the head only and would keep the data: here it is freed again. */
#include "shim.h"
#include "gate.h"
#include "sound.h"
#include "sound_later.h"
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int shots_as_before;

typedef struct { char path[900]; int64_t at; int16_t *samples; uint32_t frames, had, size; int width, channels; volatile int *waits; uint8_t *check; } job;
#define JOBS 32u
#define PIECE 0x4000u
static job jobs[JOBS];
static volatile uint32_t given, done;       /* counted up by the game's thread, and by the reader */
static gate to_read;
static int reader;                          /* 0: not tried, 1: runs, -1: there is none */
static volatile uint32_t read_us, read_kb, read_most, reads, failed;
static uint32_t compared, wrong;

static void wide(const job *j)              /* bytes at the end of the room become samples from its start */
{
    if (j->width == 2) return;
    const uint32_t n = j->frames * (uint32_t)j->channels;
    const uint8_t *from = (const uint8_t *)j->samples + n;
    for (uint32_t i = 0; i < n; ++i) j->samples[i] = (int16_t)((from[i] - 128) * 256);
}
int sound_later_open(const char *path)
{
    static char open_path[900];
    static int fd = -1;
    if (fd < 0 || strcmp(open_path, path)) {
        if (fd >= 0) close(fd);
        fd = open(path, O_RDONLY);
        snprintf(open_path, sizeof open_path, "%s", path);
    }
    return fd;
}
static void read_one(job *j)
{
    const uint64_t began = host_ticks_us();
    const int fd = sound_later_open(j->path);
    const uint32_t samples = j->frames * (uint32_t)j->channels;
    uint8_t *to = (uint8_t *)j->samples + (j->width == 2 ? 0 : samples) + j->had;
    uint32_t n = 0;
    while (fd >= 0 && n < j->size) {
        const uint32_t left = j->size - n;    /* in pieces: the card does one request after the other, and the game may want something too */
        const ssize_t got = pread(fd, to + n, left < PIECE ? left : PIECE, (off_t)(j->at + n));
        if (got <= 0) break;
        n += (uint32_t)got;
    }
    if (n < j->size) { ++failed; memset(to + n, j->width == 2 ? 0 : 128, j->size - n); }
#ifdef P2_SCENE_CHECK_BUILD
    if (j->check) {
        ++compared;
        if (memcmp(to, j->check, j->size)) { ++wrong; host_log("CHECK sound: %s at %u is different\n", j->path, (unsigned)j->at); }
        free(j->check);
    }
#endif
    wide(j);
    for (int c = 0; c < j->channels; ++c) j->samples[samples + (uint32_t)c] = j->samples[samples - (uint32_t)j->channels + (uint32_t)c];
    const uint32_t took = (uint32_t)(host_ticks_us() - began);
    read_us += took; read_kb += j->size >> 10; ++reads;
    if (took > read_most) read_most = took;
    __atomic_store_n(j->waits, 0, __ATOMIC_RELEASE);
}
static void read_all(void)
{
    for (;;) {
        gate_wait(&to_read);
        for (;;) {                          /* a sound that is wanted now goes before the heads of others */
            if (__atomic_load_n(&given, __ATOMIC_ACQUIRE) != done) {
                read_one(&jobs[done % JOBS]);
                __atomic_store_n(&done, done + 1, __ATOMIC_RELEASE);
            } else if (sound_heads_next()) sound_wait(2000);        /* the game may want something from the card */
            else break;
        }
    }
}
int sound_later_start(void)
{
    if (!reader) { gate_new(&to_read, 0); reader = sound_thread("sounds", read_all, 0) ? 1 : -1; }
    return reader > 0;
}
void sound_later_wake(void) { gate_open(&to_read); }

void sound_later_read(const files_gap *gap, int16_t *samples, uint32_t data, uint32_t bytes, int width, int channels, volatile int *waits)
{
    sound_later_start();
    while (given - __atomic_load_n(&done, __ATOMIC_ACQUIRE) == JOBS) sound_wait(500);
    job direct, *j = reader > 0 ? &jobs[given % JOBS] : &direct;
    *j = (job){.at = gap->at, .samples = samples, .frames = bytes / (uint32_t)(width * channels), .had = gap->to - data, .size = gap->size,
               .width = width, .channels = channels, .waits = waits, .check = gap->check};
    snprintf(j->path, sizeof j->path, "%s", gap->path);
    /* what the game did read, before the gap and after it */
    uint8_t *to = (uint8_t *)samples + (width == 2 ? 0 : j->frames * (uint32_t)channels);
    const uint32_t behind = j->had + j->size, all = j->frames * (uint32_t)(width * channels);
    memcpy(to, GPTR(data), j->had);
    if (all > behind) memcpy(to + behind, GPTR(data + behind), all - behind);
    *waits = 1;
    if (reader < 0) { read_one(j); return; }
    __atomic_store_n(&given, given + 1, __ATOMIC_RELEASE);
    gate_open(&to_read);
}
void sound_later_report(void)
{
    if (reads) host_log("  sound: %u read beside the game in %u ms, %u KB, at most %u ms; %u failed\n", (unsigned)reads, (unsigned)(read_us / 1000), (unsigned)read_kb, (unsigned)(read_most / 1000), (unsigned)failed);
#ifdef P2_SCENE_CHECK_BUILD
    if (compared) host_log("CHECK sounds read beside the game: %u, %u wrong\n", (unsigned)compared, (unsigned)wrong);
#endif
    read_us = read_kb = read_most = reads = 0;
    sound_heads_report();
}

/* USound::GetDuration, which the scripts ask for each line that somebody says */
#define GET_DURATION 0x9822B424u
#define DATA 0x28u                          /* of a sound: FSoundData; its place in the file at 8, below 0 when it was read; the bytes at C */
#define DURATION 0x58u
#define UNLOAD 4u                           /* method */
void sub_98377CD0(void);
static void get_duration(void)
{
    const uint32_t sound = g_ecx, data = sound + DATA;
    const int unknown = MEMF(sound + DURATION) < 0 && (int32_t)MEM32(data + 8) > 0 && !shots_as_before;
    if (unknown) files_gap_allow(data + 0xC);
    sub_98377CD0();                         /* the answer is on the floating point stack */
    if (!unknown) return;
    files_gap *gap = files_gap_left();
    files_gap_allow(0);
    if (!gap) return;
    free(gap->check);
    gap->check = NULL;
    const uint32_t a = g_eax, c = g_ecx, d = g_edx;
    g_ecx = data;
    guest_call(MEM32(MEM32(data) + UNLOAD), 0, NULL, 1);
    g_eax = a; g_ecx = c; g_edx = d;
}
void sound_later_install(void) { host_replace(GET_DURATION, get_duration); }
