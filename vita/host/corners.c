/* Buttons on the touch screen, for what the Vita has no buttons for: previous and next weapon, crouch, kick. To the game they are
 * an Xbox controller's (pad_vita.c). One more opens a row with what a PC has only on its keyboard: flipping people off, shouting "Get down!"
 * and suicide. Those are commands to the game's console (corners_act). A quick swipe over the back panel changes weapons too. They are there only while the player
 * walks about, and are drawn over the finished frame, so the game knows nothing of them. Pictures: tools/corner_art.py. */
#include "objects.h"
#include "corners.h"
#include "d3d8.h"
#include "far_ticks.h"
#include "input.h"
#include "phases.h"
#include "corner_art.h"
#include <strings.h>

#define SIDE 92.f                           /* of a picture, in pixels of the screen; 8.7 are a millimetre, on the back too */
#define REACH 80.f                          /* how far from its middle a touch counts */
#define SWIPE 170.f                         /* so far a finger must go on the back, */
#define SWIPE_TIME 300000u                  /* within so many microseconds */
#define PRESS_TIME 120000u                  /* a swipe holds the button so long */
#define LIT_TIME 200000u                    /* a touched button is lit at least so long */
#define OPEN_TIME 4000000u                 /* the row closes by itself after so long */
#define RADAR 0.9f                          /* width of the radar on the screen for each unit of RadarSize */
#define PAWN 0x268u                         /* AController */
#define ACTORS 0x2Cu                        /* ULevel; the first actor is the level's LevelInfo */
enum { PREVIOUS, NEXT, CROUCH, KICK, MORE, FLIP_OFF, GET_DOWN, SUICIDE, BUTTONS, LENSES = 8, CROSS = 10, FINGERS = 8, TRAIL = 32 };

const uint8_t (*const corners_hints)[16384] = corner_hints;

static const uint16_t meaning[BUTTONS] = {PAD_LB, PAD_RB, PAD_LEFT_STICK, PAD_RIGHT_STICK};       /* the others have none */
static const char *const commands[BUTTONS] = {[FLIP_OFF] = "MiddleFinger", [GET_DOWN] = "DudeShoutGetDown", [SUICIDE] = "Suicide"};
/* The weapons are in a column right above crouch, where the left thumb is anyway: next on top, previous below it. The lowest drips end 39 pixels above the screen's edge. */
static struct { float x, y; } place[BUTTONS] = {{62, 345}, {62, 229}, {62, 461}, {898, 461}, {62, 113}, {190, 113}, {318, 113}, {446, 113}};
static int shown;                           /* the player can use them now */
static uint32_t held;                       /* the controller's buttons */
static uint64_t open_until;                 /* 0: the row is closed */
static int chosen;                          /* one of the row, for corners_act; 0 none */
static enum { WEAPONS, CAMERA, SCOPE } use; /* what the two weapon buttons do now */
/* The game has "previous weapon" zoom a scope in, but the camera around a dying player out. Here the lower one always zooms out. */
static uint16_t button_of(int i) { return meaning[use == SCOPE && i <= NEXT ? NEXT - i : i]; }

/* The row is there only while it is open, and nothing of it while the player dies. */
static int is_there(int i) { return i < MORE || (use != CAMERA && (i == MORE || open_until)); }

/* ---- fingers */
typedef struct {
    int down, id, button, swiped;
    uint32_t steps;
    struct { float x, y; uint64_t when; } trail[TRAIL];     /* where it was lately, on the back */
} finger;
static finger front[FINGERS], back[FINGERS];
static int crouching;                       /* until the next touch: the thumb that would hold it has to walk */
static uint32_t tapped;                     /* bits of buttons touched since the last reading, which may be over already */
static int swipes[2];                       /* to the left, to the right, not given to the game yet */

static int button_at(float x, float y)
{
    int best = -1;
    float least = REACH * REACH;
    for (int i = 0; i < BUTTONS; ++i) {
        if (!is_there(i)) continue;
        const float a = x - place[i].x, b = y - place[i].y, d = a * a + b * b;
        if (d < least) { least = d; best = i; }
    }
    return best;
}

/* -1 to the left, 1 to the right, 0 none: the finger is far enough from where it was a moment ago, and went mostly sideways. */
static int swiped(const finger *f, const corners_finger *now, uint64_t when)
{
    for (uint32_t i = f->steps > TRAIL ? f->steps - TRAIL : 0; i < f->steps; ++i) {
        const float across = now->x - f->trail[i % TRAIL].x, along = now->y - f->trail[i % TRAIL].y;
        if (when - f->trail[i % TRAIL].when <= SWIPE_TIME && fabsf(across) >= SWIPE && fabsf(across) > 2 * fabsf(along)) return across > 0 ? 1 : -1;
    }
    return 0;
}

/* A finger presses the button it comes down on until it is lifted, wherever it slides; crouch stays until it is touched again. A swipe is one weapon until it is lifted. */
void corners_touch(int on_back, const corners_finger *now, int count, uint64_t when)
{
    finger *known = on_back ? back : front;
    for (int i = 0; i < FINGERS; ++i) {
        int still = 0;
        for (int k = 0; k < count; ++k) still |= now[k].id == known[i].id;
        if (!still) known[i].down = 0;
    }
    for (int k = 0; k < count; ++k) {
        finger *f = NULL, *unused = NULL;
        for (int i = 0; i < FINGERS; ++i) {
            if (known[i].down && known[i].id == now[k].id) f = &known[i];
            else if (!known[i].down) unused = &known[i];
        }
        if (!f) {
            if (!unused) continue;
            f = unused;
            f->down = 1; f->id = now[k].id; f->button = -1; f->swiped = 0; f->steps = 0;
            if (!on_back && shown) f->button = button_at(now[k].x, now[k].y);
            if (f->button == CROUCH) { crouching = !crouching; f->button = -1; }
            if (f->button == MORE) open_until = open_until ? 0 : host_ticks_us() + OPEN_TIME;
            if (f->button > MORE) { chosen = f->button; open_until = 0; }
            if (f->button >= MORE) f->button = -1;
            if (f->button >= 0) tapped |= 1u << f->button;
        }
        if (!on_back || f->swiped) continue;
        const int way = swiped(f, &now[k], when);
        if (way) {
            f->swiped = 1;
            if (shown && swipes[way > 0] < 3) ++swipes[way > 0];
        }
        const uint32_t at = f->steps++ % TRAIL;
        f->trail[at].x = now[k].x; f->trail[at].y = now[k].y; f->trail[at].when = when;
    }
}

/* Once for each time the game reads the controller. Every touch is seen at least once, however short it was. */
uint32_t corners_buttons(uint64_t when)
{
    static uint64_t until;
    static int swiping = -1;
    uint32_t bits = tapped, buttons = 0;
    tapped = 0;
    if (!shown) { swipes[0] = swipes[1] = 0; swiping = -1; return 0; }
    for (int i = 0; i < FINGERS; ++i) if (front[i].down && front[i].button >= 0) bits |= 1u << front[i].button;
    if (swiping >= 0 && when >= until) swiping = -1;        /* let go for one reading between two swipes */
    else if (swiping < 0 && (swipes[0] || swipes[1])) { swiping = swipes[1] != 0; --swipes[swiping]; until = when + PRESS_TIME; }
    if (swiping >= 0) bits |= 1u << (swiping ? NEXT : PREVIOUS);
    if (crouching) bits |= 1u << CROUCH;
    for (int i = 0; i < BUTTONS; ++i) if (bits >> i & 1) buttons |= button_of(i);
    return buttons;
}

void corners_pressed(uint32_t buttons)
{
    held = buttons;
    if (shown && buttons & PAD_A) crouching = 0;            /* a jump */
}

/* The game's thread between two updates (window.c) */
void corners_act(void)
{
    const int now = chosen;
    chosen = 0;
    if (now && shown) phases_command(commands[now]);
}

/* ---- the game */
/* A class's variable. Where it lies in the class's objects is found by a variable whose place is known. */
static uint32_t find_property(const char *class, const char *name)
{
    const uint32_t list = MEM32(GOBJECTS), count = MEM32(GOBJECTS + 4);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t object = MEM32(list + 4 * i);
        char text[64];
        if (!object || !OWNER(object)) continue;
        object_name(text, object);
        if (strcasecmp(text, name)) continue;
        object_name(text, OWNER(object));
        if (strcasecmp(text, class)) continue;
        object_name(text, CLASS(object));
        const size_t length = strlen(text);
        if (length > 8 && !strcmp(text + length - 8, "Property")) return object;
    }
    return 0;
}

uint32_t object_variable(const char *class, const char *name)
{
    static uint32_t place;                  /* in the variable, the word that says where it lies: the same for all */
    if (!place) {
        const uint32_t pawn = find_property("Controller", "Pawn"), weapon = find_property("Pawn", "Weapon");
        if (!pawn || !weapon) return 0;
        for (uint32_t at = FIRST_VARIABLE; at < 0x80 && !place; at += 4) if (MEM32(pawn + at) == PAWN && MEM32(weapon + at) == 0x30C) place = at;
    }
    const uint32_t property = place ? find_property(class, name) : 0, at = property ? MEM32(property + place) : 0;
    return at >= FIRST_VARIABLE && at < 0x4000 ? at : 0;
}

uint32_t object_switch(const char *class, const char *name)
{
    static uint32_t place;                  /* the word with the bit, found by three switches in a row */
    if (!place) {
        const uint32_t a = find_property("Interaction", "bActive"), b = find_property("Interaction", "bVisible"), c = find_property("Interaction", "bRequiresTick");
        if (!a || !b || !c) return 0;
        for (uint32_t at = FIRST_VARIABLE; at < 0x90 && !place; at += 4) if (MEM32(a + at) == 1 && MEM32(b + at) == 2 && MEM32(c + at) == 4) place = at;
    }
    const uint32_t property = place ? find_property(class, name) : 0, bit = property ? MEM32(property + place) : 0;
    return bit & (bit - 1) ? 0 : bit;
}

static uint32_t weapon_at, zoomed, screen_at, pauser_at, radar_at, radar_size_at;
static int find_places(void)
{
    static int known;                       /* 1 yes, 2 this game is another version */
    if (known) return known == 1;
    known = 2;
    const uint32_t pawn = find_property("Controller", "Pawn"), screen = find_property("P2Player", "CurrentScreen"), pauser = find_property("LevelInfo", "Pauser"),
                   radar = find_property("P2Player", "RadarState"), size = find_property("P2Player", "RadarSize"), weapon = find_property("Pawn", "Weapon");
    if (!pawn || !screen || !pauser || !radar || !size || !weapon) { host_log("corners: variables not found\n"); return 0; }
    for (uint32_t at = FIRST_VARIABLE; at < 0x80 && known == 2; at += 4) {
        if (MEM32(pawn + at) != PAWN) continue;
        screen_at = MEM32(screen + at); pauser_at = MEM32(pauser + at); radar_at = MEM32(radar + at); radar_size_at = MEM32(size + at); weapon_at = MEM32(weapon + at);
        if (screen_at >= PAWN && screen_at < 0x4000 && pauser_at >= FIRST_VARIABLE && pauser_at < 0x2000 &&
            radar_at >= PAWN && radar_at < 0x4000 && radar_size_at >= PAWN && radar_size_at < 0x4000) known = 1;
    }
    host_log("corners: screen at %X, pauser at %X, radar at %X and %X%s\n", (unsigned)screen_at, (unsigned)pauser_at, (unsigned)radar_at,
             (unsigned)radar_size_at, known == 1 ? "" : ": NOT USED");
    return known == 1;
}

/* The player walks about: no menu, map or other full screen, no pause. */
static int playing(uint32_t level, uint32_t player)
{
    static uint32_t asked, loads;           /* a new level may lie where the menu's was, so the address alone does not tell them apart */
    static int menu;
    if (!level || !player || !MEM32(player + PAWN)) return 0;
    if (asked != level || loads != host_level_loads) {
        char name[64];
        object_name(name, object_package(level));
        menu = !strcasecmp(name, "Startup") || !strcasecmp(name, "Entry") || !strcasecmp(name, "Index") || !strncasecmp(name, "Intro", 5);
        asked = level;
        loads = host_level_loads;
    }
    if (menu) return 0;
    if (!find_places()) return 1;           /* better buttons over a menu than none in the game */
    const uint32_t actors = MEM32(level + ACTORS), info = actors ? MEM32(actors) : 0;
    return info && !MEM32(info + pauser_at) && !MEM32(player + screen_at);
}

/* A class or one that it extends */
static int is_a(uint32_t class, uint32_t wanted)
{
    for (int i = 0; class && i < 32; ++i, class = MEM32(class + 0x28)) if (class == wanted) return 1;
    return 0;
}
/* The two weapon buttons zoom while the player dies or steers with the radar, and while a rifle's scope is used. */
static int use_now(uint32_t player)
{
    static uint32_t asked_state, asked_weapon, loads;
    static int camera, scoped;
    if (loads != host_level_loads) { asked_state = asked_weapon = 0; camera = scoped = 0; zoomed = 0; loads = host_level_loads; }
    const uint32_t frame = MEM32(player + 0xC), state = frame ? MEM32(frame + 0x1C) : 0;    /* the state it is in, an object */
    if (state != asked_state) {
        char name[64] = "";
        if (state) object_name(name, state);
        camera = !strcmp(name, "Dead") || !strcmp(name, "PlayerRadarTargetting") || !strncmp(name, "PlayerSuicid", 12);
        asked_state = state;
    }
    if (camera) return CAMERA;
    const uint32_t pawn = MEM32(player + PAWN), weapon = pawn && weapon_at ? MEM32(pawn + weapon_at) : 0;
    if (weapon != asked_weapon) {
        zoomed = weapon ? find_property("RifleWeapon", "bZoomed") : 0;      /* not there in a level without a rifle */
        scoped = zoomed && is_a(CLASS(weapon), OWNER(zoomed));
        asked_weapon = weapon;
    }
    return scoped && MEM32(weapon + MEM32(zoomed + 0x48)) & MEM32(zoomed + 0x6C) ? SCOPE : WEAPONS;     /* its place and its bit */
}

/* The game's thread looks at the game; the one that draws takes the triangles from here. */
static d3d8_corner corners[BUTTONS][6];
static uint32_t quads;
static int failed;
void corners_look(void)
{
    static uint64_t lit_until[BUTTONS];
    static uint32_t last_level, loads;
    uint32_t level = 0;
    const uint32_t player = far_ticks_player(&level);
    if (level != last_level || loads != host_level_loads) { crouching = chosen = 0; open_until = 0; last_level = level; loads = host_level_loads; }
    shown = !failed && playing(level, player);
    if (!shown) { open_until = 0; return; }
    /* The radar fills the lower right corner when it is there: kick goes to the left of it. */
    place[KICK].x = radar_size_at && MEM8(player + radar_at) ? 960 - RADAR * MEMF(player + radar_size_at) - SIDE / 2 - 6 : 898;

    use = use_now(player);
    if (use == CAMERA) crouching = 0;
    const uint64_t now = host_ticks_us();
    if (use == CAMERA || now >= open_until) open_until = 0;
    quads = 0;
    for (int i = 0; i < BUTTONS; ++i) {
        if (!is_there(i)) continue;
        if (held & button_of(i)) lit_until[i] = now + LIT_TIME;
        const int lit = now < lit_until[i] || (i >= MORE && open_until);
        const int which = use != WEAPONS && i <= NEXT ? LENSES + i : i == MORE && open_until ? CROSS : i;
        const float half = SIDE / 2 * (i > MORE ? 1.09f : lit ? 1.18f : 1), u = (float)(which % 4) / 4, w = (float)(which / 4) / 4;
        const uint32_t color = lit ? 0xFFFFFFFFu : 0x80FFFFFFu;
        for (int k = 0; k < 6; ++k) {
            static const uint8_t right[6] = {0, 1, 0, 0, 1, 1}, low[6] = {0, 0, 1, 1, 0, 1};
            corners[quads][k] = (d3d8_corner){place[i].x + (right[k] ? half : -half) - .5f, place[i].y + (low[k] ? half : -half) - .5f, 0, 1, color,
                                    u + (right[k] ? .25f : 0), w + (low[k] ? .25f : 0)};
        }
        ++quads;
    }
}
void corners_draw(void)
{
    static d3d_texture *picture;
    if (!shown) return;
    if (!picture && !(picture = d3d8_picture(512, 512, F_DXT5, corner_icons[0]))) { failed = 1; return; }
    d3d8_overlay(picture, corners[0], 2 * quads);
}
