/* Compares tools/small_calls.h with the original functions of Core.dll, on random numbers (the step `small` in scenario.c). */
#include "shim.h"
#include "objects.h"
#include "../../tools/small_calls.h"

static struct { uint32_t object[24], stack[24], out[8], source[8]; } now, before, ours;
static uint32_t seed = 12345;
static uint32_t next(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }

/* Mostly numbers as in the game, some of any kind: tiny, huge, infinite, not a number. */
static uint32_t number(void)
{
    const uint32_t r = next();
    if (!(r & 15)) return next();
    if (!(r & 0xF0)) return (r & 0x100) ? 0 : 0x80000000u;
    const float f = (float)((int32_t)next() >> (r >> 27)) * 0.001f;
    uint32_t bits;
    memcpy(&bits, &f, 4);
    return bits;
}

enum { PLAIN, POINTER, OUT, STATE_CALL, PUSHES };
static uint32_t wrong_all, checked_all;

#define SMALL_TEST_PREPARE(kind) \
    for (unsigned i = 0; i < sizeof now / 4; ++i) ((uint32_t *)&now)[i] = number(); \
    if (kind == POINTER) now.stack[0] = ADDRESS(now.source); \
    if (kind == OUT) now.stack[0] = ADDRESS(now.out); \
    if (kind == PUSHES) { now.stack[0] = next() & 0xFFFF; now.stack[1] = 1u << (next() & 4); now.object[0] = 0x100000 + (next() & 0xFFFFF); now.object[1] = now.object[0] + 0x20000; }

static void verdict(const char *name, uint32_t mine, uint32_t original, uint32_t *wrong)
{
    ++checked_all;
    if (mine == original && !memcmp(&ours, &now, sizeof now)) return;
    ++wrong_all;
    if (++*wrong > 3) return;
    host_log("SMALL %s: gives %08X, not %08X\n", name, (unsigned)mine, (unsigned)original);
    for (unsigned i = 0; i < sizeof now / 4; ++i)
        if (((uint32_t *)&ours)[i] != ((uint32_t *)&now)[i])
            host_log("SMALL   word %u: %08X, not %08X\n", i, (unsigned)((uint32_t *)&ours)[i], (unsigned)((uint32_t *)&now)[i]);
}

/* what, address of the original, number of its arguments, how they are made, bytes that it takes off the stack */
#define TEST(what, va, count, kind, pops) do { uint32_t wrong = 0; \
    for (int round = 0; round < 40000; ++round) { \
        SMALL_TEST_PREPARE(kind) \
        if (strcmp(#what, "SAME") == 0 && (round & 1)) now.object[0] = now.source[0]; \
        if (strcmp(#what, "OTHER") == 0 && (round & 1)) now.object[0] = now.source[0]; \
        before = now; \
        uint32_t eax = 0, ecx = ADDRESS(now.object), esp = ADDRESS(now.stack); int full = 0; \
        SMALL_##what(full = 1); \
        if (full) continue; \
        if (esp != ADDRESS(now.stack) + (pops)) { host_log("SMALL " #what ": wrong stack\n"); ++wrong_all; } \
        ours = now; now = before; g_ecx = ADDRESS(now.object); \
        verdict(#what, eax, guest_call(va, count, now.stack, (pops) != 0), &wrong); \
    } } while (0)

#define TEST_NUMBER(what, va, count, kind, that) do { uint32_t wrong = 0; \
    for (int round = 0; round < 40000; ++round) { \
        SMALL_TEST_PREPARE(kind) \
        before = now; \
        uint32_t ecx = (that) ? (that) : ADDRESS(now.object), esp = ADDRESS(now.stack), mine, original; double number_; int64_t whole_; \
        if (that) now.stack[0] = before.stack[0] = next(); \
        SMALL_NUMBER(what, number_, whole_); (void)whole_; \
        const float f = (float)number_; memcpy(&mine, &f, 4); \
        ours = now; now = before; g_ecx = ecx; \
        guest_call(va, count, now.stack, SMALLP_##what != 0); \
        const float g = (float)fp_pop_impl(g_st, &g_fp_top); memcpy(&original, &g, 4); \
        verdict(#what, mine, original, &wrong); \
    } } while (0)

void small_calls_test(void);
void small_calls_test(void)
{
    TEST(EMPTY, 0x98015050u, 0, PLAIN, 0);
    TEST(ZERO3, 0x980128B0u, 0, PLAIN, 0);
    TEST(COPY1, 0x98013C40u, 1, PLAIN, 4);
    TEST(STATE, 0x9802D800u, 0, PLAIN, 0);
    TEST(SAME, 0x9801F770u, 1, POINTER, 4);
    TEST(OTHER, 0x9801FAE0u, 1, POINTER, 4);
    TEST(FOUR, 0x98013F20u, 4, PLAIN, 16);
    TEST(FOUR, 0x980149B0u, 4, PLAIN, 16);
    TEST(COPY4, 0x98014950u, 1, POINTER, 4);
    TEST(COPY4, 0x98013EC0u, 1, POINTER, 4);
    TEST(COPY3, 0x98013EF0u, 1, POINTER, 4);
    TEST(PLANES, 0x98013920u, 16, PLAIN, 64);
    for (int i = 0; i < 1; ++i) {
        uint32_t wrong = 0;
        for (int round = 0; round < 40000; ++round) {
            SMALL_TEST_PREPARE(PLAIN)
            now.stack[3] = ADDRESS(now.source);
            before = now;
            uint32_t eax = 0, ecx = ADDRESS(now.object), esp = ADDRESS(now.stack);
            SMALL_THROUGH();
            if (esp != ADDRESS(now.stack) + 16) host_log("SMALL THROUGH: wrong stack\n");
            ours = now; now = before; g_ecx = ADDRESS(now.object);
            verdict("THROUGH", eax, guest_call(0x98014100u, 4, now.stack, 1), &wrong);
        }
    }
    TEST(TIMES, 0x98021B90u, 2, OUT, 8);
    TEST(MIDDLE, 0x9802CAE0u, 1, OUT, 4);
    TEST(PUSH, 0x98032AD0u, 2, PUSHES, 8);
    TEST(FLOOR, 0x98039E20u, 1, PLAIN, 0);
    TEST_NUMBER(DISTANCE, 0x98032990u, 1, POINTER, 0u);
    TEST_NUMBER(SQUARED, 0x98034A10u, 0, PLAIN, 0u);
    const uint32_t math = MEM32(0x9886B120u);
    TEST_NUMBER(SINE, 0x980348B0u, 1, PLAIN, math);
    TEST_NUMBER(COSINE, 0x9802ACF0u, 1, PLAIN, math);
    uint32_t wrong = 0;
    const uint32_t list = MEM32(GOBJECTS), count = MEM32(GOBJECTS + 4);
    for (int round = 0; round < 40000; ++round) {
        const uint32_t object = MEM32(list + 4 * (next() % count)), other = MEM32(list + 4 * (next() % count));
        if (!object || !other) continue;
        const uint32_t classes[4] = {CLASS(object), MEM32(CLASS(object) + 0x28), CLASS(other), 0}, wanted = classes[round & 3];
        uint32_t eax, ecx = object, esp = ADDRESS(&wanted);
        SMALL_IS_A();
        g_ecx = object;
        ours = now;
        verdict("IS_A", eax, guest_call(0x98031200u, 1, &wanted, 1), &wrong);
    }
    host_log("SMALL CALLS CHECK: %u compared, %u wrong\n", (unsigned)checked_all, (unsigned)wrong_all);
}
