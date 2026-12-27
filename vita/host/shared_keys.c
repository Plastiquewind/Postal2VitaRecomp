/* The keys of animations, each content once. A mesh's animations are some 400,000 small lists of rotations, positions and
 * times, a third of what a level needs, and half of them have the same content as another one: characters share movements,
 * and many bones stand still. After the engine has read an animation, its lists come here. The engine never changes them,
 * and frees them through its allocator, which asks shared_has (allocator.c). */
#include "shim.h"
#include "shared_keys.h"
#include <malloc.h>

void __real_sub_984A1660(void);             /* Engine: UMeshAnimation::Serialize(archive) */
void __wrap_sub_984A1660(void);
#define GMALLOC 0x980F000Cu
#define IS_LOADING 0x10u
#define IS_SAVING 0x14u
/* A list is an address, a count and the room. The animation has its movements at 38, of 88 bytes with their tracks at 24;
 * a track has 40 bytes: flags, then the three lists. */
#define MOVEMENTS 0x38u
#define MOVEMENT 88u
#define TRACKS 0x24u
#define TRACK 40u

/* Chunks fill a unit of 64 KB each, but for its last 16 bytes, so an address tells whether it is in one. In those bytes
 * the C library puts what it needs in front of the next block, and with newlib that block itself can start there. In a
 * chunk: how many contents live, how far it is filled; then the contents, each behind a word with its users and its length
 * in words. */
#define UNIT 0x10000u
#define CHUNK (UNIT - 16u)
#define LENGTH_BITS 14
#define WORDS(head) ((head) & ((1u << LENGTH_BITS) - 1))
#define MOST_USERS ((1u << (32 - LENGTH_BITS)) - 1)
typedef struct { uint32_t live, end; } chunk;
static uint8_t is_chunk[8192];
static chunk *open_chunk;

#define GONE 1u
static uint32_t *table, slots, filled;      /* addresses of contents; `filled` counts those gone too */
static uint32_t lists, contents, bytes, chunks;

int shared_has(uint32_t address) { return (address & (UNIT - 1)) < CHUNK && is_chunk[address >> 19] >> (address >> 16 & 7) & 1; }
uint32_t shared_size(uint32_t address) { return 4 * WORDS(MEM32(address - 4)); }

static uint32_t hash_of(const uint32_t *words, uint32_t count)
{
    uint32_t hash = count;
    for (uint32_t i = 0; i < count; ++i) { hash = (hash ^ words[i]) * 0x5BD1E995u; hash ^= hash >> 15; }
    return hash;
}
static int grow(void)
{
    uint32_t more = slots, *old = table, before = slots;
    if (!more) more = 16384;
    else if (contents > slots / 2) more *= 2;
    uint32_t *next = calloc(more, sizeof *next);
    if (!next) return 0;
    table = next;
    slots = more;
    filled = 0;
    for (uint32_t i = 0; i < before; ++i) {
        if (old[i] <= GONE) continue;
        uint32_t at = hash_of((const uint32_t *)GPTR(old[i]), WORDS(MEM32(old[i] - 4))) & (slots - 1);
        while (table[at]) at = (at + 1) & (slots - 1);
        table[at] = old[i];
        ++filled;
    }
    free(old);
    return 1;
}

static void drop_chunk(chunk *c)
{
    uint32_t address = ADDRESS(c);
    is_chunk[address >> 19] &= (uint8_t)~(1u << (address >> 16 & 7));
    free(c);
    host_allocated -= CHUNK;
    --chunks;
}
static uint32_t place(const uint32_t *words, uint32_t count)
{
    uint32_t need = 4 * (count + 1);
    if (!open_chunk || open_chunk->end + need > CHUNK) {
        chunk *fresh = memalign(UNIT, CHUNK);
        if (!fresh) return 0;
        *fresh = (chunk){0, sizeof *fresh};
        if (open_chunk && !open_chunk->live) drop_chunk(open_chunk);
        open_chunk = fresh;
        is_chunk[ADDRESS(fresh) >> 19] |= (uint8_t)(1u << (ADDRESS(fresh) >> 16 & 7));
        host_allocated += CHUNK;
        if (host_allocated > host_allocated_peak) host_allocated_peak = host_allocated;
        ++chunks;
    }
    uint32_t address = ADDRESS(open_chunk) + open_chunk->end + 4;
    MEM32(address - 4) = 1u << LENGTH_BITS | count;
    memcpy(GPTR(address), words, 4 * count);
    open_chunk->end += need;
    ++open_chunk->live;
    ++contents;
    bytes += need;
    return address;
}

/* The address of this content, with one user more. 0: no memory. */
static uint32_t share(const uint32_t *words, uint32_t count)
{
    if (4 * (filled + 1) > 3 * slots && !grow()) return 0;
    uint32_t at = hash_of(words, count) & (slots - 1), free_at = slots;
    for (; table[at]; at = (at + 1) & (slots - 1)) {
        if (table[at] == GONE) { if (free_at == slots) free_at = at; continue; }
        uint32_t head = MEM32(table[at] - 4);
        if (WORDS(head) != count || head >> LENGTH_BITS == MOST_USERS || memcmp(GPTR(table[at]), words, 4 * count)) continue;
        MEM32(table[at] - 4) = head + (1u << LENGTH_BITS);
        ++lists;
        return table[at];
    }
    uint32_t address = place(words, count);
    if (!address) return 0;
    if (free_at == slots) { free_at = at; ++filled; }
    table[free_at] = address;
    ++lists;
    return address;
}
void shared_free(uint32_t address)
{
    uint32_t head = MEM32(address - 4), count = WORDS(head);
    --lists;
    if (head >> LENGTH_BITS > 1) { MEM32(address - 4) = head - (1u << LENGTH_BITS); return; }
    uint32_t at = hash_of((const uint32_t *)GPTR(address), count) & (slots - 1);
    while (table[at] && table[at] != address) at = (at + 1) & (slots - 1);
    if (table[at] != address) void_lift_trap(address, "shared keys were changed");
    table[at] = GONE;
    --contents;
    bytes -= 4 * (count + 1);
    chunk *of = (chunk *)GPTR(address & ~(UNIT - 1));
    if (--of->live) return;
    if (of == open_chunk) of->end = sizeof *of;
    else drop_chunk(of);
}

static void take_list(uint32_t list, uint32_t words)
{
    uint32_t old = MEM32(list), count = MEM32(list + 4) * words;
    if (!old || !count || count > (CHUNK - sizeof(chunk)) / 4 - 1 || guest_heap_has(old) || shared_has(old)) return;
    uint32_t now = share((const uint32_t *)GPTR(old), count);
    if (!now) return;
    MEM32(list) = now;
    MEM32(list + 8) = MEM32(list + 4);
    g_ecx = MEM32(GMALLOC);
    guest_call(MEM32(MEM32(g_ecx) + 8), 1, &old, 1);
}
void __wrap_sub_984A1660(void)
{
    uint32_t animation = g_ecx, archive = ARG(0);
    __real_sub_984A1660();
    if (!MEM32(archive + IS_LOADING) || MEM32(archive + IS_SAVING)) return;
    uint32_t movement = MEM32(animation + MOVEMENTS), movements = MEM32(animation + MOVEMENTS + 4);
    for (uint32_t i = 0; i < movements; ++i, movement += MOVEMENT) {
        uint32_t track = MEM32(movement + TRACKS), tracks = MEM32(movement + TRACKS + 4);
        for (uint32_t j = 0; j < tracks; ++j, track += TRACK) {
            take_list(track + 4, 4);
            take_list(track + 16, 3);
            take_list(track + 28, 1);
        }
    }
}

/* With `check`, whether all contents are as they were: a changed one is no longer where its hash says. */
void shared_report(int check)
{
    uint32_t wrong = 0;
    for (uint32_t i = 0; check && i < slots; ++i) {
        if (table[i] <= GONE) continue;
        uint32_t at = hash_of((const uint32_t *)GPTR(table[i]), WORDS(MEM32(table[i] - 4))) & (slots - 1);
        while (table[at] && at != i) at = (at + 1) & (slots - 1);
        wrong += at != i;
    }
    host_log("animation keys: %u lists, %u contents, %u KB in %u chunks", (unsigned)lists, (unsigned)contents, (unsigned)(bytes >> 10), (unsigned)chunks);
    if (check) host_log(", %u changed", (unsigned)wrong);
    host_log("\n");
}
