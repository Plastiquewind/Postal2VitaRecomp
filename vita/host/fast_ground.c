/* The ground of a level (ATerrainInfo::Update in Engine), prepared once when the level is loaded or drawn first: the weights of its layers
 * in textures, the vertices and their normals, and for each sector its triangles in each pass.
 *
 * The original asks for each pixel, height, bit and index through functions of its own, some of which lock a texture each time. Here
 * the loops read the memory directly. The sums and their order are the original's, so what is left in memory is the same bit for bit.
 * Two functions are replaced by the linker (--wrap). The loops within larger functions are replaced at their first round:
 * tools/tune.py calls ground_... there (HOOKS), the whole loop is done, and its counter is set to the end.
 * With P2_SCENE_CHECK_BUILD the original does the work too, and the two are compared.
 *
 * What the engine keeps:
 *   texture  +38 format (5: four bytes a pixel, 0: palette, A: 16 bits), +40, +44 size, +50 palette, +7C flags, +A8 its mips
 *   mip      28 bytes: +4, +8 size, +10 its pixels, loaded by the first function of their table, +1C data, +20 number of bytes
 *   terrain  +26C heights; for each layer 78 bytes: +27C material, +280 alpha map, +2F0 weights; +11A8 vertices, +11B4, +11B8 size,
 *            +11C8 two normals for each square, +11D4 from heights to the world, +1244, +1250 a bit for each square: visible, turned,
 *            +125C the passes' layers (14 bytes: numbers, count, room, method), +1274 colours
 *   sector   +28 passes (24 bytes: +4 which layers, +8 indices, +14 triangles), +40 terrain, +44 box, +60, +64 size, +68, +6C place,
 *            +90 its first vertex, +98 indices of all triangles, +B0 their number */
#include "shim.h"
#include <arm_neon.h>

void __real_sub_984E9AC0(void);
void __wrap_sub_984E9AC0(void);
void __real_sub_984DC230(void);
void __wrap_sub_984DC230(void);
void ground_average(void);
void ground_mip(void);
void ground_vertices(void);
void ground_sector_vertices(void);
void ground_pass(void);
void ground_all(void);

#define FARRAY_ADD 0x98029D80u
#define FARRAY_REALLOC 0x980038FFu           /* makes room for the number at +8 */
#define LAYER(terrain, i, field) MEM32((terrain) + (uint32_t)(i) * 0x78u + (field))
enum { FOUR_BYTES = 5, WITH_PALETTE = 0, HEIGHTS = 0xA };

typedef struct { float x, y, z; } vector;

#ifdef P2_SCENE_CHECK_BUILD
static void checked(const char *what, uint32_t count, uint32_t wrong)
{
    static struct { const char *what; unsigned times, count, wrong; } all[24];
    int i = 0;
    while (all[i].what && strcmp(all[i].what, what)) ++i;
    all[i].what = what;
    all[i].count += count;
    all[i].wrong += wrong;
    const unsigned n = ++all[i].times;
    if (wrong || !(n & (n - 1))) host_log("CHECK ground %s: %u times, %u compared, %u wrong\n", what, n, all[i].count, all[i].wrong);
}

/* Which ways the levels tried took */
#define SEEN(what) do { static int seen; if (!seen++) host_log("CHECK ground has: %s\n", what); } while (0)

static void *kept(uint32_t size)
{
    void *p = malloc(size ? size : 1);
    if (!p) abort();
    return p;
}
#else
#define SEEN(what) ((void)0)
#endif

/* The first mip's pixels, which the engine loads when they are first asked for */
static uint32_t pixels(uint32_t texture)
{
    const uint32_t mips = MEM32(texture + 0xA8);
    if (!(MEM8(texture + 0x7C) & 0x40)) {
        const uint32_t eax = g_eax, ecx = g_ecx, edx = g_edx;
        g_ecx = mips + 0x10;
        guest_call(MEM32(MEM32(mips + 0x10)), 0, NULL, 0);
        g_eax = eax; g_ecx = ecx; g_edx = edx;
    }
    return MEM32(MEM32(texture + 0xA8) + 0x1C);
}

/* ---- UTexture::ArithOp: each pixel of a texture with the one at the same place of another */
#define WIDEST 4096u
#define EACH(value) for (uint32_t i = 0; i < width; ++i) out[i] = (value)
#define RED(p) ((p) >> 16 & 0xFFu)

static uint32_t own_row[WIDEST], other_row[WIDEST], out_row[WIDEST];

static void combine(uint32_t width, uint32_t what)
{
    const uint32_t *restrict own = own_row, *restrict other = other_row;
    uint32_t *restrict out = out_row;
    switch (what) {
    case 0: EACH(other[i]); break;
    case 1: EACH((int32_t)(other[i] + own[i]) <= 255 ? other[i] + own[i] : 255u); break;
    case 2: EACH((int32_t)(own[i] - other[i]) >= 0 ? own[i] - other[i] : 0u); break;
    case 3: EACH(own[i] * other[i] / 255u); break;
    case 4: EACH(0xFF000000u | (other[i] >> 24) * 0x010101u); break;
    case 5: {
        const uint8_t *restrict from = (const uint8_t *)own, *restrict by = (const uint8_t *)other;
        uint8_t *restrict to = (uint8_t *)out;
        const uint16x8_t one = vdupq_n_u16(1);
        uint32_t i = 0;
        for (; i + 8 <= width; i += 8) {                    /* for v up to 255 * 255, v / 255 is (v + 1 + (v >> 8)) >> 8 */
            uint8x8x4_t p = vld4_u8(from + 4 * i);
            const uint8x8_t left = vmvn_u8(vld4_u8(by + 4 * i).val[3]);
            for (int c = 0; c < 3; ++c) {
                const uint16x8_t v = vmull_u8(p.val[c], left);
                p.val[c] = vshrn_n_u16(vaddq_u16(vaddq_u16(v, one), vshrq_n_u16(v, 8)), 8);
            }
            p.val[3] = vdup_n_u8(255);
            vst4_u8(to + 4 * i, p);
        }
        for (; i < width; ++i) {
            const uint32_t left = 255u - by[4 * i + 3];
            for (int c = 0; c < 3; ++c) to[4 * i + c] = (uint8_t)(from[4 * i + c] * left / 255u);
            to[4 * i + 3] = 255;
        }
        break;
    }
    case 6: EACH((own[i] & 0xFF00FFFFu) | RED(other[i]) << 16); break;
    case 7: EACH((own[i] & 0xFFFF00FFu) | RED(other[i]) << 8); break;
    case 8: EACH((own[i] & 0xFFFFFF00u) | RED(other[i])); break;
    case 9: EACH((own[i] & 0x00FFFFFFu) | RED(other[i]) << 24); break;
    default: EACH(own[i]); break;
    }
}

static void arithmetic(uint32_t texture, uint32_t other, uint32_t what, uint32_t *to)
{
    const uint32_t width = MEM32(texture + 0x40), height = MEM32(texture + 0x44), other_width = MEM32(other + 0x40);
    const float across = (float)(int32_t)other_width / (float)(int32_t)width, down = (float)(int32_t)MEM32(other + 0x44) / (float)(int32_t)height;
    const uint32_t *from = (const uint32_t *)GPTR(MEM32(MEM32(texture + 0xA8) + 0x1C));
    const uint32_t *others = MEM8(other + 0x38) == FOUR_BYTES ? (const uint32_t *)GPTR(MEM32(MEM32(other + 0xA8) + 0x1C)) : NULL;
    static uint32_t place[WIDEST];
    for (uint32_t x = 0; x < width; ++x) place[x] = (uint32_t)(int32_t)((float)x * across);
    if (!others) memset(other_row, 0, 4 * width);
    for (uint32_t y = 0; y < height; ++y) {
        memcpy(own_row, from + y * width, 4 * width);
        if (others) {
            const uint32_t *row = others + (uint32_t)(int32_t)((float)y * down) * other_width;
            if (other_width == width) memcpy(other_row, row, 4 * width);
            else for (uint32_t x = 0; x < width; ++x) other_row[x] = row[place[x]];
        }
        combine(width, what);
        memcpy(to + y * width, out_row, 4 * width);
    }
}

void __wrap_sub_984E9AC0(void)
{
    const uint32_t texture = g_ecx, other = ARG(0), what = ARG(1), width = MEM32(texture + 0x40), height = MEM32(texture + 0x44);
    if (MEM8(texture + 0x38) != FOUR_BYTES || !width || width > WIDEST || !height || height > WIDEST) { __real_sub_984E9AC0(); return; }
    const uint32_t mips = MEM32(other + 0xA8);
    g_ecx = mips + 0x10;
    guest_call(MEM32(MEM32(mips + 0x10)), 0, NULL, 0);
#ifdef P2_SCENE_CHECK_BUILD
    uint32_t *mine = kept(4 * width * height), wrong = 0;
    arithmetic(texture, other, what, mine);
    g_ecx = texture;
    __real_sub_984E9AC0();
    const uint32_t *theirs = (const uint32_t *)GPTR(MEM32(MEM32(texture + 0xA8) + 0x1C));
    for (uint32_t i = 0; i < width * height; ++i) wrong += mine[i] != theirs[i];
    free(mine);
    static char name[10][16];
    snprintf(name[what % 10], sizeof name[0], "arithmetic %u", (unsigned)what);
    checked(name[what % 10], width * height, wrong);
#else
    arithmetic(texture, other, what, (uint32_t *)GPTR(MEM32(MEM32(texture + 0xA8) + 0x1C)));
    g_esp += 12;
#endif
}

/* ---- UTexture::CreateMips for textures with four bytes a pixel */
static float parts[256];

static inline float32x4_t plane(uint32_t p)                 /* red, green, blue, alpha */
{
    const float v[4] = {parts[p >> 16 & 255], parts[p >> 8 & 255], parts[p & 255], parts[p >> 24]};
    return vld1q_f32(v);
}

static void fill_parts(void)
{
    if (!parts[255]) for (int i = 0; i < 256; ++i) parts[i] = (float)i / 255.0f;
}

/* The sum of all colours. In edi the texture, in esi the number of the pixel; the sum is at ebp - 74. */
void ground_average(void)
{
    const uint32_t mip = MEM32(g_edi + 0xA8), count = (uint32_t)((int32_t)MEM32(mip + 0x20) >> 2);
    const uint32_t *p = (const uint32_t *)GPTR(MEM32(mip + 0x1C));
    float *sum = (float *)GPTR(g_ebp - 0x74u);
    if ((int32_t)count <= 0) return;
#ifdef P2_SCENE_CHECK_BUILD
    static float expected[4];
    if (g_esi == count) checked("average", 4, memcmp(sum, expected, sizeof expected) != 0);
#endif
    if (g_esi) return;
    fill_parts();
    float32x4_t all = vld1q_f32(sum);
    for (uint32_t i = 0; i < count; ++i) all = vaddq_f32(all, plane(p[i]));
#ifdef P2_SCENE_CHECK_BUILD
    vst1q_f32(expected, all);
#else
    vst1q_f32(sum, all);
    g_esi = count;
#endif
}

/* One mip, a pixel from four of the one before. In esi the mips, in edi five times its number, in eax the row. */
static void smaller(const uint32_t *from, uint32_t from_width, uint32_t right, uint32_t below, uint32_t width, uint32_t height, uint32_t *a, uint32_t *b)
{
    const float32x4_t quarter = vdupq_n_f32(1.0f / 4.0f), whole = vdupq_n_f32(255.0f);
    fill_parts();
    for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t *p = from + 2 * (y * from_width + x);
            float32x4_t sum = vaddq_f32(vaddq_f32(vaddq_f32(plane(p[0]), plane(p[right])), plane(p[below])), plane(p[below + right]));
            const uint16x4_t c = vqmovun_s32(vcvtq_s32_f32(vmulq_f32(vmulq_f32(sum, quarter), whole)));
            const uint32_t bytes = vget_lane_u32(vreinterpret_u32_u8(vqmovn_u16(vcombine_u16(c, c))), 0);     /* red lowest */
            const uint32_t colour = (bytes & 0xFF00FF00u) | (bytes & 0xFFu) << 16 | (bytes >> 16 & 0xFFu);
            a[y * width + x] = colour;
            b[y * width + x] = colour;
        }
}

void ground_mip(void)
{
    const uint32_t ebp = g_ebp, mip = g_esi + g_edi * 8, texture = MEM32(ebp - 0x18u), width = MEM32(mip + 4), height = MEM32(mip + 8);
    if (MEM8(texture + 0x38) != FOUR_BYTES || (int32_t)height <= 0 || (int32_t)width <= 0) return;
    const uint32_t before = MEM32(ebp - 0x28u) ? MEM32(ebp - 0x28u) : MEM32(mip - 0xCu);
    uint32_t *to = (uint32_t *)GPTR(MEM32(ebp - 0x24u)), *also = (uint32_t *)GPTR(MEM32(mip + 0x1C));
#ifdef P2_SCENE_CHECK_BUILD
    static uint32_t *mine;
    if (g_eax == 0) {
        mine = kept(8 * width * height);
        smaller((const uint32_t *)GPTR(before), MEM32(ebp - 0x1Cu), MEM32(ebp - 0x20u), MEM32(ebp - 0x14u), width, height, mine, mine + width * height);
    } else if (g_eax == height) {
        uint32_t wrong = 0;
        for (uint32_t i = 0; i < width * height; ++i) wrong += mine[i] != to[i] || mine[i] != also[i];
        free(mine);
        checked("mips", width * height, wrong);
    }
#else
    if (g_eax) return;
    smaller((const uint32_t *)GPTR(before), MEM32(ebp - 0x1Cu), MEM32(ebp - 0x20u), MEM32(ebp - 0x14u), width, height, to, also);
    g_eax = height;
#endif
}

/* ---- The vertices, and two normals for each square */
static inline vector unit(vector v)                         /* fast_light.c says why floats are enough */
{
    const float square = (v.x * v.x + v.y * v.y) + v.z * v.z;
    if (1e-8 > (double)square) return (vector){0, 0, 0};
    const float scale = 1.0f / sqrtf(square);
    return (vector){v.x * scale, v.y * scale, v.z * scale};
}

static inline vector facing(const vector *a, const vector *b, const vector *c)
{
    const float bx = b->x - a->x, by = b->y - a->y, bz = b->z - a->z, cx = c->x - a->x, cy = c->y - a->y, cz = c->z - a->z;
    return unit(unit((vector){by * cz - bz * cy, bz * cx - bx * cz, bx * cy - by * cx}));
}

static inline uint32_t bit(uint32_t bits, uint32_t i) { return MEM32(bits + (i >> 5) * 4) >> (i & 31) & 1u; }

static void place_vertices(uint32_t terrain, int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    const uint32_t heights = MEM32(terrain + 0x26C), format = MEM8(heights + 0x38), row = MEM32(heights + 0x40), turned = MEM32(terrain + 0x1250);
    const uint32_t data = MEM32(MEM32(heights + 0xA8) + 0x1C), width = MEM32(terrain + 0x11B4);
    const float *at = (const float *)GPTR(terrain + 0x11D4);
    vector *vertices = (vector *)GPTR(MEM32(terrain + 0x11A8)), *normals = (vector *)GPTR(MEM32(terrain + 0x11C8));
    for (int32_t y = y0; y < y1; ++y)
        for (int32_t x = x0; x < x1; ++x) {
            const uint32_t from = (uint32_t)y * row + (uint32_t)x, to = (uint32_t)y * width + (uint32_t)x;
            const uint32_t height = format == HEIGHTS ? MEM16(data + 2 * from) : format == WITH_PALETTE ? (uint32_t)MEM8(data + from) << 8 : 0;
            const double dx = (double)(float)x - at[0], dy = (double)(float)y - at[1], dz = (double)(float)height - at[2];
            vector *v = &vertices[to];
            v->x = (float)((dx * at[3] + dy * at[4]) + dz * at[5]);
            v->y = (float)((dx * at[6] + dy * at[7]) + dz * at[8]);
            v->z = (float)((dx * at[9] + dy * at[10]) + dz * at[11]);
            if (x <= 0 || y <= 0) continue;
            const vector *up = v - width;
            vector *n = &normals[2 * (to - width - 1)];
            if (bit(turned, to - width - 1)) {
                n[0] = facing(up - 1, up, v - 1);
                n[1] = facing(v - 1, up, v);
            } else {
                n[0] = facing(up - 1, up, v);
                n[1] = facing(up - 1, v, v - 1);
            }
        }
}

/* In esi the terrain, in edi the row; the limits are the function's arguments. */
void ground_vertices(void)
{
    const uint32_t ebp = g_ebp, terrain = g_esi;
    const int32_t x0 = (int32_t)MEM32(ebp + 0xC), x1 = (int32_t)MEM32(ebp + 0x14), y1 = (int32_t)MEM32(ebp + 0x18);
#ifdef P2_SCENE_CHECK_BUILD
    static uint8_t *before, *mine;
    static int32_t begun;
    const uint32_t many = MEM32(terrain + 0x11B4) * MEM32(terrain + 0x11B8), size = many * 36;
    uint8_t *vertices = (uint8_t *)GPTR(MEM32(terrain + 0x11A8)), *normals = (uint8_t *)GPTR(MEM32(terrain + 0x11C8));
    if (!begun && (int32_t)g_edi < y1) {
        begun = 1;
        before = kept(size); mine = kept(size);
        memcpy(before, vertices, 12 * many); memcpy(before + 12 * many, normals, 24 * many);
        place_vertices(terrain, x0, (int32_t)g_edi, x1, y1);
        memcpy(mine, vertices, 12 * many); memcpy(mine + 12 * many, normals, 24 * many);
        memcpy(vertices, before, 12 * many); memcpy(normals, before + 12 * many, 24 * many);
    } else if (begun && (int32_t)g_edi >= y1) {
        uint32_t wrong = 0;
        for (uint32_t i = 0; i < many; ++i) wrong += memcmp(mine + 12 * i, vertices + 12 * i, 12) || memcmp(mine + 12 * many + 24 * i, normals + 24 * i, 24);
        free(before); free(mine);
        begun = 0;
        checked("vertices", many, wrong);
    }
#else
    if ((int32_t)g_edi >= y1) return;
    place_vertices(terrain, x0, (int32_t)g_edi, x1, y1);
    g_edi = (uint32_t)y1;
    MEM32(ebp + 0x10) = (uint32_t)y1;
#endif
}

/* ---- UTerrainSector::GenerateTriangles, the vertices: place, normal, colour, two coordinates */
typedef struct { vector place, normal; uint32_t colour; float u, v; } drawn;

static void sector_vertices(uint32_t sector, drawn *out, float *box, uint8_t *begun)
{
    const uint32_t terrain = MEM32(sector + 0x40), width = MEM32(terrain + 0x11B4), left = MEM32(sector + 0x68), top = MEM32(sector + 0x6C);
    const vector *places = (const vector *)GPTR(MEM32(terrain + 0x11A8)), *normals = (const vector *)GPTR(MEM32(terrain + 0x11C8));
    const uint32_t *colours = (const uint32_t *)GPTR(MEM32(terrain + 0x1274)), over = MEM32(terrain + 0x1188) & 1u;
    const float across = (float)(int32_t)width, down = (float)(int32_t)MEM32(terrain + 0x11B8);
    const int32_t columns = (int32_t)MEM32(sector + 0x60), rows = (int32_t)MEM32(sector + 0x64);
    for (int32_t j = 0; j <= rows; ++j)
        for (int32_t i = 0; i <= columns; ++i, ++out) {
            const uint32_t x = left + (uint32_t)i, y = top + (uint32_t)j, at = y * width + x;
            const vector p = places[at], *n = &normals[2 * at];
            if (!*begun) { box[0] = box[3] = p.x; box[1] = box[4] = p.y; box[2] = box[5] = p.z; *begun = 1; }
            else {
                if (p.x < box[0]) box[0] = p.x;
                if (p.y < box[1]) box[1] = p.y;
                if (p.z < box[2]) box[2] = p.z;
                if (p.x > box[3]) box[3] = p.x;
                if (p.y > box[4]) box[4] = p.y;
                if (p.z > box[5]) box[5] = p.z;
            }
            vector s = {n[1].x + n[0].x, n[1].y + n[0].y, n[1].z + n[0].z};
#define WITH(f) s = (vector){((f)[1].x + (f)[0].x) + s.x, ((f)[1].y + (f)[0].y) + s.y, ((f)[1].z + (f)[0].z) + s.z}
            if ((int32_t)x > 0) WITH(n - 2);
            if ((int32_t)y > 0) {
                WITH(n - 2 * width);
                if ((int32_t)x > 0) WITH(n - 2 * width - 2);
            }
            s = unit(s);
            if (over) SEEN("ground seen from below");
            if (over) s = (vector){-s.x, -s.y, -s.z};
            *out = (drawn){p, s, colours[at], ((float)(int32_t)x + 0.5f) / across, ((float)(int32_t)y + 0.5f) / down};
        }
}

/* The vertices of all sectors lie in lists of at most 65,535 (28 bytes each at +1268: +4 the vertices, +8 their number, +C room). The
 * engine lets a list grow by three eighths whenever it is full. Each time both the old and the new one are in memory, 2 and 2.8 MB at
 * the end, and the last one has room for more than a list may hold. Here the first sector of a list makes room for all that follow. */
static void room_for_sectors(uint32_t sector, uint32_t columns, uint32_t rows)
{
    const uint32_t terrain = MEM32(sector + 0x40), lists = MEM32(terrain + 0x1268), number = MEM32(sector + 0x8C), list = lists + 28 * number + 4;
    const uint32_t width = MEM32(terrain + 0x11B4) - 1, height = MEM32(terrain + 0x11B8) - 1;      /* in squares */
    if (!columns || !rows || MEM32(list + 4) != (columns + 1) * (rows + 1)) return;
    /* Neighbours both have the vertices between them. The first sector has the size of all but the last ones. */
    uint32_t want = (width + (width + columns - 1) / columns) * (height + (height + rows - 1) / rows);
    for (uint32_t i = 0; i < number; ++i) want -= want < MEM32(lists + 28 * i + 8) ? want : MEM32(lists + 28 * i + 8);
    if (want > 0xFFFFu) want = 0xFFFFu;
#ifdef P2_SCENE_CHECK_BUILD
    host_log("ground: %u by %u squares, %u by %u in a sector, list %u, room for %u\n", (unsigned)width, (unsigned)height, (unsigned)columns, (unsigned)rows, (unsigned)number, (unsigned)want);
#endif
    if (want <= MEM32(list + 8)) return;
    const uint32_t row = g_ecx, size = sizeof(drawn);
    MEM32(list + 8) = want;
    g_ecx = list;
    guest_call(FARRAY_REALLOC, 1, &size, 1);
    g_ecx = row;
    MEM32(g_ebp - 0x4Cu) = MEM32(list);
}

/* In ebx the sector, in ecx the row; where the vertices go is at ebp - 4C. */
void ground_sector_vertices(void)
{
    const uint32_t sector = g_ebx, columns = MEM32(sector + 0x60), rows = MEM32(sector + 0x64);
    float *box = (float *)GPTR(sector + 0x44);
    if ((int32_t)columns < 0 || (int32_t)rows < 0) return;
    if (!g_ecx) room_for_sectors(sector, columns, rows);
#ifdef P2_SCENE_CHECK_BUILD
    static drawn *mine;
    static float expected[6];
    static uint32_t out;
    const uint32_t count = (columns + 1) * (rows + 1);
    if (g_ecx == 0) {
        uint8_t begun = MEM8(sector + 0x5C);
        out = MEM32(g_ebp - 0x4Cu);
        mine = kept(count * sizeof *mine);
        memcpy(expected, box, sizeof expected);
        sector_vertices(sector, mine, expected, &begun);
    } else if (g_ecx == rows + 1) {
        uint32_t wrong = memcmp(expected, box, sizeof expected) != 0;
        for (uint32_t i = 0; i < count; ++i) wrong += memcmp(&mine[i], GPTR(out + i * 36u), 36) != 0;
        free(mine);
        checked("sector vertices", count, wrong);
    }
#else
    if (g_ecx) return;
    sector_vertices(sector, (drawn *)GPTR(MEM32(g_ebp - 0x4Cu)), box, (uint8_t *)GPTR(sector + 0x5C));
    g_ecx = rows + 1;
#endif
}

/* ---- The triangles of a pass */
typedef struct { const uint8_t *data, *palette; int32_t width, height; uint32_t format; float ratio; } alpha_map;

static int open_map(uint32_t texture, uint32_t terrain, alpha_map *m)
{
    const uint32_t format = texture ? MEM8(texture + 0x38) : HEIGHTS;
    if (format != FOUR_BYTES && format != WITH_PALETTE) return 0;      /* the only ones that levels have */
    const uint32_t data = pixels(texture);
    *m = (alpha_map){.data = data ? (const uint8_t *)GPTR(data) : NULL, .width = (int32_t)MEM32(texture + 0x40), .height = (int32_t)MEM32(texture + 0x44),
                     .format = format};
    if (format == WITH_PALETTE) { SEEN("alpha in a palette"); } else SEEN("alpha of four bytes");
    if (format == WITH_PALETTE) m->palette = (const uint8_t *)GPTR(MEM32(MEM32(texture + 0x50) + 0x28));
    m->ratio = (float)m->width / (float)(int32_t)MEM32(terrain + 0x11B4);
    return 1;
}

/* ATerrainInfo::GetLayerAlpha at a pixel */
static inline uint32_t alpha(const alpha_map *m, int32_t x, int32_t y)
{
    if (x < 0 || x >= m->width || y < 0 || y >= m->height || !m->data) return 0;
    const uint32_t at = (uint32_t)(m->width * y + x);
    return m->format == FOUR_BYTES ? m->data[4 * at + 3] : m->palette[4 * m->data[at] + 2];
}

/* UTerrainSector::IsSectorAll: whether the layer has this alpha in the whole sector */
static uint32_t sector_all(uint32_t sector, const alpha_map *m, uint32_t value)
{
    const int32_t x = (int32_t)MEM32(sector + 0x68), y = (int32_t)MEM32(sector + 0x6C);
    const int32_t x0 = (int32_t)floorf((float)x * m->ratio), x1 = (int32_t)ceilf((float)((int32_t)MEM32(sector + 0x60) + x) * m->ratio);
    const int32_t y0 = (int32_t)floorf((float)y * m->ratio), y1 = (int32_t)ceilf((float)((int32_t)MEM32(sector + 0x64) + y) * m->ratio);
    for (int32_t j = y0; j <= y1; ++j) for (int32_t i = x0; i <= x1; ++i) if (alpha(m, i, j) != value) return 0;
    return 1;
}

void __wrap_sub_984DC230(void)
{
    const uint32_t sector = g_ecx, terrain = MEM32(sector + 0x40), value = ARG(1) & 0xFFu;
    alpha_map m;
    if (!open_map(LAYER(terrain, ARG(0), 0x280), terrain, &m)) { __real_sub_984DC230(); return; }
    const uint32_t all = sector_all(sector, &m, value);
#ifdef P2_SCENE_CHECK_BUILD
    __real_sub_984DC230();
    checked("whole sector", 1, g_eax != all);
#else
    g_eax = all;
    g_esp += 12;
#endif
}

#define LAYERS 32
typedef struct {
    int count;
    struct { const uint32_t *data; int32_t width, height; } weights[LAYERS];
    int32_t across, down;
} pass_layers;

/* No for passes that draw layers by their alpha maps (method 2), which no level does here: the original looks after those. */
static int open_pass(uint32_t sector, uint32_t pass, pass_layers *p)
{
    const uint32_t terrain = MEM32(sector + 0x40), set = MEM32(terrain + 0x125C) + MEM32(MEM32(sector + 0x28) + pass * 36 + 4) * 20;
    p->count = (int)MEM32(set + 4);
    p->across = (int32_t)MEM32(terrain + 0x11B4);
    p->down = (int32_t)MEM32(terrain + 0x11B8);
    if (MEM32(set + 0xC) == 2 || p->count < 0 || p->count > LAYERS) return 0;
    for (int i = 0; i < p->count; ++i) {
        const uint32_t weight = LAYER(terrain, MEM32(MEM32(set) + 4u * (uint32_t)i), 0x2F0);
        if (!weight) return 0;
        const uint32_t data = pixels(weight);
        p->weights[i].data = data && MEM8(weight + 0x38) == FOUR_BYTES ? (const uint32_t *)GPTR(data) : NULL;
        p->weights[i].width = (int32_t)MEM32(weight + 0x40);
        p->weights[i].height = (int32_t)MEM32(weight + 0x44);
    }
    return 1;
}

/* UTerrainSector::PassShouldRenderTriangle */
static int needed(const pass_layers *p, int32_t x, int32_t y)
{
    for (int i = 0; i < p->count; ++i) {
        const uint32_t *data = p->weights[i].data;
        if (!data) return 1;
        const int32_t w = p->weights[i].width, h = p->weights[i].height;
        const int32_t x0 = w * x / p->across, x1 = w * (x + 1) / p->across, y0 = w * (h * y / p->down), y1 = w * (h * (y + 1) / p->down);
        if (data[y0 + x0] != 0xFF000000u || data[y0 + x1] != 0xFF000000u || data[y1 + x1] != 0xFF000000u || data[y1 + x0] != 0xFF000000u) return 1;
    }
    return 0;
}

static uint16_t *list;
static uint32_t list_room;

static int list_for(uint32_t count)
{
    if (count <= list_room) return 1;
    free(list);
    list = malloc(2 * count);
    list_room = list ? count : 0;
    return list != NULL;
}

#define TRIANGLE(a, b, c) (list[n] = (uint16_t)(a), list[n + 1] = (uint16_t)(b), list[n + 2] = (uint16_t)(c), n += 3)

/* With p, the triangles that the pass needs of the squares that are visible (all of these for pass 0); without, all. */
static uint32_t triangles(uint32_t sector, const pass_layers *p, uint32_t pass)
{
    const uint32_t terrain = MEM32(sector + 0x40), width = MEM32(terrain + 0x11B4), visible = MEM32(terrain + 0x1244), turns = MEM32(terrain + 0x1250);
    const uint32_t columns = MEM32(sector + 0x60), rows = MEM32(sector + 0x64), left = MEM32(sector + 0x68), top = MEM32(sector + 0x6C), first = MEM16(sector + 0x90);
    uint32_t n = 0;
    for (uint32_t j = 0; j < rows; ++j)
        for (uint32_t i = 0; i < columns; ++i) {
            const uint32_t square = (top + j) * width + left + i, a = first + j * (columns + 1) + i, b = a + 1, c = a + columns + 1, d = c + 1;
            if (p && !bit(visible, square)) continue;
            const int turned = (int)bit(turns, square);
            if (turned) SEEN("turned squares");
            if (p && pass && !needed(p, (int32_t)(left + i), (int32_t)(top + j))) continue;
            if (turned) { TRIANGLE(a, c, b); TRIANGLE(c, d, b); }
            else { TRIANGLE(a, c, d); TRIANGLE(a, d, b); }
        }
    return n;
}

static void put(uint32_t array, uint32_t count)
{
    if (!count) return;
    g_ecx = array;
    const uint32_t first = guest_call(FARRAY_ADD, 2, (const uint32_t[]){count, 2}, 1);
    memcpy(GPTR(MEM32(array) + 2 * first), list, 2 * count);
}

#ifdef P2_SCENE_CHECK_BUILD
static uint32_t expected_count;
static uint16_t *expected_list;
static void expect(uint32_t count)
{
    expected_count = count;
    expected_list = kept(2 * count);
    memcpy(expected_list, list, 2 * count);
}
static void compare(const char *what, uint32_t array, uint32_t made)
{
    if (!expected_list) return;
    checked(what, expected_count, MEM32(array + 4) != expected_count || made != expected_count / 3 || memcmp(expected_list, GPTR(MEM32(array)), 2 * expected_count));
    free(expected_list);
    expected_list = NULL;
}
#endif

/* In ebx the sector, in edi the pass, in ecx the row */
void ground_pass(void)
{
    static pass_layers p;
    const uint32_t sector = g_ebx, pass = g_edi, rows = MEM32(sector + 0x64), entry = MEM32(sector + 0x28) + pass * 36;
    if ((int32_t)rows <= 0 || (int32_t)MEM32(sector + 0x60) <= 0) return;
    if (g_ecx == 0) {
        const uint32_t eax = g_eax, edx = g_edx;
        uint32_t row = 0;
        if (list_for(6 * MEM32(sector + 0x60) * rows) && (!pass || open_pass(sector, pass, &p))) {
            const uint32_t count = triangles(sector, &p, pass);
#ifdef P2_SCENE_CHECK_BUILD
            expect(count);
#else
            put(entry + 8, count);
            MEM32(entry + 0x14) += count / 3;
            row = rows;
#endif
        }
        g_eax = eax; g_ecx = row; g_edx = edx;
    }
#ifdef P2_SCENE_CHECK_BUILD
    else if (g_ecx == rows) compare(pass ? "later passes" : "first pass", entry + 8, MEM32(entry + 0x14));
#endif
}

/* In ebx the sector, in eax the row */
void ground_all(void)
{
    const uint32_t sector = g_ebx, rows = MEM32(sector + 0x64);
    if ((int32_t)rows <= 0 || (int32_t)MEM32(sector + 0x60) <= 0) return;
    if (g_eax == 0) {
        const uint32_t ecx = g_ecx, edx = g_edx;
        uint32_t row = 0;
        if (list_for(6 * MEM32(sector + 0x60) * rows)) {
            const uint32_t count = triangles(sector, NULL, 0);
#ifdef P2_SCENE_CHECK_BUILD
            expect(count);
#else
            put(sector + 0x98, count);
            MEM32(sector + 0xB0) += count / 3;
            row = rows;
#endif
        }
        g_eax = row; g_ecx = ecx; g_edx = edx;
    }
#ifdef P2_SCENE_CHECK_BUILD
    else if (g_eax == rows) compare("all triangles", sector + 0x98, MEM32(sector + 0xB0));
#endif
}
