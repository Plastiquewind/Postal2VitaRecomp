/* Buttons on the touch screen and swipes on the back panel (corners.c). */
#ifndef P2_CORNERS_H
#define P2_CORNERS_H
#include <stdint.h>
typedef struct { int id; float x, y; } corners_finger;      /* in pixels of the screen, on the back as seen through it */
void corners_touch(int on_back, const corners_finger *now, int count, uint64_t when);      /* all fingers at one moment, in microseconds */
uint32_t corners_buttons(uint64_t when);    /* what they press, as input.h has it */
void corners_pressed(uint32_t buttons);     /* all the controller's buttons */
void corners_act(void);                     /* the game's thread, between two updates */
void corners_look(void);                    /* the game's thread, before */
void corners_draw(void);                    /* over the finished frame, before it is shown */
/* The buttons' pictures for the game's hints: zoom out, zoom in, crouch, kick; 128 x 128 as DXT3. */
extern const uint8_t (*const corners_hints)[16384];
#endif
