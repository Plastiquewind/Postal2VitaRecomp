/* The Microsoft C runtime (MSVCR120) as far as the game uses it. */
#include "shim.h"
#include <ctype.h>
#include <malloc.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>

/* ------------------------------------------------------------ start and end */
static char *argument_list[33];
static char *no_environment[1];
static char *command_line_text;
static uint32_t file_mode, commit_mode, mb_cur_max = 1;
VARIABLE_(_fmode, &file_mode)
VARIABLE_(_commode, &commit_mode)
VARIABLE_(__mb_cur_max, &mb_cur_max)
VARIABLE_(_acmdln, &command_line_text)

void crt_init(void) { command_line_text = strdup(guest_command_line); }

/* Splits as Windows does for the usual cases: blanks outside quotes. */
CDECL_(__getmainargs)
{
    int count = 0;
    char *p = strdup(guest_command_line);
    while (*p && count < 32) {
        while (*p == ' ') ++p;
        if (!*p) break;
        char *to = p;
        argument_list[count++] = p;
        for (int quoted = 0; *p && (quoted || *p != ' '); ++p)
            if (*p == '"') quoted = !quoted; else *to++ = *p;
        if (*p) ++p;
        *to = 0;
    }
    MEM32(ARG(0)) = (uint32_t)count;
    MEM32(ARG(1)) = ADDRESS(argument_list);
    MEM32(ARG(2)) = ADDRESS(no_environment);
    return 0;
}

static uint32_t run_table(int stop_on_error)
{
    uint32_t first = ARG(0), last = ARG(1);
    for (uint32_t p = first; p < last; p += 4) {
        if (!MEM32(p)) continue;
        uint32_t r = guest_call(MEM32(p), 0, NULL, 0);
        if (r && stop_on_error) return r;
    }
    return 0;
}
CDECL_(_initterm) { return run_table(0); }
CDECL_(_initterm_e) { return run_table(1); }

/* Nothing runs at exit: the process ends, and the game has saved its settings by then. */
CDECL_(_onexit) { return ARG(0); }
CDECL_(__dllonexit) { return ARG(0); }
CDECL_(_cexit) { return 0; }
CDECL_(exit) { host_log("exit(%d)\n", (int)ARG(0)); host_exit((int)ARG(0)); }
CDECL_(_exit) { host_log("_exit(%d)\n", (int)ARG(0)); host_exit((int)ARG(0)); }
CDECL_(abort) { void_lift_trap(0, "abort"); }
CDECL_(_amsg_exit) { host_log("runtime error %d\n", (int)ARG(0)); void_lift_trap(0, "_amsg_exit"); }
CDECL_(_purecall) { void_lift_trap(0, "pure virtual function called"); }
CDECL_(_invoke_watson) { void_lift_trap(0, "invalid argument to a C function"); }
CDECL_AS(terminate_api, "?terminate@@YAXXZ") { void_lift_trap(0, "terminate"); }
CDECL_(__crtTerminateProcess) { void_lift_trap(0, "__crtTerminateProcess"); }
CDECL_(__crtUnhandledException) { void_lift_trap(0, "__crtUnhandledException"); }
CDECL_(_crt_debugger_hook) { return 0; }
CDECL_(__set_app_type) { return 0; }
CDECL_(__setusermatherr) { return 0; }
CDECL_(_configthreadlocale) { return 0; }
CDECL_(__crtSetUnhandledExceptionFilter) { return 0; }
CDECL_(__crtGetShowWindowMode) { return 1; }
CDECL_(_ismbblead) { return 0; }
CDECL_(_lock) { return 0; }
CDECL_(_unlock) { return 0; }
CDECL_(_lock_file) { return 0; }
CDECL_(_unlock_file) { return 0; }
CDECL_(__clean_type_info_names_internal) { return 0; }
RAW_AS(type_info_end, "??1type_info@@UAE@XZ") { g_esp += 4; }
CDECL_(setlocale) { static char c[] = "C"; return ADDRESS(c); }

/* The abstract control word of _controlfp: precision and rounding reach the lifted code, exceptions stay masked. */
CDECL_(_controlfp_s)
{
    static uint32_t word = 0x0009001F;
    static const uint16_t rounding[] = {0x000, 0x400, 0x800, 0xC00}, precision[] = {0x300, 0x200, 0x000, 0x200};
    word = (word & ~ARG(2)) | (ARG(1) & ARG(2));
    if (ARG(0)) MEM32(ARG(0)) = word;
    g_fpu_cw = (uint16_t)(0x7F | rounding[(word >> 8) & 3] | precision[(word >> 16) & 3]);
    fp_cw_masks(g_fpu_cw);
    return 0;
}

/* ------------------------------------------------------------------- memory */
/* Bytes the modules take from the C library directly, beside the engine's allocator. */
uint32_t crt_allocated;
static void *some(void *p)
{
    if (!p) host_log("malloc failed\n");
    else crt_allocated += (uint32_t)malloc_usable_size(p);
    return p;
}
static void *gone(void *p) { if (p) crt_allocated -= (uint32_t)malloc_usable_size(p); return p; }
CDECL_(malloc) { uint32_t n = ARG(0); return ADDRESS(some(malloc(n ? n : 1))); }
CDECL_(_malloc_crt) { uint32_t n = ARG(0); return ADDRESS(some(malloc(n ? n : 1))); }
CDECL_(calloc) { return ADDRESS(some(calloc(ARG(0) ? ARG(0) : 1, ARG(1) ? ARG(1) : 1))); }
CDECL_(_calloc_crt) { return ADDRESS(some(calloc(ARG(0) ? ARG(0) : 1, ARG(1) ? ARG(1) : 1))); }
CDECL_(realloc)
{
    if (ARG(0) && !ARG(1)) { free(gone(ARGP(void, 0))); return 0; }
    return ADDRESS(some(realloc(gone(ARGP(void, 0)), ARG(1) ? ARG(1) : 1)));
}
CDECL_(free) { free(gone(ARGP(void, 0))); return 0; }
CDECL_(memcpy) { memmove(ARGP(void, 0), ARGP(void, 1), ARG(2)); return ARG(0); }
CDECL_(memmove) { memmove(ARGP(void, 0), ARGP(void, 1), ARG(2)); return ARG(0); }
CDECL_(memset) { memset(ARGP(void, 0), (int)ARG(1), ARG(2)); return ARG(0); }
CDECL_(memcpy_s)
{
    if (ARG(3) > ARG(1)) return 34;
    memmove(ARGP(void, 0), ARGP(void, 2), ARG(3));
    return 0;
}

static uint32_t compare_function;
static int compare_guest(const void *a, const void *b)
{
    uint32_t arguments[2] = {ADDRESS(a), ADDRESS(b)};
    return (int)guest_call(compare_function, 2, arguments, 0);
}
/* Shell sort on the array itself: the comparison gets pointers into it, as from Microsoft's qsort. */
CDECL_(qsort)
{
    uint8_t *base = ARGP(uint8_t, 0), swap[64];
    uint32_t count = ARG(1), size = ARG(2), before = compare_function;
    compare_function = ARG(3);
    for (uint32_t gap = count / 2; gap; gap = gap == 2 ? 1 : gap * 5 / 11)
        for (uint32_t i = gap; i < count; ++i)
            for (uint32_t j = i; j >= gap; j -= gap) {
                uint8_t *a = base + (j - gap) * size, *b = base + j * size;
                if (compare_guest(a, b) <= 0) break;
                for (uint32_t done = 0; done < size; done += (uint32_t)sizeof swap) {
                    uint32_t part = size - done < sizeof swap ? size - done : (uint32_t)sizeof swap;
                    memcpy(swap, a + done, part);
                    memcpy(a + done, b + done, part);
                    memcpy(b + done, swap, part);
                }
            }
    compare_function = before;
    return 0;
}

/* --------------------------------------------------------------------- text */
CDECL_(strchr) { return ADDRESS(strchr(ARGP(char, 0), (int)ARG(1))); }
CDECL_(strrchr) { return ADDRESS(strrchr(ARGP(char, 0), (int)ARG(1))); }
CDECL_(strstr) { return ADDRESS(strstr(ARGP(char, 0), ARGP(char, 1))); }
CDECL_(strncmp) { return (uint32_t)strncmp(ARGP(char, 0), ARGP(char, 1), ARG(2)); }
CDECL_(strncpy) { strncpy(ARGP(char, 0), ARGP(char, 1), ARG(2)); return ARG(0); }
CDECL_(strncat) { strncat(ARGP(char, 0), ARGP(char, 1), ARG(2)); return ARG(0); }
CDECL_(strtok) { return ADDRESS(strtok(ARGP(char, 0), ARGP(char, 1))); }
CDECL_(_strdup) { return ARG(0) ? ADDRESS(strdup(ARGP(char, 0))) : 0; }
CDECL_(_strlwr)
{
    for (char *p = ARGP(char, 0); *p; ++p) if (*p >= 'A' && *p <= 'Z') *p = (char)(*p + 32);
    return ARG(0);
}
CDECL_(atoi) { return (uint32_t)strtol(ARGP(char, 0), NULL, 10); }
CDECL_(strtol) { return (uint32_t)strtol(ARGP(char, 0), ARGP(char *, 1), (int)ARG(2)); }
CDECL_(atof) { st_push(strtod(ARGP(char, 0), NULL)); return g_eax; }
CDECL_(strtod) { st_push(strtod(ARGP(char, 0), ARGP(char *, 1))); return g_eax; }
CDECL_(toupper) { uint32_t c = ARG(0); return c >= 'a' && c <= 'z' ? c - 32 : c; }
CDECL_(isalnum) { return ARG(0) < 128 && isalnum((int)ARG(0)); }
CDECL_(isalpha) { return ARG(0) < 128 && isalpha((int)ARG(0)); }
CDECL_(isdigit) { return ARG(0) - '0' < 10; }
CDECL_(isspace) { return ARG(0) == ' ' || ARG(0) - 9 < 5; }
static int w_blank(unsigned c) { return c == ' ' || c - 9 < 5; }
CDECL_(iswspace) { return (uint32_t)w_blank(ARG(0) & 0xFFFF); }

CDECL_(wcslen) { return (uint32_t)w_len(ARGP(wchar16, 0)); }
CDECL_(wcschr)
{
    for (const wchar16 *p = ARGP(wchar16, 0);; ++p) {
        if (*p == (wchar16)ARG(1)) return ADDRESS(p);
        if (!*p) return 0;
    }
}
CDECL_(wcsstr)
{
    const wchar16 *text = ARGP(wchar16, 0), *what = ARGP(wchar16, 1);
    for (;; ++text) {
        size_t i = 0;
        while (what[i] && text[i] == what[i]) ++i;
        if (!what[i]) return ADDRESS(text);
        if (!*text) return 0;
    }
}
CDECL_(wcsncmp)
{
    const wchar16 *a = ARGP(wchar16, 0), *b = ARGP(wchar16, 1);
    for (uint32_t n = ARG(2); n; --n, ++a, ++b) if (*a != *b || !*a) return (uint32_t)((int)*a - (int)*b);
    return 0;
}
CDECL_(wcsncpy)
{
    wchar16 *to = ARGP(wchar16, 0);
    const wchar16 *from = ARGP(wchar16, 1);
    uint32_t n = ARG(2), i = 0;
    for (; i < n && from[i]; ++i) to[i] = from[i];
    for (; i < n; ++i) to[i] = 0;
    return ARG(0);
}
CDECL_(_wcsicmp) { return (uint32_t)w_icompare(ARGP(wchar16, 0), ARGP(wchar16, 1), 0xFFFFFFFFu); }
CDECL_(_wcsnicmp) { return (uint32_t)w_icompare(ARGP(wchar16, 0), ARGP(wchar16, 1), ARG(2)); }
CDECL_(_wcsupr)
{
    for (wchar16 *p = ARGP(wchar16, 0); *p; ++p) if (*p >= 'a' && *p <= 'z') *p = (wchar16)(*p - 32);
    return ARG(0);
}
static int is_in(const wchar16 *set, wchar16 c) { while (*set && *set != c) ++set; return *set != 0; }
CDECL_(wcstok)
{
    static wchar16 *next;
    wchar16 *p = ARG(0) ? ARGP(wchar16, 0) : next, *start;
    const wchar16 *stop = ARGP(wchar16, 1);
    if (!p) return 0;
    while (*p && is_in(stop, *p)) ++p;
    if (!*p) { next = NULL; return 0; }
    for (start = p; *p && !is_in(stop, *p);) ++p;
    next = *p ? p + 1 : NULL;
    *p = 0;
    return ADDRESS(start);
}
CDECL_(wcstombs)
{
    const wchar16 *from = ARGP(wchar16, 1);
    char *to = ARGP(char, 0);
    if (!to) return (uint32_t)w_len(from);
    for (uint32_t i = 0; i < ARG(2); ++i) {
        to[i] = from[i] < 256 ? (char)from[i] : '?';
        if (!from[i]) return i;
    }
    return ARG(2);
}
CDECL_(wcstoul)
{
    const wchar16 *text = ARGP(wchar16, 0);
    char narrow[64], *end;
    size_t blank = 0;
    while (w_blank(text[blank])) ++blank;
    w_narrow(narrow, text + blank, sizeof narrow);
    unsigned long long v = strtoull(narrow, &end, (int)ARG(2));
    if (ARG(1)) MEM32(ARG(1)) = ADDRESS(text + (end == narrow ? 0 : blank + (size_t)(end - narrow)));
    if (narrow[0] != '-' && v > 0xFFFFFFFFu) v = 0xFFFFFFFFu;
    return (uint32_t)v;
}
static long long w_number(const wchar16 *text)
{
    char narrow[64];
    while (w_blank(*text)) ++text;
    w_narrow(narrow, text, sizeof narrow);
    return strtoll(narrow, NULL, 10);
}
CDECL_(_wtoi)
{
    long long v = w_number(ARGP(wchar16, 0));
    return (uint32_t)(v > 0x7FFFFFFF ? 0x7FFFFFFF : v < -0x7FFFFFFFll - 1 ? -0x7FFFFFFFll - 1 : v);
}
CDECL_(_wtoll) { long long v = w_number(ARGP(wchar16, 0)); g_edx = (uint32_t)((uint64_t)v >> 32); return (uint32_t)v; }
static uint32_t w_digits(uint32_t value, int negative)
{
    wchar16 text[36], *to = ARGP(wchar16, 1);
    int n = 0;
    do {
        uint32_t digit = value % ARG(2);
        text[n++] = (wchar16)(digit < 10 ? '0' + digit : 'a' + digit - 10);
        value /= ARG(2);
    } while (value);
    if (negative) *to++ = '-';
    while (n) *to++ = text[--n];
    *to = 0;
    return ARG(1);
}
CDECL_(_ultow) { return w_digits(ARG(0), 0); }
CDECL_(_itow)
{
    int negative = ARG(2) == 10 && (int32_t)ARG(0) < 0;
    return w_digits(negative ? 0u - ARG(0) : ARG(0), negative);
}

/* ------------------------------------------------------------------ printf */
static uint32_t limited(int length, uint32_t capacity) { return (uint32_t)length > capacity ? 0xFFFFFFFFu : (uint32_t)length; }
CDECL_(sprintf) { return (uint32_t)guest_format(ARGP(char, 0), 0x7FFFFFFF, ARGP(char, 1), g_esp + 12); }
CDECL_(vsprintf) { return (uint32_t)guest_format(ARGP(char, 0), 0x7FFFFFFF, ARGP(char, 1), ARG(2)); }
CDECL_(_snprintf) { return limited(guest_format(ARGP(char, 0), ARG(1), ARGP(char, 2), g_esp + 16), ARG(1)); }
CDECL_(_vsnprintf) { return limited(guest_format(ARGP(char, 0), ARG(1), ARGP(char, 2), ARG(3)), ARG(1)); }
CDECL_(_vsnwprintf) { return limited(guest_wformat(ARGP(wchar16, 0), ARG(1), ARGP(wchar16, 2), ARG(3)), ARG(1)); }
CDECL_(_swprintf) { return (uint32_t)guest_wformat(ARGP(wchar16, 0), 0x3FFFFFFF, ARGP(wchar16, 1), g_esp + 12); }
/* Every value goes through a pointer, so the host's sscanf can take them as they are. */
CDECL_(sscanf)
{
    return (uint32_t)sscanf(ARGP(char, 0), ARGP(char, 1), ARGP(void, 2), ARGP(void, 3), ARGP(void, 4), ARGP(void, 5),
                            ARGP(void, 6), ARGP(void, 7), ARGP(void, 8), ARGP(void, 9), ARGP(void, 10), ARGP(void, 11));
}

/* ------------------------------------------------------------------- files */
static uint32_t standard_files[3 * 8];       /* Microsoft's stdin, stdout and stderr, 32 bytes each */
VARIABLE_(_iob, standard_files)
CDECL_(__iob_func) { return ADDRESS(standard_files); }

static FILE *file_of(uint32_t guest)
{
    uint32_t offset = guest - ADDRESS(standard_files);
    return offset >= sizeof standard_files ? (FILE *)(uintptr_t)guest : offset < 32 ? stdin : stderr;
}

static uint32_t open_file(const char *name, const char *mode)
{
    char path[600], plain[8];
    int n = 0, writing = strpbrk(mode, "wa+") != NULL;
    for (const char *m = mode; *m && n < 6; ++m) if (strchr("rwa+b", *m)) plain[n++] = *m;
    plain[n] = 0;
    if (mode[0] == 'r' && !file_path(path, sizeof path, name, 0, 0)) return 0;
    return file_path(path, sizeof path, name, writing, mode[0] != 'w') ? ADDRESS(fopen(path, plain)) : 0;
}
CDECL_(fopen) { return open_file(ARGP(char, 0), ARGP(char, 1)); }
CDECL_(_wfopen) { NARROW(name, 0); NARROW(mode, 1); return open_file(name, mode); }
CDECL_(fclose) { return (uint32_t)fclose(file_of(ARG(0))); }
CDECL_(fread) { return (uint32_t)fread(ARGP(void, 0), ARG(1), ARG(2), file_of(ARG(3))); }
CDECL_(fwrite) { return (uint32_t)fwrite(ARGP(void, 0), ARG(1), ARG(2), file_of(ARG(3))); }
CDECL_(fseek) { return (uint32_t)fseek(file_of(ARG(0)), (long)(int32_t)ARG(1), (int)ARG(2)); }
CDECL_(_fseeki64) { return (uint32_t)fseek(file_of(ARG(0)), (long)(int32_t)ARG(1), (int)ARG(3)); }
CDECL_(ftell) { return (uint32_t)ftell(file_of(ARG(0))); }
CDECL_(fgetpos) { long at = ftell(file_of(ARG(0))); MEM64(ARG(1)) = (uint64_t)at; return at < 0; }
CDECL_(fsetpos) { return (uint32_t)fseek(file_of(ARG(0)), (long)MEM64(ARG(1)), SEEK_SET); }
CDECL_(feof) { return feof(file_of(ARG(0))) ? 16u : 0; }
CDECL_(fflush) { return (uint32_t)fflush(ARG(0) ? file_of(ARG(0)) : NULL); }
CDECL_(fgetc) { return (uint32_t)fgetc(file_of(ARG(0))); }
CDECL_(ungetc) { return (uint32_t)ungetc((int)ARG(0), file_of(ARG(1))); }
CDECL_(fputc) { return (uint32_t)fputc((int)ARG(0), file_of(ARG(1))); }
CDECL_(fputs) { return (uint32_t)fputs(ARGP(char, 0), file_of(ARG(1))); }
CDECL_(fgets) { return ADDRESS(fgets(ARGP(char, 0), (int)ARG(1), file_of(ARG(2)))); }
CDECL_(setvbuf) { return 0; }
static uint32_t print_to(FILE *f, const char *format, uint32_t arguments)
{
    char text[2048];
    int n = guest_format(text, sizeof text - 1, format, arguments);
    if (n > (int)sizeof text - 1) n = sizeof text - 1;
    fwrite(text, 1, (size_t)n, f);
    return (uint32_t)n;
}
CDECL_(printf) { return print_to(stderr, ARGP(char, 0), g_esp + 8); }
CDECL_(fprintf) { return print_to(file_of(ARG(0)), ARGP(char, 1), g_esp + 12); }

/* struct _stat64i32, 48 bytes. */
static uint32_t file_state(const char *name, uint32_t out)
{
    char path[600];
    struct stat s;
    if (!file_path(path, sizeof path, name, 0, 0) || stat(path, &s)) return 0xFFFFFFFFu;
    memset(GPTR(out), 0, 48);
    MEM16(out + 6) = S_ISDIR(s.st_mode) ? 0x41FF : 0x81B6;
    MEM16(out + 8) = 1;
    MEM32(out + 20) = (uint32_t)s.st_size;
    MEM64(out + 24) = MEM64(out + 32) = MEM64(out + 40) = (uint64_t)s.st_mtime;
    return 0;
}
CDECL_(_stat64i32) { return file_state(ARGP(char, 0), ARG(1)); }
CDECL_(_wstat64i32) { NARROW(name, 0); return file_state(name, ARG(1)); }

/* -------------------------------------------------------------------- time */
static void put_time(uint32_t *out, const struct tm *t)
{
    const int v[9] = {t->tm_sec, t->tm_min, t->tm_hour, t->tm_mday, t->tm_mon, t->tm_year, t->tm_wday, t->tm_yday, t->tm_isdst};
    memcpy(out, v, sizeof v);
}
CDECL_(_time64)
{
    uint64_t now = (uint64_t)time(NULL);
    if (ARG(0)) MEM64(ARG(0)) = now;
    g_edx = (uint32_t)(now >> 32);
    return (uint32_t)now;
}
CDECL_(_time32) { uint32_t now = (uint32_t)time(NULL); if (ARG(0)) MEM32(ARG(0)) = now; return now; }
CDECL_(_gmtime64)
{
    static uint32_t out[9];
    time_t t = (time_t)MEM64(ARG(0));
    put_time(out, gmtime(&t));
    return ADDRESS(out);
}
CDECL_(_localtime32)
{
    static uint32_t out[9];
    time_t t = (time_t)MEM32(ARG(0));
    put_time(out, localtime(&t));
    return ADDRESS(out);
}
CDECL_(_mktime64)
{
    int v[9];
    memcpy(v, ARGP(void, 0), sizeof v);
    struct tm t = {.tm_sec = v[0], .tm_min = v[1], .tm_hour = v[2], .tm_mday = v[3], .tm_mon = v[4], .tm_year = v[5], .tm_isdst = v[8]};
    int64_t r = (int64_t)mktime(&t);
    put_time(ARGP(uint32_t, 0), &t);
    g_edx = (uint32_t)((uint64_t)r >> 32);
    return (uint32_t)r;
}
CDECL_(_difftime64) { st_push((double)((int64_t)MEM64(g_esp + 4) - (int64_t)MEM64(g_esp + 12))); return g_eax; }
CDECL_(clock) { return (uint32_t)(host_ticks_us() / 1000u); }
static void now_text(char *out, const char *format) { time_t t = time(NULL); strftime(out, 9, format, localtime(&t)); }
CDECL_(_strdate) { now_text(ARGP(char, 0), "%m/%d/%y"); return ARG(0); }
CDECL_(_strtime) { now_text(ARGP(char, 0), "%H:%M:%S"); return ARG(0); }
CDECL_(_wstrdate) { char t[9]; now_text(t, "%m/%d/%y"); w_widen(ARGP(wchar16, 0), t, 9); return ARG(0); }
CDECL_(_wstrtime) { char t[9]; now_text(t, "%H:%M:%S"); w_widen(ARGP(wchar16, 0), t, 9); return ARG(0); }

/* ------------------------------------------------------------- mathematics */
static uint32_t random_state = 1;
CDECL_(srand) { random_state = ARG(0); return 0; }
CDECL_(rand) { random_state = random_state * 214013u + 2531011u; return (random_state >> 16) & 0x7FFF; }
CDECL_(ceil) { st_push(ceil(ARGD(0))); return g_eax; }
CDECL_(floor) { st_push(floor(ARGD(0))); return g_eax; }
CDECL_(_isnan) { double v = ARGD(0); return isnan(v) != 0; }
CDECL_(_finite) { double v = ARGD(0); return isfinite(v) != 0; }
CDECL_(_ftol)
{
    double v = st_pop();
    int64_t n = v >= -9223372036854775808.0 && v < 9223372036854775808.0 ? (int64_t)v : INT64_MIN;
    g_edx = (uint32_t)((uint64_t)n >> 32);
    return (uint32_t)n;
}
CDECL_(_CIacos) { st_push(acos(st_pop())); return g_eax; }
CDECL_(_CIatan2) { double x = st_pop(), y = st_pop(); st_push(atan2(y, x)); return g_eax; }
CDECL_(_CIfmod) { double y = st_pop(), x = st_pop(); st_push(fmod(x, y)); return g_eax; }
CDECL_(_CIpow) { double y = st_pop(), x = st_pop(); st_push(pow(x, y)); return g_eax; }
/* The compiler calls these with the argument and the result in xmm0. */
#define SSE2_MATH(name) CDECL_(_libm_sse2_##name##_precise) { g_xmm[0].f64[0] = name(g_xmm[0].f64[0]); return g_eax; }
SSE2_MATH(acos) SSE2_MATH(asin) SSE2_MATH(atan) SSE2_MATH(cos) SSE2_MATH(exp) SSE2_MATH(log10) SSE2_MATH(log)
SSE2_MATH(sin) SSE2_MATH(sqrt) SSE2_MATH(tan)
CDECL_(_libm_sse2_pow_precise) { g_xmm[0].f64[0] = pow(g_xmm[0].f64[0], g_xmm[1].f64[0]); return g_eax; }
