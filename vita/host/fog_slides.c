/* How far one can see follows the time that frames take. The game's own fog hides where the view ends. At 20 m a fight in a crowded street takes 40 ms a frame, at
 * 30 m 47 to 53, yet at an open place, where rocks and trees then stand up suddenly against the sky, 30 m costs 2 ms. So the end of the fog moves out slowly
 * while frames are quick and comes back when they are late.
 *
 * Only while the game's setting is the nearest distance (GeneralFogEnd 1600, tools/boot.py): the Performance menu begins at 40 m, and who chooses there gets that.
 * Only zones with the general fog: their start is 15 % of their end. A sniper's rifle gives the zones another fog, which does not fit, and is left alone until the game
 * puts the general one back. A saved game may hold any distance in between. */
#include "shim.h"
#include "host.h"
#include "objects.h"
#include "far_ticks.h"

#define NEAREST 1600.0f                     /* 20 m; 80 to a metre */
#define FARTHEST 3200.0f
#define START .15f
#define OUT_SPEED 160.0f                    /* a second */
#define BACK_SPEED 480.0f
#define QUICK 28500.0f                      /* us a frame: below it the fog moves out, above LATE back */
#define LATE 32500.0f
#define ACTORS 0x2Cu                        /* ULevel: list, count */
#define ZONES 128u

#ifdef __vita__
int fog_slides = 1;
#else
int fog_slides;                             /* pictures of two runs on the PC must be alike */
#endif

static uint32_t zone[ZONES], zones;
static struct { uint32_t game, general, start, end, has, on; } at;

static int find_places(void)
{
    static int known;                       /* 1 yes, 2 not there */
    if (known) return known == 1;
    at.game = object_variable("LevelInfo", "Game"); at.general = object_variable("P2GameInfo", "GeneralFogEnd");
    at.start = object_variable("ZoneInfo", "DistanceFogStart"); at.end = object_variable("ZoneInfo", "DistanceFogEnd");
    at.has = object_variable("ZoneInfo", "bDistanceFog"); at.on = object_switch("ZoneInfo", "bDistanceFog");
    known = at.game && at.general && at.start && at.end && at.has && at.on ? 1 : 2;
    if (known == 2) host_log("fog: its variables were not found\n");
    return known == 1;
}
static int is_zone(uint32_t object)
{
    for (uint32_t c = CLASS(object); c; c = MEM32(c + 0x28)) {
        char text[64];
        object_name(text, c);
        if (!strcmp(text, "ZoneInfo")) return 1;
    }
    return 0;
}

void fog_slide(uint32_t level);
void fog_slide(uint32_t level)              /* before each update of the level with the player */
{
    static uint32_t loads, in_level, told;
    static uint64_t before;
    static float mean, end;
    const uint64_t now = host_ticks_us();
    const float us = (float)(now - before);
    before = now;
    if (!fog_slides || !find_places()) return;
    const uint32_t list = MEM32(level + ACTORS), count = MEM32(level + ACTORS + 4);
    if (loads != host_level_loads || in_level != level) {
        loads = host_level_loads; in_level = level; zones = 0; mean = LATE; end = NEAREST; told = 0;
        for (uint32_t i = 0; i < count && zones < ZONES; ++i) {
            const uint32_t a = MEM32(list + 4 * i);
            if (a && is_zone(a) && MEM32(a + at.has) & at.on) zone[zones++] = a;     /* placed by the level, they stay as long as it does */
        }
        return;
    }
    if (us > 200000) return;                /* loading, or the game was away */
    mean += (us - mean) * .05f;
    const uint32_t rules = count ? MEM32(MEM32(list) + at.game) : 0;
    if (!rules || MEM32(rules + at.general) != (uint32_t)NEAREST) return;
    if (mean < QUICK) end += OUT_SPEED * us * 1e-6f;
    else if (mean > LATE) end -= BACK_SPEED * us * 1e-6f;
    if (end > FARTHEST) end = FARTHEST;
    if (end < NEAREST) end = NEAREST;
    for (uint32_t i = 0; i < zones; ++i) {
        const float is = MEMF(zone[i] + at.end), from = MEMF(zone[i] + at.start), off = from - is * START;
        if (is < NEAREST - 1 || is > FARTHEST + 1 || off > 2 || off < -2) continue;
        MEMF(zone[i] + at.end) = end;
        MEMF(zone[i] + at.start) = end * START;
    }
#ifdef PHASES
    if (++told % 300 == 0) host_log("FOG ends at %.0f in %u zones, mean frame %.0f us\n", (double)end, (unsigned)zones, (double)mean);
#endif
}
