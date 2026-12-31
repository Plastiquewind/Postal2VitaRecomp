/* The game's files in memory, by blocks, and reading ahead (blocks.c). */
#ifndef P2_BLOCKS_H
#define P2_BLOCKS_H
#include <stdint.h>

#define BLOCK 0x4000u
void blocks_start(const char *game, const char *path);
void blocks_started(void);
uint32_t blocks_file(const char *path);        /* the file's number, always the same during a run */
/* how_to_play.c */
void how_to_play_file(const char *path, uint32_t file);
void how_to_play_read(uint32_t file, int64_t at, uint8_t *to, uint32_t size);
const char *blocks_get(uint32_t file, uint32_t at, int32_t *size, int32_t (*read)(void *who, char *to, uint32_t at), void *who);
const char *blocks_piece(uint32_t file, uint32_t at, uint32_t inside, uint32_t size);     /* the few bytes a start needs of a block, when they are kept */
void blocks_used(uint32_t file, uint32_t at, uint32_t inside, uint32_t size, const char *block);   /* what the game took of a block */
int files_stamp(const char *path, uint32_t *size, uint32_t *stamp);     /* files.c: a file's size and time, 0 when there is none */
uint32_t blocks_progress(void);
void files_level(const char *name);            /* files.c: the same with the game's name for the file */
void blocks_level(const char *file, uint32_t save_size);       /* a level is about to load; the size of a saved game, else 0 */
void blocks_level_arrived(void);
void blocks_picture(void);                     /* at each picture */
int32_t blocks_save(const char *path, int64_t at, void *to, uint32_t size);    /* from the save in memory; -1: read the file */
void blocks_save_ends(const char *path);       /* the file changes; NULL: any */
void blocks_line(void);

#endif
