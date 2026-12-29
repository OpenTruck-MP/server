// Bodies of plat.h's portable helpers (Windows API or POSIX).
#ifdef _WIN32
#define _CRT_RAND_S
#endif
#include "plat.h"

#include <string.h>
#include <string>

#ifdef _WIN32
#include <psapi.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt")

uint32_t plat_random_u32() {
    unsigned random = 0;
    rand_s(&random);
    return random;
}
long long plat_unix_ms() {
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER ticks;
    ticks.LowPart = now.dwLowDateTime;
    ticks.HighPart = now.dwHighDateTime;
    return (long long)(ticks.QuadPart / 10000 - 11644473600000ULL);
}
double plat_cpu_ms() {
    FILETIME created, exited, kernel, user;
    GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    auto ft_ms = [](const FILETIME &ft) { return (double)(((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime) / 10000.0; };
    return ft_ms(kernel) + ft_ms(user);
}
long long plat_mem_bytes() {
    PROCESS_MEMORY_COUNTERS memory = {sizeof memory};
    K32GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof memory);
    return (long long)memory.WorkingSetSize;
}
int64_t plat_qpc() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return now.QuadPart;
}
int64_t plat_qpf() {
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    return freq.QuadPart;
}
void plat_sha256(const void *data, size_t size, uint8_t out[32]) {
    BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, (PUCHAR)data, (ULONG)size, out, 32);
}
static void (*g_quit_handler)();
static BOOL WINAPI on_ctrl(DWORD) {
    if (g_quit_handler) g_quit_handler();
    return TRUE;
}
void plat_on_quit(void (*handler)()) {
    g_quit_handler = handler;
    SetConsoleCtrlHandler(on_ctrl, TRUE);
}

#else  // ---- POSIX ----
#include <sys/random.h>
#include <sys/resource.h>

uint32_t plat_random_u32() {
    uint32_t random = 0;
    if (getrandom(&random, sizeof random, 0) != (ssize_t)sizeof random) random = (uint32_t)GetTickCount64() * 2654435761u;
    return random;
}
long long plat_unix_ms() {
    timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
double plat_cpu_ms() {
    rusage usage;
    getrusage(RUSAGE_SELF, &usage);
    auto ms = [](const timeval &tv) { return tv.tv_sec * 1000.0 + tv.tv_usec / 1000.0; };
    return ms(usage.ru_utime) + ms(usage.ru_stime);
}
long long plat_mem_bytes() {
    long long pages = 0, resident = 0;
    if (FILE *in = fopen("/proc/self/statm", "r")) {
        if (fscanf(in, "%lld %lld", &pages, &resident) != 2) resident = 0;
        fclose(in);
    }
    return resident * sysconf(_SC_PAGESIZE);
}
int64_t plat_qpc() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}
int64_t plat_qpf() { return 1000000000; }

// SHA-256 (FIPS 180-4), plain and small; only the plugin bundle hash uses it.
static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
    0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
    0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
static inline uint32_t ror(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
static void sha256_block(uint32_t h[8], const uint8_t *p) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], k = h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = k + (ror(e, 6) ^ ror(e, 11) ^ ror(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
        uint32_t t2 = (ror(a, 2) ^ ror(a, 13) ^ ror(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        k = g, g = f, f = e, e = d + t1, d = c, c = b, b = a, a = t1 + t2;
    }
    h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e, h[5] += f, h[6] += g, h[7] += k;
}
void plat_sha256(const void *data, size_t size, uint8_t out[32]) {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    const uint8_t *p = (const uint8_t *)data;
    size_t left = size;
    for (; left >= 64; p += 64, left -= 64) sha256_block(h, p);
    uint8_t tail[128] = {};
    memcpy(tail, p, left);
    tail[left] = 0x80;
    size_t tail_len = left < 56 ? 64 : 128;
    uint64_t bits = (uint64_t)size * 8;
    for (int i = 0; i < 8; i++) tail[tail_len - 1 - i] = (uint8_t)(bits >> (8 * i));
    for (size_t off = 0; off < tail_len; off += 64) sha256_block(h, tail + off);
    for (int i = 0; i < 8; i++) out[4 * i] = (uint8_t)(h[i] >> 24), out[4 * i + 1] = (uint8_t)(h[i] >> 16),
                                 out[4 * i + 2] = (uint8_t)(h[i] >> 8), out[4 * i + 3] = (uint8_t)h[i];
}

static void (*g_quit_handler)();
static void on_signal(int) {
    if (g_quit_handler) g_quit_handler();
}
void plat_on_quit(void (*handler)()) {
    g_quit_handler = handler;
    struct sigaction action = {};
    action.sa_handler = on_signal;
    sigaction(SIGINT, &action, nullptr);
    sigaction(SIGTERM, &action, nullptr);
    signal(SIGPIPE, SIG_IGN);  // a closed admin-page socket must not kill the server
}
#endif

std::string plat_utf8_path(const std::string &path) {  // SQLite wants UTF-8, our Windows paths are in the ANSI code page
#ifdef _WIN32
    wchar_t wide[1024];
    char out[3072];
    if (MultiByteToWideChar(CP_ACP, 0, path.c_str(), -1, wide, 1024) && WideCharToMultiByte(CP_UTF8, 0, wide, -1, out, sizeof out, NULL, NULL))
        return out;
#endif
    return path;
}
