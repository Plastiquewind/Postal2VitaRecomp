/* The game updates every object of the level in every frame: about a thousand in a town, most of them things in the pockets of
 * people whom nobody sees. Here those that are over 30 m from the player and were not drawn lately get their update only every
 * second to fourth frame, with the time of the frames in between added, so clocks and walks keep their pace. Those out of sight from
 * 10 m on, and those in sight from 25 m on, get it every second frame. Particles (emitters) follow the same rules, and things and particles
 * out of sight get theirs only every so many frames from 10 m on.
 *
 * When a thing had its turn, the frame of its next one is known, and until then only its place in `resting` is looked at, not the thing.
 *
 * An actor's Tick(seconds, kind) is called through a pointer, so host_replace can stand in front of it. The word
 * -everytick on the command line updates everything, and -owntick leaves the loop to the game as well. FAR_TICKS_TIME measures what updates cost, by kind;
 * FAR_TICKS_CHECK adds up the time that each object was given and compares it with what the game had to give.
 *
 * In every frame the game updates two levels, the player's and the empty one called Entry. Only the player's counts here. */
#include "shim.h"
#include "objects.h"
#include "far_ticks.h"
#include "fast_updates.h"
#include "sound_later.h"
#include "sound_update.h"
#include <string.h>

#define ACTOR_TICK 0x982276D5u              /* AActor::Tick, things without an update of their own kind */
#define CHECK_OWNER 0x9822A76Du             /* AActor::CheckOwnerUpdated */
#define PAWN_TICK 0x98C49D40u               /* AFPSPawn::Tick, people and animals */
#define EMITTER_TICK 0x9822704Fu            /* AEmitter::Tick */
#define CONTROLLER_TICK 0x98C4CA0Eu         /* AController::Tick as FPSGame's classes call it: their minds */
void sub_9840B370(void);                    /* where ACTOR_TICK jumps to */
void sub_98C49D40(void);
void sub_9842DE30(void);
void sub_98C4CA0E(void);

/* AActor */
#define FLAGS 0x28u
#define DELETED 0x10u
#define TICKED 0x20u                        /* equal to the level's word when it had its turn in this frame */
#define PHYSICS 0x3Cu
#define DRAWN_AT 0x44u                      /* the level's seconds */
#define ACTOR_OWNER 0x74u
#define LEVEL 0x84u
#define PLACE 0xE0u
#define PAWN 0x268u                         /* AController */
/* ULevel */
#define ENGINE 0x40u
#define SECONDS 0xD0u
#define TURN 0x104u
enum { NONE, WALKING };                     /* physics */
enum { ALL = 2 };                           /* kind of an update: not only the players' */

#define FAR 2400.0f                         /* 30 m */
#define NEARER 800.0f                       /* 10 m: from here on every second frame when out of sight */
#define SEEN_FAR 2000.0f                    /* 25 m: from here on every second frame even in sight */
#define UNSEEN 1.0                          /* seconds */
#define LONGEST 0.4f                        /* what the game itself gives an update at most */
#define RAREST 4u                           /* every so many frames at most */
#define IN_FOG 8u                           /* the same for people and their things behind the end of the fog, where nobody can see them */

/* The time that an actor was not told of yet. It counts only if it is of the frame before, or of this one: the game updates
 * things that people carry twice in every frame. */
typedef struct { uint32_t actor, name, frame; float owed; int overdue; } debt;
#define DEBTS 4096u
static debt debts[DEBTS];

int far_ticks_as_before;                    /* the trial in phases.c: only what is over 30 m away and out of sight waits */
int far_ticks_fog = 1;                      /* a trial in survey.c turns the rule for the fog off */
static float fog_ends;                      /* squared, with a metre more; 0: there is none */
static uint32_t in_fog;                     /* every so many frames, for those behind it */
static uint32_t period;                     /* of the actor that far_bearer looked at last: its turn comes every so many frames */
static uint32_t level, frame, self, every, updated, left_out;
static double now;
static float eye[3];
static uint32_t player, player_pawn;
static uint32_t running;                    /* the actor whose update runs: it may call its base class's */

#ifdef FAR_TICKS_CHECK
static struct { uint32_t actor, name, times; double asked, given; } sums[65536];
static double worst;
static uint32_t rarest, seen;
/* The time that the game had for this object up to now, against what it was given and what is owed. */
static void check(uint32_t actor, float seconds, float owed, float given, int done)
{
    uint32_t at = (actor * 0x9E3779B1u) >> 16;
    while (sums[at].actor && sums[at].actor != actor) at = (at + 1) & 65535u;
    if (sums[at].actor != actor || sums[at].name != MEM32(actor + 0x20)) {
        sums[at].actor = actor; sums[at].name = MEM32(actor + 0x20); sums[at].times = 0;
        sums[at].asked = sums[at].given = 0;
    }
    sums[at].asked += (double)seconds;
    if (done) { sums[at].given += (double)given; sums[at].times = 0; }
    else if (++sums[at].times > rarest) rarest = sums[at].times;
    double wrong = sums[at].asked - sums[at].given - (done ? 0 : (double)owed);
    if (wrong < 0) wrong = -wrong;
    if (wrong > worst) worst = wrong;
    ++seen;
}
#endif
#ifdef FAR_TICKS_TIME
static uint64_t spent[4][2];
static uint32_t times[4][2];
#endif

/* The game's first viewport and in it the player's controller. */
static uint32_t find_player(uint32_t of_level)
{
    uint32_t at = MEM32(of_level + ENGINE);
    if (!at || !(at = MEM32(at + 0x30)) || !MEM32(at + 0x30)) return 0;     /* the client, how many viewports */
    at = MEM32(MEM32(at + 0x2C));
    return at ? MEM32(at + 0x30) : 0;
}

uint32_t far_ticks_player(uint32_t *of_level) { *of_level = level; return level ? find_player(level) : 0; }
void far_ticks_forget(void) { level = 0; }
uint32_t far_ticks_level(void) { return level; }

static void report(void)
{
    static uint32_t frames;
    if (++frames < 300) return;
    host_log("updates: %u a frame, %u left out, every %u\n", (unsigned)(updated / frames), (unsigned)(left_out / frames), (unsigned)every);
#ifdef FAR_TICKS_CHECK
    host_log("CHECK time: %u updates, at most %.4f s wrong, at most %u frames left out in a row\n", (unsigned)seen, worst, (unsigned)rarest);
#endif
#ifdef FAR_TICKS_TIME
    static const char *const kinds[] = {"things", "people", "minds", "particles"};
    for (int i = 0; i < 4; ++i)
        host_log("  %s: near %u in %u us, far %u in %u us\n", kinds[i], (unsigned)(times[i][0] / frames), (unsigned)(spent[i][0] / frames),
                 (unsigned)(times[i][1] / frames), (unsigned)(spent[i][1] / frames));
    memset(spent, 0, sizeof spent); memset(times, 0, sizeof times);
#endif
    frames = updated = left_out = 0;
}

static uint8_t has_things[4096];            /* a mark for each owner that somebody asked for: things ask whether it had its turn, so it must be looked at */
#define OWNER_MARK(actor) has_things[((actor) * 0x9E3779B1u) >> 20]
#define OBJECTS 16384u
static struct { uint32_t actor, name, until, order; } resting[OBJECTS];

/* How far one can see where the player is. The fog changes with the zone, and with a sniper's rifle in the hands. */
static float sight(void)
{
    static uint32_t region, end, fog, has, known;
    if (!known++) {
        region = object_variable("Actor", "Region"); end = object_variable("ZoneInfo", "DistanceFogEnd"); fog = object_switch("ZoneInfo", "bDistanceFog"); has = object_variable("ZoneInfo", "bDistanceFog");
        if (!region || !end || !fog || !has) { host_log("far_ticks: the fog was not found\n"); region = 0; }
    }
    const uint32_t zone = region && player_pawn ? MEM32(player_pawn + region) : 0;
    if (!zone || !(MEM32(zone + has) & fog) || !far_ticks_fog) return 0;
    const float far = MEMF(zone + end) + 80;
    return far * far;
}

void fog_slide(uint32_t level, const float *place);              /* fog_slides.c */
static void new_frame(uint32_t of_level, float seconds)
{
    /* It happened once: tune.py had the engine call StaticLoadObject directly, and changing the level ran out of memory. */
    static int told;
    if (!host_level_loads && !told++) host_log("FAULT level_change.c is not asked when a level loads: old levels will stay in memory\n");
    static uint32_t loads;
    if (loads != host_level_loads) { loads = host_level_loads; memset(has_things, 0, sizeof has_things); memset(resting, 0, sizeof resting); }
    level = of_level;
    now = MEMD(level + SECONDS);
    ++frame;
    report();
    every = seconds > 0 ? (uint32_t)(LONGEST / seconds) : 1;
    if (every > RAREST) every = RAREST;
#ifdef FAR_TICKS_CHECK
    if (every > 1) every = 2 + frame / 50 % 3;   /* try them all */
#endif
    player = find_player(level);
    player_pawn = MEM32(player + PAWN);
    fog_slide(level, player_pawn ? GPTR(player_pawn + PLACE) : NULL);
    fog_ends = sight();
    in_fog = seconds > 0 ? (uint32_t)(LONGEST / seconds) : 1;
    if (in_fog > IN_FOG) in_fog = IN_FOG;
    memcpy(eye, GPTR((player_pawn ? player_pawn : player) + PLACE), sizeof eye);
    sound_look_ahead(level);
}

/* Whose place counts for this one: the person that carries it, or whose mind it is. 0: leave it alone. */
static uint32_t bearer(uint32_t actor, int kind)
{
    if (kind == 2) return MEM32(actor + PAWN);
    for (int i = 0; i < 8; ++i) {
        if (actor == player || actor == player_pawn) return 0;
        if (MEM32(MEM32(actor) + 0x74) == PAWN_TICK) return actor;
        const uint32_t next = MEM32(actor + ACTOR_OWNER);
        if (!next) return actor;
        actor = next;
    }
    return 0;
}

static int unseen(uint32_t actor) { return now - (double)MEMF(actor + DRAWN_AT) > UNSEEN; }

static uint32_t far_bearer(uint32_t actor, int kind)
{
    const uint32_t physics = MEM8(actor + PHYSICS);
    if (every < 2 || !player || (physics != NONE && !(kind == 1 && physics == WALKING))) return 0;
    const uint32_t who = bearer(actor, kind);
    if (!who || who == player_pawn) return 0;
    const int hidden = unseen(actor) && (who == actor || unseen(who));
    if (far_ticks_as_before && !hidden) return 0;
    if (MEM8(who + PHYSICS) > WALKING) return 0;                             /* it falls, or something moves it */
    const float x = MEMF(who + PLACE) - eye[0], y = MEMF(who + PLACE + 4) - eye[1], z = MEMF(who + PLACE + 8) - eye[2];
    const float distance = x * x + y * y + z * z;
    if (fog_ends > 0 && distance > fog_ends && !far_ticks_as_before && in_fog > every) { period = in_fog; return who; }
    period = hidden && (distance > FAR * FAR || ((kind == 0 || kind == 3) && !updates_as_before)) ? every : 2;
    return distance > (far_ticks_as_before ? FAR * FAR : hidden ? NEARER * NEARER : SEEN_FAR * SEEN_FAR) ? who : 0;
}

/* 0 when this level has no player. */
static int in_frame(uint32_t here, float seconds)
{
    if (here != level || MEMD(here + SECONDS) != now) {
        const uint32_t who = find_player(here);
        if (!who || MEM32(who + LEVEL) != here) return 0;                   /* Entry */
        new_frame(here, seconds);
    }
    return 1;
}

static inline void mark(uint32_t actor)
{
    MEM32(actor + FLAGS) = (MEM32(actor + FLAGS) & ~TICKED) | (MEM32(level + TURN) << 5 & TICKED);
}

/* Things are updated after those who carry them; until then the game puts them on a list and asks again. */
static inline int owner_first(uint32_t actor)
{
    const uint32_t owner = MEM32(actor + ACTOR_OWNER);
    if (owner) OWNER_MARK(owner) = 1;
    return owner && ((MEM32(owner + FLAGS) >> 5) & 1) != MEM32(level + TURN) && MEM32(MEM32(actor) + 0xD0) == CHECK_OWNER;
}

/* By the number of an object in the level: this one has no turn before that frame. */
#define ASLEEP 0xFFFFFFFFu                  /* as a name: one that gets no update at all, looked at every 16th frame */
static uint32_t order = 1;                  /* counts how often the level's list was put together */
void far_ticks_list_changed(void) { ++order; }
static inline int resting_now(uint32_t index, uint32_t actor)
{
    return index < OBJECTS && resting[index].actor == actor && resting[index].order == order && (int32_t)(resting[index].until - frame) > 0 && !updates_as_before;
}
static void note_asleep(uint32_t index, uint32_t actor)
{
    if (index >= OBJECTS || updates_as_before || OWNER_MARK(actor)) return;
    resting[index].actor = actor; resting[index].name = ASLEEP; resting[index].until = frame + 16 + (index & 15); resting[index].order = order;
}
static void note_rest(uint32_t index, uint32_t actor, uint32_t who)
{
    if (index >= OBJECTS) return;
    resting[index].actor = 0;
    if (!who || updates_as_before || OWNER_MARK(actor)) return;
    uint32_t next = frame + 1;
    const uint32_t shift = (who * 0x9E3779B1u) >> 24;
    while ((next + shift) % period) ++next;
    resting[index].actor = actor; resting[index].name = MEM32(actor + 0x20); resting[index].until = next; resting[index].order = order;
}
/* The same as waits() below does for one whose turn is later, without a look at the object. 0: it has to be looked at. */
static int still_rests(uint32_t index, uint32_t actor, float seconds)
{
    if (!resting_now(index, actor) || OWNER_MARK(actor)) return 0;
    if (resting[index].name == ASLEEP) return 1;
    debt *d = &debts[(actor * 0x9E3779B1u) >> 20];
    const int mine = d->actor == actor && d->name == resting[index].name;
    const float whole = seconds + (mine && frame - d->frame <= 1 ? d->owed : 0);
    if (mine ? d->overdue : d->frame + 1 >= frame) return 0;
    if (whole + seconds > LONGEST) return 0;
    *d = (debt){actor, resting[index].name, frame, whole, 0};
    ++left_out;
#ifdef FAR_TICKS_CHECK
    check(actor, seconds, whole, 0, 0);
#endif
    return 1;
}

enum { NOW, LATER_FRAME, OWNER_FIRST };
static uint32_t whose_place;                /* what waits() found: whose place counts for a far one, or 0 */
/* When the actor gets its update. NOW: *seconds becomes the time for it. */
static int waits(uint32_t actor, int kind, float *seconds, int *far)
{
    const uint32_t who = whose_place = self ? 0 : far_bearer(actor, kind);
    debt *d = &debts[(actor * 0x9E3779B1u) >> 20];
    const int mine = d->actor == actor && d->name == MEM32(actor + 0x20);
    const float whole = *seconds + (mine && frame - d->frame <= 1 ? d->owed : 0);
    *far = who != 0;
    if (who && !(mine && d->overdue) && (mine || d->frame + 1 < frame) && whole + *seconds <= LONGEST && (frame + ((who * 0x9E3779B1u) >> 24)) % period) {
        *d = (debt){actor, MEM32(actor + 0x20), frame, whole, 0};
        mark(actor);
        ++left_out;
#ifdef FAR_TICKS_CHECK
        check(actor, *seconds, whole, 0, 0);
#endif
        return LATER_FRAME;
    }
    if (owner_first(actor)) {
        /* An owner that gets no updates (a volume, a person whose mind sleeps) lets its things have theirs in every other frame
         * only. So the turn that is missed now comes as soon as it can. */
        if (mine && frame - d->frame <= 1) { d->frame = frame; d->overdue = 1; }
        return OWNER_FIRST;
    }
    if (mine) d->actor = 0;
    ++updated;
#ifdef FAR_TICKS_CHECK
    check(actor, *seconds, 0, whole, 1);
#endif
    *seconds = whole;
    return NOW;
}

static void tick(int kind, recomp_func_t original)
{
    const uint32_t actor = g_ecx;
    if (actor == running || ARG(1) != ALL || (MEM32(actor + FLAGS) & DELETED)) { original(); return; }
    float seconds;
    int far;
    memcpy(&seconds, GPTR(g_esp + 4), 4);
    if (!in_frame(MEM32(actor + LEVEL), seconds)) { original(); return; }
    const int when = waits(actor, kind, &seconds, &far);
    if (when == OWNER_FIRST) { original(); return; }                        /* it puts the actor on the list */
    if (when == LATER_FRAME) {
        g_eax = 1;
        g_esp += 12;
        return;
    }
    memcpy(GPTR(g_esp + 4), &seconds, 4);
    const uint32_t before = running;
    running = actor;
#ifdef FAR_TICKS_TIME
    const uint64_t began = host_ticks_us();
#endif
    original();
#ifdef FAR_TICKS_TIME
    spent[kind][far] += host_ticks_us() - began;
    ++times[kind][far];
#endif
    running = before;
}

/* The game's loop over the objects of a level (ULevel::Tick, 9840C1D2). tools/tune.py puts a call to quiet_ticks() at its
 * head, and one to quiet_later() at the next loop, over the things that waited for their owners. It goes on with the objects that have no update of their own kind, most of which only find out that nothing is to
 * be done, with the memory of the next ones fetched ahead. The translated code does the first one that is of another kind,
 * and comes back. What is done here for an object is AActor::Tick (9840B370) and AActor::TickAuthoritative (9840CA00);
 * whatever is more than a check or a clock is left to the game's own functions.
 * With QUIET_TICKS_CHECK the game's code does every quiet object again, and the objects are compared byte by byte. */
#define STATE 0xCu                          /* what its script does now: place in the script at C, which events it wants at 20 */
#define STATIC 0x2000u                      /* gets no update at all */
#define EVERY 0x60u                         /* its clock: rings every so many seconds, how many went by, how long it lives */
#define PASSED 0x64u
#define LIFE 0x68u
#define ROLE 0x3Du
#define REMOTE_ROLE 0x3Eu
#define MESH 0x14Cu
#define METHOD(actor, offset) MEM32(MEM32(actor) + (offset))
enum { PROCESS_STATE = 0x1C, TICK = 0x74, ANIMATE = 0xC4, ASK_OWNER = 0xD0, TICK_OWN = 0xD4, TICK_SPECIAL = 0xDC, CONTROLLED = 0xE0,
       MOVE = 0x114 };

static void call_with(uint32_t actor, uint32_t method, float seconds)
{
    uint32_t word;
    memcpy(&word, &seconds, 4);
    g_ecx = actor;
    guest_call(METHOD(actor, method), 1, &word, 1);
}

/* AActor::TickAuthoritative for an object whose script sleeps and wants no Tick event, and whose clocks do not ring now.
 * 0: something is to be done, and nothing was changed. */
static int rests(uint32_t actor, float seconds)
{
    const uint32_t state = MEM32(actor + STATE);
    if (METHOD(actor, TICK_OWN) != 0x9822709Au || METHOD(actor, PROCESS_STATE) != 0x9822BCF8u) return 0;
    if (!state || (MEM32(state + 0x24) & 0x10) || MEM32(state + 0xC)) return 0;
    const float rings = MEMF(actor + EVERY), passed = MEMF(actor + PASSED) + seconds, life = MEMF(actor + LIFE);
    if (!(rings <= 0) && !(passed < rings)) return 0;
    if (life != 0 && !(life - seconds > 9.999999747378752e-05f)) return 0;
    if (rings > 0) MEMF(actor + PASSED) = passed;
    if (life != 0) MEMF(actor + LIFE) = life - seconds;
    return 1;
}

#ifdef QUIET_TICKS_CHECK
static uint8_t was[16384], ours[16384];
static uint32_t compared, differ;
#endif

/* AActor::Tick for an object that need not wait for its owner. 0: the player has it, and nothing was done. */
static int quiet(uint32_t actor, float seconds)
{
    const uint32_t owner = MEM32(actor + ACTOR_OWNER);
    if (owner && METHOD(owner, CONTROLLED) != 0x98224EB2u) {
        g_ecx = owner;
        if (guest_call(METHOD(owner, CONTROLLED), 0, NULL, 1)) return 0;
    }
    mark(actor);
    if (MEM32(actor + MESH) || METHOD(actor, ANIMATE) != 0x98225C18u) call_with(actor, ANIMATE, seconds);
#ifdef QUIET_TICKS_CHECK
    /* What follows is the part done by hand. The animation above is the game's own and not repeated. */
    const uint32_t size = OBJECT_SIZE(CLASS(actor));
    memcpy(was, GPTR(actor), size);
#endif
    if (rests(actor, seconds)) {
#ifdef QUIET_TICKS_CHECK
        const uint8_t physics = MEM8(actor + PHYSICS);
        memcpy(ours, GPTR(actor), size);
        memcpy(GPTR(actor), was, size);
        MEM8(actor + PHYSICS) = 0;          /* its movement comes once, below */
        call_with(actor, TICK_OWN, seconds);
        MEM8(actor + PHYSICS) = physics;
        ++compared;
        if (memcmp(GPTR(actor), ours, size)) ++differ;
#endif
        if (MEM8(actor + PHYSICS) && MEM8(actor + ROLE) != 3) call_with(actor, MOVE, seconds);
    } else call_with(actor, TICK_OWN, seconds);
    if (!(MEM32(actor + FLAGS) & DELETED) && METHOD(actor, TICK_SPECIAL) != 0x982237C4u) call_with(actor, TICK_SPECIAL, seconds);
    return 1;
}

#define FETCH(address) __builtin_prefetch(GPTR(address))

#define LATER 0xFCu                         /* ULevel: list of what waits for its owner, items of object and next */
#define ITEMS 0x98682594u                   /* the memory they are in (FMemStack): top, end */

/* 1: had its turn, 0: waits for its owner, -1: the translated code has to do it, and nothing was done. */
static int one(uint32_t here, uint32_t actor, float seconds, uint32_t index)
{
    if (METHOD(actor, TICK) != ACTOR_TICK || MEM32(actor + LEVEL) != here) return -1;
    if (MEM32(actor + FLAGS) & STATIC) { mark(actor); note_asleep(index, actor); return 1; }
    if (METHOD(actor, ASK_OWNER) != CHECK_OWNER || MEM8(actor + ROLE) <= 2 || MEM8(actor + REMOTE_ROLE) == 3) return -1;
    int far;
    const int when = waits(actor, 0, &seconds, &far);
    if (when != OWNER_FIRST) note_rest(index, actor, whose_place);
    if (when == LATER_FRAME) return 1;
    if (when == OWNER_FIRST) {
        const uint32_t item = (MEM32(ITEMS) + 7) & ~7u;
        if (item + 8 > MEM32(ITEMS + 4)) return -1;
        MEM32(actor + FLAGS) = (MEM32(actor + FLAGS) & ~TICKED) | (~MEM32(level + TURN) << 5 & TICKED);     /* old when it rested: quiet_later() must find it without its turn */
        MEM32(ITEMS) = item + 8;
        MEM32(item) = actor;
        MEM32(item + 4) = MEM32(here + LATER);
        MEM32(here + LATER) = item;
        return 0;
    }
    const uint32_t before = running;
    running = actor;
    if (!quiet(actor, seconds)) {           /* the player's things have a time of their own */
        uint32_t arguments[2] = {0, ALL};
        memcpy(&arguments[0], &seconds, 4);
        g_ecx = actor;
        guest_call(ACTOR_TICK, 2, arguments, 1);
    }
    running = before;
    return 1;
}

static void had_turns(uint32_t many)
{
    g_ebx += many;
    MEM32(g_ebp - 0x1C) = g_ebx;
#ifdef QUIET_TICKS_CHECK
    static uint32_t told;
    if (compared >> 13 != told) {
        told = compared >> 13;
        host_log("CHECK quiet: %u objects, %u wrong\n", (unsigned)compared, (unsigned)differ);
    }
#endif
}

void quiet_ticks(void);
void quiet_ticks(void)
{
    const uint32_t here = g_edi;
    const float seconds = MEMF(g_ebp - 0x14);
    uint32_t index = g_esi, many = 0;
    if (self > 1 || MEM32(g_ebp + 8) != ALL || !in_frame(here, seconds)) return;
    for (; (int32_t)index < (int32_t)MEM32(here + 0x30); ++index) {         /* an update may add objects */
        const uint32_t objects = MEM32(here + 0x2C), count = MEM32(here + 0x30);
        if (index + 8 < count) {
            uint32_t next = MEM32(objects + 4 * (index + 8));
            if (next && !resting_now(index + 8, next)) { FETCH(next); FETCH(next + FLAGS); FETCH(next + EVERY); FETCH(next + LEVEL); }
            next = MEM32(objects + 4 * (index + 4));
            if (next && !resting_now(index + 4, next) && !(MEM32(next + FLAGS) & STATIC)) {
                const uint32_t owner = MEM32(next + ACTOR_OWNER), state = MEM32(next + STATE);
                if (owner) { FETCH(owner + FLAGS); FETCH(owner + ACTOR_OWNER); FETCH(owner + PLACE); }
                if (state) FETCH(state + 0x20);
                FETCH(next + MESH);
            }
        }
        const uint32_t actor = MEM32(objects + 4 * index);
        if (!actor) continue;
        if (still_rests(index, actor, seconds)) { ++many; continue; }
        if (MEM32(actor + FLAGS) & DELETED) continue;
        const int turn = one(here, actor, seconds, index);
        if (turn < 0) {                     /* the translated code may ask its owner too */
            const uint32_t owner = MEM32(actor + ACTOR_OWNER);
            if (owner) OWNER_MARK(owner) = 1;
            break;
        }
        many += (uint32_t)turn;
    }
    had_turns(many);
    g_esi = index;
}

/* The same for those that waited for their owners (9840C222). One that has to wait again gets onto the next list. */
void quiet_later(void);
void quiet_later(void)
{
    const uint32_t here = g_edi;
    const float seconds = MEMF(g_ebp - 0x14);
    uint32_t item = g_esi, many = 0;
    if (self > 1 || !item || MEM32(g_ebp + 8) != ALL || !in_frame(here, seconds)) return;
    for (; item; item = MEM32(item + 4)) {
        const uint32_t actor = MEM32(item), flags = MEM32(actor + FLAGS);
        if (((flags >> 5) & 1) == MEM32(here + TURN) || (flags & DELETED)) continue;
        const int turn = one(here, actor, seconds, OBJECTS);
        if (turn < 0) break;
        many += (uint32_t)turn;
    }
    had_turns(many);
    g_esi = item;
}

static void actor_tick(void) { tick(0, sub_9840B370); }
static void pawn_tick(void) { tick(1, sub_98C49D40); }
static void emitter_tick(void) { if (updates_as_before) sub_9842DE30(); else tick(3, sub_9842DE30); }
static void controller_tick(void) { tick(2, sub_98C4CA0E); }

void far_ticks_install(void)
{
    self = guest_command_line && strstr(guest_command_line, "-everytick") != NULL;
    if (guest_command_line && strstr(guest_command_line, "-owntick")) self = 2;
    host_replace(ACTOR_TICK, actor_tick);
    host_replace(PAWN_TICK, pawn_tick);
    host_replace(CONTROLLER_TICK, controller_tick);
    host_replace(EMITTER_TICK, emitter_tick);
    fast_updates_install();
    sound_later_install();
}
