/* What is drawn of an object (FDynamicActor, made by 98459420): its matrix, box, ball and light. The game makes one anew in each frame for every
 * object in the rooms in view that is allowed to move, some 75 in a town, 35 us each on the Vita. Most of them lie still: pickups, doors, bottles, windows.
 *
 * For an object with a static mesh, matrix, box and ball are kept with all that they are made from (place, turn, size, pivot, mesh), and taken again as long as
 * that is the same. The light is computed each time, as pickups glow, with the same operations as in the original; so is whether it is see-through, by the
 * game's own function. All other objects are left to the original. The linker leads the calls here (--wrap).
 * With DRAWN_OBJECTS_CHECK the original makes each one too, and they are compared. */
#include "shim.h"

#ifdef P2_SCENE_CHECK_BUILD
#define DRAWN_OBJECTS_CHECK
#endif

void __real_sub_98459420(void);
void __wrap_sub_98459420(void);
int drawn_objects_original;                 /* leaves all to the original (phases.c, to compare) */

/* AActor */
#define DRAW_TYPE 0x3Fu
#define SPRITE 2u                           /* these two are made in another way */
#define PROJECTOR 0xAu
#define LEVEL_INFO 0x80u
#define LEVEL 0x84u
#define BASE 0x9Cu
#define ROOMS 0xACu                         /* list, number */
#define PLACE 0xE0u                         /* and the turn */
#define MESH 0x14Cu
#define STATIC_MESH 0x150u
#define SIZE 0x15Cu                         /* one number, three numbers, pivot */
#define GLOW 0x184u
#define SWITCHES 0x19Cu
#define LIT_AS_BASE 8u
/* Methods that this code knows, and functions */
#define TO_WORLD 0x98224C5Au                /* at A4 */
#define PRIMITIVE 0x982255BAu               /* at B4 */
#define MESH_BOX 0x98227A3Bu                /* at 70, of the static mesh */
#define MESH_BALL 0x9822137Fu               /* at 74 */
#define SEE_THROUGH 0x98226569u
#define COLOUR 0x9822A95Cu                  /* FGetHSV(result, hue, saturation, brightness) */
#define SINE 0x9886B6E8u                    /* Engine's import: appSin */
#define NUMBER(address) MEMF(address)
/* The record */
#define KEPT_FROM 4u
#define KEPT 0x70u
#define BALL 0x64u
#define LIGHT 0x74u
#define SEEN 0x78u
#define CLEAR 0x7Cu

typedef struct { uint32_t object, loads, mesh, place[6], size[7]; } key;
typedef struct { key from; uint32_t made[KEPT / 4], clear; } entry;
#define ENTRIES 2048u                       /* pairs of neighbours, 360 KB. A shop has 300 such objects in view: of 512 entries many threw each other out */
static entry kept[ENTRIES];

static inline uint32_t call(uint32_t function, int count, const uint32_t *arguments) { return guest_call(function, count, arguments, 0); }

/* The colour of a zone's own light. The few different ones are kept. */
static const float *zone_colour(uint32_t zone)
{
    static struct { uint32_t of; float rgb[4]; } colours[32];
    const uint32_t v = MEM8(zone + 0x290), h = MEM8(zone + 0x291), s = MEM8(zone + 0x292), of = 1u << 24 | h << 16 | s << 8 | v;
    const uint32_t slot = (of * 0x9E3779B1u) >> 27;
    if (colours[slot].of != of) {
        call(COLOUR, 4, (uint32_t[]){ADDRESS(colours[slot].rgb), h, s, v});
        colours[slot].of = of;
    }
    return colours[slot].rgb;
}

static inline uint32_t lit_as(uint32_t object)
{
    while ((MEM8(object + SWITCHES) & LIT_AS_BASE) && MEM32(object + BASE)) object = MEM32(object + BASE);
    return object;
}

static inline uint32_t shade(float v)
{
    v *= NUMBER(0x985712E8u);
    int32_t i = (int32_t)v;
    i -= v < (float)i;
    return (uint32_t)(i < 0 ? 0 : i > 255 ? 255 : i);
}

/* Returns 0 if only the original knows. */
static int light(uint32_t object, uint32_t *result)
{
    const uint32_t level = MEM32(object + LEVEL), model = MEM32(level + 0x8C), leaves = MEM32(model + 0xC0), rooms = MEM32(object + ROOMS);
    const int32_t count = (int32_t)MEM32(object + ROOMS + 4);
    uint32_t zones[4];
    int n = 0;
    for (int32_t i = 0; i < count && n < 4; ++i) {
        const uint32_t zone = MEM32(leaves + 20 * MEM32(rooms + 4 * i));
        if (zone > 255) return 0;
        int k = 0;
        while (k < n && zones[k] != zone) ++k;
        if (k == n) zones[n++] = zone;
    }
    float most[3] = {0, 0, 0};
    for (int i = 0; i < n; ++i) {
        uint32_t zone = MEM32(model + 0x11C + 72 * zones[i]);
        if (!zone) zone = MEM32(MEM32(level + 0x2C));       /* the level's settings */
        if (!zone) return 0;
        const float *const c = zone_colour(zone);
        for (int k = 0; k < 3; ++k) if (!(most[k] >= c[k])) most[k] = c[k];
    }
    const uint32_t glow = MEM8(lit_as(object) + GLOW);
    float more;
    if (glow == 0xFF) {                                     /* comes and goes with the time */
        static uint32_t at;
        static float then;
        const uint32_t time = MEM32(MEM32(object + LEVEL_INFO) + 0x2C4);
        if (!at || time != at) {
            const double angle = (double)(float)(NUMBER(MEM32(object + LEVEL_INFO) + 0x2C4) * NUMBER(0x985712D4u));
            uint32_t words[2];
            memcpy(words, &angle, 8);
            call(MEM32(SINE), 2, words);
            const double pulse = st_pop() * MEMD(0x9858EC98u);
            then = (float)(pulse + MEMD(0x9858EC88u));
            at = time;
        }
        more = then;
    } else more = (float)((double)glow / MEMD(0x9858ECB8u));
    const float x = more + most[0], y = more + most[1], z = more + most[2];
    if (!(fabsf(x) < 1e6f && fabsf(y) < 1e6f && fabsf(z) < 1e6f)) return 0;
    *result = shade(z) | shade(y) << 8 | shade(x) << 16;
    return 1;
}

#ifdef WORLD_TEST
int object_light(uint32_t object, uint32_t *color);
int object_light(uint32_t object, uint32_t *color) { return light(object, color); }     /* for world_test.c */
#endif

static int plain(uint32_t object, key *k)
{
    const uint32_t type = MEM8(object + DRAW_TYPE), mesh = MEM32(object + STATIC_MESH), methods = MEM32(object);
    if (type == SPRITE || type == PROJECTOR || !mesh || MEM32(object + MESH)) return 0;
    if (MEM32(methods + 0xA4) != TO_WORLD || MEM32(methods + 0xB4) != PRIMITIVE) return 0;
    if (MEM32(MEM32(mesh) + 0x70) != MESH_BOX || MEM32(MEM32(mesh) + 0x74) != MESH_BALL) return 0;
    k->object = object; k->loads = host_level_loads; k->mesh = mesh;
    memcpy(k->place, GPTR(object + PLACE), sizeof k->place);
    memcpy(k->size, GPTR(object + SIZE), sizeof k->size);
    return 1;
}

/* The ball of an object as it was made last (an address), or 0 if that is not known or the object is see-through. */
uint32_t drawn_object_ball(uint32_t object);
uint32_t drawn_object_ball(uint32_t object)
{
    key now;
    const entry *e = &kept[((object * 0x9E3779B1u) >> 21) & ~1u];
    if (e->from.object != object && (++e)->from.object != object) return 0;
    if (e->clear || !plain(object, &now) || memcmp(&e->from, &now, sizeof now)) return 0;
    return ADDRESS(e->made) + BALL - KEPT_FROM;
}

#ifdef DRAWN_OBJECTS_CHECK
static void compare(uint32_t record, const uint32_t before[32])
{
    static uint32_t checked, wrong;
    for (uint32_t i = 0; i < 32; ++i) {
        const uint32_t mask = i == 0x60 / 4 ? 0xFFu : ~0u;  /* of the box's last word only one byte is set */
        if ((MEM32(record + 4 * i) ^ before[i]) & mask && ++wrong < 20)
            host_log("CHECK drawn object: word %u is %08X, not %08X\n", (unsigned)i, (unsigned)before[i], (unsigned)MEM32(record + 4 * i));
    }
    if (++checked % 2000 == 0) host_log("CHECK drawn objects: %u taken again, %u wrong\n", (unsigned)checked, (unsigned)wrong);
}
#endif

void __wrap_sub_98459420(void)
{
    const uint32_t record = g_ecx, object = ARG(0);
    key now;
    if (drawn_objects_original || !plain(object, &now)) { __real_sub_98459420(); return; }
    entry *e = &kept[((object * 0x9E3779B1u) >> 21) & ~1u];
    if (e->from.object != object && e[1].from.object == object) ++e;
    uint32_t shown;
    if (memcmp(&e->from, &now, sizeof now) || !light(object, &shown)) {
        __real_sub_98459420();
        if (e->from.object != object && e->from.object && (e[1].from.loads != host_level_loads || (object & 16))) ++e;
        e->from = now;
        memcpy(e->made, GPTR(record + KEPT_FROM), KEPT);
        e->clear = MEM32(record + CLEAR);
        return;
    }
    MEM32(record) = object;
    memcpy(GPTR(record + KEPT_FROM), e->made, KEPT);
    MEM32(record + LIGHT) = shown;
    MEM32(record + SEEN) = 0;
    MEM32(record + CLEAR) = call(SEE_THROUGH, 1, &object);
#ifdef DRAWN_OBJECTS_CHECK
    uint32_t mine[32];
    memcpy(mine, GPTR(record), sizeof mine);
    g_ecx = record;
    __real_sub_98459420();
    compare(record, mine);
#else
    g_eax = record;
    g_esp += 8;
#endif
}
