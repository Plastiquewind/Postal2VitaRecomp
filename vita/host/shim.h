/* How the host's versions of Windows functions are written. Included by the files that define some. */
#ifndef P2_SHIM_H
#define P2_SHIM_H

#include "host.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef uint16_t wchar16;

#define SCREEN_WIDTH 960
#define SCREEN_HEIGHT 544

/* Arguments as the callee sees them: [esp] is the return address. */
#define ARG(i) MEM32(g_esp + 4u + 4u * (uint32_t)(i))
#define ARGP(type, i) ((type *)(uintptr_t)ARG(i))
#define ARGD(i) MEMD(g_esp + 4u + 4u * (uint32_t)(i))
#define ADDRESS(p) ((uint32_t)(uintptr_t)(p))

#define SHIM_ENTRY(symbol, export, function, variable) \
    static const host_import symbol##_shim __attribute__((used, section("host_shims"), aligned(4))) = \
        {export, function, variable};

/* stdcall: the function pops its arguments. The body returns eax. */
#define WINAPI_AS(symbol, export, count) \
    static uint32_t symbol##_body(void); \
    static void symbol##_entry(void) { uint32_t r = symbol##_body(); g_eax = r; g_esp += 4u + 4u * (count); } \
    SHIM_ENTRY(symbol, export, symbol##_entry, NULL) \
    static uint32_t symbol##_body(void)
#define WINAPI_(name, count) WINAPI_AS(name##_api, #name, count)
/* A stdcall function whose result is all the game needs. */
#define WINAPI_CONST(name, count, value) WINAPI_(name, count) { return (uint32_t)(value); }

/* cdecl: the caller pops. */
#define CDECL_AS(symbol, export) \
    static uint32_t symbol##_body(void); \
    static void symbol##_entry(void) { uint32_t r = symbol##_body(); g_eax = r; g_esp += 4u; } \
    SHIM_ENTRY(symbol, export, symbol##_entry, NULL) \
    static uint32_t symbol##_body(void)
#define CDECL_(name) CDECL_AS(name##_api, #name)

/* The body handles registers and the stack itself. */
#define RAW_AS(symbol, export) \
    static void symbol##_entry(void); \
    SHIM_ENTRY(symbol, export, symbol##_entry, NULL) \
    static void symbol##_entry(void)
#define RAW_(name) RAW_AS(name##_api, #name)

#define VARIABLE_AS(symbol, export, address) SHIM_ENTRY(symbol, export, NULL, address)
#define VARIABLE_(name, address) VARIABLE_AS(name##_api, #name, address)

/* The x87 stack as calls pass doubles on it. */
static inline void st_push(double v)
{
    for (int i = 7; i > 0; --i) { g_st[i] = g_st[i - 1]; g_st_i64[i] = g_st_i64[i - 1]; }
    g_st[0] = v; g_st_i64[0] = 0; ++g_fp_top;
}
static inline double st_pop(void)
{
    double v = g_st[0];
    for (int i = 0; i < 7; ++i) { g_st[i] = g_st[i + 1]; g_st_i64[i] = g_st_i64[i + 1]; }
    --g_fp_top;
    return v;
}

/* ---- text (text.c). Wide characters outside Latin-1 become '?' in narrow text. */
size_t w_len(const wchar16 *s);
/* Writes at most capacity characters with the terminator; returns the length without it. */
size_t w_narrow(char *to, const wchar16 *from, size_t capacity);
size_t w_widen(wchar16 *to, const char *from, size_t capacity);
int w_icompare(const wchar16 *a, const wchar16 *b, size_t limit);
/* printf as the Microsoft runtime does it, with the arguments in guest memory. Returns the full length; writes at
 * most capacity characters and a terminator only if there is room, as _vsnprintf does. */
int guest_format(char *to, size_t capacity, const char *format, uint32_t arguments);
int guest_wformat(wchar16 *to, size_t capacity, const wchar16 *format, uint32_t arguments);
#define NARROW(variable, i) char variable[600]; w_narrow(variable, ARGP(wchar16, i), sizeof variable)

/* ---- files (files.c). Paths are Windows paths; the game's folder is only read, changes go to the data folder. */
void files_init(const char *game, const char *data, const char *line);     /* line: the command line */
void threads_line(void);                    /* logs whose turn it is */
void files_line(const char *when);        /* logs what reading took so far */
void files_finish(void);                   /* closes everything */
/* The host's path for reading, or for writing (creating folders; copies the game's file first when keep is set).
 * Returns 0 when a file to read does not exist. */
int file_path(char *out, size_t size, const char *windows_path, int writing, int keep);
extern char guest_directory[260];              /* the current directory, with a final backslash */
uint32_t host_other_handle(void);              /* a handle that only CloseHandle uses */

/* ---- system state; threads.c keeps the last two for each thread */
extern uint32_t guest_tls[64];
extern uint32_t host_exception[2];              /* the C++ exception being handled: object, ThrowInfo */
extern uint32_t guest_last_error;
extern const char *guest_command_line;         /* with the program's name */
void crt_init(void);

#endif
