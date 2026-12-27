/* Decodes Ogg Vorbis, the format of the game's music. Written from the Vorbis I specification; the comments name its chapters.
 * Only what the game needs: reading from the start to the end, and starting again. tools/vorbis_check.py compares it with the
 * game's own vorbis.dll. */
#include "vorbis.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PI 3.14159265358979323846
#define MAX_CHANNELS 8
#define FAST_BITS 10

typedef struct {
    int dimensions, entries;
    uint8_t *lengths;
    int16_t *fast;                          /* by the next FAST_BITS bits: the entry, or -1 */
    uint32_t *codes;                        /* the longer codes, first bit highest, sorted */
    int32_t *sorted;                        /* and their entries */
    int long_codes;
    float *vectors;                         /* entries * dimensions, or NULL */
} codebook;

typedef struct {
    int partitions, multiplier, points;
    uint8_t class_of[32], dimensions[16], subclasses[16], master[16];
    int16_t books[16][8];
    uint16_t x[256];
    uint8_t order[256], low[256], high[256];
} floor1;

typedef struct { int type, begin, end, size, classes, classbook; uint8_t cascade[64]; int16_t books[64][8]; } residue;
typedef struct { int submaps, couplings; uint8_t magnitude[256], angle[256], mux[MAX_CHANNELS], floor[16], residue[16]; } mapping;
typedef struct { int n; float *twiddle, *window; uint16_t *reversed; } transform;

struct vorbis {
    FILE *file;
    long audio_at;                          /* where the first page with sound starts */
    int64_t length;
    int channels, rate, block[2];
    int book_count, floor_count, residue_count, mapping_count, mode_count;
    codebook *books;
    floor1 *floors;
    residue *residues;
    mapping *mappings;
    uint8_t mode_long[64], mode_mapping[64];
    transform transforms[2];
    /* the Ogg pages */
    uint8_t segments[255];
    int segment_count, segment;
    int serial_known; uint32_t serial;
    /* the packet and the place in it */
    uint8_t *packet; int packet_size, packet_room, bit_end, bit;
    int past_end;
    /* sound */
    float *now[MAX_CHANNELS], *before[MAX_CHANNELS], *work;
    int previous;                           /* size of the block before, 0: none */
    int ready_at, ready;                    /* in now[]: finished frames */
    int64_t given;
    uint8_t *classes;
};

/* ------------------------------------------------------------------ Ogg pages */
static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static int next_page(vorbis *v)
{
    uint8_t head[27];
    for (;;) {
        if (fread(head, 1, 27, v->file) != 27 || memcmp(head, "OggS", 4)) return 0;
        v->segment_count = head[26];
        if (fread(v->segments, 1, head[26], v->file) != head[26]) return 0;
        v->segment = 0;
        if (!v->serial_known) { v->serial = le32(head + 14); v->serial_known = 1; }
        if (le32(head + 14) == v->serial) return 1;
        long skip = 0;
        for (int i = 0; i < head[26]; ++i) skip += v->segments[i];
        fseek(v->file, skip, SEEK_CUR);
    }
}

/* The next packet into v->packet. 0: there is none. */
static int next_packet(vorbis *v)
{
    v->packet_size = 0;
    for (;;) {
        while (v->segment >= v->segment_count) if (!next_page(v)) return 0;
        int size = 0, last = 0;
        while (v->segment < v->segment_count && !last) {
            const int s = v->segments[v->segment++];
            size += s;
            last = s < 255;
        }
        if (v->packet_size + size + 8 > v->packet_room) {
            const int room = (v->packet_size + size) * 2 + 4096;
            uint8_t *more = realloc(v->packet, (size_t)room);
            if (!more) return 0;
            v->packet = more;
            v->packet_room = room;
        }
        if (fread(v->packet + v->packet_size, 1, (size_t)size, v->file) != (size_t)size) return 0;
        v->packet_size += size;
        if (!last) continue;
        memset(v->packet + v->packet_size, 0, 8);       /* peek() reads ahead */
        v->bit = 0;
        v->bit_end = v->packet_size * 8;
        v->past_end = 0;
        return 1;
    }
}

/* ----------------------------------------------------------- bits (chapter 2) */
static inline uint32_t peek(const vorbis *v)
{
    const int byte = v->bit >> 3;
    if (byte > v->packet_size) return 0;
    uint64_t word;
    memcpy(&word, v->packet + byte, 8);
    return (uint32_t)(word >> (v->bit & 7));
}
static inline void skip(vorbis *v, int count)
{
    v->bit += count;
    if (v->bit > v->bit_end) { v->past_end = 1; v->bit = v->bit_end; }
}
static uint32_t bits(vorbis *v, int count)
{
    if (!count) return 0;
    const uint32_t value = peek(v);
    if (v->bit + count > v->bit_end) { v->past_end = 1; v->bit = v->bit_end; return 0; }
    v->bit += count;
    return count == 32 ? value : value & ((1u << count) - 1);
}
static int ilog(uint32_t x) { return x ? 32 - __builtin_clz(x) : 0; }
static uint32_t turned(uint32_t x)
{
    x = (x >> 1 & 0x55555555u) | (x & 0x55555555u) << 1;
    x = (x >> 2 & 0x33333333u) | (x & 0x33333333u) << 2;
    x = (x >> 4 & 0x0F0F0F0Fu) | (x & 0x0F0F0F0Fu) << 4;
    return __builtin_bswap32(x);
}

/* ------------------------------------------------------ codebooks (chapter 3) */
typedef struct { uint32_t code; int32_t entry; } code_of;
static int by_code(const void *a, const void *b)
{
    const uint32_t x = ((const code_of *)a)->code, y = ((const code_of *)b)->code;
    return x < y ? -1 : x > y;
}

static int make_codes(codebook *b)
{
    uint32_t next[33] = {0};                /* the lowest free code of each length, first bit highest; 0: none is free */
    int first = 1, used = 0, only = -1;
    code_of *longer = malloc(sizeof *longer * (size_t)(b->entries + 1));
    b->fast = malloc(sizeof *b->fast << FAST_BITS);
    if (!longer || !b->fast) { free(longer); return 0; }
    memset(b->fast, 0xFF, sizeof *b->fast << FAST_BITS);
    b->long_codes = 0;
    for (int i = 0; i < b->entries; ++i) {
        const int length = b->lengths[i];
        uint32_t code = 0;
        if (!length) continue;
        ++used;
        only = i;
        if (first) {
            first = 0;
            for (int l = 1; l <= length; ++l) next[l] = 1u << (32 - l);
        } else {
            int from = length;
            while (from > 0 && !next[from]) --from;
            if (!from) { free(longer); return 0; }          /* more codes than fit */
            code = next[from];
            next[from] = 0;
            for (int l = from + 1; l <= length; ++l) next[l] = code + (1u << (32 - l));
        }
        if (length <= FAST_BITS && i < 32768) {
            for (uint32_t at = turned(code); at < 1u << FAST_BITS; at += 1u << length) b->fast[at] = (int16_t)i;
        } else longer[b->long_codes++] = (code_of){code, i};
    }
    if (used == 1) for (int i = 0; i < 1 << FAST_BITS; ++i) b->fast[i] = (int16_t)only;       /* one entry: any bit means it */
    qsort(longer, (size_t)b->long_codes, sizeof *longer, by_code);
    b->codes = malloc(4 * (size_t)(b->long_codes + 1));
    b->sorted = malloc(4 * (size_t)(b->long_codes + 1));
    if (!b->codes || !b->sorted) { free(longer); return 0; }
    for (int i = 0; i < b->long_codes; ++i) { b->codes[i] = longer[i].code; b->sorted[i] = longer[i].entry; }
    free(longer);
    return 1;
}

static float float32(uint32_t x)            /* 9.2.2 */
{
    const float mantissa = (float)(x & 0x1FFFFF);
    return ldexpf(x & 0x80000000u ? -mantissa : mantissa, (int)(x >> 21 & 0x3FF) - 788);
}

static int read_codebook(vorbis *v, codebook *b)
{
    if (bits(v, 24) != 0x564342) return 0;
    b->dimensions = (int)bits(v, 16);
    b->entries = (int)bits(v, 24);
    if (!b->entries || v->past_end) return 0;
    b->lengths = calloc(1, (size_t)b->entries);
    if (!b->lengths) return 0;
    if (bits(v, 1)) {                       /* ordered */
        int length = (int)bits(v, 5) + 1;
        for (int i = 0; i < b->entries; ++length) {
            const int count = (int)bits(v, ilog((uint32_t)(b->entries - i)));
            if (count > b->entries - i || length > 32 || v->past_end) return 0;
            memset(b->lengths + i, length, (size_t)count);
            i += count;
        }
    } else {
        const int sparse = (int)bits(v, 1);
        for (int i = 0; i < b->entries; ++i) if (!sparse || bits(v, 1)) b->lengths[i] = (uint8_t)(bits(v, 5) + 1);
    }
    if (v->past_end || !make_codes(b)) return 0;
    const int lookup = (int)bits(v, 4);
    if (!lookup) return 1;
    if (lookup > 2 || !b->dimensions) return 0;
    const float least = float32(bits(v, 32)), step = float32(bits(v, 32));
    const int width = (int)bits(v, 4) + 1, sums = (int)bits(v, 1);
    int count = b->entries * b->dimensions;
    if (lookup == 1) {                      /* the largest whose power still fits */
        for (count = 1;; ++count) {
            int64_t power = 1;
            for (int d = 0; d < b->dimensions && power <= b->entries; ++d) power *= count + 1;
            if (power > b->entries) break;
        }
    }
    uint16_t *values = malloc(2 * (size_t)count);
    b->vectors = malloc(sizeof(float) * (size_t)b->entries * (size_t)b->dimensions);
    if (!values || !b->vectors) { free(values); return 0; }
    for (int i = 0; i < count; ++i) values[i] = (uint16_t)bits(v, width);
    for (int i = 0; i < b->entries; ++i) {
        float last = 0;
        int divisor = 1;
        for (int d = 0; d < b->dimensions; ++d) {
            const int at = lookup == 1 ? i / divisor % count : i * b->dimensions + d;
            const float value = values[at] * step + least + last;
            b->vectors[i * b->dimensions + d] = value;
            if (sums) last = value;
            if (lookup == 1 && divisor <= b->entries) divisor *= count;
        }
    }
    free(values);
    return !v->past_end;
}

static inline int entry_of(vorbis *v, const codebook *b)
{
    const uint32_t ahead = peek(v);
    const int fast = b->fast[ahead & ((1u << FAST_BITS) - 1)];
    if (fast >= 0) {
        skip(v, b->lengths[fast]);
        return v->past_end ? -1 : fast;
    }
    if (!b->long_codes) { v->past_end = 1; return -1; }
    const uint32_t code = turned(ahead);
    int low = 0, high = b->long_codes;
    while (high - low > 1) {
        const int middle = (low + high) / 2;
        if (b->codes[middle] <= code) low = middle; else high = middle;
    }
    const int entry = b->sorted[low], length = b->lengths[entry];
    if ((code ^ b->codes[low]) >> (32 - length)) { v->past_end = 1; return -1; }
    skip(v, length);
    return v->past_end ? -1 : entry;
}

/* ------------------------------------------------------------ headers (chapter 4) */
static int read_floor(vorbis *v, floor1 *f)
{
    if (bits(v, 16) != 1) return 0;         /* type 0 is of the first test versions only */
    int most = -1;
    f->partitions = (int)bits(v, 5);
    for (int i = 0; i < f->partitions; ++i) {
        f->class_of[i] = (uint8_t)bits(v, 4);
        if (f->class_of[i] > most) most = f->class_of[i];
    }
    for (int c = 0; c <= most; ++c) {
        f->dimensions[c] = (uint8_t)(bits(v, 3) + 1);
        f->subclasses[c] = (uint8_t)bits(v, 2);
        if (f->subclasses[c]) f->master[c] = (uint8_t)bits(v, 8);
        if (f->subclasses[c] && f->master[c] >= v->book_count) return 0;
        for (int s = 0; s < 1 << f->subclasses[c]; ++s) {
            f->books[c][s] = (int16_t)((int)bits(v, 8) - 1);
            if (f->books[c][s] >= v->book_count) return 0;
        }
    }
    f->multiplier = (int)bits(v, 2) + 1;
    const int range = (int)bits(v, 4);
    f->x[0] = 0;
    f->x[1] = (uint16_t)(1u << range);
    f->points = 2;
    for (int i = 0; i < f->partitions; ++i)
        for (int d = 0; d < f->dimensions[f->class_of[i]]; ++d) {
            if (f->points >= 250) return 0;
            f->x[f->points++] = (uint16_t)bits(v, range);
        }
    for (int i = 0; i < f->points; ++i) {
        int at = i;
        for (; at > 0 && f->x[f->order[at - 1]] > f->x[i]; --at) f->order[at] = f->order[at - 1];
        f->order[at] = (uint8_t)i;
    }
    for (int i = 2; i < f->points; ++i) {   /* the nearest points below and above among those before */
        int low = 0, high = 1;
        for (int j = 0; j < i; ++j) {
            if (f->x[j] < f->x[i] && f->x[j] > f->x[low]) low = j;
            if (f->x[j] > f->x[i] && f->x[j] < f->x[high]) high = j;
        }
        f->low[i] = (uint8_t)low;
        f->high[i] = (uint8_t)high;
    }
    return !v->past_end;
}

static int read_residue(vorbis *v, residue *r)
{
    r->type = (int)bits(v, 16);
    r->begin = (int)bits(v, 24);
    r->end = (int)bits(v, 24);
    r->size = (int)bits(v, 24) + 1;
    r->classes = (int)bits(v, 6) + 1;
    r->classbook = (int)bits(v, 8);
    if (r->type > 2 || r->classbook >= v->book_count || r->end < r->begin) return 0;
    for (int i = 0; i < r->classes; ++i) {
        const uint32_t low = bits(v, 3);
        r->cascade[i] = (uint8_t)(low | (bits(v, 1) ? bits(v, 5) << 3 : 0));
    }
    for (int i = 0; i < r->classes; ++i)
        for (int j = 0; j < 8; ++j) {
            r->books[i][j] = r->cascade[i] >> j & 1 ? (int16_t)bits(v, 8) : -1;
            if (r->books[i][j] >= v->book_count || (r->books[i][j] >= 0 && !v->books[r->books[i][j]].vectors)) return 0;
        }
    return !v->past_end && v->books[r->classbook].dimensions > 0;
}

static int read_mapping(vorbis *v, mapping *m)
{
    if (bits(v, 16)) return 0;
    m->submaps = bits(v, 1) ? (int)bits(v, 4) + 1 : 1;
    if (bits(v, 1)) {
        const int width = ilog((uint32_t)(v->channels - 1));
        m->couplings = (int)bits(v, 8) + 1;
        for (int i = 0; i < m->couplings; ++i) {
            m->magnitude[i] = (uint8_t)bits(v, width);
            m->angle[i] = (uint8_t)bits(v, width);
            if (m->magnitude[i] >= v->channels || m->angle[i] >= v->channels || m->magnitude[i] == m->angle[i]) return 0;
        }
    }
    if (bits(v, 2)) return 0;
    if (m->submaps > 1) for (int c = 0; c < v->channels; ++c) if ((m->mux[c] = (uint8_t)bits(v, 4)) >= m->submaps) return 0;
    for (int s = 0; s < m->submaps; ++s) {
        bits(v, 8);
        m->floor[s] = (uint8_t)bits(v, 8);
        m->residue[s] = (uint8_t)bits(v, 8);
        if (m->floor[s] >= v->floor_count || m->residue[s] >= v->residue_count) return 0;
    }
    return !v->past_end;
}

static int make_transform(transform *t, int n)
{
    const int quarter = n / 4;
    t->n = n;
    t->twiddle = malloc(sizeof(float) * (size_t)n);
    t->window = malloc(sizeof(float) * (size_t)n / 2);
    t->reversed = malloc(2 * (size_t)quarter);
    if (!t->twiddle || !t->window || !t->reversed) return 0;
    for (int i = 0; i < quarter; ++i) {     /* turning before and after, then the roots for the Fourier transform of n / 4 */
        t->twiddle[2 * i] = (float)cos(2 * PI * (i + 0.125) / n);
        t->twiddle[2 * i + 1] = (float)sin(2 * PI * (i + 0.125) / n);
        t->twiddle[2 * quarter + 2 * i] = (float)cos(2 * PI * i / quarter);
        t->twiddle[2 * quarter + 2 * i + 1] = (float)sin(2 * PI * i / quarter);
    }
    for (int i = 0; i < n / 2; ++i) {
        const double s = sin((i + 0.5) / n * PI);
        t->window[i] = (float)sin(PI / 2 * s * s);
    }
    const int width = ilog((uint32_t)quarter) - 1;
    for (int i = 0; i < quarter; ++i) t->reversed[i] = (uint16_t)(width ? turned((uint32_t)i) >> (32 - width) : 0);
    return 1;
}

static int header(vorbis *v, int type)
{
    if (!next_packet(v) || bits(v, 8) != (uint32_t)type) return 0;
    for (int i = 0; i < 6; ++i) if (bits(v, 8) != (uint32_t)"vorbis"[i]) return 0;
    return 1;
}

static int read_headers(vorbis *v)
{
    if (!header(v, 1) || bits(v, 32)) return 0;
    v->channels = (int)bits(v, 8);
    v->rate = (int)bits(v, 32);
    bits(v, 32); bits(v, 32); bits(v, 32);
    v->block[0] = 1 << bits(v, 4);
    v->block[1] = 1 << bits(v, 4);
    if (!v->channels || v->channels > MAX_CHANNELS || v->rate <= 0 || v->block[0] < 64 || v->block[1] > 8192 || v->block[0] > v->block[1] || !bits(v, 1)) return 0;
    if (!header(v, 3) || !header(v, 5)) return 0;
    v->book_count = (int)bits(v, 8) + 1;
    v->books = calloc((size_t)v->book_count, sizeof *v->books);
    if (!v->books) return 0;
    for (int i = 0; i < v->book_count; ++i) if (!read_codebook(v, &v->books[i])) return 0;
    for (int i = (int)bits(v, 6) + 1; i > 0; --i) if (bits(v, 16)) return 0;
    v->floor_count = (int)bits(v, 6) + 1;
    v->floors = calloc((size_t)v->floor_count, sizeof *v->floors);
    if (!v->floors) return 0;
    for (int i = 0; i < v->floor_count; ++i) if (!read_floor(v, &v->floors[i])) return 0;
    v->residue_count = (int)bits(v, 6) + 1;
    v->residues = calloc((size_t)v->residue_count, sizeof *v->residues);
    if (!v->residues) return 0;
    for (int i = 0; i < v->residue_count; ++i) if (!read_residue(v, &v->residues[i])) return 0;
    v->mapping_count = (int)bits(v, 6) + 1;
    v->mappings = calloc((size_t)v->mapping_count, sizeof *v->mappings);
    if (!v->mappings) return 0;
    for (int i = 0; i < v->mapping_count; ++i) if (!read_mapping(v, &v->mappings[i])) return 0;
    v->mode_count = (int)bits(v, 6) + 1;
    for (int i = 0; i < v->mode_count; ++i) {
        v->mode_long[i] = (uint8_t)bits(v, 1);
        if (bits(v, 16) || bits(v, 16)) return 0;
        v->mode_mapping[i] = (uint8_t)bits(v, 8);
        if (v->mode_mapping[i] >= v->mapping_count) return 0;
    }
    if (!bits(v, 1) || v->past_end) return 0;
    for (int c = 0; c < v->channels; ++c) {
        v->now[c] = calloc((size_t)v->block[1], sizeof(float));
        v->before[c] = calloc((size_t)v->block[1], sizeof(float));
        if (!v->now[c] || !v->before[c]) return 0;
    }
    v->work = malloc(sizeof(float) * (size_t)v->block[1]);
    v->classes = malloc((size_t)v->block[1] * MAX_CHANNELS + 512);
    return v->work && v->classes && make_transform(&v->transforms[0], v->block[0]) && make_transform(&v->transforms[1], v->block[1]);
}

/* The position on the last page is the length. */
static int64_t find_length(FILE *file)
{
    enum { TAIL = 70000 };                  /* more than the largest page */
    uint8_t *tail = malloc(TAIL);
    int64_t length = -1;
    if (!tail || fseek(file, 0, SEEK_END)) { free(tail); return -1; }
    const long size = ftell(file), from = size > TAIL ? size - TAIL : 0;
    fseek(file, from, SEEK_SET);
    const int count = (int)fread(tail, 1, TAIL, file);
    for (int i = count - 27; i >= 0; --i)
        if (!memcmp(tail + i, "OggS", 4) && !(le32(tail + i + 6) == 0xFFFFFFFFu && le32(tail + i + 10) == 0xFFFFFFFFu)) {
            length = (int64_t)(le32(tail + i + 6) | (uint64_t)le32(tail + i + 10) << 32);
            break;
        }
    free(tail);
    return length;
}

vorbis *vorbis_open(FILE *file)
{
    vorbis *v = calloc(1, sizeof *v);
    if (!v) return NULL;
    v->file = file;
    v->length = find_length(file);
    fseek(file, 0, SEEK_SET);
    if (!read_headers(v)) { vorbis_close(v); return NULL; }
    v->audio_at = ftell(file);              /* the headers end their page, so the next one starts here */
    return v;
}

void vorbis_close(vorbis *v)
{
    if (!v) return;
    for (int i = 0; v->books && i < v->book_count; ++i) {
        codebook *b = &v->books[i];
        free(b->lengths); free(b->fast); free(b->codes); free(b->sorted); free(b->vectors);
    }
    for (int i = 0; i < 2; ++i) { free(v->transforms[i].twiddle); free(v->transforms[i].window); free(v->transforms[i].reversed); }
    for (int c = 0; c < MAX_CHANNELS; ++c) { free(v->now[c]); free(v->before[c]); }
    free(v->books); free(v->floors); free(v->residues); free(v->mappings); free(v->packet); free(v->work); free(v->classes);
    free(v);
}

int vorbis_channels(const vorbis *v) { return v->channels; }
int vorbis_rate(const vorbis *v) { return v->rate; }
int64_t vorbis_length(const vorbis *v) { return v->length; }
void vorbis_rewind(vorbis *v)
{
    fseek(v->file, v->audio_at, SEEK_SET);
    v->segment = v->segment_count = 0;
    v->previous = v->ready = 0;
    v->given = 0;
}

/* ------------------------------------------------------------- floor (chapter 7) */
static float decibels[256];
__attribute__((constructor)) static void fill_decibels(void)
{
    for (int i = 0; i < 256; ++i) decibels[i] = (float)pow(10, (i - 255) * (140.0 / 256) / 20);
}

/* The curve's heights, before they are turned into a curve. 0: the channel is silent. */
static int floor_heights(vorbis *v, const floor1 *f, int16_t *y)
{
    static const int16_t ranges[4] = {256, 128, 86, 64};
    const int range = ranges[f->multiplier - 1], width = ilog((uint32_t)(range - 1));
    int raw[256], at = 2;
    uint8_t used[256] = {1, 1};
    if (!bits(v, 1)) return 0;
    raw[0] = (int)bits(v, width);
    raw[1] = (int)bits(v, width);
    for (int p = 0; p < f->partitions; ++p) {
        const int c = f->class_of[p], step = f->subclasses[c];
        int value = step ? entry_of(v, &v->books[f->master[c]]) : 0;
        if (value < 0) return 0;
        for (int d = 0; d < f->dimensions[c]; ++d, value >>= step) {
            const int book = f->books[c][value & ((1 << step) - 1)];
            raw[at++] = book >= 0 ? entry_of(v, &v->books[book]) : 0;
        }
    }
    if (v->past_end) return 0;
    int heights[256] = {raw[0], raw[1]};
    for (int i = 2; i < f->points; ++i) {
        const int low = f->low[i], high = f->high[i], dy = heights[high] - heights[low], dx = f->x[high] - f->x[low];
        const int off = abs(dy) * (f->x[i] - f->x[low]) / dx, guess = dy < 0 ? heights[low] - off : heights[low] + off;
        const int above = range - guess, below = guess, room = 2 * (above < below ? above : below), value = raw[i];
        used[i] = value != 0;
        if (!value) { heights[i] = guess; continue; }
        used[low] = used[high] = 1;
        if (value >= room) heights[i] = above > below ? value - below + guess : guess - value + above - 1;
        else heights[i] = value & 1 ? guess - (value + 1) / 2 : guess + value / 2;
    }
    for (int i = 0; i < f->points; ++i) y[i] = (int16_t)(used[i] ? heights[i] : -1);
    return 1;
}

static void multiply_floor(const floor1 *f, const int16_t *y, float *spectrum, int half)
{
    int x0 = 0, y0 = y[0] * f->multiplier;
    for (int i = 1; i < f->points && x0 < half; ++i) {
        const int point = f->order[i];
        if (y[point] < 0) continue;
        const int x1 = f->x[point], y1 = y[point] * f->multiplier, dx = x1 - x0, dy = y1 - y0;
        if (dx <= 0) continue;
        const int base = dy / dx, step = dy < 0 ? base - 1 : base + 1, rest = abs(dy) - abs(base) * dx, end = x1 < half ? x1 : half;
        int error = 0, height = y0;
        for (int x = x0; x < end; ++x) {
            spectrum[x] *= decibels[height & 255];
            error += rest;
            if (error >= dx) { error -= dx; height += step; } else height += base;
        }
        x0 = x1; y0 = y1;
    }
    for (int x = x0; x < half; ++x) spectrum[x] *= decibels[y0 & 255];
}

/* ----------------------------------------------------------- residue (chapter 8) */
/* Types 0 and 1 have a vector for each channel; type 2 has one for all, with the channels interleaved. */
static void add_residue(vorbis *v, const residue *r, float **to, const uint8_t *silent, int channels, int half)
{
    const codebook *classbook = &v->books[r->classbook];
    const int per_word = classbook->dimensions, together = r->type == 2, vectors = together ? 1 : channels;
    const int length = together ? half * channels : half, begin = r->begin < length ? r->begin : length, end = r->end < length ? r->end : length;
    const int parts = (end - begin) / r->size;
    if (parts <= 0) return;
    if (together) {
        int any = 0;
        for (int c = 0; c < channels; ++c) any |= !silent[c];
        if (!any) return;
    }
    const int row = parts + per_word;
    if ((size_t)row * (size_t)vectors > (size_t)v->block[1] * MAX_CHANNELS + 512) return;
    for (int pass = 0; pass < 8; ++pass)
        for (int part = 0; part < parts;) {
            if (!pass)
                for (int c = 0; c < vectors; ++c) {
                    if (!together && silent[c]) continue;
                    int value = entry_of(v, classbook);
                    if (value < 0) return;
                    for (int i = per_word - 1; i >= 0; --i) { v->classes[c * row + part + i] = (uint8_t)(value % r->classes); value /= r->classes; }
                }
            for (int i = 0; i < per_word && part < parts; ++i, ++part)
                for (int c = 0; c < vectors; ++c) {
                    if (!together && silent[c]) continue;
                    const int book = r->books[v->classes[c * row + part]][pass];
                    if (book < 0) continue;
                    const codebook *b = &v->books[book];
                    const int size = b->dimensions, at = begin + part * r->size;
                    if (together && channels == 2) {
                        float *left = to[0], *right = to[1];
                        for (int j = 0; j < r->size; j += size) {
                            const int entry = entry_of(v, b);
                            if (entry < 0) return;
                            const float *from = b->vectors + entry * size;
                            for (int d = 0; d < size && at + j + d < end; ++d) {
                                const int k = at + j + d;
                                if (k & 1) right[k >> 1] += from[d]; else left[k >> 1] += from[d];
                            }
                        }
                    } else if (together) {
                        for (int j = 0; j < r->size; j += size) {
                            const int entry = entry_of(v, b);
                            if (entry < 0) return;
                            for (int d = 0; d < size && at + j + d < end; ++d) to[(at + j + d) % channels][(at + j + d) / channels] += b->vectors[entry * size + d];
                        }
                    } else if (r->type == 1) {
                        for (int j = 0; j < r->size; j += size) {
                            const int entry = entry_of(v, b);
                            if (entry < 0) return;
                            for (int d = 0; d < size && at + j + d < end; ++d) to[c][at + j + d] += b->vectors[entry * size + d];
                        }
                    } else {
                        const int step = r->size / size;
                        for (int j = 0; j < step; ++j) {
                            const int entry = entry_of(v, b);
                            if (entry < 0) return;
                            for (int d = 0; d < size; ++d) to[c][at + j + d * step] += b->vectors[entry * size + d];
                        }
                    }
                }
        }
}

/* ---------------------------------------------- the inverse transform (chapter 1.3.2) */
/* n / 2 numbers of a spectrum become n of sound, by a Fourier transform of n / 4 complex numbers. */
static void inverse(const transform *t, float *data, float *work)
{
    const int n = t->n, half = n / 2, quarter = n / 4, eighth = n / 8;
    const float *turn = t->twiddle, *root = t->twiddle + half;
    for (int i = 0; i < quarter; ++i) {
        const float a = data[2 * i], b = data[half - 1 - 2 * i], c = turn[2 * i], s = turn[2 * i + 1];
        const int at = 2 * t->reversed[i];
        work[at] = b * c - a * s;           /* (b + i a) (c + i s) */
        work[at + 1] = b * s + a * c;
    }
    for (int i = 0; i + 1 < quarter; i += 2) {
        float *p = work + 2 * i;
        const float r = p[2], m = p[3];
        p[2] = p[0] - r; p[3] = p[1] - m; p[0] += r; p[1] += m;
    }
    for (int size = 4; size <= quarter; size *= 2) {
        const int middle = size / 2, step = quarter / size;
        for (int from = 0; from < quarter; from += size) {
            float *restrict p = work + 2 * from, *restrict q = p + 2 * middle;
            const float *w = root;
            for (int i = 0; i < middle; ++i, w += 2 * step) {
                const float r = q[2 * i] * w[0] - q[2 * i + 1] * w[1], m = q[2 * i] * w[1] + q[2 * i + 1] * w[0];
                q[2 * i] = p[2 * i] - r; q[2 * i + 1] = p[2 * i + 1] - m;
                p[2 * i] += r; p[2 * i + 1] += m;
            }
        }
    }
    for (int i = 0; i < quarter; ++i) {
        const float a = work[2 * i], b = work[2 * i + 1], c = turn[2 * i], s = turn[2 * i + 1];
        work[2 * i] = a * c - b * s;
        work[2 * i + 1] = a * s + b * c;
    }
    /* The result has two halves, each a mirror of itself. */
    for (int i = 0; i < eighth; ++i) {
        const float a = work[2 * (eighth + i)], b = work[2 * (eighth + i) + 1], c = work[2 * (eighth - 1 - i)], d = work[2 * (eighth - 1 - i) + 1];
        const float even = b, odd = -c;
        data[2 * i] = even;
        data[half - 1 - 2 * i] = -even;
        data[2 * i + 1] = odd;
        data[half - 2 - 2 * i] = -odd;
        data[half + 2 * i] = a;
        data[n - 1 - 2 * i] = a;
        data[half + 2 * i + 1] = -d;
        data[n - 2 - 2 * i] = -d;
    }
}

/* --------------------------------------------------------- one packet (chapter 4.3) */
/* Leaves the finished frames in now[], from ready_at on. 0: no more packets. */
static int decode_packet(vorbis *v)
{
    if (!next_packet(v)) return 0;
    v->ready = 0;
    if (bits(v, 1)) return 1;               /* not sound */
    const int mode = (int)bits(v, ilog((uint32_t)(v->mode_count - 1)));
    if (mode >= v->mode_count || v->past_end) return 1;
    const int longer = v->mode_long[mode], n = v->block[longer], half = n / 2;
    const mapping *m = &v->mappings[v->mode_mapping[mode]];
    if (longer) bits(v, 2);                 /* the neighbours' sizes; what came before is known, and the next one says so itself */

    int16_t heights[MAX_CHANNELS][256];
    uint8_t silent[MAX_CHANNELS], skipped[MAX_CHANNELS];
    float *kept;
    for (int c = 0; c < v->channels; ++c) {
        kept = v->before[c]; v->before[c] = v->now[c]; v->now[c] = kept;
        skipped[c] = silent[c] = !floor_heights(v, &v->floors[m->floor[m->mux[c]]], heights[c]);
        memset(v->now[c], 0, sizeof(float) * (size_t)half);
    }
    v->past_end = 0;
    for (int i = 0; i < m->couplings; ++i)
        if (!skipped[m->magnitude[i]] || !skipped[m->angle[i]]) skipped[m->magnitude[i]] = skipped[m->angle[i]] = 0;
    for (int s = 0; s < m->submaps; ++s) {
        float *to[MAX_CHANNELS];
        uint8_t none[MAX_CHANNELS];
        int count = 0;
        for (int c = 0; c < v->channels; ++c) if (m->mux[c] == s) { to[count] = v->now[c]; none[count++] = skipped[c]; }
        if (count) add_residue(v, &v->residues[m->residue[s]], to, none, count, half);
    }
    for (int i = m->couplings - 1; i >= 0; --i) {
        float *restrict magnitude = v->now[m->magnitude[i]], *restrict angle = v->now[m->angle[i]];
        for (int k = 0; k < half; ++k) {
            const float a = magnitude[k], b = angle[k];
            const float together = a > 0 ? a - fabsf(b) : a + fabsf(b);
            magnitude[k] = b > 0 ? a : together;
            angle[k] = b > 0 ? together : a;
        }
    }
    /* Overlaps the first half with the second half of the block before. */
    const int before = v->previous, small = before && before < n ? before : n;
    const transform *shape = &v->transforms[small == v->block[1]];
    const int slope = small / 2, start = n / 4 - small / 4, old_start = before * 3 / 4 - small / 4;
    for (int c = 0; c < v->channels; ++c) {
        float *restrict now = v->now[c];
        const float *restrict old = v->before[c];
        if (silent[c]) memset(now, 0, sizeof(float) * (size_t)n);
        else {
            multiply_floor(&v->floors[m->floor[m->mux[c]]], heights[c], now, half);
            inverse(&v->transforms[longer], now, v->work);
        }
        if (!before) continue;
        for (int i = 0; i < slope; ++i) now[start + i] = now[start + i] * shape->window[i] + old[old_start + i] * shape->window[slope - 1 - i];
    }
    if (before) {
        const int alone = before / 4 - small / 4;               /* frames of the old block that nothing overlaps */
        if (alone) {
            /* now[] holds block[1] numbers, a short block uses n of them: move it up. */
            for (int c = 0; c < v->channels; ++c) {
                memmove(v->now[c] + alone, v->now[c], sizeof(float) * (size_t)n);
                memcpy(v->now[c] + start, v->before[c] + before / 2, sizeof(float) * (size_t)alone);
            }
        }
        v->ready_at = start;
        v->ready = before / 4 + n / 4;
        if (alone) { v->previous = -n; return 1; }              /* moved back once its frames are out */
    }
    v->previous = n;
    return 1;
}

int vorbis_read(vorbis *v, int16_t *out, int frames)
{
    int done = 0;
    while (done < frames) {
        if (!v->ready) {
            if (v->previous < 0) {          /* a short block after a long one stands where decode_packet moved it */
                const int n = -v->previous, alone = v->block[1] / 4 - n / 4;
                for (int c = 0; c < v->channels; ++c) memmove(v->now[c], v->now[c] + alone, sizeof(float) * (size_t)n);
                v->previous = n;
            }
            if (!decode_packet(v)) break;
            continue;
        }
        int count = v->ready < frames - done ? v->ready : frames - done;
        if (v->length >= 0 && v->given + count > v->length) count = (int)(v->length - v->given);
        if (count <= 0) break;
        for (int c = 0; c < v->channels; ++c) {
            const float *from = v->now[c] + v->ready_at;
            int16_t *to = out + done * v->channels + c;
            for (int i = 0; i < count; ++i, to += v->channels) {
                const float value = from[i] * 32768.0f;
                *to = (int16_t)(value >= 32767.0f ? 32767 : value <= -32768.0f ? -32768 : (int)(value + (value < 0 ? -0.5f : 0.5f)));
            }
        }
        done += count;
        v->ready_at += count;
        v->ready -= count;
        v->given += count;
    }
    return done;
}
