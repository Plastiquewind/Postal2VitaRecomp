/* The game's files in memory, by blocks, and reading ahead (blocks.c). */
#ifndef P2_BLOCKS_H
#define P2_BLOCKS_H
#include <stdint.h>

#define BLOCK 0x4000u
void blocks_start(const char *game, const char *path);
void blocks_started(void);
uint32_t blocks_file(const char *path);        /* the file's number, always the same during a run */
const char *blocks_get(uint32_t file, uint32_t at, int32_t *size, int32_t (*read)(void *who, char *to, uint32_t at), void *who);
uint32_t blocks_progress(void);
void blocks_line(void);

#endif
