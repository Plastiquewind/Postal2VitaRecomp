/* The engine's interpreter of scripts, its common operations written by hand. A script is a tree of operations: each one is a byte, followed by what it
 * needs, often further operations. The engine looks each one up in a table (GNatives) and calls it through a pointer with its arguments on the
 * translated stack; that way costs far more than the few instructions of most operations. Scripts take some 10 ms a frame on the Vita.
 *
 * Here one operation calls the next as a C function. What has no version here, as all functions of the engine that scripts call, still goes through the
 * original. Operations are recognised by the address in the engine's table, not by their number. The engine comes in at three places: a function called by
 * another (UObject::CallFunction, after fast_scripts.c had its look), the body of a function (UObject::ProcessInternal), and single operations, when a
 * function of the engine takes its parameters.
 *
 * The order in which things are read and written is the original's, down to the three variables in which the engine keeps where the last variable was.
 * With P2_SCENE_CHECK_BUILD each tree of operations that only reads is done by both, and the results are compared. The word -ownscripts leaves
 * everything to the original.
 *
 *   frame     +4 the function, +8 the object, +C the next byte of code, +10 the variables
 *   variable  +34 how many in a row, +38 size of one, +3C switches, +48 its place, +54 the next with a destructor, +6C what it is made of, or its bit
 *   function  +3C the first variable, +40 room for variables, +48 the code, +6C the first with a destructor, +70 switches, +74 its number if an operation, +7A size of the parameters, +80 */
#include "shim.h"
#include "objects.h"
#include <math.h>
#include <string.h>

int scripts_as_before;                      /* the trial in phases.c, and -ownscripts */

#define OPERATIONS 0x98138C98u              /* GNatives */
#define CASTS 0x9813CC98u                   /* GCasts */
#define VARIABLE MEM32(0x980F34B8u)         /* GProperty, GPropAddr, GPropObject */
#define PLACE MEM32(0x980F34BCu)
#define HOLDER MEM32(0x980F34C0u)
#define LENGTH_WANTED MEM32(0x980F34C4u)    /* bit 0: it was the length of a list */
#define STEPS MEM32(0x9813D09Cu)            /* against loops without an end */
#define DEEP MEM32(0x9813D0A0u)             /* calls within calls */
#define DEBUGGER MEM32(0x980F7F2Cu)
#define FRAME_METHODS 0x980A0198u
#define OBJECT_VARIABLE 0x981ED108u         /* the class UObjectProperty */
#define FUNCTION_CLASS 0x981366C0u
#define NOWHERE 0x9813DFC0u                 /* where the engine writes what has no place */
#define LOGF 0x980011BDu
#define PROCESS_INTERNAL 0x9800172Bu
#define CALL_FUNCTION 0x98001271u
#define DEBUG_INFO 0x42

#define FUNCTION(frame) MEM32((frame) + 4)
#define OBJECT(frame) MEM32((frame) + 8)
#define CODE(frame) MEM32((frame) + 0xC)
#define VARIABLES(frame) MEM32((frame) + 0x10)
#define METHOD(object, offset) MEM32(MEM32(object) + (offset))
#define OUT(type) (*(type *)out)

typedef void operation(uint32_t self, uint32_t frame, void *out);
static operation original;
static operation *fast[256];
static recomp_func_t table[256];            /* what the engine's table leads to */
static operation *casts[256];

#ifdef P2_SCENE_CHECK_BUILD
static int check(uint32_t self, uint32_t frame, void *out);
#endif
static inline __attribute__((always_inline)) void step(uint32_t self, uint32_t frame, void *out)
{
    const uint32_t code = CODE(frame);
#ifdef P2_SCENE_CHECK_BUILD
    if (check(self, frame, out)) return;
#endif
    CODE(frame) = code + 1;
    fast[MEM8(code)](self, frame, out);
}
/* a parameter of an operation: always for the frame's object */
#define TAKE(type, name) type name = 0; step(OBJECT(frame), frame, &name)

static inline __attribute__((always_inline)) void call_operation(recomp_func_t f, uint32_t self, uint32_t frame, void *out)
{
    g_esp -= 12;
    MEM32(g_esp) = RECOMP_RETADDR;
    MEM32(g_esp + 4) = frame;
    MEM32(g_esp + 8) = ADDRESS(out);
    g_ecx = self;
    f();
}
static void original(uint32_t self, uint32_t frame, void *out) { call_operation(table[MEM8(CODE(frame) - 1)], self, frame, out); }

static inline uint32_t method(uint32_t object, uint32_t offset, int count, const uint32_t *arguments)
{
    g_ecx = object;
    return guest_call(METHOD(object, offset), count, arguments, 1);
}
static uint32_t name_text(uint32_t object) { return MEM32(MEM32(FNAMES) + 4 * MEM32(object + 0x20)) + 0xC; }
static void complain(int count, const uint32_t *arguments) { guest_call(LOGF, count, arguments, 0); }

/* UObject::IsInvalidForScript */
static inline int invalid(uint32_t object)
{
    const uint32_t ask = METHOD(object, 0x38);
    if (ask == 0x9800421Eu) return 0;
    if (ask == 0x9822B5E6u && !(MEM32(object + 0x28) & 0x10)) return 0;
    return method(object, 0x38, 0, NULL) != 0;
}
/* UObject::NetDirty: only variables of network games matter */
static inline void changed(uint32_t object, uint32_t variable)
{
    const uint32_t tell = METHOD(object, 0x60);
    if ((tell == 0x98229BB5u || tell == 0x98003B0Cu) && (!variable || !(MEM32(variable + 0x3C) & 0x20))) return;
    method(object, 0x60, 1, &variable);
}

/* ------------------------------------------------------------- values of variables */
enum { WORD = 1, BYTE, BIT, THREE };
static inline int plain_word(uint32_t variable, uint32_t place)
{
    return variable && MEM32(variable + 0x34) == 1 && MEM32(variable + 0x48) == place && (METHOD(variable, 0xA4) == 0x98001D07u || METHOD(variable, 0xA4) == 0x98004020u);
}
/* What kind of copy one value needs, 0 if only the original knows. */
static inline int kind_of(uint32_t variable)
{
    switch (METHOD(variable, 0xA4)) {
    case 0x9800240Fu: return MEM32(variable + 0x3C) & 0x400000u ? 0 : WORD;
    case 0x98004020u: case 0x98001D07u: case 0x98001CE4u: return WORD;
    case 0x980037B0u: return BYTE;
    case 0x98001FEBu: return BIT;
    case 0x980022EDu: {                     /* three numbers, as a vector or a rotator */
        const uint32_t of = MEM32(variable + 0x6C), a = of && MEM32(variable + 0x38) == 12 ? MEM32(of + 0x3C) : 0, b = a ? MEM32(a + 0x2C) : 0, c = b ? MEM32(b + 0x2C) : 0;
        return c && !MEM32(c + 0x2C) && !MEM32(of + 0x28) && plain_word(a, 0) && plain_word(b, 4) && plain_word(c, 8) ? THREE : 0; }
    }
    return 0;
}
/* UProperty::CopySingleValue and CopyCompleteValue, methods A4 and A8 */
static inline void copy(uint32_t variable, void *out, uint32_t from, uint32_t way)
{
    if (way == 0xA4 || MEM32(variable + 0x34) == 1) switch (kind_of(variable)) {
    case WORD: OUT(guest_u32) = MEM32(from); return;
    case BYTE: OUT(uint8_t) = MEM8(from); return;
    case BIT: { const uint32_t bit = MEM32(variable + 0x6C); OUT(guest_u32) = (OUT(guest_u32) & ~bit) | (MEM32(from) & bit); return; }
    case THREE: { const uint32_t a = MEM32(from), b = MEM32(from + 4), c = MEM32(from + 8); guest_u32 *const to = out; to[0] = a; to[1] = b; to[2] = c; return; }
    }
    method(variable, way, 3, (uint32_t[]){ADDRESS(out), from, 0});
}

static inline int is_object(uint32_t variable)
{
    if (METHOD(variable, 0xA4) != 0x9800240Fu) return 0;
    for (uint32_t c = CLASS(variable); c; c = MEM32(c + 0x28)) if (c == OBJECT_VARIABLE) return 1;
    return 0;
}
/* A variable that refers to an object which is gone gives a warning and no value: 1. */
static int refers_to_nothing(uint32_t frame, uint32_t variable, uint32_t place, uint32_t text)
{
    const uint32_t object = MEM32(place);
    if (!object || !is_object(variable) || !invalid(object)) return 0;
    complain(5, (uint32_t[]){frame, 0x2FF, text, name_text(VARIABLE), name_text(object)});
    return 1;
}
static void local_variable(uint32_t self, uint32_t frame, void *out)
{
    (void)self;
    const uint32_t variable = MEM32(CODE(frame)), place = MEM32(variable + 0x48) + VARIABLES(frame);
    CODE(frame) += 4;
    VARIABLE = variable; PLACE = place; HOLDER = 0;
    if (out && !(METHOD(variable, 0xA4) == 0x9800240Fu && refers_to_nothing(frame, variable, place, 0x980A4C40u))) copy(variable, out, place, 0xA8);
}
static void instance_variable(uint32_t self, uint32_t frame, void *out)
{
    const uint32_t variable = MEM32(CODE(frame)), place = MEM32(variable + 0x48) + self;
    CODE(frame) += 4;
    VARIABLE = variable; HOLDER = self; PLACE = place;
    if (out && !(METHOD(variable, 0xA4) == 0x9800240Fu && refers_to_nothing(frame, variable, place, 0x980A4CA8u))) copy(variable, out, place, 0xA8);
}
static void default_variable(uint32_t self, uint32_t frame, void *out)
{
    const uint32_t variable = MEM32(CODE(frame)), place = MEM32(CLASS(self) + 0x4D8) + MEM32(variable + 0x48);
    CODE(frame) += 4;
    VARIABLE = variable; PLACE = place; HOLDER = 0;
    if (out) copy(variable, out, place, 0xA8);
}
static void bool_variable(uint32_t self, uint32_t frame, void *out)
{
    const uint32_t variable = MEM32(CODE(frame) + 1);
    step(self, frame, NULL);
    VARIABLE = variable; HOLDER = self;
    if (out) OUT(guest_u32) = PLACE && (MEM32(PLACE) & MEM32(variable + 0x6C));
}
static void struct_member(uint32_t self, uint32_t frame, void *out)
{
    const uint32_t variable = MEM32(CODE(frame)), of = OWNER(variable), size = MEM32(of + 0x40);
    CODE(frame) += 4;
    uint32_t whole[(size + 11) / 4];        /* never empty */
    memset(whole, 0, size);
    PLACE = 0;
    step(self, frame, whole);
    VARIABLE = variable; HOLDER = self;
    const uint32_t at = MEM32(variable + 0x48);
    if (PLACE) PLACE += at;
    if (out) copy(variable, out, ADDRESS(whole) + at, 0xA8);
    for (uint32_t v = MEM32(of + 0x6C); v; v = MEM32(v + 0x54)) method(v, 0xAC, 1, (uint32_t[]){ADDRESS(whole) + MEM32(v + 0x48)});
}
static void array_element(uint32_t self, uint32_t frame, void *out)
{
    TAKE(int32_t, index);
    VARIABLE = 0;
    step(self, frame, NULL);
    HOLDER = self;
    if (!VARIABLE || !PLACE) return;
    const int32_t count = (int32_t)MEM32(VARIABLE + 0x34);
    if (index >= count || index < 0) {
        complain(5, (uint32_t[]){frame, 0x315, 0x980A4E10u, (uint32_t)index, (uint32_t)count});
        const int32_t last = (int32_t)MEM32(VARIABLE + 0x34) - 1;
        index = index < 0 ? 0 : index < last ? index : last;
    }
    PLACE += MEM32(VARIABLE + 0x38) * (uint32_t)index;
    if (out) copy(VARIABLE, out, PLACE, 0xA4);
}
static void list_element(uint32_t self, uint32_t frame, void *out)
{
    TAKE(int32_t, index);
    VARIABLE = 0;
    step(self, frame, NULL);
    const uint32_t variable = VARIABLE, list = PLACE;
    HOLDER = self;
    if (!variable || !list) return;
    const uint32_t element = MEM32(variable + 0x6C);
    const int32_t count = (int32_t)MEM32(list + 4);
    if (index < 0 || (index >= count && out)) {
        complain(6, (uint32_t[]){frame, 0x315, 0x980A4E68u, name_text(variable), (uint32_t)index, (uint32_t)count});
        PLACE = HOLDER = 0;
        if (out) memset(out, 0, MEM32(element + 0x38));
        return;
    }
    if (index >= count) {
        g_ecx = list;
        guest_call(0x9800285Bu, 2, (uint32_t[]){MEM32(element + 0x38), (uint32_t)(index - count + 1)}, 1);     /* FArray::AddZeroed */
    }
    PLACE = MEM32(list) + MEM32(element + 0x38) * (uint32_t)index;
    if (out) copy(element, out, PLACE, 0xA4);
}

/* ------------------------------------------------------------------- what is done */
static void nothing(uint32_t self, uint32_t frame, void *out) { (void)self; (void)frame; (void)out; }
static void end_parameters(uint32_t self, uint32_t frame, void *out) { (void)self; (void)out; HOLDER = 0; --CODE(frame); }
static int too_many_steps(void) { return ++STEPS > 1000000; }
static void jump(uint32_t self, uint32_t frame, void *out)
{
    if (too_many_steps()) { --STEPS; original(self, frame, out); return; }
    CODE(frame) = MEM32(FUNCTION(frame) + 0x48) + MEM16(CODE(frame));
}
static void jump_if_not(uint32_t self, uint32_t frame, void *out)
{
    if (too_many_steps()) { --STEPS; original(self, frame, out); return; }
    const uint32_t to = MEM16(CODE(frame));
    CODE(frame) += 2;
    TAKE(uint32_t, yes);
    if (!yes) CODE(frame) = MEM32(FUNCTION(frame) + 0x48) + to;
}
static void set_length(uint32_t frame, uint32_t list, uint32_t variable)
{
    LENGTH_WANTED &= ~1u;
    TAKE(int32_t, wanted);
    const uint32_t element = MEM32(variable + 0x6C);
    const int32_t count = (int32_t)MEM32(list + 4);
    if (wanted > count) {
        g_ecx = list;
        guest_call(0x9800285Bu, 2, (uint32_t[]){MEM32(element + 0x38), (uint32_t)(wanted - count)}, 1);
    } else if (wanted < count) {
        for (int32_t i = count - 1; i >= wanted; --i) method(element, 0xAC, 1, (uint32_t[]){MEM32(list) + MEM32(element + 0x38) * (uint32_t)i});
        g_ecx = list;
        guest_call(0x98003788u, 3, (uint32_t[]){(uint32_t)wanted, MEM32(list + 4) - (uint32_t)wanted, MEM32(element + 0x38)}, 1);      /* FArray::Remove */
    }
}
static void let(uint32_t self, uint32_t frame, void *out)
{
    (void)self; (void)out;
    PLACE = 0;
    step(OBJECT(frame), frame, NULL);
    if (!PLACE) {
        complain(3, (uint32_t[]){frame, 0x2FF, 0x980A5278u});
        PLACE = NOWHERE;
        memset(GPTR(NOWHERE), 0, 12);
    } else if (HOLDER && VARIABLE && (MEM32(VARIABLE + 0x3C) & 0x20)) changed(HOLDER, VARIABLE);
    const uint32_t to = PLACE;
    if (LENGTH_WANTED & 1) set_length(frame, to, VARIABLE);
    else step(OBJECT(frame), frame, GPTR(to));
}
static void let_bool(uint32_t self, uint32_t frame, void *out)
{
    (void)self; (void)out;
    PLACE = VARIABLE = HOLDER = 0;
    step(OBJECT(frame), frame, NULL);
    const uint32_t to = PLACE, variable = VARIABLE;
    if (HOLDER && variable && (MEM32(variable + 0x3C) & 0x20)) changed(HOLDER, variable);
    TAKE(uint32_t, yes);
    if (!to) return;
    const uint32_t bit = MEM32(variable + 0x6C);
    MEM32(to) = yes ? MEM32(to) | bit : MEM32(to) & ~bit;
}
static void context(uint32_t self, uint32_t frame, void *out)
{
    uint32_t object = 0;
    step(self, frame, &object);
    if (object && !invalid(object)) {
        CODE(frame) += 3;
        step(object, frame, out);
        return;
    }
    if (object) complain(4, (uint32_t[]){frame, 0x2FF, 0x980A52D8u, name_text(object)});
    else if (VARIABLE) complain(4, (uint32_t[]){frame, 0x2FF, 0x980A5324u, name_text(VARIABLE)});
    else complain(3, (uint32_t[]){frame, 0x2FF, 0x980A5358u});
    if (DEBUGGER) method(DEBUGGER, 4, 0, NULL);
    const uint32_t over = MEM16(CODE(frame)), size = MEM8(CODE(frame) + 2);
    CODE(frame) += 3 + over;
    PLACE = VARIABLE = HOLDER = 0;
    if (out) memset(out, 0, size);
}

/* ---------------------------------------------------------------------- functions */
static inline void debug_info(uint32_t frame, void *out)
{
    if (MEM8(CODE(frame)) != DEBUG_INFO) return;
    ++CODE(frame);
    call_operation(table[DEBUG_INFO], OBJECT(frame), frame, out);
}
static inline void end(uint32_t frame) { ++CODE(frame); debug_info(frame, NULL); }

/* AActor::ProcessRemoteFunction is asked first whether another computer does the function. Not without a network. */
static inline int elsewhere(uint32_t self, uint32_t function, uint32_t variables, uint32_t frame)
{
    const uint32_t ask = METHOD(self, 0x20);
    if (ask == 0x98001B95u) return 0;
    if (ask == 0x9822B073u && !MEM32(MEM32(self + 0x84) + 0x88) && !MEM8(MEM32(self + 0x80) + 0x3DC)) return 0;
    return method(self, 0x20, 3, (uint32_t[]){function, variables, frame}) != 0;
}

/* UObject::ProcessInternal: the body of a function */
static void body(uint32_t self, uint32_t frame, void *out)
{
    const uint32_t function = FUNCTION(frame), single = MEM32(function + 0x70) & 0x20;
    if (elsewhere(self, function, VARIABLES(frame), 0)) return;
    const uint32_t event = MEM32(function + 0x20) - 0x12C, state = MEM32(self + 0xC);
    if (event <= 0x3F && state && !(MEM32(state + 0x20 + 4 * (event >> 5)) >> (event & 31) & 1)) return;      /* its state does not want to hear of it */
    if (single & MEM32(self + 0x1C)) return;
    MEM32(self + 0x1C) |= single;
    if ((int32_t)++DEEP > 1000) complain(4, (uint32_t[]){frame, 0x2F9, 0x980A63D8u, 1000});
    uint32_t unused[256];
    memset(unused, 0, 12);
    while (MEM8(CODE(frame)) != 4) step(OBJECT(frame), frame, unused);
    ++CODE(frame);
    step(OBJECT(frame), frame, out);
    debug_info(frame, out);
    MEM32(self + 0x1C) &= ~single;
    --DEEP;
}

static recomp_func_t resolved(uint32_t address)
{
    static struct { uint32_t address; recomp_func_t f; } known[512];
    const uint32_t at = (address * 0x9E3779B1u) >> 23;
    if (known[at].address != address) { known[at].f = void_resolve(address); known[at].address = address; }
    return known[at].f;
}

/* UObject::CallFunction */
static __attribute__((noinline)) void call_script(uint32_t self, uint32_t frame, void *out, uint32_t function)
{
    const uint32_t size = MEM32(function + 0x40);
    uint32_t variables[(size + 11) / 4], mine[5] = {FRAME_METHODS, function, self, MEM32(function + 0x48), ADDRESS(variables)};
    struct { uint32_t variable, place; } back[144];
    int count = 0;
    memset(variables, 0, size);
    for (uint32_t v = MEM32(function + 0x3C); MEM8(CODE(frame)) != 0x16; v = MEM32(v + 0x2C)) {
        PLACE = HOLDER = 0;
        step(OBJECT(frame), frame, (uint8_t *)variables + MEM32(v + 0x48));
        if ((MEM32(v + 0x3C) & 0x100) && PLACE) {
            back[count].variable = v; back[count++].place = PLACE;
            if (HOLDER && VARIABLE && (MEM32(VARIABLE + 0x3C) & 0x20)) changed(HOLDER, VARIABLE);
        }
    }
    end(frame);
    body(self, ADDRESS(mine), out);
    while (count--) copy(back[count].variable, GPTR(back[count].place), ADDRESS(variables) + MEM32(back[count].variable + 0x48), 0xA8);
    for (uint32_t v = MEM32(function + 0x6C); v; v = MEM32(v + 0x54)) method(v, 0xAC, 1, (uint32_t[]){ADDRESS(variables) + MEM32(v + 0x48)});
}
static int usable(void);
/* 0: left to the original, and nothing was done */
int fast_call(uint32_t self, uint32_t frame, uint32_t out, uint32_t function);
int fast_call(uint32_t self, uint32_t frame, uint32_t out, uint32_t function)
{
    if (!usable()) return 0;
    if (MEM16(function + 0x74)) return 0;
    if (MEM32(function + 0x70) & 0x400) {
        if (METHOD(self, 0x20) != 0x98001B95u && (METHOD(self, 0x20) != 0x9822B073u || MEM32(MEM32(self + 0x84) + 0x88) || MEM8(MEM32(self + 0x80) + 0x3DC))) return 0;
        call_operation(resolved(MEM32(function + 0x80)), self, frame, GPTR(out));
        return 1;
    }
    call_script(self, frame, GPTR(out), function);
    return 1;
}
void __wrap_sub_98056310(void);             /* fast_scripts.c, which calls fast_call */
static inline void call_function(uint32_t self, uint32_t frame, void *out, uint32_t function)
{
    if (METHOD(self, 0x50) != CALL_FUNCTION) { method(self, 0x50, 3, (uint32_t[]){frame, ADDRESS(out), function}); return; }
    g_esp -= 16;
    MEM32(g_esp) = RECOMP_RETADDR;
    MEM32(g_esp + 4) = frame; MEM32(g_esp + 8) = ADDRESS(out); MEM32(g_esp + 12) = function;
    g_ecx = self;
    __wrap_sub_98056310();
}
static inline uint32_t find(uint32_t name, uint32_t first)
{
    for (; first; first = MEM32(first + 0x30)) if (MEM32(first + 0x20) == name) return first;
    return 0;
}
static void virtual_function(uint32_t self, uint32_t frame, void *out)
{
    const uint32_t name = MEM32(CODE(frame)), list = 0x88 + 4 * (name & 0xFF), state = MEM32(self + 0xC), in = state ? MEM32(state + 0x1C) : 0;
    uint32_t function = in ? find(name, MEM32(in + list)) : 0;
    if (!function) function = find(name, MEM32(CLASS(self) + list));
    if (!function || CLASS(function) != FUNCTION_CLASS || !MEM32(0x980F7EE4u)) { original(self, frame, out); return; }
    CODE(frame) += 4;
    call_function(self, frame, out, function);
}
static void final_function(uint32_t self, uint32_t frame, void *out)
{
    const uint32_t function = MEM32(CODE(frame));
    CODE(frame) += 4;
    call_function(self, frame, out, function);
}

/* ------------------------------------------------------------ constants and casts */
#define SIMPLE(name, ...) static void name(uint32_t self, uint32_t frame, void *out) { (void)self; (void)frame; __VA_ARGS__ }
SIMPLE(self_, OUT(guest_u32) = self;)
SIMPLE(word_constant, OUT(guest_u32) = MEM32(CODE(frame)); CODE(frame) += 4;)
SIMPLE(byte_constant, OUT(uint8_t) = MEM8(CODE(frame)); ++CODE(frame);)
SIMPLE(int_from_byte_constant, OUT(guest_u32) = MEM8(CODE(frame)); ++CODE(frame);)
SIMPLE(zero, OUT(guest_u32) = 0;)
SIMPLE(one, OUT(guest_u32) = 1;)
SIMPLE(three_constant, const uint32_t at = CODE(frame); const uint32_t a = MEM32(at), b = MEM32(at + 4), c = MEM32(at + 8); guest_u32 *const to = out; to[0] = a; to[1] = b; to[2] = c; CODE(frame) = at + 12;)
static void dynamic_cast(uint32_t self, uint32_t frame, void *out)
{
    (void)self;
    const uint32_t class = MEM32(CODE(frame));
    CODE(frame) += 4;
    TAKE(uint32_t, object);
    uint32_t c = object ? CLASS(object) : 0;
    while (c && c != class) c = MEM32(c + 0x28);
    OUT(guest_u32) = object && (c || !class) ? object : 0;
}
static void cast(uint32_t self, uint32_t frame, void *out)
{
    operation *const f = casts[MEM8(CODE(frame))];
    if (!f) { original(self, frame, out); return; }
    ++CODE(frame);
    f(OBJECT(frame), frame, out);
}
SIMPLE(byte_to_int, TAKE(uint8_t, a); OUT(guest_u32) = a;)
SIMPLE(int_to_byte, TAKE(uint32_t, a); OUT(uint8_t) = (uint8_t)a;)
SIMPLE(int_to_float, TAKE(int32_t, a); OUT(guest_f32) = (float)a;)
SIMPLE(bool_to_int, TAKE(uint32_t, a); OUT(guest_u32) = a & 1;)
SIMPLE(float_to_int, TAKE(float, a); OUT(guest_u32) = (uint32_t)sse_cvt_i32((double)a, 1);)
SIMPLE(object_to_bool, TAKE(uint32_t, a); OUT(guest_u32) = a != 0;)

/* ---------------------------------------------------------------------- operators */
#define ONE(name, type, result, value) SIMPLE(name, TAKE(type, a); end(frame); OUT(result) = value;)
#define TWO(name, type, result, value) SIMPLE(name, TAKE(type, a); TAKE(type, b); end(frame); OUT(result) = value;)
ONE(not, uint32_t, guest_u32, !a)
ONE(minus_int, uint32_t, guest_u32, 0u - a)
ONE(minus_float, uint32_t, guest_u32, a ^ 0x80000000u)
TWO(bool_same, uint32_t, guest_u32, !a == !b)
TWO(bool_other, uint32_t, guest_u32, !a != !b)
TWO(int_add, uint32_t, guest_u32, a + b)
TWO(int_subtract, uint32_t, guest_u32, a - b)
TWO(int_multiply, uint32_t, guest_u32, a * b)
TWO(int_less, int32_t, guest_u32, a < b)
TWO(int_greater, int32_t, guest_u32, a > b)
TWO(int_at_most, int32_t, guest_u32, a <= b)
TWO(int_at_least, int32_t, guest_u32, a >= b)
TWO(int_same, int32_t, guest_u32, a == b)
TWO(int_other, int32_t, guest_u32, a != b)
TWO(float_multiply, float, guest_f32, b * a)
TWO(float_add, float, guest_f32, b + a)
TWO(float_subtract, float, guest_f32, a - b)
TWO(float_less, float, guest_u32, a < b)
TWO(float_greater, float, guest_u32, a > b)
TWO(float_at_most, float, guest_u32, a <= b)
TWO(float_at_least, float, guest_u32, a >= b)
TWO(float_same, float, guest_u32, a == b)
TWO(float_other, float, guest_u32, a != b)
SIMPLE(float_divide, TAKE(float, a); TAKE(float, b); end(frame);
    if (b == 0) { complain(3, (uint32_t[]){frame, 0x2FF, 0x980A54C0u}); OUT(guest_u32) = 0; } else OUT(guest_f32) = a / b;)
static uint32_t if_valid(uint32_t frame, uint32_t object, uint32_t text)
{
    if (!object || !invalid(object)) return object;
    complain(4, (uint32_t[]){frame, 0x2FF, text, name_text(object)});
    return 0;
}
SIMPLE(object_same, TAKE(uint32_t, a); TAKE(uint32_t, b); end(frame); a = if_valid(frame, a, 0x980A5790u); b = if_valid(frame, b, 0x980A5790u); OUT(guest_u32) = a == b;)
SIMPLE(object_other, TAKE(uint32_t, a); TAKE(uint32_t, b); end(frame); a = if_valid(frame, a, 0x980A5800u); b = if_valid(frame, b, 0x980A5800u); OUT(guest_u32) = a != b;)
/* The second part is an operation Skip and how far to skip, then what may not be needed. */
SIMPLE(and, TAKE(uint32_t, a); const uint32_t over = MEM16(CODE(frame) + 1); CODE(frame) += 3;
    if (!a) { OUT(guest_u32) = 0; CODE(frame) += over; return; }
    TAKE(uint32_t, b); OUT(guest_u32) = b != 0; ++CODE(frame);)
SIMPLE(or, TAKE(uint32_t, a); const uint32_t over = MEM16(CODE(frame) + 1); CODE(frame) += 3;
    if (a) { OUT(guest_u32) = 1; CODE(frame) += over; return; }
    TAKE(uint32_t, b); OUT(guest_u32) = b != 0; ++CODE(frame);)
/* A parameter that is changed: where it lies */
static inline uint32_t taken_place(uint32_t frame, uint32_t *spare)
{
    PLACE = 0; *spare = 0;
    step(OBJECT(frame), frame, spare);
    if (HOLDER) changed(HOLDER, VARIABLE);
    return PLACE ? PLACE : ADDRESS(spare);         /* the caller's: it lives long enough */
}
SIMPLE(int_then_more, uint32_t spare; const uint32_t at = taken_place(frame, &spare); end(frame); OUT(guest_u32) = MEM32(at); ++MEM32(at);)
SIMPLE(int_more, uint32_t spare; const uint32_t at = taken_place(frame, &spare); end(frame); ++MEM32(at); OUT(guest_u32) = MEM32(at);)
SIMPLE(int_add_to, uint32_t spare; const uint32_t at = taken_place(frame, &spare); TAKE(uint32_t, b); end(frame); MEM32(at) += b; OUT(guest_u32) = MEM32(at);)
SIMPLE(float_add_to, uint32_t spare; const uint32_t at = taken_place(frame, &spare); TAKE(float, b); end(frame); const float sum = MEMF(at) + b; MEMF(at) = sum; OUT(guest_f32) = sum;)
#define THREE_OF(name) float name[3] = {0}; step(OBJECT(frame), frame, name)
SIMPLE(vector_add, THREE_OF(a); THREE_OF(b); end(frame); guest_f32 *const to = out; for (int i = 0; i < 3; ++i) to[i] = a[i] + b[i];)
SIMPLE(vector_subtract, THREE_OF(a); THREE_OF(b); end(frame); guest_f32 *const to = out; for (int i = 0; i < 3; ++i) to[i] = a[i] - b[i];)
SIMPLE(vector_times, THREE_OF(a); TAKE(float, b); end(frame); guest_f32 *const to = out; for (int i = 0; i < 3; ++i) to[i] = a[i] * b;)
SIMPLE(times_vector, TAKE(float, a); THREE_OF(b); end(frame); guest_f32 *const to = out; for (int i = 0; i < 3; ++i) to[i] = b[i] * a;)
SIMPLE(vector_size, THREE_OF(a); end(frame); const float sum = (a[0] * a[0] + a[1] * a[1]) + a[2] * a[2]; OUT(guest_f32) = (float)sqrt((double)sum);)

/* ----------------------------------------------------------------- the way in and out */
/* the engine's address of an operation, the translated function, the one here */
#define DONE_HERE(X) \
    X(0x98003107u, sub_980487D0, local_variable) \
    X(0x98002E9Bu, sub_980488D0, instance_variable) \
    X(0x9800387Du, sub_980489D0, default_variable) \
    X(0x9800222Au, sub_98049070, bool_variable) \
    X(0x98003549u, sub_9804A230, struct_member) \
    X(0x980022E8u, sub_98048A40, array_element) \
    X(0x98001EFBu, sub_98048B50, list_element) \
    X(0x98001BCCu, sub_98049110, nothing) \
    X(0x98003369u, sub_980490F0, end_parameters) \
    X(0x98001DD4u, sub_98049400, jump) \
    X(0x98002225u, sub_98049490, jump_if_not) \
    X(0x98002CBBu, sub_98049640, let) \
    X(0x980034D1u, sub_980497E0, let_bool) \
    X(0x980023B0u, sub_98049B30, context) \
    X(0x980028D8u, sub_98049CB0, virtual_function) \
    X(0x9800289Cu, sub_98049CF0, final_function) \
    X(0x98003675u, sub_98049B20, self_) \
    X(0x980040DEu, sub_9804A360, word_constant) \
    X(0x98001B68u, sub_9804A380, word_constant) \
    X(0x98002AB3u, sub_9804A4E0, word_constant) \
    X(0x98003F30u, sub_9804A500, word_constant) \
    X(0x98003BEDu, sub_9804A520, byte_constant) \
    X(0x9800342Cu, sub_9804A5E0, int_from_byte_constant) \
    X(0x98002540u, sub_9804A540, zero) \
    X(0x98002E96u, sub_9804A560, one) \
    X(0x9800171Cu, sub_9804A580, one) \
    X(0x98002D15u, sub_9804A5A0, zero) \
    X(0x980039EFu, sub_9804A5C0, zero) \
    X(0x98002F40u, sub_9804AFE0, three_constant) \
    X(0x98002CA7u, sub_9804AF90, three_constant) \
    X(0x98003E95u, sub_9804A600, dynamic_cast) \
    X(0x9800418Du, sub_9804A740, cast) \
    X(0x98003800u, sub_9804E690, not) \
    X(0x980031A2u, sub_9804F100, minus_int) \
    X(0x98003729u, sub_980504A0, minus_float) \
    X(0x9800302Bu, sub_9804E700, bool_same) \
    X(0x9800132Fu, sub_9804E7B0, bool_other) \
    X(0x98002DC4u, sub_9804F2D0, int_add) \
    X(0x980030BCu, sub_9804F370, int_subtract) \
    X(0x98002CE8u, sub_9804F170, int_multiply) \
    X(0x9800142Eu, sub_9804F5F0, int_less) \
    X(0x9800132Au, sub_9804F690, int_greater) \
    X(0x98002B58u, sub_9804F730, int_at_most) \
    X(0x98002919u, sub_9804F7D0, int_at_least) \
    X(0x98002775u, sub_9804F870, int_same) \
    X(0x980018F2u, sub_9804F910, int_other) \
    X(0x98001A3Cu, sub_980505E0, float_multiply) \
    X(0x98003FE9u, sub_98050820, float_add) \
    X(0x98001FC8u, sub_980508C0, float_subtract) \
    X(0x980027C0u, sub_98050680, float_divide) \
    X(0x9800162Cu, sub_98050960, float_less) \
    X(0x980032C9u, sub_98050A10, float_greater) \
    X(0x980043CCu, sub_98050AC0, float_at_most) \
    X(0x98002BB2u, sub_98050B70, float_at_least) \
    X(0x980019DDu, sub_98050C20, float_same) \
    X(0x98002F7Cu, sub_98050CE0, float_other) \
    X(0x980041BFu, sub_98053BC0, object_same) \
    X(0x980041E2u, sub_98053D00, object_other) \
    X(0x98001339u, sub_98053E40, int_same) \
    X(0x98003DFFu, sub_98053EE0, int_other) \
    X(0x980032D8u, sub_9804E860, and) \
    X(0x98004110u, sub_9804E9E0, or) \
    X(0x98002AA9u, sub_98050090, int_then_more) \
    X(0x980011D1u, sub_9804FF30, int_more) \
    X(0x980039B3u, sub_9804FD70, int_add_to) \
    X(0x98001E97u, sub_98051070, float_add_to) \
    X(0x98002414u, sub_9804D890, vector_add) \
    X(0x98001636u, sub_9804D7D0, vector_subtract) \
    X(0x98003094u, sub_9804DBF0, vector_times) \
    X(0x98002289u, sub_9804DB20, times_vector) \
    X(0x980029EBu, sub_9804CB30, vector_size)
#define CASTS_HERE(X) \
    X(0x980018C0u, sub_9804A770, byte_to_int) \
    X(0x98001370u, sub_9804A980, int_to_byte) \
    X(0x98002AFEu, sub_9804AA20, int_to_float) \
    X(0x980016F9u, sub_9804ABE0, bool_to_int) \
    X(0x9800292Du, sub_9804AD90, float_to_int) \
    X(0x9800427Du, sub_9804E030, object_to_bool)

#define DECLARE(address, translated, mine) void translated(void);
DONE_HERE(DECLARE)
CASTS_HERE(DECLARE)

/* The engine asks for one of the operations: object in ECX; frame, where the result goes */
#ifndef P2_SCENE_CHECK_BUILD
#define ENTRY(address, translated, mine) static void enter_##translated(void) \
{ \
    if (!usable()) { translated(); return; } \
    mine(g_ecx, ARG(0), GPTR(ARG(1))); \
    g_esp += 12; \
}
DONE_HERE(ENTRY)
#endif

static uint32_t loads = ~0u;
static void look_at_table(void)
{
    loads = host_level_loads;
    for (uint32_t i = 0; i < 256; ++i) {
        const uint32_t address = MEM32(OPERATIONS + 4 * i), to = MEM32(CASTS + 4 * i);
        fast[i] = original;
        table[i] = address ? void_resolve(address) : NULL;
        casts[i] = NULL;
#define KNOWN(is, translated, mine) if (address == is) { fast[i] = mine; table[i] = translated; }
        DONE_HERE(KNOWN)
#define KNOWN_CAST(is, translated, mine) if (to == is) casts[i] = mine;
        CASTS_HERE(KNOWN_CAST)
    }
}
static int usable(void)
{
    static int own = -1;
    if (own < 0) own = guest_command_line && strstr(guest_command_line, "-ownscripts") != NULL;
    if (own || scripts_as_before || !ON_MAIN_PROCESSOR) return 0;
    if (loads != host_level_loads) look_at_table();
    return 1;
}

void __real_sub_98057020(void);
void __wrap_sub_98057020(void);
void __wrap_sub_98057020(void)
{
    if (!usable()) { __real_sub_98057020(); return; }
    body(g_ecx, ARG(0), GPTR(ARG(1)));
    g_esp += 12;
}

void fast_interpreter_install(void);
void fast_interpreter_install(void)
{
#ifndef P2_SCENE_CHECK_BUILD
#define PUT(address, translated, mine) host_replace(address, enter_##translated);
    DONE_HERE(PUT)
#endif
}

#ifdef P2_SCENE_CHECK_BUILD
/* Where a tree of operations ends that only reads, or 0. */
static uint32_t only_reads(uint32_t code)
{
    operation *const f = fast[MEM8(code)];
    int parts = 0;
    ++code;
    if (f == local_variable || f == instance_variable || f == default_variable || f == word_constant) return code + 4;
    if (f == byte_constant || f == int_from_byte_constant) return code + 1;
    if (f == three_constant) return code + 12;
    if (f == zero || f == one || f == self_ || f == nothing) return code;
    if (f == bool_variable) return only_reads(code);
    if (f == struct_member || f == dynamic_cast) return only_reads(code + 4);
    if (f == cast) return casts[MEM8(code)] ? only_reads(code + 1) : 0;
    if (f == array_element || f == list_element) return (code = only_reads(code)) ? only_reads(code) : 0;
    if (f == context) return (code = only_reads(code)) ? only_reads(code + 3) : 0;
    if (f == and || f == or) { if (!(code = only_reads(code)) || !(code = only_reads(code + 3))) return 0; return code + 1; }
    if (f == not || f == minus_int || f == minus_float || f == vector_size) parts = 1;
    if (f == bool_same || f == bool_other || f == int_add || f == int_subtract || f == int_multiply || f == int_less || f == int_greater || f == int_at_most || f == int_at_least || f == int_same ||
        f == int_other || f == float_multiply || f == float_add || f == float_subtract || f == float_divide || f == float_less || f == float_greater || f == float_at_most || f == float_at_least ||
        f == float_same || f == float_other || f == object_same || f == object_other || f == vector_add || f == vector_subtract || f == vector_times || f == times_vector) parts = 2;
    if (!parts) return 0;
    while (parts--) if (!(code = only_reads(code))) return 0;
    return MEM8(code) == 0x16 ? code + 1 : 0;
}
static int check(uint32_t self, uint32_t frame, void *out)
{
    static int busy;
    static uint32_t trees, wrong, kinds[256];
    if (busy) return 0;
    const uint32_t code = CODE(frame), number = MEM8(code), stop = only_reads(code), was[3] = {VARIABLE, PLACE, HOLDER};
    if (!stop) return 0;
    uint32_t mine[4], after[4];
    if (out && (stop - code) > 4096) return 0;
    /* a longer value, as a text, is left alone: copying it takes memory */
    uint32_t last = 0;
    operation *const f = fast[number];
    const int variable = f == local_variable || f == instance_variable || f == default_variable || f == struct_member || f == array_element || f == list_element;
    if (out && f == context) return 0;      /* what it ends in is not known here; its parts are compared one by one */
    if (out && variable) {
        busy = 1;
        step(self, frame, NULL);
        busy = 0;
        last = VARIABLE;
        CODE(frame) = code; VARIABLE = was[0]; PLACE = was[1]; HOLDER = was[2];
        if (last) { const uint32_t v = f == list_element ? MEM32(last + 0x6C) : last; if (!kind_of(v) || MEM32(v + 0x34) != 1) return 0; }
        else return 0;
    }
    uint32_t room[2][8];
    for (int i = 0; i < 8; ++i) room[0][i] = room[1][i] = 0x5A5A5A5Au;
    busy = 1;
    step(self, frame, out ? room[0] : NULL);
    mine[0] = CODE(frame); mine[1] = VARIABLE; mine[2] = PLACE; mine[3] = HOLDER;
    CODE(frame) = code + 1; VARIABLE = was[0]; PLACE = was[1]; HOLDER = was[2];
    call_operation(table[number], self, frame, out ? room[1] : NULL);
    after[0] = CODE(frame); after[1] = VARIABLE; after[2] = PLACE; after[3] = HOLDER;
    busy = 0;
    ++trees; ++kinds[number];
    if (memcmp(room[0], room[1], sizeof room[0]) || memcmp(mine, after, sizeof mine)) {
        if (++wrong < 30) host_log("CHECK interpreter: operation %02X at %08X: %08X %08X %08X, not %08X %08X %08X; code %08X %08X, variable %08X %08X, place %08X %08X, holder %08X %08X\n", (unsigned)number, (unsigned)code,
                                   (unsigned)room[0][0], (unsigned)room[0][1], (unsigned)room[0][2], (unsigned)room[1][0], (unsigned)room[1][1], (unsigned)room[1][2], (unsigned)mine[0], (unsigned)after[0],
                                   (unsigned)mine[1], (unsigned)after[1], (unsigned)mine[2], (unsigned)after[2], (unsigned)mine[3], (unsigned)after[3]);
    }
    if (trees % 200000 == 0) {
        int different = 0;
        for (int i = 0; i < 256; ++i) different += kinds[i] != 0;
        host_log("CHECK interpreter: %u trees with %d kinds of operations at the top, %u wrong\n", (unsigned)trees, different, (unsigned)wrong);
    }
    CODE(frame) = code; VARIABLE = was[0]; PLACE = was[1]; HOLDER = was[2];
    busy = 1;
    step(self, frame, out);                 /* now for good */
    busy = 0;
    return 1;
}
#endif
