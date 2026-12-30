/* A line with extent against the triangles of a static mesh: FSweptBoxCollisionCheck's walk of the tree (984B6380), the test of a triangle (984B4850) and
 * what they call, by hand. Same operations in the same order as the original.
 *
 * The original keeps the triangles and corners it has turned into the world in a table, but for an actor that is not bStatic it marks none of them as done, since the actor
 * could have moved: each triangle is made again for each check, its corners twice. A person looking for a way past a wrecked car asks some 500 times in one frame. Here
 * what was made for such actors is kept beside the table, for as long as their matrix stays the same.
 *
 * With LINE_CHECK_CHECK defined the original does the work too, on an empty table, and both answers are compared. */
#include "shim.h"
#include "objects.h"

void __real_sub_984B6380(void);
void __wrap_sub_984B6380(void);

int mesh_checks_as_before;                  /* do trial 19 */

#define DEFAULT_OBJECT 0x9886B208u          /* import of Engine: UClass::GetDefaultObject */
#define MATERIAL_CLASS 0x986FD6C8u
#define AS_MATERIAL 0x98228D50u             /* a cast, which leaves the object in eax */
#define GET_SKIN 0x98u                      /* AActor's function */

typedef struct { float x, y, z; } place;
typedef struct { place n; float w; } plane;
typedef struct { uint32_t done; plane p; uint32_t round; } triangle;                /* the table's entries */
typedef struct { uint32_t done; place at; } corner;
typedef struct { uint32_t actor, mesh; float world[16], local[16], turned; uint32_t triangles, corners, round; } table;
typedef struct { plane p; uint32_t unused[12], corner[3], material; } mesh_triangle;
typedef struct { place at; uint32_t unused[3]; } vertex;
typedef struct { uint32_t triangle, same, side[2]; place low, high; uint32_t valid; } node;
typedef struct { uint32_t next, actor; place at, normal; uint32_t primitive; float time; uint32_t item, material; } answer;
/* the original's object */
typedef struct {
    uint32_t result, actor, mesh; place end, extent, local_end, local_extent; float unused; uint32_t item, table;
    place start, stop, from, to, way, one;
} check;
_Static_assert(sizeof(triangle) == 24 && sizeof(corner) == 16 && sizeof(table) == 0x98 && sizeof(mesh_triangle) == 0x50 && sizeof(node) == 0x2C && sizeof(answer) == 0x30 &&
               sizeof(check) == 0x90 && __builtin_offsetof(check, start) == 0x48 && __builtin_offsetof(check, table) == 0x44, "layout of the original");

typedef struct {
    const check *c;
    answer *a;
    table *t;
    const mesh_triangle *triangles;
    const node *nodes;
    const vertex *points;                   /* the mesh's corners */
    triangle *made, *rounds;                /* rounds: the engine's table, which knows what this check has looked at */
    corner *turned;
    uint32_t mark;
} walk;

/* ------------------------------------------------------------ the table */
/* What was worked out for actors that can move, the last few of them. An entry counts if its mark is that of the store, so nothing has to be emptied when the actor has moved. */
typedef struct { uint32_t actor, mesh, loads, mark, used, triangles, corners; float world[16]; triangle *made; corner *turned; } store;
static store stores[8];

static const store *store_of(const table *t)
{
    static uint32_t marks = 1, uses;
    store *oldest = &stores[0], *same = NULL;
    for (store *k = stores; k < stores + sizeof stores / sizeof *stores; ++k) {
        if (k->actor == t->actor && k->mesh == t->mesh && k->loads == host_level_loads) { same = k; break; }
        if (k->used < oldest->used) oldest = k;
    }
    if (same && !memcmp(same->world, t->world, sizeof t->world)) { same->used = ++uses; return same; }
    store *k = same ? same : oldest;
    const uint32_t triangles = MEM32(t->mesh + 0x108), corners = MEM32(t->mesh + 0x68);
    if (k->triangles < triangles || k->corners < corners) {
        free(k->made); free(k->turned);
        memset(k, 0, sizeof *k);
        k->made = calloc(triangles, sizeof(triangle));
        k->turned = calloc(corners, sizeof(corner));
        if (!k->made || !k->turned) { free(k->made); free(k->turned); memset(k, 0, sizeof *k); return NULL; }
        k->triangles = triangles; k->corners = corners;
    }
    k->actor = t->actor; k->mesh = t->mesh; k->loads = host_level_loads;
    memcpy(k->world, t->world, sizeof t->world);
    k->mark = ++marks;
    k->used = ++uses;
    return k;
}

static const place *corner_of(const walk *w, uint32_t i)
{
    corner *c = &w->turned[i];
    if (c->done != w->mark) {
        const float *m = w->t->world;
        const double x = w->points[i].at.x, y = w->points[i].at.y, z = w->points[i].at.z;
        c->at = (place){(float)(x * m[0] + y * m[4] + z * m[8] + m[12]), (float)(x * m[1] + y * m[5] + z * m[9] + m[13]), (float)(x * m[2] + y * m[6] + z * m[10] + m[14])};
        c->done = w->mark;
    }
    return &c->at;
}

/* FPlane(a, b, c) */
static plane through(const place *a, const place *b, const place *c)
{
    const float bx = b->x - a->x, by = b->y - a->y, bz = b->z - a->z, cx = c->x - a->x, cy = c->y - a->y, cz = c->z - a->z;
    const place n = {by * cz - bz * cy, bz * cx - bx * cz, bx * cy - by * cx};
    const float squared = n.x * n.x + n.y * n.y + n.z * n.z;
    plane p = {{0, 0, 0}, 0};
    if (!((double)squared < 1e-8)) {
        const float f = (float)(1.0 / (double)(float)sqrt((double)squared));
        p.n = (place){n.x * f, n.y * f, n.z * f};
    }
    p.w = p.n.y * a->y + p.n.x * a->x + p.n.z * a->z;
    return p;
}

static inline plane turned_over(plane p) { return (plane){{-p.n.x, -p.n.y, -p.n.z}, -p.w}; }

/* ------------------------------------------------------------ a triangle */
/* From when until when the box touches the triangle, seen along one axis after the other; 0 once there is no such time. */
typedef struct { place from, to, extent, normal; float in, out; } touch;

static inline float dot(const plane *p, const place *a) { return p->n.y * a->y + p->n.x * a->x + p->n.z * a->z - p->w; }
static inline float reach(const plane *p, const place *e) { return fabsf(p->n.y * e->y) + fabsf(p->n.x * e->x) + fabsf(p->n.z * e->z); }

static inline int along(touch *t, const place *normal, float r, float a, float b)
{
    if (a > b) {
        const float time = (r - a) / (b - a);
        if (time > t->in) { t->in = time; t->normal = *normal; }
    } else if (b > a) {
        const float time = (r - a) / (b - a);
        if (t->out > time) t->out = time;
    } else if (a > r && b > r) return 0;
    return t->out > t->in;
}

static int along_plane(touch *t, const plane *p) { return along(t, &p->n, reach(p, &t->extent), dot(p, &t->from), dot(p, &t->to)); }

/* The axis that is at a right angle to an edge and to one of the world's axes, turned to the outside */
static int along_edge(touch *t, const place *at, const place *edge, const place *out, float ax, float ay, float az)
{
    const place n = {ay * edge->z - az * edge->y, edge->x * az - ax * edge->z, ax * edge->y - edge->x * ay};
    const float f = (float)(1.0 / sqrt((double)(n.x * n.x + n.y * n.y + n.z * n.z)));
    plane p = {{n.x * f, n.y * f, n.z * f}, 0};
    if (0.0f > out->x * p.n.x + out->y * p.n.y + out->z * p.n.z) p.n = (place){p.n.x * -1.0f, p.n.y * -1.0f, p.n.z * -1.0f};
    p.w = p.n.y * at->y + p.n.x * at->x + p.n.z * at->z;
    return along_plane(t, &p);
}

static int meets(const walk *w, uint32_t number, touch *t)
{
    static const place side[6] = {{-1, 0, 0}, {1, 0, 0}, {0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}};
    const mesh_triangle *m = &w->triangles[number];
    triangle *made = &w->made[number & 0xFFFF];
    const int inside_out = 0.0f > w->t->turned;
    if (made->done != w->mark) {
        const mesh_triangle *own = &w->triangles[number & 0xFFFF];
        const plane p = through(corner_of(w, own->corner[2]), corner_of(w, own->corner[1]), corner_of(w, own->corner[0]));
        made->p = inside_out ? turned_over(p) : p;
        made->done = w->mark;
    }
    const plane front = made->p;
    place v[3] = {*corner_of(w, m->corner[0]), *corner_of(w, m->corner[1]), *corner_of(w, m->corner[2])};
    if (inside_out) { const place first = v[0]; v[0] = v[2]; v[2] = first; }
    place low = v[0], high = v[0];
    for (int i = 1; i < 3; ++i) {
        if (v[i].x < low.x) low.x = v[i].x;
        if (v[i].y < low.y) low.y = v[i].y;
        if (v[i].z < low.z) low.z = v[i].z;
        if (high.x < v[i].x) high.x = v[i].x;
        if (high.y < v[i].y) high.y = v[i].y;
        if (high.z < v[i].z) high.z = v[i].z;
    }
    const place *a = &t->from, *b = &t->to;
    const place e = {fabsf(t->extent.x), fabsf(t->extent.y), fabsf(t->extent.z)};
    if (!along(t, &side[0], e.x, low.x - a->x, low.x - b->x) || !along(t, &side[1], e.x, a->x - high.x, b->x - high.x) ||
        !along(t, &side[2], e.y, low.y - a->y, low.y - b->y) || !along(t, &side[3], e.y, a->y - high.y, b->y - high.y) ||
        !along(t, &side[4], e.z, low.z - a->z, low.z - b->z) || !along(t, &side[5], e.z, a->z - high.z, b->z - high.z)) return 0;
    const plane back = turned_over(front);
    if (!along_plane(t, &front) || !along_plane(t, &back)) return 0;
    for (int i = 0; i < 3; ++i) {
        const place *p = &v[i], *q = &v[i == 2 ? 0 : i + 1];
        const place edge = {q->x - p->x, q->y - p->y, q->z - p->z};
        const place out = {front.n.y * edge.z - front.n.z * edge.y, edge.x * front.n.z - front.n.x * edge.z, front.n.x * edge.y - edge.x * front.n.y};
        const int x = edge.x == 0.0f, y = edge.y == 0.0f, z = edge.z == 0.0f;
        if (!(y && z) && !along_edge(t, p, &edge, &out, 1, 0, 0)) return 0;
        if (!(x && z) && !along_edge(t, p, &edge, &out, 0, 1, 0)) return 0;
        if (!(x && y) && !along_edge(t, p, &edge, &out, 0, 0, 1)) return 0;
    }
    return 1;
}

/* ------------------------------------------------------------ the tree */
/* 984B6B40: whether the line comes into the box of a node, which is larger by the extent */
static int crosses(const node *n, const check *c)
{
    const float low[3] = {n->low.x - c->local_extent.x, n->low.y - c->local_extent.y, n->low.z - c->local_extent.z};
    const float high[3] = {c->local_extent.x + n->high.x, c->local_extent.y + n->high.y, c->local_extent.z + n->high.z};
    const float *from = &c->from.x, *way = &c->way.x, *one = &c->one.x;
    float t[3];
    int inside = 1;
    for (int i = 0; i < 3; ++i) {
        if (low[i] > from[i]) {
            if (0.0f >= way[i]) return 0;
            t[i] = (low[i] - from[i]) * one[i];
            inside = 0;
        } else if (from[i] > high[i]) {
            if (way[i] >= 0.0f) return 0;
            t[i] = (high[i] - from[i]) * one[i];
            inside = 0;
        } else t[i] = 0.0f;
    }
    if (inside) return 1;
    const float two = t[1] >= t[2] ? t[1] : t[2], first = t[0] >= two ? t[0] : two;
    if (!(first >= 0.0f) || !(1.0f >= first)) return 0;
    for (int i = 0; i < 3; ++i) {
        const float at = way[i] * first + from[i];
        if (!(at > low[i] - 0.1f) || !(high[i] + 0.1f > at)) return 0;
    }
    return 1;
}

static uint32_t material_of(const check *c, uint32_t number)
{
    g_ecx = c->actor;
    uint32_t material = guest_call(MEM32(MEM32(c->actor) + GET_SKIN), 1, &number, 1);
    if (material) return material;
    material = MEM32(MEM32(c->mesh + 0xF8) + 12 * number);
    if (material) return material;
    g_ecx = MATERIAL_CLASS;
    const uint32_t object = guest_call(MEM32(DEFAULT_OBJECT), 0, NULL, 1);
    return MEM32(guest_call(AS_MATERIAL, 1, &object, 0) + 0x2C);
}

/* How far the place that is reached by now lies from a triangle's plane */
static inline float reached(const check *c, const plane *p, float time)
{
    const place at = {c->way.x * time + c->from.x, c->way.y * time + c->from.y, c->way.z * time + c->from.z};
    return dot(p, &at);
}

static int below(const walk *w, uint32_t i)
{
    const check *c = w->c;
    int hit = 0;
    while (i != 0xFFFFFFFFu) {
        const node *n = &w->nodes[i];
        if (!crosses(n, c)) return hit;
        const mesh_triangle *m = &w->triangles[n->triangle];
        const float a = dot(&m->p, &c->from), b = dot(&m->p, &c->to), r = reach(&m->p, &c->local_extent);
        if (-r >= a && -r >= b) { i = n->side[0]; continue; }
        if (a >= r && b >= r) { i = n->side[1]; continue; }
        const int side = a >= b;
        if (below(w, n->side[side])) {
            hit = 1;
            const float d = reached(c, &m->p, w->a->time);
            if (side ? d > r : -r > d) return hit;
        }
        if (below(w, n->same)) hit = 1;
        triangle *made = &w->rounds[n->triangle];
        if (made->round != w->t->round) {
            touch t = {.from = c->start, .to = c->stop, .extent = c->extent, .out = w->a->time};
            if (meets(w, n->triangle, &t)) {
                w->a->normal = t.normal;
                w->a->time = t.in;
                w->a->item = n->triangle;
                w->a->material = material_of(c, m->material);
                hit = 1;
            }
            made->round = w->t->round;
        }
        if (hit) {
            const float d = reached(c, &m->p, w->a->time);
            if (side ? !(r >= a || r >= d) : !(a >= -r || d >= -r)) return hit;
        }
        i = n->side[1 - side];
    }
    return hit;
}

/* 0 or 1, or 2 if there was no memory */
static uint32_t walked(uint32_t object, uint32_t first)
{
    const check *c = GPTR(object);
    table *t = GPTR(c->table);
    triangle *const own = GPTR(t->triangles);
    walk w = {c, GPTR(c->result), t, GPTR(MEM32(c->mesh + 0x104)), GPTR(MEM32(c->mesh + 0x110)), GPTR(MEM32(c->mesh + 0x64)), own, own, GPTR(t->corners), 1};
    if (!(MEM32(c->actor + 0x28) & 1)) {
        const store *k = store_of(t);
        if (!k) return 2;
        w.made = k->made; w.turned = k->turned; w.mark = k->mark;
    }
    return (uint32_t)below(&w, first);
}

/* (node); the check in ecx; 1 if something was hit */
void __wrap_sub_984B6380(void)
{
    const uint32_t object = g_ecx, first = ARG(0), esp = g_esp;
#ifdef LINE_CHECK_CHECK
    static uint32_t compared, wrong, hits, moving;
    static int within;                      /* the original calls itself through here */
    if (within) { __real_sub_984B6380(); return; }
    const check *c = GPTR(object);
    table *t = GPTR(c->table);
    answer *a = GPTR(c->result);
    const answer before = *a;
    const size_t bytes = sizeof(triangle) * MEM32(c->mesh + 0x108) + sizeof(corner) * MEM32(c->mesh + 0x68);
    void *kept = malloc(bytes);
    g_esp -= 0x100;
    const uint32_t mine = walked(object, first);
    const answer said = *a;
    g_esp = esp;
    memcpy(kept, t + 1, bytes);
    memset(t + 1, 0, bytes);
    *a = before;
    g_ecx = object;
    within = 1;
    __real_sub_984B6380();
    within = 0;
    const int same = !mine == !g_eax && !memcmp(a, &said, sizeof said) && g_esp == esp + 8;
    memcpy(t + 1, kept, bytes);
    free(kept);
    hits += mine != 0;
    moving += !(MEM32(c->actor + 0x28) & 1);
    if (!same && ++wrong <= 5) host_log("LINE MESH TREE differs: hit %u and %u, time %.9g and %.9g, item %u and %u\n", (unsigned)mine, (unsigned)g_eax, (double)said.time, (double)a->time, (unsigned)said.item, (unsigned)a->item);
    if (!(++compared % 500)) host_log("LINE CHECK MESH TREE: %u compared, %u wrong, %u hit, %u at actors that can move\n", (unsigned)compared, (unsigned)wrong, (unsigned)hits, (unsigned)moving);
#else
#ifdef PHASES                               /* what the checks of both ways cost, now and then */
    static uint32_t inside, checks[2], longest[2];
    static uint64_t us[2], said;
    const int way = mesh_checks_as_before;
    if (inside) { __real_sub_984B6380(); return; }
    inside = 1;
    const uint64_t began = host_ticks_us();
#endif
    uint32_t hit = 2;
    if (!mesh_checks_as_before) {
        g_esp -= 0x100;
        hit = walked(object, first);
        g_esp = esp;
        g_ecx = object;
    }
    if (hit == 2) __real_sub_984B6380();
    else { g_eax = hit; g_esp = esp + 8; }
#ifdef PHASES
    const uint64_t now = host_ticks_us();
    inside = 0;
    us[way] += now - began;
    ++checks[way];
    if (now - began > longest[way]) longest[way] = (uint32_t)(now - began);
    if (now - said > 5000000) {
        if (said) host_log("MESH CHECKS new %u, %.0f us each, at most %u; as before %u, %.0f us each, at most %u\n", (unsigned)checks[0], (double)us[0] / (checks[0] ? checks[0] : 1), (unsigned)longest[0],
            (unsigned)checks[1], (double)us[1] / (checks[1] ? checks[1] : 1), (unsigned)longest[1]);
        said = now;
        memset(checks, 0, sizeof checks); memset(us, 0, sizeof us); memset(longest, 0, sizeof longest);
    }
#endif
#endif
}

#if defined(PHASES) || !defined(__vita__)
/* `do meshes`: small steps of a person's size about each static mesh that stops them, as someone looking for a way would try, both ways in turns; half of them with the
 * actor turned a little, if it can move. On the PC with LINE_CHECK_CHECK this compares every mesh of a level. */
void mesh_checks_measure(uint32_t level);
void mesh_checks_measure(uint32_t level)
{
#ifdef LINE_CHECK_CHECK
    enum { CHECKS = 8 };
#else
    enum { CHECKS = 32 };
#endif
    uint64_t us[2][2] = {{0}}, longest[2][2] = {{0}};
    uint32_t meshes[2] = {0}, hits[2] = {0}, seed = 1;
    for (uint32_t i = 0, n = MEM32(level + 0x30); i < n; ++i) {
        const uint32_t actor = MEM32(MEM32(level + 0x2C) + 4 * i);
        char name[64];
        if (!actor || (MEM32(actor + 0x1C4) & 0x140) != 0x40) continue;
        g_ecx = actor;
        const uint32_t primitive = guest_call(MEM32(MEM32(actor) + 0xB4), 0, NULL, 1);
        if (!primitive) continue;
        object_name(name, CLASS(primitive));
        if (strcmp(name, "StaticMesh") || (int32_t)MEM32(primitive + 0x108) <= 0) continue;
        const int moves = !(MEM32(actor + 0x28) & 1);
        float box[7];
        const uint32_t of_box[2] = {ADDRESS(box), actor};
        g_ecx = primitive;
        guest_call(MEM32(MEM32(primitive) + 0x78), 2, of_box, 1);
        ++meshes[moves];
        for (int before = 0; before < 2; ++before) {
            uint64_t spent = 0;
            seed = i + 1;
            mesh_checks_as_before = before;
            for (int k = 0; k < CHECKS; ++k) {
                answer a = {.item = 0xFFFFFFFFu, .time = 1};
                uint32_t words[13] = {ADDRESS(&a), actor};
                float *line = (float *)(words + 2);
                for (int j = 0; j < 3; ++j) {
                    seed = seed * 1103515245u + 12345u;
                    line[3 + j] = box[j] + (box[3 + j] - box[j]) * (float)(seed >> 16 & 1023) / 1023;
                    seed = seed * 1103515245u + 12345u;
                    line[j] = line[3 + j] + (float)((int)(seed >> 16 & 127) - 64);
                    line[6 + j] = j < 2 ? 28 : 72;
                }
                const uint32_t yaw = MEM32(actor + 0xF0);
                if (moves && k >= CHECKS / 2) MEM32(actor + 0xF0) = yaw + 3000;
                const uint64_t began = host_ticks_us();
                g_ecx = primitive;
                const uint32_t free = guest_call(MEM32(MEM32(primitive) + 0x6C), 13, words, 1);
                spent += host_ticks_us() - began;
                if (moves) MEM32(actor + 0xF0) = yaw;
                hits[before] += !free;
            }
            us[moves][before] += spent;
            if (spent > longest[moves][before]) longest[moves][before] = spent;
        }
    }
    mesh_checks_as_before = 0;
    for (int moves = 0; moves < 2; ++moves)
        if (meshes[moves]) host_log("MESHES that %s: %u, %u checks each, us a check: %.1f, as before %.1f; the dearest %.1f, as before %.1f; hits %u, as before %u\n", moves ? "can move" : "stay", (unsigned)meshes[moves],
            CHECKS, (double)us[moves][0] / CHECKS / meshes[moves], (double)us[moves][1] / CHECKS / meshes[moves], (double)longest[moves][0] / CHECKS, (double)longest[moves][1] / CHECKS, (unsigned)hits[0], (unsigned)hits[1]);
}
#endif
