/* What Direct3D 8 (d3d8.c) hands to whatever draws: soft3d.c for tests on a PC, a GXM renderer on the Vita.
 * Numbers are Direct3D's own; only those in use have names here. */
#ifndef P2_D3D8_H
#define P2_D3D8_H

#include <stdint.h>

#define D3D_STAGES 8
#define D3D_STREAMS 4
#define D3D_LIGHTS 64
#define D3D_SCREEN 0x40000000u               /* in `usage`: the surface that is shown */

enum { /* formats */
    F_A8R8G8B8 = 21, F_X8R8G8B8 = 22, F_R5G6B5 = 23, F_X1R5G5B5 = 24, F_A1R5G5B5 = 25, F_A4R4G4B4 = 26, F_A8 = 28,
    F_L8 = 50, F_A8L8 = 51, F_D16 = 80, F_D24S8 = 75, F_D24X8 = 77, F_INDEX16 = 101, F_INDEX32 = 102,
    F_DXT1 = 0x31545844, F_DXT3 = 0x33545844, F_DXT5 = 0x35545844
};
enum { /* render states */
    RS_ZENABLE = 7, RS_FILLMODE = 8, RS_SHADEMODE = 9, RS_ZWRITE = 14, RS_ALPHATEST = 15, RS_SRCBLEND = 19, RS_DESTBLEND = 20,
    RS_CULL = 22, RS_ZFUNC = 23, RS_ALPHAREF = 24, RS_ALPHAFUNC = 25, RS_ALPHABLEND = 27, RS_FOG = 28, RS_SPECULAR = 29,
    RS_FOGCOLOR = 34, RS_FOGTABLE = 35, RS_FOGSTART = 36, RS_FOGEND = 37, RS_FOGDENSITY = 38, RS_ZBIAS = 47,
    RS_RANGEFOG = 48, RS_STENCIL = 52, RS_STENCILFAIL, RS_STENCILZFAIL, RS_STENCILPASS, RS_STENCILFUNC, RS_STENCILREF,
    RS_STENCILMASK, RS_STENCILWRITE, RS_FACTOR = 60, RS_LIGHTING = 137, RS_AMBIENT = 139, RS_FOGVERTEX = 140,
    RS_COLORVERTEX = 141, RS_LOCALVIEWER = 142, RS_NORMALIZE = 143, RS_DIFFUSESOURCE = 145, RS_SPECULARSOURCE = 146,
    RS_AMBIENTSOURCE = 147, RS_EMISSIVESOURCE = 148, RS_COLORWRITE = 168, RS_BLENDOP = 171
};
enum { /* texture stage states */
    TS_COLOROP = 1, TS_COLORARG1, TS_COLORARG2, TS_ALPHAOP, TS_ALPHAARG1, TS_ALPHAARG2, TS_TEXCOORD = 11, TS_ADDRESSU = 13,
    TS_ADDRESSV, TS_BORDER, TS_MAGFILTER, TS_MINFILTER, TS_MIPFILTER, TS_LODBIAS, TS_MAXMIP, TS_ANISOTROPY,
    TS_TRANSFORM = 24, TS_ADDRESSW, TS_COLORARG0, TS_ALPHAARG0, TS_RESULT
};
enum { VT_FLOAT1, VT_FLOAT2, VT_FLOAT3, VT_FLOAT4, VT_COLOR, VT_UBYTE4, VT_SHORT2, VT_SHORT4 };
enum { VR_POSITION = 0, VR_NORMAL = 3, VR_DIFFUSE = 5, VR_SPECULAR = 6, VR_TEXCOORD = 7, VR_COUNT = 15 };

typedef struct {
    uint32_t table, references, bound;      /* bound: held by the device, as Direct3D counts apart */
    uint32_t kind;                          /* the resource type: 1 surface, 3 texture, 5 cube, 6 vertices, 7 indices */
    uint32_t format, usage, pool;
} d3d_object;

typedef struct {
    d3d_object o;
    uint32_t width, height, levels, faces, size;
    uint32_t version;                       /* counts changes */
    uint8_t *data;                          /* all levels of face 0, then of face 1 ...; may be NULL when the renderer has it */
    void *gpu;                              /* the renderer's own */
    uint32_t offset[13];                    /* of each level inside a face */
} d3d_texture;

typedef struct {
    d3d_object o;
    d3d_texture *texture;                   /* a surface is a level of a texture; one on its own has a private one */
    uint32_t face, level, owns;
} d3d_surface;

typedef struct { d3d_object o; uint32_t length, stride_fvf, version; uint8_t *data; void *gpu; } d3d_buffer;

typedef struct { uint8_t stream, type, offset, present; } d3d_element;
typedef struct { d3d_element element[VR_COUNT]; uint32_t transformed; } d3d_layout;

typedef struct { uint32_t type; float diffuse[4], specular[4], ambient[4], position[3], direction[3], range, falloff,
                 attenuation[3], theta, phi; } d3d_light;
typedef struct { float diffuse[4], ambient[4], specular[4], emissive[4], power; } d3d_material;

typedef struct {
    uint32_t render[256], stage[D3D_STAGES][32];
    d3d_texture *texture[D3D_STAGES];
    float view[16], projection[16], world[16], texture_matrix[D3D_STAGES][16];
    d3d_layout layout;
    struct { d3d_buffer *buffer; uint32_t stride; } stream[D3D_STREAMS];
    d3d_buffer *indices;
    uint32_t base_vertex;
    struct { uint32_t x, y, width, height; float near, far; } viewport;
    d3d_material material;
    d3d_light light[D3D_LIGHTS];
    uint8_t light_on[D3D_LIGHTS];
    d3d_surface *target, *depth;
    /* Counts of changes, for a renderer that keeps what it made of the state. shaders: what shader_keys() looks at;
     * vertex, fragment: what the shaders' uniforms are made of; layout: how the vertices lie. */
    struct { uint32_t shaders, vertex, fragment, layout; } version;
} d3d_state;

/* The device's state, and what the methods that set it do, for draw_states.c. Objects come as guest addresses. */
extern d3d_state d3d8_state;
void d3d8_render_state(uint32_t which, uint32_t value);
void d3d8_stage_state(uint32_t stage, uint32_t which, uint32_t value);
void d3d8_transform(uint32_t which, const float *m);
void d3d8_texture(uint32_t stage, uint32_t texture);
void d3d8_light(uint32_t which, const void *light);
void d3d8_light_on(uint32_t which, uint32_t on);
void d3d8_vertex_shader(uint32_t handle);
void d3d8_stream(uint32_t which, uint32_t buffer, uint32_t stride);
void d3d8_indices(uint32_t buffer, uint32_t base);
/* For pictures of our own over the finished frame (corners.c): a texture from data, and triangles in pixels of the screen (960 x 544). */
typedef struct { float x, y, z, w; uint32_t color; float u, v; } d3d8_corner;
d3d_texture *d3d8_picture(uint32_t width, uint32_t height, uint32_t format, const uint8_t *data);
void d3d8_overlay(d3d_texture *picture, const d3d8_corner *corners, uint32_t triangles);

/* One draw. Vertices come from the streams, or from `vertices` when set; `index` is NULL for a plain run. */
typedef struct {
    uint32_t primitive, count;              /* Direct3D's type and number of primitives */
    uint32_t first;                         /* first vertex, or first index */
    const void *index;
    uint32_t index_size;
    const uint8_t *vertices;
    uint32_t stride;
    uint32_t low, used;                     /* with an index: the lowest, and how many from there on */
} d3d_draw;

uint32_t d3d_row(uint32_t format, uint32_t width);           /* bytes from one row (of blocks) to the next */
uint32_t d3d_rows(uint32_t format, uint32_t height);
static inline uint32_t d3d_level(uint32_t size, uint32_t level) { size >>= level; return size ? size : 1; }

/* Bytes in use: textures, surfaces to draw into, and buffers; the most of all together. */
extern uint32_t d3d_texture_bytes, d3d_target_bytes, d3d_buffer_bytes, d3d_most_bytes;

/* ---- the renderer */
/* Give a new resource memory; 0 when there is none. */
int gpu_texture_new(d3d_texture *t);
void gpu_texture_free(d3d_texture *t);
int gpu_buffer_new(d3d_buffer *b);
void gpu_buffer_free(d3d_buffer *b);
/* A level in Direct3D's order, to read and write until it is unlocked. Flags: 0x10 only read, 0x2000 forget what it has. */
uint8_t *gpu_texture_lock(d3d_texture *t, uint32_t face, uint32_t level, uint32_t flags);
void gpu_texture_unlock(d3d_texture *t, uint32_t face, uint32_t level);
extern int gpu_whole_levels;                /* who locks now writes all of a level, so the old pixels need not be read */
int gpu_texture_from_palette(const uint8_t *rows, const uint8_t *numbers, const uint32_t *palette, uint32_t width, uint32_t height);
void gpu_clear(const d3d_state *s, uint32_t count, const int32_t *rects, uint32_t flags, uint32_t color, float z, uint32_t stencil);
void gpu_draw(const d3d_state *s, const d3d_draw *d);
void gpu_count(int on, uint32_t which);     /* only with WORLD_TEST on the console: count the pixels that can be seen of what is drawn meanwhile */
uint32_t gpu_counted(uint32_t which);       /* once the chip is through with that picture; the count begins anew */
void gpu_present(const d3d_surface *back);

#endif
