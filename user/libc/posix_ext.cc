// Standard C99 and POSIX libc extensions (ctype, strto*, time, net, signal, setjmp)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/syscall.h"
#include "libc/arpa/inet.h"
#include "libc/assert.h"
#include "libc/ctype.h"
#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/ifaddrs.h"
#include "libc/math.h"
#include "libc/net/if.h"
#include "libc/netdb.h"
#include "libc/netinet/in.h"
#include "libc/poll.h"
#include "libc/setjmp.h"
#include "libc/signal.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/sys/ioctl.h"
#include "libc/sys/socket.h"
#include "libc/sys/stat.h"
#include "libc/sys/time.h"
#include "libc/termios.h"
#include "libc/time.h"
#include "libc/unistd.h"

#include <stdarg.h>
#include <stdint.h>

extern "C" {

int errno = 0;
int h_errno = 0;

void __krnl_assert_fail(const char* expr, const char* file, int line) {
    fprintf(stderr, "Assertion failed: %s (%s:%d)\n", expr ? expr : "", file ? file : "", line);
    abort();
}

void abort(void) {
    _exit(134);
}

int abs(int j) { return (j < 0) ? -j : j; }
long labs(long j) { return (j < 0) ? -j : j; }

// ctype
int isspace(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }
int isdigit(int c) { return c >= '0' && c <= '9'; }
int isxdigit(int c) { return isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
int isupper(int c) { return c >= 'A' && c <= 'Z'; }
int islower(int c) { return c >= 'a' && c <= 'z'; }
int isalpha(int c) { return isupper(c) || islower(c); }
int isalnum(int c) { return isalpha(c) || isdigit(c); }
int isprint(int c) { return c >= 0x20 && c <= 0x7E; }
int isgraph(int c) { return c >= 0x21 && c <= 0x7E; }
int iscntrl(int c) { return (c >= 0 && c < 0x20) || c == 0x7F; }
int ispunct(int c) { return isgraph(c) && !isalnum(c); }
int toupper(int c) { return islower(c) ? (c - 'a' + 'A') : c; }
int tolower(int c) { return isupper(c) ? (c - 'A' + 'a') : c; }

// String extensions
size_t strnlen(const char* s, size_t maxlen) {
    size_t n = 0;
    while (n < maxlen && s[n] != '\0') ++n;
    return n;
}

int strcasecmp(const char* a, const char* b) {
    while (*a && *b) {
        const int ca = tolower(static_cast<unsigned char>(*a));
        const int cb = tolower(static_cast<unsigned char>(*b));
        if (ca != cb) return ca - cb;
        ++a; ++b;
    }
    return tolower(static_cast<unsigned char>(*a)) - tolower(static_cast<unsigned char>(*b));
}

int strncasecmp(const char* a, const char* b, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        const int ca = tolower(static_cast<unsigned char>(a[i]));
        const int cb = tolower(static_cast<unsigned char>(b[i]));
        if (ca != cb) return ca - cb;
        if (ca == 0) return 0;
    }
    return 0;
}

char* strncpy(char* dst, const char* src, size_t n) {
    size_t i = 0;
    for (; i < n && src[i] != '\0'; ++i) dst[i] = src[i];
    for (; i < n; ++i) dst[i] = '\0';
    return dst;
}

char* strcat(char* dst, const char* src) {
    char* p = dst;
    while (*p) ++p;
    while ((*p++ = *src++) != '\0') {}
    return dst;
}

char* strncat(char* dst, const char* src, size_t n) {
    char* p = dst;
    while (*p) ++p;
    size_t i = 0;
    while (i < n && src[i] != '\0') { p[i] = src[i]; ++i; }
    p[i] = '\0';
    return dst;
}

char* strrchr(const char* s, int c) {
    const char* last = nullptr;
    for (;; ++s) {
        if (*s == static_cast<char>(c)) last = s;
        if (*s == '\0') break;
    }
    return const_cast<char*>(last);
}

char* strstr(const char* haystack, const char* needle) {
    if (!*needle) return const_cast<char*>(haystack);
    const size_t nlen = strlen(needle);
    for (; *haystack; ++haystack) {
        if (*haystack == *needle && strncmp(haystack, needle, nlen) == 0) {
            return const_cast<char*>(haystack);
        }
    }
    return nullptr;
}

char* strpbrk(const char* s, const char* accept) {
    for (; *s; ++s) {
        if (strchr(accept, *s)) return const_cast<char*>(s);
    }
    return nullptr;
}

size_t strspn(const char* s, const char* accept) {
    size_t n = 0;
    while (s[n] && strchr(accept, s[n])) ++n;
    return n;
}

size_t strcspn(const char* s, const char* reject) {
    size_t n = 0;
    while (s[n] && !strchr(reject, s[n])) ++n;
    return n;
}

char* strdup(const char* s) {
    const size_t n = strlen(s) + 1;
    auto* p = static_cast<char*>(malloc(n));
    if (p) memcpy(p, s, n);
    return p;
}

char* strndup(const char* s, size_t n) {
    const size_t len = strnlen(s, n);
    auto* p = static_cast<char*>(malloc(len + 1));
    if (p) { memcpy(p, s, len); p[len] = '\0'; }
    return p;
}

void* memchr(const void* s, int c, size_t n) {
    const auto* p = static_cast<const unsigned char*>(s);
    for (size_t i = 0; i < n; ++i) {
        if (p[i] == static_cast<unsigned char>(c)) return const_cast<unsigned char*>(p + i);
    }
    return nullptr;
}

char* strerror(int errnum) {
    switch (errnum) {
    case 0:            return const_cast<char*>("Success");
    case EPERM:        return const_cast<char*>("Operation not permitted");
    case ENOENT:       return const_cast<char*>("No such file or directory");
    case EINTR:        return const_cast<char*>("Interrupted system call");
    case EIO:          return const_cast<char*>("I/O error");
    case EBADF:        return const_cast<char*>("Bad file descriptor");
    case EAGAIN:       return const_cast<char*>("Resource temporarily unavailable");
    case ENOMEM:       return const_cast<char*>("Out of memory");
    case EACCES:       return const_cast<char*>("Permission denied");
    case EEXIST:       return const_cast<char*>("File exists");
    case ENOTDIR:      return const_cast<char*>("Not a directory");
    case EISDIR:       return const_cast<char*>("Is a directory");
    case EINVAL:       return const_cast<char*>("Invalid argument");
    case ENOSPC:       return const_cast<char*>("No space left on device");
    case EPIPE:        return const_cast<char*>("Broken pipe");
    case ECONNREFUSED: return const_cast<char*>("Connection refused");
    case ETIMEDOUT:    return const_cast<char*>("Connection timed out");
    default:           return const_cast<char*>("Unknown error");
    }
}

// Numeric conversions
unsigned long strtoul(const char* nptr, char** endptr, int base) {
    const char* s = nptr;
    while (isspace(static_cast<unsigned char>(*s))) ++s;
    bool neg = false;
    if (*s == '-') { neg = true; ++s; }
    else if (*s == '+') { ++s; }
    // A "0x" prefix without hex digits parses as the number 0 ending at the 'x'.
    const char* zero = nullptr;
    if (base == 0) {
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { base = 16; zero = s + 1; s += 2; }
        else if (s[0] == '0') { base = 8; }
        else { base = 10; }
    } else if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        zero = s + 1;
        s += 2;
    }
    unsigned long val = 0;
    const char* start = s;
    while (*s) {
        int d = -1;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (*s >= 'a' && *s <= 'z') d = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'Z') d = *s - 'A' + 10;
        if (d < 0 || d >= base) break;
        val = val * static_cast<unsigned long>(base) + static_cast<unsigned long>(d);
        ++s;
    }
    if (endptr) *endptr = const_cast<char*>((s == start) ? (zero ? zero : nptr) : s);
    return neg ? static_cast<unsigned long>(-static_cast<long>(val)) : val;
}

long strtol(const char* nptr, char** endptr, int base) {
    return static_cast<long>(strtoul(nptr, endptr, base));
}

long atol(const char* s) { return strtol(s, nullptr, 10); }

double strtod(const char* nptr, char** endptr) {
    const char* s = nptr;
    while (isspace(static_cast<unsigned char>(*s))) ++s;
    bool neg = false;
    if (*s == '-') { neg = true; ++s; }
    else if (*s == '+') { ++s; }
    const char* start = s;
    double val = 0.0;
    while (isdigit(static_cast<unsigned char>(*s))) {
        val = val * 10.0 + static_cast<double>(*s - '0');
        ++s;
    }
    if (*s == '.') {
        ++s;
        double scale = 0.1;
        while (isdigit(static_cast<unsigned char>(*s))) {
            val += static_cast<double>(*s - '0') * scale;
            scale *= 0.1;
            ++s;
        }
    }
    if (s != start && (*s == 'e' || *s == 'E')) {
        const char* es = s + 1;
        bool eneg = false;
        if (*es == '-') { eneg = true; ++es; }
        else if (*es == '+') { ++es; }
        if (isdigit(static_cast<unsigned char>(*es))) {
            int exp = 0;
            while (isdigit(static_cast<unsigned char>(*es))) {
                exp = exp * 10 + (*es - '0');
                ++es;
            }
            s = es;
            val *= pow(10.0, eneg ? -exp : exp);
        }
    }
    if (endptr) *endptr = const_cast<char*>((s == start) ? nptr : s);
    return neg ? -val : val;
}

float strtof(const char* nptr, char** endptr) { return static_cast<float>(strtod(nptr, endptr)); }
double atof(const char* s) { return strtod(s, nullptr); }

// PRNG & bsearch & atexit
static uint32_t g_rand_state = 1u;
void srand(unsigned int seed) { g_rand_state = seed ? seed : 1u; }
int rand(void) {
    g_rand_state = g_rand_state * 1103515245u + 12345u;
    return static_cast<int>((g_rand_state >> 16) & 0x7FFFu);
}

void* bsearch(const void* key, const void* base, size_t nmemb, size_t size,
              int (*compar)(const void*, const void*)) {
    size_t lo = 0, hi = nmemb;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const void* elem = static_cast<const char*>(base) + mid * size;
        const int cmp = compar(key, elem);
        if (cmp == 0) return const_cast<void*>(elem);
        if (cmp < 0) hi = mid;
        else lo = mid + 1;
    }
    return nullptr;
}

int atexit(void (*/*func*/)(void)) { return 0; }

// Time & clock
static int g_dev_time_fd = -1;

static uint64_t parse_kv_u64(const char* buf, const char* key) {
    const char* p = buf;
    if (key && key[0]) {
        const char* found = strstr(buf, key);
        if (found) p = found + strlen(key);
    }
    while (*p && (*p < '0' || *p > '9')) ++p;
    uint64_t val = 0;
    while (*p >= '0' && *p <= '9') {
        val = val * 10ULL + static_cast<uint64_t>(*p - '0');
        ++p;
    }
    return val;
}

static uint64_t read_kv_u64_path(const char* path, const char* key) {
    char buf[96]{};
    const ssize_t n = readfile(AT_FDCWD, path, buf, sizeof(buf) - 1, 0);
    if (n <= 0) return 0;
    buf[n] = '\0';
    return parse_kv_u64(buf, key);
}

static uint64_t read_dev_time_us() {
    if (g_dev_time_fd < 0) {
        g_dev_time_fd = open("/dev/time", O_RDONLY);
    }
    char buf[96]{};
    ssize_t n = (g_dev_time_fd >= 0) ? pread(g_dev_time_fd, buf, sizeof(buf) - 1, 0) : -1;
    if (n <= 0) {
        if (g_dev_time_fd >= 0) {
            close(g_dev_time_fd);
            g_dev_time_fd = -1;
        }
        g_dev_time_fd = open("/dev/time", O_RDONLY);
        if (g_dev_time_fd < 0) return 0;
        n = pread(g_dev_time_fd, buf, sizeof(buf) - 1, 0);
        if (n <= 0) return 0;
    }
    buf[n] = '\0';
    return parse_kv_u64(buf, "us=");
}

int clock_gettime(clockid_t clk_id, struct timespec* tp) {
    if (!tp) { errno = EINVAL; return -1; }
    const uint64_t us = read_dev_time_us();
    uint32_t rem_us = 0u;
    const uint64_t up_sec = abi::divmod_u64_u32(us, 1000000u, &rem_us);
    if (clk_id == CLOCK_REALTIME) {
        const uint64_t sec = read_kv_u64_path("/dev/rtc", "epoch=");
        tp->tv_sec = static_cast<time_t>(sec ? sec : up_sec);
        tp->tv_nsec = static_cast<long>(rem_us) * 1000L;
        return 0;
    }
    tp->tv_sec = static_cast<time_t>(up_sec);
    tp->tv_nsec = static_cast<long>(rem_us) * 1000L;
    return 0;
}

int gettimeofday(struct timeval* tv, struct timezone* tz) {
    if (tv) {
        struct timespec ts{};
        clock_gettime(CLOCK_MONOTONIC, &ts);
        tv->tv_sec = ts.tv_sec;
        tv->tv_usec = static_cast<suseconds_t>(ts.tv_nsec / 1000L);
    }
    if (tz) { tz->tz_minuteswest = 0; tz->tz_dsttime = 0; }
    return 0;
}

time_t time(time_t* tloc) {
    struct timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    if (tloc) *tloc = ts.tv_sec;
    return ts.tv_sec;
}

int nanosleep(const struct timespec* req, struct timespec* rem) {
    if (!req) return -1;
    const uint64_t us = static_cast<uint64_t>(req->tv_sec) * 1000000ULL +
                        static_cast<uint64_t>(req->tv_nsec) / 1000ULL;
    if (us > 0) usleep(static_cast<uint32_t>(us > 0xFFFFFFFFULL ? 0xFFFFFFFFu : us));
    if (rem) { rem->tv_sec = 0; rem->tv_nsec = 0; }
    return 0;
}

// POSIX misc
int select(int nfds, fd_set* readfds, fd_set* writefds, fd_set* /*exceptfds*/, struct timeval* timeout) {
    struct pollfd pfds[FD_SETSIZE]{};
    int count = 0;
    const int limit = (nfds > FD_SETSIZE) ? FD_SETSIZE : nfds;
    for (int fd = 0; fd < limit; ++fd) {
        int16_t ev = 0;
        if (readfds && FD_ISSET(fd, readfds))   ev |= POLLIN;
        if (writefds && FD_ISSET(fd, writefds)) ev |= POLLOUT;
        if (ev) { pfds[count].fd = fd; pfds[count].events = ev; pfds[count].revents = 0; ++count; }
    }
    const int ms = timeout ? static_cast<int>(timeout->tv_sec * 1000 + timeout->tv_usec / 1000) : -1;
    const int rc = poll(pfds, static_cast<uint32_t>(count), ms);
    if (readfds)  FD_ZERO(readfds);
    if (writefds) FD_ZERO(writefds);
    if (rc <= 0) return rc;
    int ready = 0;
    for (int i = 0; i < count; ++i) {
        if (readfds && (pfds[i].revents & POLLIN))   { FD_SET(pfds[i].fd, readfds); ++ready; }
        if (writefds && (pfds[i].revents & POLLOUT)) { FD_SET(pfds[i].fd, writefds); ++ready; }
    }
    return ready;
}

int fcntl(int /*fd*/, int cmd, ...) {
    if (cmd == F_GETFL || cmd == F_GETFD) return 0;
    return 0;
}

int ioctl(int /*fd*/, unsigned long /*request*/, ...) { return 0; }
int isatty(int fd) { return (fd >= 0 && fd <= 2) ? 1 : 0; }
int dup(int oldfd) { return oldfd; }
int rmdir(const char* path) { return unlink(path); }
uid_t getuid(void) { return 0; }
uid_t geteuid(void) { return 0; }
gid_t getgid(void) { return 0; }

int access(const char* path, int /*mode*/) {
    struct stat st{};
    return stat(path, &st);
}

int gethostname(char* name, size_t len) {
    if (!name || len == 0) return -1;
    strncpy(name, "krnl", len - 1);
    name[len - 1] = '\0';
    return 0;
}

// Byte order & inet helpers
uint16_t htons(uint16_t v) {
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
    return v;
#else
    return static_cast<uint16_t>((v >> 8) | (v << 8));
#endif
}
uint16_t ntohs(uint16_t v) { return htons(v); }
uint32_t htonl(uint32_t v) {
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
    return v;
#else
    return ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
           ((v & 0x00FF0000u) >> 8)  | ((v & 0xFF000000u) >> 24);
#endif
}
uint32_t ntohl(uint32_t v) { return htonl(v); }

int inet_aton(const char* cp, struct in_addr* inp) {
    if (!cp) return 0;
    uint32_t parts[4]{};
    const char* p = cp;
    for (int i = 0; i < 4; ++i) {
        if (!isdigit(static_cast<unsigned char>(*p))) return 0;
        uint32_t v = 0;
        while (isdigit(static_cast<unsigned char>(*p))) { v = v * 10u + static_cast<uint32_t>(*p++ - '0'); }
        if (v > 255u) return 0;
        parts[i] = v;
        if (i < 3) { if (*p++ != '.') return 0; }
    }
    if (*p != '\0') return 0;
    const uint32_t host = (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
    if (inp) inp->s_addr = htonl(host);
    return 1;
}

in_addr_t inet_addr(const char* cp) {
    struct in_addr a{};
    return inet_aton(cp, &a) ? a.s_addr : INADDR_NONE;
}

char* inet_ntoa(struct in_addr in) {
    static char buf[20];
    const uint32_t h = ntohl(in.s_addr);
    snprintf(buf, sizeof(buf), "%u.%u.%u.%u", (h >> 24) & 0xFFu, (h >> 16) & 0xFFu,
             (h >> 8) & 0xFFu, h & 0xFFu);
    return buf;
}

int inet_pton(int af, const char* src, void* dst) {
    if (af != AF_INET || !src || !dst) return 0;
    return inet_aton(src, static_cast<struct in_addr*>(dst));
}

const char* inet_ntop(int af, const void* src, char* dst, socklen_t size) {
    if (af != AF_INET || !src || !dst || size < 16) return nullptr;
    const char* s = inet_ntoa(*static_cast<const struct in_addr*>(src));
    strncpy(dst, s, size - 1);
    dst[size - 1] = '\0';
    return dst;
}

struct hostent* gethostbyname(const char* name) {
    static struct hostent he{};
    static char hname[64]{};
    static uint32_t addr_be = 0;
    static char* addr_list[2]{ reinterpret_cast<char*>(&addr_be), nullptr };
    static char* aliases[1]{ nullptr };
    if (!name) return nullptr;
    struct in_addr ia{};
    if (inet_aton(name, &ia)) {
        addr_be = ia.s_addr;
    } else if (strcmp(name, "localhost") == 0 || strcmp(name, "krnl") == 0) {
        addr_be = htonl(0x7F000001u);
    } else if (dns_resolve(name, &addr_be) != 0) {
        return nullptr;
    }
    strncpy(hname, name, sizeof(hname) - 1);
    hname[sizeof(hname) - 1] = '\0';
    he.h_name = hname;
    he.h_aliases = aliases;
    he.h_addrtype = AF_INET;
    he.h_length = 4;
    he.h_addr_list = addr_list;
    return &he;
}

struct hostent* gethostbyaddr(const void* /*addr*/, socklen_t /*len*/, int /*type*/) { return nullptr; }

int getifaddrs(struct ifaddrs** ifap) {
    if (ifap) *ifap = nullptr;
    return -1;
}
void freeifaddrs(struct ifaddrs* /*ifa*/) {}

// Signals & termios
sighandler_t signal(int /*signum*/, sighandler_t /*handler*/) { return SIG_DFL; }
int raise(int /*sig*/) { return 0; }
int tcgetattr(int /*fd*/, struct termios* t) { if (t) memset(t, 0, sizeof(*t)); return 0; }
int tcsetattr(int /*fd*/, int /*opt*/, const struct termios* /*t*/) { return 0; }

// Non-local jump (setjmp / longjmp)
#if defined(__x86_64__)
__attribute__((naked)) int setjmp(jmp_buf /*env*/) {
    __asm__ volatile(
        "movq %%rbx, 0(%%rdi)\n"
        "movq %%rbp, 8(%%rdi)\n"
        "movq %%r12, 16(%%rdi)\n"
        "movq %%r13, 24(%%rdi)\n"
        "movq %%r14, 32(%%rdi)\n"
        "movq %%r15, 40(%%rdi)\n"
        "leaq 8(%%rsp), %%rax\n"
        "movq %%rax, 48(%%rdi)\n"
        "movq 0(%%rsp), %%rax\n"
        "movq %%rax, 56(%%rdi)\n"
        "xorl %%eax, %%eax\n"
        "ret\n" ::: "memory");
}

__attribute__((naked)) void longjmp(jmp_buf /*env*/, int /*val*/) {
    __asm__ volatile(
        "movl %%esi, %%eax\n"
        "testl %%eax, %%eax\n"
        "jnz 1f\n"
        "incl %%eax\n"
        "1:\n"
        "movq 0(%%rdi), %%rbx\n"
        "movq 8(%%rdi), %%rbp\n"
        "movq 16(%%rdi), %%r12\n"
        "movq 24(%%rdi), %%r13\n"
        "movq 32(%%rdi), %%r14\n"
        "movq 40(%%rdi), %%r15\n"
        "movq 48(%%rdi), %%rsp\n"
        "jmp *56(%%rdi)\n" ::: "memory");
}
#elif defined(__aarch64__)
// Save the AAPCS64 nonvolatile registers, including the low 64 bits of v8-v15.
__attribute__((naked)) int setjmp(jmp_buf /*env*/) {
    __asm__ volatile(R"(
        stp x19, x20, [x0, #0]
        stp x21, x22, [x0, #16]
        stp x23, x24, [x0, #32]
        stp x25, x26, [x0, #48]
        stp x27, x28, [x0, #64]
        stp x29, x30, [x0, #80]
        stp d8,  d9,  [x0, #96]
        stp d10, d11, [x0, #112]
        stp d12, d13, [x0, #128]
        stp d14, d15, [x0, #144]
        mov x2, sp
        str x2, [x0, #160]
        mov w0, wzr
        ret
    )");
}

__attribute__((naked)) void longjmp(jmp_buf /*env*/, int /*val*/) {
    __asm__ volatile(R"(
        ldp x19, x20, [x0, #0]
        ldp x21, x22, [x0, #16]
        ldp x23, x24, [x0, #32]
        ldp x25, x26, [x0, #48]
        ldp x27, x28, [x0, #64]
        ldp x29, x30, [x0, #80]
        ldp d8,  d9,  [x0, #96]
        ldp d10, d11, [x0, #112]
        ldp d12, d13, [x0, #128]
        ldp d14, d15, [x0, #144]
        ldr x2, [x0, #160]
        mov sp, x2
        cmp w1, #0
        csinc w0, w1, wzr, ne
        ret
    )");
}
#elif defined(__riscv) && __riscv_xlen == 64
// krnl user space uses the RV64 LP64D ABI.
__attribute__((naked)) int setjmp(jmp_buf /*env*/) {
    __asm__ volatile(R"(
        sd ra,     0(a0)
        sd sp,     8(a0)
        sd s0,    16(a0)
        sd s1,    24(a0)
        sd s2,    32(a0)
        sd s3,    40(a0)
        sd s4,    48(a0)
        sd s5,    56(a0)
        sd s6,    64(a0)
        sd s7,    72(a0)
        sd s8,    80(a0)
        sd s9,    88(a0)
        sd s10,   96(a0)
        sd s11,  104(a0)
        fsd fs0, 112(a0)
        fsd fs1, 120(a0)
        fsd fs2, 128(a0)
        fsd fs3, 136(a0)
        fsd fs4, 144(a0)
        fsd fs5, 152(a0)
        fsd fs6, 160(a0)
        fsd fs7, 168(a0)
        fsd fs8, 176(a0)
        fsd fs9, 184(a0)
        fsd fs10,192(a0)
        fsd fs11,200(a0)
        li a0, 0
        ret
    )");
}

__attribute__((naked)) void longjmp(jmp_buf /*env*/, int /*val*/) {
    __asm__ volatile(R"(
        ld ra,     0(a0)
        ld sp,     8(a0)
        ld s0,    16(a0)
        ld s1,    24(a0)
        ld s2,    32(a0)
        ld s3,    40(a0)
        ld s4,    48(a0)
        ld s5,    56(a0)
        ld s6,    64(a0)
        ld s7,    72(a0)
        ld s8,    80(a0)
        ld s9,    88(a0)
        ld s10,   96(a0)
        ld s11,  104(a0)
        fld fs0, 112(a0)
        fld fs1, 120(a0)
        fld fs2, 128(a0)
        fld fs3, 136(a0)
        fld fs4, 144(a0)
        fld fs5, 152(a0)
        fld fs6, 160(a0)
        fld fs7, 168(a0)
        fld fs8, 176(a0)
        fld fs9, 184(a0)
        fld fs10,192(a0)
        fld fs11,200(a0)
        seqz a0, a1
        addw a0, a0, a1
        ret
    )");
}
#else
int setjmp(jmp_buf /*env*/) { return 0; }
void longjmp(jmp_buf /*env*/, int /*val*/) { _exit(1); }
#endif

} // extern "C"
