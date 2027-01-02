/* Geometry that the game computes thousands of times a frame, written by hand: translated instruction by instruction, it
 * took up to a third of a frame on the Vita. The same numbers in the same order, so the answers are the same bit for bit.
 * The linker leads the calls here (--wrap, in tools/vita_build.py and tools/boot.py). With FAST_VIEW_CHECK defined, each
 * call also does the original and compares. */
#include "shim.h"
#include "fast_updates.h"
#include <math.h>

void __real_sub_984705D0(void);
void __real_sub_98474500(void);
void __real_sub_984413C0(void);
void __real_sub_980201A0(void);
void __real_sub_98023C80(void);
void __real_sub_98B73510(void);
void __real_sub_9845BD30(void);

#ifdef FAST_VIEW_CHECK
static void compared(int which, int same)
{
    static const char *const names[] = {"box", "sphere", "volume", "matrix *", "matrix *=", "hidden"};
    static uint32_t checked[6], wrong[6];
    wrong[which] += !same;
    if (!(++checked[which] & 0xFFFu) || (!same && wrong[which] < 5))
        host_log("CHECK %s: %u checked, %u wrong\n", names[which], (unsigned)checked[which], (unsigned)wrong[which]);
}
#define ANSWER_BYTE(which, name, value, pops) do { const uint32_t v_ = (value); __real_##name(); compared(which, (g_eax & 0xFFu) == v_); } while (0)
#define ANSWER(which, name, value, pops) do { const uint32_t v_ = (value); __real_##name(); compared(which, g_eax == v_); } while (0)
#else
/* A byte or a number in eax, with the arguments off the stack, as the original leaves it. */
#define ANSWER_BYTE(which, name, value, pops) do { g_eax = (g_eax & ~0xFFu) | (value); g_esp += (pops); } while (0)
#define ANSWER(which, name, value, pops) do { g_eax = (value); g_esp += (pops); } while (0)
#endif

/* ------------------------------------------------------------ what is in view */
#define PLANE_COUNT 0x200u                  /* after room for 32 planes: x, y, z, w */

static inline float plane_dot(const float *plane, float x, float y, float z)
{
    return y * plane[1] + x * plane[0] + z * plane[2] - plane[3];
}

/* FConvexVolume::BoxCheck(centre, half size). Bit 0: not wholly outside of a plane; bit 1: a plane goes through the box,
 * or it is outside. */
void __wrap_sub_984705D0(void)
{
    float box[6];
    memcpy(box, GPTR(g_esp + 4), sizeof box);
    const float *plane = (const float *)GPTR(g_ecx);
    const int32_t count = (int32_t)MEM32(g_ecx + PLANE_COUNT);
    uint32_t result = 1;
    for (int32_t i = 0; i < count; ++i, plane += 4) {
        const float distance = plane_dot(plane, box[0], box[1], box[2]);
        const float reach = fabsf(plane[1] * box[4]) + fabsf(box[3] * plane[0]) + fabsf(plane[2] * box[5]);
        if (distance > -reach) {
            result |= 2;
            if (distance > reach) { result &= ~1u; break; }
        }
    }
    ANSWER_BYTE(0, sub_984705D0, result, 28);
}

/* FConvexVolume::SphereCheck(centre, radius), with the same answers. */
void __wrap_sub_98474500(void)
{
    float ball[4];
    memcpy(ball, GPTR(g_esp + 4), sizeof ball);
    const float *plane = (const float *)GPTR(g_ecx);
    const int32_t count = (int32_t)MEM32(g_ecx + PLANE_COUNT);
    uint32_t result = 1;
    for (int32_t i = 0; i < count; ++i, plane += 4) {
        const float distance = plane_dot(plane, ball[0], ball[1], ball[2]);
        if (distance > -ball[3]) {
            result |= 2;
            if (distance > ball[3]) { result &= ~1u; break; }
        }
    }
    ANSWER_BYTE(1, sub_98474500, result, 20);
}

/* FLevelSceneNode::FilterActor(actor): whether to draw it. The game asks this of every object of the level in every frame
 * and compares each one's class up to eight times before it looks whether it is hidden, as most are (triggers, path
 * nodes). In the game, not the editor, a hidden one without the flag that comes before gets a no whatever its class. */
#define IS_EDITOR 0x9886B2F4u               /* Engine's import: GIsEditor */
#define ACTOR_FLAGS 0x28u
#define HIDDEN 2u
#define ACTOR_ALWAYS 0x1DCu
#define ALWAYS 4u
#define CULL_DISTANCE 0x1A4u
void __wrap_sub_9845BD30(void)
{
    const uint32_t actor = ARG(0);
    if ((MEM8(actor + ACTOR_FLAGS) & HIDDEN) && !(MEM8(actor + ACTOR_ALWAYS) & ALWAYS) && !MEM32(MEM32(IS_EDITOR))) {
        ANSWER(5, sub_9845BD30, 0u, 8);
        return;
    }
#ifdef WORLD_TEST
    /* Our renderer notes the level as it is seen from all distances (world_test.c). */
    extern int world_test_collecting(void);
    if (MEMF(actor + CULL_DISTANCE) != 0 && world_test_collecting()) {
        const float kept = MEMF(actor + CULL_DISTANCE);
        MEMF(actor + CULL_DISTANCE) = 0;
        __real_sub_9845BD30();
        MEMF(actor + CULL_DISTANCE) = kept;
        return;
    }
#endif
    __real_sub_9845BD30();
}

/* ----------------------------------------------------------- points in volumes */
/* AVolume::Encompasses(point): whether a point lies in a volume. Whenever a character moves, the game asks this of the
 * volumes around, and each time it made the volume's matrix anew and led each plane of its tree through it. Volumes
 * hardly ever move, so their planes in the world are kept here. When a level starts, the game asks it of every volume for
 * every actor, so all volumes of a level must fit: suburbs-3 has 480 with 4,086 nodes. */
#define BRUSH 0x158u                        /* the volume: its model, place, rotation, pivot */
#define LOCATION 0xE0u
#define PIVOT 0x16Cu
#define TO_WORLD 0xA0u                      /* among its methods, and the one this code knows */
#define BRUSH_TO_WORLD 0x98224DE5u
#define NODES 0x58u                         /* the model: its tree's nodes and their number, whether outside is empty */
#define NODE_COUNT 0x5Cu
#define ROOT_OUTSIDE 0x108u
#define POINT_CHECK 0x68u
#define MODEL_POINT_CHECK 0x982291E7u
#define NODE_SIZE 0x90u                     /* a node: plane, children behind and in front, corners, flags */
#define NODE_CHILDREN 0x38u
#define NODE_CORNERS 0x6Eu
#define NODE_FLAGS 0x6Fu
#define NOT_SOLID 0x21u
#define PLANE_BY_ORTHO 0x9886BB10u          /* Engine's import: FPlane::TransformPlaneByOrtho */
#define ROOM 16384u                         /* nodes */
#define KNOWN 1024u                         /* volumes, a power of 2 */
#define NEAR 32u                            /* places where a volume can be, from the one its address gives */

typedef struct { float plane[4]; int32_t child[2]; uint32_t solid; } node;
typedef struct { uint32_t volume, model, nodes, count, place[9], first[4], last[4]; } volume_key;
static struct { volume_key key; const node *tree; } known[KNOWN];
static node room[ROOM];
static uint32_t room_used;
uint32_t volume_trees = 1;                  /* how often the memory began anew */

static const node *tree_of(uint32_t volume, uint32_t model)
{
    volume_key key = {.volume = volume, .model = model, .nodes = MEM32(model + NODES), .count = MEM32(model + NODE_COUNT)};
    memcpy(key.place, GPTR(volume + LOCATION), 24);     /* the rotation follows */
    memcpy(key.place + 6, GPTR(volume + PIVOT), 12);
    memcpy(key.first, GPTR(key.nodes), 16);             /* another level may have a volume at the same address */
    memcpy(key.last, GPTR(key.nodes + (key.count - 1) * NODE_SIZE), 16);
    const uint32_t first = (volume * 0x9E3779B1u) >> 22;
    uint32_t slot = first, tries = 0;
    while (tries < NEAR && known[slot].tree && known[slot].key.volume != volume) { slot = (slot + 1) & (KNOWN - 1); ++tries; }
    if (tries < NEAR && known[slot].tree && !memcmp(&known[slot].key, &key, sizeof key)) return known[slot].tree;
    if (key.count > ROOM / 4) return NULL;
    if (tries == NEAR || room_used + key.count > ROOM) {        /* full, mostly of volumes of earlier levels: starts again */
#ifdef FAST_VIEW_CHECK
        host_log("CHECK volumes: all forgotten, with %u nodes\n", (unsigned)room_used);
#endif
        slot = first;
        memset(known, 0, sizeof known);
        room_used = 0;
        ++volume_trees;
    }
    float coords[12];
    const uint32_t to = ADDRESS(coords);
    g_ecx = volume;
    guest_call(BRUSH_TO_WORLD, 1, &to, 1);
    node *tree = room + room_used;
    room_used += key.count;
    for (uint32_t i = 0; i < key.count; ++i) {
        const uint32_t from = key.nodes + i * NODE_SIZE;
        const uint32_t arguments[2] = {ADDRESS(tree[i].plane), ADDRESS(coords)};
        g_ecx = from;
        guest_call(MEM32(PLANE_BY_ORTHO), 2, arguments, 1);
        memcpy(tree[i].child, GPTR(from + NODE_CHILDREN), 8);
        tree[i].solid = MEM8(from + NODE_CORNERS) && !(MEM8(from + NODE_FLAGS) & NOT_SOLID);
    }
    known[slot].key = key;
    known[slot].tree = tree;
    return tree;
}

/* For fast_updates.c, which keeps the answer for a while. */
#define NO_TREE 2u
void volume_shape_of(uint32_t volume, volume_shape *shape)
{
    const uint32_t model = MEM32(volume + BRUSH);
    shape->tree = NULL;
    shape->outside = NO_TREE;
    if (!model) return;
    if (!MEM32(model + NODE_COUNT)) { shape->outside = MEM32(model + ROOT_OUTSIDE) != 0; return; }
    if (MEM32(MEM32(model) + POINT_CHECK) != MODEL_POINT_CHECK || MEM32(MEM32(volume) + TO_WORLD) != BRUSH_TO_WORLD) return;
    if ((shape->tree = tree_of(volume, model)) != NULL) shape->outside = MEM32(model + ROOT_OUTSIDE) != 0;
}
int volume_shape_has(const volume_shape *shape, const float place[3])
{
    if (shape->outside == NO_TREE) return -1;
    uint32_t outside = shape->outside;
    const node *const tree = shape->tree;
    for (int32_t i = tree ? 0 : -1; i != -1;) {
        const int front = plane_dot(tree[i].plane, place[0], place[1], place[2]) > 0.0f;
        outside = front ? outside || tree[i].solid : outside && !tree[i].solid;
        i = tree[i].child[front];
    }
    return !outside;
}

void __wrap_sub_984413C0(void)
{
    const uint32_t volume = g_ecx, model = MEM32(volume + BRUSH);
    float point[3];
    memcpy(point, GPTR(g_esp + 4), sizeof point);
    if (!model) { __real_sub_984413C0(); return; }
    uint32_t outside = MEM32(model + ROOT_OUTSIDE);
    if (MEM32(model + NODE_COUNT)) {
        const int usual = MEM32(MEM32(model) + POINT_CHECK) == MODEL_POINT_CHECK && MEM32(MEM32(volume) + TO_WORLD) == BRUSH_TO_WORLD;
        const node *tree = usual ? tree_of(volume, model) : NULL;
        g_ecx = volume;
        if (!tree) { __real_sub_984413C0(); return; }
        for (int32_t i = 0; i != -1;) {
            const int front = plane_dot(tree[i].plane, point[0], point[1], point[2]) > 0.0f;
            outside = front ? outside || tree[i].solid : outside && !tree[i].solid;
            i = tree[i].child[front];
        }
    }
    ANSWER(2, sub_984413C0, !outside, 16);
}

/* ------------------------------------------------------------ matrix products */
static void product(float *to, const float *a, const float *b)
{
    for (int row = 0; row < 4; ++row, a += 4, to += 4)
        for (int column = 0; column < 4; ++column)
            to[column] = a[0] * b[column] + a[1] * b[4 + column] + a[2] * b[8 + column] + a[3] * b[12 + column];
}

/* FMatrix::operator*(FMatrix), returns where the result is */
void __wrap_sub_980201A0(void)
{
    float result[16];
    const uint32_t to = ARG(0);
    product(result, (const float *)GPTR(g_ecx), (const float *)GPTR(g_esp + 8));
#ifdef FAST_VIEW_CHECK
    __real_sub_980201A0();
    compared(3, g_eax == to && !memcmp(result, GPTR(to), sizeof result));
#else
    memcpy(GPTR(to), result, sizeof result);
    g_eax = to;
    g_esp += 72;
#endif
}

/* FMatrix::operator*=(FMatrix) */
void __wrap_sub_98023C80(void)
{
    float result[16];
    const uint32_t to = g_ecx;
    product(result, (const float *)GPTR(to), (const float *)GPTR(g_esp + 4));
#ifdef FAST_VIEW_CHECK
    __real_sub_98023C80();
    compared(4, !memcmp(result, GPTR(to), sizeof result));
#else
    memcpy(GPTR(to), result, sizeof result);
    g_esp += 68;
#endif
}

/* ---------------------------------------------------------------- the renderer */
/* D3DDrv sets up arrays by calling a function for each element. For every draw it does so 128 times or more with a
 * function that does nothing. (array, size of one, count, function) */
#define DOES_NOTHING 0x98B8A400u
void __wrap_sub_98B73510(void)
{
    if (ARG(3) == DOES_NOTHING) g_esp += 20;
    else __real_sub_98B73510();
}
/* appMemcpy(to, from, length), with a word at a time and room for the ways of older processors */
void __wrap_sub_98B735F0(void)
{
    memcpy(GPTR(ARG(0)), GPTR(ARG(1)), ARG(2));
    g_esp += 4;
}
