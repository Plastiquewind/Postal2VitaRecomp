/* How the host reads the engine's objects. The addresses follow from config/modules.json. */
#ifndef P2_OBJECTS_H
#define P2_OBJECTS_H

#include "shim.h"

#define GOBJECTS 0x981E776Cu                /* UObject::GObjObjects: address, count */
#define FNAMES 0x981E15F0u                  /* FName::Names */

/* UObject: owner at 18, name at 20, class at 24, then its variables; UStruct: size of its objects at 40. */
#define OWNER(object) MEM32((object) + 0x18)
#define CLASS(object) MEM32((object) + 0x24)
#define FIRST_VARIABLE 0x28u
#define OBJECT_SIZE(class) MEM32((class) + 0x40)

static inline void object_name(char out[64], uint32_t object)
{
    w_narrow(out, (const wchar16 *)GPTR(MEM32(MEM32(FNAMES) + 4 * MEM32(object + 0x20)) + 12), 64);
}

static inline uint32_t object_package(uint32_t object)
{
    while (OWNER(object)) object = OWNER(object);
    return object;
}

/* Where a class's script variable lies in its objects, and the bit of one that is only true or false; 0 if unknown (corners.c). */
uint32_t object_variable(const char *class, const char *name);
uint32_t object_switch(const char *class, const char *name);

#endif
