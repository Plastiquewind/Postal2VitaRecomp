/* The game's files in memory, by blocks, and reading ahead.
 *
 * The engine reads its packages in small pieces and jumps about, in the same order at every start. The first start
 * writes down which blocks it needed (the list); later ones read them ahead in a second thread while the game works on
 * the earlier ones. The list only says what to read first: a wrong one costs time, never a wrong byte.
 *
 * Of thousands of blocks a start needs only a few bytes: before the first level the game loads the entries of all sounds
 * that people can say, and those lie far apart. The first start keeps these pieces, and they are written behind the list, so
 * that later ones get them with one read. The pieces do decide what the game gets, so the file also has the size and time
 * of each of the game's files and a sum of the pieces; when anything differs it is not used, and a new one is written.
 *
 * One game thread at a time asks for blocks, and one other thread reads ahead. `guard` protects all that both use,
 * but a block's data: whoever set COMING fills it alone, and only a READY block is read. */
#include "shim.h"
#include "blocks.h"
#include "corners.h"
#include "gate.h"
#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __vita__
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#endif

#define MANY 1536u                          /* blocks while the game starts: 24 MB */
#define FEW 128u                            /* and after that */
#define SPARE 64u                           /* blocks that reading ahead leaves to the game */
#define RUN 32u                             /* most blocks read at once */
#define NAMES 4096u
#define NO_ORDER 0xFFFFFFFFu
#define MAGIC 0x32443250u                   /* "P2D2" */

enum { EMPTY, COMING, READY };
typedef struct { uint32_t key, used, order; int32_t size; uint16_t next; uint8_t state; } slot;
static slot slots[MANY];
static uint32_t slot_count = FEW;
static char few_data[FEW][BLOCK], (*data)[BLOCK] = few_data;
static uint8_t *many;                       /* the memory for the start: the file with list and pieces, then the blocks */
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
static int loading_level(void);
static uint32_t *list, list_count, list_at, needed_at;      /* list_at: read ahead to here; needed_at: the game is here */
static int noting, reading, stop, finished, usable;       /* usable: the list and the pieces of an earlier start are here */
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
 * - MenuVideo.UpdateAvailableResolutions leaves out pictures under 1024 x 600, which is everything the Vita has (d3d8.c): now those
 *   under 640 x 400.
 * - MenuVideo.strDefaultRes, the size that "Restore Defaults" of that menu sets: the screen's instead of 1280 x 720.
 * - The CreateMenuContents of the menus: what only means something on a PC is left out, by a jump (06) over the statements that add it.
 *   The game reads the statements passed over too, so filler (variables, 01, and nothing, 0B) keeps their size in the file and in memory.
 *   MenuMain: Paradise Lost (a program of its own, or its page in the shop) and Eternal Damnation.
 *   MenuGameMode and MenuStart: the Steam Workshop and maps of one's own. MenuGame, the pause menu: achievements.
 *   MenuOptions: the Workshop's files, achievements, and the whole MenuVideo (its own rows below are for a menu that nothing leads to now).
 *   MenuGameSettings: showing achievements. MenuControls: walking by keys, the number keys for weapons, the keys for
 *   the console and the like, the menu of the mouse and of the kind of controller; actions, weapons and items stay, because the controller's buttons are assigned there. MenuVideo: window mode, triple buffering,
 *   OpenGL, and brightness, contrast and gamma, which d3d8.c does not carry out. MenuAudio: the kind of sound card. MenuPerformanceAdvanced: anisotropic filtering, which gxm.c does not have,
 *   and the unlimited view. MenuPerformance: the assistant that measures a PC. The
 *   menus' other code gets along without these entries: in this language a call to nothing does nothing.
 * - P2AchievementManager, with IsSteamBuild (achievements.c): nothing is counted, and an achievement is noted without a word on the screen, in
 *   the console or from the Dude. Noted they must be: one of them opens the page "Holidays" in the options.
 * - MenuImage.Created, which shows whole pictures in the middle of the screen, four to three: the one of the controls fills the screen, because its
 *   picture is the port's own (how_to_play.c). ImageArea.bModernNoStretch = (TextureImageName != 'p2misc.Vital_Keys'), and bStretch is set.
 *   MenuImageKeys, before a new game, has "Start" in the lower left corner now and "Back" in the lower right one, where MenuImageH2P has it too.
 * In ButtonIcons.utx, the pictures of buttons in the game's hints: the names PS3_L2 and PS3_R2 lead to the keys L and R there. */
static const struct { const char *name; uint32_t at; uint8_t size, old[24], new[24]; } changes[] = {
    {"/System/Shell.u", 0x10863B, 13, {0x07, 0x0D, 0x00, 0x81, 0x1C, 0xC9, 0x03, 0x16, 0x16, 0x04, 0x0B, 0x07, 0x3D},
     {0x06, 0xA2, 0x06, 0x81, 0x1C, 0xC9, 0x03, 0x16, 0x16, 0x04, 0x0B, 0x07, 0x3D}},
    {"/System/Shell.u", 0x124BF, 10, "\0111024x768", "\0111060x600"},
    {"/System/Shell.u", 0x102AF0, 5, {0x1D, 0x00, 0x04, 0x00, 0x00}, {0x1D, 0x80, 0x02, 0x00, 0x00}},
    {"/System/Shell.u", 0x102AFD, 5, {0x1D, 0x58, 0x02, 0x00, 0x00}, {0x1D, 0x90, 0x01, 0x00, 0x00}},
    {"/System/Shell.u", 0x2B2C1, 10, "\0111280x720", "\011960x544 "},
    {"/System/Shell.u", 0x1081F9, 7, {0x07, 0xB1, 0x01, 0x1B, 0x56, 0x07, 0x16},
     {0x06, 0x1D, 0x02, 0x1B, 0x56, 0x07, 0x16}},    /* MenuMain */
    {"/System/Shell.u", 0x61399, 8, {0x07, 0xE0, 0x01, 0x19, 0x1C, 0xB7, 0x16, 0x06},
     {0x06, 0xE0, 0x01, 0x19, 0x1C, 0xB7, 0x16, 0x06}},    /* MenuOptions */
    {"/System/Shell.u", 0x10852B, 17, {0x0F, 0x01, 0x46, 0x21, 0x1B, 0x03, 0x01, 0x49, 0x27, 0x01, 0x4A, 0x27, 0x01, 0x01, 0x01, 0x04, 0x16},
     {0x06, 0x3B, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x0B, 0x0B, 0x0B, 0x0B}},    /* MenuControls */
    {"/System/Shell.u", 0x10855E, 17, {0x0F, 0x01, 0x40, 0x21, 0x1B, 0x03, 0x01, 0x52, 0x27, 0x01, 0x53, 0x27, 0x01, 0x01, 0x01, 0x04, 0x16},
     {0x06, 0x9B, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x0B, 0x0B, 0x0B, 0x0B}},    /* MenuControls */
    {"/System/Shell.u", 0x108580, 17, {0x0F, 0x01, 0x7E, 0x20, 0x1B, 0x03, 0x01, 0x58, 0x27, 0x01, 0x7D, 0x20, 0x01, 0x01, 0x01, 0x04, 0x16},
     {0x06, 0x0D, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x0B, 0x0B, 0x0B, 0x0B}},    /* MenuControls */
    {"/System/Shell.u", 0x1085D2, 17, {0x0F, 0x01, 0x79, 0x20, 0x1B, 0x03, 0x01, 0x67, 0x27, 0x01, 0x68, 0x27, 0x01, 0x01, 0x01, 0x04, 0x16},
     {0x06, 0x6D, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x0B, 0x0B, 0x0B, 0x0B}},    /* MenuControls */
    {"/System/Shell.u", 0xFC831, 15, {0x0F, 0x01, 0x72, 0x02, 0x1B, 0x2B, 0x01, 0x6C, 0x2B, 0x01, 0x6B, 0x2B, 0x01, 0x01, 0x16},
     {0x06, 0x79, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x0B, 0x0B, 0x0B, 0x0B}},    /* MenuVideo */
    {"/System/Shell.u", 0xFC869, 7, {0x07, 0xD3, 0x00, 0x1C, 0xC9, 0x03, 0x16},
     {0x06, 0x2F, 0x01, 0x1C, 0xC9, 0x03, 0x16}},    /* MenuVideo */
    {"/System/Shell.u", 0x11BD52, 15, {0x0F, 0x01, 0x74, 0x04, 0x1B, 0x2B, 0x01, 0x44, 0x24, 0x01, 0x45, 0x24, 0x01, 0x01, 0x16},
     {0x06, 0x1F, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x0B, 0x0B, 0x0B, 0x0B}},    /* MenuAudio */
    {"/System/Shell.u", 0x3C1CB, 15, {0x0F, 0x01, 0x48, 0x09, 0x1B, 0x2B, 0x01, 0x69, 0x34, 0x01, 0x65, 0x34, 0x01, 0x01, 0x16},
     {0x06, 0x7C, 0x02, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x0B, 0x0B, 0x0B, 0x0B}},    /* MenuPerformanceAdvanced */
    {"/System/Shell.u", 0x7B76F, 14, {0x07, 0x2F, 0x01, 0x19, 0x1C, 0xB7, 0x16, 0x06, 0x00, 0x04, 0x1C, 0xE9, 0x04, 0x16},
     {0x06, 0x4F, 0x01, 0x19, 0x1C, 0xB7, 0x16, 0x06, 0x00, 0x04, 0x1C, 0xE9, 0x04, 0x16}},    /* MenuGameMode */
    {"/System/Shell.u", 0x27CB7, 14, {0x07, 0x14, 0x02, 0x19, 0x1C, 0xB7, 0x16, 0x06, 0x00, 0x04, 0x1C, 0xE9, 0x04, 0x16},
     {0x06, 0x31, 0x02, 0x19, 0x1C, 0xB7, 0x16, 0x06, 0x00, 0x04, 0x1C, 0xE9, 0x04, 0x16}},    /* MenuStart */
    {"/System/Shell.u", 0x612DD, 17, {0x0F, 0x01, 0x45, 0x0F, 0x1B, 0x03, 0x01, 0x75, 0x18, 0x01, 0x76, 0x18, 0x01, 0x01, 0x01, 0x04, 0x16},
     {0x06, 0x9B, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x0B, 0x0B, 0x0B, 0x0B}},    /* MenuOptions */
    {"/System/Shell.u", 0x61369, 8, {0x07, 0xAD, 0x01, 0x84, 0x81, 0x1B, 0x3B, 0x16},
     {0x06, 0xAD, 0x01, 0x84, 0x81, 0x1B, 0x3B, 0x16}},    /* MenuOptions */
    {"/System/Shell.u", 0x105A23, 8, {0x07, 0x42, 0x02, 0x81, 0x19, 0x19, 0x1B, 0x0B},
     {0x06, 0x42, 0x02, 0x81, 0x19, 0x19, 0x1B, 0x0B}},    /* MenuGame */
    {"/System/Shell.u", 0xA269D, 15, {0x0F, 0x01, 0x77, 0x0E, 0x1B, 0x0C, 0x01, 0x5F, 0x32, 0x01, 0x5E, 0x32, 0x01, 0x01, 0x16},
     {0x06, 0x31, 0x02, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x0B, 0x0B, 0x0B, 0x0B}},    /* MenuGameSettings */
    {"/System/Shell.u", 0x3C095, 15, {0x0F, 0x01, 0x53, 0x0D, 0x1B, 0x0C, 0x01, 0x5A, 0x35, 0x01, 0x59, 0x35, 0x01, 0x01, 0x16},
     {0x06, 0x7E, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x0B, 0x0B, 0x0B, 0x0B}},    /* MenuPerformanceAdvanced */
    {"/System/Shell.u", 0x7038E, 17, {0x0F, 0x01, 0x6F, 0x19, 0x1B, 0x03, 0x01, 0x66, 0x35, 0x01, 0x64, 0x35, 0x01, 0x01, 0x01, 0x04, 0x16},
     {0x06, 0x3B, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x0B, 0x0B, 0x0B, 0x0B}},    /* MenuPerformance */
    {"/System/GameTypes.u", 0x1D9B8, 7, {0x07, 0x49, 0x04, 0x2D, 0x01, 0x64, 0x11},
     {0x06, 0x49, 0x04, 0x2D, 0x01, 0x64, 0x11}},    /* P2AchievementManager.EvaluateAchievement */
    {"/System/GameTypes.u", 0x1EFF2, 8, {0x07, 0x49, 0x00, 0x84, 0x72, 0x2E, 0x85, 0x00},
     {0x07, 0x44, 0x00, 0x84, 0x72, 0x2E, 0x85, 0x00}},    /* P2AchievementManager.UpdateStatInt */
    {"/System/GameTypes.u", 0x1F062, 8, {0x07, 0x49, 0x00, 0x84, 0x72, 0x2E, 0x85, 0x00},
     {0x07, 0x44, 0x00, 0x84, 0x72, 0x2E, 0x85, 0x00}},    /* P2AchievementManager.UpdateStatFloat */
    {"/System/Shell.u", 0x1F4C7, 12, {0x14, 0x19, 0x01, 0x32, 0x06, 0x00, 0x04, 0x2D, 0x01, 0xCE, 0x04, 0x28},
     {0x14, 0x19, 0x01, 0x32, 0x06, 0x00, 0x04, 0x2D, 0x01, 0xCE, 0x04, 0x27}},    /* MenuImage */
    {"/System/Shell.u", 0x1F4EB, 24, {0x14, 0x19, 0x01, 0x32, 0x06, 0x00, 0x04, 0x2D, 0x01, 0xD9, 0x05, 0x28, 0x14, 0x19, 0x01, 0x32, 0x06, 0x00, 0x04, 0x2D, 0x01, 0xD4, 0x06, 0x27},
     {0x01, 0x4B, 0x90, 0x00, 0x0B, 0x14, 0x19, 0x01, 0x32, 0x06, 0x00, 0x04, 0x2D, 0x01, 0xD4, 0x06, 0xFF, 0x01, 0x4B, 0x10, 0x21, 0x6F, 0x09, 0x16}},    /* MenuImage */
    {"/System/Shell.u", 0x1EC21, 12, {0x18, 0x22, 0x30, 0x02, 0x00, 0x00, 0x12, 0x22, 0x9A, 0x01, 0x00, 0x00},
     {0x18, 0x22, 0x1E, 0x00, 0x00, 0x00, 0x12, 0x22, 0xB8, 0x01, 0x00, 0x00}},    /* MenuImageKeys */
    {"/System/Shell.u", 0x2575B, 12, {0x18, 0x22, 0x30, 0x02, 0x00, 0x00, 0x12, 0x22, 0x9A, 0x01, 0x00, 0x00},
     {0x18, 0x22, 0x30, 0x02, 0x00, 0x00, 0x12, 0x22, 0xB8, 0x01, 0x00, 0x00}},    /* MenuImageH2P */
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
/* Whether the game had this block just before, `count` being how many it has had; remembers it if not. */
typedef struct { uint32_t key, at; } had;
static had recent[4096];
static int had_before(had *table, uint32_t key, uint32_t count)
{
    had *h = &table[(key * 0x9E3779B1u) >> 20];
    if (h->key == key && count - h->at < 512) return 1;
    *h = (had){key, count};
    return 0;
}
/* Notes a block that the game needs now; returns 0 for one that it had just before. */
static int note(uint32_t key)
{
    if (noted_count == noted_room) {
        uint32_t *more = realloc(noted, 4 * (noted_room = noted_room ? 2 * noted_room : 16384));
        if (!more) { noting = 0; return 0; }
        noted = more;
    }
    if (had_before(recent, key, noted_count)) return 0;
    noted[noted_count++] = key;
    return 1;
}

/* Follows the game in the list. A start takes the same way nearly always, so the block is the next one there or close
 * after it. The game also comes back to a block that the list has only later on; when that was taken for its place, the
 * ones it has passed over are close before it. After many that are neither, both the last block and this one must be
 * close together further on: one alone is often there by chance. */
static void follow(uint32_t key)
{
    static uint32_t strays, last;
    const uint32_t before = last, back = needed_at < 256 ? needed_at : 256;
    uint32_t end = needed_at + 64 < list_count ? needed_at + 64 : list_count, i = needed_at;
    last = key;
    while (i < end && list[i] != key) ++i;
    if (i == end) {
        for (uint32_t k = 1; k <= back; ++k) if (list[needed_at - k] == key) { strays = 0; return; }
        if (++strays <= 32) return;
        const uint32_t most = loading_level() ? 1024 : 8192;    /* coming from another level the order differs in places */
        end = needed_at + most < list_count ? needed_at + most : list_count;
        for (uint32_t seen = end; i < end; ++i) {
            if (list[i] == before) seen = i;
            else if (list[i] == key && seen < i && i - seen <= 16) break;
        }
        if (i == end) return;
    }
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
static void read_level(void);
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
    uint32_t most = loading_level() ? (list_at < needed_at + 256 ? 16 : 32) : list_at < needed_at + 256 ? 32 : 128, open_slots = 0, next = 0, count = 0;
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

/* ---------------------------------------------------------------- memory for the start */
#ifdef __vita__
static SceUID memory = -1;
static uint8_t *memory_new(uint32_t size)
{
    void *base = NULL;
    memory = sceKernelAllocMemBlock("blocks", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, size, NULL);
    if (memory < 0 || sceKernelGetMemBlockBase(memory, &base) < 0) return NULL;
    return base;
}
static void memory_free(void *base) { if (base) sceKernelFreeMemBlock(memory); }
static int run(SceSize size, void *arguments) { (void)size; (void)arguments; if (loading_level()) read_level(); else read_ahead(); return sceKernelExitDeleteThread(0); }
static int start_thread(void)
{
    SceUID thread = sceKernelCreateThread("read ahead", run, 0x10000100 - 5, 0x8000, 0, SCE_KERNEL_CPU_MASK_USER_1, NULL);
    return thread >= 0 && sceKernelStartThread(thread, 0, NULL) >= 0;
}
#else
/* Not from malloc, which has the size of the Vita's heap in tests. */
static uint8_t *memory_new(uint32_t size) { void *p; return posix_memalign(&p, 4096, size) ? NULL : p; }
static void memory_free(void *base) { free(base); }
static void *run(void *arguments) { if (loading_level()) read_level(); else read_ahead(); return arguments; }
static int start_thread(void) { pthread_t thread; return !pthread_create(&thread, NULL, run, NULL) && !pthread_detach(thread); }
#endif

/* ---------------------------------------------------------------- pieces */
#define PIECE_MOST 1024u                    /* bytes from the first to the last that a start needs of a block; with more it is read whole */
#define RECORDS 32768u                      /* a power of 2 */
#define RECORDED 0xC00000u                  /* room for the pieces while they are collected */
#define TOO_BIG 0xFFFFu
typedef struct { uint32_t key, at; uint16_t from, size, room, zero; } piece;    /* at: its place in the pieces' bytes */

static piece *records;                      /* the start without a list: by key, then the bytes */
static uint8_t *record_bytes;
static uint32_t record_count, record_used;

static const piece *pieces;                 /* a later start: the file's */
static const uint8_t *piece_bytes;
static uint32_t piece_count, pieces_used, piece_reads;
static uint16_t piece_at[RECORDS];          /* by key: index + 1 */
static uint8_t piece_seen[RECORDS / 2];

static uint32_t place(uint32_t key) { return (key * 0x9E3779B1u) >> 17; }

/* The game got `size` bytes at `inside` of this block, which is at `block`. */
void blocks_used(uint32_t file, uint32_t at, uint32_t inside, uint32_t size, const char *block)
{
    if (!records || !size) return;
    const uint32_t key = file << 20 | at;
    uint32_t i = place(key);
    while (records[i].key && records[i].key != key) i = (i + 1) & (RECORDS - 1);
    piece *p = &records[i];
    if (!p->key) {
        if (record_count >= RECORDS / 4 * 3) return;
        ++record_count;
        *p = (piece){.key = key, .from = (uint16_t)inside};
    }
    if (p->size == TOO_BIG) return;
    const uint32_t from = inside < p->from ? inside : p->from, end = inside + size, old = (uint32_t)p->from + p->size, to = p->size && old > end ? old : end;
    if (p->size && from == p->from && to == old) return;
    const uint32_t whole = to - from;
    if (whole > p->room && whole <= PIECE_MOST) {
        uint32_t more = 32;
        while (more < whole) more *= 2;
        if (record_used + more > RECORDED) { p->size = TOO_BIG; return; }
        p->at = record_used;
        p->room = (uint16_t)more;
        record_used += more;
    }
    if (whole > PIECE_MOST) { p->size = TOO_BIG; return; }
    p->from = (uint16_t)from;
    p->size = (uint16_t)whole;
    memcpy(record_bytes + p->at, block + from, whole);
}
static const piece *record_of(uint32_t key)
{
    if (!records) return NULL;
    uint32_t i = place(key);
    while (records[i].key && records[i].key != key) i = (i + 1) & (RECORDS - 1);
    return records[i].key ? &records[i] : NULL;
}
/* The files that change() changes are left out: another version of this program may change them in another way. */
static int may_have_pieces(uint32_t file)
{
    static const char *const changed[] = {"/System/Shell.u", "/Textures/ButtonIcons.utx"};
    const size_t length = strlen(names[file]);
    for (uint32_t i = 0; i < 2; ++i) {
        const size_t end = strlen(changed[i]);
        if (length >= end && !strcasecmp(names[file] + length - end, changed[i])) return 0;
    }
    return 1;
}
static int is_piece(const piece *p) { return p && p->key && p->size && p->size != TOO_BIG && may_have_pieces(p->key >> 20); }

/* The bytes at `inside` of a block when a piece has all of them, or NULL. Good until blocks_started. */
const char *blocks_piece(uint32_t file, uint32_t at, uint32_t inside, uint32_t size)
{
    if (!piece_count) return NULL;
    const uint32_t key = file << 20 | at;
    for (uint32_t i = place(key); piece_at[i]; i = (i + 1) & (RECORDS - 1)) {
        const uint32_t n = piece_at[i] - 1u;
        const piece *p = &pieces[n];
        if (p->key != key) continue;
        if (inside < p->from || inside + size > (uint32_t)p->from + p->size) return NULL;
        pieces_used += !piece_seen[n];
        piece_seen[n] = 1;
        ++piece_reads;
        return (const char *)piece_bytes + p->at + (inside - p->from);
    }
    return NULL;
}

/* ---------------------------------------------------------------- the file with the list and the pieces */
/* A head, the names of the files with size and time, the list, the pieces, their bytes. All numbers have 32 bits; what follows
 * a name begins at a multiple of 4. */
typedef struct { uint32_t magic, names, blocks, pieces, bytes, sum; } file_head;

static uint32_t sum_of(uint32_t sum, const void *from, uint32_t size)
{
    const uint8_t *p = from;
    for (; size >= 4; size -= 4, p += 4) { uint32_t word; memcpy(&word, p, 4); sum = (sum ^ word) * 16777619u; sum ^= sum >> 15; }
    for (; size; --size) sum = (sum ^ *p++) * 16777619u;
    return sum;
}
static int put(FILE *f, const void *from, uint32_t size, uint32_t *sum)
{
    *sum = sum_of(*sum, from, size);
    return fwrite(from, size, 1, f) == 1;
}
static void write_list(void)
{
    static const char zeros[4];
    char part[320];
    file_head head = {.magic = MAGIC, .names = name_count, .sum = 2166136261u};
    snprintf(part, sizeof part, "%s.new", list_path);
    FILE *f = fopen(part, "wb");
    if (!f) return;
    char *buffer = malloc(0x40000);         /* the card takes as long for a small piece as for a large one */
    if (buffer) setvbuf(f, buffer, _IOFBF, 0x40000);
    const uint64_t began = host_ticks_us();
    int good = fwrite(&head, sizeof head, 1, f) == 1;
    for (uint32_t i = 1; i < name_count && good; ++i) {
        const char *name = names[i] + strlen(root);
        uint32_t row[3] = {(uint32_t)strlen(name)};
        good = files_stamp(names[i], &row[1], &row[2]) && put(f, row, sizeof row, &head.sum) && put(f, name, row[0], &head.sum) &&
               (row[0] % 4 == 0 || put(f, zeros, 4 - row[0] % 4, &head.sum));
    }
    memset(recent, 0, sizeof recent);
    for (uint32_t i = 0; i < noted_count && good; ++i) {
        /* A later start does not count the pieces, so without them more blocks are ones that the game had just before. */
        if (is_piece(record_of(noted[i])) || had_before(recent, noted[i], head.blocks)) continue;
        good = put(f, &noted[i], 4, &head.sum);
        ++head.blocks;
    }
    for (uint32_t i = 0; i < RECORDS && records && good; ++i) {
        if (!is_piece(&records[i])) continue;
        const piece row = {.key = records[i].key, .at = head.bytes, .from = records[i].from, .size = records[i].size};
        good = put(f, &row, sizeof row, &head.sum);
        head.bytes += row.size;
        ++head.pieces;
    }
    for (uint32_t i = 0; i < RECORDS && records && good; ++i)
        if (is_piece(&records[i])) good = put(f, record_bytes + records[i].at, records[i].size, &head.sum);
    good = good && !fseek(f, 0, SEEK_SET) && fwrite(&head, sizeof head, 1, f) == 1;
    good &= !fclose(f);
    free(buffer);
    if (good) { remove(list_path); good = !rename(part, list_path); }
    if (!good) remove(part);
    host_log("reading ahead: a new list of %u blocks, and %u pieces with %u KB, in %u ms%s\n", (unsigned)head.blocks, (unsigned)head.pieces, (unsigned)(head.bytes >> 10),
             (unsigned)((host_ticks_us() - began) / 1000),
             good ? "" : " could not be written");
}

/* Whether the file, now in memory, is whole and about the game's files as they are; takes the list and the pieces from it. */
static int take_file(uint8_t *file, uint32_t size)
{
    file_head head;
    uint8_t *p = file + sizeof head, *end = file + size;
    if (size < sizeof head) return 0;
    memcpy(&head, file, sizeof head);
    if (head.magic != MAGIC || !head.names || head.names > NAMES || head.blocks > 1000000u || head.pieces >= RECORDS / 2 || head.bytes > RECORDED) return 0;
    /* In the order of writing, name by name and row by row, the sum is the same as in one go only for whole words. */
    uint32_t sum = 2166136261u;
    for (uint32_t i = 1; i < head.names; ++i) {
        char path[600];
        uint32_t row[3], length, stamp;
        if (end - p < (int)sizeof row) return 0;
        memcpy(row, p, sizeof row);
        sum = sum_of(sum, p, sizeof row);
        p += sizeof row;
        const uint32_t with_end = (row[0] + 3u) & ~3u;
        if (!row[0] || row[0] > 300 || (uint32_t)(end - p) < with_end) return 0;
        sum = sum_of(sum, p, row[0]);
        if (with_end > row[0]) sum = sum_of(sum, p + row[0], with_end - row[0]);
        snprintf(path, sizeof path, "%s%.*s", root, (int)row[0], (const char *)p);
        p += with_end;
        if (!files_stamp(path, &length, &stamp) || length != row[1] || stamp != row[2]) { host_log("reading ahead: %s is another one now\n", path); return 0; }
        names[name_count++] = strdup(path);
    }
    if ((uint32_t)(end - p) != 4 * head.blocks + sizeof(piece) * head.pieces + head.bytes) return 0;
    list = (uint32_t *)p;
    pieces = (const piece *)(p + 4 * head.blocks);
    piece_bytes = (const uint8_t *)(pieces + head.pieces);
    sum = sum_of(sum, p, 4 * head.blocks + sizeof(piece) * head.pieces);
    for (uint32_t i = 0; i < head.blocks; ++i) if (!(list[i] >> 20) || list[i] >> 20 >= name_count) return 0;
    for (uint32_t i = 0; i < head.pieces; ++i) {
        const piece *one = &pieces[i];
        if (!(one->key >> 20) || one->key >> 20 >= name_count || (uint32_t)one->from + one->size > BLOCK || one->at > head.bytes || one->size > head.bytes - one->at) return 0;
        sum = sum_of(sum, piece_bytes + one->at, one->size);
        uint32_t at = place(one->key);
        while (piece_at[at]) at = (at + 1) & (RECORDS - 1);
        piece_at[at] = (uint16_t)(i + 1);
    }
    if (sum != head.sum) return 0;
    list_count = head.blocks;
    piece_count = head.pieces;
    return list_count != 0;
}

/* Reads the file to the front of the memory for blocks, which gets the rest. */
static int read_file(void)
{
    const int fd = open(list_path, O_RDONLY);
    if (fd < 0) return 0;
    const off_t size = lseek(fd, 0, SEEK_END);
    uint32_t done = 0;
    if (size > 0 && size <= (off_t)(MANY / 2 * BLOCK)) many = memory_new(MANY * BLOCK);
    while (many && done < (uint32_t)size) {
        const ssize_t n = pread(fd, many + done, (uint32_t)size - done, (off_t)done);
        if (n <= 0) break;
        done += (uint32_t)n;
    }
    close(fd);
    if (many && done == (uint32_t)size && take_file(many, done)) {
        const uint32_t taken = (done + BLOCK - 1) / BLOCK;
        data = (char (*)[BLOCK])(void *)(many + taken * BLOCK);
        slot_count = MANY - taken;
        return 1;
    }
    host_log("reading ahead: %s is not used\n", list_path);
    while (name_count > 1) free(names[--name_count]);
    memset(piece_at, 0, sizeof piece_at);
    list = NULL;
    memory_free(many);
    many = NULL;
    return 0;
}

/* `game` is the folder of the game, `path` that of the list. */
void blocks_start(const char *game, const char *path)
{
    gate_new(&guard, 1);
    gate_new(&arrived, 0);
    gate_new(&room, 0);
    snprintf(root, sizeof root, "%s", game);
    snprintf(list_path, sizeof list_path, "%s", path);
    noting = 1;
    const uint64_t began = host_ticks_us();
    usable = read_file();
    if (!usable) {
        many = memory_new(RECORDS * sizeof(piece) + RECORDED);
        if (!many) { host_log("reading ahead: no memory\n"); return; }
        memset(many, 0, RECORDS * sizeof(piece));
        records = (piece *)(void *)many;
        record_bytes = many + RECORDS * sizeof(piece);
        return;
    }
    host_log("reading ahead: %u pieces with %u blocks for the rest, read in %u ms\n", (unsigned)piece_count, (unsigned)slot_count, (unsigned)((host_ticks_us() - began) / 1000));
    reading = 1;
    if (!start_thread()) { host_log("reading ahead: no thread\n"); reading = 0; }
}

/* The memory for many blocks goes back, with the guard. */
static void few_blocks(void)
{
    held = MANY;
    if (data != few_data) {
        for (uint32_t i = 0; i < MANY; ++i) slots[i].state = EMPTY;
        memset(heads, 0, sizeof heads);
        data = few_data;
        slot_count = FEW;
    }
    memory_free(many);
    many = NULL;
    free(noted);
    noted = list = NULL;
    noted_count = noted_room = 0;
}
/* The game shows its first scene: back to few blocks, and the file is written, or removed if this start needed much that it lacks. */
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
    if (piece_count) host_log("reading ahead: %u of %u pieces used, %u times\n", (unsigned)pieces_used, (unsigned)piece_count, (unsigned)piece_reads);
    if (!usable && noted_count) write_list();
    /* This start did not keep its pieces, so the next one makes the file. */
    if (usable && missed > (list_count + piece_count) / 20) { remove(list_path); host_log("reading ahead: much was missing, the next start makes a new list\n"); }
    piece_count = 0;
    records = NULL;
    few_blocks();
    gate_open(&guard);
}

/* ---------------------------------------------------------------- loading a level */
/* The same for each later level, with a list for each: most blocks a level needs are always the same. A saved game is another
 * file each time, but the engine reads nearly all of it, some of it twice, so the second thread reads it whole first. The
 * save has the address its level was opened by, which tells the list.
 *
 * This takes free memory from the beginning of the load until its first pictures, and leaves some for what else grows meanwhile. */
#define LEVEL_MOST (24u << 20)
#define LEVEL_LEAST (3u << 20)              /* for blocks */
#define LEFT_FREE (10u << 20)
#define LEVEL_MAGIC 0x314C3250u             /* "P2L1" */
#define SAVE_PART 0x40000u
#define NAME_WITHIN 0x180000u               /* of a save that has no room: the name of its level is at about 440 KB */
static struct {
    int active, arrived, done;              /* arrived: the level is there; done: LoadMap has ended, and its first pictures are still to come */
    uint32_t pictures, save_size, save_there, save_used;
    uint8_t *save;
    int save_ended;                         /* the file is no longer what was read, or could not be */
    char save_path[900], file[900], name[64];
    uint64_t began;
} level;
static int loading_level(void) { return level.active; }

/* A head, the names of the files, each with a 0 behind it, and the list. Only a hint, as the one of a start without its pieces. */
typedef struct { uint32_t magic, names, letters, blocks, sum; } level_head;
static void level_path(char *out, size_t size, const char *end)
{
    const char *slash = strrchr(list_path, '/');
    snprintf(out, size, "%.*s/levels", slash ? (int)(slash - list_path) : 0, list_path);
    if (*end) { mkdir(out, 0777); snprintf(out + strlen(out), size - strlen(out), "/%s.%s", level.name, end); }
}
static uint32_t *level_read(uint32_t *count)
{
    char path[400];
    level_head head;
    uint8_t *rest = NULL;
    level_path(path, sizeof path, "list");
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    int good = fread(&head, sizeof head, 1, f) == 1 && head.magic == LEVEL_MAGIC && head.names < NAMES && head.letters < 0x100000u && head.letters % 4 == 0 && head.blocks < 200000u;
    const uint32_t size = good ? head.letters + 4 * head.blocks : 0;
    good = good && size && (rest = malloc(size)) && fread(rest, size, 1, f) == 1 && sum_of(2166136261u, rest, size) == head.sum;
    fclose(f);
    uint32_t *numbers = good ? malloc(4 * (head.names + 1)) : NULL;
    const char *at = (const char *)rest, *end = at + (good ? head.letters : 0);
    for (uint32_t i = 0; numbers && i < head.names; ++i) {
        const char *zero = memchr(at, 0, (size_t)(end - at));
        char name[600];
        if (!zero) { good = 0; break; }
        snprintf(name, sizeof name, "%s%s", root, at);
        numbers[i] = blocks_file(name);
        at = zero + 1;
    }
    if (good && numbers) {
        memmove(rest, rest + head.letters, 4 * head.blocks);
        uint32_t *keys = (uint32_t *)(void *)rest;
        for (uint32_t i = 0; i < head.blocks && good; ++i) {
            if (keys[i] >> 20 >= head.names) good = 0;
            else keys[i] = numbers[keys[i] >> 20] << 20 | (keys[i] & 0xFFFFFu);
        }
    }
    free(numbers);
    if (!good || !numbers) { free(rest); host_log("reading ahead: %s is not used\n", path); return NULL; }
    *count = head.blocks;
    return (uint32_t *)(void *)rest;
}
static void level_write(void)
{
    char path[400], part[400];
    level_head head = {.magic = LEVEL_MAGIC, .blocks = noted_count};
    uint32_t *numbers = calloc(name_count, 4), room = 4;
    for (uint32_t i = 1; i < name_count; ++i) room += (uint32_t)strlen(names[i]) + 1;
    char *letters = calloc(1, room);
    if (numbers && letters) {
        for (uint32_t i = 0; i < noted_count; ++i) {
            const uint32_t file = noted[i] >> 20;
            if (!numbers[file]) {
                numbers[file] = ++head.names;
                head.letters += (uint32_t)sprintf(letters + head.letters, "%s", names[file] + strlen(root)) + 1;
            }
            noted[i] = (numbers[file] - 1) << 20 | (noted[i] & 0xFFFFFu);
        }
        head.letters = (head.letters + 3u) & ~3u;
        head.sum = sum_of(sum_of(2166136261u, letters, head.letters), noted, 4 * noted_count);
        level_path(part, sizeof part, "new");
        level_path(path, sizeof path, "list");
        FILE *f = fopen(part, "wb");
        int good = f && fwrite(&head, sizeof head, 1, f) == 1 && fwrite(letters, head.letters, 1, f) == 1 && fwrite(noted, 4 * noted_count, 1, f) == 1;
        if (f) good &= !fclose(f);
        if (good) { remove(path); good = !rename(part, path); }
        if (f && !good) remove(part);
        host_log("reading ahead: a new list for %s, %u blocks%s\n", level.name, (unsigned)head.blocks, good ? "" : ", could not be written");
    }
    free(numbers);
    free(letters);
}

/* The level's name in the save, from the address it was opened by: the protocol "postal2", no host, the map with or without its
 * ending. Each text has its length with the 0 at its end in front. */
static void level_name_in(const uint8_t *from, uint32_t size)
{
    static const uint8_t before[] = "\x08postal2\0";       /* and the 0 of this text is the empty host */
    const uint8_t *end = from + size;
    for (const uint8_t *p = from; end - p > 80 && (p = memchr(p, before[0], (size_t)(end - p - 80))); ++p) {
        if (memcmp(p, before, sizeof before)) continue;
        const uint8_t *map = p + sizeof before;
        const uint32_t length = *map++;
        uint32_t n = 0;
        if (length < 2 || length > 48 || map[length - 1]) continue;
        while (isalnum(map[n]) || map[n] == '-' || map[n] == '_') ++n;
        if (n && (n == length - 1 || map[n] == '.')) { snprintf(level.name, sizeof level.name, "%.*s+save", (int)n, (const char *)map); return; }
    }
}
static void tell_the_game(void)
{
    if (waits_for_block) { waits_for_block = 0; gate_open(&arrived); }
}
/* The second thread, from the beginning of a load */
static void read_level(void)
{
    if (level.save) {
        const int fd = open(level.save_path, O_RDONLY);
        uint32_t done = 0;
        while (fd >= 0 && !stop && done < level.save_size) {
            const uint32_t left = level.save_size - done;
            const ssize_t n = pread(fd, level.save + done, left < SAVE_PART ? left : SAVE_PART, (off_t)done);
            if (n <= 0) break;
            done += (uint32_t)n;
            gate_wait(&guard);
            level.save_there = done;
            tell_the_game();
            gate_open(&guard);
        }
        if (fd >= 0) close(fd);
        gate_wait(&guard);
        if (done < level.save_size) level.save_ended = 1;
        tell_the_game();
        gate_open(&guard);
        if (done == level.save_size) level_name_in(level.save, done);
    } else if (level.save_path[0]) {
        uint8_t *front = malloc(NAME_WITHIN);
        const int fd = front ? open(level.save_path, O_RDONLY) : -1;
        const ssize_t n = fd >= 0 ? pread(fd, front, NAME_WITHIN, 0) : 0;
        if (n > 0) level_name_in(front, (uint32_t)n);
        if (fd >= 0) close(fd);
        free(front);
    }
    uint32_t count = 0, *read = level.name[0] && !stop ? level_read(&count) : NULL;
    gate_wait(&guard);
    if (read) {
        list = read;
        list_count = count;
        for (uint32_t i = 0; i < noted_count; ++i) follow(noted[i]);        /* where the game is by now */
    }
    gate_open(&guard);
    read_ahead();                           /* without a list it only ends */
}

/* The save, or -1 when it has to be read from the file */
int32_t blocks_save(const char *path, int64_t at, void *to, uint32_t size)
{
    if (!level.save || level.save_ended || strcmp(path, level.save_path)) return -1;
    if (at >= level.save_size) return 0;
    if (size > level.save_size - (uint32_t)at) size = level.save_size - (uint32_t)at;
    gate_wait(&guard);
    while (!level.save_ended && level.save_there < (uint32_t)at + size) {
        waits_for_block = 1;
        gate_open(&guard);
        gate_wait(&arrived);
        gate_wait(&guard);
    }
    const int ended = level.save_ended;
    gate_open(&guard);
    if (ended) return -1;
    memcpy(to, level.save + at, size);
    ++level.save_used;
    return (int32_t)size;
}
/* The file is written, moved or deleted; NULL for any. */
void blocks_save_ends(const char *path) { if (level.save && (!path || !strcasecmp(path, level.save_path))) level.save_ended = 1; }

static void level_ends(void)
{
    gate_wait(&guard);
    stop = 1;
    if (waits_for_room) { waits_for_room = 0; gate_open(&room); }
    while (reading) { gate_open(&guard); usleep(1000); gate_wait(&guard); }
    noting = 0;
    host_log("reading ahead: %s in %u ms with %u blocks of memory, %u blocks in %u reads, %u of a list of %u; the game waited for %u, %u ms, and read %u itself; "
             "save: %u KB, used %u times%s\n", level.name[0] ? level.name : "a level", (unsigned)((host_ticks_us() - level.began) / 1000), (unsigned)slot_count,
             (unsigned)ahead_blocks, (unsigned)ahead_reads, (unsigned)list_at, (unsigned)list_count, (unsigned)late, (unsigned)(late_us / 1000), (unsigned)missed,
             (unsigned)(level.save_there >> 10), (unsigned)level.save_used, level.save_ended ? ", not to the end" : "");
    if (level.arrived && level.name[0] && noted_count > 200 && (!list || missed > list_count / 8)) level_write();
    level.active = 0;
    level.save = NULL;
    free(list);
    few_blocks();
    gate_open(&guard);
}
static uint32_t memory_for_level(void)
{
#ifdef __vita__
    SceKernelFreeMemorySizeInfo left = {.size = sizeof left};
    if (sceKernelGetFreeMemorySize(&left) < 0 || left.size_user <= (int)LEFT_FREE) return 0;
    const uint32_t most = (uint32_t)left.size_user - LEFT_FREE;
    return most < LEVEL_MOST ? most & ~0xFFFFu : LEVEL_MOST;
#else
    return LEVEL_MOST;
#endif
}
/* `file` is the level's file; `save_size` is 0 for one of the game's own levels. */
void blocks_level(const char *file, uint32_t save_size)
{
    if (!finished || (level.active && !level.arrived && !strcmp(level.file, file))) return;       /* the engine asks twice for each */
    if (level.active) level_ends();         /* that one never came */
    const uint32_t memory_size = memory_for_level(), save_room = (save_size + BLOCK - 1) & ~(BLOCK - 1);
    if (memory_size < LEVEL_LEAST || !(many = memory_new(memory_size))) { host_log("reading ahead: no memory for a level\n"); return; }
    memset(&level, 0, sizeof level);
    level.active = 1;
    level.began = host_ticks_us();
    snprintf(level.file, sizeof level.file, "%s", file);
    if (!save_size) {
        const char *name = file + strlen(file);
        while (name > file && !strchr("/\\:", name[-1])) --name;
        const char *dot = strrchr(name, '.');
        snprintf(level.name, sizeof level.name, "%.*s", dot ? (int)(dot - name) : 40, name);
    } else {
        snprintf(level.save_path, sizeof level.save_path, "%s", file);
        if (save_room <= memory_size - LEVEL_LEAST) { level.save = many; level.save_size = save_size; }
    }
    const uint32_t before = level.save ? save_room : 0;
    held = MANY;
    memset(slots, 0, sizeof slots);
    memset(heads, 0, sizeof heads);
    memset(recent, 0, sizeof recent);
    data = (char (*)[BLOCK])(void *)(many + before);
    slot_count = (memory_size - before) / BLOCK;
    noted_count = list_count = list_at = needed_at = late = missed = ahead_blocks = ahead_reads = 0;
    late_us = 0;
    stop = 0;
    noting = reading = 1;
    if (!start_thread()) { host_log("reading ahead: no thread\n"); reading = 0; level.save_ended = 1; }
}
void blocks_level_arrived(void) { level.arrived = 1; }
/* The end of UGameEngine::LoadMap, called from the translated code (HOOKS in tools/tune.py) */
void level_done(void);
void level_done(void) { level.done = 1; level.pictures = 0; }

/* Each picture: the first ones after a load still read much. When no level comes, it ends too. */
void blocks_picture(void)
{
    if (level.active && ++level.pictures >= (level.done ? 3u : 1000u)) level_ends();
}

/* How far the start is, from 0 to 1000. Without a list, by what the game needed when this was written. */
uint32_t blocks_progress(void)
{
    uint32_t all = usable ? list_count + piece_count : 16200, done = finished ? all : noted_count + pieces_used;
    return done < all ? done * 1000u / all : 1000u;
}
void blocks_line(void)
{
    if (!finished && list_count)
        host_log("reading ahead: the game is at %u, the reader at %u of %u; waited %u times, %u ms, missed %u\n", (unsigned)needed_at, (unsigned)list_at,
                 (unsigned)list_count, (unsigned)late, (unsigned)(late_us / 1000), (unsigned)missed);
}
