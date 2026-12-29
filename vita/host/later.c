/* Three kinds of vertices and indices are made anew for every draw: the triangles of a see-through mesh, sorted from far to near
 * (9846E130 with the sort 9846D750), the ground's indices, put together from its parts (984DAAD0), and the vertices of people
 * (9849B860, skin.c). The game's core has the most to do. So the game only notes what it takes. The helper on the
 * sound's processor begins at once, the renderer does what is not begun when it comes to that draw, and the game what is left before it waits.
 *
 * What is read then stays as it is until the end of the drawing: the arrays of a mesh, and the index lists of the ground's parts.
 * The place of the eye, the bones and the list of the parts can change, and go into the note.
 *
 * In the checking build (P2_SCENE_CHECK_BUILD) the original does it too, and second_core.c compares. */
#include "shim.h"
#include "later.h"
#include "helpers.h"
#include <malloc.h>
#include <stdlib.h>

int later_off;
#define SORTED 0x9822AC04u                  /* the methods, as the tables have them */
#define GROUND 0x98229737u
#define PEOPLE 0x98221C3Au
#define PERSON_VERTICES 0x98223A58u         /* the instance's own method, at 134 */
enum { TRIANGLES = 1, PARTS, SKIN };
#define JOBS 1024u
static uint32_t job_count;                  /* in this drawing */

uint32_t later_size(uint32_t object, uint32_t method)
{
    if (later_off || job_count == JOBS) return 0;
    if (method == SORTED) return 40;
    if (method == GROUND) return 8 + 8 * MEM32(object + 8);
    if (method == PEOPLE) {
        const uint32_t instance = MEM32(object + 8);
        if (!MEM32(object + 0x1C) || !instance || MEM32(MEM32(instance) + 0x134) != PERSON_VERTICES || skin_keeps(instance)) return 0;
        return 16 + 48 * skin_bones(instance);
    }
    return 0;
}

void later_note(uint32_t object, uint32_t method, uint32_t *note)
{
    if (method == SORTED) {
        const uint32_t mesh = MEM32(object + 4), section = MEM32(mesh + 0x54) + 20 * MEM32(object + 8);
        note[0] = TRIANGLES;
        note[1] = MEM32(mesh + 0xC4) + 2 * MEM16(section + 8);
        note[2] = MEM32(mesh + 0x64);
        note[3] = MEM16(section + 0xE);
        memcpy(note + 4, GPTR(object + 0xC), 12);
    } else if (method == GROUND) {
        const uint32_t count = MEM32(object + 8), list = MEM32(object + 4);
        note[0] = PARTS;
        note[1] = count;
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t indices = MEM32(MEM32(list + 4 * i) + 8);
            note[2 + 2 * i] = MEM32(indices + 8);
            note[3 + 2 * i] = 2 * MEM32(indices + 0xC);
        }
    } else {
        const uint32_t instance = MEM32(object + 8), count = skin_bones(instance);
        g_ecx = instance;
        const uint32_t mesh = guest_call(MEM32(MEM32(instance) + 0x90), 0, NULL, 1);
        note[0] = SKIN;
        note[1] = mesh;
        note[2] = skin_lod(mesh, instance);
        note[3] = count;
        memcpy(note + 4, GPTR(MEM32(instance + 0xB0)), 48 * count);
    }
}

/* ---------------------------------------------------------------- the work itself, for any thread */
typedef struct { float far; uint16_t corner[3], none; } triangle;
/* What the original compares: the difference, cut to a whole number. Too large a one is the smallest number, as on a PC. */
static inline int32_t before(const triangle *a, const triangle *b)
{
    const float d = a->far - b->far;
    return d < 2147483648.0f ? (int32_t)d : INT32_MIN;
}
static inline void swap(triangle *a, triangle *b) { const triangle t = *a; *a = *b; *b = t; }

/* The engine's own quicksort, step by step, since it does not keep the order of those that are equally far. */
static void sort(triangle *all, int32_t count)
{
    struct { triangle *low, *high; } stack[32], *top = stack;
    if (count < 2) return;
    top->low = all;
    top->high = all + count - 1;
    for (; top >= stack; --top) {
        triangle *low = top->low, *high = top->high;
        for (;;) {
            const int32_t here = (int32_t)(high - low) + 1;
            if (here <= 8) {
                for (; high > low; --high) {
                    triangle *most = low;
                    for (triangle *t = low + 1; t <= high; ++t) if (before(most, t) > 0) most = t;
                    swap(most, high);
                }
                break;
            }
            swap(low + here / 2, low);
            triangle *a = low, *b = high + 1;
            for (;;) {
                do ++a; while (a <= high && before(low, a) <= 0);
                do --b; while (b > low && before(low, b) >= 0);
                if (a > b) break;
                swap(a, b);
            }
            swap(low, b);
            if ((b - low) - 1 >= high - a) {
                if (low + 1 < b) { top->low = low; top->high = b - 1; ++top; }
                if (high <= a) break;
                low = a;
            } else {
                if (high > a) { top->low = a; top->high = high; ++top; }
                if (low + 1 >= b) break;
                high = b - 1;
            }
        }
    }
}

static void triangles(int who, const uint32_t *note, uint16_t *to)
{
    static struct { triangle *all; uint32_t count; } rooms[3];
    const uint16_t *from = (const uint16_t *)GPTR(note[1]);
    const uint8_t *const places = (const uint8_t *)GPTR(note[2]);
    const uint32_t count = note[3];
    if (count > rooms[who].count) {
        free(rooms[who].all);
        rooms[who].count = count + count / 2 + 64;
        rooms[who].all = memalign(64, rooms[who].count * sizeof(triangle));
        if (!rooms[who].all) { host_log("later: no memory for %u triangles\n", (unsigned)count); abort(); }
    }
    triangle *const all = rooms[who].all;
    float eye[3];
    memcpy(eye, note + 4, sizeof eye);
    for (uint32_t i = 0; i < count; ++i, from += 3) {
        float far[3];
        if (i + 8 < count) __builtin_prefetch(places + 24 * from[24]);
        for (int k = 0; k < 3; ++k) {
            const float *const p = (const float *)(const void *)(places + 24 * from[k]);
            const float x = p[0] - eye[0], y = p[1] - eye[1], z = p[2] - eye[2];
            far[k] = x * x + y * y + z * z;
            all[i].corner[k] = from[k];
        }
        const float most = far[1] >= far[2] ? far[1] : far[2];
        all[i].far = far[0] >= most ? far[0] : most;
    }
    sort(all, (int32_t)count);
    for (uint32_t i = 0; i < count; ++i, to += 3) { to[0] = all[i].corner[0]; to[1] = all[i].corner[1]; to[2] = all[i].corner[2]; }
}

/* ---------------------------------------------------------------- who does it */
/* Begun and done hold the number of the drawing, so that one who comes late can take nothing of another one. */
static struct { const uint32_t *note; void *to; uint32_t begun, done; } jobs[JOBS];
static uint32_t drawing = 1, helper_awake;
#define FREE(d) (2 * (d))
#define TAKEN(d) (2 * (d) + 1)

static int take(int who, uint32_t i, uint32_t now)
{
    uint32_t was = FREE(now);
    if (!__atomic_compare_exchange_n(&jobs[i].begun, &was, TAKEN(now), 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return 0;
    const uint32_t *const note = jobs[i].note;
    uint8_t *to = jobs[i].to;
    if (note[0] == TRIANGLES) triangles(who, note, (uint16_t *)(void *)to);
    else if (note[0] == SKIN) skin_later(who, note[2], note[1], (const float *)(const void *)(note + 4), note[3], to);
    else for (uint32_t k = 0; k < note[1]; ++k) { memcpy(to, GPTR(note[2 + 2 * k]), note[3 + 2 * k]); to += note[3 + 2 * k]; }
    __atomic_store_n(&jobs[i].done, now, __ATOMIC_RELEASE);
    return 1;
}
static void help(void)
{
    const uint32_t now = __atomic_load_n(&drawing, __ATOMIC_ACQUIRE);
    uint32_t i = 0;
    do {
        __atomic_store_n(&helper_awake, 1, __ATOMIC_SEQ_CST);
        for (; i < __atomic_load_n(&job_count, __ATOMIC_ACQUIRE); ++i) take(2, i, now);
        __atomic_store_n(&helper_awake, 0, __ATOMIC_SEQ_CST);
    } while (i < __atomic_load_n(&job_count, __ATOMIC_SEQ_CST) && now == __atomic_load_n(&drawing, __ATOMIC_ACQUIRE));
}
uint32_t later_add(const uint32_t *note, void *to)
{
    const uint32_t i = job_count;
    jobs[i].note = note; jobs[i].to = to;
    __atomic_store_n(&jobs[i].begun, FREE(drawing), __ATOMIC_RELEASE);
    __atomic_store_n(&job_count, i + 1, __ATOMIC_SEQ_CST);
    if (!__atomic_load_n(&helper_awake, __ATOMIC_SEQ_CST)) helpers_call_third(help);
    return i + 1;
}
void later_finish(uint32_t job)
{
    const uint32_t now = __atomic_load_n(&drawing, __ATOMIC_ACQUIRE);
    if (take(1, job - 1, now)) return;
    while (__atomic_load_n(&jobs[job - 1].done, __ATOMIC_ACQUIRE) != now) __asm__ volatile("nop");
}
void later_help(void) { for (uint32_t i = job_count; i; --i) take(0, i - 1, drawing); }
void later_frame(void)
{
    if (!job_count) return;
    __atomic_store_n(&drawing, drawing + 1, __ATOMIC_RELEASE);
    __atomic_store_n(&job_count, 0, __ATOMIC_RELEASE);
}
