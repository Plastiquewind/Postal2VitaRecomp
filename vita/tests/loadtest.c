/* Maps every module of the game together, binds the imports and prints them. tools/loadtest.py checks the result.
 * usage: loadtest <folder with the images> <file>... */
#include "host.h"
#include <stdio.h>
#include <stdlib.h>

const recomp_dispatch_entry_t recomp_dispatch_table[] = {{0}};
const uint32_t recomp_dispatch_count = 0;

_Noreturn void void_lift_trap(uint32_t address, const char *what)
{
    fprintf(stderr, "trap at %08X: %s\n", address, what);
    exit(9);
}

int main(int argc, char **argv)
{
    static pe_image images[32];
    int count = argc - 2;
    if (count < 1 || count > 32) return 2;
    for (int i = 0; i < count; ++i) {
        char path[512];
        uint32_t size;
        snprintf(path, sizeof path, "%s/%s", argv[1], argv[i + 2]);
        uint8_t *raw = host_read_file(path, &size);
        int r = raw ? pe_map(&images[i], argv[i + 2], raw, size) : -9;
        free(raw);
        if (r) { fprintf(stderr, "%s: cannot map (%d)\n", path, r); return 3; }
        printf("module %s %08X %08X %08X\n", images[i].file, images[i].base, images[i].size, images[i].entry);
    }
    int missing = pe_bind(images, count);
    if (missing < 0) return 4;
    for (int i = 0; i < count; ++i) {
        uint32_t base = images[i].base, nt = base + MEM32(base + 0x3C), entry = MEM32(nt + 24 + 104);
        if (!entry) continue;
        for (entry += base; MEM32(entry + 12); entry += 20)
            for (uint32_t slot = base + MEM32(entry + 16); MEM32(slot); slot += 4) {
                const char *name = host_import_name(MEM32(slot));
                printf("import %s %s %08X %s\n", images[i].file, (const char *)(uintptr_t)(base + MEM32(entry + 12)),
                       MEM32(slot), name ? name : "-");
            }
    }
    printf("missing %d\n", missing);
    return 0;
}
