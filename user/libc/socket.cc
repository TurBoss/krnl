// BSD sockets and interface addresses over the /net file tree
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/sys/socket.h"
#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/ifaddrs.h"
#include "libc/net/if.h"
#include "libc/netinet/in.h"
#include "libc/poll.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"
#include "abi/endian.h"
#include "../common/ring_client.h"
#include "internal.h"

namespace {

using krnl_libc::ring;

struct Sock {
    bool used, udp, nonblock, connecting;
    uint32_t id; // of the TCP conversation
    enum : uint8_t { kIdle, kListening, kOpen } state; // what fd refers to: a TCP clone, listen or data file
    int fd; // the descriptor last used for it
    int error;
    sockaddr_in local, peer;
};

Sock* g_socks = nullptr;
int g_count = 0;

constexpr uint32_t kShmSize = 65536; // holds the largest IPv4 datagram
uint32_t g_shm = 0;
char* g_buf = nullptr;

bool shm() {
    if (g_buf) return true;
    const int32_t id = usr::ring_call(ring(), usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, kShmSize, 0, 0));
    if (id <= 0) return false;
    g_buf = reinterpret_cast<char*>(usr::shm_map(ring(), static_cast<uint32_t>(id), kShmSize));
    if (!g_buf) {
        usr::shm_unmap(ring(), static_cast<uint32_t>(id));
        return false;
    }
    g_shm = static_cast<uint32_t>(id);
    return true;
}

int fail(int e) {
    errno = e;
    return -1;
}

int fail_status(int32_t status) {
    switch (status) {
    case abi::kErrInval: return fail(EINVAL);
    case abi::kErrNoEnt: return fail(ENETUNREACH);
    case abi::kErrBadFd: return fail(EBADF);
    case abi::kErrPerm: return fail(EACCES);
    case abi::kErrNoMem: return fail(ENOBUFS);
    case abi::kErrAgain: return fail(EAGAIN);
    case abi::kErrReset: return fail(ECONNRESET);
    case abi::kErrExists: return fail(EADDRINUSE);
    case abi::kErrBusy: return fail(EISCONN);
    case abi::kErrTimedOut: return fail(ETIMEDOUT);
    default: return fail(EIO);
    }
}

Sock* sock_of(int fd) {
    const int i = krnl_libc::sock_index(fd);
    if (i >= 0 && i < g_count && g_socks[i].used) {
        g_socks[i].fd = fd;
        return &g_socks[i];
    }
    errno = EBADF;
    return nullptr;
}

int new_sock() {
    int i = 0;
    while (i < g_count && g_socks[i].used) ++i;
    if (i == g_count) {
        const int n = g_count ? 2 * g_count : 8;
        auto* bigger = static_cast<Sock*>(realloc(g_socks, static_cast<size_t>(n) * sizeof(Sock)));
        if (!bigger) return fail(ENOMEM);
        memset(bigger + g_count, 0, static_cast<size_t>(n - g_count) * sizeof(Sock));
        g_socks = bigger;
        g_count = n;
    }
    Sock& s = g_socks[i];
    memset(&s, 0, sizeof(s));
    s.used = true;
    s.fd = -1;
    s.local.sin_family = s.peer.sin_family = AF_INET;
    return i;
}

int drop_sock(int i, int fd, int e) {
    g_socks[i].used = false;
    if (fd >= 0) close(fd);
    return fail(e);
}

void close_fd(int& fd) {
    if (fd >= 0) close(fd);
    fd = -1;
}

// One transfer through the shared buffer; the server answers when it is done.
int32_t transfer(abi::OpCode op, int fd, size_t len) {
    abi::Sqe q = usr::make_sqe(op, static_cast<uint32_t>(fd), 0, static_cast<uint32_t>(len), 0, 0);
    q.flags = abi::kSqeFlagShm | abi::kSqeFlagWaitReply;
    q.aux[0] = g_shm;
    return usr::ring_call(ring(), q);
}

void pause(uint32_t round) {
    const bool sleep = round >= 16;
    usr::ring_call(ring(), usr::make_sqe(sleep ? abi::OpCode::kSleep : abi::OpCode::kYield, 0, 0, 0, sleep ? 10 : 0, 0));
}

int open_leaf(const Sock& s, const char* leaf, int flags) {
    char path[40];
    snprintf(path, sizeof(path), "/net/tcp/%u/%s", s.id, leaf);
    return open(path, flags);
}

// The socket's descriptor moves on to another file of its conversation.
bool switch_to(Sock& s, const char* leaf, int flags, decltype(Sock::state) state) {
    const int by = open_leaf(s, leaf, flags);
    if (by < 0 || !krnl_libc::replace_fd(s.fd, by)) return fail(EMFILE), false;
    s.state = state;
    return true;
}

int32_t command(const Sock& s, const char* cmd) {
    int fd = open_leaf(s, "ctl", O_WRONLY);
    if (fd < 0 || !shm()) return abi::kErrNoMem;
    const size_t n = strlen(cmd);
    memcpy(g_buf, cmd, n);
    int32_t r;
    for (uint32_t i = 0; (r = transfer(abi::OpCode::kWrite, fd, n)) == abi::kErrAgain && !s.nonblock; ++i) pause(i);
    close_fd(fd);
    return r;
}

bool read_leaf(const Sock& s, const char* leaf, char* text, size_t cap) {
    int fd = open_leaf(s, leaf, O_RDONLY);
    if (fd < 0 || !shm()) return false;
    const int32_t n = transfer(abi::OpCode::kRead, fd, cap - 1);
    close_fd(fd);
    if (n <= 0) return false;
    memcpy(text, g_buf, static_cast<size_t>(n));
    text[n] = '\0';
    return true;
}

const char* format(const sockaddr_in& a, char* out, size_t cap) {
    const uint32_t ip = abi::be32_to_cpu(a.sin_addr.s_addr);
    snprintf(out, cap, "%u.%u.%u.%u!%u", ip >> 24, (ip >> 16) & 255u, (ip >> 8) & 255u, ip & 255u, static_cast<unsigned>(abi::be16_to_cpu(a.sin_port)));
    return out;
}

bool parse_ip4(const char*& p, uint32_t* ip) {
    *ip = 0;
    for (int i = 0; i < 4; ++i) {
        if (*p < '0' || *p > '9') return false;
        char* end;
        const unsigned long v = strtoul(p, &end, 10);
        if (v > 255 || (i < 3 && *end != '.')) return false;
        *ip = (*ip << 8) | static_cast<uint32_t>(v);
        p = end + (i < 3);
    }
    return true;
}

// "a.b.c.d!port" of the files local and remote
bool parse(const char* text, sockaddr_in* a) {
    uint32_t ip;
    if (!parse_ip4(text, &ip) || *text != '!') return false;
    a->sin_addr.s_addr = abi::cpu_to_be32(ip);
    a->sin_port = abi::cpu_to_be16(static_cast<uint16_t>(atoi(text + 1)));
    return true;
}

int give(const sockaddr_in& a, struct sockaddr* addr, socklen_t* len) {
    if (!addr || !len) return 0;
    memcpy(addr, &a, *len < sizeof(a) ? *len : sizeof(a));
    *len = sizeof(a);
    return 0;
}

bool take(const struct sockaddr* addr, socklen_t len, sockaddr_in* a) {
    if (!addr || len < sizeof(*a)) return fail(EINVAL), false;
    memcpy(a, addr, sizeof(*a));
    if (a->sin_family != AF_INET) return fail(EAFNOSUPPORT), false;
    return true;
}

// The outcome of a connect that was not waited for; false while it is open.
bool settled(Sock& s) {
    if (!s.connecting) return true;
    char text[32];
    if (read_leaf(s, "ctl", text, sizeof(text)) && strncmp(text, "state=SYN_", 10) == 0) return false;
    s.connecting = false;
    if (strncmp(text, "state=CLOSED", 12) == 0) s.error = ECONNREFUSED;
    return true;
}

int32_t send_record(Sock& s, const void* buf, size_t len, const sockaddr_in& to) {
    if (len > kShmSize - 8u) return fail(EMSGSIZE);
    const uint16_t n = abi::cpu_to_be16(static_cast<uint16_t>(len));
    memcpy(g_buf, &to.sin_addr, 4);
    memcpy(g_buf + 4, &to.sin_port, 2);
    memcpy(g_buf + 6, &n, 2);
    memcpy(g_buf + 8, buf, len);
    int32_t r;
    for (uint32_t i = 0; (r = transfer(abi::OpCode::kWrite, s.fd, len + 8)) == abi::kErrAgain; ++i) pause(i);
    return r < 0 ? fail_status(r) : static_cast<int32_t>(len);
}

ssize_t receive_record(Sock& s, void* buf, size_t len, bool wait, sockaddr_in* from) {
    for (uint32_t i = 0;; ++i) {
        const int32_t r = transfer(abi::OpCode::kRead, s.fd, kShmSize);
        if (r < 0 && r != abi::kErrAgain) return fail_status(r);
        if (r >= 8) {
            memcpy(&from->sin_addr, g_buf, 4);
            memcpy(&from->sin_port, g_buf + 4, 2);
            if (s.peer.sin_port && (s.peer.sin_port != from->sin_port || s.peer.sin_addr.s_addr != from->sin_addr.s_addr)) continue;
            const size_t n = static_cast<size_t>(r) - 8u < len ? static_cast<size_t>(r) - 8u : len;
            memcpy(buf, g_buf + 8, n);
            return static_cast<ssize_t>(n);
        }
        if (!wait) return fail(EAGAIN);
        pause(i);
    }
}

bool ready(int fd, abi::OpCode op) { return transfer(op, fd, 0) > 0; }

}

namespace krnl_libc {

void sock_closed(int fd) {
    if (Sock* s = sock_of(fd)) s->used = false;
}

int sock_poll(int fd, int events) {
    Sock* s = sock_of(fd);
    if (!s || !shm()) return POLLNVAL;
    if (s->udp) {
        const int in = events & POLLIN && transfer(abi::OpCode::kRead, s->fd, 1) > 0 ? POLLIN : 0;
        return in | (events & POLLOUT);
    }
    if (s->state == Sock::kListening) return events & POLLIN && ready(s->fd, abi::OpCode::kRead) ? POLLIN : 0;
    if (!settled(*s)) return 0;
    if (s->error) return (events & (POLLIN | POLLOUT)) | POLLHUP;
    if (s->state != Sock::kOpen) return POLLHUP;
    return (events & POLLIN && ready(s->fd, abi::OpCode::kRead) ? POLLIN : 0) | (events & POLLOUT && ready(s->fd, abi::OpCode::kWrite) ? POLLOUT : 0);
}

int sock_fcntl(int fd, int cmd, long arg) {
    Sock* s = sock_of(fd);
    if (!s) return -1;
    if (cmd == F_GETFL) return O_RDWR | (s->nonblock ? O_NONBLOCK : 0);
    if (cmd != F_SETFL) return 0;
    s->nonblock = arg & O_NONBLOCK;
    if (s->udp) return 0;
    const int32_t r = command(*s, s->nonblock ? "nonblock" : "block");
    return r < 0 ? fail_status(r) : 0;
}

void sock_forked() { // the mapping stayed with the parent
    g_shm = 0;
    g_buf = nullptr;
}

} // namespace krnl_libc

extern "C" {

int socket(int domain, int type, int /*protocol*/) {
    if (domain != AF_INET) return fail(EAFNOSUPPORT);
    if (type != SOCK_STREAM && type != SOCK_DGRAM) return fail(EINVAL);
    if (!shm()) return fail(ENOMEM);
    const int i = new_sock();
    if (i < 0) return -1;
    Sock& s = g_socks[i];
    s.udp = type == SOCK_DGRAM;
    const int fd = s.udp ? open("/net/udp/datagram", O_RDWR) : open("/net/tcp/clone", O_RDONLY);
    if (fd < 0) return drop_sock(i, fd, EMFILE);
    if (s.udp) {
        s.state = Sock::kOpen;
    } else {
        const int32_t n = transfer(abi::OpCode::kRead, fd, 16);
        if (n <= 0) return drop_sock(i, fd, EMFILE);
        s.id = static_cast<uint32_t>(atoi(g_buf));
    }
    return krnl_libc::set_sock(fd, i) ? fd : drop_sock(i, fd, ENOMEM);
}

int bind(int sockfd, const struct sockaddr* addr, socklen_t addrlen) {
    Sock* s = sock_of(sockfd);
    sockaddr_in a;
    if (!s || !take(addr, addrlen, &a)) return -1;
    if (s->udp) {
        memcpy(g_buf, &a.sin_addr, 4);
        memcpy(g_buf + 4, &a.sin_port, 2);
        const int32_t r = transfer(abi::OpCode::kWrite, s->fd, 6);
        if (r < 0) return r == abi::kErrInval ? fail(EADDRNOTAVAIL) : fail_status(r);
    }
    s->local = a; // TCP takes the port with listen or connect
    return 0;
}

int listen(int sockfd, int /*backlog*/) {
    Sock* s = sock_of(sockfd);
    if (!s) return -1;
    if (s->udp) return fail(EOPNOTSUPP);
    if (s->state != Sock::kIdle) return s->state == Sock::kListening ? 0 : fail(EINVAL);
    char where[32], cmd[48];
    const char* at = format(s->local, where, sizeof(where));
    snprintf(cmd, sizeof(cmd), "announce %s%s", s->local.sin_addr.s_addr ? "" : "*", s->local.sin_addr.s_addr ? at : strchr(at, '!'));
    const int32_t r = command(*s, cmd);
    if (r < 0) return r == abi::kErrInval ? fail(EADDRNOTAVAIL) : fail_status(r);
    return switch_to(*s, "listen", O_RDONLY, Sock::kListening) ? 0 : -1;
}

int accept(int sockfd, struct sockaddr* addr, socklen_t* addrlen) {
    Sock* l = sock_of(sockfd);
    if (!l) return -1;
    if (l->state != Sock::kListening || !shm()) return fail(EINVAL);
    for (uint32_t i = 0;; ++i) {
        const int32_t n = transfer(abi::OpCode::kRead, l->fd, 16);
        if (n > 0) break;
        if (n < 0 && n != abi::kErrAgain) return fail_status(n);
        if (l->nonblock) return fail(EAGAIN);
        pause(i);
    }
    const uint32_t id = static_cast<uint32_t>(atoi(g_buf));
    const int i = new_sock();
    if (i < 0) return -1;
    Sock& s = g_socks[i];
    s.id = id;
    const int fd = open_leaf(s, "data", O_RDWR);
    if (fd < 0) return drop_sock(i, fd, EMFILE);
    s.state = Sock::kOpen;
    char text[64];
    if (read_leaf(s, "remote", text, sizeof(text))) (void)parse(text, &s.peer);
    give(s.peer, addr, addrlen);
    return krnl_libc::set_sock(fd, i) ? fd : drop_sock(i, fd, ENOMEM);
}

int connect(int sockfd, const struct sockaddr* addr, socklen_t addrlen) {
    Sock* s = sock_of(sockfd);
    sockaddr_in a;
    if (!s || !take(addr, addrlen, &a)) return -1;
    if (s->udp) {
        s->peer = a;
        return 0;
    }
    if (s->connecting) return settled(*s) ? (s->error ? fail(s->error) : 0) : fail(EINPROGRESS);
    if (s->state != Sock::kIdle) return fail(EISCONN);
    char where[32], cmd[64];
    snprintf(cmd, sizeof(cmd), "connect %s", format(a, where, sizeof(where)));
    if (s->local.sin_port) snprintf(cmd + strlen(cmd), sizeof(cmd) - strlen(cmd), "!%u", static_cast<unsigned>(abi::be16_to_cpu(s->local.sin_port)));
    const int32_t r = command(*s, cmd);
    if (r < 0) return r == abi::kErrReset ? fail(ECONNREFUSED) : fail_status(r);
    s->peer = a;
    if (!switch_to(*s, "data", O_RDWR, Sock::kOpen)) return -1;
    s->connecting = s->nonblock;
    return s->nonblock ? fail(EINPROGRESS) : 0;
}

ssize_t sendto(int sockfd, const void* buf, size_t len, int flags, const struct sockaddr* dest_addr, socklen_t addrlen) {
    Sock* s = sock_of(sockfd);
    if (!s) return -1;
    if (!shm()) return fail(ENOMEM);
    if (s->udp) {
        sockaddr_in to = s->peer;
        if (dest_addr && !take(dest_addr, addrlen, &to)) return -1;
        return to.sin_port ? send_record(*s, buf, len, to) : fail(ENOTCONN);
    }
    if (s->state != Sock::kOpen) return fail(ENOTCONN);
    const bool wait = !s->nonblock && !(flags & MSG_DONTWAIT);
    const auto* p = static_cast<const char*>(buf);
    size_t done = 0;
    for (uint32_t i = 0; done < len;) {
        if (!wait && !ready(s->fd, abi::OpCode::kWrite)) return done ? static_cast<ssize_t>(done) : fail(EAGAIN);
        const size_t n = len - done < kShmSize ? len - done : kShmSize;
        memcpy(g_buf, p + done, n);
        const int32_t r = transfer(abi::OpCode::kWrite, s->fd, n);
        if (r == abi::kErrAgain) {
            pause(i++);
            continue;
        }
        if (r < 0) return done ? static_cast<ssize_t>(done) : r == abi::kErrReset ? fail(EPIPE) : fail_status(r);
        done += static_cast<size_t>(r);
    }
    return static_cast<ssize_t>(done);
}

ssize_t send(int sockfd, const void* buf, size_t len, int flags) { return sendto(sockfd, buf, len, flags, nullptr, 0); }

ssize_t recvfrom(int sockfd, void* buf, size_t len, int flags, struct sockaddr* src_addr, socklen_t* addrlen) {
    Sock* s = sock_of(sockfd);
    if (!s) return -1;
    if (flags & MSG_PEEK) return fail(EOPNOTSUPP);
    if (!shm()) return fail(ENOMEM);
    const bool wait = !s->nonblock && !(flags & MSG_DONTWAIT);
    if (s->udp) {
        sockaddr_in from{};
        from.sin_family = AF_INET;
        const ssize_t n = receive_record(*s, buf, len, wait, &from);
        if (n >= 0) give(from, src_addr, addrlen);
        return n;
    }
    if (s->state != Sock::kOpen) return fail(ENOTCONN);
    if (!len) return 0;
    const size_t want = len < kShmSize ? len : kShmSize;
    for (uint32_t i = 0;; ++i) {
        if (!wait && !ready(s->fd, abi::OpCode::kRead)) return fail(EAGAIN);
        const int32_t r = transfer(abi::OpCode::kRead, s->fd, want);
        if (r > 0) {
            memcpy(buf, g_buf, static_cast<size_t>(r));
            give(s->peer, src_addr, addrlen);
            return r;
        }
        if (r != abi::kErrAgain) return r == 0 || r == abi::kErrReset ? 0 : fail_status(r); // the stream ended
        pause(i < 8 ? i : 8); // the server has waited already
    }
}

ssize_t recv(int sockfd, void* buf, size_t len, int flags) { return recvfrom(sockfd, buf, len, flags, nullptr, nullptr); }

int getsockname(int sockfd, struct sockaddr* addr, socklen_t* addrlen) {
    Sock* s = sock_of(sockfd);
    if (!s) return -1;
    if (!shm()) return fail(ENOMEM);
    char text[64];
    if (!s->udp) {
        if (read_leaf(*s, "local", text, sizeof(text))) (void)parse(text, &s->local);
    } else if (transfer(abi::OpCode::kRead, s->fd, 6) == 6) {
        memcpy(&s->local.sin_addr, g_buf, 4);
        memcpy(&s->local.sin_port, g_buf + 4, 2);
    }
    return give(s->local, addr, addrlen);
}

int getpeername(int sockfd, struct sockaddr* addr, socklen_t* addrlen) {
    const Sock* s = sock_of(sockfd);
    if (!s) return -1;
    return s->peer.sin_port ? give(s->peer, addr, addrlen) : fail(ENOTCONN);
}

int setsockopt(int sockfd, int level, int optname, const void* optval, socklen_t optlen) {
    const Sock* s = sock_of(sockfd);
    if (!s) return -1;
    if (level != SOL_SOCKET || optname != SO_BROADCAST || !s->udp) return 0; // the others change nothing here
    if (!optval || optlen < sizeof(int) || !shm()) return fail(EINVAL);
    int on;
    memcpy(&on, optval, sizeof(on));
    g_buf[0] = on != 0;
    const int32_t r = transfer(abi::OpCode::kWrite, s->fd, 1);
    return r < 0 ? fail_status(r) : 0;
}

int getsockopt(int sockfd, int level, int optname, void* optval, socklen_t* optlen) {
    Sock* s = sock_of(sockfd);
    if (!s) return -1;
    if (!optval || !optlen || *optlen < sizeof(int)) return fail(EINVAL);
    int v = 0;
    if (level == SOL_SOCKET && optname == SO_ERROR) {
        (void)settled(*s);
        v = s->error;
        s->error = 0;
    }
    memcpy(optval, &v, sizeof(v));
    *optlen = sizeof(v);
    return 0;
}

int shutdown(int sockfd, int how) {
    const Sock* s = sock_of(sockfd);
    if (!s) return -1;
    if (s->state != Sock::kOpen || s->udp) return fail(ENOTCONN);
    if (how == SHUT_RD) return 0;
    const int32_t r = command(*s, "shutdown");
    return r < 0 ? fail_status(r) : 0;
}

void freeifaddrs(struct ifaddrs* ifa) {
    while (ifa) {
        struct ifaddrs* next = ifa->ifa_next;
        free(ifa);
        ifa = next;
    }
}

int getifaddrs(struct ifaddrs** ifap) {
    struct Entry {
        struct ifaddrs ifa;
        sockaddr_in addr, mask, broadcast;
        char name[IFNAMSIZ];
    };
    if (!ifap) return fail(EINVAL);
    *ifap = nullptr;
    int fd = open("/net/interfaces", O_RDONLY);
    if (fd < 0) return -1;
    char* text = nullptr;
    size_t len = 0, cap = 0;
    for (;;) {
        if (len + 1024 > cap) {
            char* bigger = static_cast<char*>(realloc(text, cap += 4096));
            if (!bigger) break;
            text = bigger;
        }
        const ssize_t n = pread(fd, text + len, cap - len - 1, len);
        if (n <= 0) break;
        len += static_cast<size_t>(n);
    }
    close_fd(fd);
    if (!text) return fail(ENOMEM);
    text[len] = '\0';
    struct ifaddrs** tail = ifap;
    char name[IFNAMSIZ]{};
    unsigned flags = 0;
    // "eth0 wired … up link", then its addresses as "  inet 10.0.2.15/24 dhcp".
    for (char* line = text; *line;) {
        char* end = strchr(line, '\n');
        char* next = end ? end + 1 : line + strlen(line);
        if (end) *end = '\0';
        if (*line != ' ') {
            const size_t n = strcspn(line, " ");
            snprintf(name, sizeof(name), "%.*s", static_cast<int>(n), line);
            flags = strstr(line, " up ") ? IFF_UP : 0;
            if (!strstr(line, " no link")) flags |= IFF_RUNNING;
            flags |= strncmp(line + n, " loopback", 9) ? IFF_BROADCAST : IFF_LOOPBACK;
        } else if (strncmp(line, "  inet ", 7) == 0) {
            const char* p = line + 7;
            uint32_t ip;
            const bool ok = parse_ip4(p, &ip) && *p == '/';
            auto* e = ok ? static_cast<Entry*>(calloc(1, sizeof(Entry))) : nullptr;
            if (e) {
                const int bits = atoi(p + 1);
                const uint32_t mask = bits ? ~0u << (32 - bits) : 0;
                e->addr.sin_family = e->mask.sin_family = e->broadcast.sin_family = AF_INET;
                e->addr.sin_addr.s_addr = abi::cpu_to_be32(ip);
                e->mask.sin_addr.s_addr = abi::cpu_to_be32(mask);
                e->broadcast.sin_addr.s_addr = abi::cpu_to_be32(ip | ~mask);
                memcpy(e->name, name, sizeof(name));
                e->ifa.ifa_name = e->name;
                e->ifa.ifa_flags = flags;
                e->ifa.ifa_addr = reinterpret_cast<struct sockaddr*>(&e->addr);
                e->ifa.ifa_netmask = reinterpret_cast<struct sockaddr*>(&e->mask);
                if (flags & IFF_BROADCAST) e->ifa.ifa_broadaddr = reinterpret_cast<struct sockaddr*>(&e->broadcast);
                *tail = &e->ifa;
                tail = &e->ifa.ifa_next;
            }
        }
        line = next;
    }
    free(text);
    return 0;
}

} // extern "C"
