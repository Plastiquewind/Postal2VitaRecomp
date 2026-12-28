/* The sizes that the game's video menu offers, and the player's choice from one start to the next.
 *
 * The game keeps the size of its picture in Postal2.ini, and in the menu that is the menu's: the next start, and the levels, would have it too.
 * So the last size that was not the menu's is kept in a file beside, and each start puts it into Postal2.ini. */
#include "shim.h"
#include "picture_size.h"
#include <stdio.h>

static char choice_path[300];
static uint32_t chosen;

/* The screen, and 7/8 and 6/8 of it, which gxm.c scales to the screen. Nothing larger. Below 640 the game draws its map and other
 * screens in 640 x 480 (P2Screen.MinRes). */
void picture_size(uint32_t which, uint32_t *width, uint32_t *height)
{
    *width = SCREEN_WIDTH * (8 - which) / 8;
    *height = SCREEN_HEIGHT * (8 - which) / 8;
}

/* The game's picture has this size now. */
void picture_size_now(uint32_t width, uint32_t height)
{
    for (uint32_t i = 0; i < PICTURE_SIZES; ++i) {
        uint32_t w, h;
        picture_size(i, &w, &h);
        if (w != width || h != height || i == chosen || !*choice_path) continue;
        chosen = i;
        FILE *f = fopen(choice_path, "wb");
        if (!f) { host_log("the picture's size cannot be kept\n"); return; }
        fprintf(f, "%u", (unsigned)i);
        fclose(f);
    }
}

/* Before the game starts. */
void picture_size_start(const char *data)
{
    char path[300], value[2][8];
    uint32_t size = 0, w, h;
    snprintf(choice_path, sizeof choice_path, "%s/picture.txt", data);
    snprintf(path, sizeof path, "%s/System/Postal2.ini", data);
    uint8_t *kept = host_read_file(choice_path, &size);
    if (kept && size == 1 && kept[0] >= '0' && kept[0] < '0' + PICTURE_SIZES) chosen = kept[0] - '0';
    free(kept);
    picture_size(chosen, &w, &h);
    snprintf(value[0], sizeof value[0], "%u", (unsigned)w);
    snprintf(value[1], sizeof value[1], "%u", (unsigned)h);

    static const char *const names[] = {"\nWindowedViewportX=", "\nWindowedViewportY="};
    size = 0;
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
