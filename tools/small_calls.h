/* The smallest functions of Core.dll, written out where the game calls them through a pointer. tools/tune.py puts this text
 * at the head of each translated file and SMALL_... in place of the call. The game makes some 40,000 such calls a frame,
 * a third of them to an empty constructor. Same operations in the same order as the original instructions; the arguments
 * lie at esp, the object is in ecx, and what the original leaves in ecx, edx and the xmm registers means nothing to a
 * caller. vita/tests/small_calls.c compares each one with the original.
 * SMALL_x(rest) does the call, or `rest` (the original call) where the short way is not enough. */
#ifndef SMALL_CALLS_H
#define SMALL_CALLS_H

typedef struct { uint32_t w[4]; } small_four;
typedef struct __attribute__((packed, aligned(4))) { small_four f[4]; } small_sixteen;
#define SMALL_A(n) MEM32(esp + 4u * (n))
#define SMALL_F(n) MEMF(esp + 4u * (n))

#define SMALL_EMPTY(rest) do { eax = ecx; } while (0)
#define SMALL_NOTHING(rest) do { } while (0)
#define SMALL_ZERO3(rest) do { MEM32(ecx) = 0; MEM32(ecx + 4u) = 0; MEM32(ecx + 8u) = 0; eax = ecx; } while (0)
#define SMALL_COPY1(rest) do { MEM32(ecx) = SMALL_A(0); eax = ecx; esp += 4u; } while (0)
#define SMALL_STATE(rest) do { eax = MEM32(ecx + 0xCu); } while (0)
#define SMALL_SAME(rest) do { eax = MEM32(ecx) == MEM32(SMALL_A(0)); esp += 4u; } while (0)
#define SMALL_OTHER(rest) do { eax = MEM32(ecx) != MEM32(SMALL_A(0)); esp += 4u; } while (0)
/* FPlane(x, y, z, w) and FSphere(place, radius): four words from the stack */
#define SMALL_FOUR(rest) do { const uint32_t a_ = SMALL_A(0), b_ = SMALL_A(1), c_ = SMALL_A(2), d_ = SMALL_A(3); \
    MEM32(ecx) = a_; MEM32(ecx + 4u) = b_; MEM32(ecx + 8u) = c_; MEM32(ecx + 12u) = d_; eax = ecx; esp += 16u; } while (0)
/* a copy of a plane or sphere */
#define SMALL_COPY4(rest) do { const uint32_t s_ = SMALL_A(0), a_ = MEM32(s_), b_ = MEM32(s_ + 4u), c_ = MEM32(s_ + 8u), d_ = MEM32(s_ + 12u); \
    MEM32(ecx) = a_; MEM32(ecx + 4u) = b_; MEM32(ecx + 8u) = c_; MEM32(ecx + 12u) = d_; eax = ecx; esp += 4u; } while (0)
/* FPlane(place): w is 0 */
#define SMALL_COPY3(rest) do { const uint32_t s_ = SMALL_A(0), a_ = MEM32(s_), b_ = MEM32(s_ + 4u), c_ = MEM32(s_ + 8u); \
    MEM32(ecx) = a_; MEM32(ecx + 4u) = b_; MEM32(ecx + 8u) = c_; MEM32(ecx + 12u) = 0; eax = ecx; esp += 4u; } while (0)
/* FMatrix(four planes) */
#define SMALL_PLANES(rest) do { const small_sixteen m_ = *(const small_sixteen *)GPTR_SMALL(esp); \
    *(small_sixteen *)GPTR_SMALL(ecx) = m_; eax = ecx; esp += 64u; } while (0)
#define GPTR_SMALL(a) ((void *)&MEM8(a))
/* FPlane(place, normal) */
#define SMALL_THROUGH(rest) do { const uint32_t n_ = SMALL_A(3); const uint32_t a_ = MEM32(n_), b_ = MEM32(n_ + 4u), c_ = MEM32(n_ + 8u); \
    MEM32(ecx) = a_; MEM32(ecx + 4u) = b_; MEM32(ecx + 8u) = c_; \
    const float x_ = MEMF(n_) * SMALL_F(0), y_ = MEMF(n_ + 4u) * SMALL_F(1), z_ = MEMF(n_ + 8u) * SMALL_F(2); \
    MEMF(ecx + 12u) = (y_ + x_) + z_; eax = ecx; esp += 16u; } while (0)
/* a place times a number, into a new one */
#define SMALL_TIMES(rest) do { const uint32_t o_ = SMALL_A(0); const float f_ = SMALL_F(1); \
    MEMF(o_) = MEMF(ecx) * f_; MEMF(o_ + 4u) = MEMF(ecx + 4u) * f_; MEMF(o_ + 8u) = MEMF(ecx + 8u) * f_; eax = o_; esp += 8u; } while (0)
/* the middle of a box */
#define SMALL_MIDDLE(rest) do { const uint32_t o_ = SMALL_A(0); \
    const float x_ = (MEMF(ecx + 12u) + MEMF(ecx)) * 0.5f, y_ = (MEMF(ecx + 16u) + MEMF(ecx + 4u)) * 0.5f, z_ = (MEMF(ecx + 20u) + MEMF(ecx + 8u)) * 0.5f; \
    MEMF(o_) = x_; MEMF(o_ + 4u) = y_; MEMF(o_ + 8u) = z_; eax = o_; esp += 4u; } while (0)
/* UObject::IsA(class): the class of the object or one that it comes from */
static inline uint32_t small_is_a(uint32_t object, uint32_t wanted)
{
    for (uint32_t c = MEM32(object + 0x24u); c; c = MEM32(c + 0x28u)) if (c == wanted) return 1;
    return wanted == 0;
}
#define SMALL_IS_A(rest) do { eax = small_is_a(ecx, SMALL_A(0)); esp += 4u; } while (0)
/* FMemStack::PushBytes(size, alignment): when the piece is used up, the original gets a new one */
#define SMALL_PUSH(rest) do { const uint32_t size_ = SMALL_A(0), one_ = SMALL_A(1) - 1u, at_ = (MEM32(ecx) + one_) & ~one_; \
    if (at_ + size_ <= MEM32(ecx + 4u)) { MEM32(ecx) = at_ + size_; eax = at_; esp += 8u; } else { rest; } } while (0)
/* appFloor(number), the argument stays */
#define SMALL_FLOOR(rest) do { const float f_ = SMALL_F(0); \
    if (f_ > -1e9f && f_ < 1e9f) { const int32_t i_ = (int32_t)f_; eax = (uint32_t)(i_ - (f_ < (float)i_)); } else { rest; } } while (0)

/* These give a number: SMALLF_x is the number, SMALLP_x what comes off the stack. */
#define SMALLF_DISTANCE ((MEMF(SMALL_A(0) + 4u) * MEMF(ecx + 4u) + MEMF(SMALL_A(0)) * MEMF(ecx)) + MEMF(SMALL_A(0) + 8u) * MEMF(ecx + 8u) - MEMF(ecx + 12u))
#define SMALLP_DISTANCE 4u
#define SMALLF_SQUARED ((MEMF(ecx) * MEMF(ecx) + MEMF(ecx + 4u) * MEMF(ecx + 4u)) + MEMF(ecx + 8u) * MEMF(ecx + 8u))
#define SMALLP_SQUARED 0u
#define SMALLF_SINE MEMF(ecx + ((SMALL_A(0) >> 2) & 0x3FFFu) * 4u + 0x8Cu)
#define SMALLP_SINE 4u
#define SMALLF_COSINE MEMF(ecx + (((SMALL_A(0) + 0x4000u) >> 2) & 0x3FFFu) * 4u + 0x8Cu)
#define SMALLP_COSINE 4u
/* into the two C variables that hold the top of the x87 stack, or onto the real one */
#define SMALL_NUMBER(x, s, i) do { const float r_ = SMALLF_##x; esp += SMALLP_##x; (s) = (double)r_; (i) = 0; } while (0)
#define SMALL_PUSHED(x) do { const float r_ = SMALLF_##x; esp += SMALLP_##x; fp_push((double)r_); } while (0)

/* rep movsd and rep movsb, that is, every copy of memory: the translation goes word by word. A longer copy between places
 * that do not overlap is one memcpy; the loop after it does the others. */
static inline int copied_at_once(uint32_t to, uint32_t from, uint32_t bytes)
{
    if ((to > from ? to - from : from - to) < bytes) return 0;
    memcpy(GPTR_SMALL(to), GPTR_SMALL(from), bytes);
    return 1;
}
#define COPY_AT_ONCE(unit) do { if (ecx * (unit) >= 32u && _df == 1 && copied_at_once(edi, esi, ecx * (unit))) { \
    esi += ecx * (unit); edi += ecx * (unit); ecx = 0; } } while (0)

#endif
