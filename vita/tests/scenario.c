#define _GNU_SOURCE
/* Plays steps in a run on the PC. `shot NAME` draws a frame and saves it as NAME.ppm. P2_STEPS="40:exit|100:open ?load=21" does each step so many frames after the last one:
 * a console command, or `exit`, which lets the player touch the first level exit (Telepad) as if walking through it, or
 * `pad BUTTONS LEFT_X LEFT_Y RIGHT_X RIGHT_Y TRIGGERS`, which holds the controller so until the next such step: buttons in hexadecimal as in
 * input.h, sticks from -100 to 100, triggers 1 left, 2 right. Without numbers, everything is let go.
 * `tap X Y` touches the screen for 50 ms, `finger X Y` puts a finger down, `finger` lifts it; `swipe FROM TO MS` moves one over the back.
 * `blast` blows up the nearest car, `cars` lists them, `meshes` tries lines around every static mesh of the level (mesh_checks.c); these work on the console too, as `do blast`.
 * `oldheads` lets sounds that are heard for the first time read their heads from the card again (sound_heads.c), as `do oldheads` on the console.
 * `find TEXT` lists the actors whose class, mesh or texture has TEXT in its name.
 * `give CLASS` gives the player a weapon, as Inventory.RifleWeapon; `state` shows the states of the player and of rifles.
 * `go X Y Z YAW` puts the player there, looking that way (0 to 65535).
 * `hurt` shows the red edges of a hit from all sides, one after the other, and the badge of the wanted level.
 * `core 1` draws in the game's thread, `core 2` in the second one (second_core.c).
 * `small` compares tools/small_calls.h with the original functions.
 * `touch DRAWINGS` records what the renderer and the rest both touch (touch.c, tools/touch_record.py).
 * `record` (tools/record.py) puts aside what was counted so far, the loading, and starts counting anew. */
#include "shim.h"
#include "objects.h"
#include "input.h"
#include "corners.h"
#include "far_ticks.h"
#include "phases.h"
#include "second_core.h"
#include <stdio.h>

#define GLOG 0x980F0000u
#define FNAME_NEW 0x98002653u                   /* FName::FName(text, how) */
#define FIND_FUNCTION 0x98001FAFu               /* UObject::FindFunctionChecked(name, global) */
#define PROCESS_EVENT 0x98002DF1u               /* UObject::ProcessEvent(function, arguments, result) */

/* As if someone had hit the player and the police were after him (P2Player.HurtBarTime, GameState.CopRadioTime). */
static void hurt(void)
{
    static uint32_t which;
    uint32_t level;
    const uint32_t player = far_ticks_player(&level), time = object_variable("P2Player", "HurtBarTime"), game = object_variable("LevelInfo", "Game");
    const uint32_t state = object_variable("P2GameInfoSingle", "TheGameState"), wanted = object_variable("GameState", "CopRadioTime"), most = object_variable("GameState", "CopRadioMax");
    if (!player || !time || !game || !state || !wanted || !most) { host_log("hurt: %X %X %X %X %X %X\n", (unsigned)player, (unsigned)time, (unsigned)game, (unsigned)state, (unsigned)wanted, (unsigned)most); return; }
    MEMF(player + time + 4 * (which % 5)) = 1;
    if (which % 3 == 0) MEMF(player + time + 4 * ((which + 2) % 5)) = 1;
    ++which;
    const uint32_t of = MEM32(MEM32(MEM32(MEM32(level + 0x2C)) + game) + state);
    if (of) MEMF(of + wanted) = MEMF(of + most) * (float)(1 + which * 7 % 10) / 10;
}

static host_pad pad;
int host_pad_read(host_pad *out)
{
    static uint32_t before;
    *out = pad;
    const uint32_t touched = corners_buttons(host_ticks_us());
    if (touched != before) fprintf(stderr, "TOUCH buttons %X\n", (unsigned)touched);
    before = touched;
    out->buttons |= (uint16_t)touched;
    return 1;
}
static void touch_step(const char *step)
{
    float a = 0, b = 0, ms = 0;
    const uint64_t now = host_ticks_us();
    if (sscanf(step, "tap %f %f", &a, &b) == 2) {
        corners_touch(0, &(corners_finger){1, a, b}, 1, now - 50000);
        corners_touch(0, NULL, 0, now);
    } else if (sscanf(step, "swipe %f %f %f", &a, &b, &ms) == 3) {
        for (int i = 0; i <= 10; ++i) corners_touch(1, &(corners_finger){2, a + (b - a) * (float)i / 10, 270}, 1, now - (uint64_t)(ms * 1000 * (float)(10 - i) / 10));
        corners_touch(1, NULL, 0, now + 1);
    } else if (sscanf(step, "finger %f %f", &a, &b) == 2) corners_touch(0, &(corners_finger){3, a, b}, 1, now);
    else corners_touch(0, NULL, 0, now);
}
static void hold(const char *text)
{
    unsigned buttons = 0, triggers = 0;
    int stick[4] = {0};
    sscanf(text, "%x %d %d %d %d %u", &buttons, &stick[0], &stick[1], &stick[2], &stick[3], &triggers);
    pad = (host_pad){.buttons = (uint16_t)buttons, .left_trigger = triggers & 1 ? 255 : 0, .right_trigger = triggers & 2 ? 255 : 0,
                     .left_x = (int16_t)(stick[0] * 327), .left_y = (int16_t)(stick[1] * 327), .right_x = (int16_t)(stick[2] * 327), .right_y = (int16_t)(stick[3] * 327)};
}

static uint32_t find_object(const char *class, uint32_t package, int last)
{
    uint32_t list = MEM32(GOBJECTS), count = MEM32(GOBJECTS + 4), found = 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t object = MEM32(list + 4 * i);
        char name[64];
        if (!object || (package && object_package(object) != package)) continue;
        object_name(name, CLASS(object));
        if (strcmp(name, class)) continue;
        found = object;
        if (!last) break;
    }
    return found;
}

static void touch_exit(uint32_t engine)
{
    static const wchar16 touch[] = {'T', 'o', 'u', 'c', 'h', 0};
    uint32_t package = object_package(MEM32(engine + 0x110));
    uint32_t pad = find_object("Telepad", package, 0), pawn = find_object("AWPostalDude", package, 0);
    if (!pad || !pawn) { fprintf(stderr, "STEP no exit or no player\n"); return; }
    uint32_t name = 0;
    const uint32_t naming[2] = {ADDRESS(touch), 1};
    g_ecx = ADDRESS(&name);
    guest_call(FNAME_NEW, 2, naming, 1);
    const uint32_t finding[2] = {name, 0};
    g_ecx = pad;
    uint32_t function = guest_call(FIND_FUNCTION, 2, finding, 1);
    uint32_t parameters[16] = {pawn};
    const uint32_t event[3] = {function, ADDRESS(parameters), 0};
    g_ecx = pad;
    guest_call(PROCESS_EVENT, 3, event, 1);
}

/* `actors`: every object that the level updates each frame. */
static void list_actors(uint32_t level)
{
    uint32_t list = MEM32(level + 0x2C), count = MEM32(level + 0x30);
    for (uint32_t i = MEM32(level + 0x108); i < count; ++i) {
        uint32_t a = MEM32(list + 4 * i);
        if (!a) continue;
        char name[64];
        object_name(name, CLASS(a));
        fprintf(stderr, "ACTOR %s tick %08X flags %08X physics %u role %u state %u at %.0f %.0f %.0f drawn %.1f now %.1f id %08X\n", name, (unsigned)MEM32(MEM32(a) + 0x74),
                (unsigned)MEM32(a + 0x28), MEM8(a + 0x3C), MEM8(a + 0x3D), MEM8(a + 0x3E), (double)MEMF(a + 0xE0), (double)MEMF(a + 0xE4), (double)MEMF(a + 0xE8),
                (double)MEMF(a + 0x44), MEMD(level + 0xD0), (unsigned)a);
    }
}

/* `find TEXT`: actors whose class, mesh, texture or tag has TEXT in its name, those that never move too. */
static void find_actors(uint32_t level, const char *text)
{
    const uint32_t list = MEM32(level + 0x2C), count = MEM32(level + 0x30), tag = object_variable("Actor", "Tag"), texture = object_variable("Actor", "Texture");
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t a = MEM32(list + 4 * i);
        char name[4][64] = {"", "", "", ""};
        if (!a) continue;
        object_name(name[0], CLASS(a));
        if (MEM32(a + 0x150)) object_name(name[1], MEM32(a + 0x150));
        if (MEM32(a + 0x14C)) object_name(name[2], MEM32(a + 0x14C));
        if (texture && MEM32(a + texture)) object_name(name[3], MEM32(a + texture));
        for (int k = 0; k < 4; ++k) if (strcasestr(name[k], text)) {
            fprintf(stderr, "FOUND %s static %s mesh %s texture %s tag %u at %.0f %.0f %.0f turned %u\n", name[0], name[1], name[2], name[3], (unsigned)(tag ? MEM32(a + tag) : 0),
                    (double)MEMF(a + 0xE0), (double)MEMF(a + 0xE4), (double)MEMF(a + 0xE8), (unsigned)(MEM32(a + 0xF0) & 65535));
            break;
        }
    }
}

/* `state`: where the engine keeps the state of the player and of the weapon, and what a variable that is one bit looks like. */
static int is_object(uint32_t at)
{
    for (uint32_t i = 0, n = MEM32(GOBJECTS + 4); i < n; ++i) if (MEM32(MEM32(GOBJECTS) + 4 * i) == at) return 1;
    return 0;
}
static void show_state(const char *what, uint32_t object)
{
    char name[64], of[64];
    if (!object) return;
    const uint32_t frame = MEM32(object + 0xC);
    object_name(name, object);
    fprintf(stderr, "STATE %s %s frame %08X\n", what, name, (unsigned)frame);
    for (uint32_t at = 0; frame && at < 0x40; at += 4) {
        const uint32_t v = MEM32(frame + at);
        if (!v || !is_object(v)) continue;
        object_name(name, v); object_name(of, CLASS(v));
        fprintf(stderr, "STATE   +%02X %s %s\n", (unsigned)at, of, name);
    }
}
static void states(void)
{
    uint32_t level, player = far_ticks_player(&level);
    show_state("player", player);
    const uint32_t pawn = player ? MEM32(player + 0x268) : 0;
    if (pawn) show_state("in hand", MEM32(pawn + 0x30C));
    for (uint32_t i = 0, n = MEM32(GOBJECTS + 4); i < n; ++i) {
        const uint32_t o = MEM32(MEM32(GOBJECTS) + 4 * i);
        char name[64], of[64];
        if (!o || !OWNER(o)) continue;
        object_name(name, o); object_name(of, OWNER(o));
        if (!strcmp(of, "RifleWeapon") || (!strcmp(of, "Pawn") && !strcmp(name, "Weapon"))) {
            if (strcmp(name, "bZoomed") && strcmp(name, "bBlockZoomIn") && strcmp(name, "ZoomFOV") && strcmp(name, "Weapon")) continue;
            fprintf(stderr, "STATE %s.%s:", of, name);
            for (uint32_t at = 0x28; at < 0x74; at += 4) fprintf(stderr, " %X:%X", (unsigned)at, (unsigned)MEM32(o + at));
            fprintf(stderr, "\n");
        }
        object_name(of, CLASS(o));
        if (strstr(of, "RifleWeapon") && MEM32(o + 0xC)) fprintf(stderr, "STATE rifle zoomed %u\n", (unsigned)MEM32(o + 0x71C) & 1);
    }
}

void soft3d_shot(const char *name);
void small_calls_test(void);
void touch_start(uint32_t drawings) __attribute__((weak));

/* Only in a build that counts which ways the translated code takes. */
int __llvm_profile_write_file(void) __attribute__((weak));
void __llvm_profile_set_filename(const char *) __attribute__((weak));
void __llvm_profile_reset_counters(void) __attribute__((weak));
static void put_counts_aside(void)
{
    static char name[300];
    const char *play = getenv("P2_COUNTS");
    if (!play || !__llvm_profile_write_file) return;
    int failed = __llvm_profile_write_file();
    __llvm_profile_reset_counters();
    snprintf(name, sizeof name, "%s", play);
    __llvm_profile_set_filename(name);
    fprintf(stderr, "RECORD loading put aside%s\n", failed ? ": FAILED" : "");
}

void scenario_frame(void)
{
    static char *next;
    static int state, frames;
    static uint32_t level;
    if (!state) {
        const char *steps = getenv("P2_STEPS");
        next = steps && *steps ? strdup(steps) : NULL;
        state = 1;
    }
    phases_fight();
    if (!next) return;
    uint32_t engine = find_object("GameEngine", 0, 0);
    if (engine && MEM32(engine + 0x110) != level) {     /* count from the start of a level */
        level = MEM32(engine + 0x110);
        frames = 0;
    }
    if (++frames < atoi(next)) return;
    char *step = strsep(&next, "|");
    frames = 0;
    extern uint32_t newlib_taken(void);
    fprintf(stderr, "STEP %s, engine has %u KB, at most so far %u KB, heap as on the Vita %u KB\n", step, (unsigned)(host_allocated >> 10),
            (unsigned)(host_allocated_peak >> 10), (unsigned)(newlib_taken() >> 10));
    step = strchr(step, ':');
    if (!step || !engine) return;
    if (!strcmp(++step, "exit")) touch_exit(engine);
    else if (!strcmp(step, "end")) host_exit(0);
    else if (!strcmp(step, "actors")) list_actors(level);
    else if (!strncmp(step, "find ", 5)) find_actors(level, step + 5);
    else if (!strcmp(step, "state")) states();
    else if (!strncmp(step, "go ", 3)) phases_go(step + 3);
    else if (!strncmp(step, "give ", 5)) phases_give(step + 5);
    else if (!strcmp(step, "small")) small_calls_test();
    else if (!strcmp(step, "hurt")) hurt();
    else if (!strcmp(step, "record")) put_counts_aside();
    else if (!strncmp(step, "touch ", 6)) { if (touch_start) touch_start((uint32_t)atoi(step + 6)); }
    else if (!strncmp(step, "pad", 3)) hold(step + 3);
    else if (!strncmp(step, "tap", 3) || !strncmp(step, "swipe", 5) || !strncmp(step, "finger", 6)) touch_step(step);
    else if (!strncmp(step, "shot ", 5)) soft3d_shot(step + 5);
    else if (!strncmp(step, "core ", 5)) second_core_off = step[5] == '1';
    else phases_command(step);
}
