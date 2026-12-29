/* The actors that the engine can find by place (FCollisionHash), in one table: a search for those near (983A7C60, line_checks.c) with a wide radius went
 * through thousands of cells, 7 to 13 ms on the Vita. With the table it looks at the place of each actor, a few thousand in a row.
 *
 * The answers come in the order that the game gives: by the first cell that both the search and the actor touch, and in one cell the last to
 * enter first. So the table keeps the cells that an actor entered, and a number that grows with each entry.
 *
 * It also repairs the lists. Leaving them, an actor looks into the cells that its present size and place give; if those are others than it
 * entered, links to it stay, and point at freed memory once it is dead (stale_links.c). The number of links tells, and the rest is taken out here. */
#include "shim.h"
#include "objects.h"
#include "near_actors.h"
#include <string.h>

void __real_sub_983A7FB0(void);             /* FCollisionHash::AddActor(actor) */
void __wrap_sub_983A7FB0(void);
void __real_sub_983A88C0(void);             /* RemoveActor(actor) */
void __wrap_sub_983A88C0(void);
void __real_sub_983A65D0(void);             /* its destructor */
void __wrap_sub_983A65D0(void);

#define EXTENT 0x9822A64Bu                  /* GetActorExtent(actor, x from, to, y from, to, z from, to) */
#define LINKS 0x9869AF88u                   /* how many are in use, of all together */
#define UNUSED 0x10004u
#define X_KEYS 0x9869AF98u
#define Y_KEYS 0x986AAF98u
#define Z_KEYS 0x986BAF98u
#define ACTOR_PLACE 0xE0u

enum { MOST = 16384, SLOTS = 32768, TABLES = 3 };
typedef struct { int16_t from[3], to[3]; uint32_t entered; } cells;     /* cells: 0 to 3FFF */
typedef struct {
    uint32_t search, count, broken;
    float x[MOST], y[MOST], z[MOST];
    uint32_t actor[MOST], class[MOST];
    cells at[MOST];
    uint16_t slot[SLOTS];                   /* by actor: place in the table + 1 */
} table;
static table *tables[TABLES];
static uint32_t entries;

static table *table_of(uint32_t search, int make)
{
    for (int i = 0; i < TABLES; ++i) if (tables[i] && tables[i]->search == search) return tables[i];
    if (!make) return NULL;
    for (int i = 0; i < TABLES; ++i) {
        if (tables[i] && tables[i]->search) continue;
        if (!tables[i] && !(tables[i] = malloc(sizeof(table)))) return NULL;
        memset(tables[i], 0, sizeof(table));
        tables[i]->search = search;
        return tables[i];
    }
    return NULL;
}
static inline uint32_t home(uint32_t actor) { return ((actor >> 4) * 0x9E3779B1u) >> 17; }
static uint32_t slot_of(const table *t, uint32_t actor)
{
    uint32_t i = home(actor);
    while (t->slot[i] && t->actor[t->slot[i] - 1] != actor) i = (i + 1) & (SLOTS - 1);
    return i;
}
static void forget(table *t, uint32_t slot)
{
    const uint32_t n = t->slot[slot] - 1u, last = --t->count;
    if (n != last) {
        t->slot[slot_of(t, t->actor[last])] = (uint16_t)(n + 1);
        t->x[n] = t->x[last]; t->y[n] = t->y[last]; t->z[n] = t->z[last]; t->actor[n] = t->actor[last]; t->class[n] = t->class[last]; t->at[n] = t->at[last];
        /* the actor's own slot still names n, whose actor is another now: it goes below */
    }
    for (uint32_t hole = slot, i = slot;;) {        /* those that were pushed on move up */
        t->slot[hole] = 0;
        for (;;) {
            i = (i + 1) & (SLOTS - 1);
            if (!t->slot[i]) return;
            const uint32_t h = home(t->actor[t->slot[i] - 1]);
            if (hole <= i ? (h <= hole || h > i) : (h <= hole && h > i)) break;
        }
        t->slot[hole] = t->slot[i];
        hole = i;
    }
}

void __wrap_sub_983A7FB0(void)
{
    const uint32_t search = g_ecx, actor = MEM32(g_esp + 4), before = MEM32(LINKS);
    __real_sub_983A7FB0();
    if (MEM32(LINKS) == before) return;     /* dead, or not to be found */
    table *t = table_of(search, 1);
    if (!t || t->broken) return;
    const uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx;
    int32_t c[6];
    const uint32_t arguments[7] = {actor, ADDRESS(&c[0]), ADDRESS(&c[1]), ADDRESS(&c[2]), ADDRESS(&c[3]), ADDRESS(&c[4]), ADDRESS(&c[5])};
    g_ecx = search;
    guest_call(EXTENT, 7, arguments, 1);
    g_eax = eax; g_ecx = ecx; g_edx = edx;
    const uint32_t slot = slot_of(t, actor);
    if (!t->slot[slot]) {
        if (t->count == MOST) { t->broken = 1; host_log("near actors: more than %u, searches go by cells\n", (unsigned)MOST); return; }
        t->slot[slot] = (uint16_t)++t->count;
    }
    const uint32_t n = t->slot[slot] - 1u;
    t->actor[n] = actor;
    t->class[n] = CLASS(actor);
    t->x[n] = MEMF(actor + ACTOR_PLACE); t->y[n] = MEMF(actor + ACTOR_PLACE + 4); t->z[n] = MEMF(actor + ACTOR_PLACE + 8);
    t->at[n] = (cells){{(int16_t)c[0], (int16_t)c[2], (int16_t)c[4]}, {(int16_t)c[1], (int16_t)c[3], (int16_t)c[5]}, ++entries};
}

static uint32_t links_of(const cells *c)
{
    uint32_t n = 1;
    for (int i = 0; i < 3; ++i) n *= c->to[i] >= c->from[i] ? (uint32_t)(c->to[i] - c->from[i]) + 1u : 0;
    return n;
}
void __wrap_sub_983A88C0(void)
{
    const uint32_t search = g_ecx, actor = MEM32(g_esp + 4), before = MEM32(LINKS);
    __real_sub_983A88C0();
    table *t = table_of(search, 0);
    if (!t || t->broken) return;
    const uint32_t slot = slot_of(t, actor);
    if (!t->slot[slot]) return;
    const cells c = t->at[t->slot[slot] - 1];
    uint32_t left = links_of(&c) - (before - MEM32(LINKS));
    if (left && left <= links_of(&c)) {
        static uint32_t told;
        if (told++ < 20) { char name[64]; object_name(name, CLASS(actor)); host_log("STALE %s %08X left %u links behind, taken out\n", name, (unsigned)actor, (unsigned)left); }
        const uint32_t *xs = (const uint32_t *)GPTR(X_KEYS), *ys = (const uint32_t *)GPTR(Y_KEYS), *zs = (const uint32_t *)GPTR(Z_KEYS);
        for (int32_t x = c.from[0]; x <= c.to[0]; ++x) for (int32_t y = c.from[1]; y <= c.to[1]; ++y) for (int32_t z = c.from[2]; z <= c.to[2]; ++z)
            for (uint32_t at = search + 4 + 4 * (xs[x] ^ ys[y] ^ zs[z]), link; (link = MEM32(at)) != 0;) {
                if (MEM32(link) != actor) { at = link + 4; continue; }
                MEM32(at) = MEM32(link + 4);
                MEM32(link + 4) = MEM32(search + UNUSED);
                MEM32(search + UNUSED) = link;
                --MEM32(LINKS);
            }
    }
    forget(t, slot);
}
void __wrap_sub_983A65D0(void)
{
    table *t = table_of(g_ecx, 0);
    if (t) t->search = 0;
    __real_sub_983A65D0();
}

typedef struct { uint64_t place; uint32_t later, actor; } answer;       /* place: the first cell in common */
static answer found[MOST];
static int earlier(const void *a, const void *b)
{
    const answer *p = a, *q = b;
    if (p->place != q->place) return p->place < q->place ? -1 : 1;
    return p->later < q->later ? -1 : p->later > q->later;
}
/* Whether a class is `wanted` or comes from it. A level has some hundred classes. */
static int comes_from(uint32_t class, uint32_t wanted)
{
    static struct { uint32_t class, wanted, loads, yes; } known[256];
    const uint32_t at = ((class ^ wanted * 31u) * 0x9E3779B1u) >> 24;
    if (known[at].class != class || known[at].wanted != wanted || known[at].loads != host_level_loads) {
        uint32_t c = class;
        while (c && c != wanted) c = MEM32(c + 0x28);
        known[at].class = class; known[at].wanted = wanted; known[at].loads = host_level_loads; known[at].yes = c != 0;
    }
    return (int)known[at].yes;
}
int near_actors_search(uint32_t search, const float place[3], float radius, const int32_t from[3], const int32_t to[3], uint32_t *actors, uint32_t class)
{
    const table *t = table_of(search, 0);
    if (!t || t->broken) return -1;
    const float px = place[0], py = place[1], pz = place[2], most = radius * radius;
    uint32_t n = 0;
    for (uint32_t i = 0, count = t->count; i < count;) {
        /* eight at a time: most are far away */
        const uint32_t end = i + 8 < count ? i + 8 : count;
        float d[8];
        uint32_t near = 0;
        for (uint32_t k = 0; k < end - i; ++k) {
            const float dx = t->x[i + k] - px, dy = t->y[i + k] - py, dz = t->z[i + k] - pz;
            d[k] = (dx * dx + dy * dy) + dz * dz;
        }
        for (uint32_t k = 0; k < end - i; ++k) near |= (uint32_t)(most > d[k]) << k;
        for (; near; near &= near - 1) {
            const uint32_t at = i + (uint32_t)__builtin_ctz(near);
            if (class && !comes_from(t->class[at], class)) continue;
            const cells *c = &t->at[at];
            uint64_t key = 0;
            int apart = 0;
            for (int k = 0; k < 3; ++k) {
                const int32_t first = c->from[k] > from[k] ? c->from[k] : from[k];
                if (first > to[k] || first > c->to[k]) apart = 1;
                key = key << 14 | (uint32_t)first;
            }
            if (!apart) found[n++] = (answer){key, ~c->entered, t->actor[at]};
        }
        i = end;
    }
    qsort(found, n, sizeof *found, earlier);
    for (uint32_t i = 0; i < n; ++i) actors[i] = found[i].actor;
    return (int)n;
}

int near_actors_knows(uint32_t search) { const table *t = table_of(search, 0); return t && !t->broken; }
int near_actors_has(uint32_t search, uint32_t actor) { const table *t = table_of(search, 0); return t && t->slot[slot_of(t, actor)]; }
