/* Three questions that the updates of moving objects ask again and again:
 *   - in which rooms of the level a box is (UModel::BoxLeaves, 98417CF0 with 98417E30). What this needs of a node of the level's tree lies in three lines
 *     of the cache there, and a cloud of particles goes through hundreds of nodes. So the tree is kept a second time, one line a node, without the
 *     branches that lead to no room, and in the order in which it is walked. A bullet's tracer has a box of up to 750 rooms; it gets none, and the
 *     engine takes it down the tree when it draws, as it does with every object that is in no room,
 *   - which volume a place is in (ALevelInfo::GetPhysicsVolume, 983FED90): the volumes of the list are kept together here with their planes,
 *     and are looked at anew every so often. So a volume that moves or changes its rank is known a little later,
 *   - which animation has a name (USkeletalMeshInstance::GetAnimNamed, 98497080): it is remembered, and checked before it is given.
 * With P2_SCENE_CHECK_BUILD the original answers too, and the answers are compared. */
#include "shim.h"
#include "fast_updates.h"
#include <arm_neon.h>
#include <malloc.h>

int updates_as_before, trees_as_before, rooms_as_before;     /* the trials in phases.c */

#ifdef P2_SCENE_CHECK_BUILD
static void compared(int which, int same)
{
    static const char *const names[] = {"rooms of a box", "volume of a place", "animation of a name", "nobody died"};
    static uint32_t asked[4], wrong[4];
    if (!same && ++wrong[which] < 10) host_log("CHECK updates, %s: another answer\n", names[which]);
    if (++asked[which] % 500 == 0) host_log("CHECK updates, %s: %u asked, %u wrong\n", names[which], (unsigned)asked[which], (unsigned)wrong[which]);
}
void fast_updates_nobody_died(int same) { compared(3, same); }
#endif

/* ------------------------------------------------------------ the rooms of a box */
void __real_sub_98417CF0(void);
void __wrap_sub_98417CF0(void);
#define NODES 0x58u
#define NODE_COUNT 0x5Cu
#define NODE_SIZE 0x90u
#define BACK 0x38u                          /* the front one follows */
#define ROOMS 0x70u
#define NONE 0xFFFFFFFFu
#define ADD_ROOM 0x9822AE52u                /* TArray<int>::AddUniqueItem */
#define MOST_ROOMS 1024u
typedef struct { uint32_t nodes, count; float middle[3], half[3]; uint32_t rooms[MOST_ROOMS]; } box_rooms;

/* Puts the room on the list if it is not there yet. */
#define MARKS 0x10000u
static uint32_t marks[MARKS], this_box;     /* by room: the question in which it was found last */
static inline void add_room(box_rooms *b, uint32_t room)
{
    if (room < MARKS && !rooms_as_before) {
        if (marks[room] == this_box) return;
        marks[room] = this_box;
    } else {
        uint32_t k = 0;
        while (k < b->count && b->rooms[k] != room) ++k;
        if (k < b->count) return;
    }
    if (b->count < MOST_ROOMS) b->rooms[b->count++] = room;
}
static void rooms_below(box_rooms *b, uint32_t index)
{
    for (;;) {
        const uint32_t node = b->nodes + index * NODE_SIZE;
        const float *const p = (const float *)GPTR(node);
        const float x = __builtin_fabsf(p[0] * b->half[0]), y = __builtin_fabsf(p[1] * b->half[1]), z = __builtin_fabsf(p[2] * b->half[2]);
        const float reach = (y + x) + z, distance = ((p[1] * b->middle[1] + p[0] * b->middle[0]) + p[2] * b->middle[2]) - p[3];
        uint32_t next = NONE;
        for (int side = 0; side < 2; ++side) {
            if (side ? !(distance > -reach) : !(reach > distance)) continue;
            const uint32_t child = MEM32(node + BACK + 4 * (uint32_t)side), room = MEM32(node + ROOMS + 4 * (uint32_t)side);
            if (child != NONE) {
                if (side) next = child; else {
                    if (!(distance > -reach)) { next = child; break; }
                    rooms_below(b, child);
                }
            } else if (room != NONE) add_room(b, room);
        }
        if (next == NONE) return;
        index = next;
    }
}

/* The second tree, for one model at a time: the level that is played. */
typedef struct { float plane[4]; uint32_t child[2], room[2]; } small_node;
_Static_assert(sizeof(small_node) == 32, "a line of the cache");
static struct { uint32_t model, nodes, count, loads, used, missed; float ends[8]; small_node *tree; } small;
#define WORTH_IT 64u                        /* nodes: models of doors and the like have fewer */
#define PATIENCE 200u                       /* so many questions about another model, and the tree is made for that one */

/* Copies what leads to rooms and gives its number, or NONE. The numbers go up along the way that is walked first. */
static uint32_t copy_below(uint32_t nodes, uint32_t index)
{
    const uint32_t node = nodes + index * NODE_SIZE, at = small.used++;
    small_node n;
    memcpy(n.plane, GPTR(node), sizeof n.plane);
    for (uint32_t side = 0; side < 2; ++side) {
        const uint32_t child = MEM32(node + BACK + 4 * side);
        n.child[side] = child == NONE ? NONE : copy_below(nodes, child);
        n.room[side] = child == NONE ? MEM32(node + ROOMS + 4 * side) : NONE;
    }
    if ((n.child[0] & n.child[1] & n.room[0] & n.room[1]) == NONE) { small.used = at; return NONE; }
    small.tree[at] = n;
    return at;
}
static int small_ready(uint32_t model)
{
    const uint32_t nodes = MEM32(model + NODES), count = MEM32(model + NODE_COUNT);
    if (count < WORTH_IT) return 0;
    float ends[8];
    memcpy(ends, GPTR(nodes), 16);
    memcpy(ends + 4, GPTR(nodes + (count - 1) * NODE_SIZE), 16);
    if (small.model == model && small.nodes == nodes && small.count == count && small.loads == host_level_loads && !memcmp(small.ends, ends, sizeof ends)) {
        small.missed = 0;
        return small.tree != NULL;
    }
    if (small.model && small.loads == host_level_loads && count <= small.count && ++small.missed < PATIENCE) return 0;
    free(small.tree);
    small.model = model; small.nodes = nodes; small.count = count; small.loads = host_level_loads; small.used = small.missed = 0;
    memcpy(small.ends, ends, sizeof ends);
    small.tree = memalign(32, count * sizeof *small.tree);
    if (!small.tree) { host_log("rooms: no memory for a tree of %u nodes\n", (unsigned)count); return 0; }
    copy_below(nodes, 0);
    host_log("rooms: %u of %u nodes lead to one, %u KB\n", (unsigned)small.used, (unsigned)count, (unsigned)(count * sizeof *small.tree >> 10));
    return 1;
}
/* The same questions with the same operations as in rooms_below(). */
static void small_below(box_rooms *b, uint32_t index)
{
    for (;;) {
        const small_node *const n = small.tree + index;
        const float *const p = n->plane;
        const float x = __builtin_fabsf(p[0] * b->half[0]), y = __builtin_fabsf(p[1] * b->half[1]), z = __builtin_fabsf(p[2] * b->half[2]);
        const float reach = (y + x) + z, distance = ((p[1] * b->middle[1] + p[0] * b->middle[0]) + p[2] * b->middle[2]) - p[3];
        const int in_front = distance > -reach;
        if (reach > distance) {
            if (n->child[0] != NONE) {
                if (!in_front) { index = n->child[0]; continue; }
                if (n->child[1] != NONE) __builtin_prefetch(small.tree + n->child[1]);
                small_below(b, n->child[0]);
            } else if (n->room[0] != NONE) add_room(b, n->room[0]);
        }
        if (!in_front) return;
        if (n->room[1] != NONE) add_room(b, n->room[1]);
        if (n->child[1] == NONE) return;
        index = n->child[1];
    }
}
#define ADD_ITEMS 0x9886B130u               /* Engine's import: FArray::Add(how many, size of one) */

/* AActor::UpdateRenderData (983BA900) asks for an actor that moved. Its frame is known by the handler for exceptions that it sets up, and by where
 * the list is that it wants filled; EDI is the actor. */
#define ASKER_HANDLER 0x9853BD02u
#define LARGE 4000.0f                       /* 50 m, the three sides together */
static int large_cloud(uint32_t list, const float box[6])
{
    if (list != g_ebp - 0x64 || MEM32(g_ebp - 8) != ASKER_HANDLER || MEM8(g_edi + 0x3F) != 0xA) return 0;      /* drawn as particles */
    return (box[3] - box[0]) + (box[4] - box[1]) + (box[5] - box[2]) > LARGE;
}

/* (the list that is given back, six numbers and whether they are valid), 20 bytes off the stack */
#ifdef PHASES
extern uint32_t rooms_us;                   /* phases.c: what this takes */
static void rooms_of_box(void);
void __wrap_sub_98417CF0(void)
{
    const uint64_t began = host_ticks_us();
    rooms_of_box();
    rooms_us += (uint32_t)(host_ticks_us() - began);
}
static void rooms_of_box(void)
#else
void __wrap_sub_98417CF0(void)
#endif
{
    static box_rooms b;
    if (updates_as_before) { __real_sub_98417CF0(); return; }
    const uint32_t model = g_ecx, list = ARG(0);
    float box[6];
    memcpy(box, GPTR(g_esp + 8), sizeof box);
    if (!rooms_as_before && large_cloud(list, box)) {
        MEM32(list) = MEM32(list + 4) = MEM32(list + 8) = 0;
        g_eax = list;
        g_esp += 4 + 0x20;
        return;
    }
    if (!++this_box) { memset(marks, 0, sizeof marks); this_box = 1; }
    b.count = 0;
    b.nodes = MEM32(model + NODES);
    for (int i = 0; i < 3; ++i) { b.half[i] = (box[i + 3] - box[i]) * 0.5f; b.middle[i] = box[i] + b.half[i]; }
    if (!trees_as_before && small_ready(model)) { if (small.used) small_below(&b, 0); }
    else if (MEM32(model + NODE_COUNT)) rooms_below(&b, 0);
#ifdef P2_SCENE_CHECK_BUILD
    __real_sub_98417CF0();
    int same = MEM32(list + 4) == b.count;
    for (uint32_t i = 0; same && i < b.count; ++i) same = MEM32(MEM32(list) + 4 * i) == b.rooms[i];
    if (b.count == MOST_ROOMS) return;      /* left to the original */
    if (!same) host_log("CHECK updates: %u rooms here, %u there, box %g %g %g to %g %g %g\n", (unsigned)b.count, (unsigned)MEM32(list + 4),
                        (double)box[0], (double)box[1], (double)box[2], (double)box[3], (double)box[4], (double)box[5]);
    compared(0, same);
#else
    if (b.count == MOST_ROOMS) { __real_sub_98417CF0(); return; }
    MEM32(list) = MEM32(list + 4) = MEM32(list + 8) = 0;
    if (b.count && !trees_as_before) {
        g_ecx = list;
        guest_call(MEM32(ADD_ITEMS), 2, (uint32_t[]){b.count, 4}, 1);
        memcpy(GPTR(MEM32(list)), b.rooms, 4 * b.count);
    } else for (uint32_t i = 0; i < b.count; ++i) {
        const uint32_t at = ADDRESS(&b.rooms[i]);
        g_ecx = list;
        guest_call(ADD_ROOM, 1, &at, 1);
    }
    g_eax = list;
    g_esp += 4 + 0x20;
#endif
}

/* ------------------------------------------------------------ the volume of a place */
#define FIRST_VOLUME 0x41Cu                 /* ALevelInfo */
#define NEXT_VOLUME 0x36Cu
#define RANK 0x318u
#define ENCOMPASSES 0x98225F56u
#define MOST_VOLUMES 512u
#define LOOK_AGAIN 500u                     /* questions, some 20 frames */
static struct { uint32_t volume; int32_t rank; volume_shape shape; } volumes[MOST_VOLUMES];
static uint32_t volume_count, volumes_first, volumes_loads, volumes_asked, volumes_trees;

/* 0: there are too many */
static int volumes_ready(uint32_t info)
{
    const uint32_t first = MEM32(info + FIRST_VOLUME);
    if (volumes_first == first && volumes_loads == host_level_loads && volumes_trees == volume_trees && ++volumes_asked < LOOK_AGAIN) return 1;
    volumes_first = 0;
    volume_count = 0;
    for (int again = 0; again < 2; ++again) {               /* once more if the memory for the planes was full and began anew */
        volumes_trees = volume_trees;
        volume_count = 0;
        for (uint32_t v = first; v; v = MEM32(v + NEXT_VOLUME)) {
            if (volume_count == MOST_VOLUMES) return 0;
            volumes[volume_count].volume = v;
            volumes[volume_count].rank = (int32_t)MEM32(v + RANK);
            volume_shape_of(v, &volumes[volume_count++].shape);
        }
        if (volumes_trees == volume_trees) break;
    }
    if (volumes_trees != volume_trees) return 0;
    volumes_first = first; volumes_loads = host_level_loads; volumes_asked = 0;
    return 1;
}
static uint32_t volume_at(uint32_t best, uint32_t place)
{
    const float *const p = (const float *)GPTR(place);
    int32_t rank = (int32_t)MEM32(best + RANK);
    for (uint32_t i = 0; i < volume_count; ++i) {
        if (volumes[i].rank <= rank) continue;
        int in = volume_shape_has(&volumes[i].shape, p);
        if (in < 0) { g_ecx = volumes[i].volume; in = guest_call(ENCOMPASSES, 3, (const uint32_t *)GPTR(place), 1) != 0; }
        if (in) { best = volumes[i].volume; rank = volumes[i].rank; }
    }
    return best;
}
/* At 983FEEB2, the head of the loop over the level's volumes: EBX the level's info, ESI the best one up to now, EDI the next. */
void volume_search(void);
void volume_search(void)
{
    const uint32_t ebp = g_ebp, ebx = g_ebx, esi = g_esi, edi = g_edi;
#ifdef P2_SCENE_CHECK_BUILD
    static uint32_t expected;
    if (!edi) { if (expected) compared(1, expected == esi); expected = 0; }
    if (!edi || edi != MEM32(ebx + FIRST_VOLUME)) return;
    expected = volumes_ready(ebx) ? volume_at(esi, ebp + 8) : 0;
    g_ebp = ebp; g_ebx = ebx; g_esi = esi; g_edi = edi;
#else
    if (updates_as_before || !edi || edi != MEM32(ebx + FIRST_VOLUME) || !volumes_ready(ebx)) { g_ebp = ebp; g_ebx = ebx; g_esi = esi; g_edi = edi; return; }
    const uint32_t best = volume_at(esi, ebp + 8);
    g_ebp = ebp; g_ebx = ebx;
    MEM32(ebp - 0x14) = best;
    g_esi = best;
    g_edi = 0;
#endif
}

/* ------------------------------------------------------------ the animation of a name */
void sub_98497080(void);
#define GET_ANIM_NAMED 0x98225C63u
#define SETS 0xA4u                          /* of an instance: list, number; 18 bytes each, first the animation */
#define SET_SIZE 0x18u
#define NAMED 0x44u                         /* of an animation: list, number; 2C bytes each, first the name */
#define NAMED_SIZE 0x2Cu
#define MOST_SETS 4u
static struct { uint32_t instance, name, set, index, of[MOST_SETS][3]; } names[512];
/* Whether the sets up to this one are what they were */
static int sets_same(uint32_t instance, uint32_t set, uint32_t of[MOST_SETS][3], int note)
{
    const uint32_t list = MEM32(instance + SETS);
    if (set >= MEM32(instance + SETS + 4) || set >= MOST_SETS) return 0;
    for (uint32_t s = 0; s <= set; ++s) {
        const uint32_t animation = MEM32(list + SET_SIZE * s), now[3] = {animation, animation ? MEM32(animation + NAMED) : 0, animation ? MEM32(animation + NAMED + 4) : 0};
        if (note) memcpy(of[s], now, sizeof now);
        else if (of[s][0] != now[0] || of[s][1] != now[1] || of[s][2] != now[2]) return 0;
    }
    return 1;
}
static uint32_t anim_named(uint32_t instance, uint32_t name)
{
    const uint32_t at = ((instance >> 4) * 31u + name) * 0x9E3779B1u >> 23;
    if (names[at].instance == instance && names[at].name == name && sets_same(instance, names[at].set, names[at].of, 0)) {
        const uint32_t found = names[at].of[names[at].set][1] + names[at].index * NAMED_SIZE;
        if (MEM32(found) == name) return found;
    }
    const uint32_t list = MEM32(instance + SETS), count = MEM32(instance + SETS + 4);
    for (uint32_t s = 0; s < count; ++s) {
        const uint32_t animation = MEM32(list + SET_SIZE * s);
        if (!animation) continue;
        const uint32_t from = MEM32(animation + NAMED);
        const int32_t many = (int32_t)MEM32(animation + NAMED + 4);
        for (int32_t i = 0; i < many; ++i) {
            __builtin_prefetch(GPTR(from + (uint32_t)(i + 6) * NAMED_SIZE));
            if (MEM32(from + (uint32_t)i * NAMED_SIZE) != name) continue;
            if (sets_same(instance, s, names[at].of, 1)) { names[at].instance = instance; names[at].name = name; names[at].set = s; names[at].index = (uint32_t)i; }
            else names[at].instance = 0;
            return from + (uint32_t)i * NAMED_SIZE;
        }
    }
    return 0;
}
static void get_anim_named(void)
{
    const uint32_t instance = g_ecx, name = ARG(0);
    if (updates_as_before || (int32_t)MEM32(instance + SETS + 4) <= 0) { sub_98497080(); return; }    /* without a set it first looks for one */
    const uint32_t found = anim_named(instance, name);
#ifdef P2_SCENE_CHECK_BUILD
    g_ecx = instance;
    sub_98497080();
    compared(2, g_eax == found);
#else
    g_eax = found;
    g_esp += 8;
#endif
}

void fast_updates_install(void) { host_replace(GET_ANIM_NAMED, get_anim_named); }
