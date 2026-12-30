// Platform layer for the server: Windows (MSVC, Winsock) or Linux (g++/clang, POSIX). On Windows this is just the system
// headers; on Linux it maps the handful of Win32 names the server uses (sockets, timers, files, directory listing) onto
// POSIX, so the rest of the code stays one source. Paths: OT_SLASH / OT_SLASH_C are the native separator.
#pragma once

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <string>
#define OT_SLASH "\\"
#define OT_SLASH_C '\\'
typedef int socklen_t;
#define OT_NFDS(maxfd) 0  // Winsock ignores select()'s first argument

#else  // ---- POSIX ----
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <math.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <string>

#define OT_SLASH "/"
#define OT_SLASH_C '/'
#define OT_NFDS(maxfd) ((int)(maxfd) + 1)

typedef int SOCKET;
typedef int BOOL;
typedef uint32_t DWORD;
typedef unsigned long u_long;
typedef unsigned short u_short;
#define TRUE 1
#define FALSE 0
#define INVALID_SOCKET (-1)
#define MAX_PATH 4096
#define SD_SEND SHUT_WR
#define WSAEWOULDBLOCK EWOULDBLOCK
#define WSAECONNRESET ECONNRESET

static inline int closesocket(SOCKET s) { return close(s); }
static inline int WSAGetLastError() { return errno; }
static inline int ioctlsocket(SOCKET s, long cmd, u_long *arg) {
    if (cmd == (long)FIONBIO) {
        int flags = fcntl(s, F_GETFL, 0);
        return fcntl(s, F_SETFL, *arg ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK));
    }
    int value = (int)*arg;
    int r = ioctl(s, (unsigned long)cmd, &value);
    *arg = (u_long)value;
    return r;
}
static inline int _stricmp(const char *a, const char *b) { return strcasecmp(a, b); }
static inline int _strnicmp(const char *a, const char *b, size_t n) { return strncasecmp(a, b, n); }

struct SYSTEMTIME {
    uint16_t wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds;
};
static inline void GetLocalTime(SYSTEMTIME *out) {
    timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    tm local;
    localtime_r(&ts.tv_sec, &local);
    *out = {(uint16_t)(local.tm_year + 1900), (uint16_t)(local.tm_mon + 1), (uint16_t)local.tm_wday, (uint16_t)local.tm_mday,
            (uint16_t)local.tm_hour, (uint16_t)local.tm_min, (uint16_t)local.tm_sec, (uint16_t)(ts.tv_nsec / 1000000)};
}
static inline uint64_t GetTickCount64() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

// ---- files ----
#define INVALID_FILE_ATTRIBUTES ((DWORD)-1)
#define FILE_ATTRIBUTE_DIRECTORY 0x10
#define FILE_ATTRIBUTE_NORMAL 0x80
#define MOVEFILE_REPLACE_EXISTING 1
static inline DWORD GetFileAttributesA(const char *path) {
    struct stat st;
    if (stat(path, &st)) return INVALID_FILE_ATTRIBUTES;
    return S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
}
static inline BOOL CreateDirectoryA(const char *path, void *) { return mkdir(path, 0755) == 0; }
static inline BOOL DeleteFileA(const char *path) { return unlink(path) == 0; }
static inline BOOL MoveFileA(const char *from, const char *to) {  // Win32 MoveFile fails when `to` exists
    struct stat st;
    if (!stat(to, &st)) return FALSE;
    return rename(from, to) == 0;
}
static inline BOOL MoveFileExA(const char *from, const char *to, DWORD) { return rename(from, to) == 0; }
static inline DWORD GetModuleFileNameA(void *, char *out, DWORD size) {
    ssize_t n = readlink("/proc/self/exe", out, size - 1);
    if (n < 0) n = 0;
    out[n] = 0;
    return (DWORD)n;
}

// FindFirstFileA / FindNextFileA over opendir: "<dir>/<pattern>" with a shell wildcard in the last part.
struct WIN32_FIND_DATAA {
    char cFileName[256];
    DWORD dwFileAttributes;
};
struct ot_find {
    DIR *dir;
    std::string base, pattern;
};
typedef ot_find *HANDLE;
#define INVALID_HANDLE_VALUE ((HANDLE) nullptr)
static inline BOOL FindNextFileA(HANDLE find, WIN32_FIND_DATAA *out) {
    while (dirent *entry = readdir(find->dir)) {
        if (fnmatch(find->pattern.c_str(), entry->d_name, 0)) continue;
        snprintf(out->cFileName, sizeof out->cFileName, "%s", entry->d_name);
        out->dwFileAttributes = GetFileAttributesA((find->base + "/" + entry->d_name).c_str());
        return TRUE;
    }
    return FALSE;
}
static inline HANDLE FindFirstFileA(const char *spec, WIN32_FIND_DATAA *out) {
    std::string text = spec;
    size_t slash = text.find_last_of('/');
    std::string base = slash == std::string::npos ? "." : text.substr(0, slash);
    DIR *dir = opendir(base.c_str());
    if (!dir) return INVALID_HANDLE_VALUE;
    HANDLE find = new ot_find{dir, base, text.substr(slash + 1)};
    if (!FindNextFileA(find, out)) {
        closedir(dir);
        delete find;
        return INVALID_HANDLE_VALUE;
    }
    return find;
}
static inline BOOL FindClose(HANDLE find) {
    closedir(find->dir);
    delete find;
    return TRUE;
}
#endif

// ---- small portable helpers (bodies in plat.cpp) ----
uint32_t plat_random_u32();                             // cryptographic (rand_s / getrandom)
void plat_random(void *out, size_t size);               // the same for keys. Without a random source the server stops
bool plat_write_secret(const std::string &path, const std::string &text);  // a new file that only this account (and admins) can read
long long plat_unix_ms();                               // wall clock, ms since 1970
double plat_cpu_ms();                                   // this process, user + kernel
long long plat_mem_bytes();                             // this process, resident set
int64_t plat_qpc();                                     // high-resolution counter ticks...
int64_t plat_qpf();                                     // ...per second
void plat_sha256(const void *data, size_t size, uint8_t out[32]);
void plat_on_quit(void (*handler)());                   // Ctrl+C / SIGTERM
