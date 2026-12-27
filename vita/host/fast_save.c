/* A save walks through all objects three times: for the names and objects in it, for what those refer to, and to write them.
 * Two things took most of the time.
 *
 * - The bytes go to the file in about 1.5 million small pieces and 1.8 million packed numbers, each through several calls to a
 *   buffer of 4 KB. When the buffer has room, save_bytes and save_index put them there at once. The two walks that only look
 *   use an archive that ignores the bytes, so packing numbers for it is left out. fast_load.c calls both.
 * - Each property of an object is compared with its default, and the equal ones, about two thirds, are left out. The way from one
 *   property to the next leads over scattered memory. During a save each class's own properties are kept in a list, and
 *   save_skip passes over those with the same bytes as the default. The others go through the game's own comparison.
 *
 * save_begins, save_ends and save_skip are called from the translated code (HOOKS in tools/tune.py). With P2_SCENE_CHECK_BUILD
 * the original does each step too and the results are compared. */
#include <stdlib.h>
#include "shim.h"
#include "fast_save.h"

#define NOTHING_SERIALIZE 0x98004025u       /* FArchive::Serialize, empty */
#define SAVER_SERIALIZE 0x98003ABCu         /* Core: ULinkerSave::Serialize, passes on to its open file */
#define WRITER_SERIALIZE 0x98951267u        /* Postal2.exe: FArchiveFileWriter::Serialize */
#define SAVER_FILE 0x3Cu                    /* the saver's open file */
#define WRITER_AT 0x44u                     /* the writer: position, how much waits in the buffer, the buffer */
#define WRITER_COUNT 0x48u
#define WRITER_BUFFER 0x4Cu
#define WRITER_ROOM 0x1000u

#ifdef P2_SCENE_CHECK_BUILD
void __real_sub_9802A540(void);
void __real_sub_9806C8F0(void);
static uint32_t checked_bytes, checked_numbers, checked_properties, wrong;

static void original(void (*function)(void), uint32_t archive, uint32_t first, uint32_t second)
{
    const uint32_t esp = g_esp;
    g_esp -= 12;
    MEM32(g_esp) = 0;
    MEM32(g_esp + 4) = first;
    MEM32(g_esp + 8) = second;
    g_ecx = archive;
    function();
    g_esp = esp;
}
/* The original writes over what was put into the buffer, from the same state, and must leave the same. */
static void compare(void (*function)(void), uint32_t archive, uint32_t first, uint32_t second, uint32_t writer, uint32_t length)
{
    uint8_t ours[WRITER_ROOM];
    const uint32_t count = MEM32(writer + WRITER_COUNT) - length, at = MEM32(writer + WRITER_AT);
    uint8_t *to = (uint8_t *)GPTR(writer + WRITER_BUFFER + count);
    memcpy(ours, to, length);
    memset(to, 0xCC, length);
    MEM32(writer + WRITER_AT) = at - length;
    MEM32(writer + WRITER_COUNT) = count;
    original(function, archive, first, second);
    if ((MEM32(writer + WRITER_AT) != at || MEM32(writer + WRITER_COUNT) != count + length || memcmp(ours, to, length)) && ++wrong < 9)
        host_log("CHECK save: %u bytes differ\n", (unsigned)length);
}
#endif

/* Where the next `length` bytes of a save go, or NULL when the buffer has no room for them or the archive writes no file. */
static inline uint8_t *in_writer(uint32_t saver, uint32_t length, uint32_t *writer)
{
    const uint32_t file = MEM32(saver + SAVER_FILE);
    if (!file || MEM32(MEM32(file) + 4) != WRITER_SERIALIZE) return NULL;
    const uint32_t count = MEM32(file + WRITER_COUNT);
    if (count > WRITER_ROOM || length > WRITER_ROOM - count) return NULL;
    *writer = file;
    return (uint8_t *)GPTR(file + WRITER_BUFFER + count);
}
static inline void written(uint32_t writer, uint32_t length)
{
    MEM32(writer + WRITER_AT) += length;
    MEM32(writer + WRITER_COUNT) += length;
}

/* Both return 0 when the original has to do it. */
int save_bytes(uint32_t archive, uint32_t from, int32_t length)
{
    uint32_t writer;
    if (length <= 0 || MEM32(MEM32(archive) + 4) != SAVER_SERIALIZE) return 0;
    uint8_t *to = in_writer(archive, (uint32_t)length, &writer);
    if (!to) return 0;
    const uint8_t *bytes = (const uint8_t *)GPTR(from);
    if (length == 4) memcpy(to, bytes, 4);
    else if (length == 1) *to = *bytes;
    else memcpy(to, bytes, (size_t)length);
    written(writer, (uint32_t)length);
#ifdef P2_SCENE_CHECK_BUILD
    ++checked_bytes;
    compare(__real_sub_9802A540, archive, from, (uint32_t)length, writer, (uint32_t)length);
#endif
    return 1;
}

/* A number in one to five bytes: sign, more, 6 bits; then more, 7 bits. */
int save_index(uint32_t archive, uint32_t number)
{
    const uint32_t serialize = MEM32(MEM32(archive) + 4), value = MEM32(number), minus = value >> 31;
    if (serialize == NOTHING_SERIALIZE) {
#ifdef P2_SCENE_CHECK_BUILD
        ++checked_numbers;
        original(__real_sub_9806C8F0, archive, archive, number);
        if (MEM32(number) != value && ++wrong < 9) host_log("CHECK save: a number was changed\n");
#endif
        return 1;
    }
    uint32_t left = minus ? 0u - value : value, writer;
    if (serialize != SAVER_SERIALIZE || left >= 1u << 27) return 0;     /* the fifth byte is another one */
    uint8_t *to = in_writer(archive, 4, &writer), *p = to;
    if (!to) return 0;
    *p++ = (uint8_t)(minus << 7 | (left < 0x40 ? left : (left & 0x3F) | 0x40));
    for (left >>= 6; left; left >>= 7) *p++ = (uint8_t)(left < 0x80 ? left : (left & 0x7F) | 0x80);
    written(writer, (uint32_t)(p - to));
#ifdef P2_SCENE_CHECK_BUILD
    ++checked_numbers;
    compare(__real_sub_9806C8F0, archive, archive, number, writer, (uint32_t)(p - to));
    if (MEM32(number) != value && ++wrong < 9) host_log("CHECK save: a number was changed\n");
#endif
    return 1;
}

/* ---------------------------------------------------------------- properties */
#define CLASS 0x24u                         /* an object: its class */
#define SUPER 0x28u                         /* a class: the one it extends, for the test what an object is */
#define NEXT 0x2Cu                          /* a field: the next in its class */
#define CHILDREN 0x3Cu                      /* a class or structure: its first field */
#define TIMES 0x34u                         /* a property: how many elements, the size of one, its place in the object */
#define SIZE 0x38u
#define OFFSET 0x48u
#define EXTENDS 0x7Cu                       /* the method that gives the class or structure this one extends */
#define PROPERTY 0x981EDB18u                /* the class UProperty */
#define MATCHES 0x98001898u                 /* UProperty::Matches(object, defaults, element) */

typedef struct { uint32_t property, offset, bytes; } own_property;
typedef struct { uint32_t of, extends, count, last; own_property *own; } own_list;
#define LISTS 4096u                         /* a power of 2; a save has about 200 */
static own_list lists[LISTS];
static uint32_t list_count, saving;
static uint64_t began;

static void forget(void)
{
    for (uint32_t i = 0; i < LISTS && list_count; ++i) if (lists[i].of) free(lists[i].own);
    memset(lists, 0, sizeof lists);
    list_count = 0;
}
void save_begins(void);
void save_begins(void)
{
    uint32_t none;
    forget();
    files_written(&none, &none, &none);
    files_save(1);
    saving = 1;
    began = host_ticks_us();
}
void save_ends(void);
void save_ends(void)
{
    saving = 0;
    forget();
    uint32_t card, wait, kb;
    const uint32_t before = (uint32_t)((host_ticks_us() - began) / 1000);
    files_written(&card, &wait, &kb);
    files_save(0);
    host_log("save: %u ms, and %u ms for the last bytes; %u KB, the card needed %u ms, the game waited %u ms for it\n", (unsigned)before,
             (unsigned)((host_ticks_us() - began) / 1000 - before), (unsigned)kb, (unsigned)card, (unsigned)wait);
#ifdef P2_SCENE_CHECK_BUILD
    host_log("CHECK save: %u pieces, %u numbers, %u properties passed over, %u wrong\n", (unsigned)checked_bytes, (unsigned)checked_numbers, (unsigned)checked_properties,
             (unsigned)wrong);
#endif
}

static own_list *list_of(uint32_t type)
{
    uint32_t at = (type * 0x9E3779B1u) >> 20, room = 0, count = 0;
    while (lists[at].of && lists[at].of != type) at = (at + 1) & (LISTS - 1);
    own_list *l = &lists[at];
    if (l->of) return l;
    if (list_count >= LISTS / 4 * 3) return NULL;
    own_property *own = NULL;
    for (uint32_t field = MEM32(type + CHILDREN); field; field = MEM32(field + NEXT)) {
        uint32_t class = MEM32(field + CLASS);
        while (class && class != PROPERTY) class = MEM32(class + SUPER);
        if (!class) continue;
        if (count == room) {
            own_property *more = realloc(own, (room = room ? 2 * room : 8) * sizeof *own);
            if (!more) { free(own); return NULL; }
            own = more;
        }
        own[count++] = (own_property){field, MEM32(field + OFFSET), MEM32(field + TIMES) * MEM32(field + SIZE)};
    }
    const uint32_t esp = g_esp;
    g_esp -= 4;
    MEM32(g_esp) = 0;
    g_ecx = type;
    void_resolve(MEM32(MEM32(type) + EXTENDS))();
    g_esp = esp;
    *l = (own_list){type, g_eax, count, 0, own};
    ++list_count;
    return l;
}

static int same(const own_property *p, uint32_t object, uint32_t defaults, uint32_t room)
{
    if (!p->bytes || p->offset > room || p->bytes > room - p->offset) return 0;
    const void *a = GPTR(object + p->offset), *b = GPTR(defaults + p->offset);
    if (p->bytes == 4) { uint32_t x, y; memcpy(&x, a, 4); memcpy(&y, b, 4); return x == y; }
    return !memcmp(a, b, p->bytes);
}
#ifdef P2_SCENE_CHECK_BUILD
static void check_same(uint32_t property, uint32_t object, uint32_t defaults)
{
    for (uint32_t i = 0; i < MEM32(property + TIMES); ++i) {
        const uint32_t esp = g_esp;
        g_esp -= 16;
        MEM32(g_esp) = 0;
        MEM32(g_esp + 4) = object;
        MEM32(g_esp + 8) = defaults;
        MEM32(g_esp + 12) = i;
        g_ecx = property;
        void_resolve(MATCHES)();
        g_esp = esp;
        if (!g_eax && ++wrong < 9) host_log("CHECK save: a property that differs was passed over\n");
    }
    ++checked_properties;
}
#endif

/* Called in UStruct::SerializeTaggedProperties before it looks at a property. Its frame has the iterator (the class or
 * structure, the property), the object, the defaults and their size. Moves the iterator to the next property that may differ. */
void save_skip(void);
void save_skip(void)
{
    if (!saving) return;
    const uint32_t frame = g_ebp, iterator = frame - 0x270, object = MEM32(frame - 0x234), defaults = MEM32(frame - 0x24C), room = MEM32(frame - 0x238);
    const uint32_t property = MEM32(iterator + 4);
    if (!defaults || !property) return;
    own_list *l = list_of(MEM32(iterator));
    if (!l) return;
    uint32_t i = l->last + 1;               /* mostly the one after the last that differed */
    if (i >= l->count || l->own[i].property != property) for (i = 0; i < l->count && l->own[i].property != property; ++i) { }
    if (i == l->count) return;
    for (;;) {
        for (; i < l->count; ++i) {
            const own_property *p = &l->own[i];
            if (!same(p, object, defaults, room)) {
                l->last = i;
                MEM32(iterator) = l->of;
                MEM32(iterator + 4) = p->property;
                return;
            }
#ifdef P2_SCENE_CHECK_BUILD
            check_same(p->property, object, defaults);
#endif
        }
        if (!l->extends) { MEM32(iterator) = MEM32(iterator + 4) = 0; return; }
        l = list_of(l->extends);
        if (!l) return;                     /* the iterator is where it was */
        i = 0;
    }
}
