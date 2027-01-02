/* The first step of drawing a scene: FLevelSceneNode::Render goes over every object of the level, some 4,200 in a town, asks
 * whether it is wanted (FilterActor, 9845BD30) and hangs it on the lists of the parts of the level that it is in. On the Vita
 * this took about 12 ms a frame, most of it spent waiting for memory, since each object needs six lines of the cache.
 *
 * tools/tune.py puts a call to scene_objects() at the head of that loop (9847767A). It does the same for one object after
 * the other, with the memory of the next ones fetched ahead, and returns at the first object that needs anything rare: the
 * translated code does that one and comes back. All is decided before anything is written.
 *
 * Three quarters of the objects never move (bStatic). Each look at one of them in main memory takes 0.3 us, and most are in no room in view. So they are
 * sorted into the rooms (the parts of the level) once, passed over here, and put on a room's list when scene_walk.c comes to that room (scene_fixed_room),
 * in the same order as the original would. If the original's walk is used, all rooms get theirs before it (scene_fixed_all).
 *
 * The others, about a thousand, are asked by all three processors (helpers.h), 64 numbers at a time. The game's own thread then goes
 * over the answers in order. What it needs of an object lies in the shared cache by then.
 *
 * With SCENE_OBJECTS_CHECK the translated code does everything again, and the lists are compared byte by byte. */
#include "shim.h"
#include "objects.h"
#include "helpers.h"

#ifdef P2_SCENE_CHECK_BUILD
#define SCENE_OBJECTS_CHECK
#endif

void scene_objects(void);
int scene_objects_as_before, scene_objects_alone;   /* the trials in phases.c */

#define FILTER 0x9822B870u                  /* FLevelSceneNode's method 0x24 */
#define SKELETAL_MESH 0x98854E58u           /* the class */
#define IS_EDITOR 0x9886B2F4u               /* Engine's import: GIsEditor */
#define MEMORY 0x9883F5E0u                  /* the frame's memory (FMemStack): top, end */
/* the loop's variables, by their place in the frame of 984774B0 */
#define V(offset) MEM32(ebp - (offset))
#define SCENE V(0xF80)
#define LEVEL V(0xF94)
#define DYNAMIC V(0xF54)                    /* list of the objects that are in no part of the level */
#define LIGHTS V(0xF50)
#define SPRITES V(0xF5C)                    /* one word for each object */
#define NODES V(0xF58)                      /* one list for each part of the level */
#define WITH_LIGHTS V(0xF78)
/* what the player is shown (EShowFlags), at 0x3F8 of the player's controller */
#define NEEDED (0x8u | 0x4000u | 0x8000000u) /* with these the class of an object does not matter */
#define FROM_PLAYER 0x2800u                 /* objects too far from the player's eyes are left out */

enum { SKIP, TO_NODES, TO_DYNAMIC, ASK };

static struct { uint32_t zone, parent, viewer; int from_behind, from_player; uint32_t tags, tag_count; float x, y, z; } now;

static int look(uint32_t scene)
{
    const uint32_t viewport = MEM32(scene + 4), player = MEM32(viewport + 0x30);
    if (!player || MEM32(MEM32(IS_EDITOR)) || MEM32(MEM32(scene) + 0x24) != FILTER) return 0;
    const uint32_t show = MEM32(player + 0x3F8);
    if ((show & NEEDED) != NEEDED) return 0;
    now.zone = MEM32(scene + 0x1C4);
    now.parent = MEM32(scene + 8);
    now.from_player = (show & FROM_PLAYER) != 0;
    now.viewer = MEM32(scene + 0x1C0);
    now.from_behind = MEM8(player + 0x3B8) & 1;
    now.tag_count = 0;
    if (now.from_player) {
        g_ecx = player;
        const uint32_t eyes = guest_call(MEM32(MEM32(player) + 0x160), 0, NULL, 1), info = MEM32(eyes + 0xDC);
        now.x = MEMF(eyes + 0xE0); now.y = MEMF(eyes + 0xE4); now.z = MEMF(eyes + 0xE8);
        if (info && (int32_t)MEM32(info + 0x364) > 0) { now.tag_count = MEM32(info + 0x364); now.tags = MEM32(info + 0x360); }
    }
    return 1;
}

/* Our renderer notes the level as it is seen from all distances (world_test.c). */
#ifdef WORLD_TEST
int world_test_collecting(void);
#define EVERY_DISTANCE world_test_collecting()
#else
#define EVERY_DISTANCE 0
#endif
/* What happens to an object. ASK: something rare, only the translated code knows. */
static inline int decide(uint32_t actor, int with_lights)
{
    const uint32_t flags = MEM32(actor + 0x28), more = MEM32(actor + 0x1DC);
    int answer = SKIP;
    if (more & 4) return ASK;
    if (!(flags & 2)) {
        int wanted = 1;
        const uint32_t base = MEM32(actor + 0x9C);
        if (base && MEM32(actor + 0x138)) {                 /* hangs on a bone: drawn together with whom it belongs to */
            const uint32_t mesh = MEM32(base + 0x14C);
            if (mesh && CLASS(mesh) != SKELETAL_MESH) return ASK;
            wanted = !mesh;
        }
        if (wanted && (flags & 0x600)) {                    /* seen by its owner only, or by all but its owner */
            uint32_t owner = actor;
            while (owner && owner != now.viewer) owner = MEM32(owner + 0x74);
            if ((flags & 0x400) && !owner) wanted = 0;
            if ((flags & 0x200) && owner && !now.from_behind) wanted = 0;
        }
        if (wanted && now.from_player) {
            const float limit = MEMF(actor + 0x1A4);
            if (limit != 0 && !EVERY_DISTANCE) {
                const float x = MEMF(actor + 0xE0) - now.x, y = MEMF(actor + 0xE4) - now.y, z = MEMF(actor + 0xE8) - now.z;
                const float distance = x * x + y * y + z * z, square = limit * limit;
                const int farther = distance > square * 1.0001f, nearer = distance < square * 0.9999f;
                if (farther == nearer) return ASK;          /* too close to call, or not a number */
                wanted = limit > 0 ? nearer : farther;
            }
            for (uint32_t i = 0; wanted && i < now.tag_count && !EVERY_DISTANCE; ++i) wanted = MEM32(now.tags + 4 * i) != MEM32(actor + 0x48);
        }
        if (wanted) answer = now.zone && MEM32(actor + 0xB0) ? TO_NODES : TO_DYNAMIC;
    }
    if (with_lights && MEM8(actor + 0x1C9)) {
        const uint32_t light = MEM32(actor + 0xD0);
        if (!light || MEM32(light + 0x30) || MEM32(light + 0x34)) return ASK;
        if (!now.parent && ((flags & 0x50) || (more & 8))) return ASK;
    }
    return answer;
}

#define FETCH(address) __builtin_prefetch(GPTR(address))

/* ---------------------------------------------------- the objects that never move, by room */
#define OBJECTS 16384u
#define ROOMS 16384u
#define PLACES 65536u
static uint32_t fixed[OBJECTS];             /* by the number of an object: itself if it is sorted into rooms, else 0 */
static uint32_t first[ROOMS + 1];           /* where a room's begin in: */
static uint16_t in_rooms[PLACES];           /* numbers of objects, for each room from the highest on */
static struct { uint32_t scene, yes; } wanted[OBJECTS];
static uint32_t scenes, sorted_at, loads, of_level, of_rooms;
static int passed_over;                     /* in this scene the fixed ones are not on the lists yet */

static int is_fixed(uint32_t actor)
{
    const uint32_t rooms = MEM32(actor + 0xB0);
    return (MEM32(actor + 0x28) & 1) && !(MEM32(actor + 0x1DC) & 4) && !MEM8(actor + 0x1C9) && !MEM32(actor + 0x9C) && rooms && rooms <= 4096;
}
/* 0 if they do not fit, and none is passed over then. */
static int sort(uint32_t level, uint32_t rooms)
{
    const uint32_t objects = MEM32(level + 0x2C), count = MEM32(level + 0x30);
    uint32_t all = 0;
    loads = host_level_loads; of_level = level; of_rooms = rooms; sorted_at = scenes;
    memset(fixed, 0, sizeof fixed);
    memset(first, 0, sizeof first);
    if (count > OBJECTS || rooms >= ROOMS) return 0;
    for (uint32_t i = 2; i < count; ++i) {
        const uint32_t actor = MEM32(objects + 4 * i);
        if (!actor || !is_fixed(actor)) continue;
        const uint32_t in = MEM32(actor + 0xB0), list = MEM32(actor + 0xAC);
        uint32_t k = 0;
        while (k < in && MEM32(list + 4 * k) < rooms) ++k;
        if (k < in || all + in > PLACES) continue;
        all += in;
        fixed[i] = actor;
        for (k = 0; k < in; ++k) ++first[MEM32(list + 4 * k)];
    }
    for (uint32_t r = 0, sum = 0; r <= rooms; ++r) { sum += first[r]; first[r] = sum; }       /* the ends, which the next loop counts back */
    for (uint32_t i = 2; i < count; ++i) if (fixed[i]) {
        const uint32_t in = MEM32(fixed[i] + 0xB0), list = MEM32(fixed[i] + 0xAC);
        for (uint32_t k = 0; k < in; ++k) in_rooms[--first[MEM32(list + 4 * k)]] = (uint16_t)i;
    }
    return 1;
}
/* Anew after a level load, soon after it once more, and now and then. */
static int is_sorted(uint32_t level, uint32_t rooms)
{
    static int fits;
    static uint32_t times;
    if (loads != host_level_loads || of_level != level || of_rooms != rooms) times = 0;
    else if (scenes - sorted_at < (times < 3 ? 50u : 1500u)) return fits;
    ++times;
    return fits = sort(level, rooms);
}
/* What the original asks before it hangs an object up, once in a scene */
static int is_wanted(uint32_t scene, uint32_t index)
{
    if (wanted[index].scene == scenes) return (int)wanted[index].yes;
    const uint32_t actor = fixed[index];
    int answer = decide(actor, 0);
    if (answer == ASK) { g_ecx = scene; answer = guest_call(MEM32(MEM32(scene) + 0x24), 1, &actor, 1) ? TO_NODES : SKIP; }
    wanted[index].scene = scenes;
    wanted[index].yes = answer != SKIP;
    if (answer == SKIP) return 0;
    const uint32_t drawn = MEM32(actor + 0xD4);
    if (drawn) MEM32(drawn + 0x78) = 0;
    return 1;
}
static uint32_t item_new(void)
{
    const uint32_t at = (MEM32(MEMORY) + 7) & ~7u;
    if (at + 8 <= MEM32(MEMORY + 4)) { MEM32(MEMORY) = at + 8; return at; }
    g_ecx = MEMORY;
    return guest_call(MEM32(0x9886B388u), 2, (uint32_t[]){8, 8}, 1);     /* FMemStack::PushBytes, which gets more memory */
}
/* The room's fixed objects go between the others on its list, the highest number first. */
static void put_fixed(uint32_t scene, uint32_t lists, uint32_t room)
{
    uint32_t before = lists + 4 * room;
    for (uint32_t i = first[room]; i < first[room + 1]; ++i) {
        const uint32_t index = in_rooms[i];
        if (i + 6 < first[room + 1] && fixed[in_rooms[i + 6]] && wanted[in_rooms[i + 6]].scene != scenes) {
            const uint32_t next = fixed[in_rooms[i + 6]];
            __builtin_prefetch(GPTR(next + 0x28)); __builtin_prefetch(GPTR(next + 0x9C)); __builtin_prefetch(GPTR(next + 0xB0)); __builtin_prefetch(GPTR(next + 0xD4));
            __builtin_prefetch(GPTR(next + 0x1A4)); __builtin_prefetch(GPTR(next + 0x1DC));
        }
        if (!fixed[index] || !is_wanted(scene, index)) continue;
        while (MEM32(before) && MEM32(MEM32(before)) > index) before = MEM32(before) + 4;
        const uint32_t item = item_new();
        MEM32(item) = index;
        MEM32(item + 4) = MEM32(before);
        MEM32(before) = item;
        before = item + 4;
    }
}
void scene_fixed_room(uint32_t scene, uint32_t lists, uint32_t room);
void scene_fixed_room(uint32_t scene, uint32_t lists, uint32_t room)
{
    static uint32_t done[ROOMS];
    if (!passed_over || room >= of_rooms || done[room] == scenes) return;
    done[room] = scenes;
    put_fixed(scene, lists, room);
}
void scene_fixed_all(uint32_t scene, uint32_t lists);
void scene_fixed_all(uint32_t scene, uint32_t lists)
{
    if (!passed_over) return;
    for (uint32_t r = 0; r < of_rooms; ++r) scene_fixed_room(scene, lists, r);
    passed_over = 0;
}
#ifdef SCENE_OBJECTS_CHECK
/* The original has filled all lists. The fixed objects are taken off each one and put back. */
void scene_fixed_check(uint32_t scene, uint32_t level, uint32_t lists, uint32_t rooms);
void scene_fixed_check(uint32_t scene, uint32_t level, uint32_t lists, uint32_t rooms)
{
    static uint32_t runs, wrong, put, seen[OBJECTS];
    if (!is_sorted(level, rooms) || !now.zone) return;
    const uint32_t top = MEM32(MEMORY);
    for (uint32_t r = 0; r < rooms; ++r) {
        const uint32_t head = MEM32(lists + 4 * r);
        uint32_t count = 0, at = lists + 4 * r;
        for (uint32_t i = head; i && count < OBJECTS; i = MEM32(i + 4)) seen[count++] = MEM32(i);
        /* a list of its own with the others only */
        for (uint32_t i = 0; i < count; ++i) if (!fixed[seen[i]]) { const uint32_t item = item_new(); MEM32(item) = seen[i]; MEM32(item + 4) = 0; MEM32(at) = item; at = item + 4; }
        MEM32(at) = 0;
        put_fixed(scene, lists, r);
        uint32_t k = 0, i = MEM32(lists + 4 * r);
        for (; i && k < count && MEM32(i) == seen[k]; i = MEM32(i + 4)) { ++k; put += fixed[MEM32(i)] != 0; }
        if ((i || k != count) && ++wrong < 10) host_log("CHECK fixed objects: room %u differs at %u of %u: %u, not %u\n", (unsigned)r, (unsigned)k, (unsigned)count, (unsigned)(i ? MEM32(i) : 0), (unsigned)(k < count ? seen[k] : 0));
        MEM32(lists + 4 * r) = head;
        if (MEM32(MEMORY) - top < 65536) MEM32(MEMORY) = top;
    }
    if (++runs % 100 == 0) host_log("CHECK fixed objects: %u scenes, %u put on lists, %u rooms wrong\n", (unsigned)runs, (unsigned)put, (unsigned)wrong);
}
#endif

/* ---------------------------------------------------- the answers, by all processors */
#define SHARE 64u
#define SHARES (OBJECTS / SHARE)
static uint8_t answers[OBJECTS] __attribute__((aligned(64)));
static struct { uint32_t objects, count; int with_lights; } asked;
/* The number of the round, and below it the first share that nobody has taken. So one who comes late can take nothing of another round. */
static uint32_t next_share __attribute__((aligned(64)));
static uint32_t shares_done[SHARES];        /* the round in which it was done */
static uint32_t rounds;

static void ask_share(uint32_t share)
{
    const uint32_t *const objects = (const uint32_t *)GPTR(asked.objects), count = asked.count;
    uint32_t end = (share + 1) * SHARE;
    if (end > count) end = count;
    for (uint32_t index = share * SHARE; index < end; ++index) {
        if (index + 6 < end) {
            const uint32_t next = objects[index + 6];
            if (next && !(passed_over && fixed[index + 6])) { FETCH(next + 0x28); FETCH(next + 0x1DC); }
        }
        if (index + 3 < end) {
            const uint32_t next = objects[index + 3];
            if (next && !(passed_over && fixed[index + 3]) && !(MEM32(next + 0x28) & 2)) { FETCH(next + 0x9C); FETCH(next + 0xB0); FETCH(next + 0xD4); FETCH(next + 0x1A4); }
        }
        const uint32_t actor = objects[index];
        int answer = SKIP;
        if (passed_over && fixed[index]) {
            if (fixed[index] == actor) { answers[index] = SKIP; continue; }
            fixed[index] = 0;               /* it is gone, and another one may have its number */
        }
        if (actor && index >= 2) {
            answer = decide(actor, asked.with_lights);
            if (answer == TO_NODES || answer == TO_DYNAMIC) {
                const uint32_t drawn = MEM32(actor + 0xD4);
                if (drawn) FETCH(drawn + 0x78);
                if (answer == TO_NODES) FETCH(MEM32(actor + 0xAC));
            }
        }
        answers[index] = (uint8_t)answer;
    }
}
/* Takes a share of this round and does it. 0: none is left. */
static int take_share(uint32_t round)
{
    uint32_t next = __atomic_load_n(&next_share, __ATOMIC_ACQUIRE);
    do {
        if (next >> 12 != round || (next & 0xFFFu) * SHARE >= asked.count) return 0;
    } while (!__atomic_compare_exchange_n(&next_share, &next, next + 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    ask_share(next & 0xFFFu);
    __atomic_store_n(&shares_done[next & 0xFFFu], round, __ATOMIC_RELEASE);
    return 1;
}
static void help(void)
{
    const uint32_t round = __atomic_load_n(&next_share, __ATOMIC_ACQUIRE) >> 12;
    while (round && take_share(round));     /* 0: between two rounds */
}
/* 0: too many objects */
static int ask_all(uint32_t ebp)
{
    const uint32_t level = LEVEL, count = MEM32(level + 0x30);
    if (count > OBJECTS) return 0;
    rounds = rounds % 0xFFFFFu + 1;
    __atomic_store_n(&next_share, 0, __ATOMIC_RELEASE);     /* no round, while the question changes */
    asked.objects = MEM32(level + 0x2C); asked.count = count; asked.with_lights = WITH_LIGHTS != 0;
    __atomic_store_n(&next_share, rounds << 12, __ATOMIC_RELEASE);
    if (!scene_objects_alone) helpers_call(help);
    return 1;
}

/* Does objects from index on, and returns the first one that it did not do. */
static uint32_t hang(uint32_t ebp, uint32_t index)
{
    const uint32_t count = asked.count, nodes = NODES, end = MEM32(MEMORY + 4);
    const uint32_t *const objects = (const uint32_t *)GPTR(asked.objects);
    uint32_t *const sprites = (uint32_t *)GPTR(SPRITES);
    uint32_t dynamic = DYNAMIC, top = MEM32(MEMORY);
    for (uint32_t share = ~0u; index < count; ++index) {
        if (index / SHARE != share) {
            share = index / SHARE;
            while (__atomic_load_n(&shares_done[share], __ATOMIC_ACQUIRE) != rounds) take_share(rounds);
        }
        const int answer = answers[index];
        if (answer == ASK) break;
        if (answer != SKIP) {
            const uint32_t actor = objects[index], in = answer == TO_NODES ? MEM32(actor + 0xB0) : 1, item = (top + 7) & ~7u;
            if (in > 4096 || item + 8 * in > end) break;
            top = item + 8 * in;
            if (answer == TO_NODES) {
                const uint32_t *const parts = (const uint32_t *)GPTR(MEM32(actor + 0xAC));
                for (uint32_t i = 0; i < in; ++i) {
                    const uint32_t list = nodes + 4 * parts[i];
                    MEM32(item + 8 * i) = index;
                    MEM32(item + 8 * i + 4) = MEM32(list);
                    MEM32(list) = item + 8 * i;
                }
            } else {
                MEM32(item) = index;
                MEM32(item + 4) = dynamic;
                dynamic = item;
            }
            const uint32_t drawn = MEM32(actor + 0xD4);
            if (drawn) MEM32(drawn + 0x78) = 0;
        }
        sprites[index] = 0;
    }
    DYNAMIC = dynamic;
    MEM32(MEMORY) = top;
    return index;
}

#ifdef SCENE_OBJECTS_CHECK
/* Does the objects, keeps what came out, takes it all back, and compares when the translated code has done the same ones. */
enum { ROOM = 1 << 20 };
static struct { uint32_t from, to, top, new_top, dynamic, lights, parts; } done;
static uint8_t memory_before[ROOM], memory_after[ROOM], heads_before[ROOM], heads_after[ROOM];
static uint32_t checked, wrong, runs;

static void predict(uint32_t ebp, uint32_t index)
{
    done.from = done.to = index;
    done.top = MEM32(MEMORY);
    done.parts = 4 * MEM32(V(0xF8C) + 0xC4);
    const uint32_t dynamic = DYNAMIC, left = MEM32(MEMORY + 4) - done.top, size = left < ROOM ? left : ROOM;
    if (done.parts > ROOM) { host_log("CHECK scene objects: too many parts\n"); return; }
    memcpy(memory_before, GPTR(done.top), size);
    memcpy(heads_before, GPTR(NODES), done.parts);
    done.lights = LIGHTS;
    done.to = hang(ebp, index);
    done.new_top = MEM32(MEMORY);
    done.dynamic = DYNAMIC;
    if (done.new_top - done.top > size) { host_log("CHECK scene objects: too much memory\n"); exit(1); }
    memcpy(memory_after, GPTR(done.top), done.new_top - done.top);
    memcpy(heads_after, GPTR(NODES), done.parts);
    memcpy(GPTR(done.top), memory_before, size);
    memcpy(GPTR(NODES), heads_before, done.parts);
    MEM32(MEMORY) = done.top;
    DYNAMIC = dynamic;
}

static void compare(uint32_t ebp)
{
    const uint32_t room = done.new_top - done.top;
    const int same = MEM32(MEMORY) == done.new_top && DYNAMIC == done.dynamic && LIGHTS == done.lights && !memcmp(GPTR(done.top), memory_after, room) &&
                     !memcmp(GPTR(NODES), heads_after, done.parts);
    checked += done.to - done.from;
    if (!same && ++wrong < 10) host_log("CHECK scene objects %u to %u: other lists\n", (unsigned)done.from, (unsigned)done.to);
    if (++runs % 2000 == 0) host_log("CHECK scene objects: %u in %u runs, %u runs wrong\n", (unsigned)checked, (unsigned)runs, (unsigned)wrong);
}
#endif

void scene_objects(void)
{
    static int usable;
    const uint32_t ebp = g_ebp;
    uint32_t index = g_ecx;
    if (index == 2) {
        ++scenes;
        usable = look(SCENE);
        passed_over = 0;
#ifndef SCENE_OBJECTS_CHECK
        if (usable && now.zone && !scene_objects_as_before) passed_over = is_sorted(LEVEL, MEM32(V(0xF8C) + 0xC4));
#endif
    }
    if (index == 2 && usable) usable = ask_all(ebp);
#ifdef SCENE_OBJECTS_CHECK
    if (index != 2 && done.to > done.from && index == done.to) compare(ebp);
    if (usable && (index == 2 || index > done.to || done.to == done.from || index == done.to)) predict(ebp, index);
#else
    if (usable) index = hang(ebp, index);
#endif
    g_ecx = index;
    g_eax = WITH_LIGHTS;
}
