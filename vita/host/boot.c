/* Loads the game's modules, runs their DllMains in the order Windows would, and enters the game. */
#include "shim.h"
#include <stdio.h>
#include <strings.h>

#define GUEST_STACK 0x98E00000u              /* above the game's modules */
#define GUEST_STACK_SIZE 0x00400000u
#define MODULES 13

/* In the order their addresses were chosen; Postal2.exe is the program. */
static const char *const module_files[MODULES] = {
    "Core.dll", "Engine.dll", "Fire.dll", "IpDrv.dll", "Postal2.exe", "Window.dll", "WinDrv.dll", "ALAudio.dll",
    "BaseFX.dll", "D3DDrv.dll", "FPSGame.dll", "OpenGLDrv.dll", "Shell.dll"};
static pe_image images[MODULES];
static uint8_t started[MODULES];
#define PROGRAM 4

const char *guest_command_line = "Postal2.exe";

uint32_t guest_call(uint32_t function, int count, const uint32_t *arguments, int stdcall_pops)
{
    uint32_t esp = g_esp, ebp = g_ebp, ebx = g_ebx, esi = g_esi, edi = g_edi;
    g_esp -= 4u * (uint32_t)count;
    for (int i = 0; i < count; ++i) MEM32(g_esp + 4u * (uint32_t)i) = arguments[i];
    uint32_t expected = stdcall_pops ? esp : g_esp;
    g_esp -= 4;
    MEM32(g_esp) = RECOMP_RETADDR;
    void_resolve(function)();
    if (g_esp != expected)
        host_log("call to %08X left the stack %d bytes off\n", (unsigned)function, (int)(g_esp - expected));
    g_esp = esp; g_ebp = ebp; g_ebx = ebx; g_esi = esi; g_edi = edi;
    return g_eax;
}

static int find(const char *name)
{
    const char *file = name;
    for (const char *p = name; *p; ++p) if (*p == '\\' || *p == '/') file = p + 1;
    size_t n = strlen(file);
    for (int i = 0; i < MODULES; ++i)
        if (!strcasecmp(module_files[i], file) ||
            (!strchr(file, '.') && !strncasecmp(module_files[i], file, n) && !strcasecmp(module_files[i] + n, ".dll"))) return i;
    return -1;
}

uint32_t guest_module(const char *name)
{
    int i = name ? find(name) : PROGRAM;
    return i >= 0 && started[i] ? images[i].base : 0;
}

const pe_image *guest_module_at(uint32_t base)
{
    for (int i = 0; i < MODULES; ++i) if (images[i].base == base) return &images[i];
    return NULL;
}

const char *guest_module_file(uint32_t base)
{
    const pe_image *image = base ? guest_module_at(base) : NULL;
    return image ? image->file : module_files[PROGRAM];
}

/* Starts what the module imports first, then the module. */
static void start(int index)
{
    if (started[index]) return;
    started[index] = 1;
    const pe_image *image = &images[index];
    uint32_t nt = image->base + MEM32(image->base + 0x3C), entry = MEM32(nt + 24 + 104);
    for (entry = entry ? entry + image->base : 0; entry && MEM32(entry + 12); entry += 20) {
        int other = find((const char *)GPTR(image->base + MEM32(entry + 12)));
        if (other >= 0) start(other);
    }
    if (index == PROGRAM || !image->entry) return;
    host_log("starting %s\n", image->file);
    const uint32_t arguments[3] = {image->base, 1, 0};
    if (!guest_call(image->entry, 3, arguments, 1)) host_log("%s: DllMain failed\n", image->file);
}

int guest_load(const char *name, uint32_t *base)
{
    int i = find(name);
    if (i < 0) return 0;
    start(i);
    *base = images[i].base;
    return 1;
}

/* `system` is the host's folder with the rebased modules. Returns only if the game does. */
int boot(const char *system)
{
    for (int i = 0; i < MODULES; ++i) {
        char path[600];
        uint32_t size;
        snprintf(path, sizeof path, "%s/%s", system, module_files[i]);
        uint8_t *raw = host_read_file(path, &size);
        int r = raw ? pe_map(&images[i], module_files[i], raw, size) : -9;
        free(raw);
        if (r) { host_log("%s: cannot load (%d)\n", path, r); return 1; }
    }
    int missing = pe_bind(images, MODULES);
    host_log("%d imports have no implementation yet\n", missing);
    if (missing < 0) return 1;

    if (host_map_fixed(GUEST_STACK, GUEST_STACK_SIZE)) { host_log("no memory for the stack\n"); return 1; }
    /* The thread information block and the thread's local storage lie above the stack. */
    uint32_t top = GUEST_STACK + GUEST_STACK_SIZE - 0x1000, tib = top;
    MEM32(tib) = 0xFFFFFFFFu;
    MEM32(tib + 4) = top;
    MEM32(tib + 8) = GUEST_STACK;
    MEM32(tib + 0x18) = tib;
    MEM32(tib + 0x20) = 1000;
    MEM32(tib + 0x24) = 1001;
    MEM32(tib + 0x2C) = tib + 0x800;
    MEM32(tib + 0x30) = tib + 0x400;
    g_fs_base = tib;
    g_esp = top - 64;
    crt_init();
    host_level_change_install();

    start(PROGRAM);
    host_log("entering the game\n");
    uint32_t code = guest_call(images[PROGRAM].entry, 0, NULL, 0);
    host_log("the game returned %u\n", (unsigned)code);
    return (int)code;
}
