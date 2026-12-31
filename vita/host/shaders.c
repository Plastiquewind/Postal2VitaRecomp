/* Direct3D's fixed functions as shaders (shaders.h). The rules are those of vita/tests/soft3d.c, which is the reference. */
#include "shaders.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* ---- keys */
static int uses(uint32_t argument, uint32_t what) { return (argument & 15) == what; }
static int three(uint32_t operation) { return operation == 25 || operation == 26; }

static uint8_t light_type(const d3d_light *l) { return l->type == 3 ? 3 : l->type == 2 ? 2 : 1; }
/* The lights that are on, by type: their order changes nothing in the picture, but each order would be a shader of its own. */
static uint32_t lights_on(uint8_t which[SHADER_LIGHTS], const d3d_state *s)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < D3D_LIGHTS && n < SHADER_LIGHTS; ++i) {
        if (!s->light_on[i]) continue;
        const uint8_t type = light_type(&s->light[i]);
        uint32_t at = n++;
        for (; at && light_type(&s->light[which[at - 1]]) < type; --at) which[at] = which[at - 1];
        which[at] = (uint8_t)i;
    }
    return n;
}

void shader_keys(vertex_key *v, fragment_key *f, const d3d_state *s)
{
    const uint32_t *r = s->render;
    memset(v, 0, sizeof *v);
    memset(f, 0, sizeof *f);
    v->transformed = s->layout.transformed != 0;
    v->has_diffuse = s->layout.element[VR_DIFFUSE].present;
    v->has_specular = s->layout.element[VR_SPECULAR].present;
    f->specular = r[RS_SPECULAR] != 0;
    f->alpha_function = r[RS_ALPHATEST] && r[RS_ALPHAFUNC] >= 1 && r[RS_ALPHAFUNC] < 8 ? (uint8_t)r[RS_ALPHAFUNC] : 0;

    static const uint8_t fog_of[4] = {1, 3, 4, 2};                          /* Direct3D: exp, exp2, linear */
    if (r[RS_FOG]) {
        uint32_t table = r[RS_FOGTABLE] & 3, vertex = v->transformed ? 0 : r[RS_FOGVERTEX] & 3;
        f->fog = table == 1 ? 2 : table == 2 ? 3 : 1;
        v->fog = table ? (table == 3 ? 5 : 6) : fog_of[vertex];
        v->range_fog = !table && vertex && r[RS_RANGEFOG];
    }
    int need_normal = 0;
    if (r[RS_LIGHTING] && !v->transformed) {
        uint8_t which[SHADER_LIGHTS];
        const uint32_t n = lights_on(which, s);
        v->lighting = need_normal = 1;
        static const uint8_t source[4] = {RS_DIFFUSESOURCE, RS_AMBIENTSOURCE, RS_SPECULARSOURCE, RS_EMISSIVESOURCE};
        for (int i = 0; i < 4; ++i) v->source[i] = r[RS_COLORVERTEX] && (r[source[i]] == 1 || r[source[i]] == 2) ? (uint8_t)r[source[i]] : 0;
        for (uint32_t i = 0; i < n; ++i) v->light[i] = light_type(&s->light[which[i]]);
        v->specular_lit = f->specular;
        v->local_viewer = f->specular && r[RS_LOCALVIEWER];
    }

    for (uint32_t i = 0; i < D3D_STAGES && s->stage[i][TS_COLOROP] != 1; ++i) {
        const uint32_t *t = s->stage[i];
        uint32_t color = t[TS_COLOROP], alpha = t[TS_ALPHAOP], from = v->transformed ? 0 : t[TS_TEXCOORD] >> 16, transform = t[TS_TRANSFORM] & 7;
        f->stages = v->stages = (uint8_t)(i + 1);
        f->stage[i].color = (uint8_t)color; f->stage[i].alpha = (uint8_t)alpha;
        f->stage[i].color1 = color != 3 ? t[TS_COLORARG1] & 0x3F : 0;
        f->stage[i].color2 = color != 2 ? t[TS_COLORARG2] & 0x3F : 0;
        f->stage[i].color0 = three(color) ? t[TS_COLORARG0] & 0x3F : 0;
        if (alpha != 1 && color != 24) {
            f->stage[i].alpha1 = alpha != 3 ? t[TS_ALPHAARG1] & 0x1F : 0;
            f->stage[i].alpha2 = alpha != 2 ? t[TS_ALPHAARG2] & 0x1F : 0;
            f->stage[i].alpha0 = three(alpha) ? t[TS_ALPHAARG0] & 0x1F : 0;
        }
        f->stage[i].temporary = t[TS_RESULT] == 5;
        int sampled = uses(f->stage[i].color0, 2) || uses(f->stage[i].color1, 2) || uses(f->stage[i].color2, 2) || uses(f->stage[i].alpha0, 2) ||
                      uses(f->stage[i].alpha1, 2) || uses(f->stage[i].alpha2, 2) || color == 13 || color == 15 || alpha == 13 || alpha == 15;
        if (!sampled || !s->texture[i]) continue;
        f->stage[i].texture = s->texture[i]->faces == 6 ? 2 : 1;
        v->coordinate[i].used = 1;
        v->coordinate[i].cube = f->stage[i].texture == 2;
        f->stage[i].projected = (t[TS_TRANSFORM] & 0x100) && f->stage[i].texture == 1;
        v->coordinate[i].projected = f->stage[i].projected ? (uint8_t)(transform ? transform : 4) : 0;
        v->coordinate[i].transform = transform && !v->transformed;
        if (!from) {
            uint32_t set = t[TS_TEXCOORD] & 7;
            const d3d_element *e = &s->layout.element[VR_TEXCOORD + set];
            v->coordinate[i].from = (uint8_t)set;
            v->coordinate[i].count = e->present && e->type <= VT_FLOAT4 ? e->type + 1 : 0;
        } else {
            v->coordinate[i].from = (uint8_t)(from == 1 ? 0x10 : from == 3 ? 0x30 : 0x20);
            need_normal |= from != 2;
        }
    }
    v->has_normal = need_normal && !v->transformed && s->layout.element[VR_NORMAL].present;
    v->normalize = v->has_normal && r[RS_NORMALIZE];
    if (!f->specular && !v->lighting) {                                     /* is the second color looked at at all? */
        int used = v->fog == 1;
        for (uint32_t i = 0; i < f->stages; ++i)
            used |= uses(f->stage[i].color0, 4) || uses(f->stage[i].color1, 4) || uses(f->stage[i].color2, 4) || uses(f->stage[i].alpha0, 4) ||
                    uses(f->stage[i].alpha1, 4) || uses(f->stage[i].alpha2, 4);
        if (!used) v->has_specular = 0;
    }
}

uint32_t shader_hash(const void *data, uint32_t size)
{
    uint32_t hash = 2166136261u;
    for (uint32_t i = 0; i < size; ++i) hash = (hash ^ ((const uint8_t *)data)[i]) * 16777619u;
    return hash;
}

/* ---- where each uniform of the vertex shader is */
typedef struct { int view, fog, material, light[SHADER_LIGHTS], matrix[D3D_STAGES], count; } places;

static int needs_eye(const vertex_key *k)
{
    int need = k->lighting || (k->fog >= 2 && k->fog <= 4);
    for (uint32_t i = 0; i < k->stages; ++i) need |= k->coordinate[i].from >= 0x20;
    return need;
}
static places find_places(const vertex_key *k)
{
    static const uint8_t light_size[4] = {0, 5, 6, 4};
    places p = {.count = k->transformed ? 1 : 4};
    p.view = p.count;
    if (needs_eye(k) || k->has_normal) p.count += 3;
    p.fog = p.count;
    if (k->fog >= 2) ++p.count;
    p.material = p.count;
    if (k->lighting) p.count += 5;
    for (int i = 0; i < SHADER_LIGHTS; ++i) { p.light[i] = p.count; p.count += light_size[k->light[i]]; }
    for (uint32_t i = 0; i < k->stages; ++i) {
        p.matrix[i] = p.count;
        if (k->coordinate[i].transform) p.count += k->coordinate[i].cube || k->coordinate[i].projected ? 3 : 2;
    }
    return p;
}

/* ---- what the Vita's compiler gets */
const char shader_preamble[] =
    "#define IN(type, name) type name\n#define FROM(type, name, place) type name : place\n#define OUT(type, name, place) type out name : place\n"
    "#define UNIFORMS(name, count) uniform float4 name[count]\n#define SAMPLER(type, name, unit) uniform type name : unit\n"
    "#define tex2D h4tex2D\n#define tex2Dproj h4tex2Dproj\n#define texCUBE h4texCUBE\n";
/* Clearing: vertices, pixels; the picture onto the screen: vertices, pixels. */
const char *const shader_fixed[4] = {
    "void main(\n    IN(float3, aPosition),\n    OUT(float4, vPosition, POSITION))\n{\n"
    "    vPosition = float4(aPosition.x, aPosition.y, aPosition.z, 1.0f);\n}\n",
    "void main(\n    UNIFORMS(f, 1),\n    OUT(half4, oColor, COLOR))\n{\n    oColor = f[0];\n}\n",
    "void main(\n    IN(float3, aPosition),\n    IN(float2, aTex0),\n    OUT(float2, vTex0, TEXCOORD0),\n    OUT(float4, vPosition, POSITION))\n{\n"
    "    vPosition = float4(aPosition.x, aPosition.y, aPosition.z, 1.0f);\n    vTex0 = aTex0;\n}\n",
    "void main(\n    FROM(float2, vTex0, TEXCOORD0),\n    SAMPLER(sampler2D, s0, TEXUNIT0),\n    UNIFORMS(f, 1),\n    OUT(half4, oColor, COLOR))\n{\n"
    "    oColor = tex2D(s0, vTex0) * f[0];\n}\n"};

/* ---- text */
typedef struct { char *out; int at; } text;
static void add(text *t, const char *format, ...) __attribute__((format(printf, 2, 3)));
static void add(text *t, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    if (t->at < SHADER_TEXT) t->at += vsnprintf(t->out + t->at, (size_t)(SHADER_TEXT - t->at), format, arguments);
    va_end(arguments);
}

static void add_light(text *t, const vertex_key *k, int n, int at)
{
    int type = k->light[n];
    add(t, "    {\n");
    if (type == 3) add(t, "        float3 to = v[%d].xyz;\n        float fade = 1.0f;\n", at);
    else {
        add(t, "        float3 to = v[%d].xyz - eye;\n        float away = sqrt(dot(to, to));\n", at);
        add(t, "        to = to / max(away, 1e-20f);\n");
        add(t, "        float fade = away > v[%d].w ? 0.0f : 1.0f / (v[%d].x + away * (v[%d].y + away * v[%d].z));\n", at, at + 4, at + 4, at + 4);
    }
    if (type == 2) {                                                        /* dark outside the cone, even with a falloff of 0 */
        add(t, "        float cone = saturate((dot(v[%d].xyz, to) - v[%d].w) * v[%d].w);\n", at + 5, at + 1, at + 2);
        add(t, "        fade = cone > 0.0f ? fade * pow(cone, v[%d].w) : 0.0f;\n", at + 3);
    }
    add(t, "        float angle = dot(normal, to);\n");
    add(t, "        sum = sum + fade * (ambient.xyz * v[%d].xyz + max(angle, 0.0f) * diffuse.xyz * v[%d].xyz);\n", at + 2, at + 1);
    if (k->specular_lit) {
        add(t, "        float3 middle = normalize(to + %s);\n", k->local_viewer ? "normalize(-eye)" : "float3(0.0f, 0.0f, -1.0f)");
        add(t, "        float shiny = dot(normal, middle);\n");
        add(t, "        if (angle > 0.0f && shiny > 0.0f) shine = shine + fade * pow(shiny, power) * specular.xyz * v[%d].xyz;\n", at + 3);
    }
    add(t, "    }\n");
}

/* With many coordinates, a fog of its own and lights, the Vita's compiler ends with "fatal internal error". The fog then goes
 * with the first coordinate that is used: 1 + its stage, or 0. Both shaders must come to the same answer. */
#define FOG_WITH_COORDINATE(key, used_at) \
    uint32_t with = 0; \
    for (uint32_t i = 0; key->fog && key->stages >= 5 && i < key->stages && !with; ++i) if (used_at) with = i + 1

int shader_vertex_text(char *out, const vertex_key *k)
{
    text t = {out, 0};
    places p = find_places(k);
    if (p.count > SHADER_UNIFORMS) return 0;
    FOG_WITH_COORDINATE(k, k->coordinate[i].used);
    add(&t, "void main(\n    IN(%s, aPosition),\n", k->transformed ? "float4" : "float3");
    if (k->has_normal) add(&t, "    IN(float3, aNormal),\n");
    if (k->has_diffuse) add(&t, "    IN(float4, aColor0),\n");
    if (k->has_specular) add(&t, "    IN(float4, aColor1),\n");
    uint32_t sets = 0;
    static const char *const vectors[5] = {"", "float", "float2", "float3", "float4"};
    for (uint32_t i = 0; i < k->stages; ++i) {
        uint32_t set = k->coordinate[i].from;
        if (set > 7 || !k->coordinate[i].count || sets >> set & 1) continue;
        sets |= 1u << set;
        add(&t, "    IN(%s, aTex%u),\n", vectors[k->coordinate[i].count], (unsigned)set);
    }
    add(&t, "    UNIFORMS(v, %d),\n", p.count);
    if (k->fog && !with) add(&t, "    OUT(float, vFog, TEXCOORD8),\n");
    for (uint32_t i = 0; i < k->stages; ++i)
        if (k->coordinate[i].used)
            add(&t, "    OUT(%s, vTex%u, TEXCOORD%u),\n", vectors[2 + (k->coordinate[i].cube || k->coordinate[i].projected) + (with == i + 1)], (unsigned)i, (unsigned)i);
    add(&t, "    OUT(float4, vColor0, COLOR0),\n    OUT(float4, vColor1, COLOR1),\n    OUT(float4, vPosition, POSITION))\n{\n");

    if (k->transformed) {
        add(&t, "    float w = aPosition.w != 0.0f ? 1.0f / aPosition.w : 1.0f;\n"
                "    vPosition = float4((aPosition.x * v[0].x + v[0].z) * w, (aPosition.y * v[0].y + v[0].w) * w, aPosition.z * w, w);\n");
    } else {
        add(&t, "    float4 p = float4(aPosition.x, aPosition.y, aPosition.z, 1.0f);\n"
                "    vPosition = float4(dot(p, v[0]), dot(p, v[1]), dot(p, v[2]), dot(p, v[3]));\n");
    }
    if (needs_eye(k)) add(&t, "    float3 eye = float3(dot(p, v[%d]), dot(p, v[%d]), dot(p, v[%d]));\n", p.view, p.view + 1, p.view + 2);
    if (k->has_normal) {
        add(&t, "    float3 normal = float3(dot(aNormal, v[%d].xyz), dot(aNormal, v[%d].xyz), dot(aNormal, v[%d].xyz));\n", p.view, p.view + 1, p.view + 2);
        if (k->normalize) add(&t, "    normal = normalize(normal);\n");
    } else add(&t, "    float3 normal = float3(0.0f, 0.0f, 0.0f);\n");
    /* A color lies in memory as blue, green, red, alpha. */
    add(&t, "    float4 color0 = %s;\n", k->has_diffuse ? "aColor0.zyxw" : "float4(1.0f, 1.0f, 1.0f, 1.0f)");
    add(&t, "    float4 color1 = %s;\n", k->has_specular ? "aColor1.zyxw" : "float4(0.0f, 0.0f, 0.0f, 0.0f)");

    if (with) add(&t, "    float vFog;\n");
    if (k->fog == 1) add(&t, "    vFog = color1.w;\n");
    if (k->fog >= 2 && k->fog <= 4) add(&t, "    float depth = %s;\n", k->range_fog ? "sqrt(dot(eye, eye))" : "abs(eye.z)");
    if (k->fog == 2) add(&t, "    vFog = saturate(depth * v[%d].x + v[%d].y);\n", p.fog, p.fog);
    if (k->fog == 3) add(&t, "    vFog = exp(-depth * v[%d].x);\n", p.fog);
    if (k->fog == 4) add(&t, "    vFog = exp(-depth * v[%d].x * depth * v[%d].x);\n", p.fog, p.fog);
    if (k->fog == 5) add(&t, "    vFog = vPosition.w * v[%d].x + v[%d].y;\n", p.fog, p.fog);
    if (k->fog == 6) add(&t, "    vFog = vPosition.w * v[%d].x;\n", p.fog);

    if (k->lighting) {
        static const char *const names[4] = {"diffuse", "ambient", "specular", "emissive"};
        for (int i = 0; i < 4; ++i) {
            if (k->source[i]) add(&t, "    float4 %s = color%d;\n", names[i], k->source[i] - 1);
            else add(&t, "    float4 %s = v[%d];\n", names[i], p.material + i);
        }
        add(&t, "    float3 sum = emissive.xyz + ambient.xyz * v[%d].xyz;\n", p.material + 4);
        add(&t, "    float3 shine = float3(0.0f, 0.0f, 0.0f);\n");
        if (k->specular_lit) add(&t, "    float power = v[%d].w;\n", p.material + 4);
        for (int i = 0; i < SHADER_LIGHTS && k->light[i]; ++i) add_light(&t, k, i, p.light[i]);
        add(&t, "    vColor0 = saturate(float4(sum.x, sum.y, sum.z, diffuse.w));\n    vColor1 = saturate(float4(shine.x, shine.y, shine.z, specular.w));\n");
    } else add(&t, "    vColor0 = color0;\n    vColor1 = color1;\n");

    for (uint32_t i = 0; i < k->stages; ++i) {
        uint32_t from = k->coordinate[i].from, count = k->coordinate[i].count, q = k->coordinate[i].projected, cube = k->coordinate[i].cube;
        if (!k->coordinate[i].used) continue;
        const char *const wide = with == i + 1 ? "float4" : "float3", *const flat = with == i + 1 ? "float3" : "float2", *const fog = with == i + 1 ? ", vFog" : "";
        add(&t, "    {\n        float4 c = ");
        if (from >= 0x10) {
            if (from == 0x30) add(&t, "float4(0.0f, 0.0f, 0.0f, 1.0f);\n        float3 look = normalize(eye);\n        look = look - 2.0f * dot(look, normal) * normal;\n"
                                      "        c = float4(look.x, look.y, look.z, 1.0f);\n");
            else { const char *n = from == 0x10 ? "normal" : "eye"; add(&t, "float4(%s.x, %s.y, %s.z, 1.0f);\n", n, n, n); }
        } else if (count == 1) add(&t, "float4(aTex%u, 1.0f, 0.0f, 0.0f);\n", (unsigned)from);
        else if (count == 2) add(&t, "float4(aTex%u.x, aTex%u.y, 1.0f, 0.0f);\n", (unsigned)from, (unsigned)from);
        else if (count == 3) add(&t, "float4(aTex%u.x, aTex%u.y, aTex%u.z, 1.0f);\n", (unsigned)from, (unsigned)from, (unsigned)from);
        else if (count == 4) add(&t, "aTex%u;\n", (unsigned)from);
        else add(&t, "float4(0.0f, 0.0f, 0.0f, 0.0f);\n");
        if (k->coordinate[i].transform) {
            int m = p.matrix[i];
            if (cube || q) add(&t, "        vTex%u = %s(dot(c, v[%d]), dot(c, v[%d]), dot(c, v[%d])%s);\n", (unsigned)i, wide, m, m + 1, m + 2, fog);
            else add(&t, "        vTex%u = %s(dot(c, v[%d]), dot(c, v[%d])%s);\n", (unsigned)i, flat, m, m + 1, fog);
        } else if (cube || q) add(&t, "        vTex%u = %s(c.x, c.y, c.%c%s);\n", (unsigned)i, wide, cube ? 'z' : "xyzw"[(q - 1) & 3], fog);
        else add(&t, "        vTex%u = %s(c.x, c.y%s);\n", (unsigned)i, flat, fog);
        add(&t, "    }\n");
    }
    add(&t, "}\n");
    return t.at < SHADER_TEXT ? t.at : 0;
}

static const char *argument(char *out, uint32_t which, uint32_t stage, int alpha)
{
    static const char *const names[6] = {"diffuse", "current", NULL, "f[0]", "second", "temporary"};
    char name[16];
    uint32_t n = (which & 15) < 6 ? which & 15 : 1;
    if (n == 2) snprintf(name, sizeof name, "texel%u", (unsigned)stage);
    else snprintf(name, sizeof name, "%s", names[n]);
    const char *part = alpha ? ".w" : which & 0x20 ? ".www" : ".xyz";
    if (which & 0x10) snprintf(out, 48, alpha ? "(1.0f - %s%s)" : "(half3(1.0f, 1.0f, 1.0f) - %s%s)", name, part);
    else snprintf(out, 48, "%s%s", name, part);
    return out;
}

/* `one`: the first argument's alpha, for the operations that take color and alpha apart. */
static void operation(text *t, uint32_t op, const char *a, const char *b, const char *c, const char *one, uint32_t stage, int alpha)
{
    const char *full = alpha ? "1.0f" : "half3(1.0f, 1.0f, 1.0f)", *part = alpha ? "0.5f" : "half3(0.5f, 0.5f, 0.5f)";
    char k[24];
    switch (op) {
    case 2: add(t, "%s", a); return;
    case 4: add(t, "%s * %s", a, b); return;
    case 5: add(t, "saturate(2.0f * %s * %s)", a, b); return;
    case 6: add(t, "saturate(4.0f * %s * %s)", a, b); return;
    case 7: add(t, "saturate(%s + %s)", a, b); return;
    case 8: add(t, "saturate(%s + %s - %s)", a, b, part); return;
    case 9: add(t, "saturate(2.0f * (%s + %s - %s))", a, b, part); return;
    case 10: add(t, "saturate(%s - %s)", a, b); return;
    case 11: add(t, "saturate(%s + %s - %s * %s)", a, b, a, b); return;
    case 12: case 13: case 14: case 16:
        if (op == 13) snprintf(k, sizeof k, "texel%u.w", (unsigned)stage);
        else snprintf(k, sizeof k, "%s", op == 12 ? "diffuse.w" : op == 14 ? "f[0].w" : "current.w");
        add(t, "%s * %s + %s * (1.0f - %s)", a, k, b, k); return;
    case 15: add(t, "saturate(%s + %s * (1.0f - texel%u.w))", a, b, (unsigned)stage); return;
    case 18: add(t, "saturate(%s + %s * %s)", a, one, b); return;
    case 19: add(t, "saturate(%s * %s + %s * %s)", a, b, one, full); return;
    case 20: add(t, "saturate((1.0f - %s) * %s + %s)", one, b, a); return;
    case 21: add(t, "saturate((%s - %s) * %s + %s * %s)", full, a, b, one, full); return;
    case 25: add(t, "saturate(%s + %s * %s)", c, a, b); return;
    case 26: add(t, "%s * %s + (%s - %s) * %s", c, a, full, c, b); return;
    default: add(t, "%s", b);
    }
}

int shader_fragment_text(char *out, const fragment_key *k)
{
    text t = {out, 0};
    add(&t, "void main(\n    FROM(half4, vColor0, COLOR0),\n    FROM(half4, vColor1, COLOR1),\n");
    FOG_WITH_COORDINATE(k, k->stage[i].texture);
    if (k->fog && !with) add(&t, "    FROM(float, vFog, TEXCOORD8),\n");
    for (uint32_t i = 0; i < k->stages; ++i) {
        if (!k->stage[i].texture) continue;
        static const char *const vectors[3] = {"float2", "float3", "float4"};
        add(&t, "    FROM(%s, vTex%u, TEXCOORD%u),\n", vectors[(k->stage[i].texture == 2 || k->stage[i].projected) + (with == i + 1)], (unsigned)i, (unsigned)i);
        add(&t, "    SAMPLER(%s, s%u, TEXUNIT%u),\n", k->stage[i].texture == 2 ? "samplerCUBE" : "sampler2D", (unsigned)i, (unsigned)i);
    }
    if (k->fog == SHADER_DISSOLVES) add(&t, "    FROM(float4, place, WPOS),\n");
    add(&t, "    UNIFORMS(f, 2),\n    OUT(half4, oColor, COLOR))\n{\n");
    add(&t, "    half4 diffuse = saturate(vColor0);\n    half4 second = saturate(vColor1);\n    half4 current = diffuse;\n"
            "    half4 temporary = half4(0.0f, 0.0f, 0.0f, 0.0f);\n");
    for (uint32_t i = 0; i < k->stages; ++i) {
        char a[48], b[48], c[48], one[48];
        const char *sampling = !k->stage[i].texture ? NULL : k->stage[i].texture == 2 ? "texCUBE" : k->stage[i].projected ? "tex2Dproj" : "tex2D";
        const int three = k->stage[i].texture == 2 || k->stage[i].projected;
        if (sampling && with == i + 1) add(&t, "    float vFog = vTex%u.%c;\n", (unsigned)i, three ? 'w' : 'z');
        if (sampling) add(&t, "    half4 texel%u = %s(s%u, vTex%u%s);\n", (unsigned)i, sampling, (unsigned)i, (unsigned)i, with != i + 1 ? "" : three ? ".xyz" : ".xy");
        else add(&t, "    half4 texel%u = half4(0.0f, 0.0f, 0.0f, 1.0f);\n", (unsigned)i);
        argument(a, k->stage[i].color1, i, 0); argument(b, k->stage[i].color2, i, 0); argument(c, k->stage[i].color0, i, 0);
        argument(one, k->stage[i].color1, i, 1);
        if (k->stage[i].color == 24) {
            add(&t, "    half dot%u = saturate(4.0f * dot(%s - half3(0.5f, 0.5f, 0.5f), %s - half3(0.5f, 0.5f, 0.5f)));\n", (unsigned)i, a, b);
            add(&t, "    %s = half4(dot%u, dot%u, dot%u, dot%u);\n", k->stage[i].temporary ? "temporary" : "current", (unsigned)i, (unsigned)i, (unsigned)i, (unsigned)i);
            continue;
        }
        add(&t, "    half3 rgb%u = ", (unsigned)i);
        operation(&t, k->stage[i].color, a, b, c, one, i, 0);
        add(&t, ";\n    half alpha%u = ", (unsigned)i);
        if (k->stage[i].alpha == 1) add(&t, "current.w");
        else {
            argument(a, k->stage[i].alpha1, i, 1); argument(b, k->stage[i].alpha2, i, 1); argument(c, k->stage[i].alpha0, i, 1);
            operation(&t, k->stage[i].alpha, a, b, c, a, i, 1);
        }
        add(&t, ";\n    %s = half4(rgb%u.x, rgb%u.y, rgb%u.z, alpha%u);\n", k->stage[i].temporary ? "temporary" : "current", (unsigned)i, (unsigned)i, (unsigned)i, (unsigned)i);
    }
    if (k->alpha_function) {
        /* Direct3D compares whole numbers from 0 to 255. */
        static const char *const fails[8] = {"", "true", "test >= -0.5f", "abs(test) > 0.5f", "test >= 0.5f", "test < 0.5f", "abs(test) <= 0.5f", "test < -0.5f"};
        add(&t, "    float test = current.w * 255.0f - f[1].w;\n    if (%s) discard;\n", fails[k->alpha_function]);
    }
    if (k->specular) add(&t, "    current = half4(saturate(current.x + second.x), saturate(current.y + second.y), saturate(current.z + second.z), current.w);\n");
    if (k->fog) {
        add(&t, "    half clear = %s;\n", k->fog == 1 || k->fog == SHADER_DISSOLVES ? "saturate(vFog)" : k->fog == 2 ? "exp(-vFog)" : "exp(-vFog * vFog)");
        /* The pattern is even in small and has no rows (interleaved gradient noise). Over the last 30 % of the fog. */
        if (k->fog == SHADER_DISSOLVES) add(&t, "    float grain = frac(52.9829189f * frac(dot(floor(place.xy), float2(0.06711056f, 0.00583715f))));\n    if (clear <= 0.3f * grain) discard;\n");
        add(&t, "    half3 foggy = current.xyz * clear + f[1].xyz * (1.0f - clear);\n    current = half4(foggy.x, foggy.y, foggy.z, current.w);\n");
    }
    add(&t, "    oColor = current;\n}\n");
    return t.at < SHADER_TEXT ? t.at : 0;
}

/* ---- uniforms */
static void color_of(float *f, uint32_t c)
{
    f[0] = (float)(c >> 16 & 255) / 255; f[1] = (float)(c >> 8 & 255) / 255; f[2] = (float)(c & 255) / 255; f[3] = (float)(c >> 24) / 255;
}
static float as_float(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static void column(float out[4], const float *m, int n) { for (int i = 0; i < 4; ++i) out[i] = m[4 * i + n]; }
static void concatenate(float *out, const float *a, const float *b)
{
    typedef float four __attribute__((vector_size(16), aligned(4)));
    const four b0 = *(const four *)b, b1 = *(const four *)(b + 4), b2 = *(const four *)(b + 8), b3 = *(const four *)(b + 12);
    for (int i = 0; i < 16; i += 4) *(four *)(out + i) = a[i] * b0 + a[i + 1] * b1 + a[i + 2] * b2 + a[i + 3] * b3;
}
static void into_view(float *out, const float *from, const float *view, float w, float sign)
{
    for (int i = 0; i < 3; ++i) out[i] = sign * (from[0] * view[i] + from[1] * view[4 + i] + from[2] * view[8 + i]) + w * view[12 + i];
}
static void unit(float *v)
{
    float n = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (n > 1e-20f) for (int i = 0; i < 3; ++i) v[i] /= n;
}

int shader_vertex_uniforms(float (*out)[4], const vertex_key *k, const d3d_state *s)
{
    places p = find_places(k);
    const uint32_t *r = s->render;
    if (k->transformed) {
        float w = (float)s->viewport.width, h = (float)s->viewport.height;
        out[0][0] = 2 / w; out[0][1] = -2 / h;
        out[0][2] = -1 - 2 * (float)s->viewport.x / w; out[0][3] = 1 + 2 * (float)s->viewport.y / h;
    } else {
        float world_view[16], all[16];
        concatenate(world_view, s->world, s->view);
        concatenate(all, world_view, s->projection);
        for (int i = 0; i < 4; ++i) column(out[i], all, i);
        if (p.fog != p.view) for (int i = 0; i < 3; ++i) column(out[p.view + i], world_view, i);
    }
    if (k->fog >= 2) {
        float start = as_float(r[RS_FOGSTART]), end = as_float(r[RS_FOGEND]), *f = out[p.fog];
        f[0] = f[1] = f[2] = f[3] = 0;
        if (k->fog != 2 && k->fog != 5) f[0] = as_float(r[RS_FOGDENSITY]);
        else if (end == start) f[1] = 1;
        else { f[0] = -1 / (end - start); f[1] = end / (end - start); }
    }
    if (k->lighting) {
        memcpy(out[p.material], s->material.diffuse, 16);
        memcpy(out[p.material + 1], s->material.ambient, 16);
        memcpy(out[p.material + 2], s->material.specular, 16);
        memcpy(out[p.material + 3], s->material.emissive, 16);
        color_of(out[p.material + 4], r[RS_AMBIENT]);
        out[p.material + 4][3] = s->material.power;
        uint8_t which[SHADER_LIGHTS];
        const uint32_t n = lights_on(which, s);
        for (uint32_t i = 0; i < n; ++i) {
            const d3d_light *l = &s->light[which[i]];
            float (*u)[4] = out + p.light[i];
            memcpy(u[1], l->diffuse, 12); memcpy(u[2], l->ambient, 12); memcpy(u[3], l->specular, 12);
            u[0][3] = l->range;
            u[1][3] = u[2][3] = u[3][3] = 0;
            if (l->type == 3) { into_view(u[0], l->direction, s->view, 0, -1); unit(u[0]); continue; }
            into_view(u[0], l->position, s->view, 1, 1);
            memcpy(u[4], l->attenuation, 12); u[4][3] = 0;
            if (l->type != 2) continue;
            float inner = cosf(l->theta / 2), outer = cosf(l->phi / 2);
            into_view(u[5], l->direction, s->view, 0, -1); unit(u[5]); u[5][3] = 0;
            u[1][3] = outer; u[2][3] = inner - outer > 1e-6f ? 1 / (inner - outer) : 1e6f; u[3][3] = l->falloff;
        }
    }
    for (uint32_t i = 0; i < k->stages; ++i) {
        if (!k->coordinate[i].transform) continue;
        column(out[p.matrix[i]], s->texture_matrix[i], 0);
        column(out[p.matrix[i] + 1], s->texture_matrix[i], 1);
        if (k->coordinate[i].cube) column(out[p.matrix[i] + 2], s->texture_matrix[i], 2);
        else if (k->coordinate[i].projected) column(out[p.matrix[i] + 2], s->texture_matrix[i], (k->coordinate[i].projected - 1) & 3);
    }
    return p.count;
}

int shader_fragment_uniforms(float (*out)[4], const fragment_key *k, const d3d_state *s)
{
    (void)k;
    color_of(out[0], s->render[RS_FACTOR]);
    color_of(out[1], s->render[RS_FOGCOLOR]);
    out[1][3] = (float)(s->render[RS_ALPHAREF] & 255);
    return 2;
}
