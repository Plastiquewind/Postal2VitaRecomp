/* KERNEL32 without files, and the small DLLs around it: registry, COM, shell, Steam, timers. */
#include "shim.h"
#include "sound.h"
#include <stdio.h>
#include <strings.h>
#include <time.h>

uint32_t guest_last_error;
WINAPI_(GetLastError, 0) { return guest_last_error; }
WINAPI_(SetLastError, 1) { guest_last_error = ARG(0); return 0; }

static uint32_t give_text(const char *text, uint32_t to, uint32_t capacity, int wide)
{
    size_t n = strlen(text);
    if (n >= capacity) { guest_last_error = 122; return (uint32_t)n + 1; }
    if (wide) w_widen((wchar16 *)GPTR(to), text, capacity); else memcpy(GPTR(to), text, n + 1);
    return (uint32_t)n;
}

/* ------------------------------------------------------------------ memory */
WINAPI_(VirtualAlloc, 4)
{
    if (ARG(0)) return guest_block_size(ARG(0)) ? ARG(0) : 0;      /* commits pages of a block that has them all */
    host_allocator_install();
    if (host_memory_watch) host_memory_watch();
    uint32_t p = guest_reserve(ARG(1));
    if (!p) guest_last_error = 8;
    return p;
}
WINAPI_(VirtualFree, 3)
{
    if (ARG(2) & 0x8000u) return !guest_release(ARG(0));
    return 1;                                                      /* decommitting keeps the pages */
}
WINAPI_(GlobalAlloc, 2) { return ADDRESS(calloc(1, ARG(1) ? ARG(1) : 1)); }
WINAPI_(GlobalLock, 1) { return ARG(0); }
WINAPI_CONST(GlobalUnlock, 1, 1)
WINAPI_CONST(GetProcessHeap, 0, 0x00010000)
WINAPI_(HeapAlloc, 3) { return ADDRESS(calloc(1, ARG(2) ? ARG(2) : 1)); }
WINAPI_(HeapReAlloc, 4) { return ADDRESS(realloc(ARGP(void, 2), ARG(3) ? ARG(3) : 1)); }
WINAPI_(HeapFree, 3) { free(ARGP(void, 2)); return 1; }

#define MACHINE_MEMORY 0x20000000u
WINAPI_(GlobalMemoryStatus, 1)
{
    uint32_t p = ARG(0);
    MEM32(p) = 32;
    MEM32(p + 4) = guest_memory_used / (MACHINE_MEMORY / 100);
    MEM32(p + 8) = MEM32(p + 16) = MACHINE_MEMORY;
    MEM32(p + 12) = MEM32(p + 20) = MACHINE_MEMORY - guest_memory_used;
    MEM32(p + 24) = 0x7FFE0000u;
    MEM32(p + 28) = 0x7FFE0000u - guest_memory_used;
    return 0;
}
WINAPI_(GetProcessWorkingSetSize, 3) { MEM32(ARG(1)) = 0x01F40000; MEM32(ARG(2)) = 0x09B48000; return 1; }

/* ----------------------------------------------------------------- machine */
WINAPI_(GetSystemInfo, 1)
{
    uint32_t p = ARG(0);
    memset(GPTR(p), 0, 36);
    MEM32(p + 4) = 4096;
    MEM32(p + 8) = 0x00010000;
    MEM32(p + 12) = 0xFFFEFFFFu;
    MEM32(p + 16) = 1;               /* one processor: the game's threads take turns */
    MEM32(p + 20) = 1;
    MEM32(p + 24) = 586;
    MEM32(p + 28) = 0x10000;
    MEM16(p + 32) = 6;
    return 0;
}
static uint32_t version(uint32_t p, int wide)
{
    uint32_t size = MEM32(p);
    memset(GPTR(p + 4), 0, size - 4);
    MEM32(p + 4) = 6; MEM32(p + 8) = 2; MEM32(p + 12) = 9200; MEM32(p + 16) = 2;      /* what the game sees on Windows 11 */
    (void)wide;
    return 1;
}
WINAPI_(GetVersionExA, 1) { return version(ARG(0), 0); }
WINAPI_(GetVersionExW, 1) { return version(ARG(0), 1); }
WINAPI_(IsProcessorFeaturePresent, 1) { return ARG(0) == 6 || ARG(0) == 10 || ARG(0) == 3 || ARG(0) == 8; }
WINAPI_CONST(IsDebuggerPresent, 0, 0)
WINAPI_(DebugBreak, 0) { void_lift_trap(0, "DebugBreak"); }
WINAPI_(EncodePointer, 1) { return ARG(0); }
WINAPI_(DecodePointer, 1) { return ARG(0); }
static uint32_t computer(int wide)
{
    uint32_t capacity = MEM32(ARG(1));
    MEM32(ARG(1)) = give_text("VITA", ARG(0), capacity, wide);
    return 1;
}
WINAPI_(GetComputerNameA, 2) { return computer(0); }
WINAPI_(GetComputerNameW, 2) { return computer(1); }
static uint32_t user(int wide)
{
    uint32_t capacity = MEM32(ARG(1));
    MEM32(ARG(1)) = give_text("player", ARG(0), capacity, wide) + 1;
    return 1;
}
WINAPI_(GetUserNameA, 2) { return user(0); }
WINAPI_(GetUserNameW, 2) { return user(1); }
WINAPI_(GetSystemDirectoryA, 2) { return give_text("C:\\Windows\\System32", ARG(0), ARG(1), 0); }
WINAPI_(GetSystemDirectoryW, 2) { return give_text("C:\\Windows\\System32", ARG(0), ARG(1), 1); }
WINAPI_(GetWindowsDirectoryA, 2) { return give_text("C:\\Windows", ARG(0), ARG(1), 0); }
WINAPI_(GetWindowsDirectoryW, 2) { return give_text("C:\\Windows", ARG(0), ARG(1), 1); }
WINAPI_CONST(SetConsoleCtrlHandler, 2, 1)
WINAPI_CONST(GetSystemDefaultLangID, 0, 0x409)

/* -------------------------------------------------------------------- time */
static uint64_t filetime_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return ((uint64_t)t.tv_sec + 11644473600ull) * 10000000ull + (uint64_t)t.tv_nsec / 100u;
}
WINAPI_(GetSystemTimeAsFileTime, 1) { MEM64(ARG(0)) = filetime_now(); return 0; }
static void put_systemtime(uint32_t p, time_t when, int local, uint32_t ms)
{
    struct tm t = *(local ? localtime(&when) : gmtime(&when));
    const int v[8] = {t.tm_year + 1900, t.tm_mon + 1, t.tm_wday, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec, (int)ms};
    for (int i = 0; i < 8; ++i) MEM16(p + 2 * (uint32_t)i) = (uint16_t)v[i];
}
WINAPI_(GetLocalTime, 1)
{
    uint64_t now = filetime_now();
    put_systemtime(ARG(0), (time_t)(now / 10000000u - 11644473600ull), 1, (uint32_t)(now / 10000u % 1000u));
    return 0;
}
WINAPI_(FileTimeToLocalFileTime, 2)
{
    time_t when = (time_t)(MEM64(ARG(0)) / 10000000u - 11644473600ull);
    struct tm local = *localtime(&when), utc = *gmtime(&when);
    local.tm_isdst = utc.tm_isdst = 0;
    MEM64(ARG(1)) = MEM64(ARG(0)) + (uint64_t)((int64_t)(mktime(&local) - mktime(&utc)) * 10000000);
    return 1;
}
WINAPI_(FileTimeToSystemTime, 2)
{
    uint64_t t = MEM64(ARG(0));
    put_systemtime(ARG(1), (time_t)(t / 10000000u - 11644473600ull), 0, (uint32_t)(t / 10000u % 1000u));
    return 1;
}
WINAPI_(QueryPerformanceCounter, 1) { MEM64(ARG(0)) = host_ticks_us(); return 1; }
WINAPI_(GetTickCount, 0) { return (uint32_t)(host_ticks_us() / 1000u); }
WINAPI_(timeGetTime, 0) { return (uint32_t)(host_ticks_us() / 1000u); }
WINAPI_CONST(timeBeginPeriod, 1, 0)
WINAPI_CONST(timeEndPeriod, 1, 0)

/* -------------------------------------------------------- process and threads */
WINAPI_CONST(GetCurrentProcess, 0, 0xFFFFFFFFu)
WINAPI_CONST(GetCurrentThread, 0, 0xFFFFFFFEu)
WINAPI_CONST(GetCurrentProcessId, 0, 1000)
WINAPI_CONST(SetThreadPriority, 2, 1)
WINAPI_CONST(SetProcessAffinityMask, 2, 1)
static uint32_t mutex(void) { guest_last_error = 0; return host_other_handle(); }
WINAPI_(CreateMutexA, 3) { return mutex(); }
WINAPI_(CreateMutexW, 3) { return mutex(); }
WINAPI_(ExitProcess, 1) { host_log("ExitProcess(%u)\n", (unsigned)ARG(0)); host_exit((int)ARG(0)); }

/* ----------------------------------------------------------------- modules */
extern const char *guest_module_file(uint32_t base);
#define SOUND_LIBRARY 0x0A100000u           /* sound.c in the place of OpenAL32.dll and the game's DefOpenAL32.dll; nothing is at this address */
static uint32_t load_library(const char *name)
{
    uint32_t base;
    if (guest_load(name, &base)) return base;
    if (!strcasecmp(name, "OpenAL32.dll") || !strcasecmp(name, "DefOpenAL32.dll")) return SOUND_LIBRARY;
    /* The engine looks for a library for each script package, hundreds of them, and writing a line takes a while. */
    static int said;
    if (++said <= 5) host_log("LoadLibrary: no %s%s\n", name, said == 5 ? "; the next ones are not listed" : "");
    guest_last_error = 126;
    return 0;
}
WINAPI_(LoadLibraryA, 1) { return load_library(ARGP(char, 0)); }
WINAPI_(LoadLibraryW, 1) { NARROW(name, 0); return load_library(name); }
WINAPI_(LoadLibraryExW, 3) { NARROW(name, 0); return load_library(name); }
WINAPI_CONST(FreeLibrary, 1, 1)
WINAPI_(GetProcAddress, 2)
{
    const pe_image *image = guest_module_at(ARG(0));
    uint32_t name = ARG(1), address = 0;
    if (image) address = pe_export(image, name < 0x10000u ? NULL : (const char *)GPTR(name), name);
    else if (ARG(0) == SOUND_LIBRARY && name >= 0x10000u) address = sound_function((const char *)GPTR(name));
    if (!address) guest_last_error = 127;
    return address;
}
WINAPI_(GetModuleHandleA, 1) { return guest_module(ARG(0) ? ARGP(char, 0) : NULL); }
WINAPI_(GetModuleHandleW, 1) { if (!ARG(0)) return guest_module(NULL); NARROW(name, 0); return guest_module(name); }
static uint32_t module_file(int wide)
{
    char path[300];
    snprintf(path, sizeof path, "C:\\Postal2\\System\\%s", guest_module_file(ARG(0)));
    return give_text(path, ARG(1), ARG(2), wide);
}
WINAPI_(GetModuleFileNameA, 3) { return module_file(0); }
WINAPI_(GetModuleFileNameW, 3) { return module_file(1); }
WINAPI_(GetCommandLineW, 0)
{
    static wchar16 text[1024];
    w_widen(text, guest_command_line, 1024);
    return ADDRESS(text);
}
WINAPI_(GetCommandLineA, 0) { return ADDRESS(guest_command_line); }

/* -------------------------------------------------------------------- text */
WINAPI_(MultiByteToWideChar, 6)
{
    const uint8_t *from = ARGP(uint8_t, 2);
    int32_t given = (int32_t)ARG(3);
    uint32_t n = given < 0 ? (uint32_t)strlen((const char *)from) + 1 : (uint32_t)given, room = ARG(5);
    if (!room) return n;
    if (n > room) { guest_last_error = 122; return 0; }
    for (uint32_t i = 0; i < n; ++i) MEM16(ARG(4) + 2 * i) = from[i];
    return n;
}
WINAPI_(WideCharToMultiByte, 8)
{
    const wchar16 *from = ARGP(wchar16, 2);
    int32_t given = (int32_t)ARG(3);
    uint32_t n = given < 0 ? (uint32_t)w_len(from) + 1 : (uint32_t)given, room = ARG(5);
    if (!room) return n;
    if (n > room) { guest_last_error = 122; return 0; }
    for (uint32_t i = 0; i < n; ++i) MEM8(ARG(4) + i) = from[i] < 256 ? (uint8_t)from[i] : '?';
    return n;
}
static uint32_t message(int wide)
{
    char text[64];
    snprintf(text, sizeof text, "Windows error %u", (unsigned)ARG(2));
    if (ARG(0) & 0x100u) { host_log("FormatMessage wants to allocate\n"); return 0; }
    return give_text(text, ARG(4), ARG(5), wide);
}
WINAPI_(FormatMessageA, 7) { return message(0); }
WINAPI_(FormatMessageW, 7) { return message(1); }
WINAPI_(OutputDebugStringA, 1) { host_log("debug: %s\n", ARGP(char, 0)); return 0; }
WINAPI_(OutputDebugStringW, 1) { NARROW(text, 0); host_log("debug: %s\n", text); return 0; }
WINAPI_CONST(GetACP, 0, 1252)
WINAPI_CONST(GetOEMCP, 0, 437)

/* -------------------------------------------------------- the other DLLs */
/* An empty registry: the game keeps its settings in files. */
WINAPI_CONST(RegOpenKeyA, 3, 2)
WINAPI_CONST(RegOpenKeyExA, 5, 2)
WINAPI_CONST(RegCreateKeyExA, 9, 5)
WINAPI_CONST(RegQueryValueExA, 6, 2)
WINAPI_CONST(RegSetValueExA, 6, 5)
WINAPI_CONST(RegCloseKey, 1, 0)

WINAPI_CONST(CoInitialize, 1, 0)
WINAPI_CONST(CoCreateInstance, 5, 0x80040154u)
WINAPI_(CoCreateGuid, 1)
{
    uint64_t t = filetime_now(), us = host_ticks_us();
    MEM64(ARG(0)) = t * 0x9E3779B97F4A7C15ull;
    MEM64(ARG(0) + 8) = (t ^ us) * 0xC2B2AE3D27D4EB4Full;
    return 0;
}
WINAPI_AS(InitCommonControls_api, "COMCTL32.dll#17", 0) { return 0; }
WINAPI_CONST(ShellExecuteA, 6, 2)
WINAPI_CONST(ShellExecuteW, 6, 2)
WINAPI_CONST(Shell_NotifyIconA, 2, 1)
WINAPI_CONST(GetSaveFileNameA, 1, 0)
WINAPI_CONST(ChooseColorA, 1, 0)

/* Steam is not running. */
CDECL_(SteamAPI_Init) { return 0; }
CDECL_(SteamAPI_Shutdown) { return 0; }
CDECL_(SteamAPI_RunCallbacks) { return 0; }
CDECL_(SteamAPI_RegisterCallback) { return 0; }
CDECL_(SteamAPI_UnregisterCallback) { return 0; }
CDECL_(SteamAPI_RegisterCallResult) { return 0; }
CDECL_(SteamAPI_UnregisterCallResult) { return 0; }
CDECL_(SteamAPI_GetHSteamUser) { return 0; }
CDECL_(SteamInternal_FindOrCreateUserInterface) { return 0; }
/* {function that fills the context, counter, context...}: the context stays empty. */
CDECL_(SteamInternal_ContextInit) { return ARG(0) + 8; }

