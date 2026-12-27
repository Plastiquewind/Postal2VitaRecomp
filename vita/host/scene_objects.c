/* The first step of drawing a scene: FLevelSceneNode::Render goes over every object of the level, some 4,200 in a town, asks
 * whether it is wanted (FilterActor, 9845BD30) and hangs it on the lists of the parts of the level that it is in. On the Vita
 * this took about 12 ms a frame, most of it spent waiting for memory, since each object needs six lines of the cache.
 *
 * tools/tune.py puts a call to scene_objects() at the head of that loop (9847767A). It does the same for one object after
 * the other, with the memory of the next ones fetched ahead, and returns at the first object that needs anything rare: the
 * translated code does that one and comes back. All is decided before anything is written.
 * With SCENE_OBJECTS_CHECK the translated code does everything again, and the lists are compared byte by byte. */
#include "shim.h"
#include "objects.h"

void scene_objects(void);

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
            if (limit != 0) {
                const float x = MEMF(actor + 0xE0) - now.x, y = MEMF(actor + 0xE4) - now.y, z = MEMF(actor + 0xE8) - now.z;
                const float distance = x * x + y * y + z * z, square = limit * limit;
                const int farther = distance > square * 1.0001f, nearer = distance < square * 0.9999f;
                if (farther == nearer) return ASK;          /* too close to call, or not a number */
                wanted = limit > 0 ? nearer : farther;
            }
            for (uint32_t i = 0; wanted && i < now.tag_count; ++i) wanted = MEM32(now.tags + 4 * i) != MEM32(actor + 0x48);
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

/* Does objects from index on, and returns the first one that it did not do. */
static uint32_t hang(uint32_t ebp, uint32_t index)
{
    const uint32_t level = LEVEL, count = MEM32(level + 0x30), nodes = NODES, end = MEM32(MEMORY + 4);
    const uint32_t *const objects = (const uint32_t *)GPTR(MEM32(level + 0x2C));
    uint32_t *const sprites = (uint32_t *)GPTR(SPRITES);
    const int with_lights = WITH_LIGHTS != 0;
    uint32_t dynamic = DYNAMIC, top = MEM32(MEMORY);
    for (; index < count; ++index) {
        if (index + 9 < count) {
            uint32_t next = objects[index + 9];
            if (next) { FETCH(next + 0x28); FETCH(next + 0x1DC); }
            next = objects[index + 5];
            if (next && !(MEM32(next + 0x28) & 2)) { FETCH(next + 0x9C); FETCH(next + 0xB0); FETCH(next + 0xD4); FETCH(next + 0x1A4); }
        }
        const uint32_t actor = objects[index];
        if (actor) {
            const int answer = decide(actor, with_lights);
            if (answer == ASK) break;
            if (answer != SKIP) {
                const uint32_t in = answer == TO_NODES ? MEM32(actor + 0xB0) : 1, item = (top + 7) & ~7u;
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
    if (index == 2) usable = look(SCENE);
#ifdef SCENE_OBJECTS_CHECK
    if (index != 2 && done.to > done.from && index == done.to) compare(ebp);
    if (usable && (index == 2 || index > done.to || done.to == done.from || index == done.to)) predict(ebp, index);
#else
    if (usable) index = hang(ebp, index);
#endif
    g_ecx = index;
    g_eax = WITH_LIGHTS;
}
