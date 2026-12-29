/* UALAudioSubsystem::Update (98AF7B70), which tells the mixer where each voice is and how loud, took 6 to 8 ms on the Vita each time it ran, at most 13. Little of that
 * is about sound. Two of its loops are done here; tools/tune.py puts a call at the head of each.
 *
 *   - sound_ambient: the game goes over every object of the level, some 4,200, for those with a sound of their own and for the rooms and
 *     volumes. The third processor looks for the first kind while the game's updates run (sound_look_ahead), and the second kind is kept in a list. So an object that
 *     gets its sound within that frame is heard one update later, a tenth of a second.
 *   - sound_voices: the numbers of a voice, with the same operations as in the original. Voices with something rare (music, a voice that fades) are left to the game.
 *
 * With P2_SCENE_CHECK_BUILD the game does each voice again and the records are compared, and all objects are looked at. */
#include "shim.h"
#include "objects.h"
#include "helpers.h"
#include "sound.h"
#include "sound_update.h"
#include <math.h>
#ifdef __vita__
#include <malloc.h>
#include <psp2/kernel/sysmem.h>
#endif

int sound_update_as_before;                 /* the trial in phases.c */
void sound_ambient(void);
void sound_voices(void);

/* ---------------------------------------------------- objects that sound */
#define OBJECTS(level) MEM32((level) + 0x2Cu)
#define COUNT(level) MEM32((level) + 0x30u)
#define OWN_SOUND 0x90u                     /* AActor::AmbientSound */
#define ZONE_INFO 0x98AFD308u               /* ALAudio's imports: the classes */
#define VOLUME 0x98AFD30Cu
#define MOST 2048u
typedef struct { uint32_t at[MOST], actor[MOST], count, next; } list;

static list found;                          /* by the third processor */
static struct { uint32_t objects, count, level, loads; } asked;
static uint32_t rounds, done_round;
static uint64_t asked_at;
#define GOOD_FOR 200000u                    /* microseconds */
#ifdef __vita__
static uint32_t heap, heap_size;
static int may_ask(void)
{
    static int known;
    if (!known) {
        void *const p = malloc(16);
        SceKernelMemBlockInfo info = {.size = sizeof info};
        known = -1;
        if (p && sceKernelGetMemBlockInfoByAddr(p, &info) >= 0) { heap = ADDRESS(info.mappedBase); heap_size = (uint32_t)info.mappedSize - 0x1000; known = 1; }
        free(p);
    }
    return known > 0;
}
/* The game may move the list or free an object meanwhile. What is read then can be anything, but only the game's heap is read. */
static inline int safe(uint32_t at) { return at - heap < heap_size && !(at & 3); }
#else
static int may_ask(void) { return 1; }
static inline int safe(uint32_t at) { return at != 0; }
#endif

static void look_for_sounds(void)
{
    const uint32_t round = __atomic_load_n(&rounds, __ATOMIC_ACQUIRE);
    if (round == done_round) return;        /* called twice */
    const uint32_t objects = asked.objects, count = asked.count;
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (i + 8 < count) __builtin_prefetch(GPTR(MEM32(objects + 4 * (i + 8)) + OWN_SOUND));
        const uint32_t actor = MEM32(objects + 4 * i);
        if (!safe(actor) || !MEM32(actor + OWN_SOUND)) continue;
        if (n == MOST) return;              /* never done: the game looks itself */
        found.at[n] = i; found.actor[n++] = actor;
    }
    found.count = n;
    __atomic_store_n(&done_round, round, __ATOMIC_RELEASE);
}
void sound_look_ahead(uint32_t level)
{
    if (sound_update_as_before || !sound_update_is_next() || !may_ask()) return;
    if (__atomic_load_n(&done_round, __ATOMIC_ACQUIRE) != rounds) return;       /* the last one still runs */
    asked.objects = OBJECTS(level); asked.count = COUNT(level); asked.level = level; asked.loads = host_level_loads;
    if (!safe(asked.objects)) return;
    asked_at = host_ticks_us();
    __atomic_store_n(&rounds, rounds + 1, __ATOMIC_RELEASE);
#ifdef __vita__
    helpers_call_third(look_for_sounds);
#else
    look_for_sounds();                      /* the tests have no heap whose bounds are known */
#endif
}

static int is(uint32_t actor, uint32_t class)
{
    for (uint32_t c = CLASS(actor); c; c = MEM32(c + 0x28)) if (c == class) return 1;
    return 0;
}
static int is_room(uint32_t actor) { return is(actor, MEM32(ZONE_INFO)) || is(actor, MEM32(VOLUME)); }

static list rooms;
static uint32_t rooms_level, rooms_loads, rooms_seen;
/* New objects go to the end of the level's list. If one of the rooms is not where it was, all are looked at again. */
static int know_rooms(uint32_t level)
{
    const uint32_t objects = OBJECTS(level), count = COUNT(level);
    int again = level != rooms_level || rooms_loads != host_level_loads || count < rooms_seen;
    for (uint32_t i = 0; i < rooms.count && !again; ++i) again = MEM32(objects + 4 * rooms.at[i]) != rooms.actor[i];
    if (again) { rooms_level = level; rooms_loads = host_level_loads; rooms_seen = rooms.count = 0; }
    for (; rooms_seen < count; ++rooms_seen) {
        const uint32_t actor = MEM32(objects + 4 * rooms_seen);
        if (!actor || !is_room(actor)) continue;
        if (rooms.count == MOST) { rooms_level = 0; return 0; }
        rooms.at[rooms.count] = rooms_seen; rooms.actor[rooms.count++] = actor;
    }
    return 1;
}

static uint32_t next_of(list *l, uint32_t from)
{
    while (l->next < l->count && l->at[l->next] < from) ++l->next;
    return l->next < l->count ? l->at[l->next] : ~0u;
}

/* At 98AF85B3, the head of the loop: the number of the object that comes next is at EBP - 74, the level at EBP - 1C. */
void sound_ambient(void)
{
    static uint32_t begun, usable, end;
    const uint32_t ebp = g_ebp, level = MEM32(ebp - 0x1C), from = MEM32(ebp - 0x74), objects = OBJECTS(level), count = COUNT(level);
    if (begun != ebp || from <= end || !from) {                             /* the first time in this update */
        usable = !sound_update_as_before && __atomic_load_n(&done_round, __ATOMIC_ACQUIRE) == rounds && rounds && asked.level == level && asked.loads == host_level_loads
                 && host_ticks_us() - asked_at < GOOD_FOR && asked.count <= count && know_rooms(level);
        for (uint32_t i = 0; i < found.count && usable; ++i) usable = MEM32(objects + 4 * found.at[i]) == found.actor[i];
        found.next = rooms.next = 0;
        begun = ebp;
    }
    end = from;
    if (!usable) return;
    uint32_t next, room = next_of(&rooms, from), at = from;
    while ((next = next_of(&found, at)) != ~0u && !MEM32(found.actor[found.next] + OWN_SOUND)) at = next + 1;
    if (room < next) next = room;
    for (uint32_t i = from > asked.count ? from : asked.count; i < count && i < next; ++i) {    /* new ones */
        const uint32_t actor = MEM32(objects + 4 * i);
        if (actor && MEM32(actor + OWN_SOUND)) next = i;
    }
    if (next > count) next = count;
#ifdef P2_SCENE_CHECK_BUILD
    static uint32_t looks, late, wrong, times;
    for (uint32_t i = from; i < next; ++i) {
        const uint32_t actor = MEM32(objects + 4 * i);
        if (!actor) continue;
        ++looks;
        late += MEM32(actor + OWN_SOUND) != 0;
        wrong += is_room(actor);
    }
    if (next == count && ++times % 100 == 0) host_log("CHECK objects that sound: %u updates, %u passed over, %u of them late, %u rooms missed; %u rooms, %u found\n",
                                                      (unsigned)times, (unsigned)looks, (unsigned)late, (unsigned)wrong, (unsigned)rooms.count, (unsigned)found.count);
#endif
    if (next == count) begun = 0;
    MEM32(ebp - 0x74) = next;
}

/* ---------------------------------------------------- the voices */
/* UALAudioSubsystem */
#define VIEWPORT 0x2Cu
#define ROOM_NOW 0x6Cu
#define VOICES 0x7Cu                        /* list, number */
#define VOLUME_SET 0xB4u
#define VOLUME_NOW 0xB8u
#define OWN_PITCH 0xE0u                     /* the pitch does not follow the speed of the game */
#define HAS_EAX 0x98B051C4u
#define SOURCEF 0x98B05740u                 /* where it keeps the addresses of OpenAL's functions */
#define SOURCEFV 0x98B05748u
#define PRIORITY 0x98AF6E80u
#define POINT_REGION 0x98AFD2BCu            /* an import */
/* a voice, 6C bytes */
enum { SOURCE = 4, ACTOR = 8, PLACE = 0xC, URGENT = 0x18, RADIUS = 0x1C, HEARD_AS = 0x20, BEFORE = 0x24, WANTED = 0x28, SINCE = 0x2C, LOUD = 0x34, FADES = 0x44, FLAGS = 0x48,
       NUMBER = 0x4C, WAITS = 0x54, MEASURE = 0x5C, FADE_LEFT = 0x60, VOICE = 0x6C };
enum { MUSIC = 4, NOWHERE = 0x10, SPEED_OF_GAME = 0x20, STAYS = 0x40 };
/* AActor */
#define A_PLACE 0xE0u
#define A_SPEED 0xF8u
#define A_VOLUME 0x1B0u
#define A_PITCH 0x1B1u
#define A_KIND 0x1B2u
#define A_LIGHT 0x1C9u
#define A_BRIGHT 0x1CCu
#define METRES 0.01269999984651804f         /* 98AFF6C8 */
#define BEHIND_WALLS 0.3499999940395355f    /* 98AFF6D0 */

static inline uint32_t bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline float between(float v, float low, float high) { return low > v ? low : high > v ? v : high; }
static void set(uint32_t source, uint32_t what, float v) { guest_call(MEM32(SOURCEF), 3, (uint32_t[]){source, what, bits(v)}, 0); }

static int plain(uint32_t v)
{
    return !(MEM32(v + FLAGS) & MUSIC) && !MEM32(v + FADES) && !MEM32(v + FADE_LEFT) && !MEM32(v + MEASURE) && !MEM32(HAS_EAX);
}

static void voice(uint32_t ebp, uint32_t audio, uint32_t v)
{
    const uint32_t level = MEM32(ebp - 0x1C), viewport = MEM32(audio + VIEWPORT), actor = MEM32(v + ACTOR), flags = MEM32(v + FLAGS), source = MEM32(v + SOURCE);
    const float *const our_speed = (const float *)GPTR(ebp - 0x118);
    float speed[3] = {0, 0, 0}, loud = MEMF(v + LOUD);
    if (actor && !(flags & STAYS)) {
        memcpy(GPTR(v + PLACE), GPTR(actor + A_PLACE), 12);
        if (!(flags & NOWHERE)) for (uint32_t i = 0; i < 3; ++i) speed[i] = (MEMF(actor + A_SPEED + 4 * i) - our_speed[i]) * METRES;
        if ((flags & SPEED_OF_GAME) && !MEM32(audio + OWN_PITCH)) {
            const uint32_t info = MEM32(OBJECTS(level));    /* ULevel::GetLevelInfo */
            set(source, 0x1003, between((float)MEM8(actor + A_PITCH) / 64.0f * MEMF(info + 0x2C0), 0.5f, 2.0f));
        }
        if ((MEM32(v + NUMBER) & 0xE) == 8) {
            loud = (float)MEM8(actor + A_VOLUME) * MEMF(audio + VOLUME_SET) / 255.0f * MEMF(audio + VOLUME_NOW);
            MEMF(v + LOUD) = loud;
            if (MEM8(actor + A_LIGHT)) loud = MEMF(actor + A_BRIGHT) / 255.0f * loud;
        }
    }
    if (!(flags & NOWHERE)) {
        float radius = MEMF(v + RADIUS);
        uint32_t ask[8];
        memcpy(ask, GPTR(v + PLACE), 12);
        memcpy(ask + 3, GPTR(ebp - 0x44), 12);
        ask[6] = actor; ask[7] = actor ? MEM8(actor + A_KIND) : 0;
        g_ecx = level;
        if (!guest_call(MEM32(MEM32(level) + 0xF4), 8, ask, 1)) {           /* IsAudibleAt */
            uint32_t region[3], where[5] = {ADDRESS(region), MEM32(MEM32(viewport + 0x30) + 0x80)};
            memcpy(where + 2, GPTR(v + PLACE), 12);
            g_ecx = MEM32(level + 0x8C);
            guest_call(MEM32(POINT_REGION), 5, where, 1);
            g_ecx = level;
            guest_call(MEM32(MEM32(level) + 0xF8), 2, (uint32_t[]){region[2] & 0xFF, MEM8(audio + ROOM_NOW)}, 1);
            radius = (float)st_pop() * radius;
            MEMF(v + HEARD_AS) = radius;
            radius = radius * BEHIND_WALLS;
        } else MEMF(v + HEARD_AS) = radius;
        const double now = MEMD(viewport + 0x12C);
        if (!(MEMF(v + WANTED) == radius)) { MEMD(v + SINCE) = now; MEMF(v + WANTED) = radius; }
        const double passed = now - MEMD(v + SINCE);
        if (1.0 > passed) { const float old = MEMF(v + BEFORE); radius = (radius - old) * (float)passed + old; }
        else MEMF(v + BEFORE) = radius;
        if (!(radius >= 1.0f)) radius = 1.0f;
        set(source, 0x1020, radius * METRES);
    }
    set(source, 0x100A, between(loud, 0, 1));
    uint32_t what[7] = {viewport};
    memcpy(what + 1, GPTR(v + PLACE), 12);
    what[4] = MEM32(v + LOUD); what[5] = MEM32(v + HEARD_AS); what[6] = flags;
    g_ecx = audio;
    guest_call(PRIORITY, 7, what, 1);
    MEMF(v + URGENT) = (float)st_pop();
    if (flags & NOWHERE) return;
    float place[3];
    for (uint32_t i = 0; i < 3; ++i) place[i] = MEMF(v + PLACE + 4 * i) * METRES;
    place[2] = place[2] * -1.0f;
    const int too_fast = sqrtf(speed[0] * speed[0] + speed[1] * speed[1] + speed[2] * speed[2]) > 300.0f;
    for (int i = 0; i < 3; ++i) speed[i] = too_fast ? 0 : speed[i] * METRES;
    guest_call(MEM32(SOURCEFV), 3, (uint32_t[]){source, 0x1004, ADDRESS(place)}, 0);
    guest_call(MEM32(SOURCEFV), 3, (uint32_t[]){source, 0x1006, ADDRESS(speed)}, 0);
}

#ifdef P2_SCENE_CHECK_BUILD
static struct { uint32_t index, record[VOICE / 4], numbers[10]; int waits; } mine;
static void compare(uint32_t v)
{
    static uint32_t voices, wrong, off;
    uint32_t numbers[10];
    if (!mine.waits) return;
    mine.waits = 0;
    sound_source_numbers(MEM32(v + SOURCE), numbers);
    int differs = 0;
    for (uint32_t i = 0; i < VOICE / 4; ++i) if (mine.record[i] != MEM32(v + 4 * i)) { differs = 1; if (off++ < 20) host_log("CHECK voice: word %X is %08X, not %08X\n", (unsigned)(4 * i), (unsigned)mine.record[i], (unsigned)MEM32(v + 4 * i)); }
    for (int i = 0; i < 10; ++i) if (mine.numbers[i] != numbers[i]) { differs = 1; if (off++ < 20) host_log("CHECK voice: number %d is %08X, not %08X\n", i, (unsigned)mine.numbers[i], (unsigned)numbers[i]); }
    wrong += (uint32_t)differs;
    if (++voices % 200 == 0) host_log("CHECK voices: %u, %u wrong\n", (unsigned)voices, (unsigned)wrong);
}
#endif

/* At 98AF8B62, the head of the loop: the number of the voice that comes next is at EBP - 18, the object at EBP - 14. */
void sound_voices(void)
{
    const uint32_t ebp = g_ebp, audio = MEM32(ebp - 0x14), voices = MEM32(audio + VOICES), count = MEM32(audio + VOICES + 4);
    uint32_t index = MEM32(ebp - 0x18);
    if (sound_update_as_before) return;
#ifdef P2_SCENE_CHECK_BUILD
    if (index && index <= count) compare(voices + VOICE * (index - 1));
#endif
    for (; index < count; ++index) {
        const uint32_t v = voices + VOICE * index;
        if (!MEM32(v + NUMBER) || MEM32(v + WAITS)) continue;
        if (!plain(v)) break;
#ifdef P2_SCENE_CHECK_BUILD
        uint32_t was[VOICE / 4], numbers[10];
        memcpy(was, GPTR(v), VOICE);
        sound_source_numbers(MEM32(v + SOURCE), numbers);
        voice(ebp, audio, v);
        memcpy(mine.record, GPTR(v), VOICE);
        sound_source_numbers(MEM32(v + SOURCE), mine.numbers);
        sound_source_restore(MEM32(v + SOURCE), numbers);
        memcpy(GPTR(v), was, VOICE);
        mine.waits = 1;
        break;
#else
        voice(ebp, audio, v);
#endif
    }
    MEM32(ebp - 0x18) = index;
}
