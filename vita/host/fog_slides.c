/* How far one can see follows the time that frames take. The game's own fog hides where the view ends. At 20 m a fight in a crowded street takes 40 ms a frame, at
 * 30 m 47 to 53, yet at an open place, where rocks and trees then stand up suddenly against the sky, 30 m costs 2 ms. So the end of the fog moves out slowly
 * while frames are quick and comes back when they are late.
 *
 * Under a roof it does not move out: rooms are drawn quickly, and the view out of a window would run away to 40 m. It stays as it was at the door.
 *
 * Only while the game's setting is the nearest distance (GeneralFogEnd 1600, tools/boot.py): the Performance menu begins at 40 m, and who chooses there gets that.
 * Most rooms have their fog switched off (36 zones in suburbs-3): from there everything behind a window was drawn, 76 ms a frame. Where such a zone would take the general fog, it gets
 * it here, in the color of the level's. So that the rooms themselves stay clear, the fog begins later under a roof, in all zones, and this too changes slowly.
 *
 * Only zones with the general fog: their start is 15 % of their end, or up to 50 % once it was changed here. A sniper's rifle gives the zones another fog, which does not fit, and is left alone until the game
 * puts the general one back. A saved game may hold any distance in between. */
#include "shim.h"
#include "host.h"
#include "objects.h"
#include "far_ticks.h"
#include "world_test.h"
#include <math.h>

#define NEAREST 1600.0f                     /* 20 m; 80 to a metre */
#define FARTHEST 3200.0f
#define OURS 4800.0f                        /* 60 m, and there it stays, while our own renderer draws (world_test.c): in suburbs-3 that costs it 1 ms more than 20 m (run 268) */
#define START .15f
#define START_INSIDE .5f
#define START_SPEED .5f                     /* a second */
#define OUT_SPEED 160.0f                    /* a second */
#define BACK_SPEED 480.0f
#define QUICK 28500.0f                      /* us a frame: below it the fog moves out, above LATE back */
#define LATE 32500.0f
#define LINE_CHECK 0x984026B0u              /* ULevel::SingleLineCheck(result, source, end, start, flags, extent) */
#define WALL_FLAGS 0x304u                   /* the level's walls; the sky does not count */
#define MESH_FLAGS 0x280u                   /* fixed meshes */
#define ROOF 1600.0f                        /* looked for as far above the player */
#define LINES 5u
#define INDOORS 3                           /* so many of them meet something */
#define ACTORS 0x2Cu                        /* ULevel: list, count */
#define ZONES 128u

#ifdef __vita__
int fog_slides = 1;
#else
int fog_slides;                             /* pictures of two runs on the PC must be alike */
#endif

static uint32_t zone[ZONES], zones;
#ifdef PHASES
int fog_fixed;                              /* a test, "do fogat 4800": the end of the fog stays there, under a roof too; 0: it slides */
int fog_rooms_clear;                        /* a test: the zones that had no fog have none again */
static uint32_t opened_zone[ZONES], opened_zones;
#endif
static struct { uint32_t game, general, start, end, has, on, global, takes, color; } at;

static int find_places(void)
{
    static int known;                       /* 1 yes, 2 not there */
    if (known) return known == 1;
    at.game = object_variable("LevelInfo", "Game"); at.general = object_variable("P2GameInfo", "GeneralFogEnd");
    at.start = object_variable("ZoneInfo", "DistanceFogStart"); at.end = object_variable("ZoneInfo", "DistanceFogEnd");
    at.has = object_variable("ZoneInfo", "bDistanceFog"); at.on = object_switch("ZoneInfo", "bDistanceFog");
    at.global = object_variable("ZoneInfo", "bUseGlobalFog"); at.takes = object_switch("ZoneInfo", "bUseGlobalFog"); at.color = object_variable("ZoneInfo", "DistanceFogColor");
    known = at.global && at.takes && at.color && at.game && at.general && at.start && at.end && at.has && at.on ? 1 : 2;
    if (known == 2) host_log("fog: its variables were not found\n");
    return known == 1;
}
static int is_zone(uint32_t object)         /* the sky's is none here */
{
    int zone = 0;
    for (uint32_t c = CLASS(object); c; c = MEM32(c + 0x28)) {
        char text[64];
        object_name(text, c);
        if (!strcmp(text, "SkyZoneInfo")) return 0;
        if (!strcmp(text, "ZoneInfo")) zone = 1;
    }
    return zone;
}

static int blocked(uint32_t level, float *ends, uint32_t flags)
{
    static uint32_t result[16] __attribute__((aligned(16)));
    const uint32_t a[8] = {ADDRESS(result), 0, ADDRESS(ends), ADDRESS(ends + 3), flags};
    memset(result, 0, sizeof result);
    g_ecx = level;
    return !guest_call(LINE_CHECK, 8, a, 1);
}
/* One line up and four slanting ones, since a hall can have openings above, and outside a wall or a tree may stand near. One of them each frame. */
static int under_roof(uint32_t level, const float *place, uint32_t frame)
{
    static const float slant[LINES][2] = {{0, 0}, {1, 0}, {0, 1}, {-1, 0}, {0, -1}};
    static uint8_t met[LINES];
    const uint32_t n = frame % LINES;
    float ends[6] = {place[0] + ROOF * slant[n][0], place[1] + ROOF * slant[n][1], place[2] + ROOF, place[0], place[1], place[2]};
    met[n] = blocked(level, ends, WALL_FLAGS) || blocked(level, ends, MESH_FLAGS);
    return met[0] + met[1] + met[2] + met[3] + met[4];
}

void fog_slide(uint32_t level, const float *place);
void fog_slide(uint32_t level, const float *place)              /* before each update of the level with the player */
{
    static uint32_t loads, in_level, told, frame;
    static int roof;
    static uint64_t before;
    static float mean, end, start;
    const uint64_t now = host_ticks_us();
    const float us = (float)(now - before);
    before = now;
    if (!fog_slides || !find_places()) return;
    const uint32_t list = MEM32(level + ACTORS), count = MEM32(level + ACTORS + 4), settings = count ? MEM32(list) : 0;
    const uint32_t rules = settings ? MEM32(settings + at.game) : 0;
    if (!rules) return;
    const int ours = MEM32(rules + at.general) == (uint32_t)NEAREST;
    if (loads != host_level_loads || in_level != level) {
        loads = host_level_loads; in_level = level; zones = 0;
#ifdef PHASES
        opened_zones = 0;
#endif
        mean = LATE; end = NEAREST; start = START; told = 0;
        uint32_t opened = 0;
        for (uint32_t i = 0; i < count && zones < ZONES; ++i) {
            const uint32_t a = MEM32(list + 4 * i);
            if (!a || !is_zone(a)) continue;
            if (!(MEM32(a + at.has) & at.on)) {
                if (!ours || !(MEM32(a + at.global) & at.takes) || !(MEM32(settings + at.has) & at.on)) continue;
                MEM32(a + at.has) |= at.on;
                MEM32(a + at.color) = MEM32(settings + at.color);
                MEMF(a + at.end) = NEAREST; MEMF(a + at.start) = NEAREST * START;
                ++opened;
#ifdef PHASES
                opened_zone[opened_zones++] = a;
#endif
            }
            zone[zones++] = a;     /* placed by the level, they stay as long as it does */
        }
        host_log("fog: %u zones, %u of them had none\n", (unsigned)zones, (unsigned)opened);
        return;
    }
    if (us > 200000) return;                /* loading, or the game was away */
    mean += (us - mean) * .05f;
    if (!ours) return;
#ifdef PHASES
    static float fixed_before;
    const float keep = fog_fixed ? (float)fog_fixed : world_draws() ? OURS : 0;
    for (uint32_t i = 0; i < opened_zones; ++i)
        if (fog_rooms_clear) MEM32(opened_zone[i] + at.has) &= ~at.on;
        else MEM32(opened_zone[i] + at.has) |= at.on;
    if (keep > 0 || fixed_before > 0) {
        const float is = keep > 0 ? keep : NEAREST, was = fixed_before;
        for (uint32_t i = 0; i < zones; ++i) {          /* not the rifle's fog, which fits neither */
            const float e = MEMF(zone[i] + at.end), f = MEMF(zone[i] + at.start);
            const int general = (e >= NEAREST - 1 && e <= FARTHEST + 1 && f >= e * START - 2 && f <= e * START_INSIDE + 2) || (was > 0 && fabsf(e - was) < 1) || (fabsf(e - OURS) < 1 && fabsf(f - OURS * START) < 1);      /* the last: a game saved like this */
            if (general) { MEMF(zone[i] + at.end) = is; MEMF(zone[i] + at.start) = is * START; }
        }
        fixed_before = keep; end = NEAREST; start = START;
        return;
    }
#endif
    roof = place ? under_roof(level, place, frame++) : 0;
    if (mean < QUICK && roof < INDOORS) end += OUT_SPEED * us * 1e-6f;
    else if (mean > LATE) end -= BACK_SPEED * us * 1e-6f;
    const float wanted = roof >= INDOORS ? START_INSIDE : START, step = START_SPEED * us * 1e-6f;
    start = start < wanted ? fminf(start + step, wanted) : fmaxf(start - step, wanted);
    if (end > FARTHEST) end = FARTHEST;
    if (end < NEAREST) end = NEAREST;
    for (uint32_t i = 0; i < zones; ++i) {
        const float is = MEMF(zone[i] + at.end), from = MEMF(zone[i] + at.start);
        if (is < NEAREST - 1 || is > FARTHEST + 1 || from < is * START - 2 || from > is * START_INSIDE + 2) continue;
        MEMF(zone[i] + at.end) = end;
        MEMF(zone[i] + at.start) = end * start;
    }
#ifdef PHASES
    if (++told % 300 == 0) host_log("FOG ends at %.0f, begins at %.0f, in %u zones, mean frame %.0f us, %d lines up meet something\n", (double)end, (double)(end * start), (unsigned)zones, (double)mean, roof);
#endif
}
