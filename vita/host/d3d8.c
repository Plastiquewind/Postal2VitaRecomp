/* Direct3D 8 for the game's own renderer, D3DDrv. It keeps resources and state and hands each draw to the renderer behind
 * d3d8.h. It reports a card without vertex and pixel shaders: D3DDrv then uses its path for such cards (GeForce 2 class) and
 * never needs a shader compiler.
 *
 * COM methods are stdcall with the object as first argument; counts include it. A method in a table without a function
 * here stops the game with its name. */
#include "shim.h"
#include "d3d8.h"
#include "corners.h"
#include "blocks.h"
#include "sound_later.h"
#include "world_test.h"

#define METHOD_(name, count) WINAPI_AS(name, #name, count)
#define ANSWER_(name, count, value) METHOD_(name, count) { return (uint32_t)(value); }
#define INVALID 0x8876086Cu                 /* D3DERR_INVALIDCALL */
#define NOTAVAILABLE 0x8876086Au
#define NOINTERFACE 0x80004002u
#define THIS(type) ARGP(type, 0)

d3d_state d3d8_state;
#define state d3d8_state
static struct { d3d_object o; } direct3d, device;
static d3d_surface *back_buffer, *auto_depth;
static uint32_t present_parameters[13];
uint32_t d3d_texture_bytes, d3d_target_bytes, d3d_buffer_bytes, d3d_most_bytes;
static uint32_t shader_handle;              /* an FVF, or a declaration's address with bit 0 set */

static uint32_t methods_table(uint32_t *table, const char *const *methods, uint32_t count)
{
    for (uint32_t i = 0; i < count && !table[i]; ++i) {
        int implemented;
        table[i] = host_import_address("Direct3D8", methods[i], &implemented);
    }
    return ADDRESS(table);
}
#define TABLE(methods) ({ static uint32_t table_[sizeof methods / sizeof *methods]; \
                          methods_table(table_, methods, sizeof methods / sizeof *methods); })

/* ---- resources */
static int blocks(uint32_t format) { return format == F_DXT1 || format == F_DXT3 || format == F_DXT5; }
static uint32_t pixel_bytes(uint32_t format)
{
    switch (format) {
    case F_A8R8G8B8: case F_X8R8G8B8: case F_D24S8: case F_D24X8: return 4;
    case F_R5G6B5: case F_X1R5G5B5: case F_A1R5G5B5: case F_A4R4G4B4: case F_A8L8: case F_D16: return 2;
    case F_A8: case F_L8: return 1;
    }
    return 0;
}
uint32_t d3d_row(uint32_t format, uint32_t width)
{
    if (blocks(format)) return (width + 3) / 4 * (format == F_DXT1 ? 8 : 16);
    return (width * pixel_bytes(format) + 3) & ~3u;
}
uint32_t d3d_rows(uint32_t format, uint32_t height) { return blocks(format) ? (height + 3) / 4 : height; }

static void destroy(d3d_object *o);
static void account(uint32_t *kind, uint32_t bytes)
{
    *kind += bytes;
    uint32_t now = d3d_texture_bytes + d3d_target_bytes + d3d_buffer_bytes;
    if (now > d3d_most_bytes) d3d_most_bytes = now;
}
static uint32_t *kind_of(const d3d_texture *t) { return t->o.usage & 3 ? &d3d_target_bytes : &d3d_texture_bytes; }
static void drop(d3d_object *o) { if (!o->references && !o->bound) destroy(o); }
static void bind(void *slot_address, void *object)
{
    d3d_object **slot = slot_address, *old = *slot, *new = object;
    if (old == new) return;
    if (new) ++new->bound;
    *slot = new;
    if (old) { --old->bound; drop(old); }
}

METHOD_(d3d_QueryInterface, 3) { if (ARG(2)) MEM32(ARG(2)) = 0; return NOINTERFACE; }
METHOD_(d3d_AddRef, 1) { return ++THIS(d3d_object)->references; }
METHOD_(d3d_Release, 1)
{
    d3d_object *o = THIS(d3d_object);
    uint32_t left = --o->references;
    if (!left) drop(o);
    return left;
}
METHOD_(d3d_GetDevice, 2) { ++device.o.references; MEM32(ARG(1)) = ADDRESS(&device); return 0; }
ANSWER_(d3d_SetPriority, 2, 0)
ANSWER_(d3d_GetPriority, 1, 0)
ANSWER_(d3d_PreLoad, 1, 0)
METHOD_(d3d_GetType, 1) { return THIS(d3d_object)->kind; }
ANSWER_(d3d_SetLOD, 2, 0)
ANSWER_(d3d_GetLOD, 1, 0)

#define RESOURCE "d3d_QueryInterface", "d3d_AddRef", "d3d_Release", "d3d_GetDevice", "d3d_SetPrivateData", "d3d_GetPrivateData", \
                 "d3d_FreePrivateData", "d3d_SetPriority", "d3d_GetPriority", "d3d_PreLoad", "d3d_GetType"
static const char *const texture_methods[] = {
    RESOURCE, "d3d_SetLOD", "d3d_GetLOD", "tex_GetLevelCount", "tex_GetLevelDesc", "tex_GetSurfaceLevel", "tex_LockRect",
    "tex_UnlockRect", "tex_AddDirtyRect"};
static const char *const cube_methods[] = {
    RESOURCE, "d3d_SetLOD", "d3d_GetLOD", "tex_GetLevelCount", "tex_GetLevelDesc", "cube_GetCubeMapSurface", "cube_LockRect",
    "cube_UnlockRect", "cube_AddDirtyRect"};
static const char *const buffer_methods[] = {RESOURCE, "buf_Lock", "buf_Unlock", "buf_GetDesc"};
static const char *const surface_methods[] = {
    "d3d_QueryInterface", "d3d_AddRef", "d3d_Release", "d3d_GetDevice", "d3d_SetPrivateData", "d3d_GetPrivateData",
    "d3d_FreePrivateData", "surf_GetContainer", "surf_GetDesc", "surf_LockRect", "surf_UnlockRect"};

static d3d_texture *new_texture(uint32_t width, uint32_t height, uint32_t levels, uint32_t usage, uint32_t format,
                                uint32_t pool, uint32_t faces)
{
    if (!blocks(format) && !pixel_bytes(format)) { host_log("Direct3D: texture format %u unknown\n", (unsigned)format); return NULL; }
    uint32_t most = 1;
    while ((width >> most || height >> most) && most < 13) ++most;
    if (!levels || levels > most) levels = most;
    d3d_texture *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->o = (d3d_object){faces == 6 ? TABLE(cube_methods) : TABLE(texture_methods), 1, 0, faces == 6 ? 5 : 3, format, usage, pool};
    t->width = width; t->height = height; t->levels = levels; t->faces = faces;
    for (uint32_t i = 0; i < levels; ++i) {
        t->offset[i] = t->size;
        t->size += d3d_row(format, d3d_level(width, i)) * d3d_rows(format, d3d_level(height, i));
    }
    if (!gpu_texture_new(t)) { free(t); return NULL; }
    account(kind_of(t), faces * t->size);
    static uint32_t seen[16];
    for (uint32_t i = 0; i < 16 && seen[i] != format; ++i)
        if (!seen[i]) { seen[i] = format; host_log("Direct3D: first texture of format %X\n", (unsigned)format); break; }
    return t;
}
static d3d_surface *new_surface(d3d_texture *t, uint32_t face, uint32_t level, uint32_t owns)
{
    d3d_surface *s = calloc(1, sizeof *s);
    s->o = (d3d_object){TABLE(surface_methods), 1, 0, 1, t->o.format, t->o.usage, t->o.pool};
    s->texture = t; s->face = face; s->level = level; s->owns = owns;
    if (!owns) ++t->o.bound;
    return s;
}
static d3d_surface *new_plain_surface(uint32_t width, uint32_t height, uint32_t format, uint32_t usage, uint32_t pool)
{
    d3d_texture *t = new_texture(width, height, 1, usage, format, pool, 1);
    return t ? new_surface(t, 0, 0, 1) : NULL;
}
static void destroy(d3d_object *o)
{
    if (o == &direct3d.o || o == &device.o) return;
    if (o->kind == 1) {
        d3d_surface *s = (d3d_surface *)o;
        if (s->owns) { *kind_of(s->texture) -= s->texture->size; gpu_texture_free(s->texture); free(s->texture); }
        else { --s->texture->o.bound; drop(&s->texture->o); }
    } else if (o->kind >= 6) {
        d3d_buffer_bytes -= ((d3d_buffer *)o)->length;
        gpu_buffer_free((d3d_buffer *)o);
    } else {
        d3d_texture *t = (d3d_texture *)o;
        *kind_of(t) -= t->faces * t->size;
        gpu_texture_free(t);
    }
    free(o);
}

static uint32_t describe(uint32_t *d, const d3d_texture *t, uint32_t level)
{
    uint32_t width = d3d_level(t->width, level), height = d3d_level(t->height, level);
    const uint32_t value[8] = {t->o.format, 1, t->o.usage & ~D3D_SCREEN, t->o.pool, d3d_row(t->o.format, width) * d3d_rows(t->o.format, height),
                               0, width, height};
    memcpy(d, value, sizeof value);
    return 0;
}
static uint32_t lock(d3d_texture *t, uint32_t face, uint32_t level, uint32_t *locked, const int32_t *rect, uint32_t flags)
{
    if (level >= t->levels) return INVALID;
    uint32_t pitch = d3d_row(t->o.format, d3d_level(t->width, level));
    uint8_t *p = gpu_texture_lock(t, face, level, flags);
    if (rect) {
        if (blocks(t->o.format)) p += (uint32_t)rect[1] / 4 * pitch + (uint32_t)rect[0] / 4 * (t->o.format == F_DXT1 ? 8 : 16);
        else p += (uint32_t)rect[1] * pitch + (uint32_t)rect[0] * pixel_bytes(t->o.format);
    }
    locked[0] = pitch;
    locked[1] = ADDRESS(p);
    ++t->version;
    return 0;
}
METHOD_(tex_GetLevelCount, 1) { return THIS(d3d_texture)->levels; }
METHOD_(tex_GetLevelDesc, 3) { return describe(ARGP(uint32_t, 2), THIS(d3d_texture), ARG(1)); }
METHOD_(tex_GetSurfaceLevel, 3) { MEM32(ARG(2)) = ADDRESS(new_surface(THIS(d3d_texture), 0, ARG(1), 0)); return 0; }
static uint32_t unlock(d3d_texture *t, uint32_t face, uint32_t level) { if (level < t->levels) gpu_texture_unlock(t, face, level); return 0; }
METHOD_(tex_LockRect, 5) { return lock(THIS(d3d_texture), 0, ARG(1), ARGP(uint32_t, 2), ARGP(int32_t, 3), ARG(4)); }
METHOD_(tex_UnlockRect, 2) { return unlock(THIS(d3d_texture), 0, ARG(1)); }
ANSWER_(tex_AddDirtyRect, 2, 0)
METHOD_(cube_GetCubeMapSurface, 4) { MEM32(ARG(3)) = ADDRESS(new_surface(THIS(d3d_texture), ARG(1), ARG(2), 0)); return 0; }
METHOD_(cube_LockRect, 6) { return lock(THIS(d3d_texture), ARG(1), ARG(2), ARGP(uint32_t, 3), ARGP(int32_t, 4), ARG(5)); }
METHOD_(cube_UnlockRect, 3) { return unlock(THIS(d3d_texture), ARG(1), ARG(2)); }
ANSWER_(cube_AddDirtyRect, 3, 0)
METHOD_(surf_GetDesc, 2) { d3d_surface *s = THIS(d3d_surface); return describe(ARGP(uint32_t, 1), s->texture, s->level); }
METHOD_(surf_LockRect, 4)
{
    d3d_surface *s = THIS(d3d_surface);
    return lock(s->texture, s->face, s->level, ARGP(uint32_t, 1), ARGP(int32_t, 2), ARG(3));
}
METHOD_(surf_UnlockRect, 1) { d3d_surface *s = THIS(d3d_surface); return unlock(s->texture, s->face, s->level); }

METHOD_(buf_Lock, 5) { d3d_buffer *b = THIS(d3d_buffer); ++b->version; MEM32(ARG(3)) = ADDRESS(b->data + ARG(1)); return 0; }
ANSWER_(buf_Unlock, 1, 0)
METHOD_(buf_GetDesc, 2)
{
    const d3d_buffer *b = THIS(d3d_buffer);
    const uint32_t value[6] = {b->o.format, b->o.kind, b->o.usage, b->o.pool, b->length, b->stride_fvf};
    memcpy(ARGP(void, 1), value, b->o.kind == 6 ? 24 : 20);
    return 0;
}
static uint32_t new_buffer(uint32_t *out, uint32_t kind, uint32_t length, uint32_t usage, uint32_t format, uint32_t fvf, uint32_t pool)
{
    d3d_buffer *b = calloc(1, sizeof *b);
    b->o = (d3d_object){TABLE(buffer_methods), 1, 0, kind, format, usage, pool};
    b->length = length; b->stride_fvf = fvf;
    static uint32_t seen;
    uint32_t sort = 1u << ((usage & 0x200 ? 1 : 0) | (kind == 7 ? 2 : 0) | (pool & 3) << 2);
    if (!(seen & sort)) { seen |= sort; host_log("Direct3D: first buffer of kind %u, usage %X, pool %u: %u bytes\n", (unsigned)kind, (unsigned)usage, (unsigned)pool, (unsigned)length); }
    if (!gpu_buffer_new(b)) { free(b); return INVALID; }
    account(&d3d_buffer_bytes, length);
    *out = ADDRESS(b);
    return 0;
}

/* ---- the card */
static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static uint32_t capabilities(uint32_t *c)
{
    static const uint32_t value[53] = {
        1, 0, 0, 0x200A0000, 0, 0x80000001, 1,                /* hardware; dynamic textures, windowed, gamma */
        0x0019A6F0,                                           /* transform and lighting in hardware */
        0xEF2, 0x00336191, 0xFF, 0x1FFF, 0x1FFF, 0xFF, 0x84208,
        0x00014C87,                                           /* perspective, powers of two, alpha, projected, cube, mipmaps */
        0x03030700, 0x03030700, 0, 0x3F, 0, 0,
        2048, 2048, 0, 8192, 2048, 1, 0, 0, 0, 0, 0, 0,
        0xFF, 0x80008,
        0x03FFFFFFu & ~0x00610000u,                           /* all blend operations but bump maps and PREMODULATE */
        D3D_STAGES, D3D_STAGES, 0x3B, 8, 0, 0, 0, 0, 0xFFFFF, 0xFFFFF, D3D_STREAMS, 255,
        0xFFFE0000, 0, 0xFFFF0000, 0};
    memcpy(c, value, sizeof value);
    c[28] = fbits(1e10f);                                     /* largest w */
    c[29] = c[30] = fbits(-1e8f); c[31] = c[32] = fbits(1e8f);
    c[44] = fbits(64);
    return 0;
}
static uint32_t mode(uint32_t *m)
{
    m[0] = SCREEN_WIDTH; m[1] = SCREEN_HEIGHT; m[2] = 60; m[3] = F_X8R8G8B8;
    return 0;
}
ANSWER_(d3_GetAdapterCount, 1, 1)
METHOD_(d3_GetAdapterIdentifier, 4)
{
    char *id = ARGP(char, 3);
    memset(id, 0, 1068);
    strcpy(id, "vita.dll");
    strcpy(id + 512, "PlayStation Vita");
    return 0;
}
ANSWER_(d3_GetAdapterModeCount, 2, 1)
METHOD_(d3_EnumAdapterModes, 4) { return ARG(2) ? INVALID : mode(ARGP(uint32_t, 3)); }
METHOD_(d3_GetAdapterDisplayMode, 3) { return mode(ARGP(uint32_t, 2)); }
METHOD_(d3_CheckDeviceType, 6) { return ARG(2) == 1 ? 0 : NOTAVAILABLE; }
METHOD_(d3_CheckDeviceFormat, 7)
{
    uint32_t usage = ARG(4), format = ARG(6);
    int depth = format == F_D16 || format == F_D24S8 || format == F_D24X8;
    if (usage & 2) return depth ? 0 : NOTAVAILABLE;
    if (usage & 1) return format == F_X8R8G8B8 || format == F_A8R8G8B8 || format == F_R5G6B5 ? 0 : NOTAVAILABLE;
    return !depth && (blocks(format) || pixel_bytes(format)) ? 0 : NOTAVAILABLE;
}
METHOD_(d3_CheckDeviceMultiSampleType, 6) { return ARG(5) ? NOTAVAILABLE : 0; }
ANSWER_(d3_CheckDepthStencilMatch, 6, 0)
METHOD_(d3_GetDeviceCaps, 4) { return capabilities(ARGP(uint32_t, 3)); }
ANSWER_(d3_GetAdapterMonitor, 2, 1)

/* ---- the device's life */
static void identity(float *m) { memset(m, 0, 64); m[0] = m[5] = m[10] = m[15] = 1; }
static void all_changed(void) { ++state.version.shaders; ++state.version.vertex; ++state.version.fragment; ++state.version.layout; }
static void default_state(void)
{
    static const uint32_t render[][2] = {
        {RS_ZENABLE, 1}, {RS_FILLMODE, 3}, {RS_SHADEMODE, 2}, {RS_ZWRITE, 1}, {RS_SRCBLEND, 2}, {RS_DESTBLEND, 1}, {RS_CULL, 3},
        {RS_ZFUNC, 4}, {RS_ALPHAFUNC, 8}, {RS_FOGEND, 0x3F800000}, {RS_FOGDENSITY, 0x3F800000}, {RS_STENCILFAIL, 1},
        {RS_STENCILZFAIL, 1}, {RS_STENCILPASS, 1}, {RS_STENCILFUNC, 8}, {RS_STENCILMASK, ~0u}, {RS_STENCILWRITE, ~0u},
        {RS_FACTOR, ~0u}, {136, 1}, {RS_LIGHTING, 1}, {RS_COLORVERTEX, 1}, {RS_LOCALVIEWER, 1}, {RS_DIFFUSESOURCE, 1},
        {RS_SPECULARSOURCE, 2}, {RS_COLORWRITE, 15}, {RS_BLENDOP, 1}};
    memset(state.render, 0, sizeof state.render);
    for (uint32_t i = 0; i < sizeof render / sizeof *render; ++i) state.render[render[i][0]] = render[i][1];
    memset(state.stage, 0, sizeof state.stage);
    for (uint32_t i = 0; i < D3D_STAGES; ++i) {
        uint32_t *t = state.stage[i];
        t[TS_COLOROP] = i ? 1 : 4; t[TS_ALPHAOP] = i ? 1 : 2;
        t[TS_COLORARG1] = t[TS_ALPHAARG1] = 2; t[TS_COLORARG2] = t[TS_ALPHAARG2] = t[TS_COLORARG0] = t[TS_ALPHAARG0] = t[TS_RESULT] = 1;
        t[TS_TEXCOORD] = i; t[TS_ADDRESSU] = t[TS_ADDRESSV] = t[TS_ADDRESSW] = t[TS_MAGFILTER] = t[TS_MINFILTER] = t[TS_ANISOTROPY] = 1;
        identity(state.texture_matrix[i]);
        bind(&state.texture[i], NULL);
    }
    identity(state.view); identity(state.projection); identity(state.world);
    memset(state.light_on, 0, sizeof state.light_on);
    all_changed();
}
static void full_viewport(void)
{
    ++state.version.vertex;
    const d3d_texture *t = state.target->texture;
    state.viewport.x = state.viewport.y = 0;
    state.viewport.width = d3d_level(t->width, state.target->level);
    state.viewport.height = d3d_level(t->height, state.target->level);
    state.viewport.near = 0; state.viewport.far = 1;
}
static uint32_t reset(uint32_t *p)
{
    if (!p[0]) p[0] = SCREEN_WIDTH;
    if (!p[1]) p[1] = SCREEN_HEIGHT;
    if (!p[2]) p[2] = F_X8R8G8B8;
    if (!p[3]) p[3] = 1;
    memcpy(present_parameters, p, sizeof present_parameters);
    host_log("Direct3D: %u x %u, format %u, depth %u\n", (unsigned)p[0], (unsigned)p[1], (unsigned)p[2], (unsigned)(p[8] ? p[9] : 0));
    bind(&state.target, NULL); bind(&state.depth, NULL);
    if (back_buffer) { back_buffer->o.references = 0; drop(&back_buffer->o); }
    if (auto_depth) { auto_depth->o.references = 0; drop(&auto_depth->o); }
    back_buffer = new_plain_surface(p[0], p[1], p[2], 1 | D3D_SCREEN, 0);
    auto_depth = p[8] ? new_plain_surface(p[0], p[1], p[9], 2, 0) : NULL;
    if (!back_buffer) return INVALID;
    default_state();
    bind(&state.target, back_buffer); bind(&state.depth, auto_depth);
    full_viewport();
    return 0;
}

ANSWER_(dev_TestCooperativeLevel, 1, 0)
ANSWER_(dev_GetAvailableTextureMem, 1, 96u << 20)
ANSWER_(dev_ResourceManagerDiscardBytes, 2, 0)
METHOD_(dev_GetDirect3D, 2) { ++direct3d.o.references; MEM32(ARG(1)) = ADDRESS(&direct3d); return 0; }
METHOD_(dev_GetDeviceCaps, 2) { return capabilities(ARGP(uint32_t, 1)); }
METHOD_(dev_GetDisplayMode, 2) { return mode(ARGP(uint32_t, 1)); }
ANSWER_(dev_SetCursorProperties, 4, 0)
ANSWER_(dev_SetCursorPosition, 4, 0)
ANSWER_(dev_ShowCursor, 2, 0)
METHOD_(dev_Reset, 2) { return reset(ARGP(uint32_t, 1)); }
uint32_t d3d8_frames;                       /* so far; also for fast_settings.c */
/* What belongs to the game's thread */
void d3d8_show_game(void);
void d3d8_show_game(void)
{
    corners_look();
    blocks_picture();
    sound_heads_picture();
}
/* After a level has loaded, the renderer puts everything on the card during the first picture (SetPrecacheMode), and that picture itself is drawn with a checkerboard
 * for textures and black boxes round the icons. A PC shows it for a moment; here the game's first autosave, or the wait for the second picture, kept it on the
 * screen for seconds. It is not shown (gxm.c): the picture of loading stays until the next. */
int d3d8_unfinished;
#ifndef WORLD_TEST                          /* world_test.c has the function then */
void __real_sub_98B84B40(void);
void __wrap_sub_98B84B40(void);
void __wrap_sub_98B84B40(void) { d3d8_unfinished = 1; __real_sub_98B84B40(); }
#endif
/* The picture itself, by the thread that draws. When that is the renderer's, the game's thread did its part when it wrote Present down (second_core.c). */
void d3d8_show(void);
void d3d8_show(void)
{
    if (ON_MAIN_PROCESSOR) d3d8_show_game();
    if (++d3d8_frames <= 6) files_line("frame");
    corners_draw();
    world_test_present();
    gpu_present(back_buffer);
    d3d8_unfinished = 0;
    if (d3d8_frames == 5) blocks_started();
}
METHOD_(dev_Present, 5)
{
#if defined WORLD_TEST && defined __vita__
    if (world_test_inside()) return 0;      /* not finished */
#endif
    d3d8_show();
    return 0;
}
METHOD_(dev_GetBackBuffer, 4) { ++back_buffer->o.references; MEM32(ARG(3)) = ADDRESS(back_buffer); return 0; }
METHOD_(dev_GetRasterStatus, 2) { memset(ARGP(void, 1), 0, 8); return 0; }
ANSWER_(dev_SetGammaRamp, 3, 0)
METHOD_(dev_GetGammaRamp, 2)
{
    uint16_t *ramp = ARGP(uint16_t, 1);
    for (int i = 0; i < 768; ++i) ramp[i] = (uint16_t)((i & 255) * 257);
    return 0;
}

METHOD_(dev_CreateTexture, 8)
{
    d3d_texture *t = new_texture(ARG(1), ARG(2), ARG(3), ARG(4), ARG(5), ARG(6), 1);
    MEM32(ARG(7)) = ADDRESS(t);
    return t ? 0 : INVALID;
}
METHOD_(dev_CreateCubeTexture, 7)
{
    d3d_texture *t = new_texture(ARG(1), ARG(1), ARG(2), ARG(3), ARG(4), ARG(5), 6);
    MEM32(ARG(6)) = ADDRESS(t);
    return t ? 0 : INVALID;
}
METHOD_(dev_CreateVertexBuffer, 6) { return new_buffer(ARGP(uint32_t, 5), 6, ARG(1), ARG(2), 100, ARG(3), ARG(4)); }
METHOD_(dev_CreateIndexBuffer, 6) { return new_buffer(ARGP(uint32_t, 5), 7, ARG(1), ARG(2), ARG(3), 0, ARG(4)); }
static uint32_t give_surface(uint32_t out, d3d_surface *s) { MEM32(out) = ADDRESS(s); return s ? 0 : INVALID; }
METHOD_(dev_CreateRenderTarget, 7) { return give_surface(ARG(6), new_plain_surface(ARG(1), ARG(2), ARG(3), 1, 0)); }
METHOD_(dev_CreateDepthStencilSurface, 6) { return give_surface(ARG(5), new_plain_surface(ARG(1), ARG(2), ARG(3), 2, 0)); }
METHOD_(dev_CreateImageSurface, 5) { return give_surface(ARG(4), new_plain_surface(ARG(1), ARG(2), ARG(3), 0, 2)); }

METHOD_(dev_CopyRects, 6)
{
    d3d_surface *from = ARGP(d3d_surface, 1), *to = ARGP(d3d_surface, 4);
    const int32_t *rects = ARGP(int32_t, 2), *points = ARGP(int32_t, 5);
    uint32_t count = rects ? ARG(3) : 1, format = from->o.format;
    if (format != to->o.format) return INVALID;
    const int32_t all[4] = {0, 0, (int32_t)d3d_level(from->texture->width, from->level), (int32_t)d3d_level(from->texture->height, from->level)};
    for (uint32_t i = 0; i < count; ++i) {
        const int32_t *r = rects ? rects + 4 * i : all;
        const int32_t at[2] = {points ? points[2 * i] : r[0], points ? points[2 * i + 1] : r[1]};
        uint32_t source[2], target[2];
        if (lock(from->texture, from->face, from->level, source, r, 0x10) || lock(to->texture, to->face, to->level, target, at, 0)) return INVALID;
        uint32_t bytes = blocks(format) ? d3d_row(format, (uint32_t)(r[2] - r[0])) : (uint32_t)(r[2] - r[0]) * pixel_bytes(format);
        for (uint32_t y = 0; y < d3d_rows(format, (uint32_t)(r[3] - r[1])); ++y)
            memcpy(GPTR(target[1] + y * target[0]), GPTR(source[1] + y * source[0]), bytes);
        unlock(from->texture, from->face, from->level);
        unlock(to->texture, to->face, to->level);
    }
    return 0;
}
METHOD_(dev_SetRenderTarget, 3)
{
    if (ARG(1)) { bind(&state.target, ARGP(void, 1)); full_viewport(); }
    bind(&state.depth, ARGP(void, 2));
    return 0;
}
static uint32_t give(uint32_t out, void *object)
{
    if (object) ++((d3d_object *)object)->references;
    MEM32(out) = ADDRESS(object);
    return 0;
}
METHOD_(dev_GetRenderTarget, 2) { return give(ARG(1), state.target); }
METHOD_(dev_GetDepthStencilSurface, 2) { give(ARG(1), state.depth); return state.depth ? 0 : 0x88760866u; }
ANSWER_(dev_BeginScene, 1, 0)
ANSWER_(dev_EndScene, 1, 0)
METHOD_(dev_Clear, 7)
{
    float z;
    uint32_t bits = ARG(5);
    memcpy(&z, &bits, 4);
#if defined WORLD_TEST && defined __vita__
    /* The game empties depth and stencil when it begins a picture. Ours has its world in it by then, and smoke and marks have to stay behind its walls. The
     * weapon is drawn after them, and empties the depth without the stencil. */
    if (world_test_inside() && state.target == back_buffer && (ARG(3) & 7) == 6) return 0;
#endif
    if (!world_test_muted(&state)) gpu_clear(&state, ARG(1), ARGP(int32_t, 2), ARG(3), ARG(4), z, ARG(6));
    return 0;
}

/* ---- state */
static float *matrix(uint32_t which)
{
    if (which == 2) return state.view;
    if (which == 3) return state.projection;
    if (which >= 16 && which < 16 + D3D_STAGES) return state.texture_matrix[which - 16];
    return which == 256 ? state.world : NULL;
}
void d3d8_transform(uint32_t which, const float *from) { memcpy(matrix(which), from, 64); ++state.version.vertex; }
METHOD_(dev_SetTransform, 3)
{
    if (!matrix(ARG(1))) { host_log("Direct3D: transform %u\n", (unsigned)ARG(1)); return INVALID; }
    d3d8_transform(ARG(1), ARGP(float, 2));
    return 0;
}
METHOD_(dev_GetTransform, 3) { float *m = matrix(ARG(1)); if (!m) return INVALID; memcpy(ARGP(void, 2), m, 64); return 0; }
METHOD_(dev_SetViewport, 2) { memcpy(&state.viewport, ARGP(void, 1), 24); ++state.version.vertex; return 0; }
METHOD_(dev_GetViewport, 2) { memcpy(ARGP(void, 1), &state.viewport, 24); return 0; }
METHOD_(dev_SetMaterial, 2) { memcpy(&state.material, ARGP(void, 1), sizeof state.material); ++state.version.vertex; return 0; }
METHOD_(dev_GetMaterial, 2) { memcpy(ARGP(void, 1), &state.material, sizeof state.material); return 0; }
void d3d8_light(uint32_t which, const void *light)
{
    if (!memcmp(&state.light[which], light, sizeof(d3d_light))) return;
    memcpy(&state.light[which], light, sizeof(d3d_light));
    ++state.version.shaders; ++state.version.vertex;
}
METHOD_(dev_SetLight, 3) { if (ARG(1) >= D3D_LIGHTS) return INVALID; d3d8_light(ARG(1), ARGP(void, 2)); return 0; }
void d3d8_light_on(uint32_t which, uint32_t on) { state.light_on[which] = on != 0; ++state.version.shaders; ++state.version.vertex; }
METHOD_(dev_LightEnable, 3) { if (ARG(1) >= D3D_LIGHTS) return INVALID; d3d8_light_on(ARG(1), ARG(2)); return 0; }
ANSWER_(dev_SetClipPlane, 3, 0)
/* What depends on each render state: 1 the shaders, 2 the vertices' uniforms, 4 the pixels'. The others are looked at in each draw. */
static const uint8_t render_changes[256] = {
    [RS_ALPHATEST] = 1, [RS_ALPHAFUNC] = 1, [RS_FOG] = 1, [RS_SPECULAR] = 1, [RS_FOGTABLE] = 1, [RS_RANGEFOG] = 1, [RS_LIGHTING] = 1,
    [RS_FOGVERTEX] = 1, [RS_COLORVERTEX] = 1, [RS_LOCALVIEWER] = 1, [RS_NORMALIZE] = 1, [RS_DIFFUSESOURCE] = 1, [RS_SPECULARSOURCE] = 1,
    [RS_AMBIENTSOURCE] = 1, [RS_EMISSIVESOURCE] = 1, [RS_FOGSTART] = 2, [RS_FOGEND] = 2, [RS_FOGDENSITY] = 2, [RS_AMBIENT] = 2,
    [RS_FACTOR] = 4, [RS_FOGCOLOR] = 4, [RS_ALPHAREF] = 4};
void d3d8_render_state(uint32_t which, uint32_t value)
{
    which &= 255;
    if (state.render[which] == value) return;
    state.render[which] = value;
    const uint32_t changes = render_changes[which];
    state.version.shaders += changes & 1; state.version.vertex += changes >> 1 & 1; state.version.fragment += changes >> 2;
}
METHOD_(dev_SetRenderState, 3) { d3d8_render_state(ARG(1), ARG(2)); return 0; }
METHOD_(dev_GetRenderState, 3) { MEM32(ARG(2)) = state.render[ARG(1) & 255]; return 0; }
void d3d8_texture(uint32_t stage, uint32_t texture)
{
    const d3d_texture *old = state.texture[stage], *new = GPTR(texture);
    if (!texture) new = NULL;
    if (!old || !new || old->faces != new->faces) ++state.version.shaders;
    bind(&state.texture[stage], (void *)(uintptr_t)texture);
}
METHOD_(dev_SetTexture, 3) { if (ARG(1) < D3D_STAGES) d3d8_texture(ARG(1), ARG(2)); return 0; }
METHOD_(dev_GetTexture, 3) { return ARG(1) < D3D_STAGES ? give(ARG(2), state.texture[ARG(1)]) : INVALID; }
void d3d8_stage_state(uint32_t stage, uint32_t which, uint32_t value)
{
    which &= 31;
    if (state.stage[stage][which] == value) return;
    state.stage[stage][which] = value;
    if (which < TS_ADDRESSU || which >= TS_TRANSFORM) ++state.version.shaders;      /* those between say how to look at a texture */
}
METHOD_(dev_SetTextureStageState, 4) { if (ARG(1) < D3D_STAGES) d3d8_stage_state(ARG(1), ARG(2), ARG(3)); return 0; }
METHOD_(dev_GetTextureStageState, 4) { if (ARG(1) >= D3D_STAGES) return INVALID; MEM32(ARG(3)) = state.stage[ARG(1)][ARG(2) & 31]; return 0; }
METHOD_(dev_ValidateDevice, 2) { MEM32(ARG(1)) = 1; return 0; }
ANSWER_(dev_GetInfo, 4, 1)

/* ---- vertices */
static const uint8_t type_size[8] = {4, 8, 12, 16, 4, 4, 4, 8};
static void put(d3d_layout *l, uint32_t reg, uint32_t stream, uint32_t type, uint32_t *offset)
{
    if (reg < VR_COUNT) l->element[reg] = (d3d_element){(uint8_t)stream, (uint8_t)type, (uint8_t)*offset, 1};
    *offset += type_size[type & 7];
}
static void layout_of_fvf(d3d_layout *l, uint32_t fvf)
{
    static const uint8_t sizes[4] = {VT_FLOAT2, VT_FLOAT3, VT_FLOAT4, VT_FLOAT1};
    uint32_t at = 0, position = fvf & 0xE;
    memset(l, 0, sizeof *l);
    l->transformed = position == 4;
    put(l, VR_POSITION, 0, l->transformed ? VT_FLOAT4 : VT_FLOAT3, &at);
    if (position > 4) at += 4 * (position / 2 - 2);          /* weights for vertex blending */
    if (fvf & 0x10) put(l, VR_NORMAL, 0, VT_FLOAT3, &at);
    if (fvf & 0x20) at += 4;
    if (fvf & 0x40) put(l, VR_DIFFUSE, 0, VT_COLOR, &at);
    if (fvf & 0x80) put(l, VR_SPECULAR, 0, VT_COLOR, &at);
    for (uint32_t i = 0; i < ((fvf >> 8) & 15); ++i) put(l, VR_TEXCOORD + i, 0, sizes[(fvf >> (16 + 2 * i)) & 3], &at);
}
METHOD_(dev_CreateVertexShader, 5)
{
    if (ARG(2)) { host_log("Direct3D: a vertex program, though the card has none\n"); return INVALID; }
    d3d_layout *l = calloc(1, sizeof *l);
    uint32_t stream = 0, at = 0;
    for (const uint32_t *t = ARGP(uint32_t, 1); *t != 0xFFFFFFFFu; ++t) {
        uint32_t kind = *t >> 29;
        if (kind == 1) { stream = *t & 15; at = 0; }
        else if (kind == 2 && *t & 0x10000000) at += 4 * ((*t >> 16) & 15);
        else if (kind == 2) put(l, *t & 31, stream, (*t >> 16) & 15, &at);
        else if (kind) host_log("Direct3D: vertex declaration %08X\n", (unsigned)*t);
        if (stream >= D3D_STREAMS) { host_log("Direct3D: vertex stream %u\n", (unsigned)stream); free(l); return INVALID; }
    }
    MEM32(ARG(3)) = ADDRESS(l) | 1;
    return 0;
}
METHOD_(dev_DeleteVertexShader, 2) { if (ARG(1) & 1) free(GPTR(ARG(1) & ~1u)); return 0; }
void d3d8_vertex_shader(uint32_t handle)
{
    shader_handle = handle;
    if (shader_handle & 1) state.layout = *(d3d_layout *)GPTR(shader_handle & ~1u);
    else layout_of_fvf(&state.layout, shader_handle);
    ++state.version.shaders; ++state.version.layout;
}
METHOD_(dev_SetVertexShader, 2) { d3d8_vertex_shader(ARG(1)); return 0; }
METHOD_(dev_GetVertexShader, 2) { MEM32(ARG(1)) = shader_handle; return 0; }
ANSWER_(dev_SetVertexShaderConstant, 4, 0)
METHOD_(dev_SetPixelShader, 2) { return ARG(1) ? INVALID : 0; }
METHOD_(dev_GetPixelShader, 2) { MEM32(ARG(1)) = 0; return 0; }
ANSWER_(dev_CreatePixelShader, 3, INVALID)
ANSWER_(dev_DeletePixelShader, 2, 0)
ANSWER_(dev_SetPixelShaderConstant, 4, 0)
void d3d8_stream(uint32_t which, uint32_t buffer, uint32_t stride)
{
    if (which >= D3D_STREAMS) return;
    bind(&state.stream[which].buffer, (void *)(uintptr_t)buffer);
    state.stream[which].stride = stride;
}
METHOD_(dev_SetStreamSource, 4)
{
    if (ARG(1) >= D3D_STREAMS) return ARG(2) ? INVALID : 0;
    d3d8_stream(ARG(1), ARG(2), ARG(3));
    return 0;
}
void d3d8_indices(uint32_t buffer, uint32_t base) { bind(&state.indices, (void *)(uintptr_t)buffer); state.base_vertex = base; }
METHOD_(dev_SetIndices, 3) { d3d8_indices(ARG(1), ARG(2)); return 0; }

METHOD_(dev_DrawPrimitive, 4)
{
    const d3d_draw d = {ARG(1), ARG(3), ARG(2), NULL, 0, NULL, 0, 0, 0};
    world_test_draw(&state, &d);
    if (!world_test_muted(&state)) gpu_draw(&state, &d);
    return 0;
}
METHOD_(dev_DrawIndexedPrimitive, 6)
{
    if (!state.indices) return INVALID;
    const d3d_draw d = {ARG(1), ARG(5), ARG(4), state.indices->data, state.indices->o.format == F_INDEX32 ? 4 : 2, NULL, 0, ARG(2), ARG(3)};
    world_test_draw(&state, &d);
    if (!world_test_muted(&state)) gpu_draw(&state, &d);
    return 0;
}
METHOD_(dev_DrawPrimitiveUP, 5)
{
    const d3d_draw d = {ARG(1), ARG(2), 0, NULL, 0, ARGP(uint8_t, 3), ARG(4), 0, 0};
    world_test_draw(&state, &d);
    if (!world_test_muted(&state)) gpu_draw(&state, &d);
    bind(&state.stream[0].buffer, NULL);
    return 0;
}
METHOD_(dev_DrawIndexedPrimitiveUP, 9)
{
    const d3d_draw d = {ARG(1), ARG(4), 0, ARGP(void, 5), ARG(6) == F_INDEX32 ? 4 : 2, ARGP(uint8_t, 7), ARG(8), ARG(2), ARG(3)};
    world_test_draw(&state, &d);
    if (!world_test_muted(&state)) gpu_draw(&state, &d);
    bind(&state.stream[0].buffer, NULL);
    bind(&state.indices, NULL);
    return 0;
}

/* ---- pictures of our own */
d3d_texture *d3d8_picture(uint32_t width, uint32_t height, uint32_t format, const uint8_t *data)
{
    d3d_texture *t = new_texture(width, height, 1, 0, format, 1, 1);
    if (!t) return NULL;
    uint8_t *to = gpu_texture_lock(t, 0, 0, 0);
    memcpy(to, data, d3d_row(format, width) * d3d_rows(format, height));
    ++t->version;
    gpu_texture_unlock(t, 0, 0);
    return t;
}
/* The game's state is put back afterwards. The renderer knows by the counts what it must make anew, so they only go up. */
void d3d8_overlay(d3d_texture *picture, const d3d8_corner *corners, uint32_t triangles)
{
    static d3d_state game;
    static d3d8_corner scaled[96];
    if (!state.target || state.target != back_buffer || 3 * triangles > 96) return;
    const d3d_texture *screen = back_buffer->texture;
    const float across = (float)screen->width / SCREEN_WIDTH, down = (float)screen->height / SCREEN_HEIGHT;
    game = state;
    for (uint32_t i = 0; i < 3 * triangles; ++i) { scaled[i] = corners[i]; scaled[i].x *= across; scaled[i].y *= down; }
    static const uint32_t render[][2] = {
        {RS_ZENABLE, 0}, {RS_ZWRITE, 0}, {RS_SRCBLEND, 5}, {RS_DESTBLEND, 6}, {RS_CULL, 1}, {RS_ALPHATEST, 0}, {RS_ALPHABLEND, 1}, {RS_FOG, 0}, {RS_SPECULAR, 0},
        {RS_STENCIL, 0}, {RS_LIGHTING, 0}, {RS_ZBIAS, 0}, {RS_COLORWRITE, 15}, {RS_BLENDOP, 1}};
    for (uint32_t i = 0; i < sizeof render / sizeof *render; ++i) state.render[render[i][0]] = render[i][1];
    for (uint32_t i = 0; i < D3D_STAGES; ++i) { state.texture[i] = NULL; state.stage[i][TS_COLOROP] = state.stage[i][TS_ALPHAOP] = 1; }
    uint32_t *t = state.stage[0];
    t[TS_COLOROP] = t[TS_ALPHAOP] = 4;
    t[TS_COLORARG1] = t[TS_ALPHAARG1] = 2; t[TS_COLORARG2] = t[TS_ALPHAARG2] = 0; t[TS_RESULT] = 1;
    t[TS_TEXCOORD] = t[TS_TRANSFORM] = t[TS_MIPFILTER] = t[TS_LODBIAS] = 0;
    t[TS_ADDRESSU] = t[TS_ADDRESSV] = 3; t[TS_MAGFILTER] = t[TS_MINFILTER] = 2;
    state.texture[0] = picture;
    layout_of_fvf(&state.layout, 0x144);
    full_viewport();
    all_changed();
    const d3d_draw d = {4, triangles, 0, NULL, 0, (const uint8_t *)scaled, sizeof *scaled, 0, 0};
    gpu_draw(&state, &d);
    const uint32_t counts[4] = {state.version.shaders, state.version.vertex, state.version.fragment, state.version.layout};
    state = game;
    state.version.shaders = counts[0]; state.version.vertex = counts[1]; state.version.fragment = counts[2]; state.version.layout = counts[3];
    all_changed();
}

METHOD_(d3_CreateDevice, 7)
{
    static const char *const methods[] = {
        "d3d_QueryInterface", "d3d_AddRef", "d3d_Release", "dev_TestCooperativeLevel", "dev_GetAvailableTextureMem",
        "dev_ResourceManagerDiscardBytes", "dev_GetDirect3D", "dev_GetDeviceCaps", "dev_GetDisplayMode",
        "dev_GetCreationParameters", "dev_SetCursorProperties", "dev_SetCursorPosition", "dev_ShowCursor",
        "dev_CreateAdditionalSwapChain", "dev_Reset", "dev_Present", "dev_GetBackBuffer", "dev_GetRasterStatus",
        "dev_SetGammaRamp", "dev_GetGammaRamp", "dev_CreateTexture", "dev_CreateVolumeTexture", "dev_CreateCubeTexture",
        "dev_CreateVertexBuffer", "dev_CreateIndexBuffer", "dev_CreateRenderTarget", "dev_CreateDepthStencilSurface",
        "dev_CreateImageSurface", "dev_CopyRects", "dev_UpdateTexture", "dev_GetFrontBuffer", "dev_SetRenderTarget",
        "dev_GetRenderTarget", "dev_GetDepthStencilSurface", "dev_BeginScene", "dev_EndScene", "dev_Clear", "dev_SetTransform",
        "dev_GetTransform", "dev_MultiplyTransform", "dev_SetViewport", "dev_GetViewport", "dev_SetMaterial", "dev_GetMaterial",
        "dev_SetLight", "dev_GetLight", "dev_LightEnable", "dev_GetLightEnable", "dev_SetClipPlane", "dev_GetClipPlane",
        "dev_SetRenderState", "dev_GetRenderState", "dev_BeginStateBlock", "dev_EndStateBlock", "dev_ApplyStateBlock",
        "dev_CaptureStateBlock", "dev_DeleteStateBlock", "dev_CreateStateBlock", "dev_SetClipStatus", "dev_GetClipStatus",
        "dev_GetTexture", "dev_SetTexture", "dev_GetTextureStageState", "dev_SetTextureStageState", "dev_ValidateDevice",
        "dev_GetInfo", "dev_SetPaletteEntries", "dev_GetPaletteEntries", "dev_SetCurrentTexturePalette",
        "dev_GetCurrentTexturePalette", "dev_DrawPrimitive", "dev_DrawIndexedPrimitive", "dev_DrawPrimitiveUP",
        "dev_DrawIndexedPrimitiveUP", "dev_ProcessVertices", "dev_CreateVertexShader", "dev_SetVertexShader",
        "dev_GetVertexShader", "dev_DeleteVertexShader", "dev_SetVertexShaderConstant", "dev_GetVertexShaderConstant",
        "dev_GetVertexShaderDeclaration", "dev_GetVertexShaderFunction", "dev_SetStreamSource", "dev_GetStreamSource",
        "dev_SetIndices", "dev_GetIndices", "dev_CreatePixelShader", "dev_SetPixelShader", "dev_GetPixelShader",
        "dev_DeletePixelShader", "dev_SetPixelShaderConstant", "dev_GetPixelShaderConstant", "dev_GetPixelShaderFunction",
        "dev_DrawRectPatch", "dev_DrawTriPatch", "dev_DeletePatch"};
    _Static_assert(sizeof methods / sizeof *methods == 97, "IDirect3DDevice8 has 97 methods");
    device.o.table = TABLE(methods);
    device.o.references = 1;
    MEM32(ARG(6)) = ADDRESS(&device);
    return reset(ARGP(uint32_t, 5));
}

WINAPI_(Direct3DCreate8, 1)
{
    static const char *const methods[] = {
        "d3d_QueryInterface", "d3d_AddRef", "d3d_Release", "d3_RegisterSoftwareDevice", "d3_GetAdapterCount",
        "d3_GetAdapterIdentifier", "d3_GetAdapterModeCount", "d3_EnumAdapterModes", "d3_GetAdapterDisplayMode",
        "d3_CheckDeviceType", "d3_CheckDeviceFormat", "d3_CheckDeviceMultiSampleType", "d3_CheckDepthStencilMatch",
        "d3_GetDeviceCaps", "d3_GetAdapterMonitor", "d3_CreateDevice"};
    direct3d.o.table = TABLE(methods);
    ++direct3d.o.references;
    return ADDRESS(&direct3d);
}
