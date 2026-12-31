/* OpenAL as far as ALAudio.dll uses it, with a mixer. The game decides what plays, where and how loud; here come distance, direction and the
 * Doppler effect as OpenAL 1.1 describes them (AL_INVERSE_DISTANCE_CLAMPED), and the sum of all voices.
 *
 * The game's thread writes the sources' plain numbers without a lock. What changes which samples a voice reads takes the lock. The mixer holds
 * it only to copy a voice and to write back how far it got: when it held it while it mixed, it took it again at once for the next voice, and the
 * game waited up to 5 ms for the end of the whole mix, or longer when the system took the processor away. Streams are still mixed with the lock. */
#include "shim.h"
#include "sound.h"
#include "objects.h"
#include "sound_later.h"
#include <arm_neon.h>

#define BUFFERS 4096
#define SOURCES 128                         /* the most that the game asks for */
#define QUEUE 8
#define ARGF(i) MEMF(g_esp + 4u + 4u * (uint32_t)(i))

enum { INITIAL = 0x1011, PLAYING, PAUSED, STOPPED };
enum { NO_ERROR = 0, INVALID_NAME = 0xA001, INVALID_VALUE = 0xA003, OUT_OF_MEMORY = 0xA005 };

typedef struct {
    int16_t *samples;                       /* one frame more than `frames`, for the step between two samples */
    music *stream;                          /* or the next `frames` of a stream */
    uint32_t frames;
    int rate, channels;
    uint32_t bytes, played;                 /* played: when last, by plays_so_far */
    uint32_t owner;                         /* the game's USound, or 0 */
    uint8_t used, silent;                   /* silent: there was no memory for it */
    volatile int waits;                     /* its samples still come from the card (sound_later.c) */
} buffer;

typedef struct {
    float pitch, gain, reference, rolloff, position[3], velocity[3];
    int relative, looping;
    volatile int state;
    uint32_t queue[QUEUE];
    int queued;
    volatile int done;                      /* of the queue, how many are played */
    uint32_t at, part;                      /* in the current one: the frame, and 1/65536 of it */
    float left, right;                      /* what the mixer used last */
    int fresh, used;
    uint32_t changes;                       /* by the game, with the lock: then what the mixer made of a copy does not count */
} source;

static buffer buffers[BUFFERS + 1];         /* names start with 1 */
static source sources[SOURCES + 1];
static float listener[3], listener_velocity[3], forward[3] = {0, 0, -1}, up[3] = {0, 1, 0};
static float doppler = 1;
static volatile int lock;
static uint32_t error, plays_so_far, bytes_now, bytes_most, dropped, refused;
static uint32_t mix_us, mix_most, mixes, voices_most, dry;
static uint32_t load_us, load_most, loads;

static source *source_of(uint32_t name)
{
    if (name - 1 < SOURCES && sources[name].used) return &sources[name];
    error = INVALID_NAME;
    return NULL;
}
#ifdef P2_SCENE_CHECK_BUILD
#include "sound_update.h"
void sound_source_numbers(uint32_t name, uint32_t numbers[10]) { memset(numbers, 0, 40); if (name - 1 < SOURCES) memcpy(numbers, &sources[name], 40); }
void sound_source_restore(uint32_t name, const uint32_t numbers[10]) { if (name - 1 < SOURCES) memcpy(&sources[name], numbers, 40); }
#endif
static buffer *buffer_of(uint32_t name)
{
    if (name - 1 < BUFFERS && buffers[name].used) return &buffers[name];
    error = INVALID_NAME;
    return NULL;
}

/* ------------------------------------------------------------------- the mixer */
static float dot(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

/* How loud a voice is on each side, and how much faster than its samples' rate it plays. */
static void place(const source *s, int channels, float *left, float *right, float *speed)
{
    *left = *right = s->gain;
    *speed = s->pitch;
    if (channels == 2) return;              /* sound in stereo has its directions already */
    float to[3], side[3];
    for (int i = 0; i < 3; ++i) to[i] = s->position[i] - (s->relative ? 0 : listener[i]);
    const float distance = sqrtf(dot(to, to)), far = distance > s->reference ? distance : s->reference;
    const float below = s->reference + s->rolloff * (far - s->reference), gain = below > 0 ? s->gain * s->reference / below : s->gain;
    float sideways = 0;
    if (distance > 0.001f) {
        if (s->relative) sideways = to[0] / distance;
        else {
            side[0] = forward[1] * up[2] - forward[2] * up[1];
            side[1] = forward[2] * up[0] - forward[0] * up[2];
            side[2] = forward[0] * up[1] - forward[1] * up[0];
            const float length = sqrtf(dot(side, side));
            if (length > 0.001f) sideways = dot(to, side) / (length * distance);
            if (doppler > 0) {
                const float sound = 343.3f, limit = sound / doppler * 0.9f;
                float ours = -dot(to, listener_velocity) / distance, its = -dot(to, s->velocity) / distance;      /* along the way from it to us */
                ours = ours > limit ? limit : ours < -limit ? -limit : ours;
                its = its > limit ? limit : its < -limit ? -limit : its;
                *speed *= (sound - doppler * ours) / (sound - doppler * its);
            }
        }
    }
    sideways = sideways > 1 ? 1 : sideways < -1 ? -1 : sideways;
    *left = gain * sqrtf(0.5f * (1 - sideways));        /* the same power in every direction */
    *right = gain * sqrtf(0.5f * (1 + sideways));
}

/* `count` frames of a voice at its own speed. The frame after the last one that is used has to be there. */
static void at_speed(int16_t *out, const int16_t *from, int channels, uint32_t part, uint32_t step, int count)
{
    if (step == 65536 && !part) { memcpy(out, from, 2u * (uint32_t)(channels * count)); return; }
    if (channels == 1)
        for (int i = 0; i < count; ++i, part += step) {
            const int16_t *p = from + (part >> 16);
            out[i] = (int16_t)(p[0] + ((p[1] - p[0]) * (int)((part & 0xFFFF) >> 1) >> 15));
        }
    else
        for (int i = 0; i < count; ++i, part += step) {
            const int16_t *p = from + 2 * (part >> 16);
            const int between = (int)((part & 0xFFFF) >> 1);
            out[2 * i] = (int16_t)(p[0] + ((p[2] - p[0]) * between >> 15));
            out[2 * i + 1] = (int16_t)(p[1] + ((p[3] - p[1]) * between >> 15));
        }
}

/* Adds samples with a loudness that goes evenly from what it was to what it should be. Rounds count up to eight; the room is there. */
static void add(float *left, float *right, const int16_t *from, int channels, int count, float l, float r, float l_step, float r_step)
{
    static const float ramp[4] = {0, 1, 2, 3};
    const float32x4_t first = vld1q_f32(ramp);
    float32x4_t gain_l = vmlaq_n_f32(vdupq_n_f32(l), first, l_step), gain_r = vmlaq_n_f32(vdupq_n_f32(r), first, r_step);
    const float32x4_t more_l = vdupq_n_f32(l_step * 4), more_r = vdupq_n_f32(r_step * 4);
    int i = 0;
    for (; i + 4 <= count; i += 4) {
        float32x4_t a, b;
        if (channels == 1) a = b = vcvtq_f32_s32(vmovl_s16(vld1_s16(from + i)));
        else {
            const int16x4x2_t both = vld2_s16(from + 2 * i);
            a = vcvtq_f32_s32(vmovl_s16(both.val[0]));
            b = vcvtq_f32_s32(vmovl_s16(both.val[1]));
        }
        vst1q_f32(left + i, vmlaq_f32(vld1q_f32(left + i), a, gain_l));
        vst1q_f32(right + i, vmlaq_f32(vld1q_f32(right + i), b, gain_r));
        gain_l = vaddq_f32(gain_l, more_l);
        gain_r = vaddq_f32(gain_r, more_r);
    }
    for (; i < count; ++i) {
        left[i] += from[i * channels] * (l + l_step * (float)i);
        right[i] += from[i * channels + channels - 1] * (r + r_step * (float)i);
    }
}

#define SILENT 0.0001f                      /* 80 dB below full; most of the places' sounds are further away than that lets one hear */
#define LOOK (4 * SOUND_FRAMES + 2)         /* frames of a stream for one round, at four times its speed */
static int16_t voice[SOUND_FRAMES * 2], ahead[LOOK * 2];

static void mix_source(source *s, const buffer *copies, float *left, float *right)     /* copies: of the buffers in its queue, or NULL */
{
    float l = 0, r = 0, speed = 1, l_step = 0, r_step = 0;
    for (int out = 0, placed = 0; out < SOUND_FRAMES && s->state == PLAYING;) {
        if (s->done >= s->queued) { s->state = STOPPED; break; }
        const buffer *b = copies ? &copies[s->done] : &buffers[s->queue[s->done]];
        if (__atomic_load_n(&b->waits, __ATOMIC_ACQUIRE)) break;
        const int whole_loop = s->looping && s->queued == 1 && !b->stream;
        if (s->at >= b->frames || !b->rate) {
            s->at = b->frames && whole_loop ? s->at % b->frames : 0;
            if (!whole_loop || !b->frames) { s->part = 0; ++s->done; }
            if (s->done >= s->queued && b->stream && !music_ended(b->stream)) ++dry;     /* the game is late */
            continue;
        }
        if (!placed) {
            placed = 1;
            place(s, b->channels, &l, &r, &speed);
            if (s->fresh) { s->left = l; s->right = r; s->fresh = 0; }
            l_step = (l - s->left) / SOUND_FRAMES;
            r_step = (r - s->right) / SOUND_FRAMES;
        }
        float pace = speed * (float)b->rate / SOUND_RATE * 65536.0f;
        if (b->stream && pace > 4 * 65536.0f) pace = 4 * 65536.0f;
        uint32_t step = pace < 64 ? 64 : pace > 16 * 65536.0f ? 16 * 65536 : (uint32_t)(pace + 0.5f);
        /* The frames until this buffer or this round ends. */
        const uint64_t left_here = ((uint64_t)(b->frames - s->at) << 16) - s->part;
        uint64_t n = (left_here + step - 1) / step;
        if (n > (uint64_t)(SOUND_FRAMES - out)) n = (uint64_t)(SOUND_FRAMES - out);
        const int16_t *from = b->samples ? b->samples + s->at * (uint32_t)b->channels : NULL;
        if (b->stream) {
            const int wanted = (int)((s->part + (n - 1) * step) >> 16) + 2, there = music_look(b->stream, ahead, wanted);
            if (there < wanted) {
                if (!music_ended(b->stream)) { ++dry; break; }      /* the decoder is late: silence until it is not */
                memset(ahead + there * b->channels, 0, 2u * (uint32_t)((wanted - there) * b->channels));
            }
            from = ahead;
        }
        if (from && l + r + s->left + s->right > SILENT) {
            at_speed(voice, from, b->channels, s->part, step, (int)n);
            add(left + out, right + out, voice, b->channels, (int)n, s->left + l_step * (float)out, s->right + r_step * (float)out, l_step, r_step);
        }
        const uint64_t moved = s->part + n * step;
        if (b->stream) music_took(b->stream, (int)(moved >> 16));
        s->at += (uint32_t)(moved >> 16);
        s->part = (uint32_t)(moved & 0xFFFF);
        out += (int)n;
    }
    if (!s->fresh) { s->left = l; s->right = r; }
}

/* Samples that the game lets go while the mixer may read them are freed later, by the game's thread. All of this with the lock. */
#define LEFT_OVER 64
static struct { int16_t *samples; uint32_t round; } left_over[LEFT_OVER];
static int left_overs;
static uint32_t mix_round;                  /* odd while a copy is mixed */
static void free_left_overs(void)
{
    int kept = 0;
    for (int i = 0; i < left_overs; ++i)
        if (left_over[i].round == mix_round) left_over[kept++] = left_over[i];
        else sound_memory_free(left_over[i].samples);
    left_overs = kept;
}
static void free_samples(int16_t *samples)
{
    free_left_overs();
    if (!(mix_round & 1)) { sound_memory_free(samples); return; }
    while (left_overs == LEFT_OVER) {       /* one voice cannot have so many go; if it does, wait for its end */
        sound_unlock(&lock);
        sound_wait(20);
        sound_lock(&lock);
        free_left_overs();
    }
    left_over[left_overs].samples = samples;
    left_over[left_overs++].round = mix_round;
}

static int mix_one(source *s, float *left, float *right)
{
    buffer copies[QUEUE];
    sound_lock(&lock);
    if (s->state != PLAYING) { sound_unlock(&lock); return 0; }
    source copy = *s;
    int streams = 0;
    for (int q = 0; q < copy.queued; ++q) {
        const buffer *b = &buffers[copy.queue[q]];
        copies[q] = *b;
        copies[q].waits = __atomic_load_n(&b->waits, __ATOMIC_ACQUIRE);
        streams |= b->stream != NULL;
    }
    if (streams) { mix_source(s, NULL, left, right); sound_unlock(&lock); return 1; }
    ++mix_round;
    sound_unlock(&lock);
    mix_source(&copy, copies, left, right);
    sound_lock(&lock);
    ++mix_round;
    if (s->changes == copy.changes) {
        s->at = copy.at; s->part = copy.part;
        s->left = copy.left; s->right = copy.right; s->fresh = copy.fresh;
        s->done = copy.done; s->state = copy.state;
    }
    sound_unlock(&lock);
    return 1;
}

int sound_rests;                            /* the trial in phases.c: neither mixed nor updated, everything stands still */
void sound_mix(int16_t *out)
{
    if (sound_rests) { memset(out, 0, SOUND_FRAMES * 4); return; }
    static float left[SOUND_FRAMES] __attribute__((aligned(16))), right[SOUND_FRAMES] __attribute__((aligned(16)));
    static float level = 1;
    const uint64_t began = host_ticks_us();
    uint32_t voices = 0;
    memset(left, 0, sizeof left);
    memset(right, 0, sizeof right);
    for (int i = 1; i <= SOURCES; ++i) {
        if (sources[i].state == PLAYING) voices += (uint32_t)mix_one(&sources[i], left, right);
    }
    /* Too loud together: the whole gets quieter at once, and louder again within a second. */
    float32x4_t most = vdupq_n_f32(0);
    for (int i = 0; i < SOUND_FRAMES; i += 4) most = vmaxq_f32(most, vmaxq_f32(vabsq_f32(vld1q_f32(left + i)), vabsq_f32(vld1q_f32(right + i))));
    float32x2_t pair = vpmax_f32(vget_low_f32(most), vget_high_f32(most));
    const float peak = vget_lane_f32(vpmax_f32(pair, pair), 0), before = level, fits = peak > 32000 ? 32000 / peak : 1;
    level = level + 0.03f < fits ? level + 0.03f : fits;
    const float from = level < before ? level : before, step = (level - from) / SOUND_FRAMES;
    for (int i = 0; i < SOUND_FRAMES; i += 4) {
        const float32x4_t by = vdupq_n_f32(from + step * (float)i);
        const int16x4x2_t both = {{vqmovn_s32(vcvtq_s32_f32(vmulq_f32(vld1q_f32(left + i), by))), vqmovn_s32(vcvtq_s32_f32(vmulq_f32(vld1q_f32(right + i), by)))}};
        vst2_s16(out + 2 * i, both);
    }
    const uint32_t took = (uint32_t)(host_ticks_us() - began);
    mix_us += took; ++mixes;
    if (took > mix_most) mix_most = took;
    if (voices > voices_most) voices_most = voices;
}

void sound_report(void)
{
    sound_later_report();
    if (!mixes) return;
    host_log("  sound: %u KB in memory, at most %u KB; %u played, %u dropped, %u refused; mixing %u us of %u, at most %u; at most %u voices; %u times without samples\n",
             (unsigned)bytes_now >> 10, (unsigned)bytes_most >> 10, (unsigned)plays_so_far, (unsigned)dropped, (unsigned)refused, (unsigned)(mix_us / mixes),
             (unsigned)(SOUND_FRAMES * 1000000ull / SOUND_RATE), (unsigned)mix_most, (unsigned)voices_most, (unsigned)dry);
    if (loads) host_log("  sound: %u loaded in %u ms, at most %u ms\n", (unsigned)loads, (unsigned)(load_us / 1000), (unsigned)(load_most / 1000));
    mix_us = mixes = mix_most = voices_most = loads = load_us = load_most = 0;
    if (getenv("P2_EARS")) {                /* for tests of the direction: P2_ENV="P2_EARS=1" python tools/boot.py --sound ... */
        host_log("EARS at %.1f %.1f %.1f, forward %.2f %.2f %.2f, up %.2f %.2f %.2f\n", listener[0], listener[1], listener[2], forward[0], forward[1], forward[2], up[0], up[1], up[2]);
        for (int i = 1; i <= SOURCES; ++i) if (sources[i].state == PLAYING && sources[i].left + sources[i].right > 0.02f) {
            const source *s = &sources[i];
            host_log("  voice %d at %.1f %.1f %.1f%s, gain %.2f, reference %.1f, rolloff %.1f, pitch %.2f: %.3f %.3f\n", i, s->position[0], s->position[1], s->position[2], s->relative ? " relative" : "", s->gain, s->reference, s->rolloff, s->pitch, s->left, s->right);
        }
    }
    music_report();
}

/* --------------------------------------------------------------------- buffers */
static int is_queued(uint32_t name)
{
    for (int i = 1; i <= SOURCES; ++i) for (int q = 0; q < sources[i].queued; ++q) if (sources[i].queue[q] == name) return 1;
    return 0;
}
static void settle(const buffer *b) { while (__atomic_load_n(&b->waits, __ATOMIC_ACQUIRE)) sound_wait(500); }    /* before the lock is taken */
static void empty(buffer *b)                /* with the lock */
{
    if (b->samples) { free_samples(b->samples); bytes_now -= b->bytes; }
    if (b->stream) music_drop(b->stream);
    b->samples = NULL;
    b->stream = NULL;
    b->frames = b->bytes = b->owner = 0;
}

/* The memory is full: the sound that was not played for the longest time goes. The game forgets it too (UALAudioSubsystem::UnregisterSound),
 * and loads it again when it wants it. */
#define UNREGISTER 0x98AF7A10u
#define LOW_QUALITY 0xACu                   /* method */
#define SOUND_AT 0x30u                      /* USound: its place in the file, below 0 when it was read */
#define SOUND_BYTES 0x34u
#define REGISTERED 0x5Cu
#define SOUND_FLAGS 0x60u
#define STREAMED 4u
static struct { uint32_t subsystem, sound, loaded; } registering;   /* while the game loads a sound */
static uint32_t silent;

/* A sound for which there was no memory is an empty one to the game: after an error it keeps what it read, and reads it again at the next
 * try, until its heap is full. When the sound is wanted again, the game forgets the empty one and loads it anew. */
static void forget_silent(uint32_t sound)
{
    for (uint32_t i = 1; i <= BUFFERS; ++i) {
        if (!buffers[i].used || !buffers[i].silent || buffers[i].owner != sound || is_queued(i)) continue;
        --silent;
        buffers[i].silent = 0;
        g_ecx = registering.subsystem;
        guest_call(UNREGISTER, 1, &sound, 1);
        return;
    }
}

void __real_sub_98AF6050(void);             /* UALAudioSubsystem::RegisterSound(sound) */
void __wrap_sub_98AF6050(void);
void __wrap_sub_98AF6050(void)
{
    const uint64_t began = host_ticks_us();
    registering.subsystem = g_ecx;
    const uint32_t before = registering.sound, sound = ARG(0);      /* the engine asks again from within, when the sound is read */
    if (silent) forget_silent(sound);
    registering.sound = registering.loaded = sound;
    /* not for a stream, a sound that is there, or one that the engine makes smaller (LowQualitySound) */
    const int gaps = !before && !shots_as_before && !MEM32(sound + REGISTERED) && !(MEM32(sound + SOUND_FLAGS) & STREAMED) && (int32_t)MEM32(sound + SOUND_AT) > 0;
    g_ecx = registering.subsystem;
    if (gaps && !guest_call(MEM32(MEM32(registering.subsystem) + LOW_QUALITY), 0, NULL, 1)) files_gap_allow(sound + SOUND_BYTES);
    g_ecx = registering.subsystem;
    __real_sub_98AF6050();
    if (gaps) files_gap_allow(0);
    registering.sound = before;
    const uint32_t took = (uint32_t)(host_ticks_us() - began);
    if (took < 50) return;                  /* it was there already */
    load_us += took; ++loads;
    if (getenv("P2_EARS")) {
        char name[64], of[64] = "", package[64] = "";
        const uint32_t sound = registering.loaded, outer = OWNER(sound);
        object_name(name, sound);
        if (outer) { object_name(of, outer); if (OWNER(outer)) object_name(package, OWNER(outer)); }
        host_log("LOADED %s.%s.%s\n", package, of, name);
    }
    if (took > load_most) load_most = took;
}

static int drop_oldest(void)
{
    if (!registering.sound) return 0;
    uint32_t oldest = 0;
    for (uint32_t i = 1; i <= BUFFERS; ++i)
        if (buffers[i].used && buffers[i].samples && buffers[i].owner && (!oldest || buffers[i].played < buffers[oldest].played) && !is_queued(i)) oldest = i;
    if (!oldest) return 0;
    uint32_t sound = buffers[oldest].owner;
    ++dropped;
    g_ecx = registering.subsystem;
    guest_call(UNREGISTER, 1, &sound, 1);
    if (buffers[oldest].samples) { host_log("sound: the game did not let go of one\n"); buffers[oldest].owner = 0; }
    return 1;
}

void *sound_memory_dropping(uint32_t size)
{
    void *p;
    while (!(p = sound_memory(size))) {
        sound_lock(&lock);
        const int before = left_overs;
        free_left_overs();
        const int left = left_overs;
        sound_unlock(&lock);
        if (left) sound_wait(100);          /* the mixer is about to let go of some */
        else if (left == before && !drop_oldest()) break;
    }
    return p;
}

CDECL_(alGenBuffers)
{
    uint32_t *names = ARGP(uint32_t, 1), found = 0;
    static uint32_t from;                   /* a name rests before it is used again */
    for (uint32_t i = 0; i < BUFFERS && found < ARG(0); ++i) {
        const uint32_t name = 1 + from++ % BUFFERS;
        if (buffers[name].used) continue;
        memset(&buffers[name], 0, sizeof buffers[name]);
        buffers[name].used = 1;
        names[found++] = name;
    }
    if (found < ARG(0)) error = OUT_OF_MEMORY;
    return 0;
}
CDECL_(alDeleteBuffers)
{
    const uint32_t count = ARG(0), *names = ARGP(uint32_t, 1);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t name = names[i];
        if (!name || !buffer_of(name)) continue;
        settle(&buffers[name]);
        sound_lock(&lock);
        for (int s = 1; s <= SOURCES; ++s)
            for (int q = 0; q < sources[s].queued; ++q)
                if (sources[s].queue[q] == name) { sources[s].state = STOPPED; sources[s].queued = sources[s].done = 0; ++sources[s].changes; }
        empty(&buffers[name]);
        silent -= buffers[name].silent;
        buffers[name].used = buffers[name].silent = 0;
        sound_unlock(&lock);
    }
    return 0;
}
CDECL_(alBufferData)                        /* buffer, format, data, size, rate */
{
    const uint32_t name = ARG(0), format = ARG(1), size = ARG(3), rate = ARG(4), data = ARG(2);
    buffer *b = buffer_of(name);
    const uint32_t channels = format & 2 ? 2 : 1, width = format & 1 ? 2 : 1, frames = size / (channels * width), bytes = (frames + 1) * channels * 2;
    if (!b) return 0;
    if (format - 0x1100u > 3 || !rate) { error = INVALID_VALUE; return 0; }
    music *stream = music_of(GPTR(data), size);
    if (stream) {
        sound_lock(&lock);
        empty(b);
        *b = (buffer){.stream = stream, .frames = frames, .rate = music_rate(stream), .channels = music_channels(stream), .used = 1};
        sound_unlock(&lock);
        return 0;
    }
    if (music_is_note(GPTR(data), size)) return 0;          /* of a file that is closed by now */
    settle(b);
    sound_lock(&lock);
    empty(b);
    sound_unlock(&lock);
    if (!frames) return 0;
    int16_t *samples = sound_memory_dropping(bytes);
    if (!samples) {
        ++refused;
        if (registering.sound) { b->owner = registering.sound; b->silent = 1; ++silent; }
        return 0;
    }
    const files_gap *gap = files_gap_left();
    const int later = gap && gap->to >= data && gap->to + gap->size <= data + size;
#ifdef P2_SCENE_CHECK_BUILD
    if (!later) {                           /* the marks of a gap that nobody fills */
        static uint32_t looked, unread;
        uint32_t run = 0, most = 0;
        for (uint32_t i = 0; i < size; ++i) { run = MEM8(data + i) == 0xA5 ? run + 1 : 0; if (run > most) most = run; }
        unread += most > 256; ++looked;
        if (most > 256 || looked % 10 == 1) host_log("CHECK sounds given whole: %u, %u wrong\n", (unsigned)looked, (unsigned)unread);
    }
#endif
    if (later) ;
    else if (width == 2) memcpy(samples, GPTR(data), frames * channels * 2);
    else for (uint32_t i = 0; i < frames * channels; ++i) samples[i] = (int16_t)((MEM8(data + i) - 128) * 256);
    for (uint32_t c = 0; !later && c < channels; ++c) samples[frames * channels + c] = samples[(frames - 1) * channels + c];
    sound_lock(&lock);
    *b = (buffer){.samples = samples, .frames = frames, .rate = (int)rate, .channels = (int)channels, .bytes = bytes, .played = plays_so_far,
                  .owner = registering.sound, .used = 1, .waits = later};
    sound_unlock(&lock);
    if (later) sound_later_read(gap, samples, data, frames * channels * width, (int)width, (int)channels, &b->waits);
    bytes_now += bytes;
    if (bytes_now > bytes_most) bytes_most = bytes_now;
    return 0;
}

/* --------------------------------------------------------------------- sources */
CDECL_(alGenSources)
{
    uint32_t *names = ARGP(uint32_t, 1), found = 0;
    for (uint32_t i = 1; i <= SOURCES && found < ARG(0); ++i) {
        if (sources[i].used) continue;
        sources[i] = (source){.pitch = 1, .gain = 1, .reference = 1, .rolloff = 1, .state = INITIAL, .used = 1, .changes = sources[i].changes + 1};
        names[found++] = i;
    }
    if (found < ARG(0)) error = OUT_OF_MEMORY;
    return 0;
}
CDECL_(alDeleteSources)
{
    for (uint32_t i = 0; i < ARG(0); ++i) {
        source *s = source_of(MEM32(ARG(1) + 4 * i));
        if (!s) continue;
        sound_lock(&lock);
        ++s->changes;
        s->state = STOPPED;
        s->queued = s->done = s->used = 0;
        sound_unlock(&lock);
    }
    return 0;
}
CDECL_(alSourcef)
{
    source *s = source_of(ARG(0));
    const float value = ARGF(2);
    if (!s) return 0;
    if (!(value >= 0)) { error = INVALID_VALUE; return 0; }
    switch (ARG(1)) {
    case 0x1003: s->pitch = value; break;
    case 0x100A: s->gain = value; break;
    case 0x1020: s->reference = value; break;
    case 0x1021: s->rolloff = value; break;
    default: host_log("alSourcef %X\n", (unsigned)ARG(1));
    }
    return 0;
}
CDECL_(alSourcefv)
{
    source *s = source_of(ARG(0));
    if (!s) return 0;
    if (ARG(1) == 0x1004) memcpy(s->position, ARGP(void, 2), 12);
    else if (ARG(1) == 0x1006) memcpy(s->velocity, ARGP(void, 2), 12);
    else host_log("alSourcefv %X\n", (unsigned)ARG(1));
    return 0;
}
CDECL_(alSourcei)
{
    source *s = source_of(ARG(0));
    if (!s) return 0;
    switch (ARG(1)) {
    case 0x202: s->relative = ARG(2) != 0; break;
    case 0x1007: s->looping = ARG(2) != 0; break;
    case 0x1009:
        if (ARG(2) && !buffer_of(ARG(2))) break;
        sound_lock(&lock);
        ++s->changes;
        if (s->state != INITIAL) s->state = STOPPED;
        s->queue[0] = ARG(2);
        s->queued = ARG(2) != 0;
        s->done = 0;
        s->at = s->part = 0;
        sound_unlock(&lock);
        break;
    default: host_log("alSourcei %X\n", (unsigned)ARG(1));
    }
    return 0;
}
CDECL_(alGetSourcei)
{
    const source *s = source_of(ARG(0));
    if (!s) return 0;
    switch (ARG(1)) {
    case 0x1010: MEM32(ARG(2)) = (uint32_t)s->state; break;
    case 0x1015: MEM32(ARG(2)) = (uint32_t)s->queued; break;
    case 0x1016: MEM32(ARG(2)) = (uint32_t)s->done; break;
    default: host_log("alGetSourcei %X\n", (unsigned)ARG(1));
    }
    return 0;
}
CDECL_(alSourcePlay)
{
    source *s = source_of(ARG(0));
    if (!s) return 0;
    sound_lock(&lock);
    ++s->changes;
    if (s->state != PAUSED) {
        /* A stream that had run out goes on with what is new. OpenAL would play the old pieces again. */
        if (!s->queued || !buffers[s->queue[0]].stream) s->done = 0;
        s->at = s->part = 0;
        s->fresh = 1;
    }
    ++plays_so_far;
    for (int q = 0; q < s->queued; ++q) buffers[s->queue[q]].played = plays_so_far;
    s->state = s->queued ? PLAYING : STOPPED;
    sound_unlock(&lock);
    return 0;
}
CDECL_(alSourcePause)
{
    source *s = source_of(ARG(0));
    if (!s) return 0;
    sound_lock(&lock);
    ++s->changes;
    if (s->state == PLAYING) s->state = PAUSED;
    sound_unlock(&lock);
    return 0;
}
CDECL_(alSourceStop)
{
    source *s = source_of(ARG(0));
    if (!s) return 0;
    sound_lock(&lock);
    ++s->changes;
    if (s->state != INITIAL) { s->state = STOPPED; s->done = s->queued; }
    sound_unlock(&lock);
    return 0;
}
CDECL_(alSourceQueueBuffers)
{
    source *s = source_of(ARG(0));
    if (!s) return 0;
    sound_lock(&lock);
    ++s->changes;
    for (uint32_t i = 0; i < ARG(1); ++i) {
        const uint32_t name = MEM32(ARG(2) + 4 * i);
        if (!buffer_of(name)) continue;
        if (s->queued == QUEUE) { error = OUT_OF_MEMORY; break; }
        s->queue[s->queued++] = name;
    }
    sound_unlock(&lock);
    return 0;
}
CDECL_(alSourceUnqueueBuffers)
{
    source *s = source_of(ARG(0));
    const uint32_t count = ARG(1);
    if (!s) return 0;
    sound_lock(&lock);
    ++s->changes;
    if (count > (uint32_t)s->done) error = INVALID_VALUE;
    else {
        memcpy(ARGP(void, 2), s->queue, 4 * count);
        memmove(s->queue, s->queue + count, 4 * ((uint32_t)s->queued - count));
        s->queued -= (int)count;
        s->done -= (int)count;
    }
    sound_unlock(&lock);
    return 0;
}

/* ------------------------------------------------------- the listener and the rest */
CDECL_(alListenerfv)
{
    const float *v = ARGP(float, 1);
    switch (ARG(0)) {
    case 0x1004: memcpy(listener, v, 12); break;
    case 0x1006: memcpy(listener_velocity, v, 12); break;
    case 0x100F: memcpy(forward, v, 12); memcpy(up, v + 3, 12); break;
    default: host_log("alListenerfv %X\n", (unsigned)ARG(0));
    }
    return 0;
}
CDECL_(alGetError) { const uint32_t e = error; error = NO_ERROR; return e; }
CDECL_(alGetString) { static const char name[] = "Postal2Vita", none[] = ""; return ADDRESS(ARG(0) == 0xB004 ? none : name); }
CDECL_(alIsExtensionPresent) { return 0; }
CDECL_(alGetProcAddress) { return 0; }
CDECL_(alGetEnumValue) { return 0; }
CDECL_(alDisable) { return 0; }
CDECL_(alDistanceModel) { if (ARG(0) != 0xD002) host_log("alDistanceModel %X\n", (unsigned)ARG(0)); return 0; }
CDECL_(alDopplerFactor) { doppler = ARGF(0) > 0 ? ARGF(0) : 0; return 0; }
CDECL_(alcOpenDevice) { return sound_out_start() ? 1 : 0; }
CDECL_(alcCloseDevice) { return 1; }
CDECL_(alcCreateContext) { return 1; }
CDECL_(alcDestroyContext) { return 0; }
CDECL_(alcMakeContextCurrent) { return 1; }
CDECL_(alcProcessContext) { return 0; }
CDECL_(alcSuspendContext) { return 0; }     /* only gathers changes: the next alcProcessContext would make them */
CDECL_(alcIsExtensionPresent) { return 0; }
CDECL_(alcGetEnumValue) { return 0; }
CDECL_(alcGetString) { return 0; }

/* The game looks up 68 functions and calls 34; the others get an address that says its name when it is called. */
uint32_t sound_function(const char *name)
{
    int implemented;
    /* A copy: the list of imports keeps the text, and the game uses this memory again. It asks once for each name. */
    return strncmp(name, "al", 2) ? 0 : host_import_address("OpenAL32.dll", strdup(name), &implemented);
}
