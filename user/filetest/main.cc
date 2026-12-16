// Many descriptors at once: files, pipes and sockets, shared offsets, poll over all and inheritance
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/poll.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/sys/resource.h"
#include "libc/sys/socket.h"
#include "libc/sys/wait.h"
#include "libc/unistd.h"

namespace {

constexpr char kFile[] = "/fs/filetest.txt", kText[] = "0123456789abcdef";
int g_bad = 0;

void check(bool ok, const char* what, int at) {
    if (ok) return;
    if (++g_bad <= 10) printf("[filetest] %s failed at %d, errno=%d\n", what, at, errno);
}

void files(int n) {
    int* fd = static_cast<int*>(malloc(static_cast<size_t>(n) * sizeof(int)));
    char c = 0;
    int top = 0;
    for (int i = 0; fd && i < n; ++i) {
        fd[i] = open(kFile, O_RDONLY);
        check(fd[i] >= 0, "open", i);
        if (fd[i] > top) top = fd[i];
        check(lseek(fd[i], i % 16, SEEK_SET) == i % 16, "lseek", i);
    }
    for (int i = 0; fd && i < n; ++i) check(read(fd[i], &c, 1) == 1 && c == kText[i % 16], "read", i);
    if (!fd) return;
    check(top >= n, "descriptor number", top);
    // Two descriptors of one open file have one offset.
    const int d = dup(fd[0]);
    check(d > top && read(d, &c, 1) == 1 && c == kText[1] && read(fd[0], &c, 1) == 1 && c == kText[2], "dup", d);
    const int far = top + 300;
    check(dup2(fd[0], far) == far && close(fd[0]) == 0 && read(far, &c, 1) == 1 && c == kText[3], "dup2", far);
    close(far);
    close(d);
    check(read(far, &c, 1) < 0 && close(far) < 0, "closed descriptor", far);
    check(close(-1) < 0 && errno == EBADF && read(-1, &c, 1) < 0 && dup(-1) < 0, "negative descriptor", -1);
    for (int i = 1; i < n; ++i) close(fd[i]);
    free(fd);
}

void pipes(int n) {
    const auto count = static_cast<size_t>(n);
    int(*p)[2] = static_cast<int(*)[2]>(calloc(count, sizeof(*p)));
    auto* set = static_cast<struct pollfd*>(calloc(count, sizeof(struct pollfd)));
    char c = 0;
    for (int i = 0; p && set && i < n; ++i) {
        check(pipe(p[i]) == 0, "pipe", i);
        set[i].fd = p[i][0];
        set[i].events = POLLIN;
    }
    if (!p || !set) return check(false, "memory for pipes", n);
    check(poll(set, static_cast<nfds_t>(n), 0) == 0, "poll of empty pipes", n);
    // The child answers through every third inherited pipe.
    const pid_t pid = fork();
    if (pid == 0) {
        for (int i = 0; i < n; i += 3) {
            c = static_cast<char>(i);
            if (write(p[i][1], &c, 1) != 1) _exit(1);
        }
        _exit(0);
    }
    int st = -1;
    check(pid > 0 && waitpid(pid, &st, 0) == pid && st == 0, "child", st);
    check(poll(set, static_cast<nfds_t>(n), 1000) == (n + 2) / 3, "poll", n);
    for (int i = 0; i < n; ++i) {
        const bool written = i % 3 == 0;
        check(((set[i].revents & POLLIN) != 0) == written, "poll result", i);
        if (written) check(read(p[i][0], &c, 1) == 1 && c == static_cast<char>(i), "pipe data", i);
        close(p[i][0]);
        close(p[i][1]);
    }
    free(set);
    free(p);
}

// Sockets between files: either kind keeps its meaning whatever its number is.
void sockets(int n) {
    for (int round = 0; round < n; ++round) {
        const int f = open(kFile, O_RDONLY), s = socket(AF_INET, SOCK_DGRAM, 0), g = open(kFile, O_RDONLY);
        char c = 0;
        struct pollfd p = {s, POLLOUT, 0};
        check(f >= 0 && s >= 0 && g >= 0, "socket", round);
        check(read(f, &c, 1) == 1 && c == kText[0] && read(g, &c, 1) == 1 && c == kText[0], "file beside a socket", round);
        check(poll(&p, 1, 0) == 1 && lseek(s, 0, SEEK_SET) < 0, "poll of a socket", round);
        check(close(s) == 0 && close(f) == 0 && close(g) == 0, "close", round);
    }
}

} // namespace

// filetest [files] [pipes]
extern "C" int main(int argc, char** argv) {
    struct rlimit rl = {};
    getrlimit(RLIMIT_NOFILE, &rl);
    const int nf = argc > 1 ? atoi(argv[1]) : 400, np = argc > 2 ? atoi(argv[2]) : 150;
    const int fd = open(kFile, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    check(fd >= 0 && write(fd, kText, 16) == 16 && close(fd) == 0, "create", fd);
    files(nf);
    pipes(np);
    sockets(4);
    unlink(kFile);
    printf("[filetest] files=%d pipes=%d limit=%lu failed=%d\n", nf, np, static_cast<unsigned long>(rl.rlim_cur), g_bad);
    return g_bad ? 1 : 0;
}
