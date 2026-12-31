/* The picture of the controls, "How to Play" (p2misc.Vital_Keys), is one of an Xbox controller, a keyboard and a mouse. The port's own (tools/how_to_play.py)
 * takes its place in what the game reads from p2Misc.utx; the file stays as it is. Each language of the game has another file, with the picture elsewhere and as
 * DXT1 or DXT3, so it is looked for in the package's lists. The port's picture is DXT1 whose colors are right in DXT3 too, where the opacity stands before
 * them. It is read piece by piece, so it takes no memory. */
#include "shim.h"
#include "blocks.h"
#include <stdio.h>
#include <strings.h>

#ifdef __vita__
#define PICTURE "app0:how_to_play.bin"
#else
#define PICTURE getenv("P2_HOW_TO_PLAY")
#endif
enum { SIDE = 1024, LENGTH = SIDE * SIDE / 2, DXT1 = 3, DXT3 = 7 };

static uint32_t known;                      /* the file's number (blocks_file) */
static int64_t place;                       /* where the picture lies in it, 0: not found */
static uint32_t wide;                       /* bytes for 4 x 4 dots: 8 or 16 */

static uint32_t word(FILE *f) { uint8_t b[4] = {0}; if (fread(b, 1, 4, f) != 4) return 0; return b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24; }
static int32_t number(FILE *f)              /* the package's short form of a number */
{
    int c = fgetc(f);
    const int minus = c & 0x80;
    uint32_t v = (uint32_t)c & 0x3F;
    if (c & 0x40) for (int shift = 6; shift < 32; shift += 7) { c = fgetc(f); v |= ((uint32_t)c & 0x7F) << shift; if (!(c & 0x80)) break; }
    return minus ? -(int32_t)v : (int32_t)v;
}

/* Only what a texture has: numbers, switches and structures. Leaves the file at the picture's data. */
static int read_texture(FILE *f, const char (*names)[24], uint32_t name_count)
{
    uint32_t format = 0, across = 0, down = 0;
    for (int n = 0; n < 64; ++n) {
        const uint32_t name = (uint32_t)number(f);
        if (name >= name_count) return 0;
        if (!strcasecmp(names[name], "None")) break;
        const int info = fgetc(f), kind = info & 15, size_kind = info >> 4 & 7;
        static const uint8_t sizes[5] = {1, 2, 4, 12, 16};
        if (kind == 10) number(f);          /* which structure */
        uint32_t size = size_kind < 5 ? sizes[size_kind] : size_kind == 5 ? (uint32_t)fgetc(f) : size_kind == 6 ? 0 : word(f);
        if (size_kind == 6) { size = (uint32_t)fgetc(f); size |= (uint32_t)fgetc(f) << 8; }
        if (kind == 3) continue;            /* a switch has its value in `info` */
        if (info & 0x80) fgetc(f);          /* which of an array */
        uint32_t value = 0;
        for (uint32_t i = 0; i < size; ++i) { const uint32_t c = (uint32_t)fgetc(f); if (i < 4) value |= (c & 255) << 8 * i; }
        if (!strcasecmp(names[name], "Format")) format = value;
        if (!strcasecmp(names[name], "USize")) across = value;
        if (!strcasecmp(names[name], "VSize")) down = value;
    }
    wide = format == DXT1 ? 8 : 16;
    if ((format != DXT1 && format != DXT3) || across != SIDE || down != SIDE || number(f) < 1) return 0;
    word(f);                                /* where the largest picture ends */
    return number(f) == SIDE * SIDE / 16 * (int32_t)wide;
}

/* The game opens one of its files. */
void how_to_play_file(const char *path, uint32_t file)
{
    static const char end[] = "/p2misc.utx";
    const size_t length = strlen(path);
    if (known || length < sizeof end - 1 || strcasecmp(path + length - (sizeof end - 1), end)) return;
    known = file;
    FILE *f = fopen(path, "rb");
    if (!f) return;
    word(f); word(f); word(f);
    const uint32_t name_count = word(f), names_at = word(f), exports = word(f), exports_at = word(f);
    char (*names)[24] = name_count < 100000 ? calloc(name_count + 1, sizeof *names) : NULL;
    fseek(f, (long)names_at, SEEK_SET);
    for (uint32_t i = 0; names && i < name_count; ++i) {
        const int32_t n = number(f);
        for (int32_t k = 0; k < n; ++k) { const int c = fgetc(f); if (k < 23) names[i][k] = (char)c; }
        word(f);
    }
    fseek(f, (long)exports_at, SEEK_SET);
    for (uint32_t i = 0; names && i < exports && !place; ++i) {
        number(f); number(f); word(f);      /* its class, what it extends, its group */
        const uint32_t name = (uint32_t)number(f);
        word(f);
        const int32_t size = number(f), at = size ? number(f) : 0;
        if (feof(f)) break;
        if (name >= name_count || strcasecmp(names[name], "Vital_Keys") || size < LENGTH) continue;
        fseek(f, at, SEEK_SET);
        if (read_texture(f, (const char (*)[24])names, name_count)) place = ftell(f);
        break;
    }
    if (place) host_log("the picture of the controls is at %X, %u bytes a block\n", (unsigned)place, (unsigned)wide);
    else host_log("%s: no picture of the controls found\n", path);
    free(names);
    fclose(f);
}

/* The game has read `size` bytes from there. */
void how_to_play_read(uint32_t file, int64_t at, uint8_t *to, uint32_t size)
{
    if (file != known || !place || at >= place + (int64_t)LENGTH / 8 * wide || at + size <= place) return;
    const int64_t from = at > place ? at : place, end = at + size < place + (int64_t)LENGTH / 8 * wide ? at + size : place + (int64_t)LENGTH / 8 * wide;
    const uint32_t first = (uint32_t)((from - place) / wide), last = (uint32_t)((end - 1 - place) / wide);
    const char *path = PICTURE;
    FILE *f = path ? fopen(path, "rb") : NULL;
    uint8_t *new = f ? malloc(8 * (last - first + 1)) : NULL;
    if (new && !fseek(f, (long)(8 * first), SEEK_SET) && fread(new, 8, last - first + 1, f) == last - first + 1)
        for (int64_t i = from; i < end; ++i) {
            const uint32_t inside = (uint32_t)((i - place) % wide), block = (uint32_t)((i - place) / wide) - first;
            to[i - at] = wide == 16 && inside < 8 ? 0xFF : new[8 * block + inside % 8];
        }
    else host_log("the picture of the controls is missing in the app\n");
    free(new);
    if (f) fclose(f);
}
