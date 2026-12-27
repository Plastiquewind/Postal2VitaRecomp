/* The strip of weapons at the bottom of the screen (GameTypes.P2WeaponSelector). While no weapon is being chosen it waits just below the
 * screen's edge. The game's script nevertheless works out its place twice a frame and draws every cell there, where nobody sees it.
 * Here it gets no turn while it waits. It wakes as soon as a weapon is chosen, or the player, body or level changes, and in any
 * case for one update in 32. The word -ownstrip on the command line leaves everything to the game.
 *
 * The game's InteractionMaster asks each interaction whether it wants to be drawn (bVisible) and updated (bRequiresTick). The answer
 * is "no" only during the call; the strip's own state never changes. */
#include "shim.h"
#include "objects.h"
#include "phases.h"
#include <string.h>

void __real_sub_983FB7A0(void);             /* UInteractionMaster::MasterProcessPostRender(canvas) */
void __wrap_sub_983FB7A0(void);
void __real_sub_983FB9C0(void);             /* UInteractionMaster::MasterProcessTick(seconds) */
void __wrap_sub_983FB9C0(void);
#define CLIENT 0x28u                        /* UInteractionMaster */
#define VIEWPORTS 0x2Cu                     /* UClient: list, count; this game has one */
#define LOCAL 0x58u                         /* UPlayer: list of interactions, count */
#define PAWN 0x268u                         /* AController */
#define LEVEL 0x84u                         /* AActor */

enum { NONE, FOUND, NOT_USED };
static int state;
int weapon_strip_own;                       /* 1: left to the game (phases_command, to compare) */
static uint32_t flags_at, visible, ticks;   /* the word with the switches and their bits */
static uint32_t group, weapon, kind, owner, viewport, actor, now[5], wanted[5];
static const uint32_t size[5] = {12, 12, 4, 4, 4};

static uint32_t place_of(const char *class, const char *name)
{
    const uint32_t at = object_variable(class, name);
    if (!at) state = NOT_USED;
    return at;
}

static void find_places(void)
{
    static const char *const names[5][2] = {{"CurGroupRowPos", "DesGroupRowPos"}, {"CurCarouselPos", "DesCarouselPos"}, {"CarouselAngle", "DesCarouselAngle"},
                                            {"CurCarouselWLOffset", "DesCarouselWLOffset"}, {"CurGroupWLPos", "DesGroupWLPos"}};
    static const char strip[] = "P2WeaponSelector";
    state = FOUND;
    group = place_of(strip, "SelectedGroupIndex");
    weapon = place_of(strip, "SelectedWListIndex");
    kind = place_of(strip, "SelectorType");
    owner = place_of("P2EInteraction", "PlayerOwner");
    viewport = place_of("Interaction", "ViewportOwner");
    actor = place_of("Player", "Actor");
    for (int i = 0; i < 5; ++i) { now[i] = place_of(strip, names[i][0]); wanted[i] = place_of(strip, names[i][1]); }
    flags_at = place_of("Interaction", "bVisible");
    if (place_of("Interaction", "bRequiresTick") != flags_at) state = NOT_USED;
    visible = object_switch("Interaction", "bVisible");
    ticks = object_switch("Interaction", "bRequiresTick");
    if (!visible || !ticks || visible == ticks) state = NOT_USED;
    host_log("weapon strip: switches at %X, %X and %X, choice at %X%s\n", (unsigned)flags_at, (unsigned)visible, (unsigned)ticks, (unsigned)group,
             state == FOUND ? "" : ": NOT USED");
}

static uint32_t strip_of(uint32_t master)
{
    const uint32_t client = MEM32(master + CLIENT), views = client && MEM32(client + VIEWPORTS + 4) ? MEM32(client + VIEWPORTS) : 0;
    const uint32_t player = views ? MEM32(views) : 0;
    if (!player || state == NOT_USED || weapon_strip_own) return 0;
    const uint32_t list = MEM32(player + LOCAL), count = MEM32(player + LOCAL + 4);
    for (uint32_t i = 0; list && i < count; ++i) {
        const uint32_t one = MEM32(list + 4 * i);
        char name[64];
        if (!one) continue;
        object_name(name, CLASS(one));
        if (strcasecmp(name, "P2WeaponSelector")) continue;
        if (state == NONE) {
            if (guest_command_line && strstr(guest_command_line, "-ownstrip")) { state = NOT_USED; return 0; }
            find_places();
        }
        return state == FOUND ? one : 0;
    }
    return 0;
}

/* Its last update found nothing chosen and changed nothing, so the next one would do the same. */
static struct { uint32_t strip, player, pawn, level; } rested;

static int waits(uint32_t strip)
{
    if (MEM32(strip + group) != 0xFFFFFFFFu || MEM32(strip + weapon) != 0xFFFFFFFFu) return 0;
    for (int i = 0; i < 5; ++i) if (memcmp(GPTR(strip + now[i]), GPTR(strip + wanted[i]), size[i])) return 0;
    return 1;
}

static int rests(uint32_t strip)
{
    if (strip != rested.strip || !waits(strip)) return 0;
    const uint32_t player = MEM32(strip + owner);
    return player && player == rested.player && player == MEM32(MEM32(strip + viewport) + actor) &&
           MEM32(player + PAWN) == rested.pawn && MEM32(player + LEVEL) == rested.level;
}

/* The call with one of the strip's switches off. The strip may be gone from the list afterwards. */
static void without(uint32_t master, uint32_t strip, uint32_t bit, void (*call)(void))
{
    static uint32_t off_strip, off_bit;     /* still there if the game left the last call by an exception */
    if (off_bit && off_strip == strip) MEM32(strip + flags_at) |= off_bit;
    off_bit = 0;
    if (!(MEM32(strip + flags_at) & bit)) { call(); return; }
    MEM32(strip + flags_at) &= ~bit;
    off_strip = strip; off_bit = bit;
    call();
    if (strip_of(master) == strip) MEM32(strip + flags_at) |= bit;
    off_bit = 0;
}

void __wrap_sub_983FB7A0(void)
{
    const uint32_t master = g_ecx, strip = strip_of(master);
    if (strip && !*(const uint8_t *)GPTR(strip + kind) && rests(strip)) without(master, strip, visible, __real_sub_983FB7A0);
    else __real_sub_983FB7A0();
}

void __wrap_sub_983FB9C0(void)
{
    static uint32_t turn;
    const uint32_t master = g_ecx, strip = strip_of(master);
    if (!strip) { __real_sub_983FB9C0(); return; }
    if (++turn % 32 && rests(strip)) { without(master, strip, ticks, __real_sub_983FB9C0); return; }
    const int idle = waits(strip);
    rested.strip = 0;
    __real_sub_983FB9C0();
    if (!idle || strip_of(master) != strip || !waits(strip)) return;
    const uint32_t player = MEM32(strip + owner);
    if (!player || !MEM32(player + PAWN)) return;
    rested.strip = strip; rested.player = player; rested.pawn = MEM32(player + PAWN); rested.level = MEM32(player + LEVEL);
}
