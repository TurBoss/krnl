#include "libc/unistd.h"
#include "libc/fcntl.h"
#include "libc/sys/wait.h"
#include "libc/sys/stat.h"
#include "libc/sys/socket.h"
#include "libc/dirent.h"
#include "libc/string.h"
#include "libc/stdlib.h"
#include "libc/stdio.h"
#include "abi/endian.h"
#include "../common/ring_client.h"

extern "C" int main(void);

namespace {

abi::IoRing g_ring;
bool g_ring_ready = false;
pid_t g_pid = 0;
uint32_t g_shm_id = 0;
char* g_shm_buf = nullptr;

abi::IoRing& libc_ring() {
    if (!g_ring_ready) {
        usr::ring_init(g_ring);
        g_ring_ready = true;
    }
    return g_ring;
}

bool ensure_libc_shm() {
    if (g_shm_id != 0 && g_shm_buf != nullptr) return true;
    const int32_t sid = usr::ring_call(libc_ring(), usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, 4096, 0, 9));
    if (sid <= 0) return false;
#if __SIZEOF_POINTER__ == 8
    const uintptr_t va = 0x0000001000180000ULL;
#else
    const uintptr_t va = 0x10180000U;
#endif
    if (usr::ring_call(libc_ring(), usr::make_sqe(abi::OpCode::kShmMap, static_cast<uint32_t>(sid), va, 4096, 0, 10)) != 0) {
        return false;
    }
    g_shm_id = static_cast<uint32_t>(sid);
    g_shm_buf = reinterpret_cast<char*>(va);
    return true;
}

struct SockSlot {
    bool used;
    bool is_udp;
    char conn_id;
    int  data_fd;
};
constexpr int kSockFdBase = 100;
constexpr int kMaxSocks = 8;
SockSlot g_socks[kMaxSocks];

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
    if (flags & O_TRUNC)  kf |= abi::kOpenTrunc;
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
    if (r == abi::kErrInval && count > 0 && ensure_libc_shm()) {
        const size_t n = (count > 4095u) ? 4095u : count;
        g_shm_buf[0] = '\0';
        abi::Sqe sq = usr::make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(fd), 0, static_cast<uint32_t>(n), 0, 2);
        sq.flags = abi::kSqeFlagShm;
        sq.aux[0] = g_shm_id;
        sq.offset = 0;
        r = abi::kErrAgain;
        while (r == abi::kErrAgain) r = usr::ring_call(libc_ring(), sq);
        if (r > 0) {
            const size_t cp = (static_cast<size_t>(r) < n) ? static_cast<size_t>(r) : n;
            memcpy(buf, g_shm_buf, cp);
        }
    }
    return static_cast<ssize_t>(r);
}

ssize_t write(int fd, const void* buf, size_t count) {
    if (count > 0 && count <= 4096u && ensure_libc_shm()) {
        memcpy(g_shm_buf, buf, count);
        abi::Sqe sq = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(fd), 0, static_cast<uint32_t>(count), 0, 2);
        sq.flags = abi::kSqeFlagShm;
        sq.aux[0] = g_shm_id;
        sq.offset = 0;
        int32_t r = abi::kErrAgain;
        while (r == abi::kErrAgain) r = usr::ring_call(libc_ring(), sq);
        if (r >= 0) return static_cast<ssize_t>(r);
    }
    int32_t r = abi::kErrAgain;
    while (r == abi::kErrAgain) {
        r = usr::ring_call(libc_ring(), usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(fd),
                                                      reinterpret_cast<uintptr_t>(buf),
                                                      static_cast<uint32_t>(count), 0, 2));
    }
    return static_cast<ssize_t>(r);
}

int close(int fd) {
    if (fd >= kSockFdBase && fd < kSockFdBase + kMaxSocks) {
        SockSlot& s = g_socks[fd - kSockFdBase];
        if (!s.used) return -1;
        if (s.data_fd >= 0) close(s.data_fd);
        s.used = false;
        s.data_fd = -1;
        return 0;
    }
    return static_cast<int>(usr::ring_call(libc_ring(), usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 3)));
}

int stat(const char* path, struct stat* st) {
    if (!path || !st) return -1;
    abi::StatInfo ki{};
    abi::Sqe sq = usr::make_sqe(abi::OpCode::kStat, 0, reinterpret_cast<uintptr_t>(path),
                                static_cast<uint32_t>(strlen(path)), 0, 11);
    sq.aux[0] = reinterpret_cast<uintptr_t>(&ki);
    int32_t r = abi::kErrAgain;
    while (r == abi::kErrAgain) r = usr::ring_call(libc_ring(), sq);
    if (r < 0) return -1;
    st->st_ino = ki.inode;
    st->st_mode = (ki.kind == 2u) ? (S_IFDIR | 0755u) : (S_IFREG | 0644u);
    st->st_size = ki.size;
    st->st_blocks = ki.blocks;
    return 0;
}

int mkdir(const char* path, uint32_t /*mode*/) {
    if (!path) return -1;
    abi::Sqe sq = usr::make_sqe(abi::OpCode::kMkdir, 0, reinterpret_cast<uintptr_t>(path),
                                static_cast<uint32_t>(strlen(path)), 0, 12);
    int32_t r = abi::kErrAgain;
    while (r == abi::kErrAgain) r = usr::ring_call(libc_ring(), sq);
    return (r == 0) ? 0 : -1;
}

int unlink(const char* path) {
    if (!path) return -1;
    abi::Sqe sq = usr::make_sqe(abi::OpCode::kUnlink, 0, reinterpret_cast<uintptr_t>(path),
                                static_cast<uint32_t>(strlen(path)), 0, 13);
    int32_t r = abi::kErrAgain;
    while (r == abi::kErrAgain) r = usr::ring_call(libc_ring(), sq);
    return (r == 0) ? 0 : -1;
}

int rename(const char* oldpath, const char* newpath) {
    if (!oldpath || !newpath) return -1;
    abi::Sqe sq = usr::make_sqe(abi::OpCode::kRename, 0, reinterpret_cast<uintptr_t>(oldpath),
                                static_cast<uint32_t>(strlen(oldpath)), 0, 14);
    sq.aux[0] = reinterpret_cast<uintptr_t>(newpath);
    sq.aux[1] = strlen(newpath);
    int32_t r = abi::kErrAgain;
    while (r == abi::kErrAgain) r = usr::ring_call(libc_ring(), sq);
    return (r == 0) ? 0 : -1;
}

struct krnl_dir {
    char buf[512];
    size_t len;
    size_t pos;
    struct dirent ent;
};

DIR* opendir(const char* path) {
    const int fd = open(path, O_RDONLY);
    if (fd < 0) return nullptr;
    auto* d = static_cast<krnl_dir*>(calloc(1, sizeof(krnl_dir)));
    if (!d) { close(fd); return nullptr; }
    const ssize_t n = read(fd, d->buf, sizeof(d->buf) - 1);
    close(fd);
    if (n > 0) {
        d->len = static_cast<size_t>(n);
        d->buf[d->len] = '\0';
    }
    return d;
}

struct dirent* readdir(DIR* d) {
    if (!d) return nullptr;
    while (d->pos < d->len && (d->buf[d->pos] == ' ' || d->buf[d->pos] == '\n' || d->buf[d->pos] == '\r')) {
        ++d->pos;
    }
    if (d->pos >= d->len || d->buf[d->pos] == '\0') return nullptr;
    size_t k = 0;
    while (d->pos < d->len && d->buf[d->pos] != ' ' && d->buf[d->pos] != '\n' &&
           d->buf[d->pos] != '\r' && d->buf[d->pos] != '\0') {
        if (k + 1 < sizeof(d->ent.d_name)) d->ent.d_name[k++] = d->buf[d->pos];
        ++d->pos;
    }
    d->ent.d_name[k] = '\0';
    return &d->ent;
}

int closedir(DIR* d) {
    if (!d) return -1;
    free(d);
    return 0;
}

int socket(int domain, int type, int /*protocol*/) {
    if (domain != AF_INET || (type != SOCK_STREAM && type != SOCK_DGRAM)) return -1;
    int slot = -1;
    for (int i = 0; i < kMaxSocks; ++i) {
        if (!g_socks[i].used) { slot = i; break; }
    }
    if (slot < 0) return -1;
    const char* clone_path = (type == SOCK_DGRAM) ? "/net/udp/clone" : "/net/tcp/clone";
    const int cfd = open(clone_path, O_RDONLY);
    if (cfd < 0) return -1;
    char idbuf[8]{};
    const ssize_t n = read(cfd, idbuf, sizeof(idbuf) - 1);
    close(cfd);
    if (n <= 0 || idbuf[0] < '0' || idbuf[0] > '9') return -1;
    g_socks[slot].used = true;
    g_socks[slot].is_udp = (type == SOCK_DGRAM);
    g_socks[slot].conn_id = idbuf[0];
    g_socks[slot].data_fd = -1;
    return kSockFdBase + slot;
}

int connect(int sockfd, const struct sockaddr* addr, uint32_t addrlen) {
    if (sockfd < kSockFdBase || sockfd >= kSockFdBase + kMaxSocks || !addr || addrlen < sizeof(sockaddr_in)) return -1;
    SockSlot& s = g_socks[sockfd - kSockFdBase];
    if (!s.used) return -1;
    const auto* sin = reinterpret_cast<const sockaddr_in*>(addr);
    const uint32_t ip = abi::be32_to_cpu(sin->sin_addr.s_addr);
    const uint16_t port = abi::be16_to_cpu(sin->sin_port);
    char ctl_path[32];
    snprintf(ctl_path, sizeof(ctl_path), "/net/%s/%c/ctl", s.is_udp ? "udp" : "tcp", s.conn_id);
    char cmd[48];
    snprintf(cmd, sizeof(cmd), "connect %u.%u.%u.%u!%u",
             (ip >> 24) & 0xFFu, (ip >> 16) & 0xFFu, (ip >> 8) & 0xFFu, ip & 0xFFu,
             static_cast<uint32_t>(port));
    const int ctl_fd = open(ctl_path, O_WRONLY);
    if (ctl_fd < 0) return -1;
    const ssize_t wr = write(ctl_fd, cmd, strlen(cmd));
    close(ctl_fd);
    if (wr < 0) return -1;
    char data_path[32];
    snprintf(data_path, sizeof(data_path), "/net/%s/%c/data", s.is_udp ? "udp" : "tcp", s.conn_id);
    s.data_fd = open(data_path, O_RDWR);
    return (s.data_fd >= 0) ? 0 : -1;
}

ssize_t send(int sockfd, const void* buf, size_t len, int /*flags*/) {
    if (sockfd < kSockFdBase || sockfd >= kSockFdBase + kMaxSocks) return -1;
    SockSlot& s = g_socks[sockfd - kSockFdBase];
    if (!s.used || s.data_fd < 0) return -1;
    return write(s.data_fd, buf, len);
}

ssize_t recv(int sockfd, void* buf, size_t len, int /*flags*/) {
    if (sockfd < kSockFdBase || sockfd >= kSockFdBase + kMaxSocks) return -1;
    SockSlot& s = g_socks[sockfd - kSockFdBase];
    if (!s.used || s.data_fd < 0) return -1;
    return read(s.data_fd, buf, len);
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
        } else if (fmt[i] == 'c') {
            emit(static_cast<char>(va_arg(ap, int)));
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
