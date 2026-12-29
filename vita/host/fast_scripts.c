/* Three small script functions that a level calls ten thousands of times while it is loaded, done here instead of by the engine's
 * interpreter of scripts. The engine calls every script function through UObject::CallFunction (98056310 in Core), and the
 * linker leads that here (--wrap).
 *
 * - P2Dialog.AddTo adds a sound to a list of a person's lines. The list is an "out" parameter, so the interpreter copies it with all
 *   its texts into the function and back out for each sound. Here the sound is put at the end of the list itself.
 * - ParseSkin of Chameleon and ChamelHead reads sex, race and build from the name of a skin, for every skin that a person could have.
 * - ChameleonPlus.dlog does nothing, but its text is put together before each call. The parameters are passed over from the second
 *   time on. Their code is kept and compared, as another script may lie there after another level was loaded.
 *
 * The parameters are worked out by the engine's own functions. A function is known by its name, its class's name, the length of its
 * code and the size of its parameters; another version of the scripts goes the original way. With P2_SCENE_CHECK_BUILD the
 * original does the work too, and the two are compared.
 *
 * What the engine keeps:
 *   frame     +8 the object, +C the next byte of code, +10 the variables
 *   function  +4C length of the code, +7A size of the parameters
 *   a line    SLine, 14 bytes: +4 its list of sounds; a sound (DynSound), 1C bytes: name, +C sound, +10 three times of bleeps */
#include "shim.h"
#include "objects.h"
#include "hud_again.h"
#include <string.h>

void __real_sub_98056310(void);
void __wrap_sub_98056310(void);
int fast_call(uint32_t self, uint32_t frame, uint32_t out, uint32_t function);     /* fast_interpreter.c */

#define OPERATIONS 0x98138C98u              /* GNatives: what does each operation of a script */
#define VALUE_AT 0x980F34BCu                /* GPropAddr: where the variable lies that was read last */
#define VALUE_OBJECT 0x980F34C0u            /* GPropObject */
#define GMALLOC 0x980F000Cu
#define LOAD_OBJECT 0x98003193u             /* UObject::StaticLoadObject */
#define SOUND_CLASS 0x986EFF30u
#define CODE(frame) MEM32((frame) + 0xC)
enum { END_PARAMETERS = 0x16, DEBUG_INFO = 0x42, SOUND_SIZE = 0x1C };
enum { ADD_LENGTH = 233, SKIN_LENGTH = 590, LOG_LENGTH = 18 };

typedef struct { uint32_t data; int32_t count, room; } list;            /* also a text, whose count includes the 0 at its end */

static uint32_t memory(uint32_t address, uint32_t size)
{
    const uint32_t arguments[3] = {address, size, ADDRESS(u"scripts")};
    g_ecx = MEM32(GMALLOC);
    return guest_call(MEM32(MEM32(g_ecx) + 4), 3, arguments, 1);
}
static void release(list *t)
{
    if (t->data) memory(t->data, 0);
    *t = (list){0};
}

/* The next parameter: its value to `value`, or only where it lies if that is NULL. */
static uint32_t parameter(uint32_t frame, void *value)
{
    const uint32_t code = CODE(frame), arguments[2] = {frame, ADDRESS(value)};
    MEM32(VALUE_AT) = MEM32(VALUE_OBJECT) = 0;
    CODE(frame) = code + 1;
    g_ecx = MEM32(frame + 8);
    guest_call(MEM32(OPERATIONS + 4u * MEM8(code)), 2, arguments, 1);
    return MEM32(VALUE_AT);
}
static void parameters_end(uint32_t frame)
{
    if (MEM8(++CODE(frame)) != DEBUG_INFO) return;
    const uint32_t arguments[2] = {frame, 0};
    ++CODE(frame);
    g_ecx = MEM32(frame + 8);
    guest_call(MEM32(OPERATIONS + 4u * DEBUG_INFO), 2, arguments, 1);
}

static uint32_t foul_at, foul_bit, load_at, load_bit;
static int find_switches(void)
{
    static int known;                       /* 1 yes, 2 not there */
    if (known) return known == 1;
    foul_at = object_variable("P2Dialog", "FilterFoulLanguage"); foul_bit = object_switch("P2Dialog", "FilterFoulLanguage");
    load_at = object_variable("P2Dialog", "Preload"); load_bit = object_switch("P2Dialog", "Preload");
    known = foul_at && foul_bit && load_at && load_bit ? 1 : 2;
    return known == 1;
}

static uint32_t add_sound(uint32_t dialog, uint32_t frame)              /* returns the line's list */
{
    list name = {0};
    int32_t usage = 0;
    float bleep[3] = {0};
    const uint32_t line = parameter(frame, NULL);
    parameter(frame, &name);
    if (MEM8(CODE(frame)) != END_PARAMETERS) parameter(frame, &usage);
    for (int i = 0; i < 3 && MEM8(CODE(frame)) != END_PARAMETERS; ++i) parameter(frame, &bleep[i]);
    parameters_end(frame);
    if (!line || (MEM32(dialog + foul_at) & foul_bit && bleep[0] + bleep[1] + bleep[2] > 0.0f)) { release(&name); return line ? line + 4 : 0; }
    list *sounds = (list *)GPTR(line + 4);
    if (sounds->count >= sounds->room) {
        sounds->data = memory(sounds->data, (uint32_t)(sounds->count + 1) * SOUND_SIZE);
        sounds->room = sounds->count + 1;
    }
    const uint32_t sound = sounds->data + (uint32_t)sounds->count++ * SOUND_SIZE;
    memcpy(GPTR(sound), &name, sizeof name);                            /* the text now belongs to the list */
    MEM32(sound + 0xC) = 0;
    memcpy(GPTR(sound + 0x10), bleep, sizeof bleep);
    if (MEM32(dialog + load_at) & load_bit) {
        static const uint16_t none[1];
        const uint32_t arguments[6] = {SOUND_CLASS, 0, name.count ? name.data : ADDRESS(none), 0, 0x2002, 0};    /* quiet when it is missing */
        const uint32_t loaded = guest_call(LOAD_OBJECT, 6, arguments, 0);
        MEM32(sound + 0xC) = loaded;
    }
    return line + 4;
}

uint32_t script_parameter(uint32_t frame, void *value) { return parameter(frame, value); }
void script_parameters_end(uint32_t frame) { parameters_end(frame); }

typedef struct { uint32_t number, sex, race, build, mesh; } skin_places;
static uint32_t letter(const uint16_t *t, int32_t length, int32_t at)   /* a small one as a large one, 0 after the end */
{
    const uint32_t c = at < length ? t[at] : 0;
    return c >= 'a' && c <= 'z' ? c - 32 : c;
}
/* What the name says, written as far as the original gets. The name of a head has one letter more, for its build. */
static uint32_t read_skin(const list *whole, const skin_places *to, int head)
{
    static const char races[] = "WBMAHF";
    const uint16_t *t = (const uint16_t *)GPTR(whole->data);
    int32_t length = whole->count ? whole->count - 1 : 0;
    for (int32_t i = length; i-- > 0;) if (t[i] == '.') { t += i + 1; length -= i + 1; break; }
    const int32_t first = 2 + head;
    if (letter(t, length, first) != '_' || letter(t, length, first + 1) != '_' || letter(t, length, first + 5) != '_' || letter(t, length, first + 6) != '_') return 0;
    int32_t number = 0;
    for (int i = 0; i < 3; ++i) {
        const int32_t digit = (int32_t)letter(t, length, first + 2 + i) - 48;
        if (digit < 0 || digit > 10) return 0;
        number += digit * (i ? i == 1 ? 10 : 1 : 100);
        if (to->number) MEM32(to->number) = (uint32_t)number;
    }
    const uint32_t sex = letter(t, length, 0), race = letter(t, length, 1);
    if (sex != 'M' && sex != 'F') return 0;
    if (to->sex) MEM8(to->sex) = sex == 'M' ? 1 : 2;
    const char *r = race && race < 128 ? strchr(races, (int)race) : NULL;
    if (!r) return 0;
    if (to->race) MEM8(to->race) = (uint8_t)(r - races + 1);
    uint32_t build = 1;
    if (head) {
        build = letter(t, length, 2);
        if (build != 'A' && build != 'F') return 0;
        build = build == 'A' ? 1 : 2;
    }
    const uint16_t *mesh = t + first + 7;
    int32_t letters = length - first - 7;
    if (letters > 100) letters = 100;
    if (!head) {
        if (letter(mesh, letters, 0) == 'F' && letter(mesh, letters, 1) == 'A' && letter(mesh, letters, 2) == 'T') build = 2;
        else if (letter(mesh, letters, 0) == 'T' && letter(mesh, letters, 1) == 'A' && letter(mesh, letters, 2) == 'L' && letter(mesh, letters, 3) == 'L') build = 3;
    }
    if (to->build) MEM8(to->build) = (uint8_t)build;
    if (to->mesh) {
        list *text = (list *)GPTR(to->mesh);
        release(text);
        if (letters > 0) {
            text->data = memory(0, 2u * (uint32_t)(letters + 1));
            text->count = text->room = letters + 1;
            memcpy(GPTR(text->data), mesh, 2u * (uint32_t)letters);
            MEM16(text->data + 2u * (uint32_t)letters) = 0;
        }
    }
    return 1;
}
static skin_places skin_parameters(uint32_t frame, list *name)
{
    skin_places to;
    parameter(frame, name);
    to.number = parameter(frame, NULL); to.sex = parameter(frame, NULL); to.race = parameter(frame, NULL);
    to.build = parameter(frame, NULL); to.mesh = parameter(frame, NULL);
    parameters_end(frame);
    return to;
}

/* The places that call dlog, with the code of their parameters. */
#define PLACES 64
#define CODE_MOST 248u
static struct { uint32_t at, length; uint8_t code[CODE_MOST]; } place[PLACES];
static int place_of(uint32_t code)
{
    for (int i = 0; i < PLACES; ++i) if (place[i].at == code) return i;
    return -1;
}
static void learn(uint32_t code, uint32_t length)
{
    static uint32_t next;
    if (!length || length > CODE_MOST) return;
    int i = place_of(code);
    if (i < 0) i = (int)(next++ % PLACES);
    place[i].at = code; place[i].length = length;
    memcpy(place[i].code, GPTR(code), length);
}

static int named(uint32_t object, const char *name)
{
    char text[64];
    object_name(text, object);
    return !strcmp(text, name);
}

#ifdef P2_SCENE_CHECK_BUILD
static uint32_t mixed(uint32_t h, const void *data, uint32_t size) { for (const uint8_t *p = data; size--;) h = (h ^ *p++) * 16777619u; return h; }
static uint32_t mixed_text(uint32_t h, uint32_t at) { const list *t = (const list *)GPTR(at); return t->count ? mixed(h, GPTR(t->data), 2u * (uint32_t)t->count) : h * 31u; }
static uint32_t mixed_sounds(const list *l)
{
    uint32_t h = 2166136261u ^ (uint32_t)l->count;
    for (int32_t i = 0; i < l->count; ++i) h = mixed(mixed_text(h, l->data + (uint32_t)i * SOUND_SIZE), GPTR(l->data + (uint32_t)i * SOUND_SIZE + 0xC), 16);
    return h;
}
static void said(const char *what, unsigned *times, unsigned *wrong, int same)
{
    ++*times; *wrong += !same;
    if (!same ? *wrong < 20 : !(*times % 500)) host_log("CHECK script: %s %u times, %u wrong\n", what, *times, *wrong);
}
/* The original puts the sound at the end; it is taken away, and put there again. */
static void check_add(uint32_t dialog, uint32_t frame)
{
    static unsigned times, wrong, left_out, bleeps;
    const uint32_t code = CODE(frame);
    const uint32_t line = parameter(frame, NULL);
    CODE(frame) = code;
    list *l = (list *)GPTR(line + 4);
    const int32_t had = l->count;
    g_ecx = dialog;
    __real_sub_98056310();
    const uint32_t end = CODE(frame), theirs = mixed_sounds(l);
    const int32_t count = l->count;
    if (count > had) {
        const uint32_t last = l->data + (uint32_t)had * SOUND_SIZE;
        bleeps += MEM32(last + 0x10) != 0;
        release((list *)GPTR(last));
        l->count = had;
    } else ++left_out;
    CODE(frame) = code;
    add_sound(dialog, frame);
    said("sound added", &times, &wrong, CODE(frame) == end && l->count == count && mixed_sounds(l) == theirs);
    if (!(times % 2000)) host_log("CHECK script: %u sounds with bleeps, %u left out\n", bleeps, left_out);
}
static uint32_t mixed_skin(const skin_places *p, uint32_t result)
{
    uint32_t h = mixed(2166136261u ^ result, GPTR(p->number), 4);
    h = mixed(mixed(mixed(h, GPTR(p->sex), 1), GPTR(p->race), 1), GPTR(p->build), 1);
    return mixed_text(h, p->mesh);
}
static void check_skin(uint32_t object, uint32_t frame, uint32_t result, int head)
{
    static unsigned times, wrong, yes, heads;
    list name = {0}, mesh = {0};
    const uint32_t code = CODE(frame);
    const skin_places p = skin_parameters(frame, &name);
    const uint32_t end = CODE(frame), number = MEM32(p.number), sex = MEM8(p.sex), race = MEM8(p.race), build = MEM8(p.build);
    list *text = (list *)GPTR(p.mesh);
    if (text->count) { mesh = *text; mesh.data = memory(0, 2u * (uint32_t)text->count); memcpy(GPTR(mesh.data), GPTR(text->data), 2u * (uint32_t)text->count); mesh.room = mesh.count; }
    const uint32_t mine_is = read_skin(&name, &p, head), mine = mixed_skin(&p, mine_is);
    release(&name); release(text);
    MEM32(p.number) = number; MEM8(p.sex) = (uint8_t)sex; MEM8(p.race) = (uint8_t)race; MEM8(p.build) = (uint8_t)build; *text = mesh;
    CODE(frame) = code;
    g_ecx = object;
    __real_sub_98056310();
    yes += mine_is; heads += (unsigned)head;
    said("skin read", &times, &wrong, CODE(frame) == end && MEM32(result) == mine_is && mixed_skin(&p, MEM32(result)) == mine);
    if (!(times % 1000)) host_log("CHECK script: %u names understood, %u of heads\n", yes, heads);
}
#endif

/* object in ecx; frame, result, function */
void __wrap_sub_98056310(void)
{
    const uint32_t object = g_ecx, frame = ARG(0), result = ARG(1), function = ARG(2), length = MEM32(function + 0x4C), size = MEM16(function + 0x7A);
    const int hud = hud_call(object, frame, function);
    if (hud == 2) return;                   /* the original did it, and took the arguments off */
    if (hud) { g_esp += 16; return; }
    if (length == ADD_LENGTH && size == 0x30 && MEM8(CODE(frame)) <= 1 && named(function, "AddTo") && named(OWNER(function), "P2Dialog") && find_switches()) {
#ifdef P2_SCENE_CHECK_BUILD
        check_add(object, frame);
        return;
#else
        add_sound(object, frame);
#endif
    } else if (length == SKIN_LENGTH && size == 0x24 && result && named(function, "ParseSkin")) {
        const int head = named(OWNER(function), "ChamelHead");
        if (!head && !named(OWNER(function), "Chameleon")) { __real_sub_98056310(); return; }
#ifdef P2_SCENE_CHECK_BUILD
        check_skin(object, frame, result, head);
        return;
#else
        list name = {0};
        const skin_places to = skin_parameters(frame, &name);
        MEM32(result) = read_skin(&name, &to, head);
        release(&name);
#endif
    } else if (length == LOG_LENGTH && size == 0x10 && named(function, "dlog") && named(OWNER(function), "ChameleonPlus")) {
        const uint32_t code = CODE(frame);
        const int i = place_of(code), known = i >= 0 && !memcmp(place[i].code, GPTR(code), place[i].length);
#ifdef P2_SCENE_CHECK_BUILD
        static unsigned times, wrong;
        __real_sub_98056310();
        if (known) said("text left out", &times, &wrong, CODE(frame) == code + place[i].length); else learn(code, CODE(frame) - code);
        return;
#else
        if (!known) { __real_sub_98056310(); learn(code, CODE(frame) - code); return; }
        CODE(frame) = code + place[i].length;
#endif
    } else if (!fast_call(object, frame, result, function)) { __real_sub_98056310(); return; }
    g_esp += 16;
}
