/* The game's files in memory, by blocks, and reading ahead.
 *
 * The engine reads its packages in small pieces and jumps about, in the same order at every start. The first start
 * writes down which blocks it needed (the list); later ones read them ahead in a second thread while the game works on
 * the earlier ones. The list only says what to read first: a wrong one costs time, never a wrong byte.
 *
 * One game thread at a time asks for blocks, and one other thread reads ahead. `guard` protects all that both use,
 * but a block's data: whoever set COMING fills it alone, and only a READY block is read. */
#include "shim.h"
#include "blocks.h"
#include "corners.h"
#include <fcntl.h>
#include <stdio.h>
#include <strings.h>
#include <unistd.h>
#ifdef __vita__
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
typedef SceUID gate;
static void gate_new(gate *s, int value) { *s = sceKernelCreateSema("blocks", 0, value, 1000000, NULL); }
static void gate_wait(gate *s) { while (sceKernelWaitSema(*s, 1, NULL) < 0) sceKernelDelayThread(1000); }
static void gate_open(gate *s) { sceKernelSignalSema(*s, 1); }
#else
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
typedef sem_t gate;
static void gate_new(gate *s, int value) { sem_init(s, 0, (unsigned)value); }
static void gate_wait(gate *s) { while (sem_wait(s) && errno == EINTR); }
static void gate_open(gate *s) { sem_post(s); }
#endif

#define MANY 1536u                          /* blocks while the game starts: 24 MB */
#define FEW 128u                            /* and after that */
#define SPARE 64u                           /* blocks that reading ahead leaves to the game */
#define RUN 32u                             /* most blocks read at once */
#define NAMES 4096u
#define NO_ORDER 0xFFFFFFFFu
#define MAGIC 0x31443250u                   /* "P2D1" */

enum { EMPTY, COMING, READY };
typedef struct { uint32_t key, used, order; int32_t size; uint16_t next; uint8_t state; } slot;
static slot slots[MANY];
static uint32_t slot_count = FEW;
static char few_data[FEW][BLOCK], (*data)[BLOCK] = few_data;
static uint16_t heads[1024];                /* the slots by key: index + 1 */
static uint32_t clock_now;
static uint32_t held = MANY;                /* the slot the game reads from now, without the guard */
static gate guard, arrived, room;
static int waits_for_block, waits_for_room;

/* A block's key: the file's number << 20 | the block's place in it. */
static char *names[NAMES];
static uint32_t name_count = 1;

/* What this start needed, and what an earlier one did. */
static uint32_t *noted, noted_count, noted_room;
static uint32_t *list, list_count, list_at, needed_at;      /* list_at: read ahead to here; needed_at: the game is here */
static int noting, reading, stop, finished;
static char list_path[300], root[256];
static uint32_t late, missed, ahead_blocks, ahead_reads;
static uint64_t late_us;

static uint32_t hash(uint32_t key) { return (key * 0x9E3779B1u) >> 22; }
static slot *find_slot(uint32_t key)
{
    for (uint32_t i = heads[hash(key)]; i; i = slots[i - 1].next) if (slots[i - 1].key == key) return &slots[i - 1];
    return NULL;
}
static void forget(slot *s)
{
    if (s->state == EMPTY) return;
    uint16_t *at = &heads[hash(s->key)];
    while (*at != s - slots + 1) at = &slots[*at - 1].next;
    *at = s->next;
    s->state = EMPTY;
}
static void claim(slot *s, uint32_t key, uint32_t order)
{
    forget(s);
    *s = (slot){.key = key, .used = ++clock_now, .order = order, .state = COMING, .next = heads[hash(key)]};
    heads[hash(key)] = (uint16_t)(s - slots + 1);
}
/* Being read, read ahead and not needed yet, or in use. */
static int is_kept(const slot *s)
{
    return s->state == COMING || s - slots == (int)held || (s->state == READY && s->order != NO_ORDER && s->order >= needed_at);
}
static slot *oldest_slot(void)
{
    slot *found = NULL;
    for (uint32_t i = 0; i < slot_count; ++i) {
        if (is_kept(&slots[i])) continue;
        if (slots[i].state == EMPTY) return &slots[i];
        if (!found || slots[i].used < found->used) found = &slots[i];
    }
    return found;
}

/* The game's own files are the same whatever the case of the name. */
uint32_t blocks_file(const char *path)
{
    uint32_t i = 1;
    gate_wait(&guard);
    while (i < name_count && strcasecmp(names[i], path)) ++i;
    if (i == name_count) {
        if (i == NAMES) void_lift_trap(0, "too many files");
        names[name_count++] = strdup(path);
    }
    gate_open(&guard);
    return i;
}

/* ---------------------------------------------------------------- changes to the game's files */
/* In Shell.u:
 * - MenuMain.AddSocialIcons puts an advertisement for another game and buttons for web sites into the main menu. Its first
 *   `if (!PlatformIsWindows())` (JumpIfNot, 07) becomes a jump (06) to its end.
 * - ShellRootWindow.MinRes, the smallest picture for menus: they switch to it from anything narrower. 1024 x 768 is not the
 *   shape of the Vita's screen, 1060 x 600 is, and the game takes 1024 x 600 as the least itself.
 * In ButtonIcons.utx, the pictures of buttons in the game's hints: the names PS3_L2 and PS3_R2 lead to the keys L and R there. */
static const struct { const char *name; uint32_t at; uint8_t size, old[13], new[13]; } changes[] = {
    {"/System/Shell.u", 0x10863B, 13, {0x07, 0x0D, 0x00, 0x81, 0x1C, 0xC9, 0x03, 0x16, 0x16, 0x04, 0x0B, 0x07, 0x3D},
     {0x06, 0xA2, 0x06, 0x81, 0x1C, 0xC9, 0x03, 0x16, 0x16, 0x04, 0x0B, 0x07, 0x3D}},
    {"/System/Shell.u", 0x124BF, 10, "\0111024x768", "\0111060x600"},
    {"/Textures/ButtonIcons.utx", 0x6DFBDD, 4, {0x57, 0xC9, 0xBD, 0x03}, {0x67, 0xB4, 0xA4, 0x01}},
    {"/Textures/ButtonIcons.utx", 0x6DFC16, 4, {0x63, 0xCC, 0xC3, 0x03}, {0x77, 0xC9, 0xCC, 0x01}}};
/* L1, R1, L3 and R3 there become the buttons on the touch screen (corners.c). Where each picture is, and sums of its parts in the
 * two blocks it lies in, to know the version by. */
static const struct { uint32_t at, sums[2]; } hints[4] = {
    {0x37724D, {0xACA9CDE5, 0xA2BC6394}},
    {0x383319, {0xA7C59D91, 0x7A95700C}},
    {0x37F2D5, {0x18D7F3C1, 0x408E577E}},
    {0x38B3A1, {0xB0F6E108, 0xF6367ADD}}};
static void change_hints(uint32_t key, char *block, int32_t size)
{
    static const char file[] = "/Textures/ButtonIcons.utx";
    const char *name = names[key >> 20];
    const size_t length = strlen(name);
    const uint32_t start = (key & 0xFFFFFu) * BLOCK;
    if (length < sizeof file - 1 || strcasecmp(name + length - (sizeof file - 1), file)) return;
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t from = hints[i].at > start ? hints[i].at : start, end = hints[i].at + 16384, to = end < start + BLOCK ? end : start + BLOCK;
        if (from >= to || to > start + (uint32_t)size) continue;
        uint32_t sum = 2166136261u;
        for (uint32_t k = from - start; k < to - start; ++k) sum = (sum ^ (uint8_t)block[k]) * 16777619u;
        if (sum != hints[i].sums[from != hints[i].at]) { host_log("%s is another version: picture %u not changed\n", name, (unsigned)i); continue; }
        memcpy(block + (from - start), corners_hints[i] + (from - hints[i].at), to - from);
    }
}
static void change(uint32_t key, char *block, int32_t size)
{
    change_hints(key, block, size);
    for (uint32_t i = 0; i < sizeof changes / sizeof *changes; ++i) {
        const char *name = names[key >> 20];
        size_t length = strlen(name), end = strlen(changes[i].name);
        uint32_t at = changes[i].at % BLOCK;
        if ((key & 0xFFFFFu) != changes[i].at / BLOCK || length < end || strcasecmp(name + length - end, changes[i].name)) continue;
        if ((int32_t)(at + changes[i].size) > size || memcmp(block + at, changes[i].old, changes[i].size)) {
            host_log("%s is another version: not changed at %X\n", name, (unsigned)changes[i].at);
            continue;
        }
        memcpy(block + at, changes[i].new, changes[i].size);
    }
}

/* ---------------------------------------------------------------- the game asks */
/* Notes a block that the game needs now; returns 0 for one that it had just before. */
static int note(uint32_t key)
{
    static struct { uint32_t key, at; } recent[4096];
    uint32_t i = (key * 0x9E3779B1u) >> 20;
    if (recent[i].key == key && noted_count - recent[i].at < 512) return 0;
    if (noted_count == noted_room) {
        uint32_t *more = realloc(noted, 4 * (noted_room = noted_room ? 2 * noted_room : 16384));
        if (!more) { noting = 0; return 0; }
        noted = more;
    }
    recent[i].key = key; recent[i].at = noted_count;
    noted[noted_count++] = key;
    return 1;
}

/* Follows the game in the list. A start takes the same way nearly always, so the block is the next one there or close
 * after it. After many that are not, it is looked for further on. */
static void follow(uint32_t key)
{
    static uint32_t strays;
    uint32_t end = needed_at + (strays > 32 ? 8192 : 64), i = needed_at;
    if (end > list_count) end = list_count;
    while (i < end && list[i] != key) ++i;
    if (i == end) { ++strays; return; }
    strays = 0;
    needed_at = i + 1;
    if (list_at < needed_at) list_at = needed_at;
    if (waits_for_room) { waits_for_room = 0; gate_open(&room); }
}

/* `at` is the block's place in the file; read() fills it when nobody has. Returns its data, good until the next call. */
const char *blocks_get(uint32_t file, uint32_t at, int32_t *size, int32_t (*read)(void *who, char *to, uint32_t at), void *who)
{
    uint32_t key = file << 20 | at;
    if (held < slot_count && slots[held].key == key && slots[held].state == READY) {     /* nobody else empties it */
        *size = slots[held].size;
        return data[held];
    }
    gate_wait(&guard);
    held = MANY;
    if (noting && note(key) && list) follow(key);
    slot *s = find_slot(key);
    if (s && s->state == COMING) {
        uint64_t began = host_ticks_us();
        ++late;
        while (s && s->state == COMING) {
            waits_for_block = 1;
            gate_open(&guard);
            gate_wait(&arrived);
            gate_wait(&guard);
            s = find_slot(key);
        }
        late_us += host_ticks_us() - began;
    }
    if (!s) {
        ++missed;
        s = oldest_slot();
        if (!s) void_lift_trap(0, "no block to read into");
        claim(s, key, NO_ORDER);
        gate_open(&guard);
        int32_t n = read(who, data[s - slots], at);
        if (n > 0) change(key, data[s - slots], n);
        gate_wait(&guard);
        s->size = n;
        s->state = READY;
        if (n < 0) forget(s);
    }
#ifndef __vita__
    static int verify = -1;                 /* P2_VERIFY: compares each block with the file */
    if (verify < 0) verify = getenv("P2_VERIFY") != NULL;
    if (verify) {
        static char again[BLOCK];
        static uint32_t checked, wrong;
        int32_t n = read(who, again, at);
        if (n > 0) change(key, again, n);
        if (n != s->size || (n > 0 && memcmp(again, data[s - slots], (size_t)n))) { ++wrong; host_log("VERIFY block %08X is wrong\n", (unsigned)key); }
        if (++checked % 5000 == 0) host_log("VERIFY %u blocks, %u wrong\n", (unsigned)checked, (unsigned)wrong);
    }
#endif
    s->used = ++clock_now;
    held = (uint32_t)(s - slots);
    *size = s->size;
    gate_open(&guard);
    return data[s - slots];
}

/* ---------------------------------------------------------------- reading ahead */
static int by_place(const void *a, const void *b)
{
    uint32_t x = slots[*(const uint16_t *)a].key, y = slots[*(const uint16_t *)b].key;
    return x < y ? -1 : x > y;
}
/* Its own open files, since the game's change hands. File 0 closes all. */
static int open_ahead(uint32_t file)
{
    static struct { uint32_t file, used; int fd; } open_files[8];
    static uint32_t clock;
    int oldest = 0;
    for (int i = 0; i < 8; ++i) {
        if (!file && open_files[i].file) { close(open_files[i].fd); open_files[i].file = 0; }
        if (file && open_files[i].file == file) { open_files[i].used = ++clock; return open_files[i].fd; }
        if (open_files[i].used < open_files[oldest].used) oldest = i;
    }
    if (!file) return -1;
    if (open_files[oldest].file) close(open_files[oldest].fd);
    open_files[oldest].file = 0;
    int fd = open(names[file], O_RDONLY);
    if (fd < 0) return -1;
    open_files[oldest].file = file;
    open_files[oldest].fd = fd;
    open_files[oldest].used = ++clock;
    return fd;
}

/* Takes the next blocks of the list that are not here yet; returns how many, 0 for no room, or -1 at the end. */
static int take_batch(uint16_t *batch)
{
    if (list_at >= list_count) return -1;
    /* More at once when there is time: they are read in the order of the card, not of the list. */
    uint32_t most = list_at < needed_at + 256 ? 32 : 128, open_slots = 0, next = 0, count = 0;
    uint32_t border = clock_now > 128 ? clock_now - 128 : 0;        /* what the game has just read stays */
    for (uint32_t i = 0; i < slot_count; ++i) open_slots += !is_kept(&slots[i]);
    if (open_slots < SPARE + most) return 0;
    while (list_at < list_count && count < most) {
        uint32_t order = list_at++;
        slot *s = find_slot(list[order]);
        if (s) { s->order = order; s->used = ++clock_now; continue; }
        while (next < slot_count && (is_kept(&slots[next]) || (slots[next].state == READY && slots[next].used > border))) ++next;
        s = next < slot_count ? &slots[next] : oldest_slot();
        if (!s) { --list_at; break; }
        claim(s, list[order], order);
        batch[count++] = (uint16_t)(s - slots);
    }
    return count || list_at < list_count ? (int)count : -1;
}

static void read_ahead(void)
{
    static char together[RUN][BLOCK];
    uint16_t batch[128];
    gate_wait(&guard);
    while (!stop) {
        uint32_t before = list_at;
        int count = take_batch(batch);
        if (count < 0) break;
        if (!count) {
            if (list_at != before) continue;        /* all of those were here */
            waits_for_room = 1;
            gate_open(&guard);
            gate_wait(&room);
            gate_wait(&guard);
            continue;
        }
        qsort(batch, (size_t)count, sizeof *batch, by_place);
        gate_open(&guard);
        for (int i = 0, n; i < count; i += n) {
            uint32_t key = slots[batch[i]].key;
            for (n = 1; i + n < count && n < (int)RUN && slots[batch[i + n]].key == key + (uint32_t)n;) ++n;
            int fd = open_ahead(key >> 20);
            int32_t size = fd < 0 ? -1 : (int32_t)pread(fd, together, (size_t)n * BLOCK, (off_t)(key & 0xFFFFFu) * (off_t)BLOCK);
            for (int j = 0; j < n; ++j) {
                int32_t left = size - j * (int32_t)BLOCK, part = size < 0 ? -1 : left < 0 ? 0 : left > (int32_t)BLOCK ? (int32_t)BLOCK : left;
                if (part > 0) { memcpy(data[batch[i + j]], together[j], (size_t)part); change(key + (uint32_t)j, data[batch[i + j]], part); }
                slots[batch[i + j]].size = part;
            }
            gate_wait(&guard);
            for (int j = 0; j < n; ++j) {
                slot *s = &slots[batch[i + j]];
                s->state = READY;
                if (s->size < 0) forget(s);         /* the game tries itself, and reports it */
            }
            ahead_blocks += (uint32_t)n;
            ++ahead_reads;
            if (waits_for_block) { waits_for_block = 0; gate_open(&arrived); }
            gate_open(&guard);
        }
        gate_wait(&guard);
    }
    open_ahead(0);
    reading = 0;
    gate_open(&guard);
}

/* ---------------------------------------------------------------- the list */
static void write_list(void)
{
    char part[320];
    snprintf(part, sizeof part, "%s.new", list_path);
    FILE *f = fopen(part, "wb");
    const uint32_t head[3] = {MAGIC, name_count, noted_count};
    if (!f) return;
    int good = fwrite(head, sizeof head, 1, f) == 1;
    for (uint32_t i = 1; i < name_count; ++i) {
        const char *name = names[i] + strlen(root);
        uint16_t length = (uint16_t)strlen(name);
        good &= fwrite(&length, 2, 1, f) == 1 && fwrite(name, length, 1, f) == 1;
    }
    good &= fwrite(noted, 4, noted_count, f) == noted_count;
    good &= !fclose(f);
    if (good) { remove(list_path); good = !rename(part, list_path); }
    if (!good) remove(part);
    host_log("reading ahead: a new list of %u blocks%s\n", (unsigned)noted_count, good ? "" : " could not be written");
}

static int read_list(void)
{
    uint32_t size = 0, head[3];
    uint8_t *file = host_read_file(list_path, &size), *p = file, *end = file + size;
    if (!file) return 0;
    if (size < 12) goto bad;
    memcpy(head, p, 12);
    p += 12;
    if (head[0] != MAGIC || !head[1] || head[1] > NAMES) goto bad;
    for (uint32_t i = 1; i < head[1]; ++i) {
        char path[600];
        uint16_t length;
        if (end - p < 2) goto bad;
        memcpy(&length, p, 2);
        p += 2;
        if (!length || length > 300 || end - p < length) goto bad;
        snprintf(path, sizeof path, "%s%.*s", root, (int)length, (const char *)p);
        p += length;
        names[name_count++] = strdup(path);
    }
    if (head[2] > 1000000u || (uint32_t)(end - p) != 4 * head[2] || !(list = malloc(4 * head[2] + 4))) goto bad;
    memcpy(list, p, 4 * head[2]);
    for (uint32_t i = 0; i < head[2]; ++i) if (!(list[i] >> 20) || list[i] >> 20 >= name_count) goto bad;
    list_count = head[2];
    free(file);
    return list_count != 0;
bad:
    host_log("reading ahead: %s is damaged\n", list_path);
    while (name_count > 1) free(names[--name_count]);
    free(list);
    list = NULL;
    free(file);
    return 0;
}

#ifdef __vita__
static SceUID memory = -1;
static char (*many_new(void))[BLOCK]
{
    void *base = NULL;
    memory = sceKernelAllocMemBlock("blocks", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, MANY * BLOCK, NULL);
    if (memory < 0 || sceKernelGetMemBlockBase(memory, &base) < 0) return NULL;
    return base;
}
static void many_free(void) { sceKernelFreeMemBlock(memory); }
static int run(SceSize size, void *arguments) { (void)size; (void)arguments; read_ahead(); return sceKernelExitDeleteThread(0); }
static int start_thread(void)
{
    SceUID thread = sceKernelCreateThread("read ahead", run, 0x10000100 - 5, 0x8000, 0, SCE_KERNEL_CPU_MASK_USER_1, NULL);
    return thread >= 0 && sceKernelStartThread(thread, 0, NULL) >= 0;
}
#else
/* Not from malloc, which has the size of the Vita's heap in tests. */
static char (*many_new(void))[BLOCK] { void *p; return posix_memalign(&p, 4096, MANY * BLOCK) ? NULL : p; }
static void many_free(void) { free(data); }
static void *run(void *arguments) { read_ahead(); return arguments; }
static int start_thread(void) { pthread_t thread; return !pthread_create(&thread, NULL, run, NULL) && !pthread_detach(thread); }
#endif

/* `game` is the folder of the game, `path` that of the list. */
void blocks_start(const char *game, const char *path)
{
    gate_new(&guard, 1);
    gate_new(&arrived, 0);
    gate_new(&room, 0);
    snprintf(root, sizeof root, "%s", game);
    snprintf(list_path, sizeof list_path, "%s", path);
    noting = 1;
    if (!read_list()) return;
    char (*many)[BLOCK] = many_new();
    if (!many) { host_log("reading ahead: no memory\n"); return; }
    data = many;
    slot_count = MANY;
    reading = 1;
    if (!start_thread()) { host_log("reading ahead: no thread\n"); reading = 0; }
}

/* The game shows its first scene: back to few blocks, and a new list if this start needed much that the old one lacks. */
void blocks_started(void)
{
    if (finished) return;
    gate_wait(&guard);
    stop = 1;
    if (waits_for_room) { waits_for_room = 0; gate_open(&room); }
    while (reading) { gate_open(&guard); usleep(1000); gate_wait(&guard); }
    noting = 0;
    finished = 1;
    host_log("reading ahead: %u blocks in %u reads, %u of a list of %u; the game waited for %u, %u ms, and read %u itself\n", (unsigned)ahead_blocks,
             (unsigned)ahead_reads, (unsigned)list_at, (unsigned)list_count, (unsigned)late, (unsigned)(late_us / 1000), (unsigned)missed);
    held = MANY;
    if (data != few_data) {
        for (uint32_t i = 0; i < MANY; ++i) slots[i].state = EMPTY;
        memset(heads, 0, sizeof heads);
        many_free();
        data = few_data;
        slot_count = FEW;
    }
    if (noted_count && (!list || missed > list_count / 20)) write_list();
    free(noted);
    free(list);
    noted = list = NULL;
    gate_open(&guard);
}

/* How far the start is, from 0 to 1000. Without a list, by what the game needed when this was written. */
uint32_t blocks_progress(void)
{
    uint32_t all = list_count ? list_count : 16200, done = finished ? all : noted_count;
    return done < all ? done * 1000u / all : 1000u;
}
void blocks_line(void)
{
    if (!finished && list_count)
        host_log("reading ahead: the game is at %u, the reader at %u of %u; waited %u times, %u ms, missed %u\n", (unsigned)needed_at, (unsigned)list_at,
                 (unsigned)list_count, (unsigned)late, (unsigned)(late_us / 1000), (unsigned)missed);
}
