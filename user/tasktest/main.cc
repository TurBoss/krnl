// Many tasks at once: blocking, wakeups, file access over shared memory and exit codes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/endian.h"
#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/poll.h"
#include "libc/signal.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/sys/socket.h"
#include "libc/sys/wait.h"
#include "libc/time.h"
#include "libc/unistd.h"
#include "common/ring_client.h"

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

// Busy programs that run until a common end, beside one that wakes up with every tick: all must get their turn.
bool busy_tasks_share() {
    constexpr int kBusy = 4;
    constexpr unsigned kRunUs = 600000;
    int out[2];
    if (pipe(out) != 0) return false;
    const unsigned t0 = now_us();
    pid_t pid[kBusy + 1];
    for (int i = 0; i <= kBusy; ++i) {
        pid[i] = fork();
        if (pid[i] != 0) continue;
        unsigned count = 0;
        for (; now_us() - t0 < kRunUs; ++count) if (i == kBusy) usleep(1000);
        if (i < kBusy) write(out[1], &count, sizeof(count));
        _exit(0);
    }
    close(out[1]);
    unsigned low = ~0u, high = 0, got = 0;
    for (unsigned c; read(out[0], &c, sizeof(c)) == static_cast<ssize_t>(sizeof(c)); ++got) {
        if (c < low) low = c;
        if (c > high) high = c;
    }
    close(out[0]);
    for (const pid_t p : pid) if (p > 0) waitpid(p, nullptr, 0);
    const bool ok = got == kBusy && low > high / 20u;
    printf("[tasktest] busy tasks=%u least=%u most=%u %s\n", got, low, high, ok ? "ok" : "FAILED");
    return ok;
}

// Two programs that answer each other through pipes must not wait for the slices of busy ones every time.
bool answers_beside_busy_tasks() {
    constexpr int kBusy = 8, kRounds = 100;
    int to[2], from[2];
    if (pipe(to) != 0 || pipe(from) != 0) return false;
    pid_t busy[kBusy];
    for (pid_t& p : busy) {
        p = fork();
        if (p == 0) for (volatile unsigned i = 0;;) i = i + 1;
    }
    const pid_t peer = fork();
    if (peer == 0) {
        close(to[1]);
        for (char c; read(to[0], &c, 1) == 1;) write(from[1], &c, 1);
        _exit(0);
    }
    const unsigned t0 = now_us();
    int rounds = 0;
    for (char c = 1; rounds < kRounds && write(to[1], &c, 1) == 1 && read(from[0], &c, 1) == 1;) ++rounds;
    const unsigned ms = (now_us() - t0) / 1000u;
    for (const pid_t p : busy) if (p > 0) { kill(p, SIGKILL); waitpid(p, nullptr, 0); }
    const int fds[] = {to[0], to[1], from[0], from[1]};
    for (const int fd : fds) close(fd);
    if (peer > 0) waitpid(peer, nullptr, 0);
    const bool ok = rounds == kRounds && ms < 1000u;
    printf("[tasktest] answers=%d beside %d busy tasks in %u ms %s\n", rounds, kBusy, ms, ok ? "ok" : "FAILED");
    return ok;
}

// Wakeups of the quietest CPU so far; the number of CPUs in cpus.
unsigned quietest_cpu(const unsigned* before, unsigned* now, unsigned* cpus) {
    constexpr size_t kCap = 65536;
    char* const text = static_cast<char*>(malloc(kCap));
    *cpus = 0;
    if (!text) return ~0u;
    const int fd = open("/proc/cpuidle", O_RDONLY);
    size_t len = 0;
    for (ssize_t n; fd >= 0 && (n = read(fd, text + len, kCap - 1 - len)) > 0;) len += static_cast<size_t>(n);
    if (fd >= 0) close(fd);
    text[len] = 0;
    unsigned least = ~0u;
    for (const char* p = text; (p = strstr(p, " wake=")) && *cpus < 256; ++*cpus) {
        now[*cpus] = static_cast<unsigned>(strtoul(p += 6, nullptr, 10));
        const unsigned woken = now[*cpus] - (before ? before[*cpus] : 0);
        if (woken < least) least = woken;
    }
    free(text);
    return least;
}

// A CPU without work stops its tick, which would wake it 100 times a second.
bool idle_cpus_sleep() {
    static unsigned before[256], after[256];
    unsigned cpus = 0, least = ~0u;
    for (int round = 0; round < 3 && least >= 50; ++round) {
        (void)quietest_cpu(nullptr, before, &cpus);
        if (cpus < 2) return true; // the only CPU has the programs that poll
        sleep(1);
        least = quietest_cpu(before, after, &cpus);
    }
    printf("[tasktest] idle cpus=%u, quietest woke up %u times in 1 s %s\n", cpus, least, least < 50 ? "ok" : "FAILED");
    return least < 50;
}

// Sleeps end at their time and not with a tick of 10 ms, beside a busy program too.
bool short_sleeps() {
    constexpr unsigned kSleeps = 50, kUs = 1000;
    unsigned took[2];
    for (unsigned& us : took) {
        const pid_t busy = &us == took ? -1 : fork();
        if (busy == 0) for (volatile unsigned i = 0;;) i = i + 1;
        const unsigned t0 = now_us();
        for (unsigned i = 0; i < kSleeps; ++i) usleep(kUs);
        us = now_us() - t0;
        if (busy > 0) { kill(busy, SIGKILL); waitpid(busy, nullptr, 0); }
    }
#if defined(__mips__)
    constexpr unsigned kLongest = 20u * kUs; // GXemul's timer does not fire more often than every 10 ms
#else
    constexpr unsigned kLongest = 8u * kUs;
#endif
    const bool ok = took[0] >= kSleeps * kUs && took[1] >= kSleeps * kUs && took[0] < kSleeps * kLongest;
    printf("[tasktest] %u sleeps of 1 ms took %u us, beside a busy task %u us %s\n", kSleeps, took[0], took[1], ok ? "ok" : "FAILED");
    return ok;
}

// A pseudo-terminal as a file of a service whose readiness changes on command
struct Pty {
    int ctl = -1, master = -1, slave = -1;

    bool open_new() {
        char text[96]{}, path[48];
        ctl = open("/dev/pts/ptmx", O_RDWR);
        if (ctl < 0 || read(ctl, text, sizeof(text) - 1) <= 4) return false;
        const unsigned n = static_cast<unsigned>(strtoul(text + 4, nullptr, 10));
        snprintf(path, sizeof(path), "/dev/pts/%u/master", n);
        master = open(path, O_RDWR);
        snprintf(path, sizeof(path), "/dev/pts/%u/slave", n);
        slave = open(path, O_RDWR);
        return master >= 0 && slave >= 0;
    }
    void empty() const { (void)write(ctl, "reset", 5); }
    void shut() const { close(slave), close(master), close(ctl); }
};

template <class Fn> pid_t later(Fn fn) {
    const pid_t pid = fork();
    if (pid == 0) {
        usleep(30000);
        fn();
        _exit(0);
    }
    return pid;
}

bool poll_waits() {
    bool ok = true;
    const auto check = [&](bool good, const char* what) {
        if (!good) printf("[tasktest] poll: %s FAILED\n", what);
        ok = ok && good;
    };
    Pty t;
    int p[2];
    if (!t.open_new() || pipe(p) != 0) return check(false, "setup"), false;
    pollfd f[2] = {{t.slave, POLLIN, 0}, {p[0], POLLIN, 0}};
    unsigned from = now_us();
    check(poll(f, 2, 50) == 0 && now_us() - from >= 45000u, "timeout without input");

    from = now_us();
    pid_t pid = later([&] { (void)write(t.master, "x\n", 2); });
    check(poll(f, 2, 5000) == 1 && f[0].revents == POLLIN && !f[1].revents, "input of a service");
    check(now_us() - from < 2000000u, "wakeup by a service");
    waitpid(pid, nullptr, 0);
    t.empty();
    check(poll(f, 1, 0) == 0, "input taken, and a child closed its copies");

    pid = later([&] { (void)write(p[1], "x", 1); });
    check(poll(f, 2, -1) == 1 && !f[0].revents && f[1].revents == POLLIN, "input of a pipe beside a service");
    waitpid(pid, nullptr, 0);

    if ((pid = fork()) == 0) _exit(poll(f, 1, -1));
    usleep(30000);
    kill(pid, SIGKILL);
    int st = 0;
    check(waitpid(pid, &st, 0) == pid && poll(f, 1, 0) == 0, "waiting task killed");
    (void)write(t.master, "y\n", 2);
    check(poll(f, 1, 1000) == 1, "input after a waiting task was killed");
    (void)write(t.ctl, "hangup", 6);
    f[0].events = 0;
    check(poll(f, 1, 1000) == 1 && f[0].revents == POLLHUP, "hangup");
    t.shut();

    Pty again; // the server uses the number again
    check(again.open_new(), "second terminal");
    f[0] = {again.slave, POLLIN, 0};
    check(poll(f, 1, 20) == 0, "no state left from the closed terminal");
    again.shut();

    pid = later([] {});
    char path[40];
    snprintf(path, sizeof(path), "/proc/%d/status", static_cast<int>(pid));
    f[0] = {open(path, O_RDONLY), 0, 0};
    check(f[0].fd >= 0 && poll(f, 1, 0) == 0 && poll(f, 1, 5000) == 1 && f[0].revents == POLLHUP, "end of a process");
    close(f[0].fd);
    waitpid(pid, nullptr, 0);

    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_port = abi::cpu_to_be16(7099);
    at.sin_addr.s_addr = abi::cpu_to_be32(0x7F000001u);
    const int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s >= 0 && bind(s, reinterpret_cast<sockaddr*>(&at), sizeof(at)) == 0 && listen(s, 1) == 0) {
        f[0] = {s, POLLIN, 0};
        check(poll(f, 1, 30) == 0, "timeout without a connection");
        pid = later([&] {
            const int c = socket(AF_INET, SOCK_STREAM, 0);
            if (connect(c, reinterpret_cast<sockaddr*>(&at), sizeof(at)) == 0) (void)write(c, "z", 1);
            usleep(50000);
        });
        check(poll(f, 1, 5000) == 1 && f[0].revents == POLLIN, "connection");
        const int c = accept(s, nullptr, nullptr);
        f[0] = {c, POLLIN, 0};
        check(c >= 0 && poll(f, 1, 5000) == 1 && f[0].revents == POLLIN, "input of a connection");
        close(c);
        waitpid(pid, nullptr, 0);
    }
    if (s >= 0) close(s);
    close(p[0]);
    close(p[1]);
    printf("[tasktest] poll %s\n", ok ? "ok" : "FAILED");
    return ok;
}

abi::IoRing g_ring, g_handler_ring;
volatile unsigned g_handler_us = 0;

int32_t poll_for(abi::IoRing& ring, uint32_t ms) {
    abi::Sqe q = usr::make_sqe(abi::OpCode::kPoll, 0, 0, 0, abi::kPollWait, 1);
    q.aux[0] = ms;
    return usr::ring_call(ring, q);
}

unsigned timed_poll(abi::IoRing& ring, uint32_t ms) {
    const unsigned t0 = now_us();
    while (poll_for(ring, ms) == abi::kErrAgain) {}
    return now_us() - t0;
}

[[noreturn]] void poll_in_handler(uintptr_t) {
    g_handler_us = timed_poll(g_handler_ring, 120);
    for (;;) (void)usr::ring_call(g_handler_ring, usr::make_sqe(abi::OpCode::kSigReturn, 0, 0, 0, 0, 1));
}

// Each wait has its own timeout, also after one that was given up and around a signal handler that waits.
bool own_timeouts() {
    usr::ring_init(g_ring);
    usr::ring_init(g_handler_ring);
    bool ok = true;
    const auto check = [&](bool good, const char* what, unsigned us) {
        if (!good) printf("[tasktest] timeouts: %s took %u us FAILED\n", what, us);
        ok = ok && good;
    };
    // No other system call between the waits, it would end the first one.
    unsigned from = now_us();
    (void)poll_for(g_ring, 40);
    while (poll_for(g_ring, 100) == abi::kErrAgain) {}
    unsigned us = now_us() - from;
    check(us >= 135000u, "a poll given up after 40 ms and one of 100 ms", us);

    static volatile uint32_t word = 0;
    from = now_us();
    for (unsigned i = 0; i < 4; ++i) (void)usr::futex_wait(g_ring, &word, 0, 50);
    us = now_us() - from;
    check(us >= 195000u, "four futex waits of 50 ms", us);

    const auto handle = [](uintptr_t handler) {
        return usr::ring_call(g_ring, usr::make_sqe(abi::OpCode::kSigAction, abi::kSigUsr1, handler, 0, 0, 1));
    };
    if (handle(reinterpret_cast<uintptr_t>(poll_in_handler)) != abi::kErrOk) return check(false, "setting a signal handler", 0), false;
    const pid_t self = getpid(), pid = fork();
    if (pid == 0) {
        usleep(400000);
        kill(self, abi::kSigUsr1);
        _exit(0);
    }
    us = timed_poll(g_ring, 600);
    waitpid(pid, nullptr, 0);
    (void)handle(abi::kSigDfl);
    check(g_handler_us >= 115000u && g_handler_us < 400000u, "poll in a signal handler", g_handler_us);
    check(us >= 595000u && us < 900000u, "poll interrupted by the handler", us);
    printf("[tasktest] timeouts %s\n", ok ? "ok" : "FAILED");
    return ok;
}

// A lazy timeout ends a wait while some CPU has work.
bool lazy_wait_ends() {
    const pid_t waiter = fork();
    if (waiter == 0) {
        static abi::IoRing ring;
        static abi::IpcMsg msg;
        usr::ring_init(ring);
        abi::Sqe sqe = usr::make_sqe(abi::OpCode::kIpcRecv, abi::kIpcRecvAny, reinterpret_cast<uintptr_t>(&msg), sizeof(msg),
                                     abi::kIpcRecvTimeout | abi::kIpcRecvLazy, 1);
        sqe.aux[1] = 50;
        const unsigned t0 = now_us();
        const int32_t got = usr::ring_call(ring, sqe);
        _exit(got != abi::kErrAgain ? 1 : now_us() - t0 < 40000u ? 2 : 0);
    }
    int st = -1;
    pid_t done = 0;
    for (const unsigned t0 = now_us(); done == 0 && now_us() - t0 < 2000000u;) done = waitpid(waiter, &st, WNOHANG);
    if (waiter > 0 && done != waiter) {
        kill(waiter, SIGKILL);
        waitpid(waiter, nullptr, 0);
    }
    const bool ok = waiter > 0 && done == waiter && st == 0;
    printf("[tasktest] lazy timeout %s (status %d)\n", ok ? "ok" : "FAILED", st);
    return ok;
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
    const bool shared = busy_tasks_share(), answered = answers_beside_busy_tasks(), slept = idle_cpus_sleep();
    const bool exact = short_sleeps(), lazy = lazy_wait_ends(), polled = poll_waits();
    const bool own = own_timeouts();
    return made == n && up == n && good == n && none_left && shared && answered && slept && exact && lazy && polled && own ? 0 : 1;
}
