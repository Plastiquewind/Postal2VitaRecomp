/* What lighter settings gain, measured in one running scene: "do survey 1" (phases.c). The settings take turns every STRETCH frames, and after each round the
 * log has the mean frame of each, and how many people were awake. "do survey 0" ends it with all as it was, "do setting 4" keeps one of them.
 *
 * Fog: the variables GeneralFogStart and GeneralFogEnd of the game's rules, then its own SetZoneFogPlanes. People: put to sleep and woken in the game's own way for its setting
 * SliderPawnGoal (GoIntoSliderStasis, ComeOutOfSliderStasis). That setting is only about some of the people; most are placed by the level. */
#include "shim.h"
#include "host.h"
#include "objects.h"
#include "far_ticks.h"
#include "phases.h"
#if defined(WORLD_TEST) && defined(__vita__)
void phases_way(int ours);                  /* phases.c */
void gpu_keep(int which);                   /* gxm.c */
uint32_t gpu_kept_differ(uint32_t box[4]);
void gpu_kept_write(uint32_t number);
void survey_compare(int places, int from, const float *around);
#endif

#if defined(PHASES) || !defined(__vita__)

#define FNAME_NEW 0x98002653u               /* FName::FName(text, how) */
#define FIND_FUNCTION 0x98001FAFu           /* UObject::FindFunctionChecked(name, global) */
#define PROCESS_EVENT 0x98002DF1u           /* UObject::ProcessEvent(function, arguments, result) */
#define PAWN 0x268u                         /* AController */
#define PLACE 0xE0u                         /* AActor::Location */
#define ACTORS 0x2Cu                        /* ULevel: list, count */

enum { SETTINGS = 4, STRETCH = 100, SETTLE = 20, MOST = 256 };
enum { ALL = -2, NO_PASSERS_BY = -1 };       /* else so many of the nearest people */
static const struct { const char *name; float fog; int people, rare; } setting[SETTINGS] = {    /* rare: people behind the fog get fewer updates */
    {"fog at 20 m, as now", 1600, ALL, 1}, {"fog at 25 m", 2000, ALL, 1}, {"fog at 30 m", 2400, ALL, 1}, {"fog at 40 m", 3200, ALL, 1}};

static struct { uint32_t game, fog_end, fog_start, goal, health, controller, asleep, slides, persistent, rendered, seconds, region, zone_end; } at;
static uint32_t asleep, slides, persistent;  /* their bits */
static uint32_t level, pawn;

static int find_places(void)
{
    static int known;                       /* 1 yes, 2 not there */
    const uint32_t player = far_ticks_player(&level);
    pawn = player ? MEM32(player + PAWN) : 0;
    if (!pawn) return 0;
    if (known) return known == 1;
    static const struct { uint32_t *to; const char *class, *name; } all[] = {
        {&at.game, "LevelInfo", "Game"}, {&at.fog_end, "P2GameInfo", "GeneralFogEnd"}, {&at.fog_start, "P2GameInfo", "GeneralFogStart"},
        {&at.goal, "P2GameInfo", "SliderPawnGoal"}, {&at.health, "Pawn", "Health"}, {&at.controller, "Pawn", "Controller"}, {&at.asleep, "FPSPawn", "bSliderStasis"}, {&at.slides, "FPSPawn", "bUsePawnSlider"},
        {&at.persistent, "FPSPawn", "bPersistent"}, {&at.rendered, "Actor", "LastRenderTime"}, {&at.seconds, "LevelInfo", "TimeSeconds"}, {&at.region, "Actor", "Region"},
        {&at.zone_end, "ZoneInfo", "DistanceFogEnd"}};
    known = 1;
    for (uint32_t i = 0; i < sizeof all / sizeof *all; ++i)
        if (!(*all[i].to = object_variable(all[i].class, all[i].name))) { known = 2; host_log("SURVEY: %s.%s was not found\n", all[i].class, all[i].name); }
    asleep = object_switch("FPSPawn", "bSliderStasis"); slides = object_switch("FPSPawn", "bUsePawnSlider"); persistent = object_switch("FPSPawn", "bPersistent");
    if (!asleep || !slides || !persistent) { known = 2; host_log("SURVEY: a switch was not found\n"); }
    return known == 1;
}

static int is_a(uint32_t object, const char *name)
{
    for (uint32_t c = CLASS(object); c; c = MEM32(c + 0x28)) {
        char text[64];
        object_name(text, c);
        if (!strcmp(text, name)) return 1;
    }
    return 0;
}
static uint32_t actors(void) { return MEM32(level + ACTORS + 4); }
static uint32_t actor(uint32_t i) { return MEM32(MEM32(level + ACTORS) + 4 * i); }
static int is_person(uint32_t a) { return a && a != pawn && is_a(a, "PersonPawn") && (int32_t)MEM32(a + at.health) > 0; }
static float away(uint32_t a)               /* squared */
{
    float d = 0;
    for (uint32_t k = 0; k < 3; ++k) { const float e = MEMF(a + PLACE + 4 * k) - MEMF(pawn + PLACE + 4 * k); d += e * e; }
    return d;
}

/* A function of a script that takes nothing */
static void call_script(uint32_t object, const char *text)
{
    static wchar16 wide[64];
    static uint32_t name, nothing[16];
    w_widen(wide, text, 64);
    const uint32_t naming[2] = {ADDRESS(wide), 1};
    g_ecx = ADDRESS(&name);
    guest_call(FNAME_NEW, 2, naming, 1);
    const uint32_t finding[2] = {name, 0};
    g_ecx = object;
    const uint32_t event[3] = {guest_call(FIND_FUNCTION, 2, finding, 1), ADDRESS(nothing), 0};
    g_ecx = object;
    guest_call(PROCESS_EVENT, 3, event, 1);
}

/* How many people there are, how many of them sleep, how many are drawn, and how far the fog lets one see. Returns how many are awake. */
unsigned survey_people(void)
{
    if (!find_places()) return 0;
    const float now = MEMF(actor(0) + at.seconds);
    unsigned all = 0, sleep = 0, seen = 0, near = 0;
    for (uint32_t i = 0, n = actors(); i < n; ++i) {
        const uint32_t a = actor(i);
        if (!is_person(a)) continue;
        ++all;
        if (MEM32(a + at.asleep) & asleep) { ++sleep; continue; }
        near += away(a) < 2400.0f * 2400.0f;
        seen += now - MEMF(a + at.rendered) < 0.5f;
    }
    const uint32_t zone = MEM32(pawn + at.region);
    const uint32_t rules = MEM32(actor(0) + at.game);
    if (rules) host_log("PEOPLE settings: fog from %u to %u, %d passers-by\n", (unsigned)MEM32(rules + at.fog_start), (unsigned)MEM32(rules + at.fog_end), (int)MEM32(rules + at.goal));
    host_log("PEOPLE %u, asleep %u, awake %u; of these within 30 m %u, on the screen %u; fog ends at %.0f\n", all, sleep, all - sleep, near, seen, zone ? (double)MEMF(zone + at.zone_end) : 0.0);
    return all - sleep;
}

static uint32_t slept[MOST], slept_count;
void survey_set(int which)
{
    if (which < 0 || which >= SETTINGS || !find_places()) return;
    const uint32_t rules = MEM32(actor(0) + at.game);
    if (!rules) return;
    { extern int fog_slides; fog_slides = 0; }
    MEM32(rules + at.fog_end) = (uint32_t)setting[which].fog;                  /* whole numbers */
    MEM32(rules + at.fog_start) = (uint32_t)(setting[which].fog * 0.15f);
    call_script(rules, "SetZoneFogPlanes");
    far_ticks_fog = setting[which].rare;
    for (uint32_t i = 0; i < slept_count; ++i)              /* wake them, if they are still there */
        for (uint32_t k = 0, n = actors(); k < n; ++k) {
            if (actor(k) != slept[i]) continue;
            if (is_person(slept[i]) && MEM32(slept[i] + at.asleep) & asleep && MEM32(slept[i] + at.controller)) call_script(MEM32(slept[i] + at.controller), "ComeOutOfSliderStasis");
            break;
        }
    slept_count = 0;
    const int people = setting[which].people;
    if (people == ALL) return;
    static struct { uint32_t who; float d; } all[MOST];
    uint32_t count = 0;
    for (uint32_t i = 0, n = actors(); i < n && count < MOST; ++i) {
        const uint32_t a = actor(i);
        if (!is_person(a) || MEM32(a + at.asleep) & asleep || !MEM32(a + at.controller) || !is_a(MEM32(a + at.controller), "LambController")) continue;
        if (people == NO_PASSERS_BY && (!(MEM32(a + at.slides) & slides) || MEM32(a + at.persistent) & persistent)) continue;
        const float d = away(a);
        uint32_t to = count++;
        for (; to && all[to - 1].d > d; --to) all[to] = all[to - 1];
        all[to].who = a; all[to].d = d;
    }
    for (uint32_t i = people == NO_PASSERS_BY ? 0 : (uint32_t)people; i < count; ++i) {
        slept[slept_count++] = all[i].who;
        call_script(MEM32(all[i].who + at.controller), "GoIntoSliderStasis");
    }
}

/* The game wakes others when fewer than SliderPawnGoal are awake. While the settings take turns it must not. */
static void refill(int on)
{
    static uint32_t goal;
    static int off;
    if (on == !off || !find_places()) return;
    const uint32_t rules = MEM32(actor(0) + at.game);
    if (!rules) return;
    if (on) MEM32(rules + at.goal) = goal;
    else { goal = MEM32(rules + at.goal); MEM32(rules + at.goal) = (uint32_t)-1000; }
    off = !on;
}

/* "do tour 1": the player visits STOPS places of the level, each far from those before, and looks two ways at each. The log has the mean frame of each view, and at the end
 * the mean of all and the slowest place, where the player stays. The places are those between which people walk. "do tour 3": the player stays, and the log has the mean of each 100 frames, 8 times, as for a fight.
 * "chip" is how long the graphics chip worked in a frame, "waited" how long the drawing side waited for it or for the screen, "size" the picture's at the end of the view.
 * Where the chip works for nearly the whole frame, fewer pixels help; "do size 8" before the tour keeps the picture whole. */
enum { STOPS = 12, VIEWS = 2, LOOK = 60, CALM = 25 };
static int tour;
void survey_tour(int on) { tour = on; gpu_watch(on == 1 || on == 3); }
/* Since the last call, a frame */
static struct { uint32_t chip, waited, size; } chip_before, chip_now;
static void chip_since(uint32_t frames)
{
    uint32_t chip, waited;
    gpu_watched(&chip, &waited, &chip_now.size);
    if (frames) { chip_now.chip = (chip - chip_before.chip) / frames; chip_now.waited = (waited - chip_before.waited) / frames; }
    chip_before.chip = chip; chip_before.waited = waited;
}
static void tour_go(const float *to, int view)
{
    char text[120];
    snprintf(text, sizeof text, "%.0f %.0f %.0f %d 0", (double)to[0], (double)to[1], (double)to[2], view * 65536 / VIEWS);
    phases_go(text);
}
/* Places of the level between which people walk, each as far as possible from those before; the first is where the player stands. */
static float only[3];                       /* the check of pictures looks only at places around the first two, this far away; 0: everywhere */
static uint32_t find_stops(float (*stop)[3], uint32_t wanted, uint32_t *there)
{
    const uint32_t n = actors();
    float (*const places)[4] = calloc(n, sizeof *places);      /* and how far from the nearest stop, squared */
    uint32_t count = 0, stops = 0;
    memcpy(stop[stops++], GPTR(pawn + PLACE), 12);
    for (uint32_t i = 0; places && i < n; ++i) if (actor(i) && is_a(actor(i), only[2] > 0 ? "NavigationPoint" : "PathNode")) { memcpy(places[count], GPTR(actor(i) + PLACE), 12); places[count++][3] = 1e30f; }
    for (uint32_t i = 0; places && i < n; ++i) {                /* not near the ways out: they load another level */
        if (!actor(i) || !is_a(actor(i), "Teleporter")) continue;
        const float *const out = (const float *)GPTR(actor(i) + PLACE);
        static uint32_t radius;             /* some ways out are as wide as a street */
        if (!radius) radius = object_variable("Actor", "CollisionRadius");
        const float wide = radius ? MEMF(actor(i) + radius) + 400 : 0, apart = wide > 1000 ? wide : 1000;
        host_log("way out at %.0f %.0f %.0f, %.0f wide\n", (double)out[0], (double)out[1], (double)out[2], radius ? (double)MEMF(actor(i) + radius) : 0.0);
        for (uint32_t k = 0; k < count;) {
            const float x = places[k][0] - out[0], y = places[k][1] - out[1], z = places[k][2] - out[2];
            if (x * x + y * y + z * z < apart * apart) memcpy(places[k], places[--count], 16); else ++k;
        }
    }
    for (uint32_t k = 0; only[2] > 0 && k < count;) {
        const float x = places[k][0] - only[0], y = places[k][1] - only[1];
        if (x * x + y * y > only[2] * only[2]) memcpy(places[k], places[--count], 16); else ++k;
    }
    while (stops < wanted && count) {
        uint32_t best = 0;
        for (uint32_t i = 0; i < count; ++i) {
            float d = 0;
            for (int x = 0; x < 3; ++x) d += (places[i][x] - stop[stops - 1][x]) * (places[i][x] - stop[stops - 1][x]);
            if (d < places[i][3]) places[i][3] = d;
            if (places[i][3] > places[best][3]) best = i;
        }
        memcpy(stop[stops++], places[best], 12);
    }
    free(places);
    *there = count;
    return stops;
}
static void tour_frame(void)
{
    static float stop[STOPS][3];
    static uint32_t count, stops, number, worst_us, worst_view;
    static uint64_t before, us, all, all_chip, longest;
    static uint32_t toured;
    const uint64_t now = host_ticks_us();
    if (!find_places()) return;
    if (tour != 1 && tour != 3 && toured != level) { host_log("TOUR stops: another level\n"); survey_tour(0); return; }
    toured = level;
    if (tour == 1) {
        count = stops = number = worst_us = 0; us = all = all_chip = 0; tour = 2;
        stops = find_stops(stop, STOPS, &count);
        host_log("TOUR begins: %u places to walk, %u stops\n", (unsigned)count, (unsigned)stops);
        tour_go(stop[0], 0); longest = 0; before = host_ticks_us();
        return;
    }
    if (tour == 3) { tour = 4; number = 0; us = longest = 0; before = now; chip_since(0); return; }
    if (tour == 4) {
        us += now - before;
        if (now - before > longest) longest = now - before;
        before = now;
        if (++number % 100) return;
        chip_since(100);
        host_log("FIGHT %u %6u us a frame, longest %u, chip %u, waited %u, size %u/8\n", (unsigned)(number / 100), (unsigned)(us / 100), (unsigned)longest,
                 (unsigned)chip_now.chip, (unsigned)chip_now.waited, (unsigned)chip_now.size);
        us = longest = 0;
        if (number == 800) { survey_tour(0); survey_people(); }
        before = host_ticks_us();
        return;
    }
    const uint32_t at_stop = number / LOOK / VIEWS, view = number / LOOK % VIEWS;
    if (number % LOOK >= CALM) { us += now - before; if (now - before > longest) longest = now - before; }
    before = now;
    if (++number % LOOK == CALM) chip_since(0);
    if (number % LOOK) return;
    chip_since(LOOK - CALM);
    const uint32_t mean = (uint32_t)(us / (LOOK - CALM));
    const float *const p = (const float *)GPTR(pawn + PLACE);
    host_log("TOUR %u.%u %6u us a frame, longest %u, chip %u, waited %u, size %u/8, at %.0f %.0f %.0f\n", (unsigned)at_stop, (unsigned)view, (unsigned)mean, (unsigned)longest,
             (unsigned)chip_now.chip, (unsigned)chip_now.waited, (unsigned)chip_now.size, (double)p[0], (double)p[1], (double)p[2]);
    all += mean; all_chip += chip_now.chip; us = longest = 0;
    if (mean > worst_us) { worst_us = mean; worst_view = number / LOOK - 1; }
    if (number / LOOK < stops * VIEWS) tour_go(stop[number / LOOK / VIEWS], (int)(number / LOOK % VIEWS));
    else {
        survey_tour(0);
        survey_people();
        host_log("TOUR ends: %u us a frame, chip %u, slowest %u at %.0f %.0f %.0f, view %u\n", (unsigned)(all / (stops * VIEWS)), (unsigned)(all_chip / (stops * VIEWS)), (unsigned)worst_us, (double)stop[worst_view / VIEWS][0], (double)stop[worst_view / VIEWS][1],
                 (double)stop[worst_view / VIEWS][2], (unsigned)(worst_view % VIEWS));
        tour_go(stop[worst_view / VIEWS], (int)(worst_view % VIEWS));
    }
    before = host_ticks_us();
}

#if defined(WORLD_TEST) && defined(__vita__)
/* "do compare 60": at 60 places (1: only where the player stands) the player looks four ways, and each view is drawn by our renderer, by the game and by ours again, while
 * the game pauses. What differs from the game both times, but not between ours, is ours to answer for. Views with much of it are kept in shots/compare_NNNN.bin, the
 * game's picture and then ours, 480 x 272. The fog ends at 60 m in both, without dissolving. */
enum { PLACES_MOST = 400, WAYS = 4, LEARN = 34, HOLD = 7, KEPT = 120 };
static int compare;
static uint32_t compare_from;                /* the first place to look at: a check goes on behind the place where the player died */
static int compare_began;
void survey_compare(int places, int from, const float *around) { compare = places; compare_from = from > 0 ? (uint32_t)from : 0; memcpy(only, around, sizeof only); }
static void pause_game(int yes)
{
    static uint32_t pauser, info;
    const uint32_t controller = far_ticks_player(&level);
    if (!pauser) { pauser = object_variable("LevelInfo", "Pauser"); info = object_variable("Controller", "PlayerReplicationInfo"); }
    if (controller && pauser && info) MEM32(actor(0) + pauser) = yes ? MEM32(controller + info) : 0;
}
static void compare_frame(void)
{
    extern int fog_fixed, gpu_no_fade, world_test_tell_unknown;
    static float stop[PLACES_MOST][3];
    static uint32_t stops, number, compared_in, kept, bad;
    static float clock;                     /* of the level: a new level can lie where the one before lay */
    if (!find_places()) return;
    if (compare > 0) {
        uint32_t count;
        stops = find_stops(stop, (uint32_t)(compare < PLACES_MOST ? compare : PLACES_MOST), &count);
        host_log("COMPARE begins: %u places of %u\n", (unsigned)stops, (unsigned)count);
        compare = -1; compare_began = 1; kept = bad = 0; number = (compare_from < stops ? compare_from : stops) * WAYS * (LEARN + 3 * HOLD); compared_in = level; fog_fixed = 4800; gpu_no_fade = 1;
        phases_way(1);
    }
    const uint32_t step = number % (LEARN + 3 * HOLD), view = number / (LEARN + 3 * HOLD);
    if (!number || compare_began) { compare_began = 0; clock = 0; }
    const int left = compared_in != level || MEMF(actor(0) + at.seconds) < clock;
    clock = MEMF(actor(0) + at.seconds);
    if (left || view == stops * WAYS) {
        host_log("COMPARE ends%s: %u views, %u with something else in them\n", left ? ", another level" : "", (unsigned)view, (unsigned)bad);
        if (!left) pause_game(0);
        compare = 0; fog_fixed = gpu_no_fade = 0; phases_way(1);
        return;
    }
    ++number;
    if (!step) {
        char text[120];
        const float *const to = stop[view / WAYS];
        pause_game(0); phases_way(1);
        snprintf(text, sizeof text, "%.0f %.0f %.0f %u 0", (double)to[0], (double)to[1], (double)to[2], (unsigned)(view % WAYS * 65536 / WAYS));
        phases_go(text);
    }
    if (step == LEARN) pause_game(1);
    if (step == LEARN + HOLD - 1) gpu_keep(0);
    if (step == LEARN + HOLD) phases_way(0);
    if (step == LEARN + 2 * HOLD - 1) gpu_keep(1);
    if (step == LEARN + 2 * HOLD) phases_way(1);
    if (step == LEARN + 3 * HOLD - 2) gpu_keep(2);
    if (step == LEARN + 3 * HOLD - 1) {
        uint32_t box[4];
        const float *const p = (const float *)GPTR(pawn + PLACE);
        const uint32_t n = gpu_kept_differ(box);
        host_log("COMPARE %u.%u: %u pixels, %u %u to %u %u, at %.0f %.0f %.0f %u\n", (unsigned)(view / WAYS), (unsigned)(view % WAYS), (unsigned)n, (unsigned)box[0], (unsigned)box[1], (unsigned)box[2], (unsigned)box[3],
                 (double)p[0], (double)p[1], (double)p[2], (unsigned)(view % WAYS * 65536 / WAYS));
        if (n > 60) { extern void world_test_tell_puffs(void); ++bad; world_test_tell_unknown = 1; world_test_tell_puffs(); if (kept < KEPT) { ++kept; gpu_kept_write(view); } }
    }
}
#endif

int survey;
void survey_frame(void)                     /* between two frames */
{
    static uint32_t number, counted[SETTINGS], people[SETTINGS];
    static uint64_t before, us[SETTINGS];
    static int going;
    if (tour) { tour_frame(); return; }
#if defined(WORLD_TEST) && defined(__vita__)
    if (compare) { compare_frame(); return; }
#endif
    if (survey != going) { going = survey; number = 0; memset(us, 0, sizeof us); memset(counted, 0, sizeof counted); survey_set(0); refill(!going); before = host_ticks_us(); return; }
    if (!going) return;
    const uint64_t now = host_ticks_us();
    const int which = (int)(number / STRETCH % SETTINGS);
    if (number % STRETCH >= SETTLE) { us[which] += now - before; ++counted[which]; }
    before = now;
    if (++number % STRETCH) return;
    people[which] = survey_people();
    const int next = (int)(number / STRETCH % SETTINGS);
    if (!next) {
        for (int i = 0; i < SETTINGS; ++i)
            host_log("SURVEY %u %-28s %6u us a frame, %2u people awake\n", (unsigned)(number / STRETCH / SETTINGS), setting[i].name, (unsigned)(us[i] / counted[i]), (unsigned)people[i]);
        memset(us, 0, sizeof us); memset(counted, 0, sizeof counted);
    }
    survey_set(next);
    before = host_ticks_us();
}
#endif
