// Loads, shows and removes the rules of the packet filter (/net/firewall, /net/connections)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/ring_client.h"
#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"

namespace {

constexpr char kRules[] = "/dev/net/firewall", kConnections[] = "/dev/net/connections";

struct Text {
    char* s = nullptr;
    size_t n = 0, room = 0;
    ~Text() { free(s); }
    bool read_from(int fd) {
        for (;;) {
            if (n == room) {
                const size_t more = room ? 2 * room : 4096;
                auto* q = static_cast<char*>(realloc(s, more));
                if (!q) return false;
                s = q, room = more;
            }
            const ssize_t r = read(fd, s + n, room - n);
            if (r <= 0) return !r;
            n += static_cast<size_t>(r);
        }
    }
};

int show(const char* path) {
    Text t;
    const int fd = open(path, O_RDONLY);
    if (fd < 0 || !t.read_from(fd)) return perror(path), 1;
    close(fd);
    return fwrite(t.s, 1, t.n, stdout) != t.n;
}

// One write of any length, in shared memory; libc would divide it.
int32_t write_whole(abi::IoRing& ring, int fd, const char* text, size_t n) {
    if (n > INT32_MAX) return abi::kErrInval;
    const uint32_t len = static_cast<uint32_t>(n);
    const int32_t id = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, len, 0, 1));
    if (id <= 0) return id < 0 ? id : static_cast<int32_t>(abi::kErrNoMem);
    int32_t r = abi::kErrNoMem;
    if (const uintptr_t va = usr::shm_map(ring, static_cast<uint32_t>(id))) {
        memcpy(reinterpret_cast<void*>(va), text, n);
        abi::Sqe q = usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(fd), 0, len, 0, 2);
        q.flags = abi::kSqeFlagShm | abi::kSqeFlagWaitReply;
        q.aux[0] = static_cast<uint32_t>(id);
        r = usr::call_service(ring, q);
        (void)usr::shm_unmap(ring, static_cast<uint32_t>(id));
    }
    return r;
}

int replace(const char* name, const char* text, size_t n) {
    const int fd = open(kRules, O_RDWR);
    if (fd < 0) return perror(kRules), 1;
    abi::IoRing ring;
    usr::ring_init(ring);
    const int32_t r = n ? write_whole(ring, fd, text, n) : static_cast<int32_t>(abi::kErrInval);
    if (r == static_cast<int32_t>(n)) return close(fd);
    Text why;
    if (!n) fprintf(stderr, "fw: %s is empty\n", name);
    else if (r == abi::kErrInval && why.read_from(fd) && why.n) fprintf(stderr, "fw: %s: %.*s", name, static_cast<int>(why.n), why.s);
    else fprintf(stderr, "fw: %s: error %d\n", name, static_cast<int>(r));
    fputs("fw: the rules are as before\n", stderr);
    close(fd);
    return 1;
}

int load(const char* path) {
    const bool input = !strcmp(path, "-");
    const int fd = input ? 0 : open(path, O_RDONLY);
    Text t;
    if (fd < 0 || !t.read_from(fd)) return perror(path), 1;
    if (!input) close(fd);
    return replace(input ? "standard input" : path, t.s, t.n);
}

} // namespace

extern "C" int main(int argc, char** argv) {
    const char* what = argc > 1 ? argv[1] : "show";
    if (!strcmp(what, "show") && argc <= 2) return show(kRules);
    if (!strcmp(what, "connections") && argc == 2) return show(kConnections);
    if (!strcmp(what, "load") && argc == 3) return load(argv[2]);
    if (!strcmp(what, "flush") && argc == 2) return replace("flush", "\n", 1);
    fputs("usage: fw [show | connections | load <file> | flush]\n", stderr);
    return 1;
}
