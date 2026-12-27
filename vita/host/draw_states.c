/* What the game's renderer (D3DDrv) does around each draw besides the draw itself, written by hand. It keeps two copies of
 * all of Direct3D's settings, one wanted and one sent. For every draw it wrote a material's settings into the first, one
 * call for each, compared the two and copied the whole 2.3 KB over. The answers here are the same with a fraction of the work, and
 * the settings go straight to d3d8.c. What is left out: the times and numbers for the game's "stat" pages.
 *
 * The linker leads the calls here (--wrap). With DRAW_STATES_CHECK the original does everything too, and the results are
 * compared. */
#include "shim.h"
#include "d3d8.h"

void __real_sub_98B84580(void);
void __real_sub_98B856A0(void);
void __real_sub_98B74B70(void);

#define IS_EDITOR 0x98B8E044u               /* D3DDrv's import: GIsEditor */
#define TOO_SMALL 0x98B93F28u               /* a number: an anisotropy or bias below it means the device's own */
#define IDENTITY 0x98B8E1D8u                /* D3DDrv's import: FMatrix::Identity */

/* the renderer's device object */
#define DEVICE_STAGES 0x41F0u
#define DEVICE_LIGHTS 0x41FCu
#define DEVICE_STREAMS 0x4218u
#define STATES 0x2F6A0u                     /* in it: the settings below */
/* the settings, by offset; what was sent lies SENT further */
#define RENDER 0x4u
#define STAGE 0x74u                         /* 15 numbers for each stage */
#define MATRICES 0x254u                     /* textures' 0-7, view, projection, world */
#define MATRICES_SET 0x514u
#define VERTEX_SHADER 0x518u
#define PIXEL_SHADER 0x51Cu
#define STREAM 0x520u
#define INDICES 0x5A0u
#define TEXTURE 0x5A8u
#define LIGHT 0x5C8u
#define LIGHT_ON 0x908u
#define SENT 0x924u
#define WHOLE 0x924u
/* one pass of a material, and one of its stages */
#define PASS_SIZE 0x45Cu
#define PASS_STAGES 0x34u
#define PASS_STAGE 0x84u

static inline uint32_t least(uint32_t a, uint32_t b) { return (int32_t)a < (int32_t)b ? a : b; }

/* ---- a pass of a material becomes the wanted settings */
static void want(uint32_t renderer, uint32_t pass, uint32_t depth_function)
{
    const uint32_t device = MEM32(renderer + 4);
    uint32_t *const wanted = GPTR(device + STATES), *const render = wanted + RENDER / 4;
    const uint32_t *const p = GPTR(pass);
    wanted[PIXEL_SHADER / 4] = 0;
    render[9] = p[1] != 0;
    render[7] = p[3] & 0xFF;
    render[8] = 5;
    render[2] = p[2] != 0;
    if (p[7] == 1) { wanted[STAGE / 4] = 3; render[0] = 3; }
    else if (p[7] == 0 || p[7] == 2) { render[0] = 2 + (p[7] != 0); wanted[STAGE / 4] = 4; }
    render[6] = p[4] ? 4 : 8;
    render[1] = p[5] != 0;
    render[5] = p[6] ? 1 : depth_function;
    render[3] = p[9];
    render[4] = p[10];
    render[23] = p[8];
    const int32_t used = (int32_t)p[PASS_STAGES / 4], all = (int32_t)MEM32(device + DEVICE_STAGES);
    uint32_t *from = GPTR(pass + 0x38), *to = wanted + STAGE / 4, *texture = wanted + TEXTURE / 4;
    int32_t i = 0;
    for (; i < used; ++i, from += PASS_STAGE / 4, to += 15) {
        uint32_t t = from[0];
        if (t) { const uint32_t other = MEM32(t + 0x30); t = other ? other : MEM32(t + 0x2C); }
        texture[i] = t;
        float bias;
        memcpy(&bias, &from[4], 4);
        if (MEMF(TOO_SMALL) > bias) from[4] = MEM32(device + 0x4150);
        to[7] = from[1]; to[8] = from[2]; to[10] = from[3]; to[14] = from[4];
        to[0] = from[5]; to[3] = from[6]; to[11] = from[7]; to[1] = from[8]; to[2] = from[9]; to[12] = from[10];
        to[4] = from[11]; to[5] = from[12]; to[13] = from[13]; to[6] = from[14];
        to[9] = from[16] ? from[15] : 0;
        if (from[16]) {
            memcpy(wanted + MATRICES / 4 + 16 * i, from + 17, 64);
            wanted[MATRICES_SET / 4] |= 1u << (i & 31);
        }
    }
    for (; i < all; ++i, from += PASS_STAGE / 4, to += 15) {
        from[5] = from[6] = 1; from[0] = 0;
        to[0] = to[3] = 1;
        texture[i] = 0;
    }
    MEM32(MEM32(renderer + 0x2AA0C) + 0x550) = pass;
}

/* ---- the wanted settings that are not in force yet go to Direct3D */
/* which of Direct3D's numbers each of the kept ones is */
static const uint8_t render_number[28] = {8, 14, 15, 19, 20, 22, 23, 24, 25, 27, 28, 34, 36, 37, 47, 52, 53, 54, 55, 56, 57, 58, 59, 60,
                                          137, 139, 141, 164};
static const uint8_t stage_number[15] = {1, 2, 3, 4, 5, 6, 11, 13, 14, 24, 25, 26, 27, 28, 19};
static const uint16_t matrix_number[11] = {16, 17, 18, 19, 20, 21, 22, 23, 2, 3, 256};

static inline void send_render(uint32_t *now, uint32_t *sent, uint32_t from, uint32_t to)
{
    for (uint32_t i = from; i < to; ++i)
        if (now[i] != sent[i]) { sent[i] = now[i]; d3d8_render_state(render_number[i], now[i]); }
}

static void send(uint32_t states)
{
    const uint32_t device = MEM32(states);
    uint32_t *const now = GPTR(states), *const sent = GPTR(states + SENT);
    if (MEM32(device + 0x4114) && !now[0x20 / 4]) now[0xC / 4] = 0;
    /* render states: 0-10, three that matter with fog only (10), one, eight for the stencil, five */
    uint32_t *const render = now + RENDER / 4, *const render_sent = sent + RENDER / 4;
    send_render(render, render_sent, 0, 11);
    if (render[10]) send_render(render, render_sent, 11, 14);
    else for (uint32_t i = 11; i < 14; ++i) render[i] = render_sent[i];
    send_render(render, render_sent, 14, 15);
    if (MEM32(device + 0x6C) || MEM32(MEM32(IS_EDITOR))) send_render(render, render_sent, 15, 23);
    else memcpy(render_sent + 15, render + 15, 32);
    send_render(render, render_sent, 23, 28);

    const uint32_t stages = MEM32(device + DEVICE_STAGES);
    for (uint32_t i = 0; (int32_t)i < (int32_t)stages; ++i) {
        const uint32_t *a = now + STAGE / 4 + 15 * i;
        uint32_t *b = sent + STAGE / 4 + 15 * i;
        for (uint32_t k = 0; k < 15; ++k) if (a[k] != b[k]) { b[k] = a[k]; d3d8_stage_state(i, stage_number[k], a[k]); }
    }
    for (uint32_t set = now[MATRICES_SET / 4] & 0x7FF; set; set &= set - 1) {
        const uint32_t i = (uint32_t)__builtin_ctz(set), at = MATRICES / 4 + 16 * i;
        if (memcmp(now + at, sent + at, 64)) { memcpy(sent + at, now + at, 64); d3d8_transform(matrix_number[i], (const float *)(const void *)(now + at)); }
    }
    for (uint32_t i = 0, n = least(stages, 8); (int32_t)i < (int32_t)n; ++i) {
        const uint32_t t = now[TEXTURE / 4 + i];
        if (t != sent[TEXTURE / 4 + i]) { sent[TEXTURE / 4 + i] = t; d3d8_texture(i, t); }
    }
    for (uint32_t i = 0, n = least(MEM32(device + DEVICE_LIGHTS), 8); (int32_t)i < (int32_t)n; ++i) {
        const uint32_t on = now[LIGHT_ON / 4 + i];
        if (on) d3d8_light(i, now + (LIGHT + 0x68 * i) / 4);
        if (on != sent[LIGHT_ON / 4 + i]) { sent[LIGHT_ON / 4 + i] = on; d3d8_light_on(i, on); }
    }
    if (now[VERTEX_SHADER / 4] != sent[VERTEX_SHADER / 4]) d3d8_vertex_shader(sent[VERTEX_SHADER / 4] = now[VERTEX_SHADER / 4]);
    for (uint32_t i = 0, n = least(MEM32(device + DEVICE_STREAMS), 16); (int32_t)i < (int32_t)n; ++i) {
        const uint32_t *a = now + STREAM / 4 + 2 * i;
        uint32_t *b = sent + STREAM / 4 + 2 * i;
        if (a[0] != b[0] || a[1] != b[1]) { b[0] = a[0]; b[1] = a[1]; d3d8_stream(i, a[0], a[1]); }
    }
    sent[PIXEL_SHADER / 4] = now[PIXEL_SHADER / 4];         /* d3d8.c has none */
    const uint32_t *a = now + INDICES / 4;
    uint32_t *b = sent + INDICES / 4;
    if (a[0] != b[0] || a[1] != b[1]) { b[0] = a[0]; b[1] = a[1]; d3d8_indices(a[0], a[1]); }
    now[MATRICES_SET / 4] = 0;
}

/* ---- the calls, and the comparison with the original */
#ifdef DRAW_STATES_CHECK
static void compared(int which, int same, uint32_t detail)
{
    static const char *const names[] = {"pass wanted", "pass itself", "sent by both", "sent more", "settings kept", "kind"};
    static uint32_t checked[6], wrong[6];
    wrong[which] += !same;
    if (!(++checked[which] & 0x3FFFu) || (!same && wrong[which] < 12))
        host_log("CHECK %s: %u checked, %u wrong, at %X\n", names[which], (unsigned)checked[which], (unsigned)wrong[which], (unsigned)detail);
}
static uint32_t difference(const void *a, const void *b, uint32_t size)
{
    for (uint32_t i = 0; i < size; i += 4) if (memcmp((const char *)a + i, (const char *)b + i, 4)) return i + 1;
    return 0;
}
#endif

void __wrap_sub_98B84580(void)
{
    const uint32_t renderer = g_ecx, pass = ARG(0), depth_function = ARG(1);
    if (MEM32(MEM32(renderer + 0x2AA0C) + 0x550) != pass) {
        if (MEM32(pass)) { __real_sub_98B84580(); return; }             /* one with a pixel shader: this card has none */
#ifdef DRAW_STATES_CHECK
        static uint32_t before[WHOLE / 4 + 1], mine[WHOLE / 4 + 1], pass_before[PASS_SIZE / 4], pass_mine[PASS_SIZE / 4];
        void *states = GPTR(MEM32(renderer + 4) + STATES);
        memcpy(before, states, WHOLE); memcpy(pass_before, GPTR(pass), PASS_SIZE);
        want(renderer, pass, depth_function);
        memcpy(mine, states, WHOLE); memcpy(pass_mine, GPTR(pass), PASS_SIZE);
        memcpy(states, before, WHOLE); memcpy(GPTR(pass), pass_before, PASS_SIZE);
        MEM32(MEM32(renderer + 0x2AA0C) + 0x550) = 0;
        __real_sub_98B84580();
        uint32_t at = difference(mine, states, WHOLE);
        compared(0, !at, at);
        at = difference(pass_mine, GPTR(pass), PASS_SIZE);
        compared(1, !at, at);
        return;
#else
        want(renderer, pass, depth_function);
#endif
    }
    g_esp += 12;
}

void __wrap_sub_98B856A0(void)
{
#ifdef DRAW_STATES_CHECK
    /* Each second time the original goes first. Whoever comes second must find nothing left to do. */
    static uint32_t turn, before[2 * WHOLE / 4 + 2], first[2 * WHOLE / 4 + 2];
    static d3d_state middle;
    const uint32_t states = g_ecx, esp = g_esp;
    const uint32_t stages = MEM32(MEM32(states) + DEVICE_STAGES);
    memcpy(before, GPTR(states), sizeof before);
    const int original_first = ++turn & 1;
    if (original_first) __real_sub_98B856A0(); else send(states);
    memcpy(first, GPTR(states), sizeof first);
    memcpy(&middle, &d3d8_state, sizeof middle);
    memcpy(GPTR(states), before, sizeof before);
    g_ecx = states; g_esp = esp;
    if (original_first) send(states); else __real_sub_98B856A0();
    uint32_t at = difference(&middle, &d3d8_state, offsetof(d3d_state, version));
    compared(original_first ? 3 : 2, !at, at);
    at = difference(first, GPTR(states), MATRICES - 0);
    if (!at) at = difference((char *)first + SENT + 4, GPTR(states + SENT + 4), STAGE - 4 + 60 * stages);
    if (!at) at = difference((char *)first + SENT + VERTEX_SHADER, GPTR(states + SENT + VERTEX_SHADER), LIGHT - VERTEX_SHADER);
    if (!at) at = difference((char *)first + SENT + LIGHT_ON, GPTR(states + SENT + LIGHT_ON), 0x20);
    compared(4, !at, at);
    g_esp = esp + 4;
#else
    send(g_ecx);
    g_esp += 4;
#endif
}

/* A stage's settings as they are before a material fills them in. */
void __wrap_sub_98B74B70(void)
{
    const uint32_t stage = g_ecx;
    uint32_t *s = GPTR(stage);
#ifdef DRAW_STATES_CHECK
    static uint32_t before[33], mine[33];
    memcpy(before, s, 132);
#endif
    s[0] = s[1] = s[2] = s[3] = 0;
    memcpy(s + 4, GPTR(MEM32(IDENTITY)), 64);
    MEM16(stage + 0x50) = 0;
    s[21] = 0;
    MEM8(stage + 0x58) = 0;
    s[23] = s[24] = 1;
    s[25] = s[26] = 0;
    MEM8(stage + 0x6C) = 0;
    memset(s + 28, 0, 20);
#ifdef DRAW_STATES_CHECK
    memcpy(mine, s, 132);
    memcpy(s, before, 132);
    __real_sub_98B74B70();
    uint32_t at = difference(mine, s, 132);
    compared(1, !at, at);
#else
    g_eax = stage;
    g_esp += 4;
#endif
}

/* ---- which kind of material it is
 * For each draw the renderer asks six functions one after the other whether the material is one of theirs: a shader, a
 * combiner ... or such a one behind modifiers. Each asks the material for its stand-in and walks up its class's parents
 * twice. The kinds that a class counts as are kept here; the stand-in is asked for once. What is behind a modifier the
 * original finds, which also collects what the modifiers say. */
#define OBJECT_IS_A 0x98B8E1BCu             /* D3DDrv's import: UObject::IsA(class) */
#define STAND_IN 0x88u                      /* among a material's methods */
#define MODIFIER 0
static const uint32_t kind_class[7] = {0x98B8E314u, 0x98B8E318u, 0x98B8E2FCu, 0x98B8E31Cu, 0x98B8E328u, 0x98B8E2B0u, 0x98B8E2ACu};          /* imports: StaticClass() of each */

static uint32_t kinds_of(uint32_t material)
{
    static struct { uint32_t class, name, kinds; } known[64];
    const uint32_t class = MEM32(material + 0x24), at = (class >> 4 ^ class >> 10) & 63, name = MEM32(class + 0x20);
    if (known[at].class == class && known[at].name == name) return known[at].kinds;
    uint32_t kinds = 0;
    for (uint32_t i = 0; i < 7; ++i) {
        const uint32_t wanted = guest_call(MEM32(kind_class[i]), 0, NULL, 0);
        g_ecx = material;
        if (guest_call(MEM32(OBJECT_IS_A), 1, &wanted, 1)) kinds |= 1u << i;
    }
    known[at].class = class; known[at].name = name; known[at].kinds = kinds;
    return kinds;
}

static void find_kind(uint32_t which, void (*original)(void))
{
    static uint32_t asked, stand_in, with_stand_in;
    uint32_t material = ARG(1);
    const uint32_t instead = ARG(3);
    if (material && instead) {
        if (which == 1 || asked != material || !with_stand_in) {        /* the first of the six asks */
            const uint32_t m = material;
            g_ecx = m;
            stand_in = guest_call(MEM32(MEM32(m) + STAND_IN), 0, NULL, 1);
            asked = m;
        }
        material = stand_in;
    }
    with_stand_in = instead;
    const uint32_t kinds = material ? kinds_of(material) : 0;
    if (kinds & (1u << which | 1u << MODIFIER)) {
        if (!(kinds >> which & 1)) { original(); return; }
    } else material = 0;
#ifdef DRAW_STATES_CHECK
    original();
    compared(5, g_eax == material, which);
#else
    g_eax = material;
    g_esp += 4;
#endif
}
#define FINDER(address, which) \
    void __real_sub_##address(void); \
    void __wrap_sub_##address(void); \
    void __wrap_sub_##address(void) { find_kind(which, __real_sub_##address); }
FINDER(98B741D0, 1)
FINDER(98B73CB0, 2)
FINDER(98B73F40, 3)
FINDER(98B73A20, 4)
FINDER(98B81220, 5)
FINDER(98B80F90, 6)
