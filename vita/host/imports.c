/* Functions of Windows DLLs that the host implements. Each import gets an address in a range no module and no memory
 * uses; void_resolve turns it into the host function. An import nobody implements still gets one, and traps with its
 * name when the game calls it, so the log says what to write next. */
#include "host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define IMPORT_BASE 0xF0000000u
#define IMPORT_MAX 2048

/* Every SHIM of the host (shim.h) puts one entry into this section. */
extern const host_import __start_host_shims[] __attribute__((weak)), __stop_host_shims[] __attribute__((weak));

static struct { const char *dll, *name; recomp_func_t fn; } bound[IMPORT_MAX];
static uint32_t bound_count;

uint32_t host_import_address(const char *dll, const char *name, int *implemented)
{
    char numbered[64];
    const host_import *found = NULL;
    if (name[0] == '#') snprintf(numbered, sizeof numbered, "%s%s", dll, name);
    for (const host_import *i = __start_host_shims; i < __stop_host_shims; ++i)
        if (name[0] == '#' ? !strcasecmp(i->name, numbered) : !strcmp(i->name, name)) { found = i; break; }
    *implemented = found != NULL;
    if (found && found->data) return (uint32_t)(uintptr_t)found->data;
    for (uint32_t i = 0; i < bound_count; ++i)
        if (!strcasecmp(bound[i].dll, dll) && !strcmp(bound[i].name, name)) return IMPORT_BASE + 16 * i;
    if (bound_count == IMPORT_MAX) void_lift_trap(0, "too many imports");
    /* The names are in the mapped images, which stay. An ordinal's "#n" is not, so copy that one. */
    bound[bound_count].dll = dll;
    bound[bound_count].name = name[0] == '#' ? strdup(name) : name;
    bound[bound_count].fn = found ? found->fn : NULL;
    return IMPORT_BASE + 16 * bound_count++;
}

static uint32_t slot_of(uint32_t address)
{
    uint32_t offset = address - IMPORT_BASE;
    return offset % 16 == 0 && offset / 16 < bound_count ? offset / 16 : IMPORT_MAX;
}

const char *host_import_name(uint32_t address)
{
    uint32_t slot = slot_of(address);
    return slot < IMPORT_MAX ? bound[slot].name : NULL;
}

recomp_func_t host_import_function(uint32_t address)
{
    uint32_t slot = slot_of(address);
    if (slot == IMPORT_MAX) return NULL;
    if (!bound[slot].fn) {
        host_log("import without an implementation: %s!%s\n", bound[slot].dll, bound[slot].name);
        void_lift_trap(address, bound[slot].name);
    }
    return bound[slot].fn;
}
