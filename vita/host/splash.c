/* The picture while the game loads: its own splash picture, from the player's copy, over a bar that fills and has a light
 * running along it, so that a waiting console does not look like a sleeping one. Drawn by a thread of its own straight
 * into a picture that is shown until the renderer has its first one. */
#include "shim.h"
#include "blocks.h"
#include "splash.h"
#include "message_font.h"
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>

#define BAR_LEFT 160
#define BAR_WIDTH 640
#define BAR_TOP 514
#define BAR_HEIGHT 10
#define PICTURE_TOP 14
#define PICTURE_HEIGHT 480

static SceUID memory = -1, thread = -1;
static uint32_t *pixels;
static volatile int stop;

static uint32_t word(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* A Windows picture with a palette of 256 colours, without compression, scaled smoothly. */
static void draw_picture(const uint8_t *file, uint32_t size)
{
    if (size < 54 || file[0] != 'B' || file[1] != 'M') return;
    uint32_t data = word(file + 10), head = word(file + 14), width = word(file + 18), height = word(file + 22), row = (width + 3) & ~3u;
    if (head > 1000 || width < 2 || height < 2 || width > 2048 || height > 2048 || file[28] != 8 || word(file + 30) ||
        14 + head + 1024 > data || data > size || row * height > size - data) return;
    const uint8_t *palette = file + 14 + head;
    uint32_t wide = width * PICTURE_HEIGHT / height;
    if (wide > SCREEN_WIDTH) wide = SCREEN_WIDTH;
    for (uint32_t y = 0; y < PICTURE_HEIGHT; ++y) {
        uint32_t fy = y * ((height - 1) << 8) / PICTURE_HEIGHT, *out = pixels + (PICTURE_TOP + y) * SCREEN_WIDTH + (SCREEN_WIDTH - wide) / 2;
        const uint8_t *upper = file + data + (height - 1 - (fy >> 8)) * row, *lower = upper - row;     /* the last row comes first */
        for (uint32_t x = 0; x < wide; ++x) {
            uint32_t fx = x * ((width - 1) << 8) / wide, i = fx >> 8, u = fx & 255, v = fy & 255, color = 0xFF000000u;
            for (int c = 0; c < 3; ++c) {
                uint32_t a = palette[4 * upper[i] + c] * (256 - u) + palette[4 * upper[i + 1] + c] * u;
                uint32_t b = palette[4 * lower[i] + c] * (256 - u) + palette[4 * lower[i + 1] + c] * u;
                color |= ((a * (256 - v) + b * v) >> 16) << (16 - 8 * c);       /* blue, green, red in the palette */
            }
            out[x] = color;
        }
    }
}

static void draw_bar(uint32_t filled, uint32_t light)
{
    for (uint32_t x = 0; x < BAR_WIDTH; ++x) {
        uint32_t away = x > light ? x - light : light - x, glow = away < 48 ? 48 - away : 0;
        uint32_t red = (x < filled ? 176 : 40) + glow, green = (x < filled ? 16 : 10) + glow / 2;
        uint32_t color = 0xFF000000u | green << 8 | (red > 255 ? 255 : red);
        for (uint32_t y = 0; y < BAR_HEIGHT; ++y) pixels[(BAR_TOP + y) * SCREEN_WIDTH + BAR_LEFT + x] = color;
    }
}

static int run(SceSize size, void *arguments)
{
    (void)size; (void)arguments;
    uint32_t filled = 0;
    for (uint32_t n = 0; !stop; ++n) {
        uint32_t now = blocks_progress() * BAR_WIDTH / 1000;
        if (now > filled) filled = now;
        draw_bar(filled, n * 8 % (BAR_WIDTH + 200));
        sceKernelDelayThread(33000);
    }
    return 0;
}

void splash_show(const char *picture)
{
    void *base = NULL;
    uint32_t size = 0;
    memory = sceKernelAllocMemBlock("splash", SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW, 0x200000, NULL);
    if (memory < 0 || sceKernelGetMemBlockBase(memory, &base) < 0) { host_log("splash: no memory: %08X\n", (unsigned)memory); return; }
    pixels = base;
    for (uint32_t i = 0; i < SCREEN_WIDTH * SCREEN_HEIGHT; ++i) pixels[i] = 0xFF000000u;
    uint8_t *file = host_read_file(picture, &size);
    if (file) draw_picture(file, size);
    free(file);
    const SceDisplayFrameBuf shown = {.size = sizeof shown, .base = pixels, .pitch = SCREEN_WIDTH, .pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8,
                                      .width = SCREEN_WIDTH, .height = SCREEN_HEIGHT};
    int r = sceDisplaySetFrameBuf(&shown, SCE_DISPLAY_SETBUF_NEXTFRAME);
    if (r < 0) host_log("splash: not shown: %08X\n", (unsigned)r);
    thread = sceKernelCreateThread("splash", run, 0x10000100 - 5, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (thread >= 0) sceKernelStartThread(thread, 0, NULL);
}

int splash_is_up(void) { return pixels != NULL; }

/* When another picture is on the screen. */
void splash_end(void)
{
    if (!pixels) return;
    stop = 1;
    if (thread >= 0) { sceKernelWaitThreadEnd(thread, NULL, NULL); sceKernelDeleteThread(thread); }
    sceDisplayWaitVblankStart();
    sceDisplayWaitVblankStart();
    pixels = NULL;
    sceKernelFreeMemBlock(memory);
}

static uint32_t letter(char c) { return c >= ' ' && c <= '~' ? (uint32_t)(c - ' ') : (uint32_t)('?' - ' '); }
static void draw_letter(uint32_t which, uint32_t left, uint32_t top, uint32_t color)
{
    const uint32_t row = (letter_width[which] + 1u) / 2;
    const uint8_t *dots = letter_dots + letter_start[which];
    for (uint32_t y = 0; y < LETTER_HEIGHT; ++y)
        for (uint32_t x = 0; x < letter_width[which]; ++x) {
            const uint32_t strength = (dots[y * row + x / 2] >> 4 * (x & 1) & 15) * 17;
            uint32_t out = 0xFF000000u;
            for (int c = 0; c < 24; c += 8) out |= (color >> c & 255) * strength / 255 << c;
            if (strength && left + x < SCREEN_WIDTH && top + y < SCREEN_HEIGHT) pixels[(top + y) * SCREEN_WIDTH + left + x] = out;
        }
}
/* Returns the place below. Lines are broken at spaces, and a path, which has none, at its slashes. */
static uint32_t draw_text(const char *text, uint32_t top, uint32_t color)
{
    enum { LEFT = 60, WIDE = SCREEN_WIDTH - 2 * LEFT };
    while (*text) {
        uint32_t length = 0, fits = 0, wide = 0;
        for (; text[length] && text[length] != '\n'; ++length) {
            wide += letter_width[letter(text[length])];
            if (wide > WIDE) break;
            if (text[length] == ' ' || text[length] == '/') fits = length + 1;
        }
        if (text[length] && text[length] != '\n' && fits) length = fits;
        for (uint32_t i = 0, x = LEFT; i < length; ++i) {
            draw_letter(letter(text[i]), x, top, color);
            x += letter_width[letter(text[i])];
        }
        top += length ? LETTER_HEIGHT : LETTER_HEIGHT / 2;
        text += length;
        if (*text == '\n') ++text;
    }
    return top;
}

void message_show(const char *text)
{
    host_log("MESSAGE %s\n", text);
    host_log_sync();
    if (!pixels) return;
    stop = 1;
    if (thread >= 0) sceKernelWaitThreadEnd(thread, NULL, NULL);
    for (uint32_t i = 0; i < SCREEN_WIDTH * SCREEN_HEIGHT; ++i) pixels[i] = 0xFF000000u;
    draw_text("POSTAL 2 cannot start", 50, 0x3030E0);       /* blue, green, red */
    draw_text(text, 110, 0xE8E8E8);
    draw_text("Press any button to close.", SCREEN_HEIGHT - 70, 0xA0A0A0);
    const uint32_t any = SCE_CTRL_CROSS | SCE_CTRL_CIRCLE | SCE_CTRL_SQUARE | SCE_CTRL_TRIANGLE | SCE_CTRL_START | SCE_CTRL_SELECT;
    SceCtrlData pad;
    int released = 0;                       /* the button that started the app may still be down */
    for (;;) {
        sceKernelDelayThread(50000);
        const int down = sceCtrlPeekBufferPositive(0, &pad, 1) > 0 && (pad.buttons & any);
        if (!down) released = 1;
        else if (released) return;
    }
}
