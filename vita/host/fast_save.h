/* Short ways for writing a saved game (fast_save.c). Both return 0 when the original has to do it. */
#pragma once
#include <stdint.h>
int save_bytes(uint32_t archive, uint32_t from, int32_t length);
int save_index(uint32_t archive, uint32_t number);
void files_save(int begins);      /* files.c: more buffers for writing until the save ends */
void files_written(uint32_t *card_ms, uint32_t *wait_ms, uint32_t *kb);        /* files.c */
