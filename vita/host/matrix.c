/* The matrix of a turn (982F4FB0 in Engine) with the vector unit. The original is made of three products of matrices
 * (fast_view.c has those) and some forty small calls, a hundred times a frame. The same sums in the same order, so the
 * answers are the same bit for bit. The linker leads the calls here (--wrap). With MATRIX_CHECK defined, each call also
 * does the original and compares. */
#include "shim.h"
#include <arm_neon.h>
#include <string.h>

void __real_sub_982F4FB0(void);
void __wrap_sub_982F4FB0(void);

#define IDENTITY 0x9886B128u                /* Engine's imports: FMatrix::Identity, GMath */
#define MATH 0x9886B120u
#define SINES 0x8Cu

typedef struct { float32x4_t row[4]; } matrix;

static inline matrix load(uint32_t at)
{
    const float *p = (const float *)&MEM32(at);
    return (matrix){{vld1q_f32(p), vld1q_f32(p + 4), vld1q_f32(p + 8), vld1q_f32(p + 12)}};
}

static inline void store(uint32_t at, matrix m)
{
    float *p = (float *)&MEM32(at);
    for (int i = 0; i < 4; ++i) vst1q_f32(p + 4 * i, m.row[i]);
}

static inline matrix times(matrix a, matrix b)
{
    matrix r;
    for (int i = 0; i < 4; ++i) {
        float32x4_t v = vmulq_lane_f32(b.row[0], vget_low_f32(a.row[i]), 0);
        v = vmlaq_lane_f32(v, b.row[1], vget_low_f32(a.row[i]), 1);
        v = vmlaq_lane_f32(v, b.row[2], vget_high_f32(a.row[i]), 0);
        r.row[i] = vmlaq_lane_f32(v, b.row[3], vget_high_f32(a.row[i]), 1);
    }
    return r;
}

static inline float32x4_t four(float x, float y, float z, float w)
{
    const float v[4] = {x, y, z, w};
    return vld1q_f32(v);
}

static inline float sine(uint32_t math, uint32_t angle) { return MEMF(math + ((angle >> 2) & 0x3FFFu) * 4u + SINES); }

#ifdef MATRIX_CHECK
static unsigned compared, wrong;
static void check(const char *what, uint32_t result, matrix mine, uint32_t esp)
{
    float m[16];
    for (int i = 0; i < 4; ++i) vst1q_f32(m + 4 * i, mine.row[i]);
    if (memcmp(m, &MEM32(result), 64) || g_eax != result || g_esp != esp) {
        if (++wrong <= 5) host_log("MATRIX %s differs\n", what);
    }
    if (!(++compared % 50000)) host_log("MATRIX CHECK: %u compared, %u wrong\n", compared, wrong);
}
#endif

/* result in ecx; pitch, yaw, roll */
void __wrap_sub_982F4FB0(void)
{
    const uint32_t result = g_ecx, esp = g_esp + 4 + 0xC, math = MEM32(MATH);
    const uint32_t pitch = MEM32(g_esp + 4), yaw = MEM32(g_esp + 8), roll = MEM32(g_esp + 12);
    const float sp = sine(math, pitch), cp = sine(math, pitch + 0x4000u), sy = sine(math, yaw), cy = sine(math, yaw + 0x4000u),
                sr = sine(math, roll), cr = sine(math, roll + 0x4000u);
    const float32x4_t last = four(0, 0, 0, 1);
    const matrix rolled = {{four(1, 0, 0, 0), four(0, cr, -sr, 0), four(0, sr, cr, 0), last}};
    const matrix pitched = {{four(cp, 0, sp, 0), four(0, 1, 0, 0), four(-sp, 0, cp, 0), last}};
    const matrix turned = {{four(cy, sy, 0, 0), four(-sy, cy, 0, 0), four(0, 0, 1, 0), last}};
    const matrix m = times(times(times(load(MEM32(IDENTITY)), rolled), pitched), turned);
#ifdef MATRIX_CHECK
    __real_sub_982F4FB0();
    check("turn", result, m, esp);
#else
    store(result, m);
    g_eax = result;
    g_esp = esp;
#endif
}
