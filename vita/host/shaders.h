/* Direct3D's fixed functions as shaders. A key says all that changes a shader's text; everything else is a uniform.
 * The text is Cg for the Vita's compiler. It also compiles as C++ (vita/tests/shader_check.h), which is how it is
 * compared with soft3d.c on a PC. */
#ifndef P2_SHADERS_H
#define P2_SHADERS_H

#include "d3d8.h"

#define SHADER_LIGHTS 8
#define SHADER_DISSOLVES 4                  /* fog of a fragment_key: the vertex' alpha, and the pixels where it ends are left out (gxm.c) */
#define SHADER_TEXT 12000
#define SHADER_UNIFORMS 128                 /* most, in vectors of four */

typedef struct {
    uint8_t stages, transformed, lighting, fog, specular_lit;   /* fog: 0 none, 1 vertex' alpha, 2 linear, 3 exp, 4 exp2 */
    uint8_t range_fog, normalize, local_viewer;
    uint8_t has_normal, has_diffuse, has_specular;
    uint8_t source[4];                      /* of diffuse, ambient, specular, emissive: 0 material, 1 and 2 the vertex' colors */
    uint8_t light[SHADER_LIGHTS];           /* Direct3D's type, the highest first; 0: none */
    struct { uint8_t used, from, count, transform, projected, cube; } coordinate[D3D_STAGES];
                                            /* from: 0-7 the vertex' coordinates, 0x10 normal, 0x20 position, 0x30 reflection;
                                             * count: how many numbers the vertex has */
} vertex_key;

typedef struct {
    uint8_t stages, fog, specular, alpha_function;              /* alpha_function: 0 when there is no test; fog: as above, the last two as 2 and 3 */
    struct { uint8_t texture, projected, color, color0, color1, color2, alpha, alpha0, alpha1, alpha2, temporary; } stage[D3D_STAGES];
                                            /* texture: 0 none, 1 flat, 2 cube */
} fragment_key;

/* The keys for a draw with this state, zeroed where nothing depends on it, so that they compare as bytes. */
void shader_keys(vertex_key *v, fragment_key *f, const d3d_state *s);
/* Writes the text; returns its length, 0 when it did not fit or the state is not supported. */
int shader_vertex_text(char *out, const vertex_key *k);
int shader_fragment_text(char *out, const fragment_key *k);
/* Fill the uniform array of each shader (`v` and `f`); return how many vectors of four it has. */
int shader_vertex_uniforms(float (*out)[4], const vertex_key *k, const d3d_state *s);
int shader_fragment_uniforms(float (*out)[4], const fragment_key *k, const d3d_state *s);
/* In front of every text for the Vita's compiler, and the shaders that come from no key: even ones for vertices, odd ones for pixels. */
extern const char shader_preamble[];
extern const char *const shader_fixed[4];
uint32_t shader_hash(const void *data, uint32_t size);

#endif
