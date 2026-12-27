/* The game's own allocator asks Windows for blocks of pages and relies on each starting at a multiple of 64 KB. */
#include "host.h"
#include <string.h>

#define UNIT 0x10000u
/* Only thread stacks and what the engine takes before its allocator is replaced. */
#define GUEST_HEAP_BASE 0x99200000u
#define GUEST_HEAP_SIZE 0x00800000u
#define UNITS (GUEST_HEAP_SIZE / UNIT)

static uint16_t length_at[UNITS];     /* units in the block that starts here */
static uint32_t bytes_at[UNITS];
static uint8_t taken[UNITS], dirty[UNITS];
static uint32_t hint;                 /* no free unit below it */
uint32_t guest_memory_used, guest_memory_peak;

int guest_heap_has(uint32_t address) { return address - GUEST_HEAP_BASE < GUEST_HEAP_SIZE; }

uint32_t guest_memory_units(void)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < UNITS; ++i) n += taken[i];
    return n;
}

uint32_t guest_reserve(uint32_t size)
{
    static int mapped;
    if (!mapped) {
        if (host_map_fixed(GUEST_HEAP_BASE, GUEST_HEAP_SIZE)) void_lift_trap(0, "no memory for the game");
        mapped = 1;
    }
    if (!size || size > GUEST_HEAP_SIZE) return 0;
    uint32_t need = (size + UNIT - 1) / UNIT, run = 0;
    while (hint < UNITS && taken[hint]) ++hint;
    for (uint32_t i = hint; i < UNITS; ++i) {
        run = taken[i] ? 0 : run + 1;
        if (run < need) continue;
        uint32_t first = i + 1 - need;
        for (uint32_t u = first; u <= i; ++u) {
            taken[u] = 1;
            if (dirty[u]) memset(GPTR(GUEST_HEAP_BASE + u * UNIT), 0, UNIT);
            dirty[u] = 1;
        }
        length_at[first] = (uint16_t)need;
        bytes_at[first] = (size + 0xFFFu) & ~0xFFFu;
        guest_memory_used += bytes_at[first];
        if (guest_memory_used > guest_memory_peak) guest_memory_peak = guest_memory_used;
        return GUEST_HEAP_BASE + first * UNIT;
    }
    host_log("out of memory: %u bytes wanted, %u in use\n", (unsigned)size, (unsigned)guest_memory_used);
    return 0;
}

static uint32_t unit_of(uint32_t address)
{
    uint32_t offset = address - GUEST_HEAP_BASE;
    return offset < GUEST_HEAP_SIZE && offset % UNIT == 0 && length_at[offset / UNIT] ? offset / UNIT : UNITS;
}

uint32_t guest_block_size(uint32_t address)
{
    uint32_t unit = unit_of(address);
    return unit < UNITS ? bytes_at[unit] : 0;
}

int guest_release(uint32_t address)
{
    uint32_t unit = unit_of(address);
    if (unit == UNITS) return -1;
    memset(taken + unit, 0, length_at[unit]);
    guest_memory_used -= bytes_at[unit];
    length_at[unit] = 0;
    if (unit < hint) hint = unit;
    return 0;
}
