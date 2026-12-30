/* The game's texts that speak of a PC, in words that fit the Vita. The game's own files stay as they are: each start puts a changed copy of
 * System/shell.int, the texts of the menus, and of System/postal2game.int into the data folder, which hides the game's files. A text there goes
 * before the one in the package (Shell.u, Postal2Game.u), so
 * English, which may lack the file or a line of it, gets its new lines the same way, and a text can have any length.
 *
 * - "Quit to Desktop" in the pause menu names the LiveArea, where the Vita goes. None of the game's languages translates that entry
 *   (DesktopQuitText), so without a translation here it takes the main menu's word for "Exit", as on Android.
 * - "Cheats now accessible with in-game menu (press Esc)!", in the statistics after the game's end, names START. The other languages keep their
 *   own text with START in place of "Esc".
 *
 * "Your computer" and the desktop's colors are in Shell.u too, but no menu leads to those texts: the performance wizard and the color depth. */
#include "shim.h"
#include "texts.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define MENUS "/System/shell.int"
#define GAME "/System/postal2game.int"
#define MOST (1u << 20)                     /* a larger file is not the one meant */

static const struct { const char *file, *section, *key; const wchar16 *english, *russian; } texts[] = {
    {MENUS, "[MenuGame]", "DesktopQuitText=", u"Quit to LiveArea", u"Выйти в LiveArea"},
    {GAME, "[StatsScreen]", "CheatsNow=", u"Cheats now accessible with in-game menu (press START)!", u"Читы теперь доступны из игрового меню (нажмите START)!"}};

/* A text file as UTF-16. `kind` is how it was stored, so that the copy is stored the same way. */
typedef struct { wchar16 *text; size_t length, room; enum { BYTES, LITTLE, BIG } kind; } document;

static uint8_t *read_all(const char *path, size_t *size)
{
    struct stat about;
    uint8_t *data = NULL;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (!fstat(fileno(f), &about) && about.st_size >= 0 && about.st_size < (off_t)MOST && (data = malloc((size_t)about.st_size + 1))) {
        *size = (size_t)about.st_size;
        if (fread(data, 1, *size, f) != *size) { free(data); data = NULL; }
    }
    fclose(f);
    return data;
}

static int load(document *d, const char *path)
{
    size_t size = 0;
    uint8_t *data = read_all(path, &size);
    memset(d, 0, sizeof *d);
    if (!data) return 0;
    const size_t mark = size >= 2 && ((data[0] == 0xFF && data[1] == 0xFE) || (data[0] == 0xFE && data[1] == 0xFF)) ? 2 : 0;
    d->kind = !mark ? BYTES : data[0] == 0xFF ? LITTLE : BIG;
    d->length = mark ? (size - mark) / 2 : size;
    d->room = d->length + 2048;             /* enough for all of the texts above */
    if ((d->text = malloc(2 * d->room)))
        for (size_t i = 0; i < d->length; ++i) {
            const uint8_t *at = data + mark + 2 * i;
            d->text[i] = d->kind == BYTES ? data[i] : d->kind == LITTLE ? (wchar16)(at[0] | at[1] << 8) : (wchar16)(at[0] << 8 | at[1]);
        }
    free(data);
    return d->text != NULL;
}

static uint8_t *stored(const document *d, size_t *size)
{
    const size_t mark = d->kind == BYTES ? 0 : 2;
    uint8_t *data = malloc(2 * d->length + 2);
    if (!data) return NULL;
    if (mark) { data[0] = d->kind == LITTLE ? 0xFF : 0xFE; data[1] = d->kind == LITTLE ? 0xFE : 0xFF; }
    for (size_t i = 0; i < d->length; ++i) {
        const wchar16 c = d->text[i];
        if (d->kind == BYTES) { data[i] = (uint8_t)c; continue; }
        data[mark + 2 * i] = (uint8_t)(d->kind == LITTLE ? c : c >> 8);
        data[mark + 2 * i + 1] = (uint8_t)(d->kind == LITTLE ? c >> 8 : c);
    }
    *size = d->kind == BYTES ? d->length : mark + 2 * d->length;
    return data;
}

static size_t line_end(const document *d, size_t at) { while (at < d->length && d->text[at] != '\r' && d->text[at] != '\n') ++at; return at; }
static size_t next_line(const document *d, size_t at)
{
    at = line_end(d, at);
    if (at < d->length && d->text[at] == '\r') ++at;
    if (at < d->length && d->text[at] == '\n') ++at;
    return at;
}
/* Whether the line at `at` begins with `word`; the game does not mind the case of names. */
static int begins(const document *d, size_t at, const char *word)
{
    for (; *word; ++word, ++at) {
        if (at >= d->length || d->text[at] > 127) return 0;
        const char c[2] = {(char)d->text[at], 0}, w[2] = {*word, 0};
        if (strcasecmp(c, w)) return 0;
    }
    return 1;
}

/* The place of a key's value, or 0. `section_at` is the first line after the section's name, 0 without the section. */
static size_t find(const document *d, const char *section, const char *key, size_t *section_at)
{
    size_t at = 0;
    *section_at = 0;
    while (at < d->length && !begins(d, at, section)) at = next_line(d, at);
    if (at >= d->length) return 0;
    *section_at = at = next_line(d, at);
    for (; at < d->length && d->text[at] != '['; at = next_line(d, at))
        if (begins(d, at, key)) return at + strlen(key);
    return 0;
}

static size_t length_of(const wchar16 *text) { size_t n = 0; while (text[n]) ++n; return n; }

/* Puts `length` characters in place of `old` ones at `at`. */
static void splice(document *d, size_t at, size_t old, const wchar16 *text, size_t length)
{
    if (d->length - old + length > d->room) { host_log("texts: no room\n"); return; }
    memmove(d->text + at + length, d->text + at + old, 2 * (d->length - at - old));
    memcpy(d->text + at, text, 2 * length);
    d->length += length - old;
}

static void splice_name(document *d, size_t *at, const char *name)
{
    for (; *name; ++name) { const wchar16 c = (uint8_t)*name; splice(d, (*at)++, 0, &c, 1); }
}

static void set(document *d, const char *section, const char *key, const wchar16 *text, size_t length)
{
    size_t section_at, at = find(d, section, key, &section_at);
    if (at) {
        size_t end = line_end(d, at);
        while (end > at && (d->text[end - 1] == ' ' || d->text[end - 1] == '\t')) --end;
        splice(d, at, end - at, text, length);
        return;
    }
    if (!section_at) {
        section_at = d->length;
        if (section_at && d->text[section_at - 1] != '\n') splice_name(d, &section_at, "\r\n");
        splice_name(d, &section_at, section);
        splice_name(d, &section_at, "\r\n");
    }
    splice_name(d, &section_at, key);
    splice(d, section_at, 0, text, length);
    section_at += length;
    splice_name(d, &section_at, "\r\n");
}

/* The language of the game's files: the country in Version.ini, as the game itself takes it. */
static void country_of(const char *game, char out[3])
{
    char path[300];
    document d;
    size_t section_at;
    snprintf(path, sizeof path, "%s/System/Version.ini", game);
    out[0] = out[1] = out[2] = 0;
    if (!load(&d, path)) return;
    const size_t at = find(&d, "[Shell.ShellRootWindow]", "InstalledCountry=", &section_at);
    for (size_t i = 0; at && i < 2 && at + i < d.length && d.text[at + i] > ' ' && d.text[at + i] < 127; ++i) out[i] = (char)d.text[at + i];
    free(d.text);
}

/* The other languages: the main menu's word for "Exit", and START in place of "Esc". */
static void change_other(document *d, const char *file)
{
    size_t section_at;
    if (!strcmp(file, GAME)) {
        const size_t at = find(d, texts[1].section, texts[1].key, &section_at), end = at ? line_end(d, at) : 0;
        for (size_t i = at; i + 3 <= end; ++i)
            if (begins(d, i, "Esc")) { splice(d, i, 3, u"START", 5); return; }
        return;
    }
    const size_t exit = find(d, "[MenuMain]", "ExitGameText=", &section_at);
    if (!exit || find(d, texts[0].section, texts[0].key, &section_at)) return;
    const size_t length = line_end(d, exit) - exit;
    wchar16 word[64];
    if (!length || length > sizeof word / sizeof *word) return;
    memcpy(word, d->text + exit, 2 * length);       /* the text moves while it is changed */
    set(d, texts[0].section, texts[0].key, word, length);
}

static void change(document *d, const char *file, const char *country)
{
    static const char *const others[] = {"ZH", "ES", "TR", "PT", "PL", "DE", "FR", "IT", "CZ", "HU", "JP", "KR"};
    const int russian = !strcasecmp(country, "RU") && d->kind != BYTES;     /* bytes have no Cyrillic letters */
    int other = !russian && !strcasecmp(country, "RU");
    for (size_t i = 0; i < sizeof others / sizeof *others; ++i) other |= !strcasecmp(country, others[i]);
    if (other) { change_other(d, file); return; }
    for (size_t i = 0; i < sizeof texts / sizeof *texts; ++i) {
        const wchar16 *text = russian ? texts[i].russian : texts[i].english;
        if (!strcmp(texts[i].file, file)) set(d, texts[i].section, texts[i].key, text, length_of(text));
    }
}

static void change_file(const char *game, const char *data, const char *file, const char *country)
{
    char path[300];
    document d;
    snprintf(path, sizeof path, "%s%s", game, file);
    if (!load(&d, path)) {
        if (!access(path, F_OK)) { host_log("texts: %s cannot be read\n", path); return; }
        d.room = 2048;
        if (!(d.text = malloc(2 * d.room))) return;
    }
    change(&d, file, country);
    size_t size = 0, old_size = 0;
    uint8_t *changed = d.length ? stored(&d, &size) : NULL;
    free(d.text);
    if (!changed) return;
    snprintf(path, sizeof path, "%s%s", data, file);
    uint8_t *old = read_all(path, &old_size);
    if (!old || old_size != size || memcmp(old, changed, size)) {       /* the usual start writes nothing */
        FILE *f = fopen(path, "wb");
        int fine = f && fwrite(changed, 1, size, f) == size;
        if (f && fclose(f)) fine = 0;
        if (!fine && f) unlink(path);       /* half a file would hide the whole one */
        host_log("texts: %s%s\n", path, fine ? " written" : " cannot be written");
    }
    free(old);
    free(changed);
}

void texts_start(const char *game, const char *data)
{
    char folder[300], country[3];
    snprintf(folder, sizeof folder, "%s/System", data);
    mkdir(folder, 0777);
    country_of(game, country);
    change_file(game, data, MENUS, country);
    change_file(game, data, GAME, country);
}
