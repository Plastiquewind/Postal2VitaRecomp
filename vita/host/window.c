/* USER32 and GDI32 for a machine without a desktop: windows exist, get their messages and are never drawn. */
#include "shim.h"
#include "corners.h"
#include <stdio.h>
#include <strings.h>


typedef struct { char name[128]; uint32_t proc, extra, instance, style, icon, cursor, brush; int used; } window_class;
typedef struct { char name[64]; uint32_t value; } property;
typedef struct {
    int used, class_index, visible, enabled;
    uint32_t proc, parent, id, style, extended, instance, user;
    int x, y, width, height;
    uint32_t extra[8];
    property properties[4];
    char *text;
} window;

static window_class classes[128];
static window windows[256];
static uint32_t focus, active, captured;

#define HWND_OF(w) (0x10000u + 4u * (uint32_t)((w) - windows))
static window *window_of(uint32_t handle)
{
    uint32_t i = (handle - 0x10000u) / 4u;
    if (handle >= 0x10000u && handle % 4 == 0 && i < 256 && windows[i].used) return &windows[i];
    guest_last_error = 1400;
    return NULL;
}

static uint32_t default_proc(void)
{
    static uint32_t address;
    int implemented;
    if (!address) address = host_import_address("USER32.dll", "DefWindowProcW", &implemented);
    return address;
}

static uint32_t send(uint32_t handle, uint32_t message, uint32_t wide, uint32_t low)
{
    window *w = window_of(handle);
    const uint32_t arguments[4] = {handle, message, wide, low};
    return w && w->proc ? guest_call(w->proc, 4, arguments, 1) : 0;
}

/* ----------------------------------------------------------------- classes */
/* A class name as text; an atom becomes "#n". */
static void class_name(char *out, size_t size, uint32_t name, int wide)
{
    if (name < 0x10000u) snprintf(out, size, "#%u", (unsigned)name);
    else if (wide) w_narrow(out, (const wchar16 *)GPTR(name), size);
    else snprintf(out, size, "%s", (const char *)GPTR(name));
}

/* Unknown names are the system's (EDIT, STATIC...): they come into being when they are first asked for. */
static int find_class(const char *name, int create)
{
    unsigned number;
    if (sscanf(name, "#%u", &number) == 1 && number >= 0xC000 && number < 0xC000 + 128) return (int)number - 0xC000;
    for (int i = 0; i < 128; ++i) if (classes[i].used && !strcasecmp(classes[i].name, name)) return i;
    if (create)
        for (int i = 0; i < 128; ++i)
            if (!classes[i].used) {
                memset(&classes[i], 0, sizeof classes[i]);
                snprintf(classes[i].name, sizeof classes[i].name, "%s", name);
                classes[i].proc = default_proc();
                classes[i].used = 1;
                return i;
            }
    return -1;
}

static uint32_t register_class(uint32_t p, int wide)      /* WNDCLASSEX */
{
    char name[128];
    class_name(name, sizeof name, MEM32(p + 40), wide);
    int i = find_class(name, 1);
    if (i < 0) return 0;
    classes[i].style = MEM32(p + 4);
    classes[i].proc = MEM32(p + 8);
    classes[i].extra = MEM32(p + 16);
    classes[i].instance = MEM32(p + 20);
    return 0xC000u + (uint32_t)i;
}
WINAPI_(RegisterClassExA, 1) { return register_class(ARG(0), 0); }
WINAPI_(RegisterClassExW, 1) { return register_class(ARG(0), 1); }

static uint32_t class_info(int wide)
{
    char name[128];
    class_name(name, sizeof name, ARG(1), wide);
    int i = find_class(name, 1);
    if (i < 0) return 0;
    memset(GPTR(ARG(2) + 4), 0, 44);
    MEM32(ARG(2) + 4) = classes[i].style;
    MEM32(ARG(2) + 8) = classes[i].proc;
    MEM32(ARG(2) + 16) = classes[i].extra;
    MEM32(ARG(2) + 20) = classes[i].instance;
    MEM32(ARG(2) + 40) = ARG(1);
    return 1;
}
WINAPI_(GetClassInfoExA, 3) { return class_info(0); }
WINAPI_(GetClassInfoExW, 3) { return class_info(1); }

/* ----------------------------------------------------------------- windows */
static int size_of(uint32_t value, int otherwise) { return value == 0x80000000u ? otherwise : (int)value; }

static uint32_t create_window(int wide)
{
    char name[128];
    window *w = windows;
    class_name(name, sizeof name, ARG(1), wide);
    int class_index = find_class(name, 1);
    while (w < windows + 256 && w->used) ++w;
    if (class_index < 0 || w == windows + 256) return 0;
    memset(w, 0, sizeof *w);
    w->used = w->enabled = 1;
    w->class_index = class_index;
    w->proc = classes[class_index].proc;
    w->extended = ARG(0);
    w->style = ARG(3);
    w->x = size_of(ARG(4), 0);
    w->y = size_of(ARG(5), 0);
    w->width = size_of(ARG(6), SCREEN_WIDTH);
    w->height = size_of(ARG(7), SCREEN_HEIGHT);
    w->parent = ARG(8);
    w->id = ARG(9);
    w->instance = ARG(10);
    w->visible = (ARG(3) & 0x10000000u) != 0;
    if (ARG(2) >= 0x10000u) {
        char text[512];
        class_name(text, sizeof text, ARG(2), wide);
        w->text = strdup(text);
    }
    /* CREATESTRUCT on the guest's stack below the arguments. */
    uint32_t handle = HWND_OF(w), create = g_esp - 64, before = g_esp;
    const uint32_t fields[12] = {ARG(11), ARG(10), ARG(9), ARG(8), (uint32_t)w->height, (uint32_t)w->width,
                                 (uint32_t)w->y, (uint32_t)w->x, ARG(3), ARG(2), ARG(1), ARG(0)};
    memcpy(GPTR(create), fields, sizeof fields);
    g_esp = create;
    uint32_t go_on = send(handle, 0x81, 0, create);                 /* WM_NCCREATE */
    int created = go_on ? (int)send(handle, 0x01, 0, create) : -1;  /* WM_CREATE */
    if (created != -1) {
        send(handle, 0x05, 0, (uint32_t)(w->height << 16 | (w->width & 0xFFFF)));          /* WM_SIZE */
        send(handle, 0x03, 0, (uint32_t)(w->y << 16 | (w->x & 0xFFFF)));                   /* WM_MOVE */
    }
    g_esp = before;
    if (created == -1) { w->used = 0; return 0; }
    return handle;
}
WINAPI_(CreateWindowExA, 12) { return create_window(0); }
WINAPI_(CreateWindowExW, 12) { return create_window(1); }

static uint32_t destroy_window(uint32_t handle)
{
    window *w = window_of(handle);
    if (!w) return 0;
    for (int i = 0; i < 256; ++i) if (windows[i].used && windows[i].parent == handle) destroy_window(HWND_OF(&windows[i]));
    send(handle, 0x02, 0, 0);                                       /* WM_DESTROY */
    send(handle, 0x82, 0, 0);                                       /* WM_NCDESTROY */
    if (focus == handle) focus = 0;
    if (active == handle) active = 0;
    if (captured == handle) captured = 0;
    free(w->text);
    w->used = 0;
    return 1;
}
WINAPI_(DestroyWindow, 1) { return destroy_window(ARG(0)); }

static uint32_t default_window_proc(int wide)
{
    window *w = window_of(ARG(0));
    if (!w) return 0;
    switch (ARG(1)) {
    case 0x81: return 1;                                            /* WM_NCCREATE */
    case 0x0C:                                                      /* WM_SETTEXT */
        free(w->text);
        w->text = NULL;
        if (ARG(3)) {
            size_t n = wide ? w_len(ARGP(wchar16, 3)) : strlen(ARGP(char, 3));
            w->text = malloc(n + 1);
            if (wide) w_narrow(w->text, ARGP(wchar16, 3), n + 1); else memcpy(w->text, ARGP(char, 3), n + 1);
        }
        return 1;
    case 0x0E: return w->text ? (uint32_t)strlen(w->text) : 0;      /* WM_GETTEXTLENGTH */
    case 0x0D:                                                      /* WM_GETTEXT */
        if (wide) return (uint32_t)w_widen(ARGP(wchar16, 3), w->text ? w->text : "", ARG(2));
        snprintf(ARGP(char, 3), ARG(2), "%s", w->text ? w->text : "");
        return (uint32_t)strlen(ARGP(char, 3));
    case 0x10: destroy_window(ARG(0)); return 0;                    /* WM_CLOSE */
    default: return 0;
    }
}
WINAPI_(DefWindowProcA, 4) { return default_window_proc(0); }
WINAPI_(DefWindowProcW, 4) { return default_window_proc(1); }
WINAPI_(DefMDIChildProcA, 4) { return default_window_proc(0); }
WINAPI_(DefMDIChildProcW, 4) { return default_window_proc(1); }
static uint32_t call_proc(void)
{
    const uint32_t arguments[4] = {ARG(1), ARG(2), ARG(3), ARG(4)};
    return ARG(0) ? guest_call(ARG(0), 4, arguments, 1) : 0;
}
WINAPI_(CallWindowProcA, 5) { return call_proc(); }
WINAPI_(CallWindowProcW, 5) { return call_proc(); }

static uint32_t *long_of(window *w, int index)
{
    switch (index) {
    case -4: return &w->proc;
    case -6: return &w->instance;
    case -8: return &w->parent;
    case -12: return &w->id;
    case -16: return &w->style;
    case -20: return &w->extended;
    case -21: return &w->user;
    default: return index >= 0 && index < 32 ? &w->extra[index / 4] : NULL;
    }
}
static uint32_t get_long(void)
{
    window *w = window_of(ARG(0));
    uint32_t *p = w ? long_of(w, (int)ARG(1)) : NULL;
    return p ? *p : 0;
}
static uint32_t set_long(void)
{
    window *w = window_of(ARG(0));
    uint32_t *p = w ? long_of(w, (int)ARG(1)) : NULL, old = p ? *p : 0;
    if (p) *p = ARG(2);
    return old;
}
WINAPI_(GetWindowLongA, 2) { return get_long(); }
WINAPI_(GetWindowLongW, 2) { return get_long(); }
WINAPI_(SetWindowLongA, 3) { return set_long(); }
WINAPI_(SetWindowLongW, 3) { return set_long(); }

static property *property_of(uint32_t handle, uint32_t name, int wide, int create)
{
    window *w = window_of(handle);
    char text[64];
    class_name(text, sizeof text, name, wide);
    for (int pass = 0; w && pass <= create; ++pass)
        for (int i = 0; i < 4; ++i)
            if (!strcasecmp(w->properties[i].name, pass ? "" : text)) {
                memcpy(w->properties[i].name, text, sizeof text);
                return &w->properties[i];
            }
    return NULL;
}
WINAPI_(SetPropA, 3) { property *p = property_of(ARG(0), ARG(1), 0, 1); if (p) p->value = ARG(2); return p != NULL; }
WINAPI_(SetPropW, 3) { property *p = property_of(ARG(0), ARG(1), 1, 1); if (p) p->value = ARG(2); return p != NULL; }
WINAPI_(GetPropA, 2) { property *p = property_of(ARG(0), ARG(1), 0, 0); return p ? p->value : 0; }
WINAPI_(GetPropW, 2) { property *p = property_of(ARG(0), ARG(1), 1, 0); return p ? p->value : 0; }
static uint32_t remove_property(int wide)
{
    property *p = property_of(ARG(0), ARG(1), wide, 0);
    uint32_t old = p ? p->value : 0;
    if (p) memset(p, 0, sizeof *p);
    return old;
}
WINAPI_(RemovePropA, 2) { return remove_property(0); }
WINAPI_(RemovePropW, 2) { return remove_property(1); }

static void put_rect(uint32_t p, int left, int top, int right, int bottom)
{
    MEM32(p) = (uint32_t)left; MEM32(p + 4) = (uint32_t)top; MEM32(p + 8) = (uint32_t)right; MEM32(p + 12) = (uint32_t)bottom;
}
WINAPI_(GetClientRect, 2)
{
    window *w = window_of(ARG(0));
    put_rect(ARG(1), 0, 0, w ? w->width : SCREEN_WIDTH, w ? w->height : SCREEN_HEIGHT);
    return 1;
}
WINAPI_(GetWindowRect, 2)
{
    window *w = window_of(ARG(0));
    if (w) put_rect(ARG(1), w->x, w->y, w->x + w->width, w->y + w->height);
    else put_rect(ARG(1), 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT);
    return 1;
}
static uint32_t place(uint32_t handle, int x, int y, int width, int height, int move, int size)
{
    window *w = window_of(handle);
    if (!w) return 0;
    if (move) { w->x = x; w->y = y; send(handle, 0x03, 0, (uint32_t)(y << 16 | (x & 0xFFFF))); }
    if (size) { w->width = width; w->height = height; send(handle, 0x05, 0, (uint32_t)(height << 16 | (width & 0xFFFF))); }
    return 1;
}
WINAPI_(SetWindowPos, 7)
{
    return place(ARG(0), (int)ARG(2), (int)ARG(3), (int)ARG(4), (int)ARG(5), !(ARG(6) & 2), !(ARG(6) & 1));
}
WINAPI_(MoveWindow, 6) { return place(ARG(0), (int)ARG(1), (int)ARG(2), (int)ARG(3), (int)ARG(4), 1, 1); }
WINAPI_CONST(BeginDeferWindowPos, 1, 1)
WINAPI_CONST(EndDeferWindowPos, 1, 1)
WINAPI_CONST(AdjustWindowRect, 3, 1)
WINAPI_(ShowWindow, 2)
{
    window *w = window_of(ARG(0));
    int before = w ? w->visible : 0;
    if (w) {
        w->visible = ARG(1) != 0;
        if (w->visible) w->style |= 0x10000000u; else w->style &= ~0x10000000u;
        if (before != w->visible) send(ARG(0), 0x18, (uint32_t)w->visible, 0);               /* WM_SHOWWINDOW */
    }
    return (uint32_t)before;
}
WINAPI_(IsWindow, 1) { return window_of(ARG(0)) != NULL; }
WINAPI_(IsWindowEnabled, 1) { window *w = window_of(ARG(0)); return w && w->enabled; }
WINAPI_(EnableWindow, 2) { window *w = window_of(ARG(0)); int was = w && w->enabled; if (w) w->enabled = ARG(1) != 0; return !was; }
WINAPI_CONST(IsIconic, 1, 0)
WINAPI_CONST(IsZoomed, 1, 0)
WINAPI_(GetParent, 1) { window *w = window_of(ARG(0)); return w ? w->parent : 0; }
WINAPI_(SetParent, 2) { window *w = window_of(ARG(0)); uint32_t old = w ? w->parent : 0; if (w) w->parent = ARG(1); return old; }
WINAPI_(GetDlgCtrlID, 1) { window *w = window_of(ARG(0)); return w ? w->id : 0; }
WINAPI_(GetDlgItem, 2)
{
    for (int i = 0; i < 256; ++i)
        if (windows[i].used && windows[i].parent == ARG(0) && windows[i].id == ARG(1)) return HWND_OF(&windows[i]);
    return 0;
}
WINAPI_CONST(GetWindow, 2, 0)
WINAPI_CONST(EnumChildWindows, 3, 1)
WINAPI_CONST(FindWindowExA, 4, 0)
WINAPI_CONST(FindWindowExW, 4, 0)
WINAPI_CONST(GetDesktopWindow, 0, 0)
WINAPI_(GetWindowThreadProcessId, 2) { if (ARG(1)) MEM32(ARG(1)) = 1000; return 1001; }
WINAPI_CONST(AttachThreadInput, 3, 1)
WINAPI_(GetWindowTextA, 3)
{
    window *w = window_of(ARG(0));
    snprintf(ARGP(char, 1), ARG(2), "%s", w && w->text ? w->text : "");
    return (uint32_t)strlen(ARGP(char, 1));
}

WINAPI_(GetFocus, 0) { return focus; }
WINAPI_(SetFocus, 1)
{
    uint32_t old = focus;
    if (ARG(0) != focus) {
        focus = ARG(0);
        if (old) send(old, 0x08, focus, 0);
        if (focus) send(focus, 0x07, old, 0);
    }
    return old;
}
static uint32_t activate(uint32_t handle)
{
    uint32_t old = active;
    if (window_of(handle) && handle != active) {
        active = handle;
        send(handle, 0x1C, 1, 0);                                   /* WM_ACTIVATEAPP */
        send(handle, 0x06, 1, old);                                 /* WM_ACTIVATE */
    }
    return old;
}
WINAPI_(GetActiveWindow, 0) { return active; }
WINAPI_(GetForegroundWindow, 0) { return active; }
WINAPI_(SetActiveWindow, 1) { return activate(ARG(0)); }
WINAPI_(SetForegroundWindow, 1) { activate(ARG(0)); return 1; }
WINAPI_(BringWindowToTop, 1) { return window_of(ARG(0)) != NULL; }
WINAPI_(GetCapture, 0) { return captured; }
WINAPI_(SetCapture, 1) { uint32_t old = captured; captured = ARG(0); return old; }
WINAPI_(ReleaseCapture, 0) { captured = 0; return 1; }
WINAPI_CONST(WindowFromPoint, 2, 0)

/* ---------------------------------------------------------------- messages */
static uint32_t queue[256][4];
static uint32_t queue_first, queue_count;
static uint32_t post(uint32_t handle, uint32_t message, uint32_t wide, uint32_t low)
{
    if (queue_count == 256) return 0;
    const uint32_t entry[4] = {handle, message, wide, low};
    memcpy(queue[(queue_first + queue_count++) % 256], entry, sizeof entry);
    return 1;
}
static uint32_t take(uint32_t out, int remove)
{
    if (host_frame) host_frame();
    corners_act();
    if (recomp_yield_hook) recomp_yield_hook();
    if (!queue_count) return 0;
    memcpy(GPTR(out), queue[queue_first], 16);
    MEM32(out + 16) = (uint32_t)(host_ticks_us() / 1000u);
    MEM64(out + 20) = 0;
    if (remove) { queue_first = (queue_first + 1) % 256; --queue_count; }
    return 1;
}
WINAPI_(PostMessageA, 4) { return post(ARG(0), ARG(1), ARG(2), ARG(3)); }
WINAPI_(PostMessageW, 4) { return post(ARG(0), ARG(1), ARG(2), ARG(3)); }
/* Only the first thread has a queue. The game ends its splash window's thread with WM_QUIT, which must not end the game. */
static uint32_t post_thread(void) { return ARG(0) == 1001 ? post(0, ARG(1), ARG(2), ARG(3)) : 1; }
WINAPI_(PostThreadMessageA, 4) { return post_thread(); }
WINAPI_(PostThreadMessageW, 4) { return post_thread(); }
WINAPI_(PostQuitMessage, 1) { return post(0, 0x12, ARG(0), 0); }
WINAPI_(PeekMessageA, 5) { return take(ARG(0), ARG(4) & 1); }
WINAPI_(PeekMessageW, 5) { return take(ARG(0), ARG(4) & 1); }
static uint32_t wait_message(void)
{
    if (!take(ARG(0), 1)) void_lift_trap(0, "GetMessage would wait forever");
    return MEM32(ARG(0) + 4) != 0x12;
}
WINAPI_(GetMessageA, 4) { return wait_message(); }
WINAPI_(GetMessageW, 4) { return wait_message(); }
WINAPI_CONST(TranslateMessage, 1, 0)
static uint32_t dispatch(uint32_t p) { return send(MEM32(p), MEM32(p + 4), MEM32(p + 8), MEM32(p + 12)); }
WINAPI_(DispatchMessageA, 1) { return dispatch(ARG(0)); }
WINAPI_(DispatchMessageW, 1) { return dispatch(ARG(0)); }
WINAPI_(SendMessageA, 4) { return send(ARG(0), ARG(1), ARG(2), ARG(3)); }
WINAPI_(SendMessageW, 4) { return send(ARG(0), ARG(1), ARG(2), ARG(3)); }
WINAPI_CONST(SendMessageTimeoutW, 7, 0)
WINAPI_(GetMessageTime, 0) { return (uint32_t)(host_ticks_us() / 1000u); }
static uint32_t message_number(int wide)
{
    static char names[64][64];
    static uint32_t count;
    char name[64];
    class_name(name, sizeof name, ARG(0), wide);
    for (uint32_t i = 0; i < count; ++i) if (!strcasecmp(names[i], name)) return 0xC100u + i;
    if (count == 64) return 0;
    memcpy(names[count], name, sizeof name);
    return 0xC100u + count++;
}
WINAPI_(RegisterWindowMessageA, 1) { return message_number(0); }
WINAPI_(RegisterWindowMessageW, 1) { return message_number(1); }

static uint32_t message_box(int wide)
{
    char text[2048], title[256];
    class_name(text, sizeof text, ARG(1), wide);
    class_name(title, sizeof title, ARG(2), wide);
    host_log("message box \"%s\": %s\n", title, text);
    return (ARG(3) & 0xF) == 4 || (ARG(3) & 0xF) == 3 ? 7 : 1;       /* No, or OK */
}
WINAPI_(MessageBoxA, 4) { return message_box(0); }
WINAPI_(MessageBoxW, 4) { return message_box(1); }
WINAPI_CONST(MessageBeep, 1, 1)

/* Dialogs do not open: nobody could answer them. */
WINAPI_CONST(CreateDialogIndirectParamA, 5, 0)
WINAPI_CONST(CreateDialogParamA, 5, 0)
WINAPI_CONST(CreateDialogParamW, 5, 0)
WINAPI_CONST(DialogBoxParamA, 5, 0xFFFFFFFFu)
WINAPI_CONST(DialogBoxParamW, 5, 0xFFFFFFFFu)
WINAPI_CONST(EndDialog, 2, 1)

/* ------------------------------------------------------- screen and input */
WINAPI_(GetSystemMetrics, 1)
{
    switch (ARG(0)) {
    case 0: case 16: case 78: return SCREEN_WIDTH;
    case 1: case 17: case 79: return SCREEN_HEIGHT;
    case 11: case 12: case 13: case 14: return 32;                  /* icon and cursor */
    case 49: case 50: return 16;                                    /* small icon */
    case 80: return 1;                                              /* monitors */
    default: return 0;
    }
}
WINAPI_CONST(SystemParametersInfoA, 4, 0)
WINAPI_CONST(SystemParametersInfoW, 4, 0)
WINAPI_CONST(ChangeDisplaySettingsA, 2, 0)
WINAPI_CONST(ChangeDisplaySettingsW, 2, 0)
static uint32_t display_settings(uint32_t p, int wide)
{
    static const uint16_t sizes[][2] = {{640, 480}, {800, 600}, {SCREEN_WIDTH, SCREEN_HEIGHT}};
    uint32_t i = ARG(1) >= 0xFFFFFFFEu ? 2 : ARG(1), at = p + (wide ? 168 : 104);      /* dmBitsPerPel */
    if (i > 2) return 0;
    MEM32(at) = 32;
    MEM32(at + 4) = sizes[i][0];
    MEM32(at + 8) = sizes[i][1];
    MEM32(at + 12) = 0;
    MEM32(at + 16) = 60;
    return 1;
}
WINAPI_(EnumDisplaySettingsA, 3) { return display_settings(ARG(2), 0); }
WINAPI_(EnumDisplaySettingsW, 3) { return display_settings(ARG(2), 1); }
static int cursor_x = SCREEN_WIDTH / 2, cursor_y = SCREEN_HEIGHT / 2;
WINAPI_(GetCursorPos, 1) { MEM32(ARG(0)) = (uint32_t)cursor_x; MEM32(ARG(0) + 4) = (uint32_t)cursor_y; return 1; }
/* Windows tells the window under the pointer when a program moves the pointer. The game's menus learn the position only from
 * that WM_MOUSEMOVE, and the controller selects their items by moving the pointer. */
WINAPI_(SetCursorPos, 2)
{
    int x = (int)ARG(0), y = (int)ARG(1);
    uint32_t to = captured ? captured : active;
    window *w = window_of(to);
    if (x == cursor_x && y == cursor_y) return 1;
    cursor_x = x;
    cursor_y = y;
    if (w) post(to, 0x200, 0, (uint32_t)(y - w->y) << 16 | ((uint32_t)(x - w->x) & 0xFFFF));
    return 1;
}
WINAPI_(ShowCursor, 1) { static int n; return (uint32_t)(n += ARG(0) ? 1 : -1); }
WINAPI_CONST(ClipCursor, 1, 1)
WINAPI_CONST(GetCursor, 0, 0)
WINAPI_CONST(SetCursor, 1, 0)
static uint32_t move_point(int sign)
{
    window *w = window_of(ARG(0));
    if (!w) return 0;
    MEM32(ARG(1)) += (uint32_t)(sign * w->x);
    MEM32(ARG(1) + 4) += (uint32_t)(sign * w->y);
    return 1;
}
WINAPI_(ClientToScreen, 2) { return move_point(1); }
WINAPI_(ScreenToClient, 2) { return move_point(-1); }
WINAPI_CONST(MapWindowPoints, 4, 0)
WINAPI_CONST(GetKeyState, 1, 0)
WINAPI_CONST(SetKeyboardState, 1, 1)
WINAPI_CONST(MapVirtualKeyW, 2, 0)
WINAPI_CONST(GetKeyNameTextW, 3, 0)
WINAPI_CONST(RegisterHotKey, 4, 1)
WINAPI_CONST(UnregisterHotKey, 2, 1)
WINAPI_CONST(OpenClipboard, 1, 0)
WINAPI_CONST(CloseClipboard, 0, 1)
WINAPI_CONST(EmptyClipboard, 0, 1)
WINAPI_CONST(GetClipboardData, 1, 0)
WINAPI_CONST(SetClipboardData, 2, 0)
WINAPI_CONST(ImmAssociateContext, 2, 0)
WINAPI_CONST(ImmCreateContext, 0, 0)
WINAPI_CONST(ImmDestroyContext, 1, 1)
WINAPI_CONST(ImmGetContext, 1, 0)
WINAPI_CONST(ImmReleaseContext, 2, 1)
WINAPI_CONST(ImmGetCompositionStringW, 4, 0)

/* ------------------------------------------------------ drawing and resources */
#define SOMETHING 0x7001u              /* a handle that nothing looks into */
WINAPI_CONST(LoadCursorA, 2, SOMETHING)
WINAPI_CONST(LoadCursorW, 2, SOMETHING)
WINAPI_CONST(LoadIconA, 2, SOMETHING)
WINAPI_CONST(LoadIconW, 2, SOMETHING)
WINAPI_CONST(LoadImageA, 6, SOMETHING)
WINAPI_CONST(LoadMenuA, 2, 0)
WINAPI_CONST(LoadMenuW, 2, 0)
WINAPI_CONST(CreatePopupMenu, 0, 0)
WINAPI_CONST(DestroyMenu, 1, 1)
WINAPI_CONST(GetMenu, 1, 0)
WINAPI_CONST(SetMenu, 2, 1)
WINAPI_CONST(GetSubMenu, 2, 0)
WINAPI_CONST(GetMenuItemCount, 1, 0)
WINAPI_CONST(GetMenuItemInfoA, 4, 0)
WINAPI_CONST(GetMenuItemInfoW, 4, 0)
WINAPI_CONST(SetMenuItemInfoA, 4, 0)
WINAPI_CONST(SetMenuItemInfoW, 4, 0)
WINAPI_CONST(InsertMenuItemA, 4, 0)
WINAPI_CONST(GetMenuState, 3, 0xFFFFFFFFu)
WINAPI_CONST(TrackPopupMenu, 7, 0)
WINAPI_CONST(GetDC, 1, SOMETHING)
WINAPI_CONST(ReleaseDC, 2, 1)
WINAPI_(BeginPaint, 2) { memset(ARGP(void, 1), 0, 64); return SOMETHING; }
WINAPI_CONST(EndPaint, 2, 1)
WINAPI_CONST(UpdateWindow, 1, 1)
WINAPI_CONST(InvalidateRect, 3, 1)
WINAPI_CONST(ValidateRect, 2, 1)
WINAPI_CONST(GetUpdateRect, 3, 0)
WINAPI_CONST(GetSysColor, 1, 0x00C0C0C0)
WINAPI_CONST(GetSysColorBrush, 1, SOMETHING)
WINAPI_CONST(FillRect, 3, 1)
WINAPI_CONST(DrawEdge, 4, 1)
WINAPI_CONST(DrawFocusRect, 2, 1)
WINAPI_CONST(DrawTextA, 5, 0)
WINAPI_CONST(DrawTextW, 5, 0)
WINAPI_CONST(DrawTextExA, 6, 0)
WINAPI_CONST(DrawTextExW, 6, 0)
WINAPI_CONST(CreateSolidBrush, 1, SOMETHING)
WINAPI_CONST(CreatePen, 3, SOMETHING)
WINAPI_CONST(CreateCompatibleDC, 1, SOMETHING)
WINAPI_CONST(DeleteDC, 1, 1)
WINAPI_CONST(DeleteObject, 1, 1)
WINAPI_CONST(SelectObject, 2, SOMETHING)
WINAPI_CONST(GetStockObject, 1, SOMETHING)
WINAPI_(GetObjectA, 3) { if (ARG(2)) memset(ARGP(void, 2), 0, ARG(1)); return ARG(1); }
WINAPI_(GetDeviceCaps, 2)
{
    switch (ARG(1)) {
    case 8: return SCREEN_WIDTH;
    case 10: return SCREEN_HEIGHT;
    case 12: return 32;
    case 14: return 1;
    case 88: case 90: return 96;
    default: return 0;
    }
}
WINAPI_CONST(BitBlt, 9, 1)
WINAPI_CONST(StretchBlt, 11, 1)
WINAPI_CONST(PatBlt, 6, 1)
WINAPI_CONST(SetTextColor, 2, 0)
WINAPI_CONST(SetBkColor, 2, 0)
WINAPI_CONST(SetBkMode, 2, 1)
WINAPI_CONST(SetDeviceGammaRamp, 2, 1)
WINAPI_CONST(CreateCompatibleBitmap, 3, SOMETHING)
WINAPI_CONST(CreateDIBitmap, 6, SOMETHING)
WINAPI_CONST(ExtTextOutA, 8, 1)
WINAPI_CONST(TextOutW, 5, 1)
WINAPI_CONST(LineTo, 3, 1)
WINAPI_CONST(MoveToEx, 4, 1)
WINAPI_CONST(Rectangle, 5, 1)
static uint32_t text_size(void) { MEM32(ARG(3)) = 8 * ARG(2); MEM32(ARG(3) + 4) = 16; return 1; }
WINAPI_(GetTextExtentPoint32A, 4) { return text_size(); }
WINAPI_(GetTextExtentPoint32W, 4) { return text_size(); }
