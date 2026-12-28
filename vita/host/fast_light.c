/* The light on the vertices of a static mesh (9846DAB0 in Engine), done when a thing is drawn for the first time after a level is loaded.
 *
 * For each light that shines on the thing, the original brings every vertex and its normal into the world again, also those that
 * the light does not reach, through some twenty small functions. In library1 that was 2.66 million times for 55,000 vertices.
 * Here each vertex is brought into the world once, when the first light reaches it. The sums and their order are the original's,
 * so the colours are the same bit for bit. The linker leads the call here (--wrap). With P2_SCENE_CHECK_BUILD the
 * original does the work too, and the two are compared.
 *
 * What the engine keeps:
 *   mesh +64, +68   vertices of 18 bytes (place, normal) and their number; +80 colours of the vertices; +128 whether these count
 *   lights +28, +2C for each light 14 bytes: the light, +4 a bit for each vertex it reaches, +10 whether it was used; +38, +3C colours
 *   light +D0       its data: the actor, +4 colour, +14 place, +20 direction, +2C radius, +30 and +34 whether it changes
 *   actor +1CA      kind of light, +1DA width of its cone */
#include "shim.h"

void __real_sub_9846DAB0(void);
void __wrap_sub_9846DAB0(void);

#define LIGHT_SIZE 20u
#define VERTEX_SIZE 24u
enum { CYLINDER = 0x11, SPOTLIGHT = 0xC, STATIC_SPOT = 8, NON_INCIDENCE = 0xD, SUNLIGHT = 0x14 };

typedef struct { float x, y, z; } vector;
typedef struct { vector place, normal; } in_world;
typedef struct { uint32_t kind; float cone, sharpness; vector colour, place, direction; float radius; } light;

static in_world *vertices;
static uint8_t *known;
static uint32_t vertices_room;

static inline vector vector_at(uint32_t at) { return (vector){MEMF(at), MEMF(at + 4), MEMF(at + 8)}; }

/* Core's x87 sums, which the translation does as doubles */
static inline vector turned(const float *m, vector v, double w)
{
    vector r;
    float *out = &r.x;
    for (int i = 0; i < 3; ++i)
        out[i] = (float)((((double)v.x * m[i] + (double)v.y * m[4 + i]) + (double)v.z * m[8 + i]) + w * m[12 + i]);
    return r;
}

/* A root or a quotient of floats, computed as a double and then rounded, is the one that floats give. */
static inline vector unit(vector v)
{
    const float square = (v.x * v.x + v.y * v.y) + v.z * v.z;
    if (1e-8 > (double)square) return (vector){0, 0, 0};
    const float length = sqrtf(square), scale = 1.0f / length;
    return (vector){v.x * scale, v.y * scale, v.z * scale};
}

/* How much the usual light gives: less with the distance, and with the angle to the surface. */
static inline float falling(float toward, float distance, float radius)
{
    const float part = distance / radius;
    return fabsf(toward / radius) * (((part * 2.0f * part * part - part * 3.0f * part) + 1.0f) / part) * 2.0f;
}

/* 9846C6C0, without the two kinds that no level has on its things (known_kinds) */
static float strength(const light *l, const in_world *at)
{
    const vector n = at->normal;
    if (l->kind == SUNLIGHT) {
        const float along = (l->direction.y * n.y + n.x * l->direction.x) + l->direction.z * n.z;
        return 0.0f > along ? along * -2.0f : 0.0f;
    }
    const vector to = {l->place.x - at->place.x, l->place.y - at->place.y, l->place.z - at->place.z};
    const float square = (to.x * to.x + to.y * to.y) + to.z * to.z, distance = sqrtf(square);
    const float toward = (to.y * n.y + to.x * n.x) + to.z * n.z;
    if (!(toward > 0.0f)) return 0.0f;
    if (l->radius < distance) return 0.0f;
    const float whole = falling(toward, distance, l->radius);
    if (l->kind != SPOTLIGHT && l->kind != STATIC_SPOT) return whole;
    if (!(whole > 0.0f)) return 0.0f;
    const float along = (l->direction.y * -to.y + l->direction.x * -to.x) + l->direction.z * -to.z;
    if (!(along > 0.0f) || !(along * along > l->cone * l->cone * square)) return 0.0f;
    const float inside = along * l->sharpness / distance - l->sharpness * l->cone;
    return inside * inside * whole;
}

static inline uint32_t shade(float x)
{
    const float v = x * 255.0f;
    return v >= 255.0f ? 255u : v > 0.0f ? (uint32_t)v : 0u;
}

static inline uint8_t more(uint8_t was, uint32_t add)
{
    const uint32_t sum = was + add;
    return (uint8_t)(sum > 255 ? 255 : sum);
}

static int known_kinds(uint32_t lights, uint32_t many)
{
    for (uint32_t i = 0; i < many; ++i) {
        const uint32_t actor = MEM32(MEM32(lights + 0x28) + i * LIGHT_SIZE), data = actor ? MEM32(actor + 0xD0) : 0;
        const uint32_t kind = data ? MEM8(MEM32(data) + 0x1CA) : 0;
        if (kind == CYLINDER || kind == NON_INCIDENCE) return 0;
    }
    return 1;
}

static int room(uint32_t count)
{
    if (count <= vertices_room) return 1;
    free(vertices); free(known);
    vertices_room = count + count / 2;
    vertices = malloc(vertices_room * sizeof *vertices);
    known = malloc(vertices_room);
    if (vertices && known) return 1;
    free(vertices); free(known);
    vertices = NULL; known = NULL; vertices_room = 0;
    return 0;
}

/* Puts the colours into out, 4 bytes each, and into used whether each light was used. */
static void colours(uint32_t mesh, uint32_t lights, uint32_t view, uint8_t *out, uint8_t *used)
{
    const uint32_t count = MEM32(mesh + 0x68), first = MEM32(mesh + 0x64), many = MEM32(lights + 0x2C);
    float matrix[16];
    memcpy(matrix, GPTR(view + 4), sizeof matrix);
    memset(out, 0, 4 * (size_t)count);
    memset(known, 0, count);
    for (uint32_t i = 0; i < many; ++i) {
        const uint32_t entry = MEM32(lights + 0x28) + i * LIGHT_SIZE, actor = MEM32(entry), data = actor ? MEM32(actor + 0xD0) : 0;
        used[i] = data && !MEM32(data + 0x34) && !MEM32(data + 0x30);
        if (!used[i]) continue;
        const uint32_t owner = MEM32(data);
        light l = {.kind = MEM8(owner + 0x1CA), .place = vector_at(data + 0x14), .direction = vector_at(data + 0x20), .radius = MEMF(data + 0x2C),
                   .colour = {MEMF(data + 4) * 0.5f, MEMF(data + 8) * 0.5f, MEMF(data + 12) * 0.5f}};
        l.cone = (float)(1.0 - (double)MEM8(owner + 0x1DA) * (1.0 / 256.0));
        l.sharpness = (float)(1.0 / (1.0 - (double)l.cone));
        const uint8_t *reached = MEM32(entry + 8) ? (const uint8_t *)GPTR(MEM32(entry + 4)) : NULL;
        for (uint32_t byte = 0; reached && byte < (count + 7) / 8; ++byte)
            for (uint32_t left = reached[byte]; left; left &= left - 1) {
                const uint32_t v = byte * 8 + (uint32_t)__builtin_ctz(left);
                if (v >= count) break;
                if (!known[v]) {
                    const uint32_t at = first + v * VERTEX_SIZE;
                    known[v] = 1;
                    vertices[v].place = turned(matrix, vector_at(at), 1.0);
                    vertices[v].normal = unit(turned(matrix, vector_at(at + 12), 0.0));
                }
                const float s = strength(&l, &vertices[v]);
                uint8_t *c = out + 4 * v;
                c[0] = more(c[0], shade(l.colour.z * s));
                c[1] = more(c[1], shade(l.colour.y * s));
                c[2] = more(c[2], shade(l.colour.x * s));
            }
    }
    const uint8_t *own = (const uint8_t *)GPTR(MEM32(mesh + 0x80));
    const uint32_t times = MEM32(mesh + 0x128);
    for (uint32_t v = 0; v < count; ++v, out += 4, own += 4) {
        if (times) for (int i = 0; i < 3; ++i) out[i] = (uint8_t)(own[i] * out[i] / 255u);
        out[3] = own[3];
    }
}

/* mesh, its lights, where it is */
void __wrap_sub_9846DAB0(void)
{
    const uint32_t mesh = ARG(0), lights = ARG(1), view = ARG(2), count = MEM32(mesh + 0x68), many = MEM32(lights + 0x2C);
    if ((int32_t)count <= 0 || MEM32(lights + 0x3C) != count || (int32_t)many < 0 || many > 4096 || !known_kinds(lights, many) || !room(count)) { __real_sub_9846DAB0(); return; }
    static uint8_t used[4096];
#ifdef P2_SCENE_CHECK_BUILD
    static unsigned things, compared, reached, wrong;
    uint8_t *mine = malloc(4 * (size_t)count);
    if (!mine) abort();
    colours(mesh, lights, view, mine, used);
    __real_sub_9846DAB0();
    const uint8_t *theirs = (const uint8_t *)GPTR(MEM32(lights + 0x38));
    for (uint32_t v = 0; v < count; ++v) { wrong += memcmp(mine + 4 * v, theirs + 4 * v, 4) != 0; reached += known[v]; }
    for (uint32_t i = 0; i < many; ++i) {
        const uint32_t entry = MEM32(lights + 0x28) + i * LIGHT_SIZE;
        wrong += used[i] != MEM32(entry + 0x10);
        if (used[i]) { static uint32_t kinds[8]; const uint32_t k = MEM8(MEM32(MEM32(MEM32(entry) + 0xD0)) + 0x1CA);
            if (!(kinds[k >> 5] >> (k & 31) & 1)) { kinds[k >> 5] |= 1u << (k & 31); host_log("CHECK light: kind %u\n", (unsigned)k); } }
    }
    free(mine);
    compared += count;
    if (!(++things % 50) || wrong) host_log("CHECK light: %u things, %u vertices, %u in reach of a light, %u wrong\n", things, compared, reached, wrong);
#else
    colours(mesh, lights, view, (uint8_t *)GPTR(MEM32(lights + 0x38)), used);
    for (uint32_t i = 0; i < many; ++i) MEM32(MEM32(lights + 0x28) + i * LIGHT_SIZE + 0x10) = used[i];
    ++MEM32(lights + 0x4C);
    g_esp += 4;
#endif
}
