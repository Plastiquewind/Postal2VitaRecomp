/* Decodes files with vita/host/vorbis.c: each ARGUMENT.ogg to the samples OUT/NAME.raw, with the time it took (tools/vorbis_check.py). */
#include "vorbis.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

int main(int count, char **arguments)
{
    static int16_t samples[2 * 4096];
    for (int i = 2; i < count; ++i) {
        char out[600];
        const char *name = strrchr(arguments[i], '/');
        FILE *file = fopen(arguments[i], "rb");
        vorbis *v = file ? vorbis_open(file) : NULL;
        name = name ? name + 1 : arguments[i];
        if (!v || vorbis_channels(v) > 2) { printf("%s: cannot be read\n", arguments[i]); return 1; }
        snprintf(out, sizeof out, "%s/%s.raw", arguments[1], name);
        /* Starting again in the middle must not change anything. */
        for (int n = 0; n < 20; ++n) vorbis_read(v, samples, 1000);
        vorbis_rewind(v);
        FILE *to = fopen(out, "wb");
        const clock_t began = clock();
        long frames = 0;
        for (int n; (n = vorbis_read(v, samples, 1 + (int)(frames % 4096))) > 0; frames += n) fwrite(samples, 2u * (unsigned)vorbis_channels(v), (size_t)n, to);
        fclose(to);
        printf("%s: %d channels, %d Hz, %ld frames of %ld, %.0f ms\n", name, vorbis_channels(v), vorbis_rate(v), frames, (long)vorbis_length(v),
               (double)(clock() - began) * 1000 / CLOCKS_PER_SEC);
        vorbis_close(v);
        fclose(file);
    }
    return 0;
}
