/* The controller (input.c). */
#ifndef P2_INPUT_H
#define P2_INPUT_H
#include <stdint.h>

enum { PAD_UP = 1, PAD_DOWN = 2, PAD_LEFT = 4, PAD_RIGHT = 8, PAD_START = 0x10, PAD_BACK = 0x20, PAD_LEFT_STICK = 0x40, PAD_RIGHT_STICK = 0x80,
       PAD_LB = 0x100, PAD_RB = 0x200, PAD_A = 0x1000, PAD_B = 0x2000, PAD_X = 0x4000, PAD_Y = 0x8000 };
/* XINPUT_GAMEPAD. Up and right are positive. */
typedef struct { uint16_t buttons; uint8_t left_trigger, right_trigger; int16_t left_x, left_y, right_x, right_y; } host_pad;
_Static_assert(sizeof(host_pad) == 12, "XINPUT_GAMEPAD");
/* Returns 0 without a controller. pad_vita.c on the Vita, vita/tests/scenario.c on the PC. */
__attribute__((weak)) int host_pad_read(host_pad *pad);
void host_pad_start(void);

#endif
