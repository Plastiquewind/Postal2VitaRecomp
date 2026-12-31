/* Whom a sound concerns, without a search. For each sound that starts, ALAudio.dll goes through all actors of the level twice: is a film scene
 * (ASceneManager) running, and which player (APlayerController) gets subtitles. A place full of sounds starts several in every frame, as those
 * that find no free channel are tried again, and a level has thousands of actors.
 *
 * Here their numbers are kept. New actors go to the end of the level's list, so only those are looked at; every few hundred sounds, and when
 * an actor is no longer where it was, all are. */
#include "objects.h"
#include "sound.h"
#include "sound_update.h"

int sound_range_last;                       /* the trial in phases.c */
#define ACTORS(level) MEM32((level) + 0x2Cu)
#define COUNT(level) MEM32((level) + 0x30u)
#define LEVEL_OF(actor) MEM32((actor) + 0x84u)
#define DELETED(actor) (MEM8((actor) + 0x28u) & 0x10u)
#define RUNS(film) (MEM8((film) + 0x2A8u) & 1u)
#define FILM 0x98AFD304u                    /* ALAudio's imports: the classes, and ASubtitleManager::InsertSound */
#define PLAYER 0x98AFD310u
#define INSERT_SOUND 0x98AFD2D4u
#define IS_LOCAL 0x170u                     /* in a player's table of methods */
#define SUBTITLES 0x664u

enum { FILMS, PLAYERS, KINDS, MOST = 32, ALL_AFTER = 300 };
static struct { uint32_t at[MOST], actor[MOST]; int count; } lists[KINDS];
static uint32_t of_level, loads, seen, asked;

static int is(uint32_t actor, uint32_t class)
{
    for (uint32_t c = CLASS(actor); c; c = MEM32(c + 0x28)) if (c == class) return 1;
    return 0;
}

/* Zero if there are more than the lists take, which leaves the search to the game. */
static int look(uint32_t level)
{
    const uint32_t actors = ACTORS(level), count = COUNT(level);
    int all = level != of_level || loads != host_level_loads || count < seen || ++asked >= ALL_AFTER;
    for (int k = 0; k < KINDS && !all; ++k)
        for (int i = 0; i < lists[k].count; ++i) all |= MEM32(actors + 4 * lists[k].at[i]) != lists[k].actor[i];
    if (all) { of_level = level; loads = host_level_loads; seen = asked = 0; lists[FILMS].count = lists[PLAYERS].count = 0; }
    for (; seen < count; ++seen) {
        const uint32_t actor = MEM32(actors + 4 * seen);
        if (!actor) continue;
        const int k = is(actor, MEM32(FILM)) ? FILMS : is(actor, MEM32(PLAYER)) ? PLAYERS : KINDS;
        if (k == KINDS) continue;
        if (lists[k].count == MOST) { of_level = 0; return 0; }
        lists[k].at[lists[k].count] = seen;
        lists[k].actor[lists[k].count++] = actor;
    }
    return 1;
}

#ifdef P2_SCENE_CHECK_BUILD
static void check(uint32_t level, uint32_t film)
{
    static uint32_t checks, wrong;
    uint32_t first = COUNT(level);
    int players = 0;
    for (uint32_t i = COUNT(level); i--;) {
        const uint32_t actor = MEM32(ACTORS(level) + 4 * i);
        if (!actor) continue;
        if (!DELETED(actor) && is(actor, MEM32(FILM)) && RUNS(actor)) first = i;
        players += is(actor, MEM32(PLAYER));
    }
    wrong += first != film || players != lists[PLAYERS].count;
    if (++checks % 100 == 0) host_log("CHECK sound actors: %u searches, %u wrong; %d films, %d players, of %u actors\n", (unsigned)checks, (unsigned)wrong, lists[FILMS].count, players, (unsigned)COUNT(level));
}
#endif

/* In UALAudioSubsystem::PlaySound, at the head of the search (HOOKS in tools/tune.py): ECX the sound's actor, ESI the number to go on with. The
 * game goes on from the film that runs, or from the end. */
void sound_film(void);
void sound_film(void)
{
    const uint32_t level = LEVEL_OF(g_ecx);
    if (g_esi || !level || !look(level)) return;
    uint32_t next = COUNT(level);
    for (int i = lists[FILMS].count; i--;) if (!DELETED(lists[FILMS].actor[i]) && RUNS(lists[FILMS].actor[i])) next = lists[FILMS].at[i];
#ifdef P2_SCENE_CHECK_BUILD
    check(level, next);
#endif
    g_esi = next;
}

/* Subtitles for a sound: (actor, sound), which the function takes off. */
void __real_sub_98AF2D40(void);
void __wrap_sub_98AF2D40(void);
void __wrap_sub_98AF2D40(void)
{
    const uint32_t actor = ARG(0), sound = ARG(1), level = actor ? LEVEL_OF(actor) : 0;
    if (sound && level) {
        if (!look(level)) { __real_sub_98AF2D40(); return; }
        for (int i = 0; i < lists[PLAYERS].count; ++i) {
            const uint32_t player = lists[PLAYERS].actor[i], arguments[2] = {actor, sound};
            g_ecx = player;
            if (!guest_call(MEM32(MEM32(player) + IS_LOCAL), 0, arguments, 0) || !MEM32(player + SUBTITLES)) continue;
            g_ecx = MEM32(player + SUBTITLES);
            guest_call(MEM32(INSERT_SOUND), 2, arguments, 1);
        }
    }
    g_esp += 12;
}

/* UALAudioSubsystem::Update(viewport), once a drawing: places and loudness of up to 64 voices, 5 to 8 ms on the Vita. What starts or stops a sound does
 * it at once, by other ways. So it is enough to do this in every third frame, and at least ten times a second. */
#define EVERY_FRAMES 3u
#define AT_LEAST 100000u                    /* microseconds */
int sound_updates_always;                   /* the trial in phases.c */
void __real_sub_98AF7B70(void);
void __wrap_sub_98AF7B70(void);
static uint64_t last;
static uint32_t left_out;
int sound_update_is_next(void) { return sound_updates_always || left_out + 1 >= EVERY_FRAMES || host_ticks_us() - last >= AT_LEAST / 2; }
void __wrap_sub_98AF7B70(void)
{
    static uint32_t in_level, viewport;
    const uint64_t now = host_ticks_us();
    if (!sound_updates_always && in_level == host_level_loads && viewport == ARG(0) && ++left_out < EVERY_FRAMES && now - last < AT_LEAST) { g_esp += 8; return; }
    last = now; left_out = 0; in_level = host_level_loads; viewport = ARG(0);
    __real_sub_98AF7B70();
#ifdef PHASES
    { extern uint32_t second_core_on; static int said; if (said < 3) { ++said; host_log("SOUND UPDATE: the renderer is %s\n", second_core_on ? "at work" : "through"); } }
    /* what the two ways of sound_update.c take, for a trial */
    static uint32_t us[2], most[2], times[2];
    const uint32_t took = (uint32_t)(host_ticks_us() - now), way = sound_update_as_before || sound_range_last;
    us[way] += took; ++times[way];
    if (took > most[way]) most[way] = took;
    if (times[0] + times[1] < 100) return;
    host_log("SOUND UPDATE new %u us, at most %u, %u times; as before %u, at most %u, %u times\n", (unsigned)(us[0] / (times[0] ? times[0] : 1)), (unsigned)most[0], (unsigned)times[0],
             (unsigned)(us[1] / (times[1] ? times[1] : 1)), (unsigned)most[1], (unsigned)times[1]);
    memset(us, 0, sizeof us); memset(most, 0, sizeof most); memset(times, 0, sizeof times);
#endif
}

/* The constant sounds of a place (98AFA720: the list of those that could play, an actor, the level, the listener's place). The game first finds out whether walls are
 * between a sound and the listener, which takes line checks through the level, and then whether it is near enough. Walls only make its radius smaller, so one that is
 * out of the whole radius is passed over at once. What the listener carries is always played. */
#define VIEWPORT 0x2Cu                      /* UALAudioSubsystem */
#define VIEWER 0x40Cu                       /* the player's controller: whom the camera looks at */
#define OWNED_BY 0x74u                      /* AActor */
#define PLACE 0xE0u
#define RADIUS 0x1ACu
#define RADIUS_TIMES 0x98AFD28Cu            /* an import: by how much a radius is larger than the number says */
void __real_sub_98AFA720(void);
void __wrap_sub_98AFA720(void);
static int out_of_range(uint32_t audio, uint32_t actor, uint32_t to)
{
    const uint32_t viewer = MEM32(MEM32(MEM32(audio + VIEWPORT) + 0x30) + VIEWER);
    for (uint32_t a = actor; a; a = MEM32(a + OWNED_BY)) if (a == viewer) return 0;
    const float x = MEMF(actor + PLACE) - MEMF(to), y = MEMF(actor + PLACE + 4) - MEMF(to + 4), z = MEMF(actor + PLACE + 8) - MEMF(to + 8);
    const float radius = MEMF(actor + RADIUS) * MEMF(MEM32(RADIUS_TIMES));
    return y * y + x * x + z * z > radius * radius * 1.0001f;
}
void __wrap_sub_98AFA720(void)
{
    const uint32_t list = ARG(0);
    const int far = !sound_range_last && out_of_range(g_ecx, ARG(1), ARG(3));
#ifdef P2_SCENE_CHECK_BUILD
    static uint32_t asked, passed, wrong;
    const uint32_t before = MEM32(list + 4);
    __real_sub_98AFA720();
    ++asked; passed += (uint32_t)far; wrong += far && MEM32(list + 4) != before;
    if (asked % 5000 == 0) host_log("CHECK sounds of the place: %u asked, %u out of range, %u of them wrong\n", (unsigned)asked, (unsigned)passed, (unsigned)wrong);
#else
    (void)list;
    if (far) { g_esp += 20; return; }
    __real_sub_98AFA720();
#endif
}

/* Whether the way from a sound to the listener is free (ULevel::IsAudibleAt: the sound's place, the listener's, actor, kind). The game asks for each voice and
 * each sound of a place in every frame, and each answer takes two line checks through the level. An answer is good for a fifth of a second or a
 * little more, not all for the same time, so that they do not end together, or until one of the two has moved two metres. */
#define KEPT 512u                           /* a power of two */
#define GOOD_FOR 200000u                    /* microseconds */
#define FAR_ENOUGH (160.0f * 160.0f)
int sound_asks_always;                      /* the trial in phases.c */
static struct { uint64_t until; uint32_t actor, kind, level, free; float from[3], to[3]; } kept[KEPT];

static int moved(const float *a, const float *b)
{
    float sum = 0;
    for (int i = 0; i < 3; ++i) sum += (a[i] - b[i]) * (a[i] - b[i]);
    return !(sum < FAR_ENOUGH);
}

void __real_sub_98406250(void);
void __wrap_sub_98406250(void);
void __wrap_sub_98406250(void)
{
    static uint32_t spread;
    float ends[6];
    memcpy(ends, GPTR(g_esp + 4), sizeof ends);
    const uint32_t level = g_ecx, actor = ARG(6), kind = ARG(7);
    uint32_t at = actor;
    if (!actor) for (int i = 0; i < 3; ++i) { uint32_t bits; memcpy(&bits, &ends[i], 4); at = at * 31 + bits; }
    at = at * 0x9E3779B1u >> 23;            /* the upper 9 bits: KEPT */
    const uint64_t now = host_ticks_us();
    const int good = !sound_asks_always && now < kept[at].until && kept[at].actor == actor && kept[at].kind == kind && kept[at].level == level &&
                     !moved(kept[at].from, ends) && !moved(kept[at].to, ends + 3);
#ifdef P2_SCENE_CHECK_BUILD
    static uint32_t asks, old, differ;
    ++asks; old += good;
    const uint32_t was = kept[at].free;
    if (asks % 5000 == 0) host_log("CHECK sound heard: %u asked, %u answers kept, %u of them out of date\n", (unsigned)asks, (unsigned)old, (unsigned)differ);
#else
    if (good) { g_eax = kept[at].free; g_esp += 36; return; }
#endif
    __real_sub_98406250();
#ifdef P2_SCENE_CHECK_BUILD
    if (good) { differ += !was != !g_eax; return; }
#endif
    spread = spread * 1103515245u + 12345u;
    kept[at].until = now + GOOD_FOR + (spread >> 16) % (GOOD_FOR / 2);
    kept[at].actor = actor; kept[at].kind = kind; kept[at].level = level; kept[at].free = g_eax;
    memcpy(kept[at].from, ends, 12);
    memcpy(kept[at].to, ends + 3, 12);
}
