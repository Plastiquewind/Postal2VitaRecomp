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
static struct { uint32_t address, loads; int is; } kinds[256];
/* Whether a script's function has this name, or a class or one above it: 0 and 1 */
static int is(uint32_t address, const char *name, int above)
{
    const uint32_t at = (address * 0x9E3779B1u) >> 24;
    if (kinds[at].address == address && kinds[at].loads == host_level_loads) return kinds[at].is;
    int found = 0;
    for (uint32_t c = address; c && !found; c = above ? MEM32(c + 0x28) : 0) {
        char text[64] = "";
        object_name(text, c);
        found = !strcmp(text, name);
    }
    kinds[at].address = address; kinds[at].loads = host_level_loads; kinds[at].is = found;
    return found;
}

static struct { uint32_t level, loads; double seconds; float place[3], radius; } nobody;
static int asks, first;
void zombies_search(void);                  /* 9848D2D3, before the search: EBX the script's frame, ESI who asks */
void zombies_search(void)
{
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
