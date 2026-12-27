/* DirectInput 8 with a mouse and a keyboard nobody touches: the game refuses to start without them. And XInput with the
 * controller. The game knows Xbox controllers, has bindings for them, and turns them on when it finds one. */
#include "shim.h"
#include "input.h"
#include "corners.h"

/* COM methods are stdcall with the object as the first argument; count includes it. */
#define METHOD_(name, count) WINAPI_AS(name, #name, count)
#define ANSWER_(name, count, value) METHOD_(name, count) { return (uint32_t)(value); }
#define E_NOTIMPL_ 0x80004001u
#define E_NOINTERFACE_ 0x80004002u

typedef struct { uint32_t table, references; } object;

static uint32_t new_object(uint32_t *table, const char *const *methods, uint32_t count)
{
    for (uint32_t i = 0; i < count && !table[i]; ++i) {
        int implemented;
        table[i] = host_import_address("DirectInput", methods[i], &implemented);
    }
    object *o = calloc(1, sizeof *o);
    o->table = ADDRESS(table);
    o->references = 1;
    return ADDRESS(o);
}

METHOD_(di_QueryInterface, 3) { if (ARG(2)) MEM32(ARG(2)) = 0; return E_NOINTERFACE_; }
METHOD_(di_AddRef, 1) { return ++ARGP(object, 0)->references; }
METHOD_(di_Release, 1)
{
    object *o = ARGP(object, 0);
    uint32_t left = --o->references;
    if (!left) free(o);
    return left;
}

/* ---- IDirectInputDevice8 */
METHOD_(did_GetCapabilities, 2) { memset(ARGP(char, 1) + 4, 0, MEM32(ARG(1)) - 4); return 0; }
ANSWER_(did_EnumObjects, 4, 0)
ANSWER_(did_GetProperty, 3, E_NOTIMPL_)
ANSWER_(did_SetProperty, 3, 0)
ANSWER_(did_Acquire, 1, 0)
ANSWER_(did_Unacquire, 1, 0)
METHOD_(did_GetDeviceState, 3) { memset(ARGP(void, 2), 0, ARG(1)); return 0; }
METHOD_(did_GetDeviceData, 5) { if (ARG(3)) MEM32(ARG(3)) = 0; return 0; }
ANSWER_(did_SetDataFormat, 2, 0)
ANSWER_(did_SetEventNotification, 2, 0)
ANSWER_(did_SetCooperativeLevel, 3, 0)
ANSWER_(did_GetObjectInfo, 4, E_NOTIMPL_)
ANSWER_(did_GetDeviceInfo, 2, E_NOTIMPL_)
ANSWER_(did_RunControlPanel, 3, 0)
ANSWER_(did_Initialize, 4, 0)
ANSWER_(did_CreateEffect, 5, E_NOTIMPL_)
ANSWER_(did_EnumEffects, 4, 0)
ANSWER_(did_GetEffectInfo, 3, E_NOTIMPL_)
ANSWER_(did_GetForceFeedbackState, 2, E_NOTIMPL_)
ANSWER_(did_SendForceFeedbackCommand, 2, E_NOTIMPL_)
ANSWER_(did_EnumCreatedEffectObjects, 4, 0)
ANSWER_(did_Escape, 2, E_NOTIMPL_)
ANSWER_(did_Poll, 1, 0)
ANSWER_(did_SendDeviceData, 5, E_NOTIMPL_)

static uint32_t new_device(void)
{
    static const char *const methods[] = {
        "di_QueryInterface", "di_AddRef", "di_Release", "did_GetCapabilities", "did_EnumObjects", "did_GetProperty",
        "did_SetProperty", "did_Acquire", "did_Unacquire", "did_GetDeviceState", "did_GetDeviceData",
        "did_SetDataFormat", "did_SetEventNotification", "did_SetCooperativeLevel", "did_GetObjectInfo",
        "did_GetDeviceInfo", "did_RunControlPanel", "did_Initialize", "did_CreateEffect", "did_EnumEffects",
        "did_GetEffectInfo", "did_GetForceFeedbackState", "did_SendForceFeedbackCommand",
        "did_EnumCreatedEffectObjects", "did_Escape", "did_Poll", "did_SendDeviceData",
        /* no implementation: they trap by name */
        "did_EnumEffectsInFile", "did_WriteEffectToFile", "did_BuildActionMap", "did_SetActionMap", "did_GetImageInfo"};
    static uint32_t table[sizeof methods / sizeof *methods];
    return new_object(table, methods, sizeof methods / sizeof *methods);
}

/* ---- IDirectInput8 */
METHOD_(di_CreateDevice, 4) { MEM32(ARG(2)) = new_device(); return 0; }
ANSWER_(di_EnumDevices, 5, 0)              /* finds no joystick */
ANSWER_(di_GetDeviceStatus, 2, 0)
ANSWER_(di_RunControlPanel, 3, 0)
ANSWER_(di_Initialize, 3, 0)
ANSWER_(di_FindDevice, 4, E_NOTIMPL_)

WINAPI_(DirectInput8Create, 5)
{
    static const char *const methods[] = {
        "di_QueryInterface", "di_AddRef", "di_Release", "di_CreateDevice", "di_EnumDevices", "di_GetDeviceStatus",
        "di_RunControlPanel", "di_Initialize", "di_FindDevice", "di_EnumDevicesBySemantics", "di_ConfigureDevices"};
    static uint32_t table[sizeof methods / sizeof *methods];
    MEM32(ARG(3)) = new_object(table, methods, sizeof methods / sizeof *methods);
    return 0;
}

/* ---- XInput: a packet number, then the controller as host_pad has it */
WINAPI_(XInputGetState, 2)
{
    static uint32_t packet;
    static host_pad last;
    host_pad now = {0};
    if (ARG(0) || !host_pad_read || !host_pad_read(&now)) return 1167;     /* ERROR_DEVICE_NOT_CONNECTED */
    corners_pressed(now.buttons);
    if (memcmp(&now, &last, sizeof now)) { last = now; ++packet; }
    MEM32(ARG(1)) = packet;
    memcpy(ARGP(char, 1) + 4, &now, sizeof now);
    return 0;
}
