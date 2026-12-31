/* Prepares the player's copy of the game when the app starts for the first time.
 *
 * The app holds the game's code in translated form, but the programs themselves (13 files in System) are still needed for their data. Each is
 * compared with the version that was translated, moved to the address that the translation expects, and one routine in it is changed, as
 * tools/trial_lift.py does on the PC (`prepare`; tools/first_start_check.py compares the two). A file with a stamp is written last, so that an
 * interrupted start begins anew.
 *
 * The settings come from the game's Default.ini and DefUser.ini. Settings that are there already are left alone. */
#include "shim.h"
#include "first_start.h"
#include <stdio.h>
#include <sys/stat.h>

#define STAMP "2"                           /* another one makes all modules anew */

typedef struct { const char *file; uint32_t base; uint8_t sha256[32]; } module;
static const module modules_wanted[] = {
#include "modules.h"
};
enum { MODULES = sizeof modules_wanted / sizeof *modules_wanted };

static char text[700];

/* ----------------------------------------------------------------- SHA-256 */
static uint32_t turned(uint32_t x, int n) { return x >> n | x << (32 - n); }
static void sha_block(uint32_t h[8], const uint8_t *p)
{
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74,
        0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d,
        0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e,
        0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
        0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t w[64], s[8];
    for (int i = 0; i < 16; ++i) w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; ++i)
        w[i] = w[i - 16] + w[i - 7] + (turned(w[i - 15], 7) ^ turned(w[i - 15], 18) ^ w[i - 15] >> 3) + (turned(w[i - 2], 17) ^ turned(w[i - 2], 19) ^ w[i - 2] >> 10);
    memcpy(s, h, sizeof s);
    for (int i = 0; i < 64; ++i) {
        const uint32_t a = s[7] + (turned(s[4], 6) ^ turned(s[4], 11) ^ turned(s[4], 25)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + k[i] + w[i];
        const uint32_t b = (turned(s[0], 2) ^ turned(s[0], 13) ^ turned(s[0], 22)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
        memmove(s + 1, s, 28);
        s[4] += a;
        s[0] = a + b;
    }
    for (int i = 0; i < 8; ++i) h[i] += s[i];
}
static void sha256(uint8_t out[32], const uint8_t *data, uint32_t size)
{
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19}, done = 0;
    uint8_t last[128] = {0};
    for (; size - done >= 64; done += 64) sha_block(h, data + done);
    const uint32_t left = size - done, end = left < 56 ? 64 : 128;
    memcpy(last, data + done, left);
    last[left] = 0x80;
    for (int i = 0; i < 5; ++i) last[end - 1 - i] = (uint8_t)((uint64_t)size * 8 >> 8 * i);
    for (uint32_t i = 0; i < end; i += 64) sha_block(h, last + i);
    for (int i = 0; i < 32; ++i) out[i] = (uint8_t)(h[i / 4] >> (24 - 8 * (i % 4)));
}

/* ----------------------------------------------------------------- modules */
static uint32_t word(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void put(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

/* Where an address relative to the base is in the file. The file is the known one, so nothing in it is doubted. */
static uint8_t *at_address(uint8_t *raw, uint32_t address)
{
    const uint8_t *nt = raw + word(raw + 0x3C), *section = nt + 24 + (nt[20] | nt[21] << 8);
    for (int i = nt[6] | nt[7] << 8; i > 0; --i, section += 40)
        if (address - word(section + 12) < word(section + 16)) return raw + word(section + 20) + (address - word(section + 12));
    return raw + address;
}
static void move_to(uint8_t *raw, uint32_t base)
{
    uint8_t *nt = raw + word(raw + 0x3C);
    const uint32_t by = base - word(nt + 52), size = word(nt + 24 + 96 + 5 * 8 + 4);
    if (!by) return;
    put(nt + 52, base);
    if (!size) return;
    const uint8_t *list = at_address(raw, word(nt + 24 + 96 + 5 * 8));
    for (uint32_t at = 0; at + 8 <= size && word(list + at + 4) >= 8; at += word(list + at + 4))
        for (uint32_t i = at + 8; i < at + word(list + at + 4); i += 2) {
            const uint32_t entry = list[i] | (uint32_t)list[i + 1] << 8;
            if (entry >> 12 != 3) continue;
            uint8_t *place = at_address(raw, word(list + at) + (entry & 0xFFF));
            put(place, word(place) + by);
        }
}
/* The engine's memcpy jumps into the middle of a row of instructions when the processor has SSE, which the translation does not follow. The jump
 * to its other way is made to happen always. */
static void plain_copy(uint8_t *raw, uint32_t size)
{
    for (uint32_t i = 0x1D0; i + 17 <= size; ++i) {
        uint32_t n = 0;
        while (n < 15 && raw[i + n] == 0xA5) ++n;
        if (n < 15 || raw[i + 15] != 0x8B || raw[i + 16] != 0xCB) continue;
        for (uint32_t at = i - 6; at >= i - 0x1D0; --at)
            if (raw[at] == 0x0F && raw[at + 1] == 0x84 && (raw[at + 2] == 0xD0 || raw[at + 2] == 0xD1) && raw[at + 3] == 1 && !raw[at + 4] && !raw[at + 5]) {
                raw[at] = 0x90;
                raw[at + 1] = 0xE9;
                break;
            }
        i += 16;
    }
}

/* First under another name, so that no half file is taken for a whole one. */
static int write_file(const char *path, const void *data, uint32_t size)
{
    char other[600];
    snprintf(other, sizeof other, "%s.new", path);
    FILE *f = fopen(other, "wb");
    int good = f && fwrite(data, 1, size, f) == size;
    if (f && fclose(f)) good = 0;
    if (good) { remove(path); good = !rename(other, path); }
    if (!good) remove(other);
    return good;
}
static const char *not_written(const char *path)
{
    snprintf(text, sizeof text, "This file cannot be written:\n%s\n\nPlease check that the memory card has at least 100 MB free.", path);
    return text;
}

static const char *prepare_modules(const char *game, const char *modules)
{
    char path[600], stamp[600];
    uint32_t size = 0;
    snprintf(stamp, sizeof stamp, "%s/prepared.txt", modules);
    uint8_t *old = host_read_file(stamp, &size);
    int there = old && size == sizeof STAMP - 1 && !memcmp(old, STAMP, size);
    free(old);
    struct stat info;
    for (int i = 0; there && i < MODULES; ++i) {
        snprintf(path, sizeof path, "%s/%s", modules, modules_wanted[i].file);
        there = !stat(path, &info);
    }
    if (there) return NULL;
    host_log("preparing the game's programs\n");
    mkdir(modules, 0777);
    remove(stamp);
    for (int i = 0; i < MODULES; ++i) {
        const module *m = &modules_wanted[i];
        uint8_t sum[32];
        snprintf(path, sizeof path, "%s/System/%s", game, m->file);
        uint8_t *raw = host_read_file(path, &size);
        if (!raw) {
            snprintf(text, sizeof text, "A file of the game is missing:\n%s\n\nPlease copy the whole folder of the game again.", path);
            return text;
        }
        sha256(sum, raw, size);
        if (memcmp(sum, m->sha256, sizeof sum)) {
            free(raw);
            snprintf(text, sizeof text, "This file is not from the version of the game that the port is made for:\n%s\n\n"
                     "The port needs POSTAL 2 from Steam, updated to its newest version. If yours is, let Steam check its files, and copy "
                     "the folder again.", path);
            return text;
        }
        move_to(raw, m->base);
        plain_copy(raw, size);
        snprintf(path, sizeof path, "%s/%s", modules, m->file);
        const int good = write_file(path, raw, size);
        free(raw);
        if (!good) return not_written(path);
    }
    return write_file(stamp, STAMP, sizeof STAMP - 1) ? NULL : not_written(stamp);
}

/* ----------------------------------------------------------------- settings */
typedef struct { char *text; uint32_t size, room; } settings;

static void replace(settings *s, uint32_t at, uint32_t length, const char *with)
{
    const uint32_t n = (uint32_t)strlen(with);
    if (s->size - length + n > s->room) {
        s->room = s->size + n + 4096;
        s->text = realloc(s->text, s->room);
        if (!s->text) void_lift_trap(0, "no memory for the settings");
    }
    memmove(s->text + at + n, s->text + at + length, s->size - at - length);
    memcpy(s->text + at, with, n);
    s->size += n - length;
}
static int same(const char *a, const char *b, uint32_t n)
{
    for (uint32_t i = 0; i < n; ++i) if ((a[i] | 32) != (b[i] | 32)) return 0;
    return 1;
}
/* Every line NAME=... of the section, or of all sections when it is NULL. One that is not there is added to the section. */
static void set(settings *s, const char *section, const char *name, const char *value)
{
    const uint32_t n = (uint32_t)strlen(name), wide = section ? (uint32_t)strlen(section) : 0;
    uint32_t section_at = 0, found = 0;
    int inside = !section;
    char line[300];
    for (uint32_t at = 0; at < s->size;) {
        uint32_t end = at;
        while (end < s->size && s->text[end] != '\r' && s->text[end] != '\n') ++end;
        if (section && s->text[at] == '[') {
            inside = end - at == wide + 2 && same(s->text + at + 1, section, wide) && s->text[end - 1] == ']';
            if (inside) section_at = end;
        } else if (inside && end - at > n && s->text[at + n] == '=' && same(s->text + at, name, n)) {
            replace(s, at + n + 1, end - at - n - 1, value);
            end = at + n + 1 + (uint32_t)strlen(value);
            ++found;
        }
        at = end;
        while (at < s->size && (s->text[at] == '\r' || s->text[at] == '\n')) ++at;
    }
    if (found || !section) { if (!found) host_log("settings: no %s\n", name); return; }
    if (section_at) snprintf(line, sizeof line, "\r\n%s=%s", name, value);
    else snprintf(line, sizeof line, "\r\n\r\n[%s]\r\n%s=%s\r\n", section, name, value);
    replace(s, section_at ? section_at : s->size, 0, line);
}

typedef struct { const char *section, *name, *value; } setting;
/* Less to draw and to keep in memory than on a PC (docs/SPEED.md); tools/boot.py has the same for the tests. 80 units are a metre. UsePrecache
 * would load every sound of a level at its start. */
static const setting game_settings[] = {
    {NULL, "WindowedViewportX", "960"}, {NULL, "WindowedViewportY", "544"}, {NULL, "FullscreenViewportX", "960"}, {NULL, "FullscreenViewportY", "544"},
    {NULL, "MenuViewportX", "960"}, {NULL, "MenuViewportY", "544"}, {NULL, "StartupFullscreen", "False"}, {NULL, "CacheSizeMegs", "4"},
    {"Engine.Engine", "RenderDevice", "D3DDrv.D3DRenderDevice"},
    {"WinDrv.WindowsClient", "UseJoystick", "True"}, {"WinDrv.WindowsClient", "UseXboxJoystick", "True"},
    {"WinDrv.WindowsClient", "TextureDetailWorld", "Medium"}, {"WinDrv.WindowsClient", "TextureDetailSkin", "Medium"},
    {"WinDrv.WindowsClient", "TextureDetailLightmap", "Medium"}, {"WinDrv.WindowsClient", "TextureDetailTerrain", "Medium"},
    {"WinDrv.WindowsClient", "TextureDetailWeapon", "Medium"},
    {"ALAudio.ALAudioSubsystem", "UsePrecache", "False"}, {"Engine.Projectors", "bUseProjectors", "False"},
    {"Postal2Game.P2GameInfo", "GeneralFogEnd", "1600"}, {"Postal2Game.P2GameInfo", "GeneralFogStart", "240"},
    {"Postal2Game.P2GameInfo", "SliderPawnGoal", "0"}, {"Postal2Game.P2GameInfo", "FireDetail", "5"}, {"Postal2Game.P2GameInfo", "SmokeDetail", "5"},
};
/* Left and right choose an item, as docs/CONTROLS.md says. 3: the pictures of a PlayStation 3's buttons, which has START and SELECT as well. */
static const setting player_settings[] = {
    {"Engine.Input", "Joy3", "InventoryPrevious | MenuLeftButton"}, {"Engine.Input", "Joy4", "InventoryNext | MenuRightButton"},
    {"FPSGame.FPSButtonInfo", "JoystickType", "3"},
};

static const char *make_settings(const char *game, const char *data, const char *from, const char *name, const setting *list, uint32_t count)
{
    char path[600];
    struct stat info;
    settings s = {0};
    snprintf(path, sizeof path, "%s/System/%s", data, name);
    if (!stat(path, &info) && info.st_size) return NULL;
    snprintf(path, sizeof path, "%s/System/%s", game, from);
    s.text = (char *)host_read_file(path, &s.size);
    if (!s.text) {
        snprintf(text, sizeof text, "A file of the game is missing:\n%s\n\nPlease copy the whole folder of the game again.", path);
        return text;
    }
    s.room = s.size;
    for (uint32_t i = 0; i < count; ++i) set(&s, list[i].section, list[i].name, list[i].value);
    snprintf(path, sizeof path, "%s/System/%s", data, name);
    const int good = write_file(path, s.text, s.size);
    free(s.text);
    host_log("settings: %s from %s\n", name, from);
    return good ? NULL : not_written(path);
}

/* ----------------------------------------------------------------- */
const char *first_start(const char *game, const char *modules, const char *data)
{
    /* One file from each folder that the game cannot do without. */
    static const char *const needed[] = {"System/Shell.u", "Textures/p2Misc.utx", "Maps/Startup.fuk", "StaticMeshes/Zo_Meshes.usx", "Animations/Characters.ukx",
                                         "Sounds/MiscSounds.uax"};
    char path[600];
    struct stat info;
    if (stat(game, &info)) {
        snprintf(text, sizeof text, "The game's files are not there yet.\n\nThis port needs your own copy of POSTAL 2 from Steam. Copy what is in its folder "
                 "\"POSTAL2Complete\" on your PC to this folder on the Vita:\n%s\n\nThe README of the port explains it step by step.", game);
        return text;
    }
    for (uint32_t i = 0; i < sizeof needed / sizeof *needed; ++i) {
        snprintf(path, sizeof path, "%s/%s", game, needed[i]);
        if (!stat(path, &info) && info.st_size) continue;
        snprintf(text, sizeof text, "A file of the game is missing:\n%s\n\nPlease copy the whole folder of the game: \"System\", \"Maps\", \"Textures\" and the "
                 "others must lie directly in\n%s", path, game);
        return text;
    }
    const char *wrong = prepare_modules(game, modules);
    if (wrong) return wrong;
    mkdir(data, 0777);
    snprintf(path, sizeof path, "%s/System", data);
    mkdir(path, 0777);
    wrong = make_settings(game, data, "Default.ini", "Postal2.ini", game_settings, sizeof game_settings / sizeof *game_settings);
    return wrong ? wrong : make_settings(game, data, "DefUser.ini", "User.ini", player_settings, sizeof player_settings / sizeof *player_settings);
}
