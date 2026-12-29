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

#if defined(PHASES) || !defined(__vita__)

#define FNAME_NEW 0x98002653u               /* FName::FName(text, how) */
#define FIND_FUNCTION 0x98001FAFu           /* UObject::FindFunctionChecked(name, global) */
#define PROCESS_EVENT 0x98002DF1u           /* UObject::ProcessEvent(function, arguments, result) */
#define PAWN 0x268u                         /* AController */
#define PLACE 0xE0u                         /* AActor::Location */
#define ACTORS 0x2Cu                        /* ULevel: list, count */

enum { SETTINGS = 7, STRETCH = 100, SETTLE = 20, MOST = 256 };
enum { ALL = 0, NO_PASSERS_BY = -1 };       /* else so many of the nearest people */
static const struct { const char *name; float fog; int people; } setting[SETTINGS] = {
    {"60 m, 8 passers-by", 4800, ALL}, {"no passers-by", 4800, NO_PASSERS_BY}, {"the 20 nearest people", 4800, 20}, {"the 10 nearest people", 4800, 10},
    {"fog at 40 m", 3200, ALL}, {"fog at 30 m", 2400, ALL}, {"fog at 30 m, no passers-by", 2400, NO_PASSERS_BY}};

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
    MEM32(rules + at.fog_end) = (uint32_t)setting[which].fog;                  /* whole numbers */
    MEM32(rules + at.fog_start) = (uint32_t)(setting[which].fog * 0.15f);
    call_script(rules, "SetZoneFogPlanes");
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

int survey;
void survey_frame(void)                     /* between two frames */
{
    static uint32_t number, counted[SETTINGS], people[SETTINGS];
    static uint64_t before, us[SETTINGS];
    static int going;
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
