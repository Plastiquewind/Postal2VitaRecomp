/* The Vita's controls as an Xbox controller. The Vita has no second shoulder buttons and no buttons under the sticks; the buttons
 * on the touch screen (corners.c) stand in for them: previous weapon (LB), next weapon (RB), crouch (left stick), kick (right stick).
 * L and R are the triggers, which aim or do the second attack, and fire. */
#include "shim.h"
#include "input.h"
#include "corners.h"
#include <psp2/ctrl.h>
#include <psp2/touch.h>

#define STILL 0.14f                         /* a stick at rest is not quite in the middle */

void host_pad_start(void)
{
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG_WIDE);
    sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
    sceTouchSetSamplingState(SCE_TOUCH_PORT_BACK, SCE_TOUCH_SAMPLING_STATE_START);
}

static void stick(int16_t out[2], uint8_t x, uint8_t y)
{
    float across = ((float)x - 127.5f) / 127.5f, up = (127.5f - (float)y) / 127.5f, length = sqrtf(across * across + up * up);
    out[0] = out[1] = 0;
    if (length <= STILL) return;
    float scale = (length > 1 ? 1 : (length - STILL) / (1 - STILL)) / length * 32767.f;
    out[0] = (int16_t)(across * scale);
    out[1] = (int16_t)(up * scale);
}

/* The system looks at the panels more often than the game asks, so a tap or a swipe can lie between two frames. Everything since
 * the last time is gone through, oldest first. The panels count in half pixels. */
static void fingers(uint32_t port)
{
    static SceTouchData seen[64];
    static uint64_t last[2];
    const int count = sceTouchPeek(port, seen, 64), back = port == SCE_TOUCH_PORT_BACK;
    if (count <= 0) return;
    const int backwards = seen[0].timeStamp > seen[count - 1].timeStamp;
    for (int i = 0; i < count; ++i) {
        const SceTouchData *t = &seen[backwards ? count - 1 - i : i];
        if (t->timeStamp <= last[back]) continue;
        last[back] = t->timeStamp;
        corners_finger now[SCE_TOUCH_MAX_REPORT];
        int n = 0;
        for (uint32_t k = 0; k < t->reportNum && k < SCE_TOUCH_MAX_REPORT; ++k)
            now[n++] = (corners_finger){t->report[k].id, (float)t->report[k].x / 2, (float)t->report[k].y / 2};
        corners_touch(back, now, n, t->timeStamp);
    }
}

int host_pad_read(host_pad *pad)
{
    static const struct { uint32_t vita; uint16_t pad; } keys[] = {
        {SCE_CTRL_UP, PAD_UP}, {SCE_CTRL_DOWN, PAD_DOWN}, {SCE_CTRL_LEFT, PAD_LEFT}, {SCE_CTRL_RIGHT, PAD_RIGHT}, {SCE_CTRL_START, PAD_START},
        {SCE_CTRL_SELECT, PAD_BACK}, {SCE_CTRL_CROSS, PAD_A}, {SCE_CTRL_CIRCLE, PAD_B}, {SCE_CTRL_SQUARE, PAD_X}, {SCE_CTRL_TRIANGLE, PAD_Y}};
    SceCtrlData now;
    int16_t left[2], right[2];
    if (sceCtrlPeekBufferPositive(0, &now, 1) <= 0) return 0;
    memset(pad, 0, sizeof *pad);
    for (uint32_t i = 0; i < sizeof keys / sizeof *keys; ++i) if (now.buttons & keys[i].vita) pad->buttons |= keys[i].pad;
    if (now.buttons & SCE_CTRL_LTRIGGER) pad->left_trigger = 255;
    if (now.buttons & SCE_CTRL_RTRIGGER) pad->right_trigger = 255;
    stick(left, now.lx, now.ly);
    stick(right, now.rx, now.ry);
    pad->left_x = left[0]; pad->left_y = left[1]; pad->right_x = right[0]; pad->right_y = right[1];
    fingers(SCE_TOUCH_PORT_FRONT);
    fingers(SCE_TOUCH_PORT_BACK);
    pad->buttons |= (uint16_t)corners_buttons(host_ticks_us());
    return 1;
}
