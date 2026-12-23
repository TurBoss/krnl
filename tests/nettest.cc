// Guest side of network tests: a byte pattern over TCP (IPv4 and IPv6), and files that only root may write
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/ring_client.h"
#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/time.h"
#include "libc/unistd.h"

namespace {

uint8_t g_buf[16384];

uint8_t pattern(size_t at) { return static_cast<uint8_t>((at * 2654435761u) >> 13 ^ at >> 16); }

int open_file(int id, const char* leaf, int flags) {
    char path[64];
    snprintf(path, sizeof(path), "/dev/net/tcp/%d/%s", id, leaf);
    return open(path, flags);
}

bool command(int id, const char* verb, const char* where) {
    char cmd[128];
    const int n = snprintf(cmd, sizeof(cmd), "%s %s", verb, where);
    const int fd = open_file(id, "ctl", O_WRONLY);
    const bool ok = fd >= 0 && write(fd, cmd, static_cast<size_t>(n)) == n;
    if (fd >= 0) close(fd);
    return ok;
}

int send_all(int fd, size_t total) {
    for (size_t at = 0; at < total;) {
        const size_t n = total - at < sizeof(g_buf) ? total - at : sizeof(g_buf);
        for (size_t i = 0; i < n; ++i) g_buf[i] = pattern(at + i);
        for (size_t k = 0; k < n;) {
            const ssize_t w = write(fd, g_buf + k, n - k);
            if (w < 0) return printf("nettest: write failed at %lu\n", static_cast<unsigned long>(at + k)), 1;
            k += static_cast<size_t>(w);
        }
        at += n;
    }
    return 0;
}

int check_all(int fd, size_t total) {
    timespec a{}, b{};
    clock_gettime(CLOCK_MONOTONIC, &a);
    size_t at = 0;
    while (at < total) {
        const ssize_t n = read(fd, g_buf, sizeof(g_buf));
        if (n <= 0) return printf("nettest: ended at %lu\n", static_cast<unsigned long>(at)), 1;
        for (ssize_t i = 0; i < n; ++i, ++at)
            if (g_buf[i] != pattern(at)) return printf("nettest: wrong byte at %lu\n", static_cast<unsigned long>(at)), 1;
    }
    clock_gettime(CLOCK_MONOTONIC, &b);
    const long ms = (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000;
    printf("nettest: %lu bytes correct in %ld ms\n", static_cast<unsigned long>(at), ms);
    return 0;
}

// Status 0 if an ordinary user cannot open any of them for writing
int check_denied(int count, char** paths) {
    abi::IoRing ring;
    usr::ring_init(ring);
    if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kSetUid, 1000, 0, 0, 1000, 0)) != 0) return 1;
    for (int i = 0; i < count; ++i)
        if (usr::p9_open(ring, paths[i], abi::kOpenWrite) != abi::kErrPerm) return printf("nettest: %s is open to users\n", paths[i]), 1;
    return 0;
}

}

extern "C" int main(int argc, char** argv) {
    if (argc > 2 && !strcmp(argv[1], "denied")) return check_denied(argc - 2, argv + 2);
    const bool serve = argc == 4 && !strcmp(argv[1], "serve");
    if (!serve && (argc != 4 || strcmp(argv[1], "get"))) {
        fputs("usage: nettest serve <port> <bytes> | get <address>!<port> <bytes> | denied <file>...\n", stderr);
        return 1;
    }
    const size_t total = static_cast<size_t>(atol(argv[3]));
    char text[16]{};
    const int clone = open("/dev/net/tcp/clone", O_RDONLY);
    if (clone < 0 || read(clone, text, sizeof(text) - 1) <= 0) return 1;
    const int id = atoi(text);
    if (!command(id, serve ? "announce" : "connect", argv[2])) return puts("nettest: no connection"), 1;
    if (!serve) {
        const int fd = open_file(id, "data", O_RDWR);
        return fd < 0 ? 1 : check_all(fd, total);
    }
    const int listener = open_file(id, "listen", O_RDONLY);
    for (;;) {
        memset(text, 0, sizeof(text));
        const ssize_t n = read(listener, text, sizeof(text) - 1);
        if (n < 0) return 1;
        if (!n) continue;
        const int fd = open_file(atoi(text), "data", O_RDWR);
        if (fd < 0) continue;
        (void)send_all(fd, total);
        close(fd);
    }
}
