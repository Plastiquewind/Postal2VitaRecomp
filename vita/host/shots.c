/* ZombiePerimeterCheck: everybody who hears a shot asks whether a zombie is around. The script goes through all people within 25 m that can be seen from
 * the place of the shot, with a line check for each, and takes the first zombie: 1.5 to 2.4 ms, for up to seven people a shot.
 *
 * tools/tune.py puts two calls into the engine's VisibleCollidingActors (9848D1A0). For this script only the zombies stay on the list of who is near, so nobody else
 * is looked at; and when there was none, the next one who asks for the same place in the same frame does not search again. */
#include "shim.h"
#include "objects.h"
#include "sound_later.h"
#include <string.h>

#define LEVEL 0x84u
#define SECONDS 0xD0u                       /* of the level */
static struct { uint32_t address, loads; const char *name; int is; } kinds[1024];
/* Whether a script's function has this name, or a class or one above it: 0 and 1 */
static int is(uint32_t address, const char *name, int above)
{
    const uint32_t at = ((address ^ ADDRESS(name) << 4) * 0x9E3779B1u) >> 22;
    if (kinds[at].address == address && kinds[at].name == name && kinds[at].loads == host_level_loads) return kinds[at].is;
    int found = 0;
    for (uint32_t c = address; c && !found; c = above ? MEM32(c + 0x28) : 0) {
        char text[64] = "";
        object_name(text, c);
        found = !strcmp(text, name);
    }
    kinds[at].address = address; kinds[at].name = name; kinds[at].loads = host_level_loads; kinds[at].is = found;
    return found;
}

static struct { uint32_t level, loads; double seconds; float place[3], radius; } nobody;
static int asks, first;
static void people_asked(void);
#ifdef P2_SCENE_CHECK_BUILD
static void people_check(void);
#endif
void zombies_search(void);                  /* 9848D2D3, before the search: EBX the script's frame, ESI who asks */
void zombies_search(void)
{
    people_asked();
    asks = !shots_as_before && is(MEM32(g_ebx + 4), "ZombiePerimeterCheck", 0);
    if (!asks) return;
    first = 1;
    const uint32_t level = MEM32(g_esi + LEVEL);
    const int known = nobody.level == level && nobody.loads == host_level_loads && nobody.seconds == MEMD(level + SECONDS)
                      && !memcmp(nobody.place, GPTR(g_ebp - 0x4C), 12) && nobody.radius == MEMF(g_ebp - 0x30);
#ifdef P2_SCENE_CHECK_BUILD
    first = known ? 2 : 1;
#else
    if (known) { MEMF(g_ebp - 0x30) = 0; first = 0; }
#endif
    if (!known) {
        nobody.level = level; nobody.loads = host_level_loads; nobody.seconds = MEMD(level + SECONDS);
        memcpy(nobody.place, GPTR(g_ebp - 0x4C), 12);
        nobody.radius = MEMF(g_ebp - 0x30);
    }
}
void zombies_only(void);                    /* 9848D340, the head of the loop: EDI the list, items of next and actor */
void zombies_only(void)
{
#ifdef P2_SCENE_CHECK_BUILD
    people_check();
#endif
    if (!asks) return;
#ifdef P2_SCENE_CHECK_BUILD
    static uint32_t asked, wrong, repeated, there;
    if (!first) return;
    int any = 0;
    for (uint32_t i = g_edi; i; i = MEM32(i)) any |= MEM32(i + 4) && is(CLASS(MEM32(i + 4)), "AWZombie", 1);
    repeated += first == 2; wrong += first == 2 && any;
    there += (uint32_t)any;
    if (first == 1 && any) nobody.level = 0;
    first = 0;
    if (++asked < 3 || asked % 10 == 0) host_log("CHECK zombies near: %u asked, %u again, %u with some, %u wrong\n", (unsigned)asked, (unsigned)repeated, (unsigned)there, (unsigned)wrong);
#else
    uint32_t left = 0, last = 0;
    for (uint32_t i = g_edi; i; i = MEM32(i)) {
        if (!MEM32(i + 4) || !is(CLASS(MEM32(i + 4)), "AWZombie", 1)) continue;
        if (last) MEM32(last) = i; else left = i;
        last = i;
    }
    if (last) MEM32(last) = 0;
    g_edi = left;
    if (first && left) nobody.level = 0;
    first = 0;
#endif
}

/* ------------------------------------------------------------ somebody dies
 * P2Pawn's state Dying tells everybody who can see the place, and PoliceController.UnhookLeader tells the dead man's team. Both do something for few of those near,
 * but a line check was made for each. Here somebody is only looked for with a line if the script would do something about it. This is asked for one after the other,
 * as the original does with its line checks, because what the script does for one may change another. */
static uint32_t controller_at, leader_at, pawn_at, focus_at, places_known;
static int whom;                            /* 0: everybody, 1: who watches or plays, 2: the team */
static uint32_t dying;                      /* the dead person */
static int asks_why(uint32_t function)
{
    if (is(function, "UnhookLeader", 0)) return 2;
    if (!is(function, "BeginState", 0) || !is(OWNER(function), "Dying", 0)) return 0;
    return is(OWNER(OWNER(function)), "P2Pawn", 0);
}
static int in_state(uint32_t object, const char *name)
{
    const uint32_t frame = MEM32(object + 0xC), state = frame ? MEM32(frame + 0x1C) : 0;
    return state && is(state, name, 1);
}
static int matters(uint32_t actor)
{
    if (!actor || !is(CLASS(actor), "P2Pawn", 1)) return 0;
    if (whom == 2) return actor != dying && MEM32(actor + leader_at) == dying;
    const uint32_t c = MEM32(actor + controller_at);
    if (actor == dying || !c) return 0;
    if (is(CLASS(c), "PersonController", 1)) return in_state(c, "WatchForViolence");
    return is(CLASS(c), "P2Player", 1);
}
/* The search goes through all objects, some ms: DestroyActor asks too, so that it is done while a level begins and not in a fight. */
static void find_places(void)
{
    if (places_known == host_level_loads + 1 || (controller_at && leader_at && pawn_at && focus_at)) return;
    places_known = host_level_loads + 1;
    controller_at = object_variable("Pawn", "Controller");
    leader_at = object_variable("P2Pawn", "MyLeader");
    pawn_at = object_variable("PersonController", "MyPawn");
    focus_at = object_variable("Controller", "Focus");
}
static void people_asked(void)              /* with zombies_search */
{
    whom = shots_as_before ? 0 : asks_why(MEM32(g_ebx + 4));
    if (!whom) return;
    find_places();
    if (!controller_at || !leader_at || !pawn_at || !focus_at) { whom = 0; return; }
    dying = whom == 2 ? MEM32(g_esi + pawn_at) : g_esi;
    if (!dying) whom = 0;
}
void people_who_matter(void);               /* 9848D390, for each on the list: EDI the item */
#ifdef P2_SCENE_CHECK_BUILD
static uint32_t told, told_before, told_wrong, told_asked, told_kept;
static void people_check(void)              /* the script had its turn with the last one: nothing may have happened if we would have left him out */
{
    if (!whom || !told) return;
    const uint32_t now = whom == 2 ? MEM32(told + leader_at) : MEM32(MEM32(told + controller_at) + focus_at);
    if (now != told_before) { ++told_wrong; host_log("CHECK people who matter: one was left out who does\n"); }
    told = 0;
}
#endif
void people_who_matter(void)
{
    if (!whom) return;
#ifdef P2_SCENE_CHECK_BUILD
    const uint32_t a = MEM32(g_edi + 4);
    const int one = matters(a);
    told = 0;
    ++told_asked; told_kept += (uint32_t)one;
    if (a && !one && is(CLASS(a), "P2Pawn", 1) && (whom == 2 || MEM32(a + controller_at))) {
        told = a;
        told_before = whom == 2 ? MEM32(a + leader_at) : MEM32(MEM32(a + controller_at) + focus_at);
    }
    static uint32_t lists[3], people[3], last_dying;
    if (dying != last_dying) { ++lists[whom]; last_dying = dying; }
    people[whom] += a && is(CLASS(a), "P2Pawn", 1);
    if (told_asked % 200 == 0 || one)
        host_log("CHECK people who matter: %u dead, %u people; %u in teams, %u people; %u kept, %u wrong\n", (unsigned)lists[1], (unsigned)people[1], (unsigned)lists[2], (unsigned)people[2],
                 (unsigned)told_kept, (unsigned)told_wrong);
#else
    static uint32_t none[2];                /* an item without an actor, the last one */
    while (g_edi && !matters(MEM32(g_edi + 4))) g_edi = MEM32(g_edi);
    if (!g_edi) g_edi = ADDRESS(none);
#endif
}

/* ------------------------------------------------------------ an actor is taken out of the level
 * ULevel::DestroyActor looks at every actor of the level: does it belong to the one that goes, or touch it? Some 2 ms in a street, and a dead policeman takes a dozen
 * with him. The search goes on here to the next one with an answer, and leaves it to the original. */
#define LIST 0x2Cu                          /* of the level: actors, number */
#define OF_ACTOR 0x74u                      /* Owner */
#define TOUCHING 0xBCu                      /* list, number */
static inline int belongs(uint32_t a, uint32_t gone)
{
    if (MEM32(a + OF_ACTOR) == gone) return 1;
    const uint32_t n = MEM32(a + TOUCHING + 4);
    if (!n) return 0;
    const uint32_t *t = GPTR(MEM32(a + TOUCHING));
    for (uint32_t i = 0; i < n; ++i) if (t[i] == gone) return 1;
    return 0;
}
void destroy_search(void);                  /* 983FDCC2: EBX the next actor's number, ESI the level, EDI who goes */
void destroy_search(void)
{
    find_places();
    if (shots_as_before) return;
    const uint32_t *list = GPTR(MEM32(g_esi + LIST));
    const uint32_t n = MEM32(g_esi + LIST + 4), gone = g_edi;
    uint32_t i = g_ebx;
#ifdef P2_SCENE_CHECK_BUILD
    /* by the original's own search through the list */
    static uint32_t asked, found, wrong;
    if (i) return;
    for (; i < n; ++i) {
        const uint32_t a = list[i];
        if (!a) continue;
        static uint32_t item[2];
        item[0] = gone;
        const uint32_t arguments[2] = {ADDRESS(item), ADDRESS(item + 1)}, c = g_ecx, d = g_edx, x = g_eax;
        g_ecx = a + TOUCHING;
        const int theirs = MEM32(a + OF_ACTOR) == gone || guest_call(0x9822BE9Cu, 2, arguments, 1);
        g_ecx = c; g_edx = d; g_eax = x;
        found += (uint32_t)theirs; wrong += theirs != belongs(a, gone);
    }
    if (++asked % 50 == 0) host_log("CHECK destroyed: %u, %u belong to them, %u wrong\n", (unsigned)asked, (unsigned)found, (unsigned)wrong);
#else
    for (; i < n; ++i) {
        if (i + 8 < n && list[i + 8]) {
            __builtin_prefetch(GPTR(list[i + 8] + OF_ACTOR));
            __builtin_prefetch(GPTR(list[i + 8] + TOUCHING + 4));
        }
        if (list[i] && belongs(list[i], gone)) break;
    }
    g_ebx = i;
#endif
}
