/* The game's picture is always as large as the screen. Smaller ones took as long (docs/SPEED.md), so the menu for them is left out (blocks.c).
 *
 * The game keeps the size of its picture in Postal2.ini, and in the menu that is the menu's: the next start, and the levels, would have it too.
 * So each start puts the screen's size there again. */
#include "shim.h"
#include "picture_size.h"
#include <stdio.h>

/* Before the game starts. */
void picture_size_start(const char *data)
{
    char path[300], value[2][8];
    uint32_t size = 0;
    snprintf(path, sizeof path, "%s/System/Postal2.ini", data);
    snprintf(value[0], sizeof value[0], "%u", (unsigned)SCREEN_WIDTH);
    snprintf(value[1], sizeof value[1], "%u", (unsigned)SCREEN_HEIGHT);

    static const char *const names[] = {"\nWindowedViewportX=", "\nWindowedViewportY="};
    char *old = (char *)host_read_file(path, &size), *out = old ? malloc(size + 256) : NULL;
    uint32_t from = 0, to = 0;
    int changed = 0;
    while (out && from < size && to < size + 200) {
        int i = 0;
        for (; i < 2; ++i) if (size - from > strlen(names[i]) && !memcmp(old + from, names[i], strlen(names[i]))) break;
        if (i == 2) { out[to++] = old[from++]; continue; }
        const uint32_t name = (uint32_t)strlen(names[i]), length = (uint32_t)strlen(value[i]);
        uint32_t end = from + name;
        while (end < size && old[end] >= '0' && old[end] <= '9') ++end;
        changed |= end - from - name != length || memcmp(old + from + name, value[i], length);
        memcpy(out + to, old + from, name);
        memcpy(out + to + name, value[i], length);
        to += name + length;
        from = end;
    }
    if (changed && from == size) {
        FILE *f = fopen(path, "wb");
        if (f) { fwrite(out, 1, to, f); fclose(f); }
        host_log("the picture's size is %s x %s again\n", value[0], value[1]);
    }
    free(out);
    free(old);
}
