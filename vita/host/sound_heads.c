/* The heads of sounds that were not heard yet.
 *
 * When a sound is heard for the first time the game reads what stands around its samples (sound_later.c): the count of its bytes and the WAVE header before them, and
 * what follows. Those are up to three requests to the card, together 3 to 11 ms, and a weapon that is used for the first time has five such sounds in one frame. Here
 * the thread that reads samples gets these pieces after a level has been loaded, for all sounds but what people say: those are ten times as many, and come one at a
 * time. A short sound is read whole.
 *
 * The game's thread looks for the sounds and adds them; `wanted` tells the reader how far the table is good. A piece is used only after `ready` was set. */
#include "shim.h"
#include "objects.h"
#include "sound_later.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define MOST 2048u
#define FILES 64u
#define AT_ONCE 2000u                       /* objects looked at in one picture */
#define PICTURES 20u                        /* after a load, before the search */
#define BUFFER 0x400u                       /* of the engine: its first request goes up to the next multiple of this */
#define SHORT 0x3000u                       /* a rest below this is not left to the reader (GAP_LEAST in files.c) */
#define TAIL 0x200u
#define PLACE 0x30u                         /* of a sound: its place in the file, below 0 when it was read */
#define FLAGS 0x60u
#define STREAMED 4u

typedef struct { uint32_t file, place, head, tail_at, tail; uint8_t *bytes; int ready; } strip;
static strip strips[MOST];
static struct { uint32_t file; char *path; } files[FILES];
static uint32_t file_count, count;          /* the game's thread */
static volatile uint32_t wanted, tried;     /* the reader takes strips from `tried` up to `wanted` */
static volatile uint32_t bytes_held, read_us;
static uint32_t used, without, look_at, look_us;
#ifdef P2_SCENE_CHECK_BUILD
static uint32_t compared, wrong;
#endif
static int looks;
int sound_heads_as_before;                  /* a test command in phases.c */

static int by_place(const void *a, const void *b)
{
    const strip *x = a, *y = b;
    return x->file != y->file ? (x->file < y->file ? -1 : 1) : x->place < y->place ? -1 : x->place > y->place;
}
static int known(uint32_t file, uint32_t place)
{
    for (uint32_t i = 0; i < wanted; ++i) if (strips[i].place == place && strips[i].file == file) return 1;
    return 0;
}

/* ---- the game's thread: which sounds there are */
static int is_speech(const char *package)
{
    for (; *package; ++package) if (!strncasecmp(package, "dialog", 6)) return 1;
    return 0;
}
static uint32_t file_of(uint32_t package)
{
    static uint32_t last, last_file, last_loads;
    if (package == last && last_loads == host_level_loads) return last_file;
    char name[64], path[900];
    object_name(name, package);
    last = package; last_loads = host_level_loads; last_file = 0;
    if (is_speech(name)) return 0;
    const uint32_t file = files_cached(name, path);
    uint32_t i = 0;
    while (i < file_count && files[i].file != file) ++i;
    if (!file || i == FILES) return 0;
    if (i == file_count) { files[i].file = file; files[i].path = strdup(path); ++file_count; }
    return last_file = file;
}
static void look(void)
{
    static uint32_t class;
    const uint64_t began = host_ticks_us();
    const uint32_t list = MEM32(GOBJECTS), end = MEM32(GOBJECTS + 4), to = look_at + AT_ONCE < end ? look_at + AT_ONCE : end;
    if (!look_at) class = 0;
    for (; look_at < to && count < MOST; ++look_at) {
        const uint32_t object = MEM32(list + 4 * look_at);
        if (!object) continue;
        if (CLASS(object) != class) {
            char name[64];
            if (class || !CLASS(object)) continue;
            object_name(name, CLASS(object));
            if (strcmp(name, "Sound")) continue;
            class = CLASS(object);
        }
        const int32_t place = (int32_t)MEM32(object + PLACE);
        if (place <= 0 || (MEM32(object + FLAGS) & STREAMED)) continue;
        const uint32_t file = file_of(object_package(object));
        if (!file || known(file, (uint32_t)place)) continue;
        strips[count++] = (strip){.file = file, .place = (uint32_t)place};
    }
    look_us += (uint32_t)(host_ticks_us() - began);
    if (look_at < end && count < MOST) return;
    looks = 0;
    host_log("sound heads: %u new, %u in all, of %u files; %u objects looked at in %u us\n", (unsigned)(count - wanted), (unsigned)count, (unsigned)file_count,
             (unsigned)look_at, (unsigned)look_us);
    if (count == wanted) return;
    qsort(strips + wanted, count - wanted, sizeof *strips, by_place);
    __atomic_store_n(&wanted, count, __ATOMIC_RELEASE);
    sound_later_wake();
}
void sound_heads_picture(void)
{
    static uint32_t loads = 0xFFFFFFFFu, pictures;
    if (loads != host_level_loads) { loads = host_level_loads; pictures = 0; looks = 0; count = wanted; }
    if (pictures < PICTURES && ++pictures == PICTURES && sound_later_start()) { looks = 1; look_at = look_us = 0; }
    if (looks) look();
}

/* ---- the reader's thread */
static uint32_t whole_count(const uint8_t *p, uint32_t *length)     /* the engine's number of one to five bytes; a count is never below 0 */
{
    uint32_t value = p[0] & 0x3F, n = 1;
    if (p[0] & 0x40) for (uint32_t shift = 6; n < 5; shift += 7) { value |= (uint32_t)(p[n] & 0x7F) << shift; if (!(p[n++] & 0x80)) break; }
    *length = n;
    return value;
}
static uint32_t word(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static int more(int fd, uint8_t *to, uint32_t size, uint32_t at) { return !size || pread(fd, to, size, (off_t)at) == (ssize_t)size; }

static void read_strip(strip *s)
{
    static uint8_t piece[2 * BUFFER + SHORT + 16];
    const char *path = NULL;
    for (uint32_t i = 0; i < file_count; ++i) if (files[i].file == s->file) path = files[i].path;
    const int fd = path ? sound_later_open(path) : -1;
    if (fd < 0) return;
    const uint32_t first = BUFFER - s->place % BUFFER, least = first < 0x100 ? first + BUFFER : first;
    const ssize_t got = pread(fd, piece, least, (off_t)s->place);
    if (got < 64) return;
    uint32_t length, head = (uint32_t)got, tail = 0, tail_at = 0;
    const uint32_t size = whole_count(piece, &length), end = length + size;
    if (size > 0x4000000u) return;
    if (end <= first + SHORT) {
        if (end > head && !more(fd, piece + head, end - head, s->place + head)) return;
        head = end;
    } else {
        uint32_t part = length + 12;        /* RIFF, size, WAVE; then parts with a name and a size */
        while (part + 8 <= head && memcmp(piece + part, "data", 4)) {
            const uint32_t n = word(piece + part + 4);
            if (n > size) return;
            part += 8 + n + (n & 1);
        }
        if (part + 8 <= head) {
            const uint32_t samples = word(piece + part + 4), behind = part + 8 + samples;
            if (samples < size && behind >= head && behind < end && end - behind <= TAIL) { tail = end - behind; tail_at = s->place + behind; }
        }
        if (!more(fd, piece + head, tail, tail_at)) return;
    }
    uint8_t *bytes = malloc(head + tail);
    if (!bytes) return;
    memcpy(bytes, piece, head + tail);
    s->bytes = bytes; s->head = head; s->tail = tail; s->tail_at = tail_at;
    bytes_held += head + tail;
    __atomic_store_n(&s->ready, 1, __ATOMIC_RELEASE);
}
int sound_heads_next(void)
{
    if (tried == __atomic_load_n(&wanted, __ATOMIC_ACQUIRE)) return 0;
    const uint64_t began = host_ticks_us();
    read_strip(&strips[tried]);
    read_us += (uint32_t)(host_ticks_us() - began);
    __atomic_store_n(&tried, tried + 1, __ATOMIC_RELEASE);
    return 1;
}

/* ---- the game's thread, while it reads a sound */
static const strip *strip_at(uint32_t file, int64_t at, uint32_t size)
{
    const uint32_t n = sound_heads_as_before ? 0 : __atomic_load_n(&tried, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < n; ++i) {
        const strip *s = &strips[i];
        if (s->file != file || !__atomic_load_n(&s->ready, __ATOMIC_ACQUIRE)) continue;
        if ((at >= s->place && at + size <= (int64_t)s->place + s->head) || (at >= s->tail_at && at + size <= (int64_t)s->tail_at + s->tail)) return s;
    }
    return NULL;
}
uint32_t sound_heads_from(uint32_t file, int64_t at)
{
    const strip *s = strip_at(file, at, 1);
    return s && at >= s->place && at < (int64_t)s->place + s->head ? (uint32_t)(s->place + s->head - at) : 0;
}
int sound_heads_get(uint32_t file, int64_t at, void *to, uint32_t size)
{
    const strip *s = size ? strip_at(file, at, size) : NULL;
    if (!s) { ++without; return 0; }
    memcpy(to, at >= s->place && at + size <= (int64_t)s->place + s->head ? s->bytes + (at - s->place) : s->bytes + s->head + (at - s->tail_at), size);
    ++used;
#ifdef P2_SCENE_CHECK_BUILD
    static uint8_t again[0x4000];
    for (uint32_t i = 0; i < file_count; ++i) if (files[i].file == file && size <= sizeof again) {
        FILE *f = fopen(files[i].path, "rb");
        ++compared;
        if (!f || fseek(f, (long)at, SEEK_SET) || fread(again, 1, size, f) != size || memcmp(again, to, size)) {
            ++wrong;
            host_log("CHECK sound head of %s at %u is different\n", files[i].path, (unsigned)at);
        }
        if (f) fclose(f);
    }
#endif
    return 1;
}
void sound_heads_report(void)
{
    host_log("  sound heads: %u of %u read in %u ms, %u KB; %u pieces taken from them, %u read from the card\n", (unsigned)tried, (unsigned)wanted,
             (unsigned)(read_us / 1000), (unsigned)bytes_held >> 10, (unsigned)used, (unsigned)without);
#ifdef P2_SCENE_CHECK_BUILD
    host_log("CHECK sound heads: %u compared, %u wrong\n", (unsigned)compared, (unsigned)wrong);
#endif
    used = without = 0;
}
