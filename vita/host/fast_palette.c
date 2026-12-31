/* Textures that change all the time: the water of puddles and drains, and the like. The game computes a picture of one byte
 * a pixel, which is a number in a palette, and the renderer loads it again in every frame as 32 bits a pixel. On the Vita
 * that took 22 ms for 256 by 256: the lock read the old picture back from the chip's memory, the translated code looked up
 * one pixel at a time, and the unlock put the pixels in the chip's order.
 *
 * - The renderer's loading writes whole levels, so its locks need no old picture (gpu_whole_levels).
 * - The palette is looked up here, straight into the chip's memory where that is possible (gpu_texture_from_palette). */
#include "shim.h"
#include "d3d8.h"

void __real_sub_984EDC80(void);             /* Engine: a texture's (level, to, pitch, format, colour of the level) */
void __wrap_sub_984EDC80(void);

#ifndef WORLD_TEST                          /* world_test.c has its own there */
void __real_sub_98B88A40(void);             /* D3DDrv: the renderer's texture.(the engine's): loads it */
void __wrap_sub_98B88A40(void);
void __wrap_sub_98B88A40(void)
{
    const int before = gpu_whole_levels;
    gpu_whole_levels = 1;
    __real_sub_98B88A40();
    gpu_whole_levels = before;
}
#endif

#define TEXTURE(interface) MEM32((interface) + 0xCu)
#define FORMAT 0x38u
#define PALETTE 0x50u
#define FLAGS 0x7Cu
#define MASKED 1u
#define NO_LOADING 0x40u                    /* its levels are always in memory */
#define LEVELS 0xA8u
#define LEVEL 40u
#define P8 0u
#define RGBA8 5u
#define THE_PALETTE 0x9885D8B0u             /* the engine's copy of the palette in use */

void __wrap_sub_984EDC80(void)
{
    const uint32_t texture = TEXTURE(g_ecx), wanted = MEM32(g_esp + 4u), to = MEM32(g_esp + 8u), pitch = MEM32(g_esp + 12u);
    if (MEM8(texture + FORMAT) != P8 || MEM32(g_esp + 16u) != RGBA8 || MEM32(g_esp + 20u) || !(MEM8(texture + FLAGS) & NO_LOADING)) {
        __real_sub_984EDC80();
        return;
    }
    const uint32_t level = MEM32(texture + LEVELS) + LEVEL * wanted, width = MEM32(level + 4u), height = MEM32(level + 8u), from = MEM32(level + 0x1Cu),
                   colours = MEM32(texture + PALETTE), count = colours ? MEM32(colours + 0x2Cu) : 0;
    if (!from || count != 256 || pitch != 4u * width) {
        __real_sub_984EDC80();
        return;
    }
    uint32_t *palette = (uint32_t *)GPTR(THE_PALETTE);
    memcpy(palette, GPTR(MEM32(colours + 0x28u)), 4 * 256);
    if (MEM8(texture + FLAGS) & MASKED) palette[0] = 0;
    const uint8_t *numbers = GPTR(from);
#ifdef P2_SCENE_CHECK_BUILD
    /* Compares with what the original writes. */
    uint32_t *copy = malloc(4 * width * height), wrong = 0;
    static uint32_t checked, all_wrong;
    const uint32_t stack = g_esp;
    if (copy) for (uint32_t i = 0; i < width * height; ++i) copy[i] = palette[numbers[i]];
    __real_sub_984EDC80();
    if (copy) for (uint32_t i = 0; i < width * height; ++i) wrong += copy[i] != MEM32(to + 4 * i);
    all_wrong += wrong;
    if (++checked < 8 || !(checked % 200) || wrong) host_log("CHECK palette texture %ux%u level %u: %u pixels wrong, %u in %u so far\n", (unsigned)width, (unsigned)height,
                                                             (unsigned)wanted, (unsigned)wrong, (unsigned)all_wrong, (unsigned)checked);
    if (g_esp != stack + 24u) host_log("CHECK palette texture: the stack moved by %d\n", (int)(g_esp - stack));
    free(copy);
#else
    if (!gpu_texture_from_palette(GPTR(to), numbers, palette, width, height)) {
        uint32_t *row = (uint32_t *)GPTR(to);
        for (uint32_t i = 0; i < width * height; ++i) row[i] = palette[numbers[i]];
    }
    g_esp += 24u;
#endif
}
