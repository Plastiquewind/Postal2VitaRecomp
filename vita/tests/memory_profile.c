/* What fills the game's memory. With P2_PROFILE=n, counts what the engine's allocator hands out by the engine's own tag
 * and size, and after n frames prints it with the engine's list of objects by class, then ends the run. */
#include "shim.h"
#include <malloc.h>
#include <stdio.h>
#include <uchar.h>

#define GMALLOC 0x980F000Cu         /* Core's pointers to its allocator and log */
#define GLOG 0x980F0000u
#define STATIC_EXEC 0x98001CC1u     /* UObject::StaticExec */
#define BIG 0x8000u                 /* the engine takes larger blocks from Windows one by one */

void host_trace(void);
void scenario_frame(void);
typedef struct { uint32_t address, size, tag, load, from; } block;
#define SLOTS (1u << 21)
static block *blocks;
typedef struct { char name[60]; uint32_t bytes, count, big_bytes, big_count; } tag;
#define TAGS 60000
static tag tags[TAGS];
static uint32_t tag_count, original[8], table[8];

/* With P2_LEFT=TAG, the callers of each block with that tag are kept, and those of former levels are printed at the end. */
#define CALLERS 12
typedef struct { uint32_t at[CALLERS], bytes, count; } callers;
static callers from[20000];
static uint32_t froms;
extern char __executable_start, etext;
extern uint32_t host_level_loads;
static uint32_t who_calls(void)
{
    callers now = {{0}, 0, 0};
    const uint32_t *sp = (const uint32_t *)__builtin_frame_address(0);
    for (uint32_t i = 0, n = 0; i < 700 && n < CALLERS; ++i)
        if (sp[i] > ADDRESS(&__executable_start) && sp[i] < ADDRESS(&etext) && sp[i] & 1) now.at[n++] = sp[i];
    uint32_t i = 0;
    while (i < froms && memcmp(from[i].at, now.at, sizeof now.at)) ++i;
    if (i == froms && froms < 19999) from[froms++] = now;
    return i;
}

static block *slot_of(uint32_t address)
{
    uint32_t i = (address >> 3) * 2654435761u >> 11;
    while (blocks[i].address && blocks[i].address != address) i = (i + 1) % SLOTS;
    return &blocks[i];
}

static uint32_t tag_of(uint32_t name)
{
    static const char16_t none[] = u"none";
    static uint32_t seen[4096][2];
    uint32_t *known = seen[(name >> 1) % 4096];
    char text[60];
    w_narrow(text, name ? (const wchar16 *)GPTR(name) : (const wchar16 *)none, sizeof text);
    /* An object's name comes in a buffer that is used again, so the address alone does not tell the tag. */
    if (known[0] == name && known[1] && !strcmp(tags[known[1] - 1].name, text)) return known[1] - 1;
    uint32_t i = 0;
    while (i < tag_count && strcmp(tags[i].name, text)) ++i;
    if (i == TAGS) i = TAGS - 1;
    else if (i == tag_count) strcpy(tags[tag_count++].name, text);
    known[0] = name;
    known[1] = i + 1;
    return i;
}

static void add(uint32_t address, uint32_t size, uint32_t t)
{
    if (!address) return;
    static const char *left;
    if (!left) left = getenv("P2_LEFT") ? getenv("P2_LEFT") : "";
    *slot_of(address) = (block){address, size, t, host_level_loads, *left && !strncmp(tags[t].name, left, strlen(left)) ? who_calls() : 0};
    tags[t].bytes += size;
    ++tags[t].count;
    if (size > BIG) { tags[t].big_bytes += size; ++tags[t].big_count; }
    if (size >= 0x100000u) {
        fprintf(stderr, "LARGE %08X %u KB %s\n", (unsigned)address, (unsigned)(size >> 10), tags[t].name);
        host_trace();
    }
}

static void drop(uint32_t address)
{
    block *b = address ? slot_of(address) : NULL;
    if (!b || !b->address) return;
    tag *t = &tags[b->tag];
    t->bytes -= b->size;
    --t->count;
    if (b->size > BIG) { t->big_bytes -= b->size; --t->big_count; }
    b->address = 0;
    for (uint32_t i = ((uint32_t)(b - blocks) + 1) % SLOTS; blocks[i].address; i = (i + 1) % SLOTS) {
        block moved = blocks[i];                /* close the gap */
        blocks[i].address = 0;
        *slot_of(moved.address) = moved;
    }
}

/* thiscall: the object is in ecx, and guest_call leaves it there. */
WINAPI_(profile_Malloc, 2)
{
    uint32_t arguments[2] = {ARG(0), ARG(1)}, p = guest_call(original[0], 2, arguments, 1);
    drop(p);
    add(p, arguments[0], tag_of(arguments[1]));
    return p;
}
WINAPI_(profile_Realloc, 3)
{
    uint32_t arguments[3] = {ARG(0), ARG(1), ARG(2)}, p = guest_call(original[1], 3, arguments, 1);
    drop(arguments[0]);
    drop(p);
    add(p, arguments[1], tag_of(arguments[2]));
    return p;
}
WINAPI_(profile_Free, 1)
{
    uint32_t arguments[1] = {ARG(0)};
    drop(arguments[0]);
    return guest_call(original[2], 1, arguments, 1);
}

/* What lies around the array that esi points to, and its first elements of 36 bytes. */
void frames_line(void)
{
    if (!host_allocated || g_ebp < 0x10000u || g_esi < 0x80000000u) return;
    fprintf(stderr, "AROUND esi %08X:", (unsigned)g_esi);
    for (uint32_t i = 0; i < 48; ++i) fprintf(stderr, " %s%08X", i == 32 ? "| " : "", (unsigned)MEM32(g_esi - 128 + 4 * i));
    if (MEM32(g_esi) > 0x84000000u && MEM32(g_esi) < 0x94000000u)
        for (uint32_t i = 0; i < 18; ++i) fprintf(stderr, "%s%g/%08X", i % 9 ? " " : "\nELEMENT ", (double)MEMF(MEM32(g_esi) + 4 * i), (unsigned)MEM32(MEM32(g_esi) + 4 * i));
    fprintf(stderr, "\n");
}

static int frames_wanted(void)
{
    static int wanted = -1;
    const char *s = getenv("P2_PROFILE");
    if (wanted < 0) wanted = s ? atoi(s) : 0;
    return wanted;
}

void host_memory_watch(void)
{
    if (blocks || !frames_wanted() || !MEM32(GMALLOC)) return;
    uint32_t object = MEM32(GMALLOC);
    int implemented;
    blocks = calloc(SLOTS, sizeof *blocks);
    memcpy(original, GPTR(MEM32(object)), sizeof original);
    memcpy(table, original, sizeof table);
    table[0] = host_import_address("profile", "profile_Malloc", &implemented);
    table[1] = host_import_address("profile", "profile_Realloc", &implemented);
    table[2] = host_import_address("profile", "profile_Free", &implemented);
    MEM32(object) = ADDRESS(table);
}

static int larger(const void *a, const void *b)
{
    uint32_t x = ((const tag *)a)->bytes, y = ((const tag *)b)->bytes;
    return x < y ? 1 : x > y ? -1 : 0;
}

void host_frame(void)
{
    scenario_frame();
    static const char16_t command[] = u"OBJ LIST";
    static int frames;
    if (!frames_wanted() || ++frames < frames_wanted()) return;
    static const char16_t collect[] = u"OBJ GARBAGE";
    const uint32_t cleaning[2] = {ADDRESS(collect), MEM32(GLOG)};
    fprintf(stderr, "PROFILE before cleaning up %u KB, at most so far %u KB\n", (unsigned)(host_allocated >> 10),
            (unsigned)(host_allocated_peak >> 10));
    guest_call(STATIC_EXEC, 2, cleaning, 0);
    fprintf(stderr, "PROFILE after cleaning up %u KB\n", (unsigned)(host_allocated >> 10));
    const char *extra = getenv("P2_COMMANDS");              /* more console commands, separated by ; */
    for (char *next = extra ? strdup(extra) : NULL, *one; (one = strsep(&next, ";"));) {
        wchar16 wide[200];
        w_widen(wide, one, 200);
        const uint32_t more[2] = {ADDRESS(wide), MEM32(GLOG)};
        fprintf(stderr, "COMMAND %s\n", one);
        guest_call(STATIC_EXEC, 2, more, 0);
    }
    const char *dump = getenv("P2_DUMP");                   /* every block: address, size, content */
    FILE *file = dump ? fopen(dump, "wb") : NULL;
    for (uint32_t i = 0; file && i < SLOTS; ++i)
        if (blocks[i].address) { fwrite(&blocks[i], 8, 1, file); fwrite(GPTR(blocks[i].address), 1, blocks[i].size, file); }
    if (file) fclose(file);
    uint32_t bytes = 0, sizes[4] = {0};
    for (uint32_t i = 0; blocks && i < SLOTS; ++i) {
        uint32_t size = blocks[i].address ? blocks[i].size : 0;
        bytes += size;
        sizes[size > BIG ? 3 : size > 1024 ? 2 : size > 64] += size;
    }
    fprintf(stderr, "PROFILE live %u KB: blocks to 64 B %u, to 1 KB %u, to 32 KB %u, larger %u\n", (unsigned)(bytes >> 10),
            (unsigned)(sizes[0] >> 10), (unsigned)(sizes[1] >> 10), (unsigned)(sizes[2] >> 10), (unsigned)(sizes[3] >> 10));
    fprintf(stderr, "PROFILE from Windows %u KB, which take %u KB in units of 64 KB\n", (unsigned)(guest_memory_used >> 10),
            (unsigned)(guest_memory_units() * 64));
    for (uint32_t i = 0; blocks && i < SLOTS; ++i)
        if (blocks[i].address && blocks[i].size >= 0x100000u)
            fprintf(stderr, "PROFILE large block %08X %u KB\n", (unsigned)blocks[i].address, (unsigned)(blocks[i].size >> 10));
    /* newlib's allocator on the Vita adds 4 bytes to a block and rounds up to 8. */
    uint64_t vita = 0;
    for (uint32_t i = 0; blocks && i < SLOTS; ++i)
        if (blocks[i].address) vita += blocks[i].size + 4 < 16 ? 16 : (blocks[i].size + 11) & ~7u;
    fprintf(stderr, "PROFILE with newlib's allocator %u KB\n", (unsigned)(vita >> 10));
    extern uint32_t crt_allocated;
    fprintf(stderr, "PROFILE taken from the C library directly %u KB\n", (unsigned)(crt_allocated >> 10));
    struct mallinfo all = mallinfo();
    fprintf(stderr, "PROFILE C library: %u KB in use, with the profile's own %u KB\n", (unsigned)(all.uordblks >> 10),
            (unsigned)((SLOTS * sizeof *blocks) >> 10));
    const uint32_t arguments[2] = {ADDRESS(command), MEM32(GLOG)};
    guest_call(STATIC_EXEC, 2, arguments, 0);
    static const char16_t *const lists[] = {u"OBJ LIST CLASS=MeshAnimation", u"OBJ LIST CLASS=StaticMesh", u"OBJ LIST CLASS=Texture"};
    for (int i = 0; i < 3; ++i) {
        const uint32_t list[2] = {ADDRESS(lists[i]), MEM32(GLOG)};
        guest_call(STATIC_EXEC, 2, list, 0);
    }
    if (getenv("P2_LEFT")) {
        const char *const left = getenv("P2_LEFT");
        for (uint32_t i = 0; i < SLOTS; ++i) {
            if (!blocks[i].address || strncmp(tags[blocks[i].tag].name, left, strlen(left)) || blocks[i].load >= host_level_loads) continue;
            from[blocks[i].from].bytes += blocks[i].size;
            ++from[blocks[i].from].count;
        }
        for (uint32_t i = 0; i < froms; ++i) {
            if (!from[i].count) continue;
            fprintf(stderr, "LEFT %u blocks, %u bytes\nTRACE 00000000 00000000", (unsigned)from[i].count, (unsigned)from[i].bytes);
            for (int k = 0; k < CALLERS; ++k) fprintf(stderr, " %08X", (unsigned)from[i].at[k]);
            fprintf(stderr, "\n");
        }
    }
    qsort(tags, tag_count, sizeof *tags, larger);
    for (uint32_t i = 0; i < tag_count && i < (getenv("P2_TAGS") ? (uint32_t)atoi(getenv("P2_TAGS")) : 50u); ++i)
        fprintf(stderr, "TAG %-58s %8u KB in %7u, larger than 32 KB: %8u KB in %5u\n", tags[i].name,
                (unsigned)(tags[i].bytes >> 10), (unsigned)tags[i].count, (unsigned)(tags[i].big_bytes >> 10),
                (unsigned)tags[i].big_count);
    host_exit(0);
}
