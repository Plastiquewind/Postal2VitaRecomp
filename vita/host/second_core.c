/* The game's renderer (D3DDrv) on a second core.
 *
 * Between Lock and Unlock the engine calls some thirty methods of the renderer's interface, thousands of times a frame. Here
 * the game's thread only writes each call down, into a ring, and goes on; a second thread with a processor state of its own
 * (host_processor) makes the calls in the same order.
 *
 * Unlock and Present go into the ring as well: the renderer ends the drawing and shows it while the game's next update runs ("the
 * tail" below). The next Lock waits until the ring is empty, and so does all that loads, throws objects away or asks the renderer
 * for something in between. In the first drawings of a level Unlock waits itself.
 *
 * What makes that possible:
 *   - Vertices and indices. The renderer asks an object of the engine for them. The game's thread asks instead, and gives
 *     the renderer a stand-in that repeats the answers. The contents go along when the renderer does not have this revision.
 *   - Materials that the engine fills in again and again during a frame. Those are in its list GGlobalTempObjects, or are
 *     ParticleMaterials, which emitters share; a copy goes along, with copies of such objects it leads to.
 *   - Answers. Four methods return a number. They are worked out here the way the renderer does; the second thread compares.
 *   - Light maps. The engine puts them together in memory that the game's thread uses too, so new ones are done there.
 *   - All else (methods that ask for something, that change the target, a very large buffer) waits for the ring
 *     to be empty and then runs in the game's thread, as before: "direct" below.
 *   - Files: the game's thread waits before it reads during a drawing, since textures load when they are first drawn. */
#include "shim.h"
#include "second_core.h"
#include "later.h"
#include "world_test.h"
void d3d8_show_game(void);                 /* d3d8.c */
#include <malloc.h>
#include <stdlib.h>
#ifdef __vita__
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/threadmgr.h>
#else
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#endif

#define RING (2u << 20)
#define LARGEST (256u << 10)                /* contents that go through the ring */
#define COPIES (256u << 10)                 /* room for copies of materials, for one frame */
#define STACK 0x40000u
#define KNOWN_BITS 12

/* The device: what the interface is at, buffers for vertices and indices that change with every call, first vertex allowed. */
#define INTERFACE 0x46FCu
#define DYNAMIC_VERTICES 0x40D0u
#define DYNAMIC_INDICES_16 0x40D4u
#define DYNAMIC_INDICES_32 0x40D8u
#define LAST_VERTEX 0x4214u
#define BUFFER_SIZE 0x28u
#define BUFFER_AT 0x2Cu
/* The engine. */
#define TEMP_OBJECTS 0x986F5A00u
#define PARTICLE_CLASS 0x98B8E2ACu          /* where the renderer has the address of UParticleMaterial::StaticClass */
#define TERRAIN_MATERIAL 0x9885C644u
#define TERRAIN_LAYERS 0x38u
#define TERRAIN_LAYER 0x48u
#define OBJECT_CLASS 0x24u
#define CLASS_SIZE 0x40u
#define OBJECT_FIELDS 0x2Cu
#define LOADER_SEEK 0x980013A2u             /* as the loader's table of methods has it */
/* Three materials that the renderer makes when it first draws some kinds of ground: where it keeps them, where it has the
 * address of their class's StaticClass, and its function that makes one. */
static const uint32_t helpers[3][3] = {{0x98BA3EA8u, 0x98B8E304u, 0x98B749E0u}, {0x98BA3EACu, 0x98B8E304u, 0x98B749E0u}, {0x98BA3EB0u, 0x98B8E310u, 0x98B74980u}};
#define LIST_TEMPORARY 0x98B74CD0u          /* the renderer's UGlobalTempObjects::AddEntry */

/* address, words of arguments. PLAIN: the words are all there is to it. */
#define PLAIN(X) \
    X(98B82F00, 0) X(98B82730, 0) X(98B85390, 4) X(98B81A00, 6) X(98B83130, 1) X(98B83040, 1) X(98B84A60, 1) \
    X(98B831F0, 4) X(98B83800, 1) X(98B84D60, 7) X(98B84B40, 1) X(98B85490, 1) X(98B81B40, 5) X(98B84EE0, 17)
/* With more, or an answer. */
#define SPECIAL(X) \
    X(98B81F40, 9) X(98B83A90, 2) X(98B83EB0, 4) X(98B85060, 3) X(98B83560, 2) X(98B838C0, 2) X(98B83390, 2)
/* Of the interface and the device. FORGET: what the renderer keeps may be gone afterwards. */
#define DIRECT(X) \
    X(98B84B50) X(98B82BF0) X(98B822F0) X(98B7F180) X(98B80CC0) X(98B7F1C0) X(98B7EDB0) X(98B7DAC0)
#define FORGET(X) X(98B7F470) X(98B7C330) X(98B7C410) X(98B7F2C0) X(98B7C7A0)

#define DECLARE(name, ...) void sub_##name(void);
PLAIN(DECLARE) SPECIAL(DECLARE) DIRECT(DECLARE) FORGET(DECLARE) DECLARE(98B7E8F0) DECLARE(98B80A90) DECLARE(98B7EC50) DECLARE(98B7F060) DECLARE(98B7BF20) DECLARE(98B7C590)
#define LOCK sub_98B7E8F0
#define UNLOCK sub_98B80A90
#define PRESENT sub_98B7EC50
#define SET_LIGHTING sub_98B81F40
#define SET_LIGHT sub_98B83A90
#define SET_MATERIAL sub_98B83EB0
#define SET_STREAMS sub_98B85060
#define SET_DYNAMIC_STREAM sub_98B83560
#define SET_INDICES sub_98B838C0
#define SET_DYNAMIC_INDICES sub_98B83390
void sub_9805B810(void);                    /* ULinkerLoad::Seek */

enum {
#define NUMBER(name, words) OP_##name,
    PLAIN(NUMBER) SPECIAL(NUMBER)
    OPS, OP_SKIP = OPS, OP_REST, OP_UNLOCK, OP_PRESENT, OP_RUN
};
static const struct { recomp_func_t fn; uint32_t words; const char *name; } methods[OPS] = {
#define METHOD(name, words) {sub_##name, words, #name},
    PLAIN(METHOD) SPECIAL(METHOD)
};

/* ------------------------------------------------------------ threads */
#ifdef __vita__
static SceUID wake;
static void nap(void) { sceKernelDelayThread(20); }
static void rest(void) { while (sceKernelWaitSema(wake, 1, NULL) < 0) sceKernelDelayThread(1000); }
static void wake_up(void) { sceKernelSignalSema(wake, 1); }
#else
static sem_t wake;
static void nap(void) { sched_yield(); }
static void rest(void) { while (sem_wait(&wake) && errno == EINTR); }
static void wake_up(void) { sem_post(&wake); }
#endif
static inline void pause_a_little(uint32_t *rounds)
{
#ifdef __vita__
    if (++*rounds < 2000) { for (int i = 0; i < 16; ++i) __asm__ volatile("nop"); return; }
#endif
    ++*rounds;
    nap();
}

/* ------------------------------------------------------------ the ring */
/* Bytes written and done since the start; each on a cache line of its own. Only its own thread changes a counter. */
static struct { uint32_t value __attribute__((aligned(64))); } written, done;
static uint8_t *ring;
static uint32_t at, seen_done, at_new;      /* the game's thread: written, `done` as last seen, the end of the record in work */
static struct { uint32_t frames, records, bytes, waited, direct[OPS + 2], reasons[4], wrong; uint64_t waiting, busy; } counts;

static void wait_for_room(uint32_t bytes)
{
    if (at + bytes - seen_done <= RING) return;
    seen_done = __atomic_load_n(&done.value, __ATOMIC_ACQUIRE);
    if (at + bytes - seen_done <= RING) return;
    const uint64_t start = host_ticks_us();
    for (uint32_t rounds = 0; at + bytes - seen_done > RING; seen_done = __atomic_load_n(&done.value, __ATOMIC_ACQUIRE)) pause_a_little(&rounds);
    counts.waiting += host_ticks_us() - start;
}
/* A record: its size, the method, and whatever that needs. At a multiple of 16. */
static uint32_t *begin(uint32_t op, uint32_t bytes)
{
    bytes = (bytes + 8 + 15) & ~15u;
    const uint32_t to_end = RING - (at & (RING - 1));
    if (bytes > to_end) {
        wait_for_room(to_end);
        uint32_t *skip = (uint32_t *)(void *)(ring + (at & (RING - 1)));
        skip[0] = to_end;
        skip[1] = OP_SKIP;
        at += to_end;
        __atomic_store_n(&written.value, at, __ATOMIC_RELEASE);
    }
    wait_for_room(bytes);
    uint32_t *record = (uint32_t *)(void *)(ring + (at & (RING - 1)));
    record[0] = bytes;
    record[1] = op;
    at_new = at + bytes;
    return record + 2;
}
static void end(void)
{
    counts.bytes += at_new - at;
    ++counts.records;
    at = at_new;
    __atomic_store_n(&written.value, at, __ATOMIC_RELEASE);
}
static void drain(void)
{
    if (__atomic_load_n(&done.value, __ATOMIC_ACQUIRE) == at) return;
    later_help();
    const uint64_t start = host_ticks_us();
    for (uint32_t rounds = 0; __atomic_load_n(&done.value, __ATOMIC_ACQUIRE) != at;) pause_a_little(&rounds);
    seen_done = at;
    counts.waiting += host_ticks_us() - start;
    ++counts.waited;
}

/* ------------------------------------------------------------ stand-ins for vertices and indices */
uint32_t stand_in_vertices[8], stand_in_indices[5];
#define ME ((stand_in *)GPTR(g_ecx))
#define SAYS(name, value) RAW_(name) { g_eax = (uint32_t)(value); g_esp += 4; }
RAW_(stand_in_id) { const stand_in *me = ME; g_eax = me->id[0]; g_edx = me->id[1]; g_esp += 4; }
SAYS(stand_in_revision, ME->revision)
SAYS(stand_in_stride, ME->stride)
SAYS(stand_in_size, ME->size)
SAYS(stand_in_flag_0, ME->flags[0])
SAYS(stand_in_flag_1, ME->flags[1])
RAW_(stand_in_parts)
{
    const stand_in *me = ME;
    memcpy(ARGP(void, 0), me->parts, me->count * 8);
    g_eax = me->count;
    g_esp += 8;
}
RAW_(stand_in_contents)
{
    const stand_in *me = ME;
    memcpy(ARGP(void, 0), GPTR(me->contents), (size_t)abs(me->size));
    g_esp += 8;
}

/* ------------------------------------------------------------ the second thread */
static host_known known_there[1u << KNOWN_BITS];
static union { host_processor machine; char lines[(sizeof(host_processor) + 63) & ~63u]; } there __attribute__((aligned(64)));
static uint32_t interface;

#ifdef P2_TRIAL
uint32_t renderer_trial;
extern uint32_t clock_readings;           /* cpu.c */
#ifdef P2_TRIAL_GAME
enum { TRIAL_FRAMES = 16, TRIAL_WAYS = 1 }; /* the gain is small: short turns, so that both see the same */
#else
enum { TRIAL_FRAMES = 64, TRIAL_WAYS = 3 };
#endif
static struct { uint32_t frames, waits; uint64_t frame, busy, starved, waited; } arm[4];
static struct { uint32_t calls; uint64_t us; } per_method[2][OPS];
static uint64_t trial_busy, trial_waited;
static uint32_t trial_waits;
#endif
#if defined(P2_TRIAL) || defined(PHASES)
#define STARVED                             /* how long the second thread had nothing to do */
static uint64_t starved_us;
#endif
#ifdef PHASES
static uint32_t behind;                     /* the game waits for the end of the drawing: what takes the time then, by method */
static uint32_t behind_us[OPS], behind_calls[OPS];
#endif

/* Contents that the game only noted (later.c) are there after this. */
static void make_contents(uint32_t given)
{
    stand_in *s = (stand_in *)GPTR(given);
    if (!s->later) return;
    later_finish(s->later);
#ifdef P2_SCENE_CHECK_BUILD                  /* the original's come after them */
    static uint32_t checked, wrong;
    const uint32_t size = (uint32_t)abs(s->size);
    if (memcmp(GPTR(s->contents), GPTR(s->contents + ((size + 15) & ~15u)), size) && ++wrong < 10) host_log("CHECK later: %u bytes differ\n", (unsigned)size);
    if (++checked % 200 == 0) host_log("CHECK later: %u done, %u wrong\n", (unsigned)checked, (unsigned)wrong);
#endif
}

static void call(const uint32_t *record)
{
    if (record[1] == OP_98B83560) make_contents(record[3]);
    else if (record[1] == OP_98B83390) make_contents(record[2]);
    const uint32_t op = record[1], words = methods[op].words, esp = g_esp;
    const uint32_t *arguments = record + 2;
    g_esp -= 4 * words + 4;
    MEM32(g_esp) = RECOMP_RETADDR;
    memcpy(GPTR(g_esp + 4), arguments, 4 * words);
    g_ecx = interface;
    methods[op].fn();
    if (g_esp != esp) {
        host_log("second core: %s left the stack %d bytes off\n", methods[op].name, (int)(g_esp - esp));
        g_esp = esp;
    }
    /* The answer the game was given comes after the arguments. */
    if (op >= OP_98B85060 && g_eax != arguments[words] && ++counts.wrong <= 20)
        host_log("second core: %s answers %u, the game was told %u\n", methods[op].name, (unsigned)g_eax, (unsigned)arguments[words]);
}

/* Unlock or Present: the device and one argument */
static void call_device(recomp_func_t fn, const uint32_t *record)
{
    const uint32_t esp = g_esp;
    g_esp -= 8;
    MEM32(g_esp) = RECOMP_RETADDR;
    MEM32(g_esp + 4) = record[3];
    g_ecx = record[2];
    fn();
    g_esp = esp;
}

static __attribute__((noinline)) void work(void)
{
    uint32_t here = 0, limit = 0, rounds = 0;
    rest();
    uint64_t started = host_ticks_us();
#ifdef STARVED
    uint64_t starving = 0;
#endif
    for (;;) {
        if (here == limit) {
            limit = __atomic_load_n(&written.value, __ATOMIC_ACQUIRE);
            if (here == limit) {
#ifdef STARVED
                if (!rounds) starving = host_ticks_us();
#endif
                pause_a_little(&rounds);
                continue;
            }
#ifdef STARVED
            if (rounds) starved_us += host_ticks_us() - starving;
#endif
            rounds = 0;
        }
        const uint32_t *record = (const uint32_t *)(const void *)(ring + (here & (RING - 1)));
        const uint32_t op = record[1];
#ifdef P2_TRIAL
        if (op < OPS && renderer_trial & 2) {
            const uint64_t t = host_ticks_us();
            call(record);
            per_method[renderer_trial & 1][op].us += host_ticks_us() - t;
            ++per_method[renderer_trial & 1][op].calls;
        } else
#endif
#ifdef PHASES
        if (op < OPS && __atomic_load_n(&behind, __ATOMIC_RELAXED)) {
            const uint64_t t = host_ticks_us();
            call(record);
            behind_us[op] += (uint32_t)(host_ticks_us() - t); ++behind_calls[op];
        } else
#endif
        if (op < OPS) call(record);
        else if (op == OP_UNLOCK) call_device(UNLOCK, record);
        else if (op == OP_PRESENT) call_device(PRESENT, record);
        else if (op == OP_RUN) ((void (*)(uint32_t))(uintptr_t)record[2])(record[3]);
        here += record[0];
        if (op == OP_REST) counts.busy += host_ticks_us() - started;
        __atomic_store_n(&done.value, here, __ATOMIC_RELEASE);
        if (op == OP_REST) { rest(); started = host_ticks_us(); }
    }
}
#ifdef __vita__
static int thread(SceSize size, void *arguments) { (void)size; (void)arguments; recomp_cpu_set(&there.machine.cpu); work(); return 0; }
#else
static void *thread(void *arguments) { recomp_cpu_set(&there.machine.cpu); work(); return arguments; }
#endif

static int start_thread(void)
{
    /* First, since it claims the game's memory at its fixed address: on the Vita the ring or the thread might land there. */
    const uint32_t block = guest_thread_block(STACK, 0x5EC0);
    there.machine.cpu.r_fs_base = block;
    there.machine.cpu.r_esp = block - 64;
    ring = memalign(64, RING);
    if (!ring) return 0;
    there.machine.cpu.r_seg_cs = 0x23;
    there.machine.cpu.r_seg_ds = there.machine.cpu.r_seg_es = there.machine.cpu.r_seg_gs = there.machine.cpu.r_seg_ss = 0x2B;
    there.machine.cpu.r_seg_fs = 0x53;
    there.machine.cpu.r_fpu_cw = 0x027F;
    there.machine.cpu.r_fp_round_mask = there.machine.cpu.r_fp_store_mask = ~0ull;
    there.machine.cpu.r_fpu_cmp = 1;
    there.machine.cpu.r_mxcsr = 0x1F80;
    there.machine.known = known_there;
    there.machine.known_bits = KNOWN_BITS;
#ifdef __vita__
    wake = sceKernelCreateSema("renderer", 0, 0, 1000, NULL);
    SceUID id = sceKernelCreateThread("renderer", thread, 0x10000100, 0x80000, 0, SCE_KERNEL_CPU_MASK_USER_1, NULL);
    return wake >= 0 && id >= 0 && sceKernelStartThread(id, 0, NULL) >= 0;
#else
    pthread_t id;
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, 0x80000);
    sem_init(&wake, 0, 0);
    return !pthread_create(&id, &attributes, thread, NULL) && !pthread_detach(id);
#endif
}

/* ------------------------------------------------------------ the game's thread */
uint32_t second_core_on, second_core_off;
static uint32_t in_direct;
static uint32_t device;
/* The tail: the renderer still works on the last drawing while the game does its next update. What both would use then was recorded
 * (tools/touch_record.py): only counters of the "stat" pages and the lookup of functions, since the ring has copies of what changes. */
uint32_t second_core_trails;
int tail_as_before;                         /* the trial in phases.c */
enum { NO_TAIL, UNLOCKED, PRESENTED };
static void report(void);
static void join(void)                      /* the game's thread waits for the end of the tail */
{
    if (!second_core_trails) return;
    if (second_core_trails == UNLOCKED) { begin(OP_REST, 0); end(); }
    drain();
    second_core_trails = NO_TAIL;
    report();
}
static int queued(void)
{
    if (in_direct || !ON_MAIN_PROCESSOR) return 0;
    if (second_core_on) return g_ecx == interface;
    join();
    return 0;
}
#define QUEUED queued()

/* The places in the buffers that change with every call, as the renderer will have them once the ring is empty. */
static struct { uint32_t object; int32_t size, at; } vertices, indices[2];
static void look(void)
{
    const uint32_t from[3] = {MEM32(device + DYNAMIC_VERTICES), MEM32(device + DYNAMIC_INDICES_16), MEM32(device + DYNAMIC_INDICES_32)};
#define LOOK(b, o) do { (b).object = (o); (b).size = (o) ? (int32_t)MEM32((o) + BUFFER_SIZE) : 0; (b).at = (o) ? (int32_t)MEM32((o) + BUFFER_AT) : 0; } while (0)
    LOOK(vertices, from[0]);
    LOOK(indices[0], from[1]);
    LOOK(indices[1], from[2]);
}

/* Which revision of each buffer the renderer has or will have. */
#define SENT 16384u                         /* the first frame of a level shows the renderer all that is in it */
enum { NEVER, HAS, GONE };
static struct { uint32_t id[2], revision, state; } sent[SENT];
static uint32_t sent_count;
static void forget(void) { memset(sent, 0, sizeof sent); sent_count = 0; }
/* The entry for this buffer. */
static uint32_t entry_of(const uint32_t id[2])
{
    uint32_t i = ((id[0] ^ id[1] * 31u) * 0x9E3779B1u) >> 18;
    while (sent[i].state && (sent[i].id[0] != id[0] || sent[i].id[1] != id[1])) i = (i + 1) & (SENT - 1);
    return i;
}
static void note_sent(const uint32_t id[2], uint32_t revision)
{
    if (sent_count > SENT * 3 / 4) forget();
    const uint32_t i = entry_of(id);
    sent_count += !sent[i].state;
    sent[i].id[0] = id[0]; sent[i].id[1] = id[1];
    sent[i].revision = revision;
    sent[i].state = HAS;
}

/* Runs a method in the game's thread, with registers and arguments as they came. */
enum { WHY_METHOD, WHY_LARGE, WHY_ANSWER, WHY_LIGHT_MAP };
static void direct(recomp_func_t fn, uint32_t self, uint32_t op, int why)
{
    drain();
    ++counts.direct[op];
    ++counts.reasons[why];
    g_ecx = self;
    ++in_direct;
    fn();
    --in_direct;
    look();
}
void second_core_wait(void)
{
    if (!ON_MAIN_PROCESSOR || in_direct) return;
    if (second_core_trails) join(); else drain();
}
void second_core_run(void (*what)(uint32_t), uint32_t with)
{
    if (!second_core_on || in_direct || !ON_MAIN_PROCESSOR) { second_core_wait(); what(with); return; }
    uint32_t *const record = begin(OP_RUN, 8);
    record[0] = (uint32_t)(uintptr_t)what; record[1] = with;
    end();
}

static uint32_t ask(uint32_t object, uint32_t method) { g_ecx = object; return guest_call(MEM32(MEM32(object) + method), 0, NULL, 1); }
static uint32_t ask_for(uint32_t object, uint32_t method, uint32_t to) { g_ecx = object; return guest_call(MEM32(MEM32(object) + method), 1, &to, 1); }
static void answer(uint32_t value, uint32_t words) { g_eax = value; g_esp += 4 + 4 * words; }

#define PLAIN_METHOD(name, words) \
    static void queue_##name(void) \
    { \
        if (!QUEUED) { sub_##name(); return; } \
        uint32_t *to = begin(OP_##name, 4 * (words)); \
        for (uint32_t i = 0; i < (words); ++i) to[i] = ARG(i); \
        end(); \
        answer(0, words); \
    }
PLAIN(PLAIN_METHOD)

static void queue_98B81F40(void)            /* SetLighting(two switches, a number, light map or 0, its number, a color) */
{
    if (!QUEUED) { SET_LIGHTING(); return; }
    const uint32_t self = g_ecx, map = ARG(3);
    if (map) {
        /* The engine puts a light map together when the renderer first asks for it or its lights have changed, and for that
         * uses the memory in which the game's thread keeps the frame's lists. */
        uint32_t id[2];
        id[0] = ask(map, 0);
        id[1] = g_edx;
        const uint32_t revision = ask(map, 4), have = entry_of(id);
        if (sent[have].state != HAS || sent[have].revision != revision) {
            note_sent(id, revision);
            direct(SET_LIGHTING, self, OP_98B81F40, WHY_LIGHT_MAP);
            return;
        }
    }
    uint32_t *to = begin(OP_98B81F40, 36);
    for (uint32_t i = 0; i < 9; ++i) to[i] = ARG(i);
    end();
    answer(0, 9);
}

static void queue_98B83A90(void)            /* SetLight(number, light or 0) */
{
    if (!QUEUED) { SET_LIGHT(); return; }
    const uint32_t light = ARG(1);
    uint32_t *to = begin(OP_98B83A90, 8 + 48);
    to[0] = ARG(0);
    to[1] = light ? ADDRESS(to + 2) : 0;
    if (light) memcpy(to + 2, GPTR(light), 48);
    end();
    answer(0, 2);
}

/* ---- materials */
static uint8_t copies[COPIES] __attribute__((aligned(16)));
static uint32_t copies_used;
static uint32_t temporary[64], temporary_count, temporary_listed;
static uint32_t particle_class;
static uint32_t filter[32];                 /* a bit for each of 1024 values of the address: most are not in the list */
#define FILTER(object) ((object) * 0x9E3779B1u >> 22)
static void list_temporary(void)
{
    const uint32_t list = MEM32(TEMP_OBJECTS), from = list ? MEM32(list + 0x28) : 0;
    temporary_listed = list ? MEM32(list + 0x2C) : 0;
    temporary_count = 0;
    memset(filter, 0, sizeof filter);
    for (uint32_t i = 0; i < temporary_listed; ++i) {
        const uint32_t object = MEM32(MEM32(from + 4 * i));
        if (!object) continue;
        if (temporary_count == sizeof temporary / 4) { host_log("second core: too many temporary objects\n"); break; }
        temporary[temporary_count++] = object;
        filter[FILTER(object) >> 5] |= 1u << (FILTER(object) & 31);
    }
}
static int is_temporary(uint32_t object)
{
    if (!(filter[FILTER(object) >> 5] >> (FILTER(object) & 31) & 1)) return 0;
    for (uint32_t i = 0; i < temporary_count; ++i) if (temporary[i] == object) return 1;
    return 0;
}
static uint32_t copy_of(const void *from, uint32_t size)
{
    if (size > COPIES - copies_used) return 0;
    void *to = copies + copies_used;
    copies_used += (size + 15) & ~15u;
    memcpy(to, from, size);
    return ADDRESS(to);
}
static uint32_t material_copy(uint32_t object, int depth);
static int copy_inside(uint32_t from, uint32_t to, int depth)
{
    for (; from + 4 <= to; from += 4) {
        const uint32_t value = MEM32(from);
        if (value && is_temporary(value) && !(MEM32(from) = material_copy(value, depth + 1))) return 0;
    }
    return 1;
}
static uint32_t material_copy(uint32_t object, int depth)     /* 0: no room */
{
    const uint32_t size = MEM32(MEM32(object + OBJECT_CLASS) + CLASS_SIZE);
    const uint32_t mine = depth < 8 && size < 0x1000 ? copy_of(GPTR(object), size) : 0;
    if (!mine || !copy_inside(mine + OBJECT_FIELDS, mine + size, depth)) return 0;
    if (object == MEM32(TERRAIN_MATERIAL) && MEM32(mine + TERRAIN_LAYERS + 4)) {
        const uint32_t layers = MEM32(mine + TERRAIN_LAYERS + 4) * TERRAIN_LAYER;
        const uint32_t own = copy_of(GPTR(MEM32(mine + TERRAIN_LAYERS)), layers);
        if (!own || !copy_inside(own, own + layers, depth)) return 0;
        MEM32(mine + TERRAIN_LAYERS) = own;
    }
    return mine;
}
/* Making objects is for the game's thread. This does what 98B7AA20 does. */
static void make_helpers(void)
{
    drain();
    for (int i = 0; i < 3; ++i) {
        if (MEM32(helpers[i][0])) continue;
        const uint32_t arguments[4] = {guest_call(MEM32(helpers[i][1]), 0, NULL, 0), 0xFFFFFFFFu, 0, 0};      /* class, any package, no name */
        MEM32(helpers[i][0]) = guest_call(helpers[i][2], 4, arguments, 0);
        g_ecx = MEM32(TEMP_OBJECTS);
        guest_call(LIST_TEMPORARY, 1, &helpers[i][0], 1);
    }
    MEM32(MEM32(helpers[2][0]) + 0x40) |= 1;
    list_temporary();
}
static void queue_98B83EB0(void)            /* SetMaterial(material, where to put an error text, its material, the number of passes) */
{
    if (!QUEUED) { SET_MATERIAL(); return; }
    const uint32_t self = g_ecx, given = ARG(0);
    uint32_t material = given;
    int ready = !ARG(3);           /* error texts, for people who make levels, are left out */
    if (ready) {
        if (MEM32(TEMP_OBJECTS) && MEM32(MEM32(TEMP_OBJECTS) + 0x2C) != temporary_listed) list_temporary();
        if (given && given == MEM32(TERRAIN_MATERIAL) && !MEM32(helpers[2][0])) make_helpers();
        if (ready && given && (MEM32(given + OBJECT_CLASS) == particle_class || is_temporary(given))) material = material_copy(given, 0);
    }
    if (!ready || (given && !material)) { direct(SET_MATERIAL, self, OP_98B83EB0, WHY_ANSWER); return; }
    uint32_t *to = begin(OP_98B83EB0, 16);
    to[0] = material;
    to[1] = to[2] = to[3] = 0;
    end();
    answer(0, 4);
}

/* ---- vertices and indices */
static uint32_t rounded(uint32_t size) { return (size + 15) & ~15u; }

static void queue_98B85060(void)            /* SetVertexStreams(shader, streams, count) */
{
    if (!QUEUED) { SET_STREAMS(); return; }
    enum { MOST = 8 };
    const uint32_t self = g_ecx, shader = ARG(0), streams = ARG(1), count = ARG(2);
    stand_in now[MOST];
    uint32_t bytes = 0, total = 0;
    int why = count > MOST ? WHY_LARGE : -1;
    for (uint32_t i = 0; i < count && why < 0; ++i) {
        const uint32_t real = MEM32(streams + 4 * i);
        stand_in *s = &now[i];
        memset(s, 0, sizeof *s);
        s->table = ADDRESS(stand_in_vertices);
        s->real = real;
        s->id[0] = ask(real, 0);
        s->id[1] = g_edx;
        s->revision = ask(real, 4);
        const uint32_t have = entry_of(s->id);
        s->stride = ask(real, 8);
        s->count = ask_for(real, 0x18, ADDRESS(s->parts));
        if (sent[have].state == HAS && sent[have].revision == s->revision) continue;
        s->size = (int32_t)ask(real, 0xC);
        s->flags[0] = ask(real, 0x10);
        s->flags[1] = ask(real, 0x14);
        s->has_contents = 1;
        total += (uint32_t)s->size;
        bytes += rounded((uint32_t)abs(s->size));
        if (bytes > LARGEST) why = WHY_LARGE;
    }
    if (why >= 0) {
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t real = MEM32(streams + 4 * i);
            uint32_t id[2];
            id[0] = ask(real, 0);
            id[1] = g_edx;
            note_sent(id, ask(real, 4));
        }
        direct(SET_STREAMS, self, OP_98B85060, why);
        return;
    }
    const uint32_t head = rounded(8 + 16 + 4 * count) - 8, each = rounded(sizeof(stand_in));
    uint32_t *to = begin(OP_98B85060, head + each * count + bytes), data = ADDRESS(to) + head + each * count;
    to[0] = shader;
    to[1] = ADDRESS(to + 4);
    to[2] = count;
    to[3] = total;
    for (uint32_t i = 0; i < count; ++i) {
        stand_in *s = &now[i];
        to[4 + i] = ADDRESS(to) + head + each * i;
        if (s->has_contents) {
            s->contents = data;
            ask_for(s->real, 0x1C, data);
            data += rounded((uint32_t)abs(s->size));
            note_sent(s->id, s->revision);
        }
        memcpy(GPTR(to[4 + i]), s, sizeof *s);
    }
    end();
    answer(total, 3);
}

/* Writes the contents of vertices or indices, or notes how. In the checking build both, one after the other. */
#ifdef P2_SCENE_CHECK_BUILD
#define ROOM_FOR(size, note) (rounded(size) * ((note) ? 2 : 1) + rounded(note))
#else
#define ROOM_FOR(size, note) (rounded(size) + rounded(note))
#endif
static void contents_of(stand_in *s, uint32_t real, uint32_t method, uint32_t size, uint32_t note)
{
    if (!note) { ask_for(real, method, s->contents); return; }
    uint32_t *const to = (uint32_t *)GPTR(s->contents + ROOM_FOR(size, note) - rounded(note));
#ifdef P2_SCENE_CHECK_BUILD
    ask_for(real, method, s->contents + rounded(size));
#endif
    later_note(real, MEM32(MEM32(real) + method), to);
    s->later = later_add(to, GPTR(s->contents));
}
static void queue_98B83560(void)            /* SetDynamicStream(shader, stream): the number of its first vertex */
{
    if (!QUEUED) { SET_DYNAMIC_STREAM(); return; }
    const uint32_t self = g_ecx, shader = ARG(0), real = ARG(1);
    const int32_t raw = (int32_t)ask(real, 0xC), size = abs(raw), stride = (int32_t)ask(real, 8);
    if (!vertices.object || size > vertices.size || (uint32_t)size > LARGEST || stride <= 0) {
        direct(SET_DYNAMIC_STREAM, self, OP_98B83560, WHY_LARGE);
        return;
    }
    const int32_t would = vertices.at + stride + size;
    if (raw < 0 || would > vertices.size || (uint32_t)would / (uint32_t)stride > MEM32(device + LAST_VERTEX)) vertices.at = 0;
    const int32_t start = (vertices.at - 1 + stride) / stride * stride;
    vertices.at = start + size;
    const uint32_t each = rounded(sizeof(stand_in)), note = later_size(real, MEM32(MEM32(real) + 0x1C));
    uint32_t *to = begin(OP_98B83560, 24 + each + ROOM_FOR((uint32_t)size, note));
    stand_in *s = (stand_in *)(void *)(to + 6);             /* the record's header has 8 bytes: this is at a multiple of 16 */
    to[0] = shader;
    to[1] = ADDRESS(s);
    to[2] = (uint32_t)(start / stride);
    memset(s, 0, sizeof *s);
    s->table = ADDRESS(stand_in_vertices);
    s->real = real;
    s->stride = (uint32_t)stride;
    s->size = raw;
    s->count = ask_for(real, 0x18, ADDRESS(s->parts));
    s->contents = ADDRESS(s) + each;
    contents_of(s, real, 0x1C, (uint32_t)size, note);
    const uint32_t first = to[2];
    end();
    answer(first, 2);
}

static void queue_98B838C0(void)            /* SetIndexBuffer(indices or 0, first vertex): bytes sent to the card */
{
    if (!QUEUED) { SET_INDICES(); return; }
    const uint32_t self = g_ecx, real = ARG(0), base = ARG(1), each = rounded(sizeof(stand_in));
    if (!real) {
        uint32_t *to = begin(OP_98B838C0, 12);
        to[0] = 0; to[1] = base; to[2] = 0;
        end();
        answer(0, 2);
        return;
    }
    uint32_t id[2];
    id[0] = ask(real, 0);
    id[1] = g_edx;
    const uint32_t revision = ask(real, 4), have = entry_of(id);
    const int changed = sent[have].state != HAS || sent[have].revision != revision;
    const uint32_t size = changed ? ask(real, 8) : 0;
    if (changed) note_sent(id, revision);
    if (size > LARGEST) { direct(SET_INDICES, self, OP_98B838C0, WHY_LARGE); return; }
    uint32_t *to = begin(OP_98B838C0, 24 + each + rounded(size));
    stand_in *s = (stand_in *)(void *)(to + 6);
    to[0] = ADDRESS(s);
    to[1] = base;
    to[2] = size;
    memset(s, 0, sizeof *s);
    s->table = ADDRESS(stand_in_indices);
    s->real = real;
    s->id[0] = id[0]; s->id[1] = id[1];
    s->revision = revision;
    if (changed) {
        s->size = (int32_t)size;
        s->stride = ask(real, 0x10);
        s->contents = ADDRESS(s) + each;
        ask_for(real, 0xC, s->contents);
    }
    end();
    answer(size, 2);
}

static void queue_98B83390(void)            /* SetDynamicIndexBuffer(indices, first vertex): the number of its first index */
{
    if (!QUEUED) { SET_DYNAMIC_INDICES(); return; }
    const uint32_t self = g_ecx, real = ARG(0), base = ARG(1), each = rounded(sizeof(stand_in));
    const int32_t size = (int32_t)ask(real, 8), one = (int32_t)ask(real, 0x10);
    const int which = one == 4;
    if (!indices[which].object || size > indices[which].size || (uint32_t)size > LARGEST || one <= 0) {
        direct(SET_DYNAMIC_INDICES, self, OP_98B83390, WHY_LARGE);
        return;
    }
    if (indices[which].at + size > indices[which].size) indices[which].at = 0;
    const uint32_t first = (uint32_t)(indices[which].at / one);
    indices[which].at += size;
    const uint32_t note = later_size(real, MEM32(MEM32(real) + 0xC));
    uint32_t *to = begin(OP_98B83390, 24 + each + ROOM_FOR((uint32_t)size, note));
    stand_in *s = (stand_in *)(void *)(to + 6);
    to[0] = ADDRESS(s);
    to[1] = base;
    to[2] = first;
    memset(s, 0, sizeof *s);
    s->table = ADDRESS(stand_in_indices);
    s->real = real;
    s->stride = (uint32_t)one;
    s->size = size;
    s->contents = ADDRESS(s) + each;
    contents_of(s, real, 0xC, (uint32_t)size, note);
    end();
    answer(first, 2);
}

/* ---- what waits */
#define DIRECT_METHOD(name) \
    static void queue_##name(void) \
    { \
        if (in_direct || !ON_MAIN_PROCESSOR) { sub_##name(); return; } \
        if (!second_core_on) { join(); sub_##name(); return; } \
        direct(sub_##name, g_ecx, OPS, WHY_METHOD); \
    }
DIRECT(DIRECT_METHOD)
#define FORGET_METHOD(name) \
    static void queue_##name(void) \
    { \
        if (ON_MAIN_PROCESSOR) { forget(); if (!in_direct) world_test_parts_go(); } \
        if (in_direct || !ON_MAIN_PROCESSOR) { sub_##name(); return; } \
        if (!second_core_on) { join(); sub_##name(); return; } \
        direct(sub_##name, g_ecx, OPS + 1, WHY_METHOD); \
    }
FORGET(FORGET_METHOD)
static void queue_98B7C590(void)            /* FlushResource(number of 64 bits): one buffer or texture goes */
{
    if (ON_MAIN_PROCESSOR) {
        const uint32_t id[2] = {ARG(0), ARG(1)}, i = entry_of(id);
        if (sent[i].state) sent[i].state = GONE;
    }
    if (in_direct || !ON_MAIN_PROCESSOR) { sub_98B7C590(); return; }
    if (!second_core_on) { join(); sub_98B7C590(); return; }
    direct(sub_98B7C590, g_ecx, OPS + 1, WHY_METHOD);
}
/* Draws a film over the picture, once in every frame. Mostly there is none: as the original finds out itself, by the viewport's player, its console and that one's film. */
static void queue_98B7F060(void)
{
    if (in_direct || !ON_MAIN_PROCESSOR) { sub_98B7F060(); return; }
    static const uint32_t way[4] = {0x30, 0x490, 0x2D4, 0x28};
    uint32_t at = ARG(0);
    for (int i = 0; at && i < 4; ++i) at = MEM32(at + way[i]);
    if (!at) { answer(0, 1); return; }
    if (!second_core_on) { join(); sub_98B7F060(); return; }
    direct(sub_98B7F060, g_ecx, OPS, WHY_METHOD);
}
/* Exec(text, where the answer goes). The game asks for the resolution in every frame. The renderer only compares that text with the commands it knows, and says no. */
static void queue_98B7BF20(void)
{
    static const char harmless[] = "GETCURRENT";
    uint32_t same = 0;
    if (ARG(0)) while (harmless[same] && MEM16(ARG(0) + 2 * same) == (uint8_t)harmless[same]) ++same;
    if (in_direct || !ON_MAIN_PROCESSOR || !harmless[same]) { sub_98B7BF20(); return; }
    if (!second_core_on) { join(); sub_98B7BF20(); return; }
    direct(sub_98B7BF20, g_ecx, OPS, WHY_METHOD);
}
static void queue_seek(void) { second_core_finish(); sub_9805B810(); }

#ifdef P2_TRIAL
/* Between two frames, with nothing in the ring: adds up the last one, and goes on to the next way after some. */
static void trial(void)
{
    static uint64_t last;
    static uint32_t frames;
    const uint64_t now = host_ticks_us(), took = now - last;
    if (!last) {
        const uint64_t t = host_ticks_us();
        for (int i = 0; i < 9999; ++i) (void)host_ticks_us();
        host_log("TRIAL reading the clock takes %u ns\n", (unsigned)((host_ticks_us() - t) / 10));
    } else if (took < 150000u && frames % TRIAL_FRAMES > 1) {           /* not those with a pause for loading */
        arm[renderer_trial].frames += 1;
        arm[renderer_trial].frame += took;
        arm[renderer_trial].busy += counts.busy - trial_busy;
        arm[renderer_trial].starved += starved_us;
        arm[renderer_trial].waited += counts.waiting - trial_waited;
        arm[renderer_trial].waits += counts.waited - trial_waits;
    }
    starved_us = 0;
    last = now; trial_busy = counts.busy; trial_waited = counts.waiting; trial_waits = counts.waited;
    ++frames;
    renderer_trial = frames / TRIAL_FRAMES & TRIAL_WAYS;
    if (frames % 512) {
#ifndef __vita__
        if (frames == 40) host_log("TRIAL the game's thread read the clock %u times in 40 frames\n", (unsigned)clock_readings);
#endif
        return;
    }
    for (int i = 0; i <= TRIAL_WAYS; ++i) {
        const uint32_t n = arm[i].frames ? arm[i].frames : 1;
        host_log("TRIAL %s%s: %u frames of %u us; second core %u us, of that without work %u; the game waited %u us\n", i & 1 ? "new" : "old", i & 2 ? ", timed" : "",
                 (unsigned)arm[i].frames, (unsigned)(arm[i].frame / n), (unsigned)(arm[i].busy / n), (unsigned)(arm[i].starved / n), (unsigned)(arm[i].waited / n));
    }
    if (TRIAL_WAYS == 3) for (int op = 0; op < OPS; ++op)
        host_log("TRIAL %s: old %u us in %u calls, new %u us in %u calls a frame\n", methods[op].name, (unsigned)(per_method[0][op].us / (arm[2].frames + 1)),
                 (unsigned)(per_method[0][op].calls / (arm[2].frames + 1)), (unsigned)(per_method[1][op].us / (arm[3].frames + 1)), (unsigned)(per_method[1][op].calls / (arm[3].frames + 1)));
    host_log("TRIAL the game's thread read the clock %u times a frame\n", (unsigned)(clock_readings / 512));
    clock_readings = 0;
    memset(arm, 0, sizeof arm);
    memset(per_method, 0, sizeof per_method);
}
#endif

static void report(void)
{
    later_frame();                          /* the ring is empty */
    enum { FRAMES = 300 };
    if (++counts.frames < FRAMES) return;
    host_log("second core: %u us busy a frame, the game waited %u us in %u times; %u calls, %u KB\n", (unsigned)(counts.busy / FRAMES),
             (unsigned)(counts.waiting / FRAMES), (unsigned)(counts.waited / FRAMES), (unsigned)(counts.records / FRAMES), (unsigned)(counts.bytes / FRAMES >> 10));
    host_log("  direct in %u frames: %u methods, %u large, %u answers, %u light maps; wrong answers %u\n", FRAMES, (unsigned)counts.reasons[0],
             (unsigned)counts.reasons[1], (unsigned)counts.reasons[2], (unsigned)counts.reasons[3], (unsigned)counts.wrong);
#ifdef PHASES
    host_log("  without work %u us a frame; what the game waited for, us and calls:", (unsigned)(starved_us / FRAMES));
    for (int op = 0; op < OPS; ++op) if (behind_us[op] / FRAMES >= 50) host_log(" %s %u %u,", methods[op].name, (unsigned)(behind_us[op] / FRAMES), (unsigned)(behind_calls[op] / FRAMES));
    host_log("\n");
    starved_us = 0; memset(behind_us, 0, sizeof behind_us); memset(behind_calls, 0, sizeof behind_calls);
#endif
    memset(&counts, 0, sizeof counts);
#ifdef P2_TRIAL
    trial_busy = trial_waited = 0; trial_waits = 0;
#endif
}

/* The level's time for the renderer (tools/tune.py). In the tail ULevel::Tick may set the next one between two draws, and moving textures, as those of the sky and of water,
 * would jump there. Where it lies is known from the renderer's first question. */
#define LEVEL_TIME 0x2C4u
static struct { uint32_t level_info, loads, time; } drawn;
int time_as_before;                         /* for tests: "do keep time 1" in phases.c */
uint32_t renderer_time(uint32_t level_info);
uint32_t renderer_time(uint32_t level_info)
{
    if (level_info == drawn.level_info && drawn.loads == host_level_loads && !time_as_before) return drawn.time;
    drawn.level_info = level_info; drawn.loads = host_level_loads;
    return drawn.time = MEM32(level_info + LEVEL_TIME);
}
static void keep_time(void) { if (drawn.level_info && drawn.loads == host_level_loads) drawn.time = MEM32(drawn.level_info + LEVEL_TIME); }

static void queue_lock(void)
{
    if (in_direct || !ON_MAIN_PROCESSOR) { LOCK(); return; }
    join();
    keep_time();
    if (second_core_on) { direct(LOCK, g_ecx, OPS, WHY_METHOD); return; }
    device = g_ecx;
    ++in_direct;
    LOCK();
    --in_direct;
    if (!g_eax || second_core_off) return;
    interface = g_eax;
    copies_used = 0;
    if (!particle_class) particle_class = guest_call(MEM32(PARTICLE_CLASS), 0, NULL, 1);
    list_temporary();
    look();
    second_core_on = 1;
    wake_up();
    g_eax = interface;
}
/* At 98B80AF5, in the renderer's Unlock: a loop over everything that it ever loaded, some thousand textures and meshes far apart in memory, to count
 * for a "stat" page which of them this frame used. The whole Unlock took 2 to 3 ms a frame on the Vita. ESI is the next one: there is none. */
extern int trees_as_before;                 /* the trial in phases.c */
void resources_counted(void);
void resources_counted(void) { if (!trees_as_before) g_esi = 0; }

/* Not in the first drawings of a level, in which much is loaded and made. */
static int may_trail(void)
{
    enum { FIRST = 60 };
    static uint32_t loads, drawings;
    if (loads != host_level_loads) { loads = host_level_loads; drawings = 0; }
    return ++drawings > FIRST && !tail_as_before;
}
static void queue_unlock(void)
{
    if (!second_core_on || in_direct || !ON_MAIN_PROCESSOR) { UNLOCK(); return; }
    if (may_trail()) {
        uint32_t *to = begin(OP_UNLOCK, 8);
        to[0] = g_ecx;
        to[1] = ARG(0);
        end();
        second_core_on = 0;
        second_core_trails = UNLOCKED;
        answer(0, 1);
        return;
    }
    begin(OP_REST, 0);
    end();
#ifdef PHASES
    __atomic_store_n(&behind, 1, __ATOMIC_RELAXED);
    drain();
    __atomic_store_n(&behind, 0, __ATOMIC_RELAXED);
#else
    drain();
#endif
    second_core_on = 0;
    UNLOCK();
#ifdef P2_TRIAL
    trial();
#endif
    report();
}

/* Present(viewport). Before it the renderer may ask its table for something else first (at 98B7ECA4): then as before. */
static void queue_present(void)
{
    if (in_direct || !ON_MAIN_PROCESSOR) { PRESENT(); return; }
    if (second_core_on) { direct(PRESENT, g_ecx, OPS, WHY_METHOD); return; }
    if (second_core_trails != UNLOCKED || (MEM32(g_ecx + 0x410C) && !MEM32(g_ecx + 0x4114))) { join(); PRESENT(); return; }
    d3d8_show_game();
    uint32_t *to = begin(OP_PRESENT, 8);
    to[0] = g_ecx;
    to[1] = ARG(0);
    end();
    begin(OP_REST, 0);
    end();
    second_core_trails = PRESENTED;
    answer(0, 1);
}

/* The triangles of a volume, three corners of 12 bytes each, as 98462D00 writes them. A volume can have more than it says (Estates: 10 and 8). The original
 * writes them all, and the renderer makes room for, and draws, only as many as it says. In the ring the others fell on the start of the next record, which
 * the renderer had not read yet when the ring was full. */
#define VOLUME_CONTENTS 0x98221ACDu         /* as the table of methods has it */
void sub_98462D00(void);
static void volume_triangles(void)
{
    const uint32_t volume = MEM32(g_ecx + 0xC), sides = MEM32(volume + 8), side = MEM32(volume + 0x18), said = MEM32(volume + 0xC);
    uint32_t left = said;
    uint8_t *to = ARGP(uint8_t, 0);
#ifdef P2_SCENE_CHECK_BUILD
    static uint32_t checked, wrong, over;
    uint8_t *const mine = to;
#endif
    for (uint32_t i = 0; (int32_t)i < (int32_t)sides && left; ++i) {
        const uint32_t polygon = MEM32(side + 4 * i), count = MEM32(polygon + 8);
        const uint8_t *const corner = (const uint8_t *)GPTR(MEM32(polygon + 4));
        for (uint32_t k = 2; (int32_t)k < (int32_t)count && left; ++k, --left, to += 36) {
            memcpy(to, corner, 12);
            memcpy(to + 12, corner + 12 * (k - 1), 24);
        }
    }
#ifdef P2_SCENE_CHECK_BUILD
    uint8_t *const original = calloc(1, 65536);
    const uint32_t esp = g_esp, to_there = ARG(0);
    ARG(0) = ADDRESS(original);
    sub_98462D00();
    g_esp = esp;
    ARG(0) = to_there;
    wrong += memcmp(mine, original, 36 * (said - left)) != 0;
    for (uint32_t i = 0; i < 36; ++i) if (original[36 * said + i]) { ++over; break; }
    if (++checked % 200 == 0 || checked < 3) host_log("CHECK volumes: %u done, %u wrong, %u with more than they say\n", (unsigned)checked, (unsigned)wrong, (unsigned)over);
    free(original);
#endif
    g_esp += 8;
}

void second_core_install(void)
{
    host_replace(VOLUME_CONTENTS, volume_triangles);
    if (guest_command_line && strstr(guest_command_line, "-onecore")) return;
    if (!start_thread()) { host_log("second core: could not start\n"); return; }
    static const char *const vertex_methods[8] = {"stand_in_id", "stand_in_revision", "stand_in_stride", "stand_in_size", "stand_in_flag_0",
        "stand_in_flag_1", "stand_in_parts", "stand_in_contents"};
    static const char *const index_methods[5] = {"stand_in_id", "stand_in_revision", "stand_in_size", "stand_in_contents", "stand_in_stride"};
    int implemented;
    for (int i = 0; i < 8; ++i) stand_in_vertices[i] = host_import_address("engine", vertex_methods[i], &implemented);
    for (int i = 0; i < 5; ++i) stand_in_indices[i] = host_import_address("engine", index_methods[i], &implemented);
#define INSTALL(name, ...) host_replace(0x##name##u, queue_##name);
    PLAIN(INSTALL) SPECIAL(INSTALL) DIRECT(INSTALL) FORGET(INSTALL)
    host_replace(0x98B7E8F0u, queue_lock);
    host_replace(0x98B80A90u, queue_unlock);
    host_replace(0x98B7EC50u, queue_present);
    host_replace(0x98B7C590u, queue_98B7C590);
    host_replace(0x98B7F060u, queue_98B7F060);
    host_replace(0x98B7BF20u, queue_98B7BF20);
    host_replace(LOADER_SEEK, queue_seek);
    host_log("the renderer runs on a second core\n");
}
