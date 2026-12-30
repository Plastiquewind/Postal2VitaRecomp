/* The icons and numbers over the scene (P2HUD.DrawHUD). The script works out the same few pictures anew in every frame, 2.9 ms on the Vita, nearly all of it
 * in the interpreter of scripts. Here the pictures that it draws are kept (UCanvas::DrawTile: a picture, its place, size, color and style; letters are
 * pictures too). While the script draws the same twice in a row, the next AGAIN frames draw what was kept, and then the script has its turn again.
 *
 * What the player waits for is looked at in every frame (look): health, armor, weapon, ammunition, the chosen thing and its amount, messages and hints. When any of
 * it is new, the script runs at once. All else, as the wanted level, is on the screen at most AGAIN frames later. What moves in every frame, as the radar, is never the same
 * twice, so then the script always runs. There are three exceptions, all but the first seen mostly in fights:
 *   - the beating heart: its size is worked out here, as the script does;
 *   - the red edges that fade after a hit: their color is worked out here too. A new hit is new to look();
 *   - the bar in the badge of the wanted level, which gets shorter all the time: it may lag behind like the badge itself.
 *
 * The console command in HUD.PostRender asks for a setting whose answer nothing uses. It is passed over from the second time on, as in fast_scripts.c.
 *
 * With P2_SCENE_CHECK_BUILD the script always runs, and what would have been drawn is compared with what it draws. */
#include "shim.h"
#include "objects.h"
#include "host.h"
#include <math.h>
#include "hud_again.h"
#include <string.h>

void __real_sub_98056310(void);

#define DRAW_TILE 0x983C9080u               /* UCanvas::DrawTile(picture, x, y, width, height, u, v, its width, its height, z, color, fog) */
#define CODE(frame) MEM32((frame) + 0xC)
#define PAWN 0x268u                         /* AController */
enum { AGAIN = 3, MOST = 160, WORDS = 18, LOOKS = 72, STATE = 0x28, STATE_SIZE = 0x40, STYLE = 0x58, SIZE_X = 0x68, LONG_AGO = 500000 };

enum { HURTS = 5, COLOR = 10 };             /* of the places in HurtBarTime: four edges and a skull; where a tile has its color */

int hud_as_before, hud_edges_as_before;

typedef struct { uint32_t word[WORDS], style; } tile;
static tile kept[MOST], drawn[MOST];
static uint32_t kept_count, drawn_count, really_drawn;
static int records;
static uint32_t now[LOOKS], before[LOOKS], looks;       /* what the pictures follow from */
static uint8_t canvas_after[STATE_SIZE];                /* the canvas's own variables when the script is done */
static uint32_t of_hud, of_canvas, loads;
static uint64_t last;
static int same_twice, age;
#ifdef P2_SCENE_CHECK_BUILD
static uint32_t kept_looks[LOOKS];
static int first_other;
#endif

static struct {
    uint32_t player, flags, messages, more_messages, weapon_hint, weapon_until, thing_hint, thing_until, heart, pump_x, pump_y, scale, wanted, edges[3];      /* P2HUD */
    uint32_t view, state, catnip, hurt, hurt_color;     /* P2Player */
    uint32_t health, armor, weapon, thing;  /* P2Pawn */
    uint32_t ammunition, reload, count, amount, width, height;
} at;
static int find_places(void)
{
    static int known;                       /* 1 yes, 2 this game is another version */
    static const struct { uint32_t *to; const char *class, *name; } all[] = {
        {&at.player, "P2HUD", "OurPlayer"}, {&at.flags, "HUD", "bHideHUD"}, {&at.messages, "FPSHUD", "LocalMessages"}, {&at.more_messages, "P2HUD", "HudMsgs"},
        {&at.weapon_hint, "P2HUD", "WeapHint1"}, {&at.weapon_until, "P2HUD", "WeapHintDeathTime"}, {&at.thing_hint, "P2HUD", "InvHint1"}, {&at.thing_until, "P2HUD", "InvHintDeathTime"},
        {&at.heart, "P2HUD", "HeartIcon"}, {&at.pump_x, "P2HUD", "HeartPumpSizeX"}, {&at.pump_y, "P2HUD", "HeartPumpSizeY"}, {&at.scale, "P2HUD", "Scale"},
        {&at.wanted, "P2HUD", "WantedBar"}, {&at.edges[0], "P2HUD", "TopHurtBar"}, {&at.edges[1], "P2HUD", "SideHurtBar"}, {&at.edges[2], "P2HUD", "SkullHurtBar"},
        {&at.hurt, "P2Player", "HurtBarTime"}, {&at.hurt_color, "P2Player", "HurtBarAlpha"},
        {&at.view, "PlayerController", "ViewTarget"}, {&at.state, "P2Player", "HudViewState"}, {&at.catnip, "P2Player", "CatnipUseTime"},
        {&at.health, "Pawn", "Health"}, {&at.armor, "P2Pawn", "Armor"}, {&at.weapon, "Pawn", "Weapon"}, {&at.thing, "Pawn", "SelectedItem"},
        {&at.ammunition, "Weapon", "AmmoType"}, {&at.reload, "Weapon", "ReloadCount"}, {&at.count, "Ammunition", "AmmoAmount"}, {&at.amount, "P2PowerupInv", "Amount"},
        {&at.width, "BitmapMaterial", "USize"}, {&at.height, "BitmapMaterial", "VSize"}};
    if (known) return known == 1;
    known = 1;
    for (uint32_t i = 0; i < sizeof all / sizeof *all; ++i)
        if (!(*all[i].to = object_variable(all[i].class, all[i].name))) { known = 2; host_log("hud: %s.%s was not found\n", all[i].class, all[i].name); }
    return known == 1;
}

static int is_a(uint32_t object, const char *name)
{
    static uint32_t last_class, last_loads;
    static int last_is;
    const uint32_t class = CLASS(object);
    if (class == last_class && last_loads == host_level_loads) return last_is;
    last_is = 0; last_class = class; last_loads = host_level_loads;
    for (uint32_t c = class; c && !last_is; c = MEM32(c + 0x28)) { char text[64]; object_name(text, c); last_is = !strcmp(text, name); }
    return last_is;
}

static void look(uint32_t hud, uint32_t canvas)
{
    uint32_t n = 0;
#define LOOK(v) (now[n++] = (v))
    const uint32_t player = MEM32(hud + at.player), pawn = player ? MEM32(player + PAWN) : 0;
    LOOK(player); LOOK(pawn); LOOK(MEM32(hud + at.flags));
    for (uint32_t i = 0; i < 8; ++i) { const uint32_t m = hud + at.messages + 0x30 * i; LOOK(MEM32(m)); LOOK(MEM32(m + 4)); LOOK(MEM32(m + 0x20)); }
    LOOK(MEM32(hud + at.more_messages)); LOOK(MEM32(hud + at.more_messages + 4));
    for (uint32_t i = 0; i < 3; ++i) { LOOK(MEM32(hud + at.weapon_hint + 12 * i)); LOOK(MEM32(hud + at.thing_hint + 12 * i)); }
    LOOK(MEM32(hud + at.weapon_until)); LOOK(MEM32(hud + at.thing_until));
    LOOK(MEM32(canvas + 0x44)); LOOK(MEM32(canvas + 0x48)); LOOK(MEM32(canvas + SIZE_X)); LOOK(MEM32(canvas + SIZE_X + 4));
    if (player) { LOOK(MEM32(player + at.view)); LOOK(MEM32(player + at.state)); LOOK(MEMF(player + at.catnip) > 0); }
    if (player && !hud_edges_as_before) {
        uint32_t there = 0;
        for (uint32_t i = 0; i < HURTS; ++i) there |= (uint32_t)(MEMF(player + at.hurt + 4 * i) > 0) << i;
        LOOK(there); LOOK(MEM32(player + at.hurt_color));
        LOOK(MEM32(player + at.hurt + 4 * HURTS));      /* a kiss: left to the script while it is there */
    }
    if (pawn) {
        const uint32_t weapon = MEM32(pawn + at.weapon), thing = MEM32(pawn + at.thing), ammunition = weapon ? MEM32(weapon + at.ammunition) : 0;
        LOOK(MEM32(pawn + at.health)); LOOK(MEM32(pawn + at.armor)); LOOK(weapon); LOOK(thing); LOOK(ammunition);
        if (weapon) LOOK(MEM8(weapon + at.reload));
        if (ammunition) LOOK(MEM32(ammunition + at.count));
        if (thing && is_a(thing, "P2PowerupInv")) LOOK(MEM32(thing + at.amount));
    }
    looks = n;
}

void hud_tile(void);                        /* 983C9080: ECX the canvas */
void hud_tile(void)
{
    if (!records || !ON_MAIN_PROCESSOR) return;
    if (drawn_count < MOST) { memcpy(drawn[drawn_count].word, GPTR(g_esp + 4), sizeof drawn[0].word); drawn[drawn_count].style = MEM32(g_ecx + STYLE); }
    ++drawn_count;
}
void hud_any_tile(void);                    /* 984732F0, FCanvasUtil::DrawTile, which the other calls */
void hud_any_tile(void) { if (records && ON_MAIN_PROCESSOR) ++really_drawn; }

/* The heart's width and height: Scale * (its own + (pump * 64 / height * its own - its own / 4)), and its middle stays */
static void beat(tile *t, uint32_t hud)
{
    float *place = (float *)&t->word[1], *size = (float *)&t->word[3];
    const uint32_t heart = MEM32(hud + at.heart);
    const int32_t own[2] = {(int32_t)MEM32(heart + at.width), (int32_t)MEM32(heart + at.height)};
    const float pumps[2] = {MEMF(hud + at.pump_x), MEMF(hud + at.pump_y)}, scale = MEMF(hud + at.scale);
    if (own[1] <= 0) return;
    for (int i = 0; i < 2; ++i) {
        const float s = scale * ((float)own[i] + (pumps[i] * (64.0f / (float)own[1]) * (float)own[i] - (float)(own[i] / 4)));
        place[i] += (size[i] - s) / 2;
        size[i] = s;
    }
}
static int is_edge(uint32_t picture, uint32_t hud) { return picture == MEM32(hud + at.edges[0]) || picture == MEM32(hud + at.edges[1]) || picture == MEM32(hud + at.edges[2]); }
/* DrawHurtBars: the time that is left * a number, as a byte of red. The edges are drawn in the order of HurtBarTime, those that have time left. */
static void fade(tile *tiles, uint32_t count, uint32_t hud)
{
    const uint32_t player = MEM32(hud + at.player);
    uint32_t next = 0;
    if (!player || hud_edges_as_before) return;
    for (uint32_t i = 0; i < count; ++i) {
        if (!tiles[i].word[0] || !is_edge(tiles[i].word[0], hud)) continue;
        while (next < HURTS && !(MEMF(player + at.hurt + 4 * next) > 0)) ++next;
        if (next == HURTS) return;
        const float left = MEMF(player + at.hurt + 4 * next), red = next == 4 ? left * 100.0f / 2.0f : left * (float)(int32_t)MEM32(player + at.hurt_color);
        const float plane = (float)(uint8_t)(int32_t)red / 255.0f;
        memcpy(&tiles[i].word[COLOR], &plane, 4);
        ++next;
    }
}
/* But for the size of the heart, the color of the edges and the length of the bar */
static int same(const tile *a, const tile *b, uint32_t hud)
{
    const uint32_t picture = a->word[0];
    if (picture != b->word[0] || (uint8_t)a->style != (uint8_t)b->style) return 0;
    if (picture && picture == MEM32(hud + at.heart)) return !memcmp(a->word + 5, b->word + 5, (WORDS - 5) * 4);
    if (picture && !hud_edges_as_before) {
        if (picture == MEM32(hud + at.wanted)) return !memcmp(a->word + 1, b->word + 1, 8) && !memcmp(a->word + 4, b->word + 4, (WORDS - 4) * 4);
        if (is_edge(picture, hud)) return !memcmp(a->word + 1, b->word + 1, (COLOR - 1) * 4) && !memcmp(a->word + COLOR + 1, b->word + COLOR + 1, (WORDS - COLOR - 1) * 4);
    }
    return !memcmp(a->word + 1, b->word + 1, (WORDS - 1) * 4);
}

static void run_script(uint32_t hud, uint32_t canvas, uint32_t frame)
{
    records = 1; drawn_count = really_drawn = 0;
    g_ecx = hud;
    __real_sub_98056310();
    records = 0;
    same_twice = of_hud == hud && of_canvas == canvas && loads == host_level_loads && drawn_count == kept_count && drawn_count <= MOST && really_drawn == drawn_count;
    for (uint32_t i = 0; same_twice && i < drawn_count; ++i) same_twice = same(&drawn[i], &kept[i], hud);
#ifdef P2_SCENE_CHECK_BUILD
    first_other = -1;
    for (uint32_t i = 0; first_other < 0 && i < drawn_count && i < MOST; ++i) if (!same(&drawn[i], &kept[i], hud)) first_other = (int)i;
#endif
    if (drawn_count <= MOST) memcpy(kept, drawn, drawn_count * sizeof *drawn);
    kept_count = drawn_count;
    memcpy(canvas_after, GPTR(canvas + STATE), STATE_SIZE);
    of_hud = hud; of_canvas = canvas; loads = host_level_loads; age = 0;
    (void)frame;
}

static void draw_again(uint32_t hud, uint32_t canvas)
{
    const uint32_t heart = MEM32(hud + at.heart);
    fade(kept, kept_count, hud);
    for (uint32_t i = 0; i < kept_count; ++i) {
        if (heart && kept[i].word[0] == heart) beat(&kept[i], hud);
        MEM8(canvas + STYLE) = (uint8_t)kept[i].style;
        g_ecx = canvas;
        guest_call(DRAW_TILE, WORDS, kept[i].word, 1);
    }
    memcpy(GPTR(canvas + STATE), canvas_after, STATE_SIZE);
}

#ifdef P2_SCENE_CHECK_BUILD
/* The script runs after all; tells how often it draws something else than what was kept, and if so, whether only later by some frames. */
static void compare(uint32_t hud, uint32_t canvas, uint32_t frame)
{
    static unsigned times, other, places, state, edges, edges_off, bars;
    static float bar_off;
    static tile mine[MOST];
    static float off;
    const uint32_t heart = MEM32(hud + at.heart), count = kept_count;
    uint8_t after[STATE_SIZE];
    memcpy(mine, kept, count * sizeof *mine);
    for (uint32_t i = 0; i < count; ++i) if (heart && mine[i].word[0] == heart) beat(&mine[i], hud);
    fade(mine, count, hud);
    memcpy(after, canvas_after, STATE_SIZE);
    const int older = age;
    run_script(hud, canvas, frame);
    age = older;
    int bad = drawn_count != count;
    uint32_t first = 0;
    for (uint32_t i = 0; !bad && i < count; ++i) {
        if (!same(&mine[i], &drawn[i], hud)) { bad = 1; first = i; }
        for (int k = 1; k < 5 && !bad; ++k) {
            const float d = fabsf(*(float *)&mine[i].word[k] - *(float *)&drawn[i].word[k]);
            if (mine[i].word[0] && mine[i].word[0] == MEM32(hud + at.wanted)) continue;
            if (d > off) off = d;
            if (d > 0.01f) ++places;
        }
        if (mine[i].word[0] && is_edge(mine[i].word[0], hud)) { ++edges; edges_off += mine[i].word[COLOR] != drawn[i].word[COLOR]; }
        if (mine[i].word[0] && mine[i].word[0] == MEM32(hud + at.wanted)) { const float d = fabsf(*(float *)&mine[i].word[3] - *(float *)&drawn[i].word[3]); ++bars; if (d > bar_off) bar_off = d; }
    }
    if (!bad && memcmp(after, canvas_after, STATE_SIZE)) { ++state; if (state < 5) host_log("CHECK hud: the canvas is left in another state\n"); }
    ++times; other += (unsigned)bad;
    if (bad && other < 25) {
        char name[64] = "";
        if (first < drawn_count && drawn[first].word[0]) object_name(name, drawn[first].word[0]);
        host_log("CHECK hud: %u pictures kept, %u drawn, other from %u (%s)\n", (unsigned)count, (unsigned)drawn_count, (unsigned)first, name);
    }
    if (times % 100 == 0) host_log("CHECK hud, fights: %u edges, %u in another color; %u bars, at most %g of a pixel off\n", edges, edges_off, bars, (double)bar_off);
    if (times % 300 == 0) host_log("CHECK hud: %u times, %u with other pictures, %u at other places (at most %g off), %u states of the canvas; %u pictures now\n", times, other, places, (double)off, state, (unsigned)count);
}
#endif

/* What the console command's parameters look like, to pass over them */
static int pass_over(uint32_t frame)
{
    static uint8_t text[128];
    static uint32_t length, where, of_load;
    const uint32_t code = CODE(frame);
    if (length && of_load == host_level_loads && where == code && !memcmp(text, GPTR(code), length)) { CODE(frame) = code + length; return 1; }
    __real_sub_98056310();
    length = CODE(frame) - code;
    if (!length || length > sizeof text) length = 0;
    else memcpy(text, GPTR(code), length);
    where = code; of_load = host_level_loads;
    return 2;
}

#ifdef PHASES
/* what the two ways of a trial take: DrawHUD alone */
static void took(uint64_t start, int kept)
{
    static struct { uint32_t us, times, kept; } way[2];
    const int w = hud_edges_as_before != 0;
    way[w].us += (uint32_t)(host_ticks_us() - start); ++way[w].times; way[w].kept += (uint32_t)kept;
    if (way[0].times + way[1].times < 160) return;
    for (int i = 0; i < 2; ++i) if (!way[i].times) way[i].times = 1;
    host_log("DRAWHUD new %u us, %u %% kept; as before %u us, %u %% kept\n", (unsigned)(way[0].us / way[0].times), (unsigned)(way[0].kept * 100 / way[0].times),
             (unsigned)(way[1].us / way[1].times), (unsigned)(way[1].kept * 100 / way[1].times));
    memset(way, 0, sizeof way);
}
#else
#define took(start, kept) ((void)0)
#endif

int hud_call(uint32_t hud, uint32_t frame, uint32_t function)
{
    static uint32_t draws, asks, known_loads;
    static uint32_t others[1024];           /* functions that are neither */
    if (hud_as_before) { same_twice = 0; return 0; }
    if (known_loads != host_level_loads) { known_loads = host_level_loads; draws = asks = 0; memset(others, 0, sizeof others); }
    if (function != draws && function != asks) {
        const uint32_t h = (function * 0x9E3779B1u) >> 22;
        if (draws && asks) return 0;
        if (others[h] == function) return 0;
        char name[64], of[64] = "";
        object_name(name, function);
        if (OWNER(function)) object_name(of, OWNER(function));
        if (!strcmp(name, "DrawHUD") && !strcmp(of, "P2HUD")) draws = function;
        else if (!strcmp(name, "ConsoleCommand") && !strcmp(of, "Actor")) asks = function;
        else { others[h] = function; return 0; }
    }
    if (function == asks) {
        char name[64], of[64] = "";
        const uint32_t caller = MEM32(frame + 4);
        if (!caller) return 0;
        object_name(name, caller);
        if (strcmp(name, "PostRender")) return 0;
        object_name(of, OWNER(caller));
        if (strcmp(of, "HUD")) return 0;
        g_ecx = hud;
        return pass_over(frame);
    }
    if (!ON_MAIN_PROCESSOR || !find_places()) return 0;
    uint32_t canvas = 0;
    const uint32_t code = CODE(frame);
    script_parameter(frame, &canvas);
    if (!canvas) { CODE(frame) = code; g_ecx = hud; return 0; }
    look(hud, canvas);
    const uint64_t time = host_ticks_us();
    const int again = same_twice && age < AGAIN && hud == of_hud && canvas == of_canvas && loads == host_level_loads && time - last < LONG_AGO && !memcmp(now, before, looks * 4);
    memcpy(before, now, sizeof before);
    last = time;
    if (again) {
        ++age;
#ifdef P2_SCENE_CHECK_BUILD
        CODE(frame) = code;
        compare(hud, canvas, frame);
        return 2;
#else
        script_parameters_end(frame);
        draw_again(hud, canvas);
        took(time, 1);
        return 1;
#endif
    }
    CODE(frame) = code;
#ifdef P2_SCENE_CHECK_BUILD
    static unsigned runs, twice, news;
    const int known = hud == of_hud && !memcmp(kept_looks, now, looks * 4);
    memcpy(kept_looks, now, sizeof now);
    twice += (unsigned)same_twice; news += !known;
    if (++runs % 100 == 0) host_log("CHECK hud: the script ran %u times, %u times after two that were the same, %u times with something new; %u pictures, %u really drawn, first other %d\n", runs, twice, news, (unsigned)drawn_count, (unsigned)really_drawn, first_other);
#endif
    run_script(hud, canvas, frame);
    took(time, 0);
    return 2;
}
