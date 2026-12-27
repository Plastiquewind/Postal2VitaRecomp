/* The engine reads objects a few bytes at a time, tens of millions of times in a start: ByteOrderSerialize calls the
 * loader's Serialize, which sets up an exception frame and calls that of the open file, which copies from its buffer.
 * When the bytes are in the buffer, one copy does the same. The search for unused objects goes the same way through
 * all of them, to a Serialize that does nothing. Everything else goes on to the game's functions.
 * The linker leads all calls here (--wrap, in tools/vita_build.py and tools/boot.py). */
#include "shim.h"
#include "second_core.h"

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
        (serialize == READER_SERIALIZE && from_reader(archive, ARG(0), (int32_t)ARG(1)))) {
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
