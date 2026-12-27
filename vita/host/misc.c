/* Windows functions that the game imports but hardly needs: what the C runtime inside some modules asks for when it
 * starts, low-level files of older libraries, and a network that is not there. */
#include "shim.h"
#include <ctype.h>
#include <fcntl.h>
#include <malloc.h>
#include <unistd.h>

/* ---------------------------------------------- the runtime inside modules */
uint32_t guest_tls[64];
static uint32_t local_storage_count;
WINAPI_(TlsAlloc, 0) { return local_storage_count < 64 ? local_storage_count++ : 0xFFFFFFFFu; }
WINAPI_CONST(TlsFree, 1, 1)
WINAPI_(TlsGetValue, 1) { guest_last_error = 0; return ARG(0) < 64 ? guest_tls[ARG(0)] : 0; }
WINAPI_(TlsSetValue, 2) { if (ARG(0) < 64) guest_tls[ARG(0)] = ARG(1); return ARG(0) < 64; }
WINAPI_(GetStartupInfoW, 1) { memset(ARGP(void, 0), 0, 68); MEM32(ARG(0)) = 68; return 0; }
WINAPI_CONST(GetStdHandle, 1, 0)
WINAPI_CONST(SetStdHandle, 2, 1)
WINAPI_CONST(GetFileType, 1, 0)
WINAPI_CONST(GetConsoleCP, 0, 0)
WINAPI_CONST(GetConsoleMode, 2, 0)
WINAPI_CONST(WriteConsoleW, 5, 0)
static const wchar16 empty_environment[2];
WINAPI_CONST(GetEnvironmentStringsW, 0, ADDRESS(empty_environment))
WINAPI_CONST(FreeEnvironmentStringsW, 1, 1)
WINAPI_(IsValidCodePage, 1) { return ARG(0) == 1252 || ARG(0) == 437; }
WINAPI_(GetCPInfo, 2) { memset(ARGP(void, 1), 0, 20); MEM32(ARG(1)) = 1; MEM8(ARG(1) + 4) = '?'; return 1; }
WINAPI_CONST(GetLocaleInfoA, 4, 0)
WINAPI_CONST(GetLocaleInfoW, 4, 0)
WINAPI_CONST(GetModuleHandleExW, 3, 0)
WINAPI_CONST(SetUnhandledExceptionFilter, 1, 0)
WINAPI_CONST(UnhandledExceptionFilter, 1, 0)
WINAPI_(TerminateProcess, 2) { host_log("TerminateProcess(%u)\n", (unsigned)ARG(1)); host_exit((int)ARG(1)); }
WINAPI_(HeapSize, 3) { return (uint32_t)malloc_usable_size(ARGP(void, 2)); }
WINAPI_(GetStringTypeW, 4)
{
    uint32_t n = (int32_t)ARG(2) < 0 ? (uint32_t)w_len(ARGP(wchar16, 1)) + 1 : ARG(2);
    for (uint32_t i = 0; i < n; ++i) {
        unsigned c = MEM16(ARG(1) + 2 * i), type = 0x200;
        if (c < 32 || c == 127) type |= c - 9 < 5 ? 0x28 : 0x20;
        else if (c == ' ') type |= 0x48;
        else if (c - '0' < 10) type |= 0x84;
        else if ((c | 32) - 'a' < 26) type |= 0x100 | (c & 32 ? 2 : 1) | ((c | 32) <= 'f' ? 0x80 : 0);
        else if (c < 127) type |= 0x10;
        MEM16(ARG(3) + 2 * i) = (uint16_t)(ARG(0) == 1 ? type : 0);
    }
    return 1;
}
WINAPI_(LCMapStringW, 6)
{
    uint32_t n = (int32_t)ARG(3) < 0 ? (uint32_t)w_len(ARGP(wchar16, 2)) + 1 : ARG(3);
    if (!ARG(5)) return n;
    if (n > ARG(5)) { guest_last_error = 122; return 0; }
    for (uint32_t i = 0; i < n; ++i) {
        unsigned c = MEM16(ARG(2) + 2 * i);
        if ((ARG(1) & 0x100) && c - 'A' < 26) c += 32;
        if ((ARG(1) & 0x200) && c - 'a' < 26) c -= 32;
        MEM16(ARG(4) + 2 * i) = (uint16_t)c;
    }
    return n;
}

/* ---------------------------------------------------------- other processes */
WINAPI_(GlobalAddAtomW, 1) { static uint32_t atom = 0xC000; return atom < 0xFFFF ? atom++ : 0; }
WINAPI_CONST(GlobalDeleteAtom, 1, 0)
WINAPI_CONST(CreateProcessA, 10, 0)
WINAPI_CONST(CreateProcessW, 10, 0)
WINAPI_CONST(GetExitCodeProcess, 2, 0)
WINAPI_CONST(FindResourceA, 3, 0)
WINAPI_CONST(LoadResource, 2, 0)
WINAPI_CONST(LockResource, 1, 0)
WINAPI_CONST(SHGetSpecialFolderLocation, 3, 0x80004005u)
WINAPI_CONST(SHGetPathFromIDListW, 2, 0)
WINAPI_CONST(SHGetMalloc, 1, 0x80004005u)

/* No network: WSAStartup says so, and the game goes on without one. */
#define SOCKET_(ordinal, count, value) \
    WINAPI_AS(wsock_##ordinal, "WSOCK32.dll#" #ordinal, count) { return (uint32_t)(value); }
#define FAILED (-1)
SOCKET_(1, 3, FAILED)                                   /* accept */
SOCKET_(2, 3, FAILED)                                   /* bind */
SOCKET_(3, 1, 0)                                        /* closesocket */
SOCKET_(4, 3, FAILED)                                   /* connect */
SOCKET_(6, 3, FAILED)                                   /* getsockname */
SOCKET_(7, 5, FAILED)                                   /* getsockopt */
SOCKET_(8, 1, __builtin_bswap32(ARG(0)))                /* htonl */
SOCKET_(9, 1, __builtin_bswap16((uint16_t)ARG(0)))      /* htons */
SOCKET_(10, 1, FAILED)                                  /* inet_addr */
SOCKET_(12, 3, FAILED)                                  /* ioctlsocket */
SOCKET_(13, 2, FAILED)                                  /* listen */
SOCKET_(14, 1, __builtin_bswap32(ARG(0)))               /* ntohl */
SOCKET_(15, 1, __builtin_bswap16((uint16_t)ARG(0)))     /* ntohs */
SOCKET_(16, 4, FAILED)                                  /* recv */
SOCKET_(17, 6, FAILED)                                  /* recvfrom */
SOCKET_(18, 5, 0)                                       /* select */
SOCKET_(19, 4, FAILED)                                  /* send */
SOCKET_(20, 6, FAILED)                                  /* sendto */
SOCKET_(21, 5, FAILED)                                  /* setsockopt */
SOCKET_(22, 2, FAILED)                                  /* shutdown */
SOCKET_(23, 3, FAILED)                                  /* socket */
SOCKET_(52, 1, 0)                                       /* gethostbyname */
SOCKET_(57, 2, FAILED)                                  /* gethostname */
SOCKET_(111, 0, 10050)                                  /* WSAGetLastError: WSAENETDOWN */
SOCKET_(115, 2, 10091)                                  /* WSAStartup: WSASYSNOTREADY */

/* ------------------------------------------------------- the C and C++ runtime */
CDECL_(_open)
{
    char path[900];
    uint32_t flags = ARG(1);
    if (!file_path(path, sizeof path, ARGP(char, 0), 0, 0) && !(flags & 0x100)) return 0xFFFFFFFFu;
    if (flags & 3) file_path(path, sizeof path, ARGP(char, 0), 1, !(flags & 0x200));
    return (uint32_t)open(path, (int)(flags & 3) | (flags & 0x100 ? O_CREAT : 0) | (flags & 0x200 ? O_TRUNC : 0) |
                                    (flags & 8 ? O_APPEND : 0), 0666);
}
CDECL_(_close) { return (uint32_t)close((int)ARG(0)); }
CDECL_(_read) { return (uint32_t)read((int)ARG(0), ARGP(void, 1), ARG(2)); }
CDECL_(_write) { return (uint32_t)write((int)ARG(0), ARGP(void, 1), ARG(2)); }
CDECL_(_lseek) { return (uint32_t)lseek((int)ARG(0), (off_t)(int32_t)ARG(1), (int)ARG(2)); }
CDECL_(freopen) { host_log("freopen %s\n", ARGP(char, 0)); return 0; }
CDECL_(_kbhit) { return 0; }
CDECL_(_getch) { return 0; }

static uint16_t character_types[257];        /* for EOF (-1) and 0 to 255 */
static uint16_t *character_type = character_types + 1;
VARIABLE_(_pctype, &character_type)
__attribute__((constructor)) static void fill_character_types(void)
{
    for (int c = 0; c < 128; ++c)
        character_type[c] = (uint16_t)((isupper(c) ? 1 : 0) | (islower(c) ? 2 : 0) | (isdigit(c) ? 4 : 0) |
                                       (isspace(c) ? 8 : 0) | (ispunct(c) ? 16 : 0) | (iscntrl(c) ? 32 : 0) |
                                       (c == ' ' ? 64 : 0) | (isxdigit(c) ? 128 : 0) | (isalpha(c) ? 0x100 : 0));
}
CDECL_(_isctype) { return ARG(0) + 1 < 257 ? character_type[(int)ARG(0)] & ARG(1) : 0; }

/* Variables of the C++ library. Its functions are not written yet; the code that uses its streams traps by name. */
static uint32_t cxx_zeros[64];
VARIABLE_AS(cxx_ios_table, "??_7?$basic_ios@DU?$char_traits@D@std@@@std@@6B@", cxx_zeros)
VARIABLE_AS(cxx_ios_base_table, "??_7ios_base@std@@6B@", cxx_zeros)
VARIABLE_AS(cxx_bad_offset, "?_BADOFF@std@@3_JB", cxx_zeros + 32)
VARIABLE_AS(cxx_codecvt_id, "?id@?$codecvt@DDH@std@@2V0locale@2@A", cxx_zeros + 40)
