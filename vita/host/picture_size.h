#pragma once
#include <stdint.h>
#define PICTURE_SIZES 3u
void picture_size(uint32_t which, uint32_t *width, uint32_t *height);
void picture_size_now(uint32_t width, uint32_t height);
void picture_size_start(const char *data);
