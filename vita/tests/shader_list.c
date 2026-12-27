/* Reads rows of kind and key (vertex_key or fragment_key) and writes what the Vita's compiler gets: rows of kind, hash of the
 * text, size, text. A kind of 2 or 3 is one of shader_fixed instead, and its key a number. See tools/ready_shaders.py. */
#include "shaders.h"
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    static char body[SHADER_TEXT], text[SHADER_TEXT + 1000];
    if (argc == 2) { printf("%u %u %u\n", (unsigned)sizeof(vertex_key), (unsigned)sizeof(fragment_key), (unsigned)offsetof(vertex_key, light)); return 0; }
    FILE *in = fopen(argv[1], "rb"), *out = fopen(argv[2], "wb");
    if (!in || !out) return 1;
    for (int kind; (kind = fgetc(in)) != EOF;) {
        vertex_key v;
        fragment_key f;
        int length;
        if (kind > 1) {
            const int which = fgetc(in);
            strcpy(body, shader_fixed[which]);
            length = (int)strlen(body);
            kind = which & 1;
        } else if (kind) length = fread(&f, sizeof f, 1, in) == 1 ? shader_fragment_text(body, &f) : 0;
        else length = fread(&v, sizeof v, 1, in) == 1 ? shader_vertex_text(body, &v) : 0;
        if (!length) { fprintf(stderr, "a key without a text\n"); continue; }
        snprintf(text, sizeof text, "%s%s", shader_preamble, body);
        const uint32_t size = (uint32_t)strlen(text), row[3] = {(uint32_t)kind, shader_hash(text, size), size};
        fwrite(row, sizeof row, 1, out);
        fwrite(text, size, 1, out);
    }
    return fclose(out) ? 1 : 0;
}
