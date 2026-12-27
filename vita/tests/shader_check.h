/* Lets the text of the Vita's shaders (vita/host/shaders.c) compile as C++, so that soft3d.c can run each one next to its
 * own arithmetic. tools/shader_check.py writes the C++ file that includes this. */
#pragma once
#include <math.h>
#include <stdint.h>

typedef float float2 __attribute__((ext_vector_type(2)));
typedef float float3 __attribute__((ext_vector_type(3)));
typedef float float4 __attribute__((ext_vector_type(4)));
typedef float half;
typedef float2 half2;
typedef float3 half3;
typedef float4 half4;

struct sampler2D { const void *texture; const uint32_t *stage; float rho; };
struct samplerCUBE : sampler2D {};
extern "C" void shader_sample(float *out, const void *texture, const float *at, float rho, const uint32_t *stage);
extern "C" int shader_killed;

static inline float2 make2(float x, float y) { float2 v = {x, y}; return v; }
static inline float3 make3(float x, float y, float z) { float3 v = {x, y, z}; return v; }
static inline float4 make4(float x, float y, float z, float w) { float4 v = {x, y, z, w}; return v; }
static inline float saturate(float x) { return x > 0 ? x < 1 ? x : 1 : 0; }
static inline float3 saturate(float3 v) { return make3(saturate(v.x), saturate(v.y), saturate(v.z)); }
static inline float4 saturate(float4 v) { return make4(saturate(v.x), saturate(v.y), saturate(v.z), saturate(v.w)); }
static inline float dot(float3 a, float3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline float dot(float4 a, float4 b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
static inline float3 normalize(float3 v) { return v / sqrtf(dot(v, v)); }
static inline float max(float a, float b) { return a > b ? a : b; }
static inline float4 sampled(const sampler2D &s, float x, float y, float z)
{
    float at[4] = {x, y, z, 1}, out[4];
    shader_sample(out, s.texture, at, s.rho, s.stage);
    return make4(out[0], out[1], out[2], out[3]);
}
static inline float4 tex2D(const sampler2D &s, float2 c) { return sampled(s, c.x, c.y, 0); }
static inline float4 tex2Dproj(const sampler2D &s, float3 c) { float q = c.z != 0 ? c.z : 1; return sampled(s, c.x / q, c.y / q, 0); }
static inline float4 texCUBE(const sampler2D &s, float3 c) { return sampled(s, c.x, c.y, c.z); }

#define abs fabsf
#define exp expf
#define pow powf
#define sqrt sqrtf
#define float2(...) make2(__VA_ARGS__)
#define float3(...) make3(__VA_ARGS__)
#define float4(...) make4(__VA_ARGS__)
#define half3(...) make3(__VA_ARGS__)
#define half4(...) make4(__VA_ARGS__)
#define IN(type, name) type name
#define FROM(type, name, place) type name
#define OUT(type, name, place) type &name
#define UNIFORMS(name, count) const float4 *name
#define SAMPLER(type, name, unit) const type &name
#define discard do { shader_killed = 1; return; } while (0)

struct shader_entry { uint32_t hash; void (*vertex)(const float (*)[4], const float4 *, float (*)[4]);
                      void (*fragment)(const float (*)[4], const float4 *, const sampler2D *, float *); };
