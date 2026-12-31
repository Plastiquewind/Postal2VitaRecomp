/* The second step of drawing a scene: which parts of the level and which objects are in view. FLevelSceneNode::Render
 * (984774B0) walks through the tree of the level from 98477CE0 on, looks at each part's box and at each wall (98475C80), and in
 * each room at each object that is in it (984754F0). In a busy street that is 380 rooms, 820 walls and 2,100 looks at objects,
 * with 5,700 tests against a volume: 11 to 13 ms a frame on the Vita.
 *
 * tools/tune.py puts a call to scene_walk() at the head of the walk and one to scene_room() at the head of the loop over a
 * room's objects. An object is in several rooms, and the original looks at it anew in each one until it is seen. Here it is
 * remembered that an object is out of the view through a zone, for as long as no portal adds to the views into that zone.
 * The numbers are computed with the same operations in the same order as in the original, four planes at a time. What is rare
 * (mirrors, portals, sky, terrain, see-through objects, lights) is left to the translated code, one object or wall at a time;
 * that is decided before anything is written.
 *
 * With SCENE_WALK_CHECK the translated code does everything again, and what came out is compared. */
#include "shim.h"
#include "objects.h"
#include <arm_neon.h>
#ifdef P2_SCENE_CHECK_BUILD
#define SCENE_WALK_CHECK
#endif

void scene_walk(void);
void scene_room(void);
void scene_fixed_room(uint32_t scene, uint32_t lists, uint32_t room);      /* scene_objects.c: what never moves comes onto a room's list now */
void scene_fixed_all(uint32_t scene, uint32_t lists);
uint32_t drawn_object_ball(uint32_t object);                              /* drawn_objects.c */
int specks_as_before;                       /* the trial in phases.c */
void scene_fixed_check(uint32_t scene, uint32_t level, uint32_t lists, uint32_t rooms);
int scene_walk_original;                    /* leaves all to the translated code (phases.c, to compare) */

/* Functions and data of the engine */
#define ROOM 0x984754F0u                    /* (walk, room) */
#define WALL 0x98475C80u                    /* (walk, node, its objects): the node and all in the same plane */
#define DRAWN_OBJECT 0x982263C0u            /* FDynamicActor(object) */
#define ADD_WALL 0x98228B4Du                /* section.(node, its objects) */
#define VOLUMES 0x98590390u                 /* methods of the volumes into a zone; the ones known here: */
#define IS_EDITOR 0x9886B2F4u               /* Engine's import: GIsEditor */
#define MEMORY 0x9883F5E0u                  /* the frame's memory (FMemStack): top, end */
#define PUSH_BYTES 0x9886B388u              /* Engine's import */
/* FSceneNode */
#define VIEWPORT 4u
#define EYE 0x190u
#define ZONE 0x1C4u                         /* the one that the eye is in, or 0 */
#define NOT_ZONE 0x1C8u                     /* the one that is not shown */
/* The walk's variables, a structure on the original's stack (EBP - F6C) */
#define SCENE MEM32(walk)
#define LEVEL MEM32(walk + 8)
#define MODEL MEM32(walk + 0xC)
#define DRAWN MEM32(walk + 0x10)            /* what is drawn of each object */
#define IN_ROOM MEM32(walk + 0x14)          /* a list for each room */
#define VIEWS(zone) (walk + 0x20 + 12 * (zone)) /* methods, list of volumes that show, list of volumes that hide */
#define OPEN_ZONES (walk + 0xC20)           /* a list, then a bit for each */
#define ZONE_BITS (walk + 0xC24)
#define ROOM_LIGHTS MEM32(walk + 0xC4C)
#define AT_NODE MEM32(walk + 0xC50)         /* a list for each node: objects that are in no room */
#define SEEN (walk + 0xC54)
#define SEEN_THROUGH (walk + 0xC58)
#define SECTIONS MEM32(walk + 0xC5C)
/* UModel, and FBspNode: plane, zones behind and in front at 10, then */
#define NODES MEM32(model + 0x58)
#define NODE_SIZE 0x90u
#define BACK 0x38u                          /* the front one follows */
#define SAME_PLANE 0x40u
#define BALL 0x44u
#define SURFACE 0x34u
#define BOX 0x68u
#define ZONES 0x6Cu                         /* a byte for each side */
#define CORNERS 0x6Eu
#define FLAGS 0x6Fu
#define ROOMS 0x70u
#define SECTION 0x78u

static inline float32x4_t distance(float32x4x4_t plane, float32x4_t x, float32x4_t y, float32x4_t z)
{
    return vsubq_f32(vaddq_f32(vaddq_f32(vmulq_f32(y, plane.val[1]), vmulq_f32(x, plane.val[0])), vmulq_f32(z, plane.val[2])), plane.val[3]);
}

/* Bit 0: wholly outside of a plane. Bit 1: on a plane or outside. For one test only one of them matters. */
static inline uint32_t bits(uint32x4_t beyond, uint32x4_t on)
{
    const uint32x4_t both = vorrq_u32(vandq_u32(beyond, vdupq_n_u32(1)), vandq_u32(on, vdupq_n_u32(2)));
    uint32x2_t half = vorr_u32(vget_low_u32(both), vget_high_u32(both));
    half = vorr_u32(half, vrev64_u32(half));
    return vget_lane_u32(half, 0);
}
static const uint32_t first_ones[4][4] = {{~0u, ~0u, ~0u, ~0u}, {~0u, 0, 0, 0}, {~0u, ~0u, 0, 0}, {~0u, ~0u, ~0u, 0}};

/* FConvexVolume: room for 32 planes, then their number. */
static uint32_t box_outside(uint32_t volume, const float middle[3], const float half[3])
{
    const float *plane = (const float *)GPTR(volume);
    int32_t left = (int32_t)MEM32(volume + 0x200);
    const float32x4_t x = vdupq_n_f32(middle[0]), y = vdupq_n_f32(middle[1]), z = vdupq_n_f32(middle[2]);
    const float32x4_t dx = vdupq_n_f32(half[0]), dy = vdupq_n_f32(half[1]), dz = vdupq_n_f32(half[2]);
    uint32x4_t beyond = vdupq_n_u32(0), on = beyond;
    for (; left > 0; left -= 4, plane += 16) {
        const float32x4x4_t p = vld4q_f32(plane);
        const float32x4_t d = distance(p, x, y, z);
        const float32x4_t reach = vaddq_f32(vaddq_f32(vabsq_f32(vmulq_f32(p.val[1], dy)), vabsq_f32(vmulq_f32(dx, p.val[0]))), vabsq_f32(vmulq_f32(p.val[2], dz)));
        uint32x4_t b = vcgtq_f32(d, reach), o = vcgtq_f32(d, vnegq_f32(reach));
        if (left < 4) { const uint32x4_t valid = vld1q_u32(first_ones[left]); b = vandq_u32(b, valid); o = vandq_u32(o, valid); }
        beyond = vorrq_u32(beyond, vandq_u32(b, o)); on = vorrq_u32(on, o);
    }
    return bits(beyond, on);
}

static uint32_t ball_outside(uint32_t volume, const float ball[4])
{
    const float *plane = (const float *)GPTR(volume);
    int32_t left = (int32_t)MEM32(volume + 0x200);
    const float32x4_t x = vdupq_n_f32(ball[0]), y = vdupq_n_f32(ball[1]), z = vdupq_n_f32(ball[2]), reach = vdupq_n_f32(ball[3]);
    uint32x4_t beyond = vdupq_n_u32(0), on = beyond;
    for (; left > 0; left -= 4, plane += 16) {
        const float32x4_t d = distance(vld4q_f32(plane), x, y, z);
        uint32x4_t b = vcgtq_f32(d, reach), o = vcgtq_f32(d, vnegq_f32(reach));
        if (left < 4) { const uint32x4_t valid = vld1q_u32(first_ones[left]); b = vandq_u32(b, valid); o = vandq_u32(o, valid); }
        beyond = vorrq_u32(beyond, vandq_u32(b, o)); on = vorrq_u32(on, o);
    }
    return bits(beyond, on);
}

/* 98479210 and 98479330: in one of the volumes that show, and not wholly inside of one that hides */
static int sees_box(uint32_t views, uint32_t box)
{
    const float *const b = (const float *)GPTR(box);
    const float middle[3] = {(b[3] + b[0]) * 0.5f, (b[4] + b[1]) * 0.5f, (b[5] + b[2]) * 0.5f};
    const float half[3] = {b[3] - middle[0], b[4] - middle[1], b[5] - middle[2]};
    uint32_t v = MEM32(views + 4);
    while (v && (box_outside(MEM32(v), middle, half) & 1)) v = MEM32(v + 4);
    if (!v) return 0;
    for (v = MEM32(views + 8); v; v = MEM32(v + 4)) if (!(box_outside(MEM32(v), middle, half) & 2)) return 0;
    return 1;
}
static int sees_ball(uint32_t views, uint32_t ball)
{
    const float *const b = (const float *)GPTR(ball);
    uint32_t v = MEM32(views + 4);
    while (v && (ball_outside(MEM32(v), b) & 1)) v = MEM32(v + 4);
    if (!v) return 0;
    for (v = MEM32(views + 8); v; v = MEM32(v + 4)) if (!(ball_outside(MEM32(v), b) & 2)) return 0;
    return 1;
}

/* The methods of the volumes into a zone: a box or a ball (as values on the stack), in view or not. The translated code still asks for the ground's parts, projectors
 * and lights. */
void sub_98479210(void);
void sub_98479330(void);
#ifdef SCENE_WALK_CHECK
#define METHOD(name, original, size) static void name##_method(void) \
{ \
    static uint32_t asked, wrong; \
    const int mine = name(g_ecx, g_esp + 4); \
    original(); \
    if (++asked, mine != !!g_eax) ++wrong; \
    if (asked % 20000 == 0) host_log("CHECK method " #name ": %u asked, %u wrong\n", (unsigned)asked, (unsigned)wrong); \
}
#else
#define METHOD(name, original, size) static void name##_method(void) { g_eax = (uint32_t)name(g_ecx, g_esp + 4); g_esp += 4 + size; }
#endif
METHOD(sees_ball, sub_98479330, 16)         /* the first */
METHOD(sees_box, sub_98479210, 28)
void scene_walk_install(void);
void scene_walk_install(void)
{
    host_replace(0x9822394Au, sees_ball_method);
    host_replace(0x9822B12Cu, sees_box_method);
}

/* ----------------------------------------------------------- which parts of the ground are in view */
/* At 984DFD02: the ground's drawing begins to ask for each of its parts (EDI, EBX is the ground) whether its box is in view. Here 16 in a row are asked for
 * together first, by a box around them all: it is out of view through the same plane as each of them. */
#define GROUP 16u
#define GROUPS 1024u
#define PARTS(ground) MEM32((ground) + 0x119C)
#define PART_COUNT(ground) MEM32((ground) + 0x11A0)
static struct { uint32_t ground, list, count, loads; float box[GROUPS][6]; } groups;
static uint32_t parts_in_view(uint32_t views, uint32_t ground, uint32_t *to, uint32_t *pieces)
{
    const uint32_t list = PARTS(ground), count = PART_COUNT(ground);
    if (groups.ground != ground || groups.list != list || groups.count != count || groups.loads != host_level_loads) {
        groups.ground = ground; groups.list = list; groups.count = count; groups.loads = host_level_loads;
        for (uint32_t i = 0; i < count; ++i) {
            const float *const b = (const float *)GPTR(MEM32(list + 4 * i) + 0x44);
            float *const all = groups.box[i / GROUP];
            for (int k = 0; k < 3; ++k) {
                if (!(i % GROUP) || b[k] < all[k]) all[k] = b[k];
                if (!(i % GROUP) || b[k + 3] > all[k + 3]) all[k + 3] = b[k + 3];
            }
        }
    }
    uint32_t seen = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (!(i % GROUP) && !sees_box(views, ADDRESS(groups.box[i / GROUP]))) { i += GROUP - 1; continue; }
        const uint32_t part = MEM32(list + 4 * i);
        if (!sees_box(views, part + 0x44)) continue;
        to[seen++] = part;
        *pieces += MEM32(part + 0x2C);
    }
    return seen;
}
void ground_parts(void);
void ground_parts(void)
{
    const uint32_t ebp = g_ebp, ground = g_ebx, views = MEM32(ebp + 0x10), count = PART_COUNT(ground);
#ifdef SCENE_WALK_CHECK
    static uint32_t mine[GROUPS * GROUP], seen, pieces, runs, wrong, all;
    if (count > GROUPS * GROUP || MEM32(views) != VOLUMES) return;
    if (!g_edi) { pieces = 0; seen = parts_in_view(views, ground, mine, &pieces); }
    if (g_edi == count) {
        if (MEM32(ebp - 0x2C) != seen || MEM32(ebp - 0x28) != pieces || memcmp(mine, GPTR(MEM32(ebp - 0x1C)), 4 * seen)) ++wrong;
        all += seen;
        if (++runs % 50 == 0) host_log("CHECK ground in view: %u times, %u of %u parts the last time, %u in all, %u wrong\n", (unsigned)runs, (unsigned)seen, (unsigned)count, (unsigned)all, (unsigned)wrong);
    }
#else
    if (g_edi || scene_walk_original || count > GROUPS * GROUP || MEM32(views) != VOLUMES || MEM32(MEM32(IS_EDITOR))) return;
    uint32_t pieces = 0;
    const uint32_t seen = parts_in_view(views, ground, (uint32_t *)GPTR(MEM32(ebp - 0x1C)), &pieces);
    MEM32(ebp - 0x2C) = seen;
    MEM32(ebp - 0x28) = pieces;
    MEM32(MEM32(0x9885A504u) + 4 * MEM32(0x9885A670u)) += seen;     /* the engine's count of them */
    g_eax = pieces;                         /* what follows the loop takes it from here */
    g_edi = count;
#endif
}

static inline uint32_t call(uint32_t function, uint32_t object, int count, const uint32_t *arguments, int pops)
{
    g_ecx = object;
    return guest_call(function, count, arguments, pops);
}

static inline uint32_t room_for(uint32_t bytes)
{
    const uint32_t at = (MEM32(MEMORY) + 7) & ~7u;
    if (at + bytes <= MEM32(MEMORY + 4)) { MEM32(MEMORY) = at + bytes; return at; }
    return call(MEM32(PUSH_BYTES), MEMORY, 2, (uint32_t[]){bytes, 8}, 2);
}
/* A new item at the head of a list whose address stands at `head`. */
static inline void put(uint32_t head, uint32_t what)
{
    const uint32_t item = room_for(8);
    MEM32(item) = what;
    MEM32(item + 4) = MEM32(head);
    MEM32(head) = item;
}

static inline float side(uint32_t node, uint32_t place)
{
    const float *const n = (const float *)GPTR(node), *const p = (const float *)GPTR(place);
    return ((p[1] * n[1] + p[0] * n[0]) + p[2] * n[2]) - n[3];
}

/* --------------------------------------------------------------- the objects of a room */
/* For each object, by its number in the level: the walk in which it was looked at last; seen, or out of the view through these lists of volumes. */
#define OBJECTS 16384u
static struct { uint32_t walk, show, hide; } settled[OBJECTS];
static uint32_t walks, this_walk;           /* the number of walks, and the one that is going on */
static int usable;
enum { ALL_SEEN = 1 };                      /* no list lies there */

#define FETCH(address) __builtin_prefetch(GPTR(address))

/* Loose things that are specks on the screen are left out while frames are late: a shop has 220 films on its shelves, each an
 * object of its own that costs 0.1 ms wherever it lies. The limit, in pixels across, goes up step by step while frames take
 * longer than 34 ms, and down while they take less than 22, so that it comes to rest between. Whatever hangs on something that
 * can move stays: heads, weapons, what people wear. */
#define MOST_PIXELS 20
uint32_t scene_smallest;
int scene_smallest_fixed = -1;              /* for tests: this limit and no other */
static int speck(uint32_t object, uint32_t ball, uint32_t eye)
{
    if ((MEM8(object + 0x28) & 1) || !MEM32(object + 0x150) || MEM32(object + 0x14C)) return 0;     /* does not move; static mesh, and no other one */
    const uint32_t base = MEM32(object + 0x9C);
    if (base && !(MEM8(base + 0x28) & 1)) return 0;
    const float x = MEMF(ball) - MEMF(eye), y = MEMF(ball + 4) - MEMF(eye + 4), z = MEMF(ball + 8) - MEMF(eye + 8);
    const float across = 960.0f * MEMF(ball + 12), limit = (float)scene_smallest;       /* at 90 degrees from left to right */
    return across * across < limit * limit * (x * x + y * y + z * z);
}
/* Whether an object that may move is such a speck, before the record of what is drawn of it is made, which takes 17 us (drawn_objects.c has its ball from
 * an earlier frame). The answers hold for four frames, or until the eye has moved by 40 cm: an object that is a speck then is not even looked at. */
static struct { uint32_t object, round; } specks[OBJECTS];
static struct { uint32_t number, frame, limit, loads; float eye[3]; } speck_round;
static uint32_t frame_number;
static void speck_begin(uint32_t eye)       /* for the walk of the main scene */
{
    const float *const e = (const float *)GPTR(eye);
    float d = 0;
    for (int k = 0; k < 3; ++k) d += (e[k] - speck_round.eye[k]) * (e[k] - speck_round.eye[k]);
    if (speck_round.number && frame_number - speck_round.frame < 4 && speck_round.limit == scene_smallest && speck_round.loads == host_level_loads && d < 32.0f * 32.0f) return;
    ++speck_round.number;
    speck_round.frame = frame_number; speck_round.limit = scene_smallest; speck_round.loads = host_level_loads;
    memcpy(speck_round.eye, e, sizeof speck_round.eye);
}
static int early_speck(uint32_t index, uint32_t object, uint32_t eye, int main_scene)
{
    const uint32_t ball = drawn_object_ball(object);
    if (!ball || (MEM8(object + 0x3F) == 0xB && MEM32(object + 0x188)) || !speck(object, ball, eye)) return 0;
    if (main_scene) { specks[index].object = object; specks[index].round = speck_round.number; }
    return 1;
}
void scene_choose_smallest(uint32_t us);
void scene_choose_smallest(uint32_t us)     /* after each frame, with its time */
{
    static uint32_t late, early;
    ++frame_number;
    if (scene_smallest_fixed >= 0) { scene_smallest = (uint32_t)scene_smallest_fixed; return; }
    if (us > 200000) return;                /* loading */
    late = us > 34000 ? late + 1 : 0;
    early = us < 22000 ? early + 1 : 0;
    if (late >= 4 && scene_smallest < MOST_PIXELS) { scene_smallest = scene_smallest ? scene_smallest + 1 : 6; late = 0; }
    if (early >= 30 && scene_smallest) { scene_smallest = scene_smallest > 6 ? scene_smallest - 1 : 0; early = 0; }
}

/* Goes through the list and returns the first item that the translated code must look at, or 0. */
static uint32_t look_at(uint32_t walk, uint32_t zone, uint32_t item)
{
    const uint32_t views = VIEWS(zone), show = MEM32(views + 4), hide = MEM32(views + 8), drawn = DRAWN, objects = MEM32(LEVEL + 0x2C), eye = SCENE + EYE;
    const int early = scene_smallest && !specks_as_before, main_scene = !MEM32(SCENE + 8);
    for (; item; item = MEM32(item + 4)) {
        const uint32_t index = MEM32(item);
        if (index >= OBJECTS) return item;
        if (settled[index].walk == this_walk && (settled[index].show == ALL_SEEN || (settled[index].show == show && settled[index].hide == hide))) continue;
        const uint32_t object = MEM32(objects + 4 * index);
        if (early && main_scene && specks[index].object == object && specks[index].round == speck_round.number && !MEM32(drawn + 4 * index)) {
            settled[index].walk = this_walk; settled[index].show = ALL_SEEN;
            continue;
        }
        /* a light; seen from one zone only (its name; 0 is none) */
        if ((MEM8(object + 0x1DC) & 4) || MEM32(object + 0x1A0)) return item;
        uint32_t d = MEM32(drawn + 4 * index);
        if (!d) {
            if (MEM8(object + 0x28) & 1) {                  /* does not move: what is drawn of it stays */
                d = MEM32(object + 0xD4);
                if (!d) return item;
            } else {
                if (early && early_speck(index, object, eye, main_scene)) { settled[index].walk = this_walk; settled[index].show = ALL_SEEN; continue; }
                d = room_for(0x80);
                call(DRAWN_OBJECT, d, 1, &object, 1);
            }
            MEM32(drawn + 4 * index) = d;
        }
        settled[index].walk = this_walk;
        settled[index].show = show;
        settled[index].hide = hide;
        if (!MEM32(d + 0x78)) {
            if (!sees_box(views, d + 0x48)) continue;
            if (MEM32(d + 0x7C) || (MEM8(object + 0x3F) == 0xB && MEM32(object + 0x188))) { settled[index].walk = 0; return item; }
            if (scene_smallest && speck(object, d + 0x64, SCENE + EYE)) { settled[index].show = ALL_SEEN; continue; }
            put(SEEN, d);
            MEM32(d + 0x78) = 1;
        }
        settled[index].show = ALL_SEEN;
    }
    return 0;
}

static void look_into(uint32_t walk, uint32_t room)
{
    const uint32_t scene = SCENE, model = MODEL, rooms = MEM32(model + 0xC0) + 20 * room;
    const uint32_t zone = MEM32(scene + ZONE) ? MEM32(rooms) : 0, head = IN_ROOM + 4 * room;
    if (zone == MEM32(scene + NOT_ZONE)) return;
    scene_fixed_room(scene, IN_ROOM, room);
    if (zone < 256 && MEM32(VIEWS(zone)) == VOLUMES) {
        const uint32_t first = MEM32(head), left = look_at(walk, zone, first);
        if (left) {                                         /* from there on the original, which also does the room's lights */
            MEM32(head) = left;
            guest_call(ROOM, 2, (uint32_t[]){walk, room}, 0);
            MEM32(head) = first;
            return;
        }
    } else {
        guest_call(ROOM, 2, (uint32_t[]){walk, room}, 0);
        return;
    }
    uint32_t light = MEM32(rooms + 4);
    if (light == 0xFFFFFFFFu) return;
    for (light = MEM32(model + 0xCC) + 4 * light; MEM32(light); light += 4) {
        const uint32_t shines = MEM32(MEM32(light) + 0xD0);
        if (shines) put(ROOM_LIGHTS + 4 * room, shines);
    }
}

/* At 984755DF: EAX is the item in the list of a room that comes next, EBX the walk. The translated code did one, or begins. */
void scene_room(void)
{
    if (!usable || !g_eax) return;
    const uint32_t zone = MEM32(g_ebp - 0x44), ebx = g_ebx;
    if (zone >= 256 || MEM32(ebx + 0x20 + 12 * zone) != VOLUMES || MEM32(g_eax) >= OBJECTS) return;
    g_eax = look_at(ebx, zone, g_eax);
}

/* -------------------------------------------------------------------------- the walls */
#define SPECIAL 0x2C000080u                 /* mirror, portal, sky and the like */
/* Whether a material is see-through, asked of the engine once in a walk: 800 walls share a few dozen. */
static int see_through(uint32_t material)
{
    static struct { uint32_t material, walk, yes; } asked[256];
    const uint32_t at = (material * 0x9E3779B1u) >> 24;
    if (asked[at].material != material || asked[at].walk != this_walk) {
        asked[at].yes = call(MEM32(MEM32(material) + 0x7C), material, 0, NULL, 0);
        asked[at].material = material; asked[at].walk = this_walk;
    }
    return asked[at].yes != 0;
}
static void look_at_walls(uint32_t walk, uint32_t index, uint32_t objects)
{
    const uint32_t scene = SCENE, model = MODEL, zone = MEM32(scene + ZONE);
    for (uint32_t node; index != 0xFFFFFFFFu; index = MEM32(node + SAME_PLANE)) {
        node = NODES + index * NODE_SIZE;
        FETCH(node + SURFACE); FETCH(node + SAME_PLANE); FETCH(NODES + MEM32(node + SAME_PLANE) * NODE_SIZE);
        const uint32_t surface = MEM32(model + 0x98) + (MEM32(node + SURFACE) << 6);
        const uint32_t front = side(node, scene + EYE) > 0.0f, flags = MEM32(surface + 4);
        if (!front && !(flags & 0x4000100) && zone) continue;
        const uint32_t behind = MEM8(node + ZONES + front), views = VIEWS(zone ? behind : 0);
        if (MEM32(views) != VOLUMES) break;
        if (!sees_ball(views, node + BALL)) continue;
        if ((flags & SPECIAL) || (flags & 1)) break;
        if (behind == MEM32(scene + NOT_ZONE)) continue;
        const uint32_t section = MEM32(node + SECTION);
        if (section == 0xFFFFFFFFu || !(MEM32(MEM32(MEM32(scene + VIEWPORT) + 0x30) + 0x3F8) & 0x1000000)) continue;
        const uint32_t material = MEM32(surface);
        if (material && see_through(material)) { put(SEEN_THROUGH, ~index); continue; }
        const uint32_t walls = MEM32(SECTIONS + 4 * section);
        if (!walls) break;                                  /* the first one of its kind */
        call(ADD_WALL, walls, 2, (uint32_t[]){index, objects}, 2);
    }
    if (index != 0xFFFFFFFFu) guest_call(WALL, 3, (uint32_t[]){walk, index, objects}, 0);
}

/* ------------------------------------------------------- the lights of one object that is drawn */
/* 98476FF0(walk, object's drawn part): goes over the lights in each room that the object is in, puts those that reach it on a list, the brightest first, and
 * draws it. Sprites, for which it asks whether the light has a free way, are left to the original. */
void __real_sub_98476FF0(void);
void __wrap_sub_98476FF0(void);
#define SPRITE 2u
#define SUN 0x14u                           /* a light without a place */
#define BRIGHTNESS 0x38u
static uint32_t lights_of(uint32_t walk, uint32_t drawn)
{
    const uint32_t object = MEM32(drawn), more = MEM32(object + 0x1DC), count = MEM32(object + 0xB0), rooms = MEM32(object + 0xAC);
    const int lit_before = MEM8(object + 0x3F) == 8 && (MEM8(object + 0x28) & 1) && !(more & 8);         /* a mesh that never moves: its light is in its vertices */
    const float *const ball = (const float *)GPTR(drawn + 0x64);
    uint32_t list = 0;
    for (uint32_t r = 0; r < count; ++r)
        for (uint32_t i = MEM32(ROOM_LIGHTS + 4 * MEM32(rooms + 4 * r)); i; i = MEM32(i + 4)) {
            const uint32_t light = MEM32(i), actor = MEM32(light);
            if (lit_before && !MEM32(light + 0x30) && !MEM32(light + 0x34)) continue;
            if ((MEM32(actor + 0x1DC) ^ more) & 1) continue;
            const float *const from = (const float *)GPTR(light + 0x14);
            const float x = from[0] - ball[0], y = from[1] - ball[1], z = from[2] - ball[2], distance = (x * x + y * y) + z * z;
            const int sun = MEM8(actor + 0x1CA) == SUN;
            if (!sun) { const float reach = MEMF(light + 0x2C) + ball[3]; if (distance > reach * reach) continue; }
            uint32_t k = list;
            while (k && MEM32(k) != light) k = MEM32(k + 4);
            if (k) continue;
            if (sun) MEM32(light + BRIGHTNESS) = 0x7FFFFFFF;
            else {
                const float reach = MEMF(light + 0x2C), left = (1.0f - distance / (reach * reach)) * MEMF(actor + 0x1CC) * 1024.0f;
                uint32_t word;
                memcpy(&word, &left, 4);
                MEM32(light + BRIGHTNESS) = guest_call(0x9803A2B0u, 1, &word, 0);     /* appRound */
            }
            const int32_t bright = (int32_t)MEM32(light + BRIGHTNESS);
            uint32_t before = ADDRESS(&list);
            while (MEM32(before) && (int32_t)MEM32(MEM32(MEM32(before)) + BRIGHTNESS) > bright) before = MEM32(before) + 4;
            put(before, light);
        }
    return list;
}
#ifdef SCENE_WALK_CHECK
static uint32_t my_lights[256], my_count, expecting;
void __real_sub_9845EE60(void);
void __wrap_sub_9845EE60(void);
void __wrap_sub_9845EE60(void)
{
    static uint32_t runs, lights, wrong;
    if (expecting == g_ecx) {
        uint32_t k = 0, i = ARG(1);
        for (; i && k < my_count && my_lights[k] == MEM32(i); i = MEM32(i + 4)) ++k;
        wrong += i || k != my_count;
        lights += my_count;
        if (++runs % 2000 == 0) host_log("CHECK lights of objects: %u objects, %u lights, %u wrong\n", (unsigned)runs, (unsigned)lights, (unsigned)wrong);
    }
    expecting = 0;
    __real_sub_9845EE60();
}
#endif
void __wrap_sub_98476FF0(void)
{
    const uint32_t walk = ARG(0), drawn = ARG(1), object = MEM32(drawn);
    if (scene_walk_original || MEM8(object + 0x3F) == SPRITE || MEM32(MEM32(IS_EDITOR))) { __real_sub_98476FF0(); return; }
    uint32_t lit = object;
    const uint32_t scene = SCENE, to = MEM32(walk + 4);      /* the renderer */
#ifndef SCENE_WALK_CHECK
    call(MEM32(MEM32(to)), to, 0, NULL, 1);
#endif
    if ((MEM8(object + 0x19C) & 8) && MEM32(object + 0x9C)) lit = call(0x9822884Bu, MEM32(object + 0x9C), 0, NULL, 1);
    const uint32_t list = MEM8(lit + 0x19C) & 1 ? 0 : lights_of(walk, drawn);
#ifdef SCENE_WALK_CHECK
    my_count = 0;
    for (uint32_t i = list; i && my_count < 256; i = MEM32(i + 4)) my_lights[my_count++] = MEM32(i);
    expecting = drawn;
    g_ecx = drawn;
    __real_sub_98476FF0();
#else
    call(MEM32(MEM32(to) + 0x1C), to, 1, (uint32_t[]){0.0f > MEMF(scene + 0x1B4) * MEMF(drawn + 0x44)}, 1);
    call(0x9822113Bu, drawn, 3, (uint32_t[]){scene, list, to}, 1);
    call(MEM32(MEM32(to) + 4), to, 0, NULL, 1);
    g_esp += 4;
#endif
}

/* --------------------------------------------------------------------------- the tree */
/* FBspNode::ChildOutside */
static inline uint32_t outside(uint32_t node, uint32_t front, uint32_t was)
{
    const int solid = MEM8(node + CORNERS) && !(MEM8(node + FLAGS) & 0x21);
    return front ? was || solid : was && !solid;
}

static int node_in_view(uint32_t walk, uint32_t model, uint32_t node, uint32_t zone)
{
    const uint32_t box = MEM32(node + BOX);
    if (zone) {
        uint32_t open = 0;
        for (uint32_t i = 0; i < 32; i += 4) open |= MEM32(node + 0x10 + i) & MEM32(ZONE_BITS + i);
        if (!open) return 0;
    }
    if (box == 0xFFFFFFFFu) return 1;
    const uint32_t at = MEM32(model + 0xA8) + 28 * box;
    if (!zone) return sees_box(VIEWS(0), at);
    for (uint32_t z = MEM32(OPEN_ZONES); z; z = MEM32(z + 4)) {
        const uint32_t number = MEM32(z);
        if ((MEM32(node + 0x10 + 4 * (number >> 5)) >> (number & 31) & 1) && sees_box(VIEWS(number), at)) return 1;
    }
    return 0;
}

/* The objects that are in no room go down the tree on their own, to one side or both. */
static void hand_down(uint32_t node, uint32_t at_node, uint32_t lights, uint32_t item)
{
    uint32_t to[2];
    for (uint32_t s = 0; s < 2; ++s) {
        const uint32_t child = MEM32(node + BACK + 4 * s), room = MEM32(node + ROOMS + 4 * s);
        to[s] = child != 0xFFFFFFFFu ? at_node + 4 * child : room != 0xFFFFFFFFu ? lights + 4 * room : 0;
    }
    for (; item; item = MEM32(item + 4)) {
        const uint32_t drawn = MEM32(item);
        int behind = 1, before = 1;
        if (MEM8(MEM32(drawn) + 0x1CA) != 0x14) {
            const float d = side(node, drawn + 0x14), reach = MEMF(drawn + 0x2C);
            if (-reach > d) before = 0;
            else if (d > reach) behind = 0;
        }
        if (before && to[1]) put(to[1], drawn);
        if (behind && to[0]) put(to[0], drawn);
    }
}

#define V(offset) MEM32(ebp - (offset))
enum { NODE = 0, WAS_OUTSIDE = 4, NEXT = 8, NEXT_OUTSIDE = 0xC, NEXT_ROOM = 0x10, HALF_DONE = 0x14, ITEM = 0x18 };

static uint32_t go(uint32_t ebp, uint32_t item, uint32_t bottom)
{
    const uint32_t walk = ebp - 0xF6C, scene = SCENE, model = MODEL, nodes = NODES, zone = MEM32(scene + ZONE);
    while (item != bottom) {
        item -= ITEM;
        const uint32_t index = MEM32(item + NODE), node = nodes + index * NODE_SIZE;
        uint32_t child, room, was;
        if (!MEM32(item + HALF_DONE)) {
            FETCH(node); FETCH(node + 0x38); FETCH(node + 0x60);
            if (!node_in_view(walk, model, node, zone)) continue;
            const uint32_t objects = MEM32(AT_NODE + 4 * index);
            if (objects) hand_down(node, AT_NODE, ROOM_LIGHTS, objects);
            /* the side of the eye first */
            const uint32_t front = side(node, scene + EYE) > 0.0f, near = nodes + MEM32(node + BACK + 4 * front) * NODE_SIZE, far = nodes + MEM32(node + 0x3C - 4 * front) * NODE_SIZE;
            FETCH(near); FETCH(near + 0x20); FETCH(near + 0x60);        /* a number that means none leads to a place that is only fetched, which does no harm */
            FETCH(far); FETCH(far + 0x20); FETCH(far + 0x60);
            was = MEM32(item + WAS_OUTSIDE);
            MEM32(item + HALF_DONE) = 1;
            MEM32(item + NEXT) = MEM32(node + 0x3C - 4 * front);
            MEM32(item + NEXT_OUTSIDE) = outside(node, 1 - front, was);
            MEM32(item + NEXT_ROOM) = MEM32(node + 0x74 - 4 * front);
            item += ITEM;
            child = MEM32(node + BACK + 4 * front);
            room = MEM32(node + ROOMS + 4 * front);
            was = outside(node, front, MEM32(item + WAS_OUTSIDE));      /* what an earlier item left there, as in the original; nothing uses it */
        } else {
            look_at_walls(walk, index, MEM32(AT_NODE + 4 * index));
            child = MEM32(item + NEXT);
            room = MEM32(item + NEXT_ROOM);
            was = MEM32(item + NEXT_OUTSIDE);
        }
        if (child != 0xFFFFFFFFu) {
            MEM32(item + NODE) = child;
            MEM32(item + WAS_OUTSIDE) = was;
            MEM32(item + HALF_DONE) = 0;
            item += ITEM;
        } else if (room != 0xFFFFFFFFu) {
            look_into(walk, room);
        }
    }
    return item;
}

static int can_go(uint32_t ebp)
{
    const uint32_t walk = ebp - 0xF6C;
    if (MEM32(MEM32(IS_EDITOR)) || MEM32(VOLUMES + 4) != 0x9822394Au || MEM32(VOLUMES + 8) != 0x9822B12Cu) return 0;
    if (!MEM32(SCENE + ZONE)) return MEM32(VIEWS(0)) == VOLUMES;
    for (uint32_t z = MEM32(OPEN_ZONES); z; z = MEM32(z + 4)) if (MEM32(z) >= 256 || MEM32(VIEWS(MEM32(z))) != VOLUMES) return 0;
    return 1;
}

#ifdef SCENE_WALK_CHECK
/* Does the walk, notes what came out, takes all back, and compares when the translated code is through. */
static struct { uint32_t to, size; uint8_t *kept; } pieces[64];
static uint32_t piece_count, expected[8], frame_before[0x1100 / 4], quiet[OBJECTS], quiet_count, runs, wrong, items_seen;

static void keep(uint32_t at, uint32_t size)
{
    if (piece_count == 64) { host_log("CHECK scene walk: too many pieces\n"); exit(1); }
    pieces[piece_count].to = at; pieces[piece_count].size = size;
    pieces[piece_count].kept = malloc(size);
    memcpy(pieces[piece_count++].kept, GPTR(at), size);
}
static uint32_t mix(uint32_t h, uint32_t v) { h = (h ^ v) * 0x01000193u; return h ^ h >> 15; }

/* A sum of each result, by what the lists hold and not where they lie. */
static void sums(uint32_t walk, uint32_t out[8])
{
    const uint32_t model = MODEL;
    for (int i = 0; i < 8; ++i) out[i] = 1;
    for (uint32_t i = MEM32(SEEN); i; i = MEM32(i + 4)) { out[0] = mix(out[0], MEM32(MEM32(i))); }
    for (uint32_t i = MEM32(SEEN_THROUGH); i; i = MEM32(i + 4)) out[1] = mix(out[1], (int32_t)MEM32(i) < 0 ? MEM32(i) : MEM32(MEM32(DRAWN + 4 * MEM32(i))));
    for (uint32_t i = MEM32(walk + 0xC60); i; i = MEM32(i + 4)) {
        const uint32_t s = MEM32(SECTIONS + 4 * MEM32(i));
        out[2] = mix(mix(mix(out[2], MEM32(i)), MEM32(s + 0xC)), MEM32(s + 0x14) != 0);
        for (uint32_t k = 0; k < MEM32(s + 8); ++k) out[2] = mix(out[2], MEM32(MEM32(s + 0x10) + 4 * k));
    }
    for (uint32_t r = 0; r < MEM32(model + 0xC4); ++r)
        for (uint32_t i = MEM32(ROOM_LIGHTS + 4 * r); i; i = MEM32(i + 4)) out[3] = mix(mix(out[3], r), MEM32(MEM32(i)));
    for (uint32_t i = 0; i < 9; ++i) out[4] = mix(out[4], MEM32(ZONE_BITS + 4 * i) * (i < 8));
    for (uint32_t z = 0; z < 256; ++z)
        for (uint32_t k = 4; k <= 8; k += 4) for (uint32_t i = MEM32(VIEWS(z) + k); i; i = MEM32(i + 4)) out[4] = mix(mix(out[4], z * 16 + k), MEM32(MEM32(i) + 0x200));
    for (uint32_t i = MEM32(walk + 0xC48); i; i = MEM32(i + 4)) out[5] = mix(out[5], MEM32(MEM32(i) + ZONE));
    for (uint32_t n = 0; n < MEM32(model + 0x5C); ++n)
        for (uint32_t i = MEM32(AT_NODE + 4 * n); i; i = MEM32(i + 4)) out[6] = mix(mix(out[6], n), MEM32(MEM32(i)));
    for (uint32_t n = 2; n < MEM32(LEVEL + 0x30); ++n) {        /* the first two are never drawn, and hold anything */
        const uint32_t d = MEM32(DRAWN + 4 * n);
        if (d) out[7] = mix(mix(mix(out[7], n), MEM32(d + 0x78)), MEM32(d + 0x48));
    }
}

static void check(uint32_t ebp, uint32_t item, uint32_t bottom)
{
    const uint32_t walk = ebp - 0xF6C;
    if (item == bottom) {                                   /* the translated code is through */
        uint32_t real[8];
        sums(walk, real);
        for (uint32_t i = MEM32(SEEN); i; i = MEM32(i + 4)) ++items_seen;
        ++runs;
        for (int i = 0; i < 8; ++i) if (real[i] != expected[i] && ++wrong < 30) host_log("CHECK scene walk %u: result %d differs\n", (unsigned)runs, i);
        if (runs % 50 == 0) host_log("CHECK scene walk: %u walks, %u wrong; %u objects seen in all\n", (unsigned)runs, (unsigned)wrong, (unsigned)items_seen);
        return;
    }
    if (item != bottom + ITEM || MEM32(bottom + HALF_DONE) || MEM32(bottom)) return;     /* only at the beginning */
    piece_count = quiet_count = 0;
    /* What was there before. What the walk takes stays taken: what is drawn of an object may be remembered elsewhere. */
    for (uint32_t c = MEM32(MEMORY + 0xC), first = 1; c; c = MEM32(c), first = 0) keep(c, first ? MEM32(MEMORY) - c : MEM32(c + 4) + 8);
    memcpy(frame_before, GPTR(ebp - 0x1100), sizeof frame_before);
    const uint32_t objects = MEM32(LEVEL + 0x2C), count = MEM32(LEVEL + 0x30);
    for (uint32_t i = 0; i < count && i < OBJECTS; ++i) {
        const uint32_t o = MEM32(objects + 4 * i);
        quiet[i] = o && MEM32(o + 0xD4) ? MEM32(MEM32(o + 0xD4) + 0x78) : 0;
    }
    scene_fixed_check(SCENE, LEVEL, IN_ROOM, MEM32(MODEL + 0xC4));
    this_walk = ++walks;
    usable = 1;
    go(ebp, item, bottom);
    usable = 0;
    sums(walk, expected);
    for (uint32_t i = 0; i < count && i < OBJECTS; ++i) {
        const uint32_t o = MEM32(objects + 4 * i);
        if (o && MEM32(o + 0xD4)) MEM32(MEM32(o + 0xD4) + 0x78) = quiet[i];
    }
    memcpy(GPTR(ebp - 0x1100), frame_before, sizeof frame_before);
    for (uint32_t i = 0; i < piece_count; ++i) { memcpy(GPTR(pieces[i].to), pieces[i].kept, pieces[i].size); free(pieces[i].kept); }
}
#endif

/* At 98477CE0: ECX is the top of the walk's own stack, EDX its bottom. */
void scene_walk(void)
{
    const uint32_t ebp = g_ebp, item = g_ecx, bottom = g_edx;
#ifdef SCENE_WALK_CHECK
    if (can_go(ebp) || item == bottom) check(ebp, item, bottom);
    g_ebp = ebp; g_ecx = item; g_edx = bottom;
    return;
#endif
    usable = 0;
    if (scene_walk_original || item == bottom || !can_go(ebp)) {
        const uint32_t walk = ebp - 0xF6C;
        if (item != bottom) scene_fixed_all(SCENE, IN_ROOM);        /* before the first step of the original's walk */
        g_ebp = ebp; g_ecx = item; g_edx = bottom;
        return;
    }
    const uint32_t ebx = g_ebx, esi = g_esi, edi = g_edi, before = this_walk;
    this_walk = ++walks;
    if (!MEM32(MEM32(ebp - 0xF6C) + 8)) speck_begin(MEM32(ebp - 0xF6C) + EYE);
    usable = 1;
    go(ebp, item, bottom);
    usable = 0;
    this_walk = before;
    V(0xF88) = bottom;
    g_ebp = ebp; g_ebx = ebx; g_esi = esi; g_edi = edi; g_ecx = g_edx = bottom;
}
