/* The game's files in memory, by blocks, and reading ahead (blocks.c). */
#ifndef P2_BLOCKS_H
#define P2_BLOCKS_H
#include <stdint.h>

#define BLOCK 0x4000u
void blocks_start(const char *game, const char *path);
void blocks_started(void);
uint32_t blocks_file(const char *path);        /* the file's number, always the same during a run */
const char *blocks_get(uint32_t file, uint32_t at, int32_t *size, int32_t (*read)(void *who, char *to, uint32_t at), void *who);
const char *blocks_piece(uint32_t file, uint32_t at, uint32_t inside, uint32_t size);     /* the few bytes a start needs of a block, when they are kept */
void blocks_used(uint32_t file, uint32_t at, uint32_t inside, uint32_t size, const char *block);   /* what the game took of a block */
int files_stamp(const char *path, uint32_t *size, uint32_t *stamp);     /* files.c: a file's size and time, 0 when there is none */
uint32_t blocks_progress(void);
void blocks_line(void);

#endif
