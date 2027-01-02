/* Times the parts of the game's own thread with a clock, when built with PHASES defined (`P2_PHASES=1 python tools/vita_build.py`), and
 * puts the player at a chosen place, so that a scene can be measured again.
 *
 * vita_profile.py says in which function the game is, but its column of callers is a guess: old return addresses lie on the
 * stack too. This one is exact for the functions listed here. The linker puts the covers in front of them (--wrap, see vita_build.py), so
 * the game's code is the same as in the usual build. Calls within one C file are not seen, but for the scene's (vita_build.py makes a copy of that file). What the second core does is not timed.
 *
 * ux0:data/postal2/go.txt, "X Y Z YAW TIMED": the player goes there, and the log says so. YAW 0 to 65535. With TIMED 0 nothing is timed: that
 * shows what the clock itself costs. "give Inventory.PistolWeapon" puts a weapon in the player's hand, "do SwitchWeapon 2"
 * is a line for the console; "do kill" lets the nearest person die; "do ownstrip 1" leaves the strip of weapons to the game (weapon_strip.c).
 * "do trial 1": the new ways, the strip as the game does it, and calls without memory (cpu.c) take turns every 8 frames; the log has the mean frame of each. "do trial 2": the same for scene_walk.c, "do trial 3" for drawn_objects.c,
 * "do hud 1": what the icons and texts over the scene cost, as a tree; "do trial 15": hud_again.c. "do trial 4" with sound and without, "do trial 5" with kept answers whether a sound is heard (sound_actors.c) and without, "do trial 6" with fewer updates of sound and all, "do trial 7" with fewer updates of people and as before, "do trial 8" with scripts done by hand and as before, "do trial 9" with the list of objects, "do trial 10" with what makes fights slow. TIMED 2 also times what is called thousands of times a frame, which makes a frame some 25 ms longer. */
#include "shim.h"
#include "objects.h"
#include "far_ticks.h"
#include "phases.h"
#include "hud_again.h"
#include <stdio.h>

/* What the lists of a second hold may be gone when they are written to the log: after a level change so was a kind of object, and reading its name crashed. */
static int still_there(uint32_t object)
{
    const uint32_t number = MEM32(object + 4);
    return number < MEM32(GOBJECTS + 4) && MEM32(MEM32(GOBJECTS) + 4 * number) == object;
}
static void name_of_noted(char out[64], uint32_t object)
{
    if (object && still_there(object)) object_name(out, object);
    else snprintf(out, 64, "(gone)");
}
static uint32_t owner_of_noted(uint32_t object) { return object && still_there(object) ? OWNER(object) : 0; }

#define FAR_MOVE 0x9822B66Du                /* ULevel::FarMoveActor(actor, x, y, z, only a test, no check, with what is attached) */
int phases_go(const char *text)
{
    float to[3];
    int yaw = 0, timed = 1;
    if (sscanf(text, "%f %f %f %d %d", &to[0], &to[1], &to[2], &yaw, &timed) < 3) return -1;
    uint32_t level, player = far_ticks_player(&level), pawn = player ? MEM32(player + 0x268) : 0;
    if (!pawn) return -1;
    uint32_t words[7] = {pawn, 0, 0, 0, 0, 0, 0};
    memcpy(words + 1, to, sizeof to);
    g_ecx = level;
    const int moved = (int)guest_call(FAR_MOVE, 7, words, 1);
    MEM32(player + 0xEC) = 0;               /* AActor::Rotation: pitch, yaw, roll */
    MEM32(player + 0xF0) = (uint32_t)yaw;
    MEM32(pawn + 0xF0) = (uint32_t)yaw;
    host_log("GO %s: %s, now at %.0f %.0f %.0f\n", text, moved ? "moved" : "NOT moved", (double)MEMF(pawn + 0xE0), (double)MEMF(pawn + 0xE4), (double)MEMF(pawn + 0xE8));
    return timed;
}

#undef __wrap_sub_984003C0                  /* here it is the timer */
#undef __wrap_sub_98056310
#undef __wrap_sub_98AF6050
#undef __wrap_sub_983A7C60
#undef __wrap_sub_984705D0
#undef __wrap_sub_984F25A0
#undef __wrap_sub_984413C0
#undef __wrap_sub_98474500
#undef __wrap_sub_98494180
#undef __wrap_sub_983FB7A0
#undef __wrap_sub_983FB9C0
#undef __wrap_sub_98459420
#undef __wrap_sub_983FD680
#undef __wrap_sub_984026B0
#undef __wrap_sub_984B71B0
#undef __wrap_sub_983A6E80
#undef __wrap_sub_98406250
#undef __wrap_sub_98AF7B70
#undef __wrap_sub_984010B0
#undef __wrap_sub_983A7FB0
#undef __wrap_sub_983A88C0
#undef __wrap_sub_98476FF0

#define FNAME_NEW 0x98002653u                   /* FName::FName(text, how) */
#define FIND_FUNCTION 0x98001FAFu               /* UObject::FindFunctionChecked(name, global) */
#define PROCESS_EVENT 0x98002DF1u               /* UObject::ProcessEvent(function, arguments, result) */
#if defined(PHASES) || !defined(__vita__)
#define FIGHTS
static int fight;
/* "do fight 1": the player stays healthy and has shots left, or a measured fight ends after a few seconds. */
void phases_fight(void)
{
    if (!fight) return;
    static uint32_t health, weapon, ammunition, amount;
    uint32_t level;
    const uint32_t player = far_ticks_player(&level), pawn = player ? MEM32(player + 0x268) : 0;
    if (!pawn) return;
    if (!health) {
        health = object_variable("Pawn", "Health"); weapon = object_variable("Pawn", "Weapon");
        ammunition = object_variable("Weapon", "AmmoType"); amount = object_variable("Ammunition", "AmmoAmount");
        host_log("fight: health at %X, weapon %X, ammunition %X, amount %X\n", (unsigned)health, (unsigned)weapon, (unsigned)ammunition, (unsigned)amount);
    }
    /* what the cheat God sets, without its note in the saved game */
    static uint32_t god_at, god_bit;
    if (!god_at) { god_at = object_variable("Controller", "bGodMode"); god_bit = object_switch("Controller", "bGodMode"); host_log("fight: god at %X, bit %X\n", (unsigned)god_at, (unsigned)god_bit); }
    if (god_at && god_bit) MEM32(player + god_at) |= god_bit;
    if (!health || !weapon || !ammunition || !amount) return;
    if ((int32_t)MEM32(pawn + health) > 0) MEM32(pawn + health) = 100;
    const uint32_t held = MEM32(pawn + weapon), shots = held ? MEM32(held + ammunition) : 0;
    if (shots && (int32_t)MEM32(shots + amount) < 50) MEM32(shots + amount) = 50;
}
#endif

#ifdef FIGHTS
/* "do kill": the nearest living person dies as from a shot of the player's: the script Died. For checks and measurements of deaths. */
static int is_one(uint32_t class, const char *name)
{
    for (; class; class = MEM32(class + 0x28)) {
        char text[64];
        object_name(text, class);
        if (!strcmp(text, name)) return 1;
    }
    return 0;
}
static void kill_one(int car)               /* the nearest person dies, or the nearest car blows up */
{
    static const wchar16 died[] = {'D','i','e','d',0}, hurt[] = {'T','a','k','e','D','a','m','a','g','e',0};
    static uint32_t health, damage, loads;
    uint32_t level, player = far_ticks_player(&level), pawn = player ? MEM32(player + 0x268) : 0, nearest = 0, name = 0;
    if (!pawn) return;
    if (loads != host_level_loads + 1) {
        loads = host_level_loads + 1;
        health = object_variable("Pawn", "Health"); damage = 0;
        for (uint32_t i = 0, n = MEM32(GOBJECTS + 4); i < n && !damage; ++i) {
            const uint32_t object = MEM32(MEM32(GOBJECTS) + 4 * i);
            char text[64];
            if (!object) continue;
            object_name(text, object);
            if (strcmp(text, "BulletDamage")) continue;
            object_name(text, CLASS(object));
            if (!strcmp(text, "Class")) damage = object;
        }
    }
    float best = 0;
    for (uint32_t i = 0, n = MEM32(level + 0x30); i < n; ++i) {
        const uint32_t a = MEM32(MEM32(level + 0x2C) + 4 * i);
        if (!a || a == pawn || (MEM32(a + 0x28) & 0x10) || !MEM32(a + 0x18)) continue;
        if (car) {
            char text[64];
            object_name(text, CLASS(a));
            if (!strstr(text, "Car") && !strstr(text, "Vehicle") && !strstr(text, "Explod")) continue;
            if (car == 2) { host_log("car: %s at %.0f %.0f %.0f\n", text, (double)MEMF(a + 0xE0), (double)MEMF(a + 0xE4), (double)MEMF(a + 0xE8)); continue; }
        } else if (!is_one(CLASS(a), "PersonPawn") || (int32_t)MEM32(a + health) <= 0) continue;
        float d = 0;
        for (uint32_t k = 0; k < 3; ++k) { const float e = MEMF(a + 0xE0 + 4 * k) - MEMF(pawn + 0xE0 + 4 * k); d += e * e; }
        if (!nearest || d < best) { nearest = a; best = d; }
    }
    if (!nearest || !damage || !health) { host_log("kill: nobody\n"); return; }
    const uint32_t naming[2] = {ADDRESS(car ? hurt : died), 1};
    g_ecx = ADDRESS(&name);
    guest_call(FNAME_NEW, 2, naming, 1);
    const uint32_t finding[2] = {name, 0};
    g_ecx = nearest;
    const uint32_t function = guest_call(FIND_FUNCTION, 2, finding, 1);
    uint32_t parameters[32] = {player, damage, MEM32(nearest + 0xE0), MEM32(nearest + 0xE4), MEM32(nearest + 0xE8)};
    if (car) {
        const uint32_t hit[] = {5000, pawn, MEM32(nearest + 0xE0), MEM32(nearest + 0xE4), MEM32(nearest + 0xE8), 0, 0, 0, damage};
        memcpy(parameters, hit, sizeof hit);
    }
    const uint32_t event[3] = {function, ADDRESS(parameters), 0};
    host_log("kill: %.0f away\n", sqrtf(best));
    g_ecx = nearest;
    guest_call(PROCESS_EVENT, 3, event, 1);
}
#endif

#ifdef FIGHTS
/* "do ending": the campaign ends as after the last errand: the script P2GameInfoSingle.EndOfGame(player), then the statistics and the menu. */
static void end_game(void)
{
    static const wchar16 ending[] = {'E','n','d','O','f','G','a','m','e',0};
    uint32_t level, name = 0;
    const uint32_t player = far_ticks_player(&level), game = object_variable("LevelInfo", "Game");
    if (!player || !game) return;
    const uint32_t naming[2] = {ADDRESS(ending), 1};
    g_ecx = ADDRESS(&name);
    guest_call(FNAME_NEW, 2, naming, 1);
    const uint32_t finding[2] = {name, 0}, of = MEM32(MEM32(MEM32(level + 0x2C)) + game);
    if (!of) return;
    g_ecx = of;
    uint32_t parameters[16] = {player};
    const uint32_t event[3] = {guest_call(FIND_FUNCTION, 2, finding, 1), ADDRESS(parameters), 0};
    host_log("ENDING\n");
    g_ecx = of;
    guest_call(PROCESS_EVENT, 3, event, 1);
}
#endif

/* The player gets a weapon, as Inventory.PistolWeapon, and takes it in hand if it is the best one. */
void phases_give(const char *class)
{
    static const wchar16 create[] = {'C','r','e','a','t','e','I','n','v','e','n','t','o','r','y',0};
    static wchar16 text[100];
    uint32_t level, player = far_ticks_player(&level), pawn = player ? MEM32(player + 0x268) : 0, name = 0;
    if (!pawn) return;
    const uint32_t naming[2] = {ADDRESS(create), 1};
    g_ecx = ADDRESS(&name);
    guest_call(FNAME_NEW, 2, naming, 1);
    const uint32_t finding[2] = {name, 0};
    g_ecx = pawn;
    const uint32_t function = guest_call(FIND_FUNCTION, 2, finding, 1);
    w_widen(text, class, 100);
    const uint32_t length = (uint32_t)strlen(class) + 1;
    uint32_t parameters[16] = {ADDRESS(text), length, length};
    const uint32_t event[3] = {function, ADDRESS(parameters), 0};
    g_ecx = pawn;
    guest_call(PROCESS_EVENT, 3, event, 1);
}

void mesh_checks_measure(uint32_t level);     /* mesh_checks.c */
#ifdef PHASES
extern int sound_range_last, scene_walk_original, drawn_objects_original, sound_rests, sound_asks_always, sound_updates_always, far_ticks_as_before, scripts_as_before, scene_objects_as_before, fights_as_before, later_off, scene_objects_alone, updates_as_before, shots_as_before, trees_as_before, sound_update_as_before, mesh_checks_as_before, rooms_as_before, specks_as_before, glows_as_before, tail_as_before, gpu_no_fade;    /* scene_walk.c, drawn_objects.c, sound.c */
#ifdef __vita__
void sound_core_third(int third);           /* sound_out.c */
#else
static void sound_core_third(int third) { (void)third; }
#endif
static int hud_tree_next;
static int on_next;
static int trial;                           /* new and old ways take turns: trial_frame */
#ifdef WORLD_ON
static int no_scene = 1, scene_done;
#else
static int no_scene, scene_done;
#endif
#ifdef __vita__
static int gauge_left, gauge_all;            /* "do gauge 120": the next 120 frames, and the chip's part in them */
#endif
#ifdef WORLD_TEST
#ifdef WORLD_ON
static int world_on = 1;
#else
static int world_on;
#endif
static int learns_loud;            /* loud: the game's drawing for learning is seen, as before ("do loud 1") */
#endif
#endif
extern int sound_heads_as_before;           /* sound_heads.c; the command `oldheads` */
#if defined(WORLD_TEST) && defined(__vita__)
void phases_way(int ours);
void phases_way(int ours) { no_scene = world_on = ours; }
#endif
/* A line for the game's console, as "SwitchWeapon 2". */
void phases_command(const char *command)
{
    uint32_t level;
#ifdef PHASES
    if (!strncmp(command, "hud ", 4)) { hud_tree_next = command[4] == '1'; return; }
#ifdef WORLD_TEST
    if (!strncmp(command, "loud ", 5)) { learns_loud = atoi(command + 5); return; }
    if (!strncmp(command, "learn ", 6)) { extern int world_test_learn_every; world_test_learn_every = atoi(command + 6); return; }
    if (!strncmp(command, "compare ", 8)) {                     /* places, the first one, and if wanted only those around X Y within so much */
        extern void survey_compare(int, int, const float *);
        int places = 0, from = 0;
        float around[3] = {0, 0, 0};
        sscanf(command + 8, "%d %d %f %f %f", &places, &from, &around[0], &around[1], &around[2]);
        survey_compare(places, from, around);
        return;
    }
    if (!strncmp(command, "poses ", 6)) { extern int world_test_poses; world_test_poses = atoi(command + 6); return; }
#endif
    if (!strncmp(command, "trial ", 6)) { trial = atoi(command + 6); return; }
#endif
#ifdef FIGHTS
    if (!strncmp(command, "fight ", 6)) { fight = command[6] == '1'; return; }
#endif
#ifdef FIGHTS
    if (!strcmp(command, "kill")) { kill_one(0); return; }
    if (!strcmp(command, "blast")) { kill_one(1); return; }
    if (!strcmp(command, "ending")) { end_game(); return; }
    if (!strcmp(command, "oldheads")) { sound_heads_as_before = 1; host_log("sound heads: read from the card, as before\n"); return; }
    if (!strcmp(command, "cars")) { kill_one(2); return; }
    if (!strcmp(command, "meshes")) { if (far_ticks_player(&level)) mesh_checks_measure(level); return; }
    if (!strncmp(command, "survey ", 7)) { survey = atoi(command + 7); return; }
    if (!strncmp(command, "setting ", 8)) { survey_set(atoi(command + 8)); return; }
#if defined(PHASES) && defined(__vita__)
    if (!strncmp(command, "small ", 6)) { extern int scene_smallest_fixed; scene_smallest_fixed = atoi(command + 6); return; }    /* scene_walk.c */
    if (!strncmp(command, "tap ", 4)) {      /* pad_vita.c */
        extern float pad_tap[4];
        extern int pad_tap_next;
        pad_tap_next = sscanf(command + 4, "%f %f %f %f", &pad_tap[0], &pad_tap[1], &pad_tap[2], &pad_tap[3]);
        return;
    }
    if (!strncmp(command, "burst ", 6)) { extern int gpu_burst; gpu_burst = 1; return; }      /* gxm.c */
    if (!strncmp(command, "gauge ", 6)) { extern void gpu_watch(int on); gpu_watch(1); gauge_left = gauge_all = atoi(command + 6); return; }
#ifdef WORLD_TEST
    if (!strncmp(command, "cut ", 4)) { extern int world_cuts; world_cuts = atoi(command + 4); return; }        /* world_test.c */
    if (!strncmp(command, "rooms ", 6)) { extern int world_rooms; world_rooms = atoi(command + 6); return; }
#endif
    if (!strncmp(command, "wclamp ", 7)) { extern int gpu_w_clamp; gpu_w_clamp = atoi(command + 7); host_log("COMMAND %s\n", command); return; }      /* gxm.c */
    if (!strncmp(command, "fogat ", 6)) { extern int fog_fixed; fog_fixed = atoi(command + 6); host_log("COMMAND %s\n", command); return; }      /* fog_slides.c */
    if (!strncmp(command, "clearrooms ", 11)) { extern int fog_rooms_clear; fog_rooms_clear = command[11] == '1'; host_log("COMMAND %s\n", command); return; }
    if (!strncmp(command, "keep ", 5)) {     /* one way of a trial for good: "keep tail 1" is as before */
        const int on = command[strlen(command) - 1] == '1';
        if (strstr(command, "fade")) gpu_no_fade = on;
        if (strstr(command, "fog")) { extern int fog_slides; fog_slides = !on; }
        if (strstr(command, "time")) { extern int time_as_before; time_as_before = on; }
        if (strstr(command, "tail")) tail_as_before = on;
        if (strstr(command, "specks")) specks_as_before = on;
        if (strstr(command, "glows")) glows_as_before = on;
        if (strstr(command, "smallest")) { extern int scene_smallest_fixed; scene_smallest_fixed = on ? 0 : -1; }
        host_log("KEEP %s\n", command);
        return;
    }
    if (!strcmp(command, "draws")) { extern int gpu_tell_draws; gpu_tell_draws = 2; return; }                                 /* gxm.c */
    if (!strncmp(command, "size ", 5)) { extern int gpu_eighths_fixed; gpu_eighths_fixed = atoi(command + 5); return; }    /* gxm.c */
#endif
    if (!strncmp(command, "tour ", 5)) {
#ifdef PHASES
        on_next = 0;                        /* without the clocks of single functions */
#endif
        survey_tour(atoi(command + 5)); return; }
    if (!strcmp(command, "people")) { survey_people(); return; }
#ifdef PHASES
    if (!strncmp(command, "noscene ", 8)) { no_scene = atoi(command + 8) != 0;
#ifdef WORLD_TEST
        world_on = atoi(command + 8) == 2;
#endif
        return; }
#endif
#endif
    if (!strncmp(command, "ownstrip ", 9)) { weapon_strip_own = command[9] == '1'; host_log("COMMAND %s\n", command); return; }
    if (!far_ticks_player(&level)) return;
    /* the engine's client, its first viewport, and in that the part that takes commands */
    const uint32_t viewport = MEM32(MEM32(MEM32(MEM32(level + 0x40) + 0x30) + 0x2C));
    static wchar16 wide[300];
    w_widen(wide, command, 300);
    const uint32_t arguments[2] = {ADDRESS(wide), MEM32(0x980F0000u)};      /* GLog */
    g_ecx = viewport + 0x2C;
    guest_call(MEM32(MEM32(g_ecx)), 2, arguments, 1);
}

#ifndef PHASES
void phases_install(void) {}
#else

/* name of the translated function, what it is; vita_build.py reads this list */
#define LIST(X) \
    X(sub_9840BF70, "ULevel::Tick") \
    X(sub_983E3DE0, "UGameEngine::Draw") \
    X(sub_9845DC30, "camera's view") \
    X(sub_9845F2C0, "level's view") \
    X(sub_9845D480, "actor's view (shadow)") \
    X(sub_9848E100, "shadow texture") \
    X(sub_984774B0, "scene") \
    X(sub_9846E520, "actor setup 6E520") \
    X(sub_9845EE60, "FDynamicActor::Render") \
    X(sub_984DFA20, "terrain, draw") \
    X(sub_9842DB90, "emitter, draw") \
    X(sub_98419810, "UModel::Render") \
    X(sub_9849F440, "skeletal mesh, draw") \
    X(sub_98497A90, "skeletal mesh, pose") \
    X(sub_984F9230, "vertex mesh, draw") \
    X(sub_984F66C0, "vertex mesh, pose") \
    X(sub_983FB8B0, "before drawing, menus") \
    X(sub_983C9080, "UCanvas::DrawTile") \
    X(sub_9840B370, "AActor::Tick") \
    X(sub_98C49D40, "AFPSPawn::Tick") \
    X(sub_9840B5E0, "AController::Tick") \
    X(sub_9840BB70, "APlayerController::Tick") \
    X(sub_9842DE30, "AEmitter::Tick") \
    X(sub_98444CC0, "APawn::performPhysics") \
    X(sub_98C4BE40, "AFPSPawn::performPhysics") \
    X(sub_98444840, "AActor::performPhysics") \
    X(sub_9844AB40, "APawn::physWalking") \
    X(sub_984A3740, "skeletal UpdateAnimation") \
    X(sub_984FA7A0, "vertex UpdateAnimation") \
    X(sub_983BA720, "AActor::UpdateAnimation") \
    X(sub_983FEFE0, "MoveActor") \
    X(sub_983FE2D0, "FarMoveActor") \
    X(sub_984DC890, "line: terrain") \
    X(sub_9837E690, "line: mesh instance") \
    X(sub_9849C570, "line: skeletal mesh") \
    X(sub_984F2980, "line: model") \
    X(sub_98451000, "line: cylinder") \
    X(sub_983A69F0, "encroachment check") \
    X(sub_9847A4C0, "findPathToward") \
    X(sub_983CC370, "LineOfSightTo") \
    X(sub_9848D1A0, "VisibleCollidingActors") \
    X(sub_98488BB0, "RadiusActors") \
    X(sub_98452230, "AProjector::Attach") \
    X(sub_983B85E0, "AActor::ProcessEvent") \
    X(sub_984807B0, "AActor::ProcessState") \
    X(sub_98402B10, "SpawnActor") \
    X(sub_984B5280, "mesh: table") \
    X(sub_98A85360, "WindowsViewport::Lock") \
    X(sub_98A874A0, "WindowsViewport::Unlock") \
    X(sub_983C1DC0, "Viewport::Lock") \
    X(sub_983C3040, "Viewport::Unlock") \
    X(sub_983C2080, "Viewport::Present") \
    X(sub_98459100, "camera, made") \
    X(sub_9838B870, "PlayerCalcView") \
    X(sub_9806EBB0, "CollectGarbage") \
    X(sub_98056D80, "UObject::ProcessEvent") \
    X(scene_objects, "scene: list of objects") \
    X(sub_98462140, "wall, added") \
    X(sub_984754F0, "scene: 754F0") \
    X(sub_98479210, "scene: 79210") \
    X(sub_98475C80, "scene: 75C80") \
    X(sub_98479330, "scene: 79330") \
    X(sub_98417E30, "scene: 17E30") \
    X(sub_984EF8C0, "scene: EF8C0") \
    X(sub_98389380, "scene: 89380") \
    X(sub_9839D0E0, "physKarma") \
    X(sub_9839D830, "physKarmaRagDoll") \
    X(sub_984487B0, "AActor::physProjectile") \
    X(sub_9844A6B0, "physTrailer") \
    X(sub_984450B0, "AActor::physFalling") \
    X(sub_98445E70, "APawn::physFalling") \
    X(sub_98446F50, "physFlying") \
    X(sub_9844BE70, "physicsRotation") \
    X(sub_9842BAF0, "UpdateParticles") \
    X(sub_984AB610, "UpdateParticles, sprites") \
    X(sub_98388650, "AProjector::TickSpecial") \
    X(sub_9840DE90, "APawn::TickSpecial") \
    X(sub_98AF53F0, "sound, played") \
    X(sub_98377CD0, "sound, how long") \
    X(sub_983BB650, "sound, read") \
    X(sub_9847F810, "sound, who hears: player") \
    X(sub_9847F6F0, "sound, who hears: others") \
    X(sub_98485270, "sound, how long: script") \
    X(sub_9807ADD0, "StaticLoadObject") \
    X(sub_983FDAB0, "DestroyActor") \
    X(sub_9844EA50, "setPhysics") \
    X(sub_983AE710, "AttachToBone") \
    X(sub_983AEBD0, "DetachFromBone") \
    X(sub_98486890, "LinkMesh") \
    X(sub_98486990, "LinkSkelAnim") \
    X(sub_984876F0, "PlayAnimAt") \
    X(sub_984875C0, "PlayAnim") \
    X(sub_9838E750, "ragdoll, made") \
    X(sub_982AB050, "ragdoll, asset found") \
    X(sub_982AA780, "ragdoll, asset") \
    X(sub_982AA2A0, "ragdoll, shape") \
    X(sub_982AAB60, "ragdoll, 982AAB60") \
    X(sub_982C9520, "ragdoll, name looked up") \
    X(sub_98497390, "GetBoneCoords") \
    X(sub_983B9480, "SetCollision") \
    X(sub_9825C570, "ragdoll, 9825C570") \
    X(sub_9825C680, "ragdoll, 9825C680") \
    X(sub_9825C6C0, "ragdoll, 9825C6C0") \
    X(sub_983A2B70, "ragdoll, 983A2B70") \
    X(sub_982AA680, "ragdoll, 982AA680") \
    X(sub_983775C0, "GetActorIndex") \
    X(sub_983B9C30, "SetOwner") \
    X(sub_983BA900, "UpdateRenderData") \
    X(sub_98B80A90, "D3DDrv: Unlock") \
    X(quiet_ticks, "tick: things") \
    X(quiet_later, "tick: things, later") \
    X(sub_98393350, "Karma") \
    X(sub_9825C700, "Karma: what touches") \
    X(sub_982570C0, "Karma: forces")
/* these have a cover of our own already, which vita_build.py renames to own_... */
#define OWN(X) \
    X(sub_984003C0, "MultiLineCheck") \
    X(sub_983A6E80, "line: actors") \
    X(sub_984B71B0, "line: static mesh") \
    X(sub_984026B0, "SingleLineCheck") \
    X(sub_983A7C60, "search for actors near") \
    X(sub_984705D0, "own: 705D0") \
    X(sub_984F25A0, "own: F25A0") \
    X(sub_984413C0, "own: 413C0") \
    X(sub_98474500, "own: 74500") \
    X(sub_98494180, "own: 94180") \
    X(sub_983FB7A0, "screen texts, menus") \
    X(sub_983FB9C0, "MasterProcessTick") \
    X(sub_983FD680, "clean-up of dead actors") \
    X(sub_98459420, "drawn object, made") \
    X(sub_98406250, "sound, heard or not") \
    X(sub_98AF7B70, "sound, update") \
    X(sub_98476FF0, "scene: 76FF0") \
    X(sub_984010B0, "MultiPointCheck") \
    X(sub_983A7FB0, "hash: in") \
    X(sub_983A88C0, "hash: out") \
    X(sub_98AF6050, "sound, loaded")

#define COUNT_ONE(fn, name) +1
enum { LISTED = 0 LIST(COUNT_ONE), PARTS = LISTED OWN(COUNT_ONE) };
#define NAME_ONE(fn, name) name,
static const char *const names[] = { LIST(NAME_ONE) OWN(NAME_ONE) };
enum { UPDATE, DRAWING, ELSE, ROOTS };
static const char *const root_names[ROOTS] = {"update", "drawing", "else"};
#define PART_ONE(fn, name) PART_##fn,
enum { LIST(PART_ONE) OWN(PART_ONE) };

static struct { uint64_t whole, inner; uint32_t calls; } parts[ROOTS][PARTS];
static struct { int part, step; uint64_t began, inner, step_began, step_inner; } stack[64];
enum { STEPS = 48 };
static uint64_t steps[STEPS];               /* the scene's own time between the places where the game reads the clock */
static uint8_t open[PARTS], often[PARTS];   /* often: called very often */
static int depth, root = ELSE, on = 1, on_next = 1;
static uint32_t frames;
static uint64_t since;
static volatile int place_waits;
static char place[100];

/* What scripts cost, by the function that the engine calls. */
extern uint32_t resolved, resolved_slowly;  /* cpu.c */
static struct { uint32_t function, calls; uint64_t us; } scripts[1024];
static void script_took(uint32_t function, uint64_t us)
{
    uint32_t at = (function * 0x9E3779B1u) >> 22;
    for (int i = 0; i < 1024 && scripts[at].function && scripts[at].function != function; ++i) at = (at + 1) & 1023;
    if (scripts[at].function && scripts[at].function != function) return;
    scripts[at].function = function; ++scripts[at].calls; scripts[at].us += us;
}
static void script_report(uint32_t n)
{
    for (int k = 0; k < 16; ++k) {
        int most = 0;
        for (int i = 1; i < 1024; ++i) if (scripts[i].us > scripts[most].us) most = i;
        if (scripts[most].us / n < 60) break;
        char name[64], of[64] = "";
        name_of_noted(name, scripts[most].function);
        if (owner_of_noted(scripts[most].function)) name_of_noted(of, owner_of_noted(scripts[most].function));
        host_log("  script %s.%s %u us, %.1f calls\n", of, name, (unsigned)(scripts[most].us / n), (double)scripts[most].calls / n);
        scripts[most].us = 0;
    }
}

/* The slowest frames of each stretch, one by one: a mean hides what happens once in ten frames. */
extern uint32_t host_log_us, host_log_lines;    /* platform_vita.c */
enum { SLOWEST = 4, SCRIPTS_IN_FRAME = 96 };
typedef struct { uint32_t us, number, log_us, log_lines, itself[ROOTS][PARTS], calls[ROOTS][PARTS]; struct { uint32_t function, calls, us; } script[SCRIPTS_IN_FRAME]; int scripts; } one_frame;
static one_frame slowest[SLOWEST], this_frame;
static uint64_t frame_began;
uint64_t phases_frame_began(void);
uint64_t phases_frame_began(void) { return on && fight ? frame_began : 0; }
static uint32_t spread[8];
static const uint16_t spread_to[8] = {50, 60, 70, 85, 100, 130, 200, 65535};     /* ms */
static void frame_script(uint32_t function, uint64_t us)
{
    int i = 0;
    while (i < this_frame.scripts && this_frame.script[i].function != function) ++i;
    if (i == SCRIPTS_IN_FRAME) return;
    if (i == this_frame.scripts) { ++this_frame.scripts; this_frame.script[i].function = function; }
    ++this_frame.script[i].calls; this_frame.script[i].us += (uint32_t)us;
}
/* The functions of the last level's scripts may be gone after a level load, and their names cannot be asked for. */
extern uint32_t host_level_loads;           /* level_change.c */
static int shots_forget;
static void forget_scripts(void)
{
    static uint32_t loads;
    if (loads == host_level_loads) return;
    loads = host_level_loads;
    memset(scripts, 0, sizeof scripts);
    memset(slowest, 0, sizeof slowest);
    this_frame.scripts = 0;
    shots_forget = 1;
}
static void frame_done(void)
{
    const uint64_t now = host_ticks_us();
    if (frame_began) {
        this_frame.us = (uint32_t)(now - frame_began);
        this_frame.number = frames;
        this_frame.log_us = host_log_us; this_frame.log_lines = host_log_lines;
        int i = 0, least = 0;
        while (this_frame.us / 1000 >= spread_to[i] && i < 7) ++i;
        ++spread[i];
        for (i = 1; i < SLOWEST; ++i) if (slowest[i].us < slowest[least].us) least = i;
        if (this_frame.us > slowest[least].us) slowest[least] = this_frame;
    }
    host_log_us = host_log_lines = 0;
    memset(&this_frame, 0, sizeof this_frame);
    frame_began = host_ticks_us();
}
/* Searches for actors near, by radius and by who asked. */
static struct { uint32_t from, calls, found, cells; float radius; uint64_t us; } near[64];
static uint32_t current_function;                /* the script that the engine called last */
static void near_took(uint32_t from, float radius, uint32_t list, uint32_t us)
{
    int i = 0;
    while (i < 64 && near[i].calls && (near[i].from != from || near[i].radius != radius)) ++i;
    if (i == 64) return;
    const uint32_t side = (uint32_t)(radius / 128.0f) + 1;
    near[i].from = from; near[i].radius = radius; ++near[i].calls; near[i].us += us; near[i].cells = side * side * side;
    for (uint32_t n = 0; list && n < 10000; ++n, list = MEM32(list)) ++near[i].found;
}
/* Line checks, by flags, extent, and the script the engine called last. */
static struct { uint32_t from, flags, calls, most; int wide; double length; uint64_t us; } line[96];
static void line_took(uint32_t from, uint32_t flags, int wide, float length, uint32_t us)
{
    int i = 0;
    while (i < 96 && line[i].calls && (line[i].from != from || line[i].flags != flags || line[i].wide != wide)) ++i;
    if (i == 96) return;
    line[i].from = from; line[i].flags = flags; line[i].wide = wide; ++line[i].calls; line[i].us += us; line[i].length += length;
    if (us > line[i].most) line[i].most = us;
}
static void frame_report(void)
{
    for (int i = 0; on && i < 96; ++i) if (line[i].us >= 15000) {
        char who[64] = "none", of[64] = "";
        if (line[i].from) { name_of_noted(who, line[i].from); if (owner_of_noted(line[i].from)) name_of_noted(of, owner_of_noted(line[i].from)); }
        host_log("  LINES %s.%s flags %X, %s: %u calls, %u us each, at most %u, length %u\n", of, who, (unsigned)line[i].flags, line[i].wide ? "wide" : "thin", (unsigned)line[i].calls,
                 (unsigned)(line[i].us / line[i].calls), (unsigned)line[i].most, (unsigned)(line[i].length / line[i].calls));
    }
    memset(line, 0, sizeof line);
    for (int i = 0; on && i < 64; ++i) if (near[i].us >= 5000)
        { char who[64] = "none"; if (near[i].from) name_of_noted(who, near[i].from); host_log("  NEAR radius %.0f for %s: %u calls, %u us each, about %u cells, %u found\n", (double)near[i].radius, who, (unsigned)near[i].calls,
                 (unsigned)(near[i].us / near[i].calls), (unsigned)near[i].cells, (unsigned)(near[i].found / near[i].calls)); }
    memset(near, 0, sizeof near);
    host_log("FRAMES under 50 ms %u, 60 %u, 70 %u, 85 %u, 100 %u, 130 %u, 200 %u, longer %u\n", (unsigned)spread[0], (unsigned)spread[1], (unsigned)spread[2], (unsigned)spread[3], (unsigned)spread[4],
             (unsigned)spread[5], (unsigned)spread[6], (unsigned)spread[7]);
    for (int s = 0; on && s < SLOWEST; ++s) {
        one_frame *f = &slowest[s];
        host_log("SLOW frame %u: %u us; log %u us, %u lines\n", (unsigned)f->number, (unsigned)f->us, (unsigned)f->log_us, (unsigned)f->log_lines);
        for (int r = 0; r < ROOTS; ++r) for (int i = 0; i < PARTS; ++i)
            if (f->itself[r][i] >= 2000) host_log("  s %-7s %-26s %7u %5u\n", root_names[r], names[i], (unsigned)f->itself[r][i], (unsigned)f->calls[r][i]);
        for (int i = 0; i < f->scripts; ++i) if (f->script[i].us >= 2000) {
            char name[64], of[64] = "";
            name_of_noted(name, f->script[i].function);
            if (owner_of_noted(f->script[i].function)) name_of_noted(of, owner_of_noted(f->script[i].function));
            host_log("  s script %s.%s %u us, %u calls\n", of, name, (unsigned)f->script[i].us, (unsigned)f->script[i].calls);
        }
    }
}
/* A shot, call by call: what the script DudePlayer.Fire calls, and what these call. The slowest one of each stretch is told. */
enum { NODES_OF_SHOT = 900 };
typedef struct { uint32_t what, us, calls; int up; } shot_node;
static shot_node shot[NODES_OF_SHOT], worst_shot[NODES_OF_SHOT];
static int shot_nodes, worst_nodes, shot_at = -1;
static uint32_t shots, shot_us;
static int shot_enter(uint32_t what)        /* a function of a script, or the number of a part */
{
    int i = shot_at + 1;
    while (i < shot_nodes && (shot[i].up != shot_at || shot[i].what != what)) ++i;
    if (i >= NODES_OF_SHOT) return -1;
    if (i >= shot_nodes) { i = shot_nodes++; shot[i] = (shot_node){.what = what, .up = shot_at}; }
    ++shot[i].calls;
    return shot_at = i;
}
static void shot_leave(int node, uint32_t us)
{
    if (node < 0) return;
    shot[node].us += us;
    shot_at = shot[node].up;
}
/* Every death, whoever caused it, with what makes it fast and without (do trial 14): P2Pawn.Died */
static struct { uint32_t count, us, most; } deaths[2];
static int is_death(uint32_t function)
{
    static struct { uint32_t function, loads; int is; } known[256];
    const uint32_t at = (function * 0x9E3779B1u) >> 24;
    if (known[at].function != function || known[at].loads != host_level_loads) {
        char name[64], of[64] = "";
        name_of_noted(name, function);
        if (owner_of_noted(function)) name_of_noted(of, owner_of_noted(function));
        known[at].function = function; known[at].loads = host_level_loads; known[at].is = !strcmp(name, "Died") && !strcmp(of, "P2Pawn");
    }
    return known[at].is;
}
static int hud_tree;                        /* "do hud 1": the tree is that of the texts and pictures over the scene, all calls added up */
static int is_shot(uint32_t function)
{
    static struct { uint32_t function, loads; int is; } known[256];
    const uint32_t at = (function * 0x9E3779B1u) >> 24;
    if (known[at].function != function || known[at].loads != host_level_loads) {
        char name[64], of[64] = "";
        name_of_noted(name, function);
        if (owner_of_noted(function)) name_of_noted(of, owner_of_noted(function));
        known[at].function = function; known[at].loads = host_level_loads; known[at].is = !strcmp(name, "Fire") && !strcmp(of, "DudePlayer") ? 1 : !strcmp(name, "PostRender") && !strcmp(of, "AWWrapHUD") ? 2 : 0;
    }
    return known[at].is == (hud_tree ? 2 : 1);
}
static void shot_done(void)
{
    if (hud_tree) { ++shots; shot_at = -1; return; }
    ++shots; shot_us += shot[0].us;
    if (!worst_nodes || shot[0].us > worst_shot[0].us) { memcpy(worst_shot, shot, sizeof shot); worst_nodes = shot_nodes; }
    shot_nodes = 0; shot_at = -1;
}
static void shot_tell(int up, int deep)
{
    for (int i = up + 1; i < worst_nodes; ++i) {
        if (worst_shot[i].up != up || worst_shot[i].us < 400) continue;
        char name[64], of[64] = "";
        if (worst_shot[i].what < PARTS) snprintf(name, sizeof name, "[%s]", names[worst_shot[i].what]);
        else { name_of_noted(name, worst_shot[i].what); if (owner_of_noted(worst_shot[i].what)) name_of_noted(of, owner_of_noted(worst_shot[i].what)); }
        host_log("SHOT %*s%s.%s %u us, %u calls\n", deep, "", of, name, (unsigned)worst_shot[i].us, (unsigned)worst_shot[i].calls);
        if (deep < 40) shot_tell(i, deep + 1);
    }
}
void own_sub_98056310(void);
void __wrap_sub_98056310(void);
void __wrap_sub_98056310(void)              /* a script calls another one */
{
    if (ON_MAIN_PROCESSOR && is_death(ARG(2))) {
        const uint64_t start = host_ticks_us();
        const int way = shots_as_before, alone = shot_at < 0 && on, inside = shot_at < 0 && !alone ? -1 : shot_enter(ARG(2));
        own_sub_98056310();
        const uint32_t took = (uint32_t)(host_ticks_us() - start);
        shot_leave(inside, took);
        if (alone) { if (way) { shot_nodes = 0; shot_at = -1; } else shot_done(); }   /* a tree of its own */
        ++deaths[way].count; deaths[way].us += took;
        if (took > deaths[way].most) deaths[way].most = took;
        host_log("DEATH %s %u us; so far new %u, %u us each, at most %u; as before %u, %u us each, at most %u\n", way ? "as before" : "new", (unsigned)took,
                 (unsigned)deaths[0].count, (unsigned)(deaths[0].us / (deaths[0].count + !deaths[0].count)), (unsigned)deaths[0].most,
                 (unsigned)deaths[1].count, (unsigned)(deaths[1].us / (deaths[1].count + !deaths[1].count)), (unsigned)deaths[1].most);
        return;
    }
    if (shot_at < 0 || !ON_MAIN_PROCESSOR) { own_sub_98056310(); return; }
    const uint64_t began = host_ticks_us();
    const int node = shot_enter(ARG(2));
    own_sub_98056310();
    shot_leave(node, (uint32_t)(host_ticks_us() - began));
}
static void hud_tell(int up, int deep)
{
    for (int i = up + 1; i < shot_nodes; ++i) {
        if (shot[i].up != up || shot[i].us / shots < 25) continue;
        char name[64], of[64] = "";
        if (shot[i].what < PARTS) snprintf(name, sizeof name, "[%s]", names[shot[i].what]);
        else { name_of_noted(name, shot[i].what); if (owner_of_noted(shot[i].what)) name_of_noted(of, owner_of_noted(shot[i].what)); }
        host_log("HUD %*s%s.%s %u us, %.1f calls\n", deep, "", of, name, (unsigned)(shot[i].us / shots), (double)shot[i].calls / shots);
        if (deep < 40) hud_tell(i, deep + 1);
    }
}
static void shots_report(void)
{
    if (hud_tree) { if (shots) hud_tell(-1, 0); shots = shot_us = 0; shot_nodes = 0; shot_at = -1; return; }
    if (shots_forget) { shots_forget = 0; worst_nodes = 0; }
    if (shots) host_log("SHOTS %u, %u us each; the slowest:\n", (unsigned)shots, (unsigned)(shot_us / shots));
    if (worst_nodes) shot_tell(-1, 0);
    shots = shot_us = 0; worst_nodes = 0;
}

static void clear(void) { memset(slowest, 0, sizeof slowest); memset(spread, 0, sizeof spread); frame_began = 0; resolved = resolved_slowly = 0; memset(steps, 0, sizeof steps); memset(scripts, 0, sizeof scripts); memset(parts, 0, sizeof parts); frames = 0; since = host_ticks_us(); }

/* vita_main.c: the text of go.txt, from the thread that watches. */
void phases_place(const char *text)
{
    if (place_waits) return;
    snprintf(place, sizeof place, "%s", text);
    place_waits = 1;
}

extern uint32_t key_events[8];              /* of_class.c */
static void movers_report(uint32_t n);
static void report(void)
{
    const uint32_t n = frames, all = (uint32_t)((host_ticks_us() - since) / n);
    host_log("PHASES %u us a frame%s; itself, whole, calls:\n", (unsigned)all, on ? "" : ", not timed");
    uint32_t calls = 0;
    for (int r = 0; on && r < ROOTS; ++r)
        for (int i = 0; i < PARTS; ++i) {
            if (!parts[r][i].calls) continue;
            calls += parts[r][i].calls;
            const unsigned itself = (unsigned)((parts[r][i].whole - parts[r][i].inner) / n), whole = (unsigned)(parts[r][i].whole / n);
            if (whole >= 100) host_log("  %-7s %-26s %7u %7u %7.1f\n", root_names[r], names[i], itself, whole, (double)parts[r][i].calls / n);
        }
    host_log("  call targets looked up: %u, slowly %u\n", (unsigned)(resolved / n), (unsigned)(resolved_slowly / n));
    for (int i = 0; on && i < STEPS; ++i) if (steps[i] / n >= 100) host_log("  scene after clock %d: %u us\n", i, (unsigned)(steps[i] / n));
 {
        /* how long a lookup takes when all is in the cache of the processor: the least */
        uint32_t a[64];
        for (int i = 0; i < 64; ++i) { a[i] = recomp_dispatch_table[i * 97].address; (void)void_resolve(a[i]); }
        const uint64_t t = host_ticks_us();
        for (int i = 0; i < 64000; ++i) (void)void_resolve(a[i & 63]);
        host_log("  one lookup at best %u ns\n", (unsigned)((host_ticks_us() - t) / 64));
    }
    if (on) script_report(n);
    if (on) movers_report(n);
    frame_report();
    shots_report();
    host_log("  key events by action: %u %u %u %u %u\n", (unsigned)(key_events[0] / n), (unsigned)(key_events[1] / n), (unsigned)(key_events[2] / n), (unsigned)(key_events[3] / n), (unsigned)(key_events[4] / n));
    memset(key_events, 0, sizeof key_events);
    if (on) host_log("  timed calls a frame: %u\n", (unsigned)(calls / n));
}

void calls_memory(int on);                  /* cpu.c */
static void trial_frame(void)
{
    enum { MOST = 3, TURN = 8, TURNS = 10 };
    static uint64_t before, us[MOST];
    static uint32_t number, counted[MOST];
    static int going;
    const int ways = going == 1 ? 3 : 2;
    const uint64_t now = host_ticks_us();
    const int way = (int)(number / TURN % ways);
    if (trial != going) { going = trial; sound_core_third(0); weapon_strip_own = scene_walk_original = drawn_objects_original = sound_rests = sound_asks_always = sound_updates_always = far_ticks_as_before = scripts_as_before = scene_objects_as_before = fights_as_before = later_off = scene_objects_alone = updates_as_before = shots_as_before = hud_as_before = trees_as_before = sound_update_as_before = hud_edges_as_before = mesh_checks_as_before = rooms_as_before = sound_range_last = specks_as_before = glows_as_before = tail_as_before = gpu_no_fade = 0; no_scene = going == 22 || going == 23;
#ifdef WORLD_TEST
        world_on = going == 23;
#endif
        calls_memory(1); if (number) { number = 0; memset(us, 0, sizeof us); memset(counted, 0, sizeof counted); } }
    if (!going) return;
    if (number % TURN > 1) { us[way] += now - before; ++counted[way]; }      /* not the first after a change */
    before = now;
    ++number;
    if (number % TURN == 0) { const int next = (int)(number / TURN % ways); if (going == 1) { weapon_strip_own = next == 1; calls_memory(next != 2); } else if (going == 2) scene_walk_original = next; else if (going == 3) drawn_objects_original = next; else if (going == 4) sound_rests = next; else if (going == 5) sound_asks_always = next; else if (going == 6) sound_updates_always = next; else if (going == 7) far_ticks_as_before = next; else if (going == 8) scripts_as_before = next; else if (going == 9) scene_objects_as_before = next; else if (going == 10) fights_as_before = next; else if (going == 11) later_off = next; else if (going == 12) scene_objects_alone = next; else if (going == 13) updates_as_before = next; else if (going == 14) shots_as_before = next; else if (going == 15) hud_as_before = next; else if (going == 16) trees_as_before = next; else if (going == 17) sound_update_as_before = next; else if (going == 18) hud_edges_as_before = next; else if (going == 19) mesh_checks_as_before = next; else if (going == 20) rooms_as_before = next; else if (going == 21) sound_range_last = next; else if (going == 24) specks_as_before = glows_as_before = next; else if (going == 25) specks_as_before = next; else if (going == 26) glows_as_before = next; else if (going == 27) tail_as_before = next; else if (going == 28) gpu_no_fade = next; else if (going == 29) sound_core_third(next); else no_scene = !next; }
    if (number < (uint32_t)(ways * TURN * TURNS)) return;
    if (going == 4) host_log("TRIAL with sound %u us, without %u; %u frames each\n", (unsigned)(us[0] / counted[0]), (unsigned)(us[1] / counted[1]), (unsigned)counted[0]);
    else if (going >= 2) host_log("TRIAL %d new %u us, as before %u; %u frames each\n", going, (unsigned)(us[0] / counted[0]), (unsigned)(us[1] / counted[1]), (unsigned)counted[0]);
    else host_log("TRIAL new %u us, own strip %u, no memory at calls %u; %u frames each\n", (unsigned)(us[0] / counted[0]), (unsigned)(us[1] / counted[1]),
             (unsigned)(us[2] / counted[2]), (unsigned)counted[0]);
    number = 0; memset(us, 0, sizeof us); memset(counted, 0, sizeof counted);
}

#ifdef __vita__
static void gauge_frame(void)
{
    extern void gpu_watched(uint32_t *chip, uint32_t *waited, uint32_t *size);
    static uint64_t began, last;
    static uint32_t chip, waited, late, worst, smallest;
    uint32_t c, w, size;
    if (!gauge_left) return;
    const uint64_t now = host_ticks_us();
    gpu_watched(&c, &w, &size);
    if (gauge_left == gauge_all) { began = now; chip = c; waited = w; late = worst = 0; smallest = size; }
    else { const uint32_t us = (uint32_t)(now - last); late += us > 33400; if (us > worst) worst = us; if (size < smallest) smallest = size; }
    last = now;
    if (--gauge_left) return;
    const uint32_t n = (uint32_t)gauge_all - 1;
    host_log("GAUGE %u frames: %u us each, %u of them over 33.4 ms, longest %u; the chip worked %u us a frame, the game waited %u for it; picture %u/8 at least\n", (unsigned)n, (unsigned)((now - began) / n), (unsigned)late,
             (unsigned)worst, (unsigned)((c - chip) / n), (unsigned)((w - waited) / n), (unsigned)smallest);
}
#endif
/* Between two frames: called at the start of drawing. */
static void new_frame(void)
{
    if (!since) clear();
    if (hud_tree != hud_tree_next) { hud_tree = hud_tree_next; shots = shot_us = 0; shot_nodes = worst_nodes = 0; shot_at = -1; }
    trial_frame();
#ifdef __vita__
    gauge_frame();
#endif
    forget_scripts();
    frame_done();
    phases_fight();
    { const uint32_t a = g_eax, c = g_ecx, d = g_edx; survey_frame(); g_eax = a; g_ecx = c; g_edx = d; }
    if (place_waits) {
        const uint32_t a = g_eax, c = g_ecx, d = g_edx;     /* the drawing about to begin has its object in ECX */
        const int gives = !strncmp(place, "give ", 5), commands = !strncmp(place, "do ", 3), timed = gives || commands ? on_next : phases_go(place);
        if (gives) phases_give(place + 5);
        if (commands) phases_command(place + 3);
        if (gives || commands) host_log("GO %s\n", place);
        g_eax = a; g_ecx = c; g_edx = d;
        if (timed >= 0) on_next = timed;
        place_waits = 0;
        on = on_next;
        clear();
        return;
    }
    static uint32_t loads;
    if (loads != host_level_loads) { loads = host_level_loads; clear(); return; }     /* scripts of the last level may be gone: no names of them */
    if (++frames < 150) return;
    report();
    clear();
}

static void step(int next, uint64_t now)
{
    const int d = depth - 1;
    if (stack[d].step < STEPS) steps[stack[d].step] += now - stack[d].step_began - (stack[d].inner - stack[d].step_inner);
    stack[d].step = next; stack[d].step_began = now; stack[d].step_inner = stack[d].inner;
}
/* Stands for RDTSC in the scene's function: in the copy that vita_build.py makes. */
uint64_t phase_step(int next);
uint64_t phase_step(int next)
{
    const uint64_t now = host_ticks_us();
    if (on && depth && stack[depth - 1].part == PART_sub_984774B0) step(next, now);
    return now * 1000u;
}

/* AActor::UpdateRenderData by class of the actor: which ones are dear, and how much of it is the search for rooms (fast_updates.c). */
#define MOVERS 64
static struct { uint32_t class, times, us, most, rooms_us; } movers[MOVERS];
uint32_t rooms_us;
static void mover_took(uint32_t class, uint32_t took, uint32_t in_rooms)
{
    int i = 0;
    while (i < MOVERS - 1 && movers[i].class && movers[i].class != class) ++i;
    if (!movers[i].class) movers[i].class = class;
    ++movers[i].times; movers[i].us += took; movers[i].rooms_us += in_rooms;
    if (took > movers[i].most) movers[i].most = took;
}
static void movers_report(uint32_t n)
{
    for (int k = 0; k < 6; ++k) {
        int best = 0;
        for (int i = 1; i < MOVERS; ++i) if (movers[i].us > movers[best].us) best = i;
        if (movers[best].us / n < 20) break;
        char name[64];
        name_of_noted(name, movers[best].class);
        host_log("  MOVED %s: %u us a frame, %u of them for rooms; %u times in %u frames, at most %u us\n", name, (unsigned)(movers[best].us / n),
                 (unsigned)(movers[best].rooms_us / n), (unsigned)movers[best].times, (unsigned)n, (unsigned)movers[best].most);
        movers[best].us = 0;
    }
    memset(movers, 0, sizeof movers);
}

/* What a frame takes when the scene is not drawn (trial 22, "do noscene 1"): the least that a renderer beside the game would leave to the game's thread. The game
 * updates less often what was not on the screen lately, so all that was drawn in the last scene is noted as drawn all the same. */
static struct { uint32_t actor, number; } shown[1024];
static uint32_t shown_count, shown_gone, shown_odd, scenes_out;
#define INDEX 4u                            /* UObject: its number in the list of all */
#define DRAWN_AT 0x44u
#define LEVEL_INFO 0x80u
#define TIME 0x2C4u
static void note_shown(uint32_t actor)
{
    const uint32_t number = actor ? MEM32(actor + INDEX) : 0;
    if (!actor || shown_count == 1024) return;
    if (number >= MEM32(GOBJECTS + 4) || MEM32(MEM32(GOBJECTS) + 4 * number) != actor) { ++shown_odd; return; }
    shown[shown_count].actor = actor; shown[shown_count++].number = number;
}
#ifdef WORLD_TEST
#include "world_test.h"
int world_draws(void) { return world_on && world_test_ready(); }
/* What the second core needs of the game's things: the camera, what moves, and the bones of people. */
static world_camera camera;
static void copy_for_world(uint32_t scene)
{
    static uint64_t took;
    static uint32_t frames;
    const uint64_t began = host_ticks_us();
    world_test_scene(&camera, scene);
    took += host_ticks_us() - began;
    if (++frames == 200) { host_log("WORLD copy: %u us a frame\n", (unsigned)(took / 200)); took = frames = 0; }
}
#endif
static void scene_out(void)
{
    ++scenes_out;
    for (uint32_t i = 0; i < shown_count; ++i) {
        if (shown[i].number >= MEM32(GOBJECTS + 4) || MEM32(MEM32(GOBJECTS) + 4 * shown[i].number) != shown[i].actor) { ++shown_gone; continue; }
        const uint32_t info = MEM32(shown[i].actor + LEVEL_INFO);
        if (info) MEMF(shown[i].actor + DRAWN_AT) = MEMF(info + TIME);
    }
    if (scenes_out % 200 == 0) host_log("NOSCENE %u left out; %u actors noted as drawn, %u gone, %u without a number\n", (unsigned)scenes_out, (unsigned)shown_count, (unsigned)shown_gone, (unsigned)shown_odd);
}

/* A part inside itself counts as one: only the outermost call is timed. */
#ifdef WORLD_TEST
static int root_open, learns;
void second_core_wait(void);
#endif
static void run(int part, recomp_func_t original)
{
    if (!ON_MAIN_PROCESSOR) { original(); return; }
#ifdef WORLD_TEST
    if (part == PART_sub_983E3DE0 && !root_open) {          /* the test draws between two drawings of the game */
        world_test_wait();
        { extern void world_test_switches(uint32_t viewport); world_test_switches(ARG(0)); }
        { extern void world_test_poses_note(void); world_test_poses_note(); }
        root_open = 1; run(part, original); root_open = 0;
        second_core_wait();
        world_test_learnt();
        world_test_draw_over(no_scene && world_on);
        if (no_scene && world_on && camera.projection[0] != 0 && !world_test_mirror()) world_test_go(&camera);
        return;
    }
#endif
    if (part == PART_sub_983E3DE0 && !depth) { new_frame(); if (!no_scene) shown_count = 0; }
#ifdef WORLD_TEST
    if (part == PART_sub_984774B0 && !MEM32(ARG(0) + 8)) world_test_marks_drawn(ARG(0), world_test_ready());
    if (part == PART_sub_984774B0 && !world_test_ready() && !MEM32(ARG(0) + 8)) world_test_scene(&camera, ARG(0));
    if (part == PART_sub_984774B0 && no_scene && world_on) {
        const int main_scene = !MEM32(ARG(0) + 8);
        if (!world_test_ready()) { original(); return; }
        if (main_scene) {
            if (!scene_done) copy_for_world(ARG(0));
            learns = world_test_learning() || (world_test_mirror() && !world_test_inside());
        }
        if (learns) {
            extern uint32_t scene_smallest;             /* scene_walk.c: specks are left out, and could never be learnt */
            const uint32_t smallest = scene_smallest, scene = ARG(0), renderer = ARG(1);
            const int quiet = !learns_loud && world_test_inside();
            scene_smallest = 0;
            if (quiet && main_scene) { second_core_wait(); world_test_mute(1); world_test_marks_drawn(scene, 0); }       /* the draws run on another core, later */
            original();
            if (main_scene) world_test_learn_unseen(scene, renderer);
            if (quiet && main_scene) { second_core_wait(); world_test_mute(0); world_test_marks_drawn(scene, 1); world_test_particles(scene, renderer, world_test_camera()); }
            scene_smallest = smallest;
            return;
        }
    }
#endif
    if (part == PART_sub_984774B0 && no_scene) {
#ifdef WORLD_TEST
        if (!scene_done && world_on && world_test_inside() && !MEM32(ARG(0) + 8)) world_test_particles(ARG(0), ARG(1), world_test_camera());
#endif
        if (!scene_done) scene_out();
        scene_done = 1; g_esp += 4; return;
    }
    if (part == PART_sub_984774B0) scene_done = 0;
    if (part == PART_sub_983E3DE0) scene_done = 0;
    if (part == PART_sub_98476FF0) note_shown(MEM32(ARG(1)));
    if (part == PART_sub_98AF7B70 && sound_rests) { g_esp += 8; return; }   /* one argument, which the function takes off */
    if (!on || (on < 2 && often[part]) || open[part] || depth == 64) { original(); return; }
    const int before = root;
    const int nearby = part == PART_sub_983A7C60;
    const uint32_t asked = current_function;
    const int lines = part == PART_sub_984003C0;
    const uint32_t line_flags = lines ? ARG(11) : 0;
    const int line_wide = lines && (MEMF(g_esp + 32) != 0 || MEMF(g_esp + 36) != 0 || MEMF(g_esp + 40) != 0);
    float line_length = 0;
    if (lines) { for (int i = 0; i < 3; ++i) { const float d = MEMF(g_esp + 8 + 4 * i) - MEMF(g_esp + 20 + 4 * i); line_length += d * d; } line_length = sqrtf(line_length); }
    const float radius = nearby ? MEMF(g_esp + 20) : 0;
    const uint32_t mover = part == PART_sub_983BA900 ? CLASS(g_ecx) : 0, rooms_before = rooms_us;
    const uint32_t function = part == PART_sub_98056D80 ? ARG(0) : 0;
    if (part == PART_sub_983E3DE0) root = DRAWING;
    else if (part == PART_sub_9840BF70) root = UPDATE;
    open[part] = 1;
    stack[depth].part = part;
    stack[depth].inner = stack[depth].step_inner = 0;
    stack[depth].step = 0;
    stack[depth].step_began = stack[depth].began = host_ticks_us();
    ++depth;
    if (function) current_function = function;
    const int shoots = function && shot_at < 0 && is_shot(function), node = shoots || shot_at >= 0 ? shot_enter(function ? function : (uint32_t)part) : -1;
    original();
    if (function) current_function = 0;
    const uint64_t now = host_ticks_us();
    if (part == PART_sub_984774B0) step(0, now);
    const uint64_t took = now - stack[--depth].began;
    shot_leave(node, (uint32_t)took);
    if (shoots) shot_done();
    if (lines) line_took(asked, line_flags, line_wide, line_length, (uint32_t)took);
    if (nearby) near_took(asked, radius, g_eax, (uint32_t)took);
    if (mover) mover_took(mover, (uint32_t)took, rooms_us - rooms_before);
    open[part] = 0;
    if (function) { script_took(function, took); frame_script(function, took); }
    this_frame.itself[root][part] += (uint32_t)(took - stack[depth].inner); ++this_frame.calls[root][part];
    parts[root][part].whole += took;
    parts[root][part].inner += stack[depth].inner;
    ++parts[root][part].calls;
    if (depth) stack[depth - 1].inner += took;
    root = before;
}

#define DEFINE_ONE(fn, name) void __real_##fn(void); void __wrap_##fn(void); void __wrap_##fn(void) { run(PART_##fn, __real_##fn); }
LIST(DEFINE_ONE)
#define DEFINE_OWN(fn, name) void own_##fn(void); void __wrap_##fn(void); void __wrap_##fn(void) { run(PART_##fn, own_##fn); }
OWN(DEFINE_OWN)

void phases_install(void)
{
#ifdef WORLD_TEST
    world_test_install();
#endif
    for (int i = 0; i < PARTS; ++i) often[i] = !strncmp(names[i], "own:", 4) || !strncmp(names[i], "scene: ", 7);
    often[PART_scene_objects] = 0;
}
#endif
