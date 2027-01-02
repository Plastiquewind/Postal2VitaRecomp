/* Draws what d3d8.c hands over, in software, for tests on a PC. It is slow and follows Direct3D's fixed-function rules
 * plainly: the pictures are the reference for the Vita's renderer. It only draws frames somebody asked for
 * (soft3d_shot); the others are counted. Not drawn: points, lines, bump mapping, anisotropic filtering. */
#include "shim.h"
#include "d3d8.h"
#include "shaders.h"
#include <stdio.h>

typedef struct { float position[4], color[2][4], coordinate[D3D_STAGES][4], shader_fog, fog; } vertex;
#define VERTEX_FLOATS (sizeof(vertex) / 4)

static int wanted;                          /* 1: from the next frame on, 2: this frame */
static char shot_name[64];
static struct { uint32_t draws, triangles, clears, kept, pixels; } count;
uint32_t soft3d_frames;

void soft3d_shot(const char *name) { snprintf(shot_name, sizeof shot_name, "%s", name); wanted = 1; }

/* ---- the kinds of material a frame uses: each would be a shader on the Vita */
static struct kind { uint32_t hash, draws, triangles; char text[420]; } kinds[512];
static uint32_t kind_count;

static uint32_t stages_of(const d3d_state *s)
{
    uint32_t n = 0;
    while (n < D3D_STAGES && s->stage[n][TS_COLOROP] != 1) ++n;
    return n;
}

static void note_kind(const d3d_state *s, uint32_t triangles)
{
    static uint32_t seen[64][4], seens;     /* P2_FOG: the fog color that goes with each way of blending */
    const uint32_t *const r = s->render, blend = r[RS_ALPHABLEND] ? r[RS_SRCBLEND] << 8 | r[RS_DESTBLEND] : 0;
    uint32_t known = 0;
    while (known < seens && (seen[known][0] != blend || seen[known][1] != r[RS_FOG] || seen[known][2] != r[RS_FOGCOLOR])) ++known;
    if (known == seens && seens < 64 && getenv("P2_FOG")) {
        ++seens; seen[known][0] = blend; seen[known][1] = r[RS_FOG]; seen[known][2] = r[RS_FOGCOLOR];
        host_log("FOG KIND blend %u %u fog %u color %08X\n", (unsigned)(blend >> 8), (unsigned)(blend & 255), (unsigned)r[RS_FOG], (unsigned)r[RS_FOGCOLOR]);
    }
    char text[420];
    int at = snprintf(text, sizeof text, "%s%s%s%s%s", s->layout.transformed ? "screen " : "", s->render[RS_LIGHTING] && !s->layout.transformed ? "lit " : "",
                      s->render[RS_ALPHATEST] ? "alphatest " : "", s->render[RS_FOG] ? (s->render[RS_FOGTABLE] ? "pixelfog " : "vertexfog ") : "",
                      s->render[RS_SPECULAR] ? "specular " : "");
    for (uint32_t i = 0; i < stages_of(s); ++i) {
        const uint32_t *t = s->stage[i];
        at += snprintf(text + at, sizeof text - (size_t)at, "| c%u(%x,%x,%x) a%u(%x,%x) r%x tc%x tt%x %s", (unsigned)t[TS_COLOROP], (unsigned)t[TS_COLORARG1],
                       (unsigned)t[TS_COLORARG2], (unsigned)t[TS_COLORARG0], (unsigned)t[TS_ALPHAOP], (unsigned)t[TS_ALPHAARG1], (unsigned)t[TS_ALPHAARG2],
                       (unsigned)t[TS_RESULT], (unsigned)t[TS_TEXCOORD], (unsigned)t[TS_TRANSFORM],
                       !s->texture[i] ? "- " : s->texture[i]->faces == 6 ? "cube " : "2d ");
        if (at >= (int)sizeof text) break;
    }
    uint32_t hash = 2166136261u, i;
    for (const char *p = text; *p; ++p) hash = (hash ^ (uint8_t)*p) * 16777619u;
    for (i = 0; i < kind_count && kinds[i].hash != hash; ++i);
    if (i == 512) return;
    if (i == kind_count) { ++kind_count; kinds[i].hash = hash; strcpy(kinds[i].text, text); }
    ++kinds[i].draws;
    kinds[i].triangles += triangles;
}
void soft3d_report(void)
{
    fprintf(stderr, "KINDS %u\n", (unsigned)kind_count);
    for (uint32_t i = 0; i < kind_count; ++i)
        fprintf(stderr, "KIND draws %u triangles %u: %s\n", (unsigned)kinds[i].draws, (unsigned)kinds[i].triangles, kinds[i].text);
}

/* ---- resources: in main memory, as Direct3D orders them */
int gpu_texture_new(d3d_texture *t) { return (t->data = calloc(t->faces, t->size)) != NULL; }
void gpu_texture_free(d3d_texture *t) { free(t->data); }
int gpu_buffer_new(d3d_buffer *b) { return (b->data = calloc(1, b->length ? b->length : 1)) != NULL; }
void gpu_buffer_free(d3d_buffer *b) { free(b->data); }
uint8_t *gpu_texture_lock(d3d_texture *t, uint32_t face, uint32_t level, uint32_t flags) { (void)flags; return t->data + face * t->size + t->offset[level]; }
void gpu_texture_unlock(d3d_texture *t, uint32_t face, uint32_t level) { (void)t; (void)face; (void)level; }
int gpu_whole_levels;
void gpu_watch(int on);                     /* for survey.c: there is no chip here */
void gpu_watch(int on) { (void)on; }
void gpu_watched(uint32_t *chip, uint32_t *waited, uint32_t *size);
void gpu_watched(uint32_t *chip, uint32_t *waited, uint32_t *size) { *chip = *waited = 0; *size = 8; }
int gpu_texture_from_palette(const uint8_t *rows, const uint8_t *numbers, const uint32_t *palette, uint32_t width, uint32_t height)
{
    (void)rows; (void)numbers; (void)palette; (void)width; (void)height;
    return 0;
}

/* ---- textures, unpacked while a frame is drawn */
typedef struct { const d3d_texture *texture; uint32_t face, level, version; uint8_t *rgba; } unpacked;
static unpacked cache[4096];

static void unpack_565(uint8_t *c, uint32_t v)
{
    c[0] = (uint8_t)((v >> 11) * 255 / 31); c[1] = (uint8_t)((v >> 5 & 63) * 255 / 63); c[2] = (uint8_t)((v & 31) * 255 / 31); c[3] = 255;
}
static void unpack_block(uint8_t out[16][4], const uint8_t *p, uint32_t format)
{
    const uint8_t *c = format == F_DXT1 ? p : p + 8;
    uint32_t a = c[0] | (uint32_t)c[1] << 8, b = c[2] | (uint32_t)c[3] << 8, bits = c[4] | (uint32_t)c[5] << 8 | (uint32_t)c[6] << 16 | (uint32_t)c[7] << 24;
    uint8_t k[4][4];
    unpack_565(k[0], a); unpack_565(k[1], b);
    int four = a > b || format != F_DXT1;
    for (int i = 0; i < 4; ++i) {
        k[2][i] = (uint8_t)(four ? (2 * k[0][i] + k[1][i]) / 3 : (k[0][i] + k[1][i]) / 2);
        k[3][i] = (uint8_t)(four ? (k[0][i] + 2 * k[1][i]) / 3 : 0);
    }
    for (int i = 0; i < 16; ++i) memcpy(out[i], k[bits >> (2 * i) & 3], 4);
    if (format == F_DXT3) for (int i = 0; i < 16; ++i) out[i][3] = (uint8_t)((p[i / 2] >> (4 * (i & 1)) & 15) * 17);
    if (format == F_DXT5) {
        uint64_t code = 0;
        for (int i = 0; i < 6; ++i) code |= (uint64_t)p[2 + i] << (8 * i);
        uint32_t x = p[0], y = p[1], v[8] = {x, y};
        for (uint32_t i = 2; i < 8; ++i) v[i] = x > y ? ((8 - i) * x + (i - 1) * y) / 7 : i < 6 ? ((6 - i) * x + (i - 1) * y) / 5 : i == 6 ? 0 : 255;
        for (int i = 0; i < 16; ++i) out[i][3] = (uint8_t)v[code >> (3 * i) & 7];
    }
}
static void unpack_pixel(uint8_t *o, const uint8_t *p, uint32_t format)
{
    uint32_t v = p[0];
    if (format != F_A8 && format != F_L8) v |= (uint32_t)p[1] << 8;
    switch (format) {
    case F_A8R8G8B8: case F_X8R8G8B8: o[0] = p[2]; o[1] = p[1]; o[2] = p[0]; o[3] = format == F_X8R8G8B8 ? 255 : p[3]; break;
    case F_R5G6B5: unpack_565(o, v); break;
    case F_A1R5G5B5: case F_X1R5G5B5:
        o[0] = (uint8_t)((v >> 10 & 31) * 255 / 31); o[1] = (uint8_t)((v >> 5 & 31) * 255 / 31); o[2] = (uint8_t)((v & 31) * 255 / 31);
        o[3] = format == F_X1R5G5B5 || v >> 15 ? 255 : 0; break;
    case F_A4R4G4B4: o[0] = (uint8_t)((v >> 8 & 15) * 17); o[1] = (uint8_t)((v >> 4 & 15) * 17); o[2] = (uint8_t)((v & 15) * 17); o[3] = (uint8_t)((v >> 12) * 17); break;
    case F_L8: o[0] = o[1] = o[2] = p[0]; o[3] = 255; break;
    case F_A8L8: o[0] = o[1] = o[2] = p[0]; o[3] = p[1]; break;
    default: o[0] = o[1] = o[2] = 0; o[3] = p[0];
    }
}
static const uint8_t *pixels_of(const d3d_texture *t, uint32_t face, uint32_t level)
{
    /* four places for each: two textures of one material that shared a single one were unpacked again for every pixel (parade) */
    static uint32_t turn;
    const uint32_t first = (ADDRESS(t) / 16 * 31 + face * 13 + level) % 4096;
    unpacked *u;
    for (uint32_t i = 0; i < 4; ++i) {
        u = &cache[(first + i) % 4096];
        if (u->texture == t && u->face == face && u->level == level && u->version == t->version && u->rgba) return u->rgba;
    }
    u = &cache[(first + turn++ % 4) % 4096];
    uint32_t w = d3d_level(t->width, level), h = d3d_level(t->height, level), row = d3d_row(t->o.format, w);
    const uint8_t *from = t->data + face * t->size + t->offset[level];
    free(u->rgba);
    *u = (unpacked){t, face, level, t->version, malloc(4 * w * h)};
    if (t->o.format == F_DXT1 || t->o.format == F_DXT3 || t->o.format == F_DXT5) {
        uint32_t size = t->o.format == F_DXT1 ? 8 : 16;
        for (uint32_t y = 0; y < h; y += 4) for (uint32_t x = 0; x < w; x += 4) {
            uint8_t block[16][4];
            unpack_block(block, from + y / 4 * row + x / 4 * size, t->o.format);
            for (uint32_t j = 0; j < 16; ++j)
                if (x + j % 4 < w && y + j / 4 < h) memcpy(u->rgba + 4 * ((y + j / 4) * w + x + j % 4), block[j], 4);
        }
    } else {
        uint32_t bytes = t->o.format == F_A8 || t->o.format == F_L8 ? 1 : t->o.format == F_A8R8G8B8 || t->o.format == F_X8R8G8B8 ? 4 : 2;
        for (uint32_t y = 0; y < h; ++y) for (uint32_t x = 0; x < w; ++x) unpack_pixel(u->rgba + 4 * (y * w + x), from + y * row + x * bytes, t->o.format);
    }
    return u->rgba;
}
static void forget_textures(void)
{
    for (uint32_t i = 0; i < 4096; ++i) { free(cache[i].rgba); memset(&cache[i], 0, sizeof cache[i]); }
}

static int address(int i, int n, uint32_t mode)
{
    if (mode == 3 || mode == 4) return i < 0 ? 0 : i >= n ? n - 1 : i;       /* clamp; border like clamp */
    if (mode == 2) { i = ((i % (2 * n)) + 2 * n) % (2 * n); return i < n ? i : 2 * n - 1 - i; }
    return ((i % n) + n) % n;
}
static void sample_level(float out[4], const d3d_texture *t, uint32_t face, uint32_t level, float u, float v, const uint32_t *stage, int linear)
{
    const uint8_t *p = pixels_of(t, face, level);
    int w = (int)d3d_level(t->width, level), h = (int)d3d_level(t->height, level);
    if (!(fabsf(u) < 1e6f)) u = 0;
    if (!(fabsf(v) < 1e6f)) v = 0;
    float x = u * (float)w, y = v * (float)h;
    if (!linear) {
        const uint8_t *c = p + 4 * (address((int)floorf(y), h, stage[TS_ADDRESSV]) * w + address((int)floorf(x), w, stage[TS_ADDRESSU]));
        for (int i = 0; i < 4; ++i) out[i] = c[i] / 255.f;
        return;
    }
    x -= .5f; y -= .5f;
    int x0 = (int)floorf(x), y0 = (int)floorf(y);
    float fx = x - (float)x0, fy = y - (float)y0;
    int xa = address(x0, w, stage[TS_ADDRESSU]), xb = address(x0 + 1, w, stage[TS_ADDRESSU]);
    int ya = address(y0, h, stage[TS_ADDRESSV]) * w, yb = address(y0 + 1, h, stage[TS_ADDRESSV]) * w;
    const uint8_t *a = p + 4 * (ya + xa), *b = p + 4 * (ya + xb), *c = p + 4 * (yb + xa), *d = p + 4 * (yb + xb);
    for (int i = 0; i < 4; ++i)
        out[i] = ((a[i] * (1 - fx) + b[i] * fx) * (1 - fy) + (c[i] * (1 - fx) + d[i] * fx) * fy) / 255.f;
}
/* `rho`: how many texels of the largest level one pixel covers. */
static void sample(float out[4], const d3d_texture *t, const float c[4], float rho, const uint32_t *stage)
{
    float u = c[0], v = c[1];
    uint32_t face = 0;
    if (t->faces == 6) {
        float x = fabsf(c[0]), y = fabsf(c[1]), z = fabsf(c[2]), major;
        if (x >= y && x >= z) { face = c[0] > 0 ? 0 : 1; major = x; u = c[0] > 0 ? -c[2] : c[2]; v = -c[1]; }
        else if (y >= z) { face = c[1] > 0 ? 2 : 3; major = y; u = c[0]; v = c[1] > 0 ? c[2] : -c[2]; }
        else { face = c[2] > 0 ? 4 : 5; major = z; u = c[2] > 0 ? c[0] : -c[0]; v = -c[1]; }
        if (major < 1e-20f) major = 1;
        u = (u / major + 1) / 2; v = (v / major + 1) / 2;
    }
    float bias, lod = rho > 1e-20f ? log2f(rho) : -20;
    memcpy(&bias, &stage[TS_LODBIAS], 4);
    lod += bias;
    uint32_t mip = stage[TS_MIPFILTER], last = t->levels - 1, lowest = stage[TS_MAXMIP] < last ? stage[TS_MAXMIP] : last;
    int linear = stage[lod > 0 ? TS_MINFILTER : TS_MAGFILTER] >= 2;
    if (!mip || lod <= (float)lowest) { sample_level(out, t, face, lowest, u, v, stage, linear); return; }
    if (lod > (float)last) lod = (float)last;
    uint32_t level = (uint32_t)(mip == 1 ? lod + .5f : lod);
    if (level > last) level = last;
    sample_level(out, t, face, level, u, v, stage, linear);
    float part = lod - (float)level;
    if (mip == 2 && part > 0 && level < last) {
        float next[4];
        sample_level(next, t, face, level + 1, u, v, stage, linear);
        for (int i = 0; i < 4; ++i) out[i] += (next[i] - out[i]) * part;
    }
}

/* ---- vertices */
static void color_of(float *f, uint32_t c) { f[0] = (float)(c >> 16 & 255) / 255; f[1] = (float)(c >> 8 & 255) / 255; f[2] = (float)(c & 255) / 255; f[3] = (float)(c >> 24) / 255; }
static float as_float(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static void multiply(float out[4], const float v[4], const float *m)
{
    for (int i = 0; i < 4; ++i) out[i] = v[0] * m[i] + v[1] * m[4 + i] + v[2] * m[8 + i] + v[3] * m[12 + i];
}
static void concatenate(float *out, const float *a, const float *b) { for (int i = 0; i < 4; ++i) multiply(out + 4 * i, a + 4 * i, b); }
static float dot3(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void unit(float *v) { float n = sqrtf(dot3(v, v)); if (n > 1e-20f) for (int i = 0; i < 3; ++i) v[i] /= n; }
static float clamp(float f) { return f > 0 ? f < 1 ? f : 1 : 0; }

static int fetch(float out[4], const d3d_state *s, const d3d_draw *d, uint32_t reg, uint32_t index)
{
    const d3d_element *e = &s->layout.element[reg];
    out[0] = out[1] = out[2] = 0; out[3] = 1;
    if (!e->present) return 0;
    const uint8_t *p = d->vertices;
    if (p) p += index * d->stride;
    else if (s->stream[e->stream].buffer) p = s->stream[e->stream].buffer->data + (index + (d->index ? s->base_vertex : 0)) * s->stream[e->stream].stride;
    else return 0;
    p += e->offset;
    if (e->type <= VT_FLOAT4) memcpy(out, p, 4u * (e->type + 1u));
    else if (e->type == VT_COLOR) { uint32_t c; memcpy(&c, p, 4); color_of(out, c); }
    else if (e->type == VT_UBYTE4) for (int i = 0; i < 4; ++i) out[i] = p[i];
    else for (int i = 0; i < (e->type == VT_SHORT2 ? 2 : 4); ++i) { int16_t v; memcpy(&v, p + 2 * i, 2); out[i] = v; }
    return e->type < VT_COLOR ? e->type + 1 : 4;
}

typedef struct { float world_view[16], view_projection[16]; uint32_t stages; } prepared;

static void light_vertex(vertex *v, const d3d_state *s, const float eye[4], const float normal[3], const float color[2][4])
{
    const uint32_t *r = s->render;
    const float *source[3] = {NULL, color[0], color[1]};
    int use = r[RS_COLORVERTEX] != 0;
#define FROM(state, constant) (use && r[state] < 3 && source[r[state]] ? source[r[state]] : (constant))
    const float *diffuse = FROM(RS_DIFFUSESOURCE, s->material.diffuse), *ambient = FROM(RS_AMBIENTSOURCE, s->material.ambient);
    const float *specular = FROM(RS_SPECULARSOURCE, s->material.specular), *emissive = FROM(RS_EMISSIVESOURCE, s->material.emissive);
#undef FROM
    float global[4], sum[3] = {0}, shine[3] = {0};
    color_of(global, r[RS_AMBIENT]);
    for (int i = 0; i < 3; ++i) sum[i] = emissive[i] + ambient[i] * global[i];
    for (uint32_t n = 0; n < D3D_LIGHTS; ++n) {
        if (!s->light_on[n]) continue;
        const d3d_light *l = &s->light[n];
        float to[4], fade = 1, w[4] = {0, 0, 0, 0};
        if (l->type == 3) {
            for (int i = 0; i < 3; ++i) w[i] = -l->direction[i];
            multiply(to, w, s->view);
        } else {
            for (int i = 0; i < 3; ++i) w[i] = l->position[i];
            w[3] = 1;
            multiply(to, w, s->view);
            for (int i = 0; i < 3; ++i) to[i] -= eye[i];
            float distance = sqrtf(dot3(to, to));
            if (distance > l->range) continue;
            fade = 1 / (l->attenuation[0] + distance * (l->attenuation[1] + distance * l->attenuation[2]));
        }
        unit(to);
        if (l->type == 2) {
            float axis[4], back[4] = {-l->direction[0], -l->direction[1], -l->direction[2], 0};
            multiply(axis, back, s->view);
            unit(axis);
            float c = dot3(axis, to), inner = cosf(l->theta / 2), outer = cosf(l->phi / 2);
            if (c <= outer) continue;
            if (c < inner) fade *= powf((c - outer) / (inner - outer), l->falloff);
        }
        float angle = dot3(normal, to);
        for (int i = 0; i < 3; ++i) sum[i] += fade * (ambient[i] * l->ambient[i] + (angle > 0 ? angle * diffuse[i] * l->diffuse[i] : 0));
        if (r[RS_SPECULAR] && angle > 0) {
            float half[3] = {-eye[0], -eye[1], -eye[2]};
            if (r[RS_LOCALVIEWER]) unit(half); else { half[0] = half[1] = 0; half[2] = -1; }
            for (int i = 0; i < 3; ++i) half[i] += to[i];
            unit(half);
            float c = dot3(normal, half);
            if (c > 0) for (int i = 0; i < 3; ++i) shine[i] += fade * powf(c, s->material.power) * specular[i] * l->specular[i];
        }
    }
    for (int i = 0; i < 3; ++i) { v->color[0][i] = clamp(sum[i]); v->color[1][i] = clamp(shine[i]); }
    v->color[0][3] = clamp(diffuse[3]);
    v->color[1][3] = clamp(specular[3]);
}

static float fog_at(const uint32_t *r, uint32_t mode, float depth)
{
    float density = as_float(r[RS_FOGDENSITY]), start = as_float(r[RS_FOGSTART]), end = as_float(r[RS_FOGEND]);
    if (mode == 1) return clamp(expf(-density * depth));
    if (mode == 2) return clamp(expf(-density * depth * density * depth));
    return end == start ? 1 : clamp((end - depth) / (end - start));
}

/* ---- the Vita's shaders next to this file's arithmetic (tools/shader_check.py) */
typedef struct { const void *texture; const uint32_t *stage; float rho; } shader_sampler;
typedef struct { uint32_t hash; void (*vertex)(const float (*)[4], const void *, float (*)[4]);
                 void (*fragment)(const float (*)[4], const void *, const shader_sampler *, float *); } shader_entry;
extern const shader_entry shader_table[] __attribute__((weak));
extern const uint32_t shader_count __attribute__((weak));
int shader_killed;
static struct {
    const shader_entry *vertex, *fragment;
    vertex_key vertex_key; fragment_key fragment_key;
    float v[SHADER_UNIFORMS][4] __attribute__((aligned(16))), f[2][4] __attribute__((aligned(16)));
    uint32_t vertices, bad_vertices, pixels, bad_pixels, draws, no_shader;
    float worst_position, worst_vertex, worst_pixel;
} check;

void shader_sample(float *out, const void *texture, const float *at, float rho, const uint32_t *stage)
{
    out[0] = out[1] = out[2] = 0; out[3] = 1;
    if (texture) sample(out, texture, at, rho, stage);
}
static const shader_entry *find_shader(uint32_t hash)
{
    for (uint32_t i = 0; &shader_count && i < shader_count; ++i) if (shader_table[i].hash == hash) return &shader_table[i];
    return NULL;
}
static void write_shader(char kind, uint32_t hash, const char *text, const void *key, size_t key_size)
{
    static uint32_t written[4096], count_written;
    for (uint32_t i = 0; i < count_written; ++i) if (written[i] == hash) return;
    if (count_written < 4096) written[count_written++] = hash;
    char path[400];
    const char *folder = getenv("P2_SHADERS");
    if (!folder) return;
    snprintf(path, sizeof path, "%s/%c_%08X.cg", folder, kind, (unsigned)hash);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fputs(text, f);
    fclose(f);
    strcpy(strrchr(path, '.'), ".key");                                    /* for tools/ready_shaders.py */
    if (!(f = fopen(path, "wb"))) return;
    fwrite(key, key_size, 1, f);
    fclose(f);
}
static void check_draw(const d3d_state *s)
{
    static char text[SHADER_TEXT];
    ++check.draws;
    shader_keys(&check.vertex_key, &check.fragment_key, s);
    uint32_t v = shader_hash(&check.vertex_key, sizeof check.vertex_key), f = shader_hash(&check.fragment_key, sizeof check.fragment_key);
    check.vertex = find_shader(v);
    check.fragment = find_shader(f);
    if (!check.vertex || !check.fragment) {
        ++check.no_shader;
        if (!check.vertex && shader_vertex_text(text, &check.vertex_key)) write_shader('v', v, text, &check.vertex_key, sizeof check.vertex_key);
        if (!check.fragment && shader_fragment_text(text, &check.fragment_key)) write_shader('f', f, text, &check.fragment_key, sizeof check.fragment_key);
        check.vertex = check.fragment = NULL;
        return;
    }
    shader_vertex_uniforms(check.v, &check.vertex_key, s);
    shader_fragment_uniforms(check.f, &check.fragment_key, s);
}
static void check_vertex(vertex *v, const d3d_state *s, const d3d_draw *d, uint32_t index)
{
    float in[12][4], out[12][4] = {{0}}, c[2][4], worst = 0;
    v->shader_fog = 0;
    if (!check.vertex) return;
    fetch(in[0], s, d, VR_POSITION, index);
    fetch(in[1], s, d, VR_NORMAL, index);
    for (uint32_t i = 0; i < 2; ++i) {
        fetch(c[i], s, d, VR_DIFFUSE + i, index);
        in[2 + i][0] = c[i][2]; in[2 + i][1] = c[i][1]; in[2 + i][2] = c[i][0]; in[2 + i][3] = c[i][3];
    }
    for (uint32_t i = 0; i < 8; ++i) fetch(in[4 + i], s, d, VR_TEXCOORD + i, index);
    check.vertex->vertex((const float (*)[4])in, check.v, out);
    v->shader_fog = out[3][0];
    for (int i = 0; i < 4; ++i) {
        float off = fabsf(out[0][i] - v->position[i]) / (1 + fabsf(v->position[3]));
        if (!(off <= check.worst_position)) check.worst_position = off;
        for (int j = 0; j < 2; ++j) {
            if (j && !check.vertex_key.has_specular && !check.vertex_key.lighting) continue;
            off = fabsf(out[1 + j][i] - v->color[j][i]);
            if (!(off <= worst)) worst = off;
        }
    }
    for (uint32_t i = 0; i < check.vertex_key.stages; ++i) {
        if (!check.fragment_key.stage[i].texture) continue;
        const float *mine = v->coordinate[i];
        float want[3] = {mine[0], mine[1], check.fragment_key.stage[i].projected ? mine[3] : check.fragment_key.stage[i].texture == 2 ? mine[2] : 0};
        for (int j = 0; j < 3; ++j) {
            float off = fabsf(out[4 + i][j] - want[j]) / (1 + fabsf(want[j]));
            if (!(off <= worst)) worst = off;
        }
    }
    ++check.vertices;
    if (!(worst <= .002f) && check.bad_vertices++ < 8)
        fprintf(stderr, "CHECK vertex: shader v_%08X gives colors %f %f %f %f, %f %f %f %f, not %f %f %f %f, %f %f %f %f; texture %f %f %f, not %f %f %f %f\n",
                (unsigned)check.vertex->hash, out[1][0], out[1][1], out[1][2], out[1][3], out[2][0], out[2][1], out[2][2], out[2][3], v->color[0][0], v->color[0][1],
                v->color[0][2], v->color[0][3], v->color[1][0], v->color[1][1], v->color[1][2], v->color[1][3], out[4][0], out[4][1], out[4][2],
                v->coordinate[0][0], v->coordinate[0][1], v->coordinate[0][2], v->coordinate[0][3]);
    if (!(worst <= check.worst_vertex)) check.worst_vertex = worst;
}
/* `mine` is NULL when this file's alpha test dropped the pixel. */
static void check_pixel(const vertex *v, const shader_sampler *samplers, const float *mine)
{
    if (!check.fragment) return;
    float in[12][4] = {{0}}, out[4], worst = 0;
    memcpy(in[1], v->color[0], 16); memcpy(in[2], v->color[1], 16);
    in[3][0] = v->shader_fog;
    for (uint32_t i = 0; i < check.fragment_key.stages; ++i) {
        memcpy(in[4 + i], v->coordinate[i], 12);
        if (check.fragment_key.stage[i].projected) in[4 + i][2] = v->coordinate[i][3];
    }
    shader_killed = 0;
    check.fragment->fragment((const float (*)[4])in, check.f, samplers, out);
    if (shader_killed != !mine) worst = 1;
    else if (mine) for (int i = 0; i < 4; ++i) {
        float a = clamp(out[i]), off = fabsf(a - clamp(mine[i]));
        if (!(off <= worst)) worst = off;
    }
    ++check.pixels;
    if (!(worst <= 1.5f / 255)) {
        if (check.bad_pixels++ < 12)
            fprintf(stderr, "CHECK pixel: shader f_%08X gives %f %f %f %f%s, not %f %f %f %f%s\n", (unsigned)check.fragment->hash, out[0], out[1], out[2], out[3],
                    shader_killed ? " (dropped)" : "", mine ? mine[0] : 0, mine ? mine[1] : 0, mine ? mine[2] : 0, mine ? mine[3] : 0, mine ? "" : " (dropped)");
    }
    if (!(worst <= check.worst_pixel)) check.worst_pixel = worst;
}
static void check_report(void)
{
    fprintf(stderr, "CHECK draws %u, without a shader %u; vertices %u, wrong %u, worst %g, position %g; pixels %u, wrong %u, worst %g\n",
            (unsigned)check.draws, (unsigned)check.no_shader, (unsigned)check.vertices, (unsigned)check.bad_vertices, check.worst_vertex,
            check.worst_position, (unsigned)check.pixels, (unsigned)check.bad_pixels, check.worst_pixel);
}

static void make_vertex(vertex *v, const d3d_state *s, const d3d_draw *d, const prepared *p, uint32_t index)
{
    float in[4], color[2][4], eye[4] = {0, 0, 0, 1}, normal[4] = {0};
    fetch(in, s, d, VR_POSITION, index);
    if (!fetch(color[0], s, d, VR_DIFFUSE, index)) color[0][0] = color[0][1] = color[0][2] = color[0][3] = 1;
    if (!fetch(color[1], s, d, VR_SPECULAR, index)) memset(color[1], 0, sizeof color[1]);
    if (s->layout.transformed) {
        float w = in[3] != 0 ? 1 / in[3] : 1;
        v->position[0] = ((in[0] - (float)s->viewport.x) / (float)s->viewport.width * 2 - 1) * w;
        v->position[1] = (1 - (in[1] - (float)s->viewport.y) / (float)s->viewport.height * 2) * w;
        v->position[2] = in[2] * w;
        v->position[3] = w;
        memcpy(v->color, color, sizeof color);
        v->fog = color[1][3];
    } else {
        multiply(eye, in, p->world_view);
        multiply(v->position, in, p->view_projection);
        float n[4];
        if (fetch(n, s, d, VR_NORMAL, index)) {
            n[3] = 0;
            multiply(normal, n, p->world_view);
            if (s->render[RS_NORMALIZE]) unit(normal);
        }
        if (s->render[RS_LIGHTING]) light_vertex(v, s, eye, normal, (const float (*)[4])color);
        else memcpy(v->color, color, sizeof color);
        v->fog = s->render[RS_FOGVERTEX] ? fog_at(s->render, s->render[RS_FOGVERTEX], s->render[RS_RANGEFOG] ? sqrtf(dot3(eye, eye)) : fabsf(eye[2])) : color[1][3];
    }
    for (uint32_t i = 0; i < p->stages; ++i) {
        const uint32_t *t = s->stage[i];
        float c[4], *out = v->coordinate[i];
        uint32_t source = t[TS_TEXCOORD] >> 16, transform = t[TS_TRANSFORM] & 7;
        if (source == 0) {
            int have = fetch(c, s, d, VR_TEXCOORD + (t[TS_TEXCOORD] & 7), index);
            if (have < 4) { c[3] = 0; if (have < 3) c[2] = 0; if (have) c[have] = 1; }      /* the matrix' next row moves it */
        } else {
            const float *from = source == 1 ? normal : eye;
            for (int k = 0; k < 3; ++k) c[k] = from[k];
            if (source == 3) {
                float view[3] = {eye[0], eye[1], eye[2]};
                unit(view);
                float twice = 2 * dot3(view, normal);
                for (int k = 0; k < 3; ++k) c[k] = view[k] - twice * normal[k];
            }
            c[3] = 1;
        }
        if (transform && !s->layout.transformed) multiply(out, c, s->texture_matrix[i]);
        else memcpy(out, c, 16);
        if (t[TS_TRANSFORM] & 0x100) out[3] = out[(transform ? transform : 4) - 1];
        else out[3] = 1;
    }
    check_vertex(v, s, d, index);
}

/* ---- pixels */
static int compare(uint32_t function, uint32_t a, uint32_t b)
{
    switch (function) {
    case 1: return 0; case 2: return a < b; case 3: return a == b; case 4: return a <= b;
    case 5: return a > b; case 6: return a != b; case 7: return a >= b; default: return 1;
    }
}
static uint32_t stencil_step(uint32_t operation, uint32_t old, uint32_t reference)
{
    switch (operation) {
    case 2: return 0; case 3: return reference; case 4: return old < 255 ? old + 1 : 255; case 5: return old ? old - 1 : 0;
    case 6: return ~old & 255; case 7: return (old + 1) & 255; case 8: return (old - 1) & 255; default: return old;
    }
}
static void factor(float out[4], uint32_t f, const float source[4], const float dest[4])
{
    for (int i = 0; i < 4; ++i) {
        float a = source[3], b = dest[3];
        switch (f) {
        case 1: out[i] = 0; break; case 3: out[i] = source[i]; break; case 4: out[i] = 1 - source[i]; break;
        case 5: case 12: out[i] = a; break; case 6: case 13: out[i] = 1 - a; break; case 7: out[i] = b; break; case 8: out[i] = 1 - b; break;
        case 9: out[i] = dest[i]; break; case 10: out[i] = 1 - dest[i]; break;
        case 11: out[i] = i == 3 ? 1 : a < 1 - b ? a : 1 - b; break;
        default: out[i] = 1;
        }
    }
}
static void argument(float out[4], uint32_t which, float (*const values)[4])
{
    const float *v = values[(which & 15) < 6 ? which & 15 : 1];
    for (int i = 0; i < 4; ++i) {
        out[i] = which & 0x20 ? v[3] : v[i];
        if (which & 0x10) out[i] = 1 - out[i];
    }
}
/* values: diffuse, current, texture, factor, specular, temporary */
static float operate(uint32_t operation, float a, float b, float c, float a_alpha, float (*values)[4])
{
    float k;
    switch (operation) {
    case 2: return a; case 3: return b; case 4: return a * b; case 5: return 2 * a * b; case 6: return 4 * a * b; case 7: return a + b;
    case 8: return a + b - .5f; case 9: return 2 * (a + b - .5f); case 10: return a - b; case 11: return a + b - a * b;
    case 12: k = values[0][3]; return a * k + b * (1 - k);
    case 13: k = values[2][3]; return a * k + b * (1 - k);
    case 14: k = values[3][3]; return a * k + b * (1 - k);
    case 15: return a + b * (1 - values[2][3]);
    case 16: k = values[1][3]; return a * k + b * (1 - k);
    case 18: return a + a_alpha * b; case 19: return a * b + a_alpha;
    case 20: return (1 - a_alpha) * b + a; case 21: return (1 - a) * b + a_alpha;
    case 25: return c + a * b; case 26: return c * a + (1 - c) * b;
    default: return b;
    }
}

typedef struct {
    const d3d_state *s;
    uint8_t *color; uint32_t color_row, color_format;
    uint8_t *depth; uint32_t depth_row, depth_format;
    uint32_t stages;
    int left, top, right, bottom;
    float factor[4], fog[4], bias;
} target;

static void write_pixel(const target *g, int x, int y, float c[4])
{
    const uint32_t *r = g->s->render;
    uint8_t *p = g->color + (uint32_t)y * g->color_row + (uint32_t)x * (g->color_format == F_R5G6B5 ? 2 : 4), old[4];
    unpack_pixel(old, p, g->color_format);
    uint32_t mask = r[RS_COLORWRITE];
    float d[4];
    for (int i = 0; i < 4; ++i) d[i] = old[i] / 255.f;
    if (r[RS_ALPHABLEND]) {
        float a[4], b[4];
        factor(a, r[RS_SRCBLEND], c, d);
        factor(b, r[RS_SRCBLEND] == 12 ? 6 : r[RS_SRCBLEND] == 13 ? 5 : r[RS_DESTBLEND], c, d);
        for (int i = 0; i < 4; ++i) {
            float m = c[i] * a[i], n = d[i] * b[i];
            switch (r[RS_BLENDOP]) {
            case 2: c[i] = m - n; break; case 3: c[i] = n - m; break; case 4: c[i] = fminf(c[i], d[i]); break;
            case 5: c[i] = fmaxf(c[i], d[i]); break; default: c[i] = m + n;
            }
        }
    }
    uint32_t v[4];
    for (int i = 0; i < 4; ++i) v[i] = (uint32_t)((mask >> i & 1 ? clamp(c[i]) : d[i]) * 255 + .5f);
    if (g->color_format == F_R5G6B5) { uint16_t q = (uint16_t)(v[0] >> 3 << 11 | v[1] >> 2 << 5 | v[2] >> 3); memcpy(p, &q, 2); }
    else { p[0] = (uint8_t)v[2]; p[1] = (uint8_t)v[1]; p[2] = (uint8_t)v[0]; p[3] = (uint8_t)v[3]; }
    ++count.pixels;
}

/* The depth of the level's own solid surfaces alone: what a test ahead of drawing could use as cover. */
#define COVER_ROW 1024
static float cover[COVER_ROW * 1024];
static int covering;
static void cover_clear(void) { for (uint32_t i = 0; i < COVER_ROW * 1024; ++i) cover[i] = 1; }
static void pixel(const target *g, int x, int y, const float *f, const float *dx, const float *dy, float w)
{
    const d3d_state *s = g->s;
    const uint32_t *r = s->render;
    vertex v;
    float *o = (float *)&v, values[6][4];
    shader_sampler samplers[D3D_STAGES];
    for (uint32_t i = 4; i < VERTEX_FLOATS; ++i) o[i] = f[i] * w;
    float z = clamp(f[2] - g->bias);

    /* alpha and color first: the alpha test decides about depth */
    for (int i = 0; i < 4; ++i) { values[0][i] = values[1][i] = clamp(v.color[0][i]); values[3][i] = g->factor[i]; values[4][i] = clamp(v.color[1][i]); values[5][i] = 0; }
    for (uint32_t n = 0; n < g->stages; ++n) {
        const uint32_t *t = s->stage[n];
        float *texel = values[2];
        samplers[n] = (shader_sampler){s->texture[n], t, 0};
        texel[0] = texel[1] = texel[2] = 0; texel[3] = 1;
        const d3d_texture *texture = s->texture[n];
        if (texture) {
            const float *c = v.coordinate[n];
            float q = c[3] != 0 ? 1 / c[3] : 1, at[4] = {c[0] * q, c[1] * q, c[2] * q, 1}, slope[2] = {0, 0};
            for (int axis = 0; axis < 2; ++axis) {
                const float *step = axis ? dy : dx;
                float sum = 0, W = 1 / w + step[3];
                for (int k = 0; k < (texture->faces == 6 ? 3 : 2); ++k) {
                    uint32_t j = (uint32_t)(v.coordinate[n] - o) + (uint32_t)k, j3 = (uint32_t)(v.coordinate[n] - o) + 3;
                    float cw = (f[j3] + step[j3]) / W, moved = (f[j] + step[j]) / W / (cw != 0 ? cw : 1);
                    float change = (moved - at[k]) * (float)(k == 1 ? texture->height : texture->width) * (texture->faces == 6 ? .5f : 1.f);
                    sum += change * change;
                }
                slope[axis] = sqrtf(sum);
            }
            samplers[n].rho = slope[0] > slope[1] ? slope[0] : slope[1];
            sample(texel, texture, at, samplers[n].rho, t);
        }
        float a[4], b[4], c[4], out[4], aa[4], ab[4], ac[4];
        argument(a, t[TS_COLORARG1], values); argument(b, t[TS_COLORARG2], values); argument(c, t[TS_COLORARG0], values);
        argument(aa, t[TS_ALPHAARG1], values); argument(ab, t[TS_ALPHAARG2], values); argument(ac, t[TS_ALPHAARG0], values);
        if (t[TS_COLOROP] == 24) {
            float sum = 0;
            for (int i = 0; i < 3; ++i) sum += 4 * (a[i] - .5f) * (b[i] - .5f);
            for (int i = 0; i < 4; ++i) out[i] = clamp(sum);
        } else {
            for (int i = 0; i < 3; ++i) out[i] = clamp(operate(t[TS_COLOROP], a[i], b[i], c[i], a[3], values));
            out[3] = t[TS_ALPHAOP] == 1 ? values[1][3] : clamp(operate(t[TS_ALPHAOP], aa[3], ab[3], ac[3], aa[3], values));
        }
        memcpy(values[t[TS_RESULT] == 5 ? 5 : 1], out, 16);
    }
    float *c = values[1];
    if (r[RS_ALPHATEST] && !compare(r[RS_ALPHAFUNC], (uint32_t)(clamp(c[3]) * 255 + .5f), r[RS_ALPHAREF] & 255)) { check_pixel(&v, samplers, NULL); return; }

    if (g->depth && (r[RS_ZENABLE] || r[RS_STENCIL])) {
        uint32_t stored, old_z, new_z, stencil = 0, wide = g->depth_format != F_D16;
        uint8_t *p = g->depth + (uint32_t)y * g->depth_row + (uint32_t)x * (wide ? 4 : 2);
        if (wide) { memcpy(&stored, p, 4); old_z = stored >> 8; stencil = stored & 255; new_z = (uint32_t)((double)z * 16777215 + .5); }
        else { uint16_t q; memcpy(&q, p, 2); old_z = q; new_z = (uint32_t)(z * 65535 + .5f); }
        int pass = !r[RS_ZENABLE] || compare(r[RS_ZFUNC], new_z, old_z), stencil_on = r[RS_STENCIL] && g->depth_format == F_D24S8, shown = pass;
        uint32_t next = stencil;
        if (stencil_on) {
            uint32_t reference = r[RS_STENCILREF] & 255, mask = r[RS_STENCILMASK];
            int ok = compare(r[RS_STENCILFUNC], reference & mask, stencil & mask);
            next = stencil_step(r[!ok ? RS_STENCILFAIL : !pass ? RS_STENCILZFAIL : RS_STENCILPASS], stencil, reference);
            next = (next & r[RS_STENCILWRITE] & 255) | (stencil & ~r[RS_STENCILWRITE]);
            shown = ok && pass;
        }
        uint32_t depth = shown && r[RS_ZENABLE] && r[RS_ZWRITE] ? new_z : old_z;
        if (covering && r[RS_ZENABLE] && r[RS_ZWRITE] && x < COVER_ROW && y < 1024) {
            const float z = (float)(new_z / (wide ? 16777215. : 65535.));
            if (z < cover[y * COVER_ROW + x]) cover[y * COVER_ROW + x] = z;
        }
        if (wide) { stored = depth << 8 | next; memcpy(p, &stored, 4); }
        else { uint16_t q = (uint16_t)depth; memcpy(p, &q, 2); }
        if (!shown) return;
    }
    if (r[RS_SPECULAR]) for (int i = 0; i < 3; ++i) c[i] = clamp(c[i] + values[4][i]);
    if (r[RS_FOG]) {
        float k = r[RS_FOGTABLE] ? fog_at(r, r[RS_FOGTABLE], w) : clamp(v.fog);
        for (int i = 0; i < 3; ++i) c[i] = c[i] * k + g->fog[i] * (1 - k);
    }
    check_pixel(&v, samplers, c);
    static int px = -2, py;                 /* P2_PIXEL="X,Y": what is drawn at this pixel, in its order */
    if (px == -2 && (!getenv("P2_PIXEL") || sscanf(getenv("P2_PIXEL"), "%d,%d", &px, &py) != 2)) px = -1;
    if (x == px && y == py) host_log("PIXEL depth %.1f color %.3f %.3f %.3f alpha %.3f, blend %u %u %u, writes %u, lighting %u, stages %u, textures %p %p %p, second %.3f %.3f %.3f, fog from %.0f to %.0f\n", (double)(1 / f[3]), (double)c[0], (double)c[1],
        (double)c[2], (double)c[3], (unsigned)r[RS_ALPHABLEND], (unsigned)r[RS_SRCBLEND], (unsigned)r[RS_DESTBLEND], (unsigned)r[RS_ZWRITE], (unsigned)r[RS_LIGHTING], (unsigned)g->stages, (const void *)g->s->texture[0],
        (const void *)g->s->texture[1], (const void *)g->s->texture[2], (double)r[RS_FACTOR], (double)g->fog[0], (double)v.color[0][3], (double)*(const float *)(const void *)&r[RS_FOGSTART], (double)*(const float *)(const void *)&r[RS_FOGEND]);
    write_pixel(g, x, y, c);
}

static void triangle(const target *g, const vertex *a, const vertex *b, const vertex *c)
{
    const d3d_state *s = g->s;
    const vertex *in[3] = {a, b, c};
    float q[3][VERTEX_FLOATS];
    for (int i = 0; i < 3; ++i) {
        const float *f = (const float *)in[i];
        float w = 1 / f[3];
        q[i][0] = (float)s->viewport.x + (f[0] * w + 1) / 2 * (float)s->viewport.width;
        q[i][1] = (float)s->viewport.y + (1 - f[1] * w) / 2 * (float)s->viewport.height;
        q[i][2] = s->viewport.near + f[2] * w * (s->viewport.far - s->viewport.near);
        q[i][3] = w;
        for (uint32_t j = 4; j < VERTEX_FLOATS; ++j) q[i][j] = f[j] * w;
    }
    if (s->render[RS_SHADEMODE] == 1)                                        /* flat: the first vertex' colors */
        for (int i = 1; i < 3; ++i) for (uint32_t j = 4; j < 12; ++j) q[i][j] = ((const float *)a)[j] * q[i][3];
    double x0 = q[0][0], y0 = q[0][1], x1 = q[1][0], y1 = q[1][1], x2 = q[2][0], y2 = q[2][1];
    double area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
    if (!(fabs(area) > 1e-9) || (s->render[RS_CULL] == 3 && area < 0) || (s->render[RS_CULL] == 2 && area > 0)) return;
    ++count.kept;
    double fl = fmin(x0, fmin(x1, x2)), fr = fmax(x0, fmax(x1, x2)), ft = fmin(y0, fmin(y1, y2)), fb = fmax(y0, fmax(y1, y2));
    if (fr < g->left || fl > g->right || fb < g->top || ft > g->bottom) return;
    int left = fl < g->left ? g->left : (int)ceil(fl), right = fr > g->right - 1 ? g->right - 1 : (int)floor(fr);
    int top = ft < g->top ? g->top : (int)ceil(ft), bottom = fb > g->bottom - 1 ? g->bottom - 1 : (int)floor(fb);

    double sign = area > 0 ? 1 : -1;
    const double ex[3] = {x1, x2, x0}, ey[3] = {y1, y2, y0}, gx[3] = {x2, x0, x1}, gy[3] = {y2, y0, y1};
    double A[3], B[3];
    int edge[3];
    for (int i = 0; i < 3; ++i) {                                            /* weight of corner i: across its opposite side */
        A[i] = -(gy[i] - ey[i]) * sign; B[i] = (gx[i] - ex[i]) * sign;
        edge[i] = A[i] > 0 || (A[i] == 0 && B[i] > 0);                       /* a top or left side keeps its pixels */
    }
    float dx[VERTEX_FLOATS], dy[VERTEX_FLOATS], f[VERTEX_FLOATS];
    double scale = 1 / fabs(area);
    for (uint32_t j = 0; j < VERTEX_FLOATS; ++j) {
        dx[j] = (float)((A[0] * q[0][j] + A[1] * q[1][j] + A[2] * q[2][j]) * scale);
        dy[j] = (float)((B[0] * q[0][j] + B[1] * q[1][j] + B[2] * q[2][j]) * scale);
    }
    uint32_t used = 12 + 4 * g->stages;
    for (int y = top; y <= bottom; ++y) for (int x = left; x <= right; ++x) {
        double e[3];
        int in_side = 1;
        for (int i = 0; i < 3 && in_side; ++i) {
            e[i] = A[i] * (x - ex[i]) + B[i] * (y - ey[i]);
            in_side = e[i] > 0 || (e[i] == 0 && edge[i]);
        }
        if (!in_side) continue;
        double k0 = e[0] * scale, k1 = e[1] * scale, k2 = e[2] * scale;
        for (uint32_t j = 2; j < used; ++j) f[j] = (float)(k0 * q[0][j] + k1 * q[1][j] + k2 * q[2][j]);
        for (uint32_t j = used; j < VERTEX_FLOATS - 2; ++j) f[j] = 0;
        for (uint32_t j = VERTEX_FLOATS - 2; j < VERTEX_FLOATS; ++j) f[j] = (float)(k0 * q[0][j] + k1 * q[1][j] + k2 * q[2][j]);
        pixel(g, x, y, f, dx, dy, 1 / f[3]);
    }
}

static void clip_and_draw(const target *g, const vertex *a, const vertex *b, const vertex *c)
{
    vertex polygon[2][8];
    int n = 3;
    polygon[0][0] = *a; polygon[0][1] = *b; polygon[0][2] = *c;
    for (int plane = 0; plane < 3; ++plane) {                                /* w, near, far */
        vertex *from = polygon[plane & 1], *to = polygon[~plane & 1];
        int m = 0;
        for (int i = 0; i < n; ++i) {
            const vertex *p = &from[i], *q = &from[(i + 1) % n];
#define SIDE(v) (plane == 0 ? (v)->position[3] - 1e-5f : plane == 1 ? (v)->position[2] : (v)->position[3] - (v)->position[2])
            float u = SIDE(p), v = SIDE(q);
#undef SIDE
            if (u >= 0) to[m++] = *p;
            if ((u >= 0) != (v >= 0)) {
                float k = u / (u - v);
                for (uint32_t j = 0; j < VERTEX_FLOATS; ++j) ((float *)&to[m])[j] = ((const float *)p)[j] + k * (((const float *)q)[j] - ((const float *)p)[j]);
                ++m;
            }
        }
        if ((n = m) < 3) return;
    }
    for (int i = 1; i + 1 < n; ++i) triangle(g, &polygon[1][0], &polygon[1][i], &polygon[1][i + 1]);
}

static int open_target(target *g, const d3d_state *s)
{
    const d3d_surface *t = s->target, *z = s->depth;
    int width = (int)d3d_level(t->texture->width, t->level), height = (int)d3d_level(t->texture->height, t->level);
    memset(g, 0, sizeof *g);
    g->s = s;
    g->color_format = t->o.format;
    if (g->color_format != F_X8R8G8B8 && g->color_format != F_A8R8G8B8 && g->color_format != F_R5G6B5) return 0;
    g->color = t->texture->data + t->face * t->texture->size + t->texture->offset[t->level];
    g->color_row = d3d_row(g->color_format, (uint32_t)width);
    if (z && (int)z->texture->width >= width && (int)z->texture->height >= height) {
        g->depth = z->texture->data; g->depth_format = z->o.format; g->depth_row = d3d_row(z->o.format, z->texture->width);
    }
    g->left = (int)s->viewport.x; g->top = (int)s->viewport.y;
    g->right = g->left + (int)s->viewport.width; g->bottom = g->top + (int)s->viewport.height;
    if (g->right > width) g->right = width;
    if (g->bottom > height) g->bottom = height;
    g->stages = stages_of(s);
    color_of(g->factor, s->render[RS_FACTOR]);
    color_of(g->fog, s->render[RS_FOGCOLOR]);
    g->bias = (float)s->render[RS_ZBIAS] * 1e-5f;
    ++t->texture->version;
    return 1;
}

/* ---- what is drawn for nothing: draws whose rectangle on the screen lies wholly behind the depth buffer once the scene is done. All that was drawn
 * counts as cover, so this is the most that a test ahead of drawing could save. A draw's own pixels are never nearer than its nearest corner, and so do not hide it. */
static struct { int left, top, right, bottom, near; float z; uint32_t triangles, own_place; const uint8_t *depth; } spans[4096];
static uint32_t span_count;
static target last_target;                  /* of the last draw */
static void span_note(const target *g, const d3d_state *s, const d3d_draw *d, const prepared *p, uint32_t corners)
{
    if (!g->depth || !s->render[RS_ZENABLE] || s->layout.transformed || span_count == 4096) return;
    float left = 1e9f, right = -1e9f, top = 1e9f, bottom = -1e9f, z = 1e9f;
    int near = 0;
    for (uint32_t i = 0; i < corners; ++i) {
        uint32_t index = d->first + i;
        if (d->index) index = d->index_size == 4 ? ((const uint32_t *)d->index)[index] : ((const uint16_t *)d->index)[index];
        vertex v;
        make_vertex(&v, s, d, p, index);
        const float *f = v.position;
        if (f[3] < 1e-5f || f[2] < 0) { near = 1; continue; }
        const float x = (float)s->viewport.x + (f[0] / f[3] + 1) / 2 * (float)s->viewport.width, y = (float)s->viewport.y + (1 - f[1] / f[3]) / 2 * (float)s->viewport.height;
        left = fminf(left, x); right = fmaxf(right, x); top = fminf(top, y); bottom = fmaxf(bottom, y);
        z = fminf(z, s->viewport.near + f[2] / f[3] * (s->viewport.far - s->viewport.near));
    }
    uint32_t moved = 0;
    for (int i = 0; i < 16; ++i) moved |= fabsf(s->world[i] - (i % 5 ? 0.f : 1.f)) > 1e-4f;
#define WITHIN(v, low, high) ((v) < (float)(low) ? (low) : (v) > (float)(high) ? (high) : (int)(v))
    spans[span_count].left = WITHIN(floorf(left), g->left, g->right); spans[span_count].right = WITHIN(ceilf(right), g->left - 1, g->right - 1);
    spans[span_count].top = WITHIN(floorf(top), g->top, g->bottom); spans[span_count].bottom = WITHIN(ceilf(bottom), g->top - 1, g->bottom - 1);
    spans[span_count].near = near; spans[span_count].z = z; spans[span_count].triangles = d->count; spans[span_count].own_place = moved; spans[span_count++].depth = g->depth;
}
static void spans_judge(const target *g)
{
    static const char *const names[2] = {"in the level's place", "with a place of its own"};
    uint32_t by_level[2][2] = {{0}};
    uint32_t n[2][4][2] = {{{0}}};                  /* kind, answer, draws and triangles */
    if (!g->depth) return;
    uint32_t left_over = 0;
    for (uint32_t i = 0; i < span_count; ++i) {
        if (spans[i].depth != g->depth) { spans[left_over++] = spans[i]; continue; }
        int answer = spans[i].near ? 1 : spans[i].left > spans[i].right || spans[i].top > spans[i].bottom ? 2 : 3;      /* 0 shown, 1 reaches the eye, 2 outside, 3 hidden */
        for (int y = spans[i].top; answer == 3 && y <= spans[i].bottom; ++y) for (int x = spans[i].left; x <= spans[i].right; ++x) {
            uint32_t v = 0;
            const uint32_t wide = g->depth_format != F_D16;
            memcpy(&v, g->depth + (uint32_t)y * g->depth_row + (uint32_t)x * (wide ? 4 : 2), wide ? 4 : 2);
            const double held = wide ? (v >> 8) / 16777215. : v / 65535.;
            if (held >= spans[i].z - 1e-6) { answer = 0; break; }
        }
        int behind = answer == 3;
        for (int y = spans[i].top; behind && y <= spans[i].bottom; ++y) for (int x = spans[i].left; x <= spans[i].right; ++x)
            if (cover[y * COVER_ROW + x] >= spans[i].z - 1e-6f) { behind = 0; break; }
        by_level[spans[i].own_place][0] += (uint32_t)behind; by_level[spans[i].own_place][1] += behind ? spans[i].triangles : 0;
        ++n[spans[i].own_place][answer][0]; n[spans[i].own_place][answer][1] += spans[i].triangles;
    }
    for (int k = 0; k < 2 && span_count > left_over; ++k)
        fprintf(stderr, "HIDDEN %s, %s: shown %u draws %u triangles, reaching the eye %u %u, outside the view %u %u, wholly hidden %u %u, by the level alone %u %u\n", shot_name, names[k], (unsigned)n[k][0][0], (unsigned)n[k][0][1],
                (unsigned)n[k][1][0], (unsigned)n[k][1][1], (unsigned)n[k][2][0], (unsigned)n[k][2][1], (unsigned)n[k][3][0], (unsigned)n[k][3][1], (unsigned)by_level[k][0], (unsigned)by_level[k][1]);
    span_count = left_over;
    cover_clear();
}

void gpu_draw(const d3d_state *s, const d3d_draw *d)
{
    ++count.draws;
    if (d->primitive >= 4) count.triangles += d->count;
    static int only_keys = -1;                                              /* every frame, without its pixels */
    if (only_keys < 0) only_keys = getenv("P2_KEYS") != NULL;
    if (only_keys && d->primitive >= 4) check_draw(s);
    if (wanted != 2 || d->primitive < 4 || only_keys) return;
    note_kind(s, d->count);
    check_draw(s);
    target g;
    if (!open_target(&g, s)) return;
    prepared p = {.stages = g.stages};
    concatenate(p.world_view, s->world, s->view);
    concatenate(p.view_projection, p.world_view, s->projection);
    uint32_t corners = d->primitive == 4 ? 3 * d->count : d->count + 2;
    span_note(&g, s, d, &p, corners);
    last_target = g;
    covering = span_count && !spans[span_count - 1].own_place && !s->render[RS_ALPHATEST] && !s->render[RS_ALPHABLEND] && !s->layout.transformed;
    uint32_t held[64], next = 0;                                             /* vertices made last, by index */
    static vertex made[64];
    memset(held, 0xFF, sizeof held);
    const vertex *corner[3] = {0};
    vertex first, copy[3];
    for (uint32_t i = 0; i < corners; ++i) {
        uint32_t index = d->first + i, k;
        if (d->index) index = d->index_size == 4 ? ((const uint32_t *)d->index)[index] : ((const uint16_t *)d->index)[index];
        for (k = 0; k < 64 && held[k] != index; ++k);
        if (k == 64) { k = next++ % 64; held[k] = index; make_vertex(&made[k], s, d, &p, index); }
        uint32_t place = d->primitive == 4 ? i % 3 : i < 2 ? i : 2;
        copy[place] = made[k];
        if (!i) first = made[k];
        if (d->primitive == 4 ? i % 3 != 2 : i < 2) continue;
        corner[0] = d->primitive == 6 ? &first : &copy[0]; corner[1] = &copy[1]; corner[2] = &copy[2];
        if (d->primitive == 5 && i & 1) clip_and_draw(&g, corner[1], corner[0], corner[2]);
        else clip_and_draw(&g, corner[0], corner[1], corner[2]);
        if (d->primitive != 4) { copy[0] = copy[1]; copy[1] = copy[2]; }
    }
}

void gpu_clear(const d3d_state *s, uint32_t rect_count, const int32_t *rects, uint32_t flags, uint32_t color, float z, uint32_t stencil)
{
    ++count.clears;
    if (wanted != 2) return;
    target g;
    if (!open_target(&g, s)) return;
    if (flags & 2) spans_judge(&g);
    const int32_t all[4] = {g.left, g.top, g.right, g.bottom};
    for (uint32_t n = 0; n < (rect_count ? rect_count : 1); ++n) {
        const int32_t *r = rect_count ? rects + 4 * n : all;
        for (int y = r[1] > g.top ? r[1] : g.top; y < r[3] && y < g.bottom; ++y)
            for (int x = r[0] > g.left ? r[0] : g.left; x < r[2] && x < g.right; ++x) {
                if (flags & 1) {
                    uint8_t *p = g.color + (uint32_t)y * g.color_row;
                    if (g.color_format == F_R5G6B5) {
                        uint16_t q = (uint16_t)((color >> 19 & 31) << 11 | (color >> 10 & 63) << 5 | (color >> 3 & 31));
                        memcpy(p + 2 * x, &q, 2);
                    } else memcpy(p + 4 * x, &color, 4);
                }
                if (!g.depth || !(flags & 6)) continue;
                if (g.depth_format == F_D16) {
                    uint16_t q = (uint16_t)(z * 65535 + .5f);
                    if (flags & 2) memcpy(g.depth + (uint32_t)y * g.depth_row + 2 * x, &q, 2);
                } else {
                    uint8_t *p = g.depth + (uint32_t)y * g.depth_row + 4 * x;
                    uint32_t v;
                    memcpy(&v, p, 4);
                    if (flags & 2) v = (v & 255) | (uint32_t)((double)z * 16777215 + .5) << 8;
                    if (flags & 4) v = (v & ~255u) | (stencil & 255);
                    memcpy(p, &v, 4);
                }
            }
    }
}

static void write_picture(const d3d_surface *back)
{
    const d3d_texture *t = back->texture;
    char path[400];
    const char *folder = getenv("P2_SHOTS");
    snprintf(path, sizeof path, "%s/%s.ppm", folder ? folder : ".", shot_name);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "SHOT cannot write %s\n", path); return; }
    fprintf(f, "P6\n%u %u\n255\n", (unsigned)t->width, (unsigned)t->height);
    const uint8_t *p = pixels_of(t, 0, 0);
    for (uint32_t i = 0; i < t->width * t->height; ++i) fwrite(p + 4 * i, 1, 3, f);
    fclose(f);
}

void gpu_present(const d3d_surface *back)
{
    static uint64_t began;
    ++soft3d_frames;
    if (wanted == 2) {
        fprintf(stderr, "SHOT %s: frame %u, draws %u, triangles %u (%u facing), clears %u, pixels written %u, %u ms\n", shot_name, (unsigned)soft3d_frames,
                (unsigned)count.draws, (unsigned)count.triangles, (unsigned)count.kept, (unsigned)count.clears, (unsigned)count.pixels,
                (unsigned)((host_ticks_us() - began) / 1000));
        fprintf(stderr, "SHOT memory: textures %u KB, targets %u KB, buffers %u KB, at most %u KB together\n", (unsigned)(d3d_texture_bytes >> 10),
                (unsigned)(d3d_target_bytes >> 10), (unsigned)(d3d_buffer_bytes >> 10), (unsigned)(d3d_most_bytes >> 10));
        spans_judge(&last_target);
        span_count = 0;
        ++((d3d_surface *)(uintptr_t)back)->texture->version;
        write_picture(back);
        forget_textures();
        soft3d_report();
        check_report();
        kind_count = 0;
        memset(kinds, 0, sizeof kinds);
        wanted = 0;
    } else if (wanted == 1) { wanted = 2; began = host_ticks_us(); cover_clear(); }
    memset(&count, 0, sizeof count);
}
