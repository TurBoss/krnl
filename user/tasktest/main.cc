// Many tasks at once: blocking, wakeups, file access over shared memory and exit codes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/sys/wait.h"
#include "libc/time.h"
#include "libc/unistd.h"

namespace {

constexpr char kFile[] = "/fs/tasktest.txt"; // read through the file server, which needs access to the caller's buffer

unsigned now_us() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<unsigned>(t.tv_sec) * 1000000u + static_cast<unsigned>(t.tv_nsec / 1000);
}

ssize_t read_file(char* buf, size_t cap) {
    const int fd = open(kFile, O_RDONLY);
    if (fd < 0) return -2;
    const ssize_t n = read(fd, buf, cap);
    close(fd);
    return n;
}

bool create_file() {
    static constexpr char kText[] = "read by every task\n";
    const int fd = open(kFile, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    if (fd < 0) return false;
    const bool ok = write(fd, kText, sizeof(kText) - 1) == static_cast<ssize_t>(sizeof(kText) - 1);
    return close(fd) == 0 && ok;
}

// Nanoseconds per open, read and close, the best of a few rounds.
unsigned file_cost() {
    unsigned best = ~0u;
    char buf[256];
    for (int round = 0; round < 5; ++round) {
        const unsigned t0 = now_us();
        for (int i = 0; i < 200; ++i) if (read_file(buf, sizeof(buf)) <= 0) return 0;
        const unsigned dt = now_us() - t0;
        if (dt < best) best = dt;
    }
    return best * 5u;
}

int child(unsigned i, int ready, int go, const char* want, ssize_t want_len) {
    char c = 1, buf[256];
    if (write(ready, &c, 1) != 1) return 120;
    if (read(go, &c, 1) != 0) return 121; // all wait here until the parent closes the pipe
    for (int round = 0; round < 3; ++round) {
        errno = 0;
        const ssize_t got = read_file(buf, sizeof(buf));
        if (got == want_len && memcmp(buf, want, static_cast<size_t>(want_len)) == 0) continue;
        printf("[tasktest] task %u round %d: read %d of %d bytes, errno=%d\n", i, round,
               static_cast<int>(got), static_cast<int>(want_len), errno);
        return 122;
    }
    return static_cast<int>(i % 100u);
}

} // namespace

// tasktest [tasks]
extern "C" int main(int argc, char** argv) {
    const unsigned n = argc > 1 ? static_cast<unsigned>(strtoul(argv[1], nullptr, 0)) : 150u;
    pid_t* pid = static_cast<pid_t*>(calloc(n ? n : 1u, sizeof(pid_t)));
    char want[256];
    const ssize_t want_len = !create_file() ? -1 : read_file(want, sizeof(want));
    int ready[2], go[2];
    if (!pid || want_len <= 0 || pipe(ready) != 0 || pipe(go) != 0) {
        printf("[tasktest] setup failed, errno=%d\n", errno);
        return 2;
    }
    const unsigned cost_few = file_cost();
    unsigned made = 0;
    for (; made < n; ++made) {
        pid[made] = fork();
        if (pid[made] < 0) break;
        if (pid[made] == 0) {
            close(ready[0]);
            close(go[1]);
            _exit(child(made, ready[1], go[0], want, want_len));
        }
    }
    const int fork_errno = made < n ? errno : 0;
    close(ready[1]);
    close(go[0]);
    unsigned up = 0;
    for (char c; up < made && read(ready[0], &c, 1) == 1;) ++up;
    const unsigned cost_many = file_cost();
    close(go[1]);
    unsigned good = 0;
    const unsigned named = made > 100 ? 100 : made; // the others follow in any order
    for (unsigned i = 0; i < named; ++i) {
        int st = 0;
        const bool ok = waitpid(pid[i], &st, 0) == pid[i] && st == static_cast<int>(i % 100u); // the plain exit code here
        if (!ok) printf("[tasktest] task %u pid %d status 0x%x\n", i, static_cast<int>(pid[i]), st);
        good += ok;
    }
    for (unsigned left = made - named; left; --left) {
        int st = 0;
        const pid_t got = waitpid(-1, &st, 0);
        unsigned i = named;
        while (i < made && pid[i] != got) ++i;
        if (got > 0 && i < made && st == static_cast<int>(i % 100u)) ++good;
        else printf("[tasktest] wait for any: pid %d status 0x%x errno=%d\n", static_cast<int>(got), st, errno);
        if (i < made) pid[i] = -1;
    }
    const bool none_left = waitpid(-1, nullptr, 0) == -1 && errno == ECHILD;
    if (!none_left) printf("[tasktest] wait without children: errno=%d\n", errno);
    printf("[tasktest] tasks=%u started=%u good=%u fork_errno=%d file_ns=%u with_all_waiting=%u\n",
           made, up, good, fork_errno, cost_few, cost_many);
    unlink(kFile);
    return made == n && up == n && good == n && none_left ? 0 : 1;
}
