/* A repair of the game: text in a box (the script's Canvas.DrawTextClipped) that is drawn smaller than its font was made. To see whether a letter
 * reaches below the box, the engine takes the letter's height in the font, not on the screen, and cuts off part of a letter that fits.
 * With the Vita's 544 lines that took away the lower half of the numbers and names in the strip of weapons. On a large screen the box
 * has room for the font's own height, so it does not show there. Here the box's lower edge is given in the font's measure during the call. */
#include "shim.h"

/* The engine's own function: canvas, font, width scale, height scale, x, y, text, color (4 words), draw or only measure, hot key */
void __real_sub_983C8BB0(void);
void __wrap_sub_983C8BB0(void);
#define CLIP_Y 0x48u                        /* UCanvas */

void __wrap_sub_983C8BB0(void)
{
    const uint32_t canvas = MEM32(g_esp + 4);
    const float scale = MEMF(g_esp + 16), y = (float)(int32_t)MEM32(g_esp + 24), edge = MEMF(canvas + CLIP_Y);
    if (scale > 0 && scale < 1 && edge > y) MEMF(canvas + CLIP_Y) = y + (edge - y) / scale;
    __real_sub_983C8BB0();
    MEMF(canvas + CLIP_Y) = edge;
}
