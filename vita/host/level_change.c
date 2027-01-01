/* Releases the old level before the next one loads. On a PC both are in memory for a while, and the old one even stays:
 * screens that live through the change (map, newspaper, loading) keep objects of it, and one is enough to keep it all.
 *
 * UGameEngine::LoadMap lets go of the old level and then loads the object MyLevel of the new map through Core's
 * StaticLoadObject. host_level_change_install puts itself into Engine's import of that function. At that moment
 * nothing needs the old level any more: what is carried over is already text.
 *
 * When the new level is there, LoadMap marks its actors that are not in the level's list, and collects garbage once more, which
 * clears every reference to the marked ones. That walk through 80,000 objects takes 13 s on the Vita. A saved game has no such
 * actors, as only the listed ones are saved, and some levels have none: then the collection is left out. What nothing refers to,
 * at most 100 KB in the levels tried, goes with the level. */
#include "blocks.h"
#include "objects.h"
#include "far_ticks.h"
#include "second_core.h"
#include "world_test.h"
#include <strings.h>

/* In Core and Engine, at the addresses of config/modules.json. */
#define LEVEL_CLASS 0x986FC3A0u             /* ULevel::PrivateStaticClass */
#define IMPORT_LOAD 0x9886B694u             /* Engine's imports: UObject::StaticLoadObject, UObject::CollectGarbage */
#define IMPORT_COLLECT 0x9886B76Cu
#define MARKED 0x400u                       /* RF_EliminateObject, in the flags at 1C */
#define KEEP_NATIVE 0x04000000u             /* RF_Native, as LoadMap itself collects */

#define AUDIO 0x986EFF28u                   /* USound::Audio, the sound subsystem or 0 */
#define STOP_SOUND 0x98AF77F0u              /* UALAudioSubsystem::StopSound(source) */
#define SOURCES 0x7Cu                       /* its list: address and count; 0x6C bytes each, with the sound at 0 and the actor at 8 */
#define SOURCE_SIZE 0x6Cu
#define VIEWPORT 0x2Cu
#define SET_VIEWPORT 0x78u                 /* in its table of methods */

static uint32_t load_object, collect_garbage;
uint32_t host_level_loads;                  /* how often this was asked for a level */

static int by_value(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

/* The packages of all levels but Entry, which the engine keeps for the time between levels. */
static uint32_t old_levels(uint32_t *packages, uint32_t most)
{
    uint32_t list = MEM32(GOBJECTS), count = MEM32(GOBJECTS + 4), found = 0;
    for (uint32_t i = 0; i < count && found < most; ++i) {
        uint32_t object = MEM32(list + 4 * i);
        char name[64];
        if (!object || CLASS(object) != LEVEL_CLASS) continue;
        object_name(name, object_package(object));
        if (strcasecmp(name, "Entry")) packages[found++] = object_package(object);
    }
    return found;
}

/* Clears what objects outside `package` hold of the objects in it. */
static uint32_t clear_references(uint32_t package)
{
    uint32_t list = MEM32(GOBJECTS), count = MEM32(GOBJECTS + 4), inside_count = 0, cleared = 0;
    uint32_t *inside = malloc(4 * count);
    if (!inside) return 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t object = MEM32(list + 4 * i);
        if (object && object_package(object) == package) inside[inside_count++] = object;
    }
    qsort(inside, inside_count, 4, by_value);
    uint32_t low = inside[0], high = inside[inside_count - 1];
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t object = MEM32(list + 4 * i);
        char name[64];
        if (!object || object_package(object) == package) continue;
        object_name(name, CLASS(object));
        if (!strcmp(name, "LinkerLoad")) continue;          /* the engine closes a package's file with the package */
        uint32_t size = OBJECT_SIZE(CLASS(object));
        for (uint32_t at = FIRST_VARIABLE; at + 4 <= size; at += 4) {
            uint32_t value = MEM32(object + at);
            if (value < low || value > high || !bsearch(&value, inside, inside_count, 4, by_value)) continue;
            MEM32(object + at) = 0;
            ++cleared;
        }
    }
    free(inside);
    return cleared;
}

/* The subsystem has two lists of the old level's actors: what plays, and what has a sound of its place. */
static void quiet(void)
{
    const uint32_t audio = MEM32(AUDIO), none = 0;
    if (!audio) return;
    for (uint32_t i = 0; i < MEM32(audio + SOURCES + 4); ++i) {
        if (!MEM32(MEM32(audio + SOURCES) + i * SOURCE_SIZE + 8)) continue;
        g_ecx = audio;
        guest_call(STOP_SOUND, 1, &i, 1);
    }
    g_ecx = audio;
    /* SetViewport(NULL) empties the second. LoadMap ends with SetViewport(GetViewport()), which fills it anew. */
    const uint32_t viewport = MEM32(audio + VIEWPORT);
    guest_call(MEM32(MEM32(audio) + SET_VIEWPORT), 1, &none, 1);
    MEM32(audio + VIEWPORT) = viewport;
}

static void release_old_levels(void)
{
    uint32_t packages[8], count = old_levels(packages, 8), cleared = 0, before = host_allocated, keep = KEEP_NATIVE;
    if (!count) return;
    quiet();
    for (uint32_t i = 0; i < count; ++i) cleared += clear_references(packages[i]);
    guest_call(collect_garbage, 1, &keep, 0);
    uint32_t left = old_levels(packages, 8);
    host_log("level change: %u old level(s), %u stray references, %u KB before, %u KB after, %u still loaded\n", (unsigned)count,
             (unsigned)cleared, (unsigned)(before >> 10), (unsigned)(host_allocated >> 10), (unsigned)left);
}

/* cdecl: class, owner, name, file, flags, sandbox. LoadMap first only checks the map, with other flags. */
RAW_(engine_StaticLoadObject)
{
    second_core_finish();
    char name[16] = "";
    if (ARG(0) == LEVEL_CLASS && ARG(4) == 1 && ARG(2)) w_narrow(name, ARGP(wchar16, 2), sizeof name);
    const int loads = !strcmp(name, "MyLevel");
    if (ARG(0) == LEVEL_CLASS && ARG(3)) {
        char file[300];
        w_narrow(file, ARGP(wchar16, 3), sizeof file);
        files_level(file);
    }
    if (loads) { ++host_level_loads; far_ticks_forget(); world_test_forget(); release_old_levels(); }
    void_resolve(load_object)();
    if (loads && g_eax) blocks_level_arrived();
}

static uint32_t marked(void)
{
    const uint32_t list = MEM32(GOBJECTS), count = MEM32(GOBJECTS + 4);
    uint32_t found = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t object = MEM32(list + 4 * i);
        found += object && (MEM32(object + 0x1C) & MARKED);
    }
    return found;
}

/* cdecl: the flags that keep an object. */
RAW_(engine_CollectGarbage)
{
    second_core_finish();
    static uint32_t loads;
    if (loads != host_level_loads) {
        loads = host_level_loads;
        const uint32_t actors = marked();
        host_log("level change: %u actors outside the list%s\n", (unsigned)actors, actors ? "" : ", no second collection");
        if (!actors) { g_esp += 4; return; }
    }
    void_resolve(collect_garbage)();
}

void host_level_change_install(void)
{
    int implemented;
    load_object = MEM32(IMPORT_LOAD);
    MEM32(IMPORT_LOAD) = host_import_address("engine", "engine_StaticLoadObject", &implemented);
    collect_garbage = MEM32(IMPORT_COLLECT);
    MEM32(IMPORT_COLLECT) = host_import_address("engine", "engine_CollectGarbage", &implemented);
}
