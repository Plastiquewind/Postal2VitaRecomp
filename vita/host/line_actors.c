/* Which actors a line meets: FCollisionHash::ActorLineCheck (983A6E80) by hand, and a test in front of UStaticMesh::LineCheck (984B71B0).
 *
 * The original walks the cells of the search one by one, for a line with extent through the whole box around it, and asks each actor there. For a static
 * mesh the question is dear: it makes the matrix of the actor each time, and for a line with extent first a table with an entry for each triangle, up to 7 ms
 * for a large mesh, before it looks whether the line comes near at all. Here the box around the actor is remembered, and a line that
 * passes it by is answered at once.
 *
 * With LINE_CHECK_CHECK defined the original does the work, and what this file would have said is compared. */
#include "shim.h"

void __real_sub_983A6E80(void);
void __wrap_sub_983A6E80(void);
void __real_sub_984B71B0(void);
void __wrap_sub_984B71B0(void);

#define ROUND 0x9869AF94u                   /* as in line_checks.c */
#define X_KEYS 0x9869AF98u
#define Y_KEYS 0x986AAF98u
#define Z_KEYS 0x986BAF98u
#define ACTOR_ROUND 0xCCu
#define PUSH_BYTES 0x9886B388u              /* imports of Engine: FMemStack::PushBytes, FVector::SafeNormal */
#define SAFE_NORMAL 0x9886B220u
#define ACTOR_OWNER 0x74u
#define ACTOR_BLOCKS 0x1C4u                 /* bits: 20 lines without extent, 40 with; 100 the mesh is not asked, but its cylinder */
#define SHOULD_TRACE 0xB0u                  /* AActor's functions, and those of a primitive */
#define PRIMITIVE 0xB4u
#define LINE_CHECK 0x6Cu
#define COLLISION_BOX 0x78u

typedef struct { uint32_t next, actor; float place[3], normal[3]; uint32_t primitive; float time; uint32_t item, material; } answer;
typedef struct { float end[3], start[3], extent[3]; } line;

static int32_t cell(float v)
{
    const float f = (float)(((double)v + 262144.0) * 0.00390625);
    const int32_t i = (int32_t)floor((double)f + 0.5);
    return i < 0 ? 0 : i < 0x3FFF ? i : 0x3FFF;
}

typedef struct { uint32_t search, memory, more, flags, source, found; const line *l; } question;

/* The actors of one cell; 1 if the first answer was enough. */
static int ask(question *q, int32_t x, int32_t y, int32_t z)
{
    const uint32_t key = ((((uint32_t)z << 10) + (uint32_t)y) << 10) + (uint32_t)x;
    const uint32_t list = MEM32(X_KEYS + 4 * (uint32_t)x) ^ MEM32(Y_KEYS + 4 * (uint32_t)y) ^ MEM32(Z_KEYS + 4 * (uint32_t)z);
    const int wide = q->l->extent[0] != 0.0f || q->l->extent[1] != 0.0f || q->l->extent[2] != 0.0f;
    for (uint32_t link = MEM32(q->search + 4 + 4 * list); link; link = MEM32(link + 4)) {
        const uint32_t actor = MEM32(link);
        if (MEM32(link + 8) != key || MEM32(actor + ACTOR_ROUND) == MEM32(ROUND)) continue;
        MEM32(actor + ACTOR_ROUND) = MEM32(ROUND);
        if (wide ? !(MEM32(actor + ACTOR_BLOCKS) & 0x40) : !(MEM32(actor + ACTOR_BLOCKS) & 0x20) && !((q->flags & 0x100) && (MEM8(actor + 0x19C) & 2))) continue;
        uint32_t owner = q->source;
        while (owner && owner != actor) owner = MEM32(owner + ACTOR_OWNER);
        if (owner) continue;
        const uint32_t who[2] = {q->source, q->flags};
        g_ecx = actor;
        if (!guest_call(MEM32(MEM32(actor) + SHOULD_TRACE), 2, who, 1)) continue;
        g_ecx = actor;
        const uint32_t primitive = guest_call(MEM32(MEM32(actor) + PRIMITIVE), 0, NULL, 1);
        answer a = {.item = 0xFFFFFFFFu};
        uint32_t words[13] = {ADDRESS(&a), actor};
        memcpy(words + 2, q->l, sizeof(line));
        words[11] = q->more; words[12] = q->flags;
        g_ecx = primitive;
        if (guest_call(MEM32(MEM32(primitive) + LINE_CHECK), 13, words, 1)) continue;
        const uint32_t piece[2] = {sizeof a, 8};
        g_ecx = q->memory;
        const uint32_t to = guest_call(MEM32(PUSH_BYTES), 2, piece, 1);
        a.next = q->found;
        memcpy(GPTR(to), &a, sizeof a);
        q->found = to;
        if (q->flags & 0x200) return 1;
    }
    return 0;
}

/* How far it is to the next wall of the cells along one axis */
static float to_wall(int32_t at, float direction, float from)
{
    if (direction == 0.0f) return 256000.0f;
    const float side = (direction > 0.0f ? (float)at + 0.5f : (float)at - 0.5f) * 256.0f;
    const float place = (float)((double)side - 262144.0);
    return (float)(((double)place - from) / direction);
}

static uint32_t met(uint32_t search, const uint32_t *arguments)
{
    line l;
    memcpy(&l, arguments + 1, sizeof l);
    question q = {.search = search, .memory = arguments[0], .flags = arguments[10], .more = arguments[11], .source = arguments[12], .l = &l};
    ++MEM32(ROUND);
    if (l.extent[0] == 0.0f && l.extent[1] == 0.0f && l.extent[2] == 0.0f) {
        float way[3] = {l.end[0] - l.start[0], l.end[1] - l.start[1], l.end[2] - l.start[2]}, unit[3];
        const uint32_t result = ADDRESS(unit);
        g_ecx = ADDRESS(way);
        guest_call(MEM32(SAFE_NORMAL), 1, &result, 1);
        int32_t at[3], last[3];
        for (int i = 0; i < 3; ++i) { at[i] = cell(l.start[i]); last[i] = cell(l.end[i]); }
        for (;;) {
            if (ask(&q, at[0], at[1], at[2])) break;
            if (q.found && (q.flags & 0x400)) {     /* only the nearest is wanted: enough if it lies in this cell */
                const float *place = (const float *)GPTR(q.found + 8);
                if (cell(place[0]) == at[0] && cell(place[1]) == at[1] && cell(place[2]) == at[2]) break;
            }
            if (at[0] == last[0] && at[1] == last[1] && at[2] == last[2]) break;
            const float x = to_wall(at[0], unit[0], l.start[0]), y = to_wall(at[1], unit[1], l.start[1]), z = to_wall(at[2], unit[2], l.start[2]);
            const int axis = y >= x && z >= x ? 0 : x >= y && z >= y ? 1 : 2;
            at[axis] += 0.0f > unit[axis] ? -1 : 1;
            if ((uint32_t)at[axis] > 0x3FFFu) break;
        }
        return q.found;
    }
    int32_t from[3], to[3];
    for (int i = 0; i < 3; ++i) {
        const float low = l.start[i] < l.end[i] ? l.start[i] : l.end[i], high = l.start[i] > l.end[i] ? l.start[i] : l.end[i];
        from[i] = cell(low - l.extent[i]);
        to[i] = cell(high + l.extent[i]);
    }
    for (int32_t x = from[0]; x <= to[0]; ++x) for (int32_t y = from[1]; y <= to[1]; ++y) for (int32_t z = from[2]; z <= to[2]; ++z)
        if (ask(&q, x, y, z)) return q.found;
    return q.found;
}

#ifdef LINE_CHECK_CHECK
static void verdict(const char *what, int same, uint32_t *compared, uint32_t *wrong, uint32_t every)
{
    if (!same && ++*wrong <= 5) host_log("LINE %s differs\n", what);
    if (!(++*compared % every)) host_log("LINE CHECK %s: %u compared, %u wrong\n", what, (unsigned)*compared, (unsigned)*wrong);
}
#endif

/* (memory, end, start, extent, flags, more flags, source); the search in ecx */
void __wrap_sub_983A6E80(void)
{
    const uint32_t search = g_ecx, esp = g_esp + 4 + 0x34;
    uint32_t arguments[13];
    memcpy(arguments, GPTR(g_esp + 4), sizeof arguments);
#ifdef LINE_CHECK_CHECK
    static uint32_t compared[2], wrong[2];
    static answer mine[256];
    uint32_t n = 0;
    g_esp -= 0x100;
    for (uint32_t a = met(search, arguments); a && n < 256; a = MEM32(a)) memcpy(mine + n++, GPTR(a), sizeof *mine);
    g_esp += 0x100;
    g_ecx = search;
    __real_sub_983A6E80();
    uint32_t k = 0, a = g_eax;
    int same = 1;
    for (; a && k < n; a = MEM32(a), ++k) same &= !memcmp(&mine[k].actor, GPTR(a + 4), sizeof *mine - 4);
    const int wide = MEMF(ADDRESS(arguments + 7)) != 0.0f || MEMF(ADDRESS(arguments + 8)) != 0.0f || MEMF(ADDRESS(arguments + 9)) != 0.0f;
    verdict(wide ? "ACTORS, WIDE" : "ACTORS, THIN", same && !a && k == n && g_esp == esp, &compared[wide], &wrong[wide], 2000);
#else
    g_eax = met(search, arguments);
    g_esp = esp;
#endif
}

/* ------------------------------------------------------------ static meshes */
/* What the box follows from: place and turn, size and pivot of the actor, and its mesh. */
typedef struct { uint32_t actor, mesh, loads, place[6], size[7]; float low[3], high[3]; } box;
#define BOXES 2048u
static box boxes[BOXES];
#define ACTOR_PLACE 0xE0u
#define ACTOR_SIZE 0x15Cu

static const box *box_of(uint32_t actor, uint32_t mesh)
{
    box *b = &boxes[((actor >> 4) * 0x9E3779B1u) >> 21];
    if (b->actor == actor && b->mesh == mesh && b->loads == host_level_loads && !memcmp(b->place, GPTR(actor + ACTOR_PLACE), sizeof b->place) &&
        !memcmp(b->size, GPTR(actor + ACTOR_SIZE), sizeof b->size)) return b;
    float around[7];                        /* FBox: low, high, whether valid */
    const uint32_t arguments[2] = {ADDRESS(around), actor};
    g_ecx = mesh;
    guest_call(MEM32(MEM32(mesh) + COLLISION_BOX), 2, arguments, 1);
    b->actor = actor; b->mesh = mesh; b->loads = host_level_loads;
    memcpy(b->place, GPTR(actor + ACTOR_PLACE), sizeof b->place);
    memcpy(b->size, GPTR(actor + ACTOR_SIZE), sizeof b->size);
    memcpy(b->low, around, 12); memcpy(b->high, around + 3, 12);
    return b;
}

static int passes_by(const box *b, const line *l)
{
    float first = 0.0f, last = 1.0f;
    for (int i = 0; i < 3; ++i) {
        const float margin = 2.0f + l->extent[i], low = b->low[i] - margin, high = b->high[i] + margin, from = l->start[i], to = l->end[i];
        if ((from < low && to < low) || (from > high && to > high)) return 1;
        const float way = to - from;
        if (fabsf(way) < 0.01f) continue;
        const float one = (low - from) / way, other = (high - from) / way;
        const float in = one < other ? one : other, out = one < other ? other : one;
        if (in > first) first = in;
        if (out < last) last = out;
        if (first > last) return 1;
    }
    return 0;
}

/* (result, actor, end, start, extent, more flags, flags); the mesh in ecx; 0 if hit */
void __wrap_sub_984B71B0(void)
{
    const uint32_t mesh = g_ecx, actor = ARG(1);
    if (!actor || (MEM32(actor + ACTOR_BLOCKS) & 0x100)) { __real_sub_984B71B0(); return; }
    const uint32_t result = ARG(0), esp = g_esp;
    line l;
    memcpy(&l, GPTR(g_esp + 12), sizeof l);
    g_esp -= 0x100;
    const int by = passes_by(box_of(actor, mesh), &l);
    g_esp = esp;
    g_ecx = mesh;
#ifdef LINE_CHECK_CHECK
    static uint32_t compared, wrong, passed;
    __real_sub_984B71B0();
    passed += (uint32_t)by;
    verdict("MESH", !(by && !g_eax), &compared, &wrong, 5000);
    if (!(compared % 5000)) host_log("LINE CHECK MESH: %u of them pass by\n", (unsigned)passed);
    (void)result;
#else
    if (!by) { __real_sub_984B71B0(); return; }
    MEMF(result + 0x24) = 1.0f;
    g_eax = 1;
    g_esp = esp + 4 + 0x34;
#endif
}

/* The table of a mesh's triangles and corners, for lines with extent (984B5280; the engine's cache keeps it for a while). The original marks each entry as empty, one or two words in
 * 24 or 16 bytes, and each waits for memory. All at once is much faster; what else is in an entry is only read once it is filled. ESI is the table, EDX the entry that
 * comes next. */
extern int fights_as_before;                /* line_checks.c */
void mesh_triangles(void);
void mesh_triangles(void)
{
    const uint32_t count = MEM32(MEM32(g_esi + 4) + 0x108);
    if (g_edx || fights_as_before || (int32_t)count <= 0) return;
    memset(GPTR(MEM32(g_esi + 0x8C)), 0, 24 * count);
    g_edx = count;
}
void mesh_corners(void);
void mesh_corners(void)
{
    const uint32_t count = MEM32(MEM32(g_esi + 4) + 0x68);
    if (g_edx || fights_as_before || (int32_t)count <= 0) return;
    memset(GPTR(MEM32(g_esi + 0x90)), 0, 16 * count);
    g_edx = count;
}
