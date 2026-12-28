/* The engine's garbage collection (UObject::CollectGarbage) marks what can be reached by sending every object through an archive that
 * writes nothing: only two of its methods do anything, the one for a pointer to an object and the one for a name. Yet it was
 * shown each number, text, vertex and animation key, one by one, and a loaded level has 80,000 objects.
 *
 * - The variables of an object or structure (UStruct::SerializeBin): a list for each class, made when it is first met, has
 *   only those that hold pointers or names, with structures and lists taken apart.
 * - A pointer to what is reached already, as most are, needs no call.
 * - Lists of animation keys, vertices and triangles are left out.
 *
 * mark_begins, mark_ends and mark_variables are called from the translated code (HOOKS in tools/tune.py). With
 * P2_SCENE_CHECK_BUILD the original marks everything again, and all flags of objects and names are compared. */
#include <stdlib.h>
#include "shim.h"
#include "objects.h"

#define MARKER 0x980AD0E8u                  /* the archive's table of methods */
#define MARK_OBJECT 0x18u                   /* its method for a pointer */
#define REFERENCES 0x981E22D0u              /* how many pointers it was shown, for the log */
#define FLAGS 0x1Cu                         /* an object: its flags; a name has them at 4 */
#define UNREACHED 2u
#define ELIMINATED 0x400u                   /* pointers to it are cleared */

#define CHILDREN 0x3Cu                      /* a class or structure: its first field; a field: the next */
#define NEXT 0x2Cu
#define SUPER 0x28u                         /* a class: the one it extends */
#define EXTENDS 0x7Cu                       /* the method that gives the class or structure this one extends */
#define SERIALIZE_BIN 0x84u                 /* methods of a structure, and of a property */
#define SERIALIZE_ITEM 0x90u
#define PROPERTY 0x981EDB18u                /* the class UProperty */
#define TIMES 0x34u                         /* a property: how many elements, the size of one, its place in the object */
#define SIZE 0x38u
#define OFFSET 0x48u
#define INNER 0x6Cu                         /* the structure's type, or the property that describes a list's elements */
#define SHOULD_SERIALIZE 0x9800173Au        /* UProperty::ShouldSerializeValue(archive) */

#define SAME_BIN 0x98003E9Fu                /* UStruct::SerializeBin, and SerializeItem of each kind, as the tables have them */
#define AN_OBJECT 0x98002FE0u
#define A_NAME 0x980015AFu
#define AN_INT 0x98002667u
#define A_FLOAT 0x98002568u
#define A_BYTE 0x980027B1u
#define A_BOOL 0x98003F0Du
#define A_TEXT 0x98003346u
#define A_STRUCTURE 0x98003918u
#define A_LIST 0x98003459u

typedef struct item_list item_list;
typedef struct { uint32_t offset, times, size, property; item_list *elements; enum { POINTER, NAME, LIST, OTHER } kind; } item;
struct item_list { uint32_t count, room; item *items; };

#define TYPES 8192u                         /* a power of 2 */
static struct { uint32_t type; item_list *list; } types[TYPES];
static uint32_t type_count, failed;
#ifdef P2_SCENE_CHECK_BUILD
static int off;
#else
#define off 0
#endif

static void list_free(item_list *l)
{
    if (!l) return;
    for (uint32_t i = 0; i < l->count; ++i) list_free(l->items[i].elements);
    free(l->items);
    free(l);
}
static void forget(void)
{
    if (!type_count) return;
    for (uint32_t i = 0; i < TYPES; ++i) {
        list_free(types[i].list);
        types[i].type = 0;
        types[i].list = NULL;
    }
    type_count = 0;
}

static uint32_t method_call(uint32_t function, uint32_t object, int count, const uint32_t *arguments)
{
    g_ecx = object;
    return guest_call(function, count, arguments, 1);
}
static void add(item_list *l, item what)
{
    if (l->count == l->room) {
        item *more = realloc(l->items, (l->room = l->room ? 2 * l->room : 4) * sizeof *more);
        if (!more) { failed = 1; l->room = l->count; list_free(what.elements); return; }
        l->items = more;
    }
    l->items[l->count++] = what;
}
static void add_type(item_list *l, uint32_t type, uint32_t offset, uint32_t archive, int depth);
static void add_property(item_list *l, uint32_t p, uint32_t offset, uint32_t times, uint32_t archive, int depth)
{
    const uint32_t kind = MEM32(MEM32(p) + SERIALIZE_ITEM), size = MEM32(p + SIZE), inner = MEM32(p + INNER);
    item what = {offset, times, size, p, NULL, OTHER};
    if (kind == AN_INT || kind == A_FLOAT || kind == A_BYTE || kind == A_BOOL || kind == A_TEXT) return;
    if (kind == AN_OBJECT) what.kind = POINTER;
    else if (kind == A_NAME) what.kind = NAME;
    else if (kind == A_STRUCTURE && depth < 8 && times <= 16 && MEM32(MEM32(inner) + SERIALIZE_BIN) == SAME_BIN) {
        for (uint32_t i = 0; i < times; ++i) add_type(l, inner, offset + i * size, archive, depth + 1);
        return;
    } else if (kind == A_LIST && depth < 8) {
        item_list *elements = calloc(1, sizeof *elements);
        if (!elements) { failed = 1; return; }
        add_property(elements, inner, 0, 1, archive, depth + 1);
        if (!elements->count) { list_free(elements); return; }
        what.kind = LIST;
        what.size = 12;
        what.elements = elements;
    }
    add(l, what);
}
static void add_type(item_list *l, uint32_t type, uint32_t offset, uint32_t archive, int depth)
{
    for (; type; type = method_call(MEM32(MEM32(type) + EXTENDS), type, 0, NULL))
        for (uint32_t field = MEM32(type + CHILDREN); field; field = MEM32(field + NEXT)) {
            uint32_t class = CLASS(field);
            while (class && class != PROPERTY) class = MEM32(class + SUPER);
            if (class && method_call(SHOULD_SERIALIZE, field, 1, &archive))
                add_property(l, field, offset + MEM32(field + OFFSET), MEM32(field + TIMES), archive, depth);
        }
}
static const item_list *list_of(uint32_t type, uint32_t archive)
{
    uint32_t at = (type * 0x9E3779B1u) >> 19;
    while (types[at].type && types[at].type != type) at = (at + 1) & (TYPES - 1);
    if (types[at].type) return types[at].list;
    if (type_count >= TYPES / 4 * 3) return NULL;
    item_list *l = calloc(1, sizeof *l);
    if (!l) return NULL;
    failed = 0;
    add_type(l, type, 0, archive, 0);
    if (failed) { list_free(l); return NULL; }
    types[at].type = type;
    types[at].list = l;
    ++type_count;
    return l;
}

/* 1 when there is nothing to do for the pointer but to count it */
static inline int reached(uint32_t object)
{
    if (object && MEM32(object + FLAGS) & (UNREACHED | ELIMINATED)) return 0;
    ++MEM32(REFERENCES);
    return 1;
}
static void mark(const item_list *l, uint32_t data, uint32_t archive)
{
    for (const item *it = l->items, *end = it + l->count; it < end; ++it)
        for (uint32_t i = 0, at = data + it->offset; i < it->times; ++i, at += it->size)
            switch (it->kind) {
            case POINTER:
                if (!reached(MEM32(at))) method_call(MEM32(MARKER + MARK_OBJECT), archive, 1, &at);
                break;
            case NAME:
                MEM32(MEM32(MEM32(FNAMES) + 4 * MEM32(at)) + 4) &= ~UNREACHED;
                break;
            case LIST:                      /* where its elements are and how many can only be read anew each time */
                for (uint32_t j = 0; (int32_t)j < (int32_t)MEM32(at + 4); ++j) mark(it->elements, MEM32(at) + j * MEM32(MEM32(it->property + INNER) + SIZE), archive);
                break;
            case OTHER: {
                const uint32_t arguments[3] = {archive, at, 0};
                method_call(MEM32(MEM32(it->property) + SERIALIZE_ITEM), it->property, 3, arguments);
            } }
}

/* In SerializeBin, before it looks for the first variable: archive in EBX, class in ESI, the data at EBP+C. Without a class it
 * finds none. */
void mark_variables(void);
void mark_variables(void)
{
    if (MEM32(g_ebx) != MARKER || off) return;
    const item_list *l = list_of(g_esi, g_ebx);
    if (!l) return;
    mark(l, MEM32(g_ebp + 0xCu), g_ebx);
    g_esi = 0;
}

/* The archive's method for a pointer, also called for what is not a script variable */
void __real_sub_9806D030(void);
void __wrap_sub_9806D030(void);
void __wrap_sub_9806D030(void)
{
    if (off || !reached(MEM32(ARG(0)))) { __real_sub_9806D030(); return; }
    g_eax = g_ecx;
    g_esp += 8;
}

/* Lists without pointers and names: operator<<(archive, list) */
#define PLAIN(function) \
    void __real_##function(void); \
    void __wrap_##function(void); \
    void __wrap_##function(void) \
    { \
        const uint32_t archive = ARG(0); \
        if (MEM32(archive) != MARKER || off) { __real_##function(); return; } \
        g_eax = archive; \
        g_esp += 4; \
    }
PLAIN(sub_984921F0)                         /* an animation's movements */
PLAIN(sub_984AE370)                         /* a mesh's triangles for collisions, and their tree */
PLAIN(sub_984AE4F0)
PLAIN(sub_98470420)                         /* colours, places in textures, vertices, numbers of vertices */
PLAIN(sub_984703E0)
PLAIN(sub_9835E580)
PLAIN(sub_9835D060)

void mark_begins(void);
void mark_begins(void) { forget(); }

#ifdef P2_SCENE_CHECK_BUILD
#define NEW_MARKER 0x98004034u              /* the archive's constructor, and UObject::SerializeRootSet(archive, keep, 40) */
#define MARK_ALL 0x980016B3u
static void check(void)
{
    const uint32_t objects = MEM32(GOBJECTS), count = MEM32(GOBJECTS + 4), names = MEM32(FNAMES), name_count = MEM32(FNAMES + 4);
    const uint32_t shown = MEM32(REFERENCES), known = type_count, esp = g_esp, archive = g_esp - 0x100u;
    uint32_t *flags = malloc(4 * (count + name_count)), wrong = 0, reachable = 0;
    if (MEM32(g_ebp - 0x58u) != MARKER || !flags) { free(flags); return; }
    for (uint32_t i = 0; i < count; ++i) flags[i] = MEM32(objects + 4 * i) ? MEM32(MEM32(objects + 4 * i) + FLAGS) : 0;
    for (uint32_t i = 0; i < name_count; ++i) flags[count + i] = MEM32(names + 4 * i) ? MEM32(MEM32(names + 4 * i) + 4) : 0;
    const uint32_t arguments[3] = {archive, MEM32(g_ebp + 8), 0x40};
    off = 1;
    g_esp = archive - 0x20u;
    method_call(NEW_MARKER, archive, 0, NULL);
    guest_call(MARK_ALL, 3, arguments, 0);
    g_esp = esp;
    off = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t now = MEM32(objects + 4 * i) ? MEM32(MEM32(objects + 4 * i) + FLAGS) : 0;
        reachable += MEM32(objects + 4 * i) && !(now & UNREACHED);
        if (now != flags[i] && ++wrong < 9) {
            char name[64], class[64];
            object_name(name, MEM32(objects + 4 * i));
            object_name(class, CLASS(MEM32(objects + 4 * i)));
            host_log("CHECK collect: %s %s has %08X, not %08X\n", class, name, (unsigned)flags[i], (unsigned)now);
        }
    }
    for (uint32_t i = 0; i < name_count; ++i)
        if ((MEM32(names + 4 * i) ? MEM32(MEM32(names + 4 * i) + 4) : 0) != flags[count + i] && ++wrong < 9) host_log("CHECK collect: name %u\n", (unsigned)i);
    host_log("CHECK collect: %u of %u objects reached, %u names, %u classes, %u wrong; %u pointers, %u in the original\n", (unsigned)reachable, (unsigned)count,
             (unsigned)name_count, (unsigned)known, (unsigned)wrong, (unsigned)shown, (unsigned)MEM32(REFERENCES));
    free(flags);
}
#endif
/* Before what was not reached is removed: PurgeGarbage's beginning, still with CollectGarbage's EBP */
void mark_ends(void);
void mark_ends(void)
{
#ifdef P2_SCENE_CHECK_BUILD
    check();
#endif
    forget();
}
