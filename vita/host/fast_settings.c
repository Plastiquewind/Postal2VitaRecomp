/* The console's "set CLASS PROPERTY VALUE" (UObject::GlobalSetProperty). Loading a saved game does it 14 times for the difficulty,
 * and each took 0.21 s on the Vita: it asks 80,000 objects whether they are of the class, writes all settings of the class to
 * the configuration (UObject::SaveConfig), and has every class that comes from it read all of its settings again (LoadConfig).
 *
 * - The two loops over all objects go straight to the next one that they do something with.
 * - When the same class was set just before, only the property that is set now can differ, so only that one is written and
 *   read. Just before means: in the same frame and level, with no other saving or loading of settings since.
 *
 * All of these are called from the translated code (HOOKS in tools/tune.py), at the heads of its loops: they move the loop on, and
 * the original does the work. */
#include "shim.h"
#include "objects.h"

#define SUPER 0x28u                         /* UStruct: the class it extends */
extern uint32_t host_level_loads, d3d8_frames;

static uint32_t class, property;            /* what is set now */
static uint32_t set_frame, save_frame;      /* EBP in GlobalSetProperty, after its loop, and in its SaveConfig; 0 outside */
static uint32_t whole_class, whole_loads, whole_frames;     /* the class whose settings are all written and read */
static uint32_t one_only, one_done;         /* only `property` is needed; EBP of the loop that has had it */

static int extends(uint32_t from, uint32_t wanted)
{
    for (; from; from = MEM32(from + SUPER)) if (from == wanted) return 1;
    return 0;
}

/* GlobalSetProperty's loop over the objects of the class */
void settings_next(void);
void settings_next(void)
{
    const uint32_t list = MEM32(GOBJECTS), count = MEM32(GOBJECTS + 4);
    uint32_t i = MEM32(g_ebp - 0x1Cu);
    class = MEM32(g_ebp + 0xCu);
    while (i < count && (!MEM32(list + 4 * i) || !extends(CLASS(MEM32(list + 4 * i)), class))) ++i;
    MEM32(g_ebp - 0x1Cu) = i;
    if (i < count) return;
    property = MEM32(g_ebp + 0x10u);
    set_frame = g_ebp;
    one_only = whole_class == class && whole_loads == host_level_loads && whole_frames == d3d8_frames;
    whole_class = one_done = 0;
}

/* The loops over a class's properties and those of the classes it extends: class and property, which are 0 at the end. */
static void only_property(uint32_t iterator)
{
    if (!one_only || !MEM32(iterator + 4)) return;
    const uint32_t owner = OWNER(property);
    if (one_done != g_ebp && extends(MEM32(iterator), owner)) {
        one_done = g_ebp;
        MEM32(iterator) = owner;
        MEM32(iterator + 4) = property;
    } else one_done = MEM32(iterator) = MEM32(iterator + 4) = 0;
}
void settings_save(void);
void settings_save(void)
{
    if (!set_frame || MEM32(g_ebp) != set_frame) { whole_class = 0; return; }
    save_frame = g_ebp;
    only_property(g_ebp - 0x122Cu);
}
void settings_load(void);
void settings_load(void)
{
    uint32_t frame = g_ebp;
    for (int i = 0; save_frame && i < 64 && frame < save_frame; ++i) frame = MEM32(frame);      /* LoadConfig calls itself for the extended class */
    if (!save_frame || frame != save_frame) { whole_class = 0; return; }
    only_property(g_ebp - 0xA38u);
}
/* SaveConfig's loop over the classes that come from the one in ESI */
void settings_child(void);
void settings_child(void)
{
    const uint32_t list = MEM32(GOBJECTS), count = MEM32(GOBJECTS + 4), from = g_esi, a_class = CLASS(from);
    uint32_t i = MEM32(g_ebp - 0x1228u);
    while (i < count && (!MEM32(list + 4 * i) || !extends(CLASS(MEM32(list + 4 * i)), a_class) || !extends(MEM32(list + 4 * i), from))) ++i;
    MEM32(g_ebp - 0x1228u) = i;
}
void settings_saved(void);
void settings_saved(void)
{
    if (!save_frame || g_ebp != save_frame) return;
    whole_class = class;
    whole_loads = host_level_loads;
    whole_frames = d3d8_frames;
    set_frame = save_frame = one_only = 0;
}
