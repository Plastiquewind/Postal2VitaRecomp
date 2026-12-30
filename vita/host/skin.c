/* Moves the vertices of a skeletal mesh with its bones (98494180 in the engine): the weapon in hand, and every person.
 *
 * Translated instruction by instruction this took 2 to 3 % of a frame. The same sums in the same order with the vector
 * unit, so the answers are the same bit for bit. The linker leads the call here (--wrap). With SKIN_CHECK defined, each
 * call also does the original and compares.
 *
 * What the engine keeps:
 *   mesh +1A8  levels of detail, 11C bytes each: +0 tokens, +C source vertices, +10C size of the list of shared vertices
 *   mesh +290  for each bone, the way from the mesh at rest into the bone: a place and three rows, 30 bytes
 *   instance +B0, +B4  bones now, of the same form, and their number; +EC level of detail
 * Source vertex: place, and a normal of three times 10 bits. Token: FFFFFFFF ends the list. F.......: takes the vertex
 * from the list of shared ones, at the rest * 4 bytes. Otherwise bits 28-30 are the number of bones less one, bit 31 puts
 * the result into the shared list as well, and the low 12 bits are 6 * bone; with two bones or more the low 28 bits are
 * also its weight, and a token for each further bone follows. Then the two texture coordinates. */
#include "shim.h"
#include "later.h"
#include <arm_neon.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>

void __real_sub_98494180(void);
void __wrap_sub_98494180(void);

#define LODS 0x1A8u
#define LOD_SIZE 0x11Cu
#define LOD_VERTICES 0xCu
#define LOD_SHARED 0x10Cu
#define AT_REST 0x290u
#define BONES 0xB0u
#define BONE_COUNT 0xB4u
#define LOD_NOW 0xECu
#define KEEPS_VERTICES 0x19Cu               /* the instance wants a copy of the vertices in another order */
#define VERTEX 0x20u
#define WEIGHT_UNIT 0x31800080u             /* the engine's 1 / 2^28 as a float, a little more than that */

typedef struct { float32x4_t x, y, z, at; } matrix;     /* columns */

typedef struct { matrix *matrices; float *shared; uint32_t matrices_size, shared_size; } buffers;
static buffers of_thread[4];                /* the game's, the renderer's, the helper's, and that of world_test.c */

/* A buffer that only grows. What was in it is lost then. */
static void *room(void *old, uint32_t *size, uint32_t wanted)
{
    if (wanted <= *size) return old;
    free(old);
    *size = wanted + wanted / 2;
    void *p = memalign(16, *size);
    if (!p) { host_log("skin: no memory for %u bytes\n", (unsigned)*size); abort(); }
    return p;
}

static inline float32x4_t turned(const matrix *m, float32x4_t v)
{
    float32x4_t r = vmulq_lane_f32(m->y, vget_low_f32(v), 1);
    r = vmlaq_lane_f32(r, m->x, vget_low_f32(v), 0);
    return vmlaq_lane_f32(r, m->z, vget_high_f32(v), 0);
}

static void prepare(buffers *mine, uint32_t mesh, const float *now, uint32_t count)
{
    const float *rest = (const float *)GPTR(MEM32(mesh + AT_REST));
    matrix *const matrices = mine->matrices = room(mine->matrices, &mine->matrices_size, count * (uint32_t)sizeof(matrix));
    for (uint32_t i = 0; i < count; ++i, now += 12, rest += 12) {
        const matrix bone = {{now[3], now[6], now[9], 0}, {now[4], now[7], now[10], 0}, {now[5], now[8], now[11], 0}, {now[0], now[1], now[2], 0}};
        const float32x4_t x = {rest[3], rest[6], rest[9], 0}, y = {rest[4], rest[7], rest[10], 0}, z = {rest[5], rest[8], rest[11], 0};
        matrices[i].x = turned(&bone, x);
        matrices[i].y = turned(&bone, y);
        matrices[i].z = turned(&bone, z);
        matrices[i].at = vaddq_f32(turned(&bone, vld1q_f32(rest)), bone.at);
    }
}

/* Returns the end of what it wrote. A vertex is written in overlapping steps: place, normal, texture coordinates. */
static uint8_t *skin(const matrix *matrices, float *shared, const uint32_t *token, const uint8_t *from, uint8_t *to)
{
    const int32x4_t shift = {0, -10, -20, 0};
    const uint32x4_t ten_bits = vdupq_n_u32(0x3FF);
    const int32x4_t middle = vdupq_n_s32(0x1FF);
    const float32x2_t unit = vreinterpret_f32_u32(vdup_n_u32(WEIGHT_UNIT));
    float *share = shared;
    for (uint32_t t; (t = *token) != 0xFFFFFFFFu; to += VERTEX) {
        __builtin_prefetch(to + 4 * VERTEX, 1);
        __builtin_prefetch(token + 24);
        if (t >= 0xF0000000u) {
            const float *s = shared + (t & 0x0FFFFFFFu);
            vst1q_f32((float *)to, vld1q_f32(s));
            vst1q_f32((float *)(to + 12), vld1q_f32(s + 3));
            vst1_u32((uint32_t *)(to + 24), vld1_u32(token + 1));
            token += 3;
            continue;
        }
        __builtin_prefetch(from + 96);
        const float32x4_t place = vld1q_f32((const float *)from);
        const uint32x4_t bits = vdupq_n_u32(((const uint32_t *)from)[3]);
        const float32x4_t normal = vcvtq_f32_s32(vsubq_s32(vreinterpretq_s32_u32(vandq_u32(vshlq_u32(bits, shift), ten_bits)), middle));
        from += 16;
        const uint32_t bones = (t >> 28) & 7u;          /* after the first */
        const matrix *m = &matrices[(t & 0xFFFu) / 6u];
        float32x4_t p = vaddq_f32(turned(m, place), m->at), n = turned(m, normal);
        if (bones) {
            float32x2_t weight = vmul_f32(vcvt_f32_u32(vdup_n_u32(t & 0x0FFFFFFFu)), unit);
            p = vmulq_lane_f32(p, weight, 0);
            n = vmulq_lane_f32(n, weight, 0);
            for (uint32_t i = 1; i <= bones; ++i) {
                const uint32_t next = token[i];
                m = &matrices[(next & 0xFFFu) / 6u];
                weight = vmul_f32(vcvt_f32_u32(vdup_n_u32(next & 0x0FFFFFFFu)), unit);
                p = vmlaq_lane_f32(p, vaddq_f32(turned(m, place), m->at), weight, 0);
                n = vmlaq_lane_f32(n, turned(m, normal), weight, 0);
            }
        }
        token += bones + 1;
        vst1q_f32((float *)to, p);
        vst1q_f32((float *)(to + 12), n);
        vst1_u32((uint32_t *)(to + 24), vld1_u32(token));
        token += 2;
        if (t >> 31) {
            vst1q_f32(share, p);
            vst1q_f32(share + 3, n);
            share += 6;
        }
    }
    return to;
}

static uint8_t *skin_with(buffers *mine, uint32_t lod, uint32_t mesh, const float *bones, uint32_t count, uint8_t *to)
{
    mine->shared = room(mine->shared, &mine->shared_size, MEM32(lod + LOD_SHARED) * 24u + 32u);
    prepare(mine, mesh, bones, count);
    return skin(mine->matrices, mine->shared, (const uint32_t *)GPTR(MEM32(lod)), (const uint8_t *)GPTR(MEM32(lod + LOD_VERTICES)), to);
}
uint32_t skin_lod(uint32_t mesh, uint32_t instance) { return MEM32(mesh + LODS) + MEM32(instance + LOD_NOW) * LOD_SIZE; }
uint32_t skin_bones(uint32_t instance) { return MEM32(instance + BONE_COUNT); }
uint32_t skin_keeps(uint32_t instance) { return MEM32(instance + KEEPS_VERTICES); }
void skin_later(int who, uint32_t lod, uint32_t mesh, const float *bones, uint32_t count, uint8_t *to) { skin_with(&of_thread[who], lod, mesh, bones, count, to); }
static uint8_t *skin_mesh(uint32_t mesh, uint32_t instance, uint8_t *to)
{
    return skin_with(&of_thread[0], skin_lod(mesh, instance), mesh, (const float *)GPTR(MEM32(instance + BONES)), skin_bones(instance), to);
}

/* (mesh, instance, where to), arguments left to the caller */
void __wrap_sub_98494180(void)
{
    const uint32_t mesh = MEM32(g_esp + 4), instance = MEM32(g_esp + 8), to = MEM32(g_esp + 12);
#ifdef SKIN_CHECK
    static uint8_t ours[VERTEX * 65536];
    static uint32_t calls, keeping, vertices, wrong;
    const uint32_t size = (uint32_t)(skin_mesh(mesh, instance, ours) - ours);
    ++calls;
    keeping += MEM32(instance + KEEPS_VERTICES) != 0;
    vertices += size / VERTEX;
    __real_sub_98494180();
    for (uint32_t i = 0; i < size; i += VERTEX) {
        const uint32_t *a = (const uint32_t *)(ours + i), *b = (const uint32_t *)GPTR(to + i);
        if (!memcmp(a, b, VERTEX) || ++wrong > 5) continue;
        for (int k = 0; k < 8; ++k)
            if (a[k] != b[k]) host_log("CHECK skin: vertex %u number %d is %08X, not %08X\n", (unsigned)(i / VERTEX), k, (unsigned)a[k], (unsigned)b[k]);
    }
    if (!(calls & 0xFF)) host_log("CHECK skin: %u meshes (%u keep vertices), %u vertices, %u wrong\n", (unsigned)calls, (unsigned)keeping, (unsigned)vertices, (unsigned)wrong);
#else
    if (MEM32(instance + KEEPS_VERTICES)) { __real_sub_98494180(); return; }
    skin_mesh(mesh, instance, (uint8_t *)GPTR(to));
    g_esp += 4;
#endif
}
