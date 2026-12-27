/* The game's music: Core.dll reads Ogg Vorbis files through vorbisfile.dll, 64 KB of samples at a time, and gives them to OpenAL, four
 * pieces ahead. Here a thread on the third core decodes them (vorbis.c) straight to the mixer. The game gets only a note for each piece,
 * so neither decoding nor copying takes time in its own thread. The order of the pieces is always the file's. */
#include "shim.h"
#include "sound.h"
#include "vorbis.h"
#include <stdio.h>

#define RING 32768u                         /* frames decoded ahead: 0.7 s */
#define STEP 1024                           /* frames decoded at once */
#define STREAMS 32                          /* the game has at most 32 at a time */
#define NOTE_A 0x4D325056u
#define NOTE_B 0x9E3779B9u

struct music {
    vorbis *decoder;
    FILE *file;
    int16_t *ring;
    uint32_t info[8];                       /* a vorbis_info: version, channels, rate */
    int channels, users;
    uint32_t id;
    int64_t length, given;                  /* frames: in the file, and those the game has notes for since the start of the file */
    volatile uint32_t put, taken;           /* frames so far */
    volatile uint32_t loops_wanted, loops_done;
    volatile int ended;
};
static music *streams[STREAMS];
static volatile int streams_lock;           /* held while the decoder's thread works on one, 1024 frames at most */
static uint32_t decode_us, decoded, open_us, opened;

/* ------------------------------------------------------- the decoder's thread */
static int fill(music *m)
{
    if (m->ended && m->loops_wanted == m->loops_done) return 0;
    const uint32_t put = m->put, room = RING - (put - __atomic_load_n(&m->taken, __ATOMIC_ACQUIRE)), at = put % RING;
    if (room < STEP) return 0;
    if (m->ended) { vorbis_rewind(m->decoder); ++m->loops_done; m->ended = 0; }
    const uint32_t frames = RING - at < STEP ? RING - at : STEP;
    const uint64_t began = host_ticks_us();
    const int n = vorbis_read(m->decoder, m->ring + at * (uint32_t)m->channels, (int)frames);
    decode_us += (uint32_t)(host_ticks_us() - began);
    decoded += (uint32_t)n;
    __atomic_store_n(&m->put, put + (uint32_t)n, __ATOMIC_RELEASE);
    if ((uint32_t)n < frames) m->ended = 1;
    return 1;
}
static void decode(void)
{
    for (;;) {
        int busy = 0;
        for (int i = 0; i < STREAMS; ++i) {
            sound_lock(&streams_lock);
            if (streams[i]) busy |= fill(streams[i]);
            sound_unlock(&streams_lock);
        }
        if (!busy) sound_wait(20000);
    }
}

/* -------------------------------------------------------------- the mixer's side */
int music_channels(const music *m) { return m->channels; }
int music_rate(const music *m) { return (int)m->info[2]; }
int music_ended(const music *m) { return m->ended && m->loops_wanted == m->loops_done; }
int music_look(const music *m, int16_t *out, int frames)
{
    const uint32_t there = __atomic_load_n(&m->put, __ATOMIC_ACQUIRE) - m->taken, at = m->taken % RING;
    const uint32_t n = there < (uint32_t)frames ? there : (uint32_t)frames, first = n < RING - at ? n : RING - at, size = 2u * (uint32_t)m->channels;
    memcpy(out, m->ring + at * (uint32_t)m->channels, first * size);
    memcpy(out + first * (uint32_t)m->channels, m->ring, (n - first) * size);
    return (int)n;
}
void music_took(music *m, int frames)
{
    const uint32_t there = __atomic_load_n(&m->put, __ATOMIC_ACQUIRE) - m->taken, n = there < (uint32_t)frames ? there : (uint32_t)frames;
    __atomic_store_n(&m->taken, m->taken + n, __ATOMIC_RELEASE);
}
int music_is_note(const void *data, uint32_t size) { const uint32_t *note = data; return size >= 16 && note[0] == NOTE_A && note[1] == NOTE_B; }

music *music_of(const void *data, uint32_t size)
{
    const uint32_t *note = data;
    if (!music_is_note(data, size)) return NULL;
    for (int i = 0; i < STREAMS; ++i) if (streams[i] && streams[i]->id == note[2]) { ++streams[i]->users; return streams[i]; }
    return NULL;
}
void music_drop(music *m)
{
    if (--m->users) return;
    sound_lock(&streams_lock);
    for (int i = 0; i < STREAMS; ++i) if (streams[i] == m) streams[i] = NULL;
    sound_unlock(&streams_lock);
    vorbis_close(m->decoder);
    fclose(m->file);
    sound_memory_free(m->ring);
    free(m);
}
void music_report(void)
{
    int open = 0;
    for (int i = 0; i < STREAMS; ++i) open += streams[i] != NULL;
    if (opened) host_log("  music: %d files open, %u opened so far in %u ms; %u ms to decode %u ms\n", open, (unsigned)opened, (unsigned)(open_us / 1000),
                         (unsigned)(decode_us / 1000), (unsigned)(decoded / 44u));
}

/* -------------------------------------------------- vorbisfile.dll, as far as used */
/* An OggVorbis_File of the game's, 0x2D0 bytes, holds the stream's address. */
#define STREAM (*(music **)GPTR(ARG(0)))

CDECL_(ov_open)                             /* file, where, first bytes, their count */
{
    static int running;
    static uint32_t ids;
    const uint64_t began = host_ticks_us();
    FILE *file = ARGP(FILE, 0);
    int at = 0;
    memset(ARGP(void, 1), 0, 0x2D0);
    while (at < STREAMS && streams[at]) ++at;
    if (at == STREAMS) return (uint32_t)-129;
    music *m = calloc(1, sizeof *m);
    if (!m) return (uint32_t)-129;
    setvbuf(file, NULL, _IOFBF, 32768);
    m->decoder = vorbis_open(file);
    if (m->decoder) m->ring = sound_memory_dropping(RING * 2u * (uint32_t)vorbis_channels(m->decoder));
    if (!m->ring || vorbis_channels(m->decoder) > 2) {
        host_log("music: a file cannot be played\n");
        sound_memory_free(m->ring);
        vorbis_close(m->decoder);
        free(m);
        return (uint32_t)-132;              /* OV_ENOTVORBIS; the file stays the game's */
    }
    m->file = file;
    m->channels = vorbis_channels(m->decoder);
    m->length = vorbis_length(m->decoder);
    m->info[1] = (uint32_t)m->channels;
    m->info[2] = (uint32_t)vorbis_rate(m->decoder);
    m->users = 1;
    m->id = ++ids;
    MEM32(ARG(1)) = ADDRESS(m);
    if (!running) running = sound_thread("music", decode, 0);
    sound_lock(&streams_lock);
    streams[at] = m;
    sound_unlock(&streams_lock);
    ++opened;
    open_us += (uint32_t)(host_ticks_us() - began);
    return 0;
}
CDECL_(ov_clear) { if (STREAM) music_drop(STREAM); STREAM = NULL; return 0; }
CDECL_(ov_info) { return STREAM ? ADDRESS(STREAM->info) : 0; }
/* The game only ever goes back to the start, when ov_read has said that the file has ended. */
CDECL_(ov_time_seek) { if (STREAM) { STREAM->given = 0; ++STREAM->loops_wanted; } return 0; }
CDECL_(ov_read)                             /* stream, where, bytes, and the samples' form, which is always 16 bits */
{
    music *m = STREAM;
    if (!m || ARG(2) < 16) return (uint32_t)-131;
    const uint32_t frame = 2u * (uint32_t)m->channels;
    int64_t n = ARG(2) / frame;
    if (n > m->length - m->given) n = m->length - m->given;
    if (n <= 0) return 0;
    if (n * frame >= 16) {
        uint32_t *note = ARGP(uint32_t, 1);
        note[0] = NOTE_A; note[1] = NOTE_B; note[2] = m->id; note[3] = 0;
    }
    m->given += n;
    return (uint32_t)n * frame;
}
RAW_(ov_pcm_total)
{
    const int64_t n = STREAM ? STREAM->length : -131;
    g_eax = (uint32_t)n; g_edx = (uint32_t)(n >> 32); g_esp += 4u;
}
RAW_(ov_time_total)
{
    st_push(STREAM ? (double)STREAM->length / (double)STREAM->info[2] : -131.0);
    g_esp += 4u;
}
