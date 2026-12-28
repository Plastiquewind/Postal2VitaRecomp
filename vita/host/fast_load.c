/* The engine reads objects a few bytes at a time, tens of millions of times in a start: ByteOrderSerialize calls the
 * loader's Serialize, which sets up an exception frame and calls that of the open file, which copies from its buffer.
 * When the bytes are in the buffer, one copy does the same. The search for unused objects goes the same way through
 * all of them, to a Serialize that does nothing. Everything else goes on to the game's functions.
 * The linker leads all calls here (--wrap, in tools/vita_build.py and tools/boot.py).
 * zone_distances is called from the translated code (HOOKS in tools/tune.py). */
#include "shim.h"
#include "second_core.h"
#include "fast_save.h"

void __real_sub_9802A540(void);             /* Core: FArchive::ByteOrderSerialize(data, length), returns the archive */
void __real_sub_9805BAF0(void);             /* Core: ULinkerLoad::Serialize(data, length) */
void __real_sub_98965620(void);             /* Postal2.exe: FArchiveFileReader::Serialize(data, length) */
void __real_sub_98029D80(void);             /* Core: FArray::Add(count, size of one), returns the first new one's index */
void __real_sub_9806C8F0(void);             /* Core: operator<<(archive, compact index), returns the archive */
void __wrap_sub_98029D80(void);
void __wrap_sub_9806C8F0(void);
void __wrap_sub_9802A540(void);
void __wrap_sub_9805BAF0(void);
void __wrap_sub_98965620(void);
#define LOADER_SERIALIZE 0x980041A1u        /* as the tables of methods have them */
#define READER_SERIALIZE 0x989514D3u
#define NOTHING_SERIALIZE 0x98004025u       /* FArchive::Serialize, empty */
#define IS_LOADING 0x10u                    /* an archive: whether it loads, and saves */
#define IS_SAVING 0x14u
#define LOADER_FILE 0x450u                  /* the loader's open file */
#define READER_AT 0x48u                     /* the reader: position, the buffer's place in the file, its size, the buffer */
#define READER_START 0x4Cu
#define READER_COUNT 0x50u
#define READER_BUFFER 0x54u

static inline int from_reader(uint32_t reader, uint32_t to, int32_t length)
{
    uint32_t at = MEM32(reader + READER_AT), offset = at - MEM32(reader + READER_START), count = MEM32(reader + READER_COUNT);
    if (length <= 0 || offset > count || (uint32_t)length > count - offset) return 0;
    const uint8_t *from = (const uint8_t *)GPTR(reader + READER_BUFFER + offset);
    uint8_t *out = (uint8_t *)GPTR(to);
    if (length == 4) memcpy(out, from, 4);
    else if (length == 1) *out = *from;
    else memcpy(out, from, (size_t)length);
    MEM32(reader + READER_AT) = at + (uint32_t)length;
    return 1;
}
static inline int from_loader(uint32_t loader, uint32_t to, int32_t length)
{
    uint32_t reader = MEM32(loader + LOADER_FILE);
    return reader && MEM32(MEM32(reader) + 4) == READER_SERIALIZE && from_reader(reader, to, length);
}

void __wrap_sub_9802A540(void)
{
    second_core_finish();
    uint32_t archive = g_ecx, serialize = MEM32(MEM32(archive) + 4);
    if (serialize == NOTHING_SERIALIZE || (serialize == LOADER_SERIALIZE && from_loader(archive, ARG(0), (int32_t)ARG(1))) ||
        (serialize == READER_SERIALIZE && from_reader(archive, ARG(0), (int32_t)ARG(1))) || save_bytes(archive, ARG(0), (int32_t)ARG(1))) {
        g_eax = archive;
        g_esp += 12;
        return;
    }
    __real_sub_9802A540();
}
void __wrap_sub_9805BAF0(void)
{
    second_core_finish();
    if (from_loader(g_ecx, ARG(0), (int32_t)ARG(1))) { g_esp += 12; return; }
    __real_sub_9805BAF0();
}
void __wrap_sub_98965620(void)
{
    second_core_finish();
    if (from_reader(g_ecx, ARG(0), (int32_t)ARG(1))) { g_esp += 12; return; }
    __real_sub_98965620();
}

/* The array has its count at 4 and its room at 8. */
void __wrap_sub_98029D80(void)
{
    uint32_t array = g_ecx, first = MEM32(array + 4);
    int32_t count = (int32_t)(first + ARG(0));
    if (count > (int32_t)MEM32(array + 8)) { __real_sub_98029D80(); return; }
    MEM32(array + 4) = (uint32_t)count;
    g_eax = first;
    g_esp += 12;
}

/* A number in one to five bytes: sign, more, 6 bits; then more, 7 bits. */
void __wrap_sub_9806C8F0(void)
{
    uint32_t archive = ARG(0), reader = 0;
    if (!MEM32(archive + IS_SAVING) && !MEM32(archive + IS_LOADING) && MEM32(MEM32(archive) + 4) == NOTHING_SERIALIZE) { g_eax = archive; g_esp += 4; return; }
    if (MEM32(archive + IS_SAVING) && !MEM32(archive + IS_LOADING) && save_index(archive, ARG(1))) { g_eax = archive; g_esp += 4; return; }
    if (MEM32(archive + IS_LOADING) && !MEM32(archive + IS_SAVING) && MEM32(MEM32(archive) + 4) == LOADER_SERIALIZE) reader = MEM32(archive + LOADER_FILE);
    if (!reader || MEM32(MEM32(reader) + 4) != READER_SERIALIZE) { __real_sub_9806C8F0(); return; }
    uint32_t at = MEM32(reader + READER_AT), offset = at - MEM32(reader + READER_START), count = MEM32(reader + READER_COUNT);
    if (offset > count || count - offset < 5) { __real_sub_9806C8F0(); return; }
    const uint8_t *from = (const uint8_t *)GPTR(reader + READER_BUFFER + offset), *p = from;
    uint32_t first = *p++, value = first & 0x3F, more = first & 0x40;
    for (int shift = 6; more; shift += 7) {
        uint32_t next = *p++;
        if (shift == 27) { value += next << 27; break; }     /* the fifth has no such bit */
        value += (next & 0x7F) << shift;
        more = next & 0x80;
    }
    MEM32(ARG(1)) = first & 0x80 ? 0u - value : value;
    MEM32(reader + READER_AT) = at + (uint32_t)(p - from);
    g_eax = archive;
    g_esp += 4;
}

/* UGameEngine::LoadMap finds how many zones lie between each two of the 256. It starts from the zones that see each other, and
 * in each of 255 rounds a zone comes to reach what the zones it reaches do. All rounds are done, though mostly nothing changes
 * after a few. Once a round leaves the reached zones as they were, the later ones change nothing either, so they are left out.
 * Called before each round with its number in ecx; 256 ends the loop. What the loop leaves in its own variables is not used after it.
 * With P2_SCENE_CHECK_BUILD the original does all rounds, and the distances are compared. */
#define ZONES 256u
typedef struct { uint32_t reached[ZONES][ZONES / 32]; } zone_sets;

static uint32_t find_distances(const zone_sets *seen, uint8_t *distances)
{
    static zone_sets sets[2];
    zone_sets *now = &sets[0], *next = &sets[1];
    *now = *seen;
    uint32_t round = 1;
    for (; round < ZONES; ++round) {
        memset(next, 0, sizeof *next);
        for (uint32_t from = 0; from < ZONES; ++from)
            for (uint32_t word = 0; word < ZONES / 32; ++word)
                for (uint32_t left = now->reached[from][word]; left; left &= left - 1) {
                    const uint32_t to = 32 * word + (uint32_t)__builtin_ctz(left);
                    uint8_t *distance = &distances[from * ZONES + to];
                    if (*distance > round) *distance = (uint8_t)round;
                    for (uint32_t i = 0; i < ZONES / 32; ++i) next->reached[from][i] |= now->reached[to][i];
                }
        if (!memcmp(now, next, sizeof *now)) break;
        zone_sets *other = now;
        now = next;
        next = other;
    }
    return round;
}

void zone_distances(void);
void zone_distances(void)
{
    const uint32_t ebp = g_ebp, level = MEM32(MEM32(ebp - 0x565Cu) + 0x110u);
    uint8_t *distances = (uint8_t *)GPTR(level + 0x114u);
#ifdef P2_SCENE_CHECK_BUILD
    static uint8_t expected[ZONES * ZONES];
    if (g_ecx == 1) {
        memcpy(expected, distances, sizeof expected);
        const uint32_t rounds = find_distances((const zone_sets *)GPTR(ebp - 0x3614u), expected);
        host_log("CHECK zone distances: %u rounds\n", (unsigned)rounds);
    } else if (g_ecx == ZONES) {
        uint32_t wrong = 0, near = 0;
        for (uint32_t i = 0; i < sizeof expected; ++i) { wrong += expected[i] != distances[i]; near += distances[i] != 0 && distances[i] != 255; }
        host_log("CHECK zone distances: %u wrong of %u, %u between zones that reach each other\n", (unsigned)wrong, (unsigned)sizeof expected, (unsigned)near);
    }
#else
    if (g_ecx != 1) return;
    find_distances((const zone_sets *)GPTR(ebp - 0x3614u), distances);
    g_ecx = ZONES;
#endif
}
