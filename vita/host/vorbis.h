/* A decoder for Ogg Vorbis files, written from the format's specification (vorbis.c). */
#ifndef P2_VORBIS_H
#define P2_VORBIS_H
#include <stdint.h>
#include <stdio.h>

typedef struct vorbis vorbis;

/* Reads the headers from the file's start. The file stays the caller's; it must live as long as the decoder. NULL: not a Vorbis file. */
vorbis *vorbis_open(FILE *file);
void vorbis_close(vorbis *v);
int vorbis_channels(const vorbis *v);
int vorbis_rate(const vorbis *v);
int64_t vorbis_length(const vorbis *v);     /* in frames, one sample for each channel; -1: unknown */
/* Decodes at most `frames` into 16-bit samples, channels interleaved. Returns how many; 0 at the end. */
int vorbis_read(vorbis *v, int16_t *out, int frames);
/* Back to the first sample. */
void vorbis_rewind(vorbis *v);

#endif
