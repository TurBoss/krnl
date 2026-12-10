#include "libc/unistd.h"
#include "libc/fcntl.h"
#include "libc/sys/wait.h"
#include "libc/string.h"
#include "libc/stdlib.h"
#include "libc/stdio.h"
#include "../common/ring_client.h"

extern "C" int main(void);

namespace {

abi::IoRing g_ring;
bool g_ring_ready = false;
pid_t g_pid = 0;

abi::IoRing& libc_ring() {
    if (!g_ring_ready) {
        usr::ring_init(g_ring);
        g_ring_ready = true;
    }
    return g_ring;
}

// Simple freestanding free-list heap allocator over kMap.
struct HeapBlk {
    size_t size;
    bool used;
    HeapBlk* next;
};

HeapBlk* g_heap_head = nullptr;

HeapBlk* grow_heap(size_t need) {
    const size_t total = (need + sizeof(HeapBlk) + 4095u) & ~static_cast<size_t>(4095u);
    uint64_t va = 0;
    abi::Sqe mp = usr::make_sqe(abi::OpCode::kMap, 0, 0, static_cast<uint32_t>(total),
                                abi::kProtRead | abi::kProtWrite, 1);
    mp.aux[0] = reinterpret_cast<uintptr_t>(&va);
    if (usr::ring_call(libc_ring(), mp) != 0 || va == 0) return nullptr;
    auto* blk = reinterpret_cast<HeapBlk*>(static_cast<uintptr_t>(va));
    blk->size = total - sizeof(HeapBlk);
    blk->used = false;
    blk->next = g_heap_head;
    g_heap_head = blk;
    return blk;
}

} // namespace

extern "C" {

[[gnu::section(".text.user_entry")]] void _start(uintptr_t task_id) {
    g_pid = static_cast<pid_t>(task_id & 0xFFFFu);
    usr::ring_init(g_ring);
    g_ring_ready = true;
    const int rc = main();
    _exit(rc);
}

size_t strlen(const char* s) {
    size_t n = 0;
    while (s[n] != '\0') ++n;
    return n;
}

int strcmp(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return static_cast<int>(static_cast<unsigned char>(*a)) -
           static_cast<int>(static_cast<unsigned char>(*b));
}

int strncmp(const char* a, const char* b, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        if (a[i] != b[i] || a[i] == '\0') {
            return static_cast<int>(static_cast<unsigned char>(a[i])) -
                   static_cast<int>(static_cast<unsigned char>(b[i]));
        }
    }
    return 0;
}

char* strcpy(char* dst, const char* src) {
    char* d = dst;
    while ((*d++ = *src++) != '\0') {}
    return dst;
}

void* memcpy(void* dst, const void* src, size_t n) {
    auto* d = static_cast<uint8_t*>(dst);
    const auto* s = static_cast<const uint8_t*>(src);
    for (size_t i = 0; i < n; ++i) d[i] = s[i];
    return dst;
}

void* memset(void* dst, int c, size_t n) {
    auto* d = static_cast<uint8_t*>(dst);
    for (size_t i = 0; i < n; ++i) d[i] = static_cast<uint8_t>(c);
    return dst;
}

int open(const char* path, int flags) {
    uint32_t kf = 0;
    if (flags & O_RDONLY) kf |= abi::kOpenRead;
    if (flags & O_WRONLY) kf |= abi::kOpenWrite;
    if (flags & O_CREAT)  kf |= abi::kOpenCreate;
    if (flags & O_APPEND) kf |= abi::kOpenAppend;
    int32_t r = abi::kErrAgain;
    while (r == abi::kErrAgain) {
        r = usr::p9_open(libc_ring(), path, kf);
    }
    return static_cast<int>(r);
}

ssize_t read(int fd, void* buf, size_t count) {
    int32_t r = abi::kErrAgain;
    while (r == abi::kErrAgain) {
        r = usr::p9_read(libc_ring(), fd, buf, count);
    }
    return static_cast<ssize_t>(r);
}

ssize_t write(int fd, const void* buf, size_t count) {
    int32_t r = abi::kErrAgain;
    while (r == abi::kErrAgain) {
        r = usr::ring_call(libc_ring(), usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(fd),
                                                      reinterpret_cast<uintptr_t>(buf),
                                                      static_cast<uint32_t>(count), 0, 2));
    }
    return static_cast<ssize_t>(r);
}

int close(int fd) {
    return static_cast<int>(usr::ring_call(libc_ring(), usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 3)));
}

int pipe(int fds[2]) {
    int32_t p[2] = {-1, -1};
    const int32_t r = usr::ring_call(libc_ring(), usr::make_sqe(abi::OpCode::kPipe, 0,
                                                                reinterpret_cast<uintptr_t>(p),
                                                                sizeof(p), 0, 4));
    if (r == 0) {
        fds[0] = p[0];
        fds[1] = p[1];
    }
    return static_cast<int>(r);
}

pid_t fork(void) {
    return static_cast<pid_t>(usr::ring_call(libc_ring(), usr::make_sqe(abi::OpCode::kFork, 0, 0, 0, 0, 5)));
}

pid_t getpid(void) {
    return g_pid;
}

pid_t waitpid(pid_t pid, int* status, int /*options*/) {
    int32_t rc = abi::kErrAgain;
    while (rc == abi::kErrAgain) {
        rc = usr::ring_call(libc_ring(), usr::make_sqe(abi::OpCode::kWait, static_cast<uint32_t>(pid), 0, 0, 0, 6));
    }
    if (rc < 0) return -1;
    if (status) *status = static_cast<int>(rc);
    return pid;
}

void _exit(int status) {
    usr::ring_call(libc_ring(), usr::make_sqe(abi::OpCode::kExit, 0, 0, static_cast<uint32_t>(status), 0, 7));
    for (;;) {}
}

void exit(int status) {
    _exit(status);
}

void* malloc(size_t size) {
    if (size == 0) return nullptr;
    size = (size + 15u) & ~static_cast<size_t>(15u);
    for (HeapBlk* b = g_heap_head; b != nullptr; b = b->next) {
        if (!b->used && b->size >= size) {
            if (b->size >= size + sizeof(HeapBlk) + 16u) {
                auto* split = reinterpret_cast<HeapBlk*>(reinterpret_cast<uint8_t*>(b + 1) + size);
                split->size = b->size - size - sizeof(HeapBlk);
                split->used = false;
                split->next = b->next;
                b->size = size;
                b->next = split;
            }
            b->used = true;
            return b + 1;
        }
    }
    HeapBlk* nb = grow_heap(size);
    if (!nb) return nullptr;
    nb->used = true;
    return nb + 1;
}

void* calloc(size_t nmemb, size_t size) {
    const size_t total = nmemb * size;
    void* p = malloc(total);
    if (p) memset(p, 0, total);
    return p;
}

void* realloc(void* ptr, size_t size) {
    if (!ptr) return malloc(size);
    if (size == 0) { free(ptr); return nullptr; }
    auto* b = reinterpret_cast<HeapBlk*>(ptr) - 1;
    if (b->size >= size) return ptr;
    void* np = malloc(size);
    if (!np) return nullptr;
    memcpy(np, ptr, b->size);
    free(ptr);
    return np;
}

void free(void* ptr) {
    if (!ptr) return;
    auto* b = reinterpret_cast<HeapBlk*>(ptr) - 1;
    b->used = false;
}

int atoi(const char* s) {
    bool neg = false;
    while (*s == ' ') ++s;
    if (*s == '-') { neg = true; ++s; }
    int v = 0;
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); ++s; }
    return neg ? -v : v;
}

int vsnprintf(char* buf, size_t cap, const char* fmt, va_list ap) {
    size_t pos = 0;
    auto emit = [&](char c) {
        if (cap > 0 && pos + 1 < cap) buf[pos] = c;
        ++pos;
    };
    auto emit_str = [&](const char* s) {
        if (!s) s = "(null)";
        while (*s) emit(*s++);
    };
    auto emit_u = [&](uint32_t v, uint32_t base) {
        static constexpr char kDig[] = "0123456789abcdef";
        char tmp[16];
        size_t n = 0;
        if (v == 0) { emit('0'); return; }
        while (v > 0) {
            tmp[n++] = kDig[v % base];
            v /= base;
        }
        while (n > 0) emit(tmp[--n]);
    };
    for (size_t i = 0; fmt[i] != '\0'; ++i) {
        if (fmt[i] != '%') {
            emit(fmt[i]);
            continue;
        }
        ++i;
        if (fmt[i] == '\0') break;
        if (fmt[i] == 's') {
            emit_str(va_arg(ap, const char*));
        } else if (fmt[i] == 'd') {
            int v = va_arg(ap, int);
            if (v < 0) { emit('-'); emit_u(static_cast<uint32_t>(-v), 10); }
            else emit_u(static_cast<uint32_t>(v), 10);
        } else if (fmt[i] == 'u') {
            emit_u(va_arg(ap, uint32_t), 10);
        } else if (fmt[i] == 'x') {
            emit_u(va_arg(ap, uint32_t), 16);
        } else if (fmt[i] == '%') {
            emit('%');
        }
    }
    if (cap > 0) buf[(pos < cap) ? pos : (cap - 1)] = '\0';
    return static_cast<int>(pos);
}

int snprintf(char* buf, size_t cap, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
    return n;
}

int puts(const char* s) {
    const size_t n = strlen(s);
    write(1, s, n);
    const char nl = '\n';
    write(1, &nl, 1);
    return static_cast<int>(n + 1);
}

} // extern "C"
