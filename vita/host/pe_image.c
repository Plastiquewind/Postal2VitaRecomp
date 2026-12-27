/* Maps the game's PE images and binds their imports. The images are the player's own files, rebased when they were
 * lifted, so they are loaded at their preferred base and need no relocation. */
#include "host.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint16_t rd16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }

/* An address inside the image for an RVA range, or 0 when the range leaves it. */
static uint32_t at(const pe_image *image, uint32_t rva, uint32_t size)
{
    return rva && rva < image->size && size <= image->size - rva ? image->base + rva : 0;
}

static const char *string_at(const pe_image *image, uint32_t rva)
{
    uint32_t va = at(image, rva, 1);
    if (!va || !memchr((const void *)(uintptr_t)va, 0, image->base + image->size - va)) return NULL;
    return (const char *)(uintptr_t)va;
}

int pe_map(pe_image *image, const char *file, const uint8_t *raw, uint32_t raw_size)
{
    memset(image, 0, sizeof *image);
    if (raw_size < 0x40 || rd16(raw) != 0x5A4D) return -1;
    uint32_t nt = rd32(raw + 0x3C);
    if (nt > raw_size || raw_size - nt < 248 || rd32(raw + nt) != 0x4550) return -1;
    const uint8_t *optional = raw + nt + 24;
    uint32_t sections = rd16(raw + nt + 6), optional_size = rd16(raw + nt + 20);
    if (rd16(raw + nt + 4) != 0x14C || rd16(optional) != 0x10B) return -1;
    if (optional_size > raw_size - nt - 24 || sections * 40 > raw_size - nt - 24 - optional_size) return -1;

    uint32_t base = rd32(optional + 28), size = rd32(optional + 56), headers = rd32(optional + 60);
    if (headers > raw_size || headers > size || host_map_fixed(base, size)) return -2;
    memcpy((void *)(uintptr_t)base, raw, headers);
    const uint8_t *section = optional + optional_size;
    for (uint32_t i = 0; i < sections; ++i, section += 40) {
        uint32_t virtual_size = rd32(section + 8), rva = rd32(section + 12);
        uint32_t file_size = rd32(section + 16), offset = rd32(section + 20);
        if (virtual_size && file_size > virtual_size) file_size = virtual_size;
        if (!file_size) continue;
        if (offset > raw_size || file_size > raw_size - offset || rva > size || file_size > size - rva) return -3;
        memcpy((void *)(uintptr_t)(base + rva), raw + offset, file_size);
    }
    image->file = file;
    image->base = base;
    image->size = size;
    image->entry = rd32(optional + 16) ? base + rd32(optional + 16) : 0;
    image->exports = at(image, rd32(optional + 96), 40);
    return 0;
}

uint32_t pe_export(const pe_image *image, const char *name, uint32_t ordinal)
{
    if (!image->exports) return 0;
    uint32_t dir = image->exports, count = MEM32(dir + 20), names = MEM32(dir + 24), index;
    uint32_t functions = at(image, MEM32(dir + 28), count * 4);
    if (!functions) return 0;
    if (name) {
        uint32_t table = at(image, MEM32(dir + 32), names * 4), ordinals = at(image, MEM32(dir + 36), names * 2);
        uint32_t lo = 0, hi = names;
        if (!table || !ordinals) return 0;
        while (lo < hi) {   /* the linker sorts the names */
            uint32_t mid = lo + (hi - lo) / 2;
            const char *candidate = string_at(image, MEM32(table + 4 * mid));
            int order = candidate ? strcmp(candidate, name) : -1;
            if (!order) { lo = mid; break; }
            if (order < 0) lo = mid + 1; else hi = mid;
        }
        if (lo >= names) return 0;
        const char *found = string_at(image, MEM32(table + 4 * lo));
        if (!found || strcmp(found, name)) return 0;
        index = MEM16(ordinals + 2 * lo);
    } else {
        index = ordinal - MEM32(dir + 16);
    }
    return index < count ? at(image, MEM32(functions + 4 * index), 1) : 0;
}

int pe_bind(pe_image *images, int count)
{
    int missing = 0;
    for (int i = 0; i < count; ++i) {
        pe_image *image = &images[i];
        uint32_t nt = image->base + MEM32(image->base + 0x3C);
        uint32_t entry = at(image, MEM32(nt + 24 + 104), 20);
        for (; entry && MEM32(entry + 12); entry += 20) {
            const char *dll = string_at(image, MEM32(entry + 12));
            uint32_t slots = at(image, MEM32(entry + 16), 4), names = at(image, MEM32(entry), 4);
            if (!dll || !slots) return -1;
            if (!names) names = slots;
            const pe_image *source = NULL;
            for (int k = 0; k < count; ++k)
                if (!strcasecmp(images[k].file, dll)) source = &images[k];
            for (; MEM32(names); names += 4, slots += 4) {
                uint32_t hint = MEM32(names), target = 0;
                char numbered[16];
                const char *name = NULL;
                if (hint & 0x80000000u) snprintf(numbered, sizeof numbered, "#%u", (unsigned)(hint & 0xFFFF));
                else if (!(name = string_at(image, hint + 2))) return -1;
                if (source) {
                    target = pe_export(source, name, hint & 0xFFFF);
                    if (!target) { host_log("%s: %s has no export %s\n", image->file, dll, name ? name : numbered); return -1; }
                } else {
                    int implemented;
                    target = host_import_address(dll, name ? name : numbered, &implemented);
                    missing += !implemented;
                }
                MEM32(slots) = target;
            }
        }
    }
    return missing;
}
