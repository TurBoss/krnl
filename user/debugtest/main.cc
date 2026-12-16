// Debugging of processes: events, memory, registers, breakpoints and what happens when one side ends
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/ring_client.h"
#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/pthread.h"
#include "libc/signal.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/sys/mman.h"
#include "libc/sys/wait.h"
#include "libc/time.h"
#include "libc/unistd.h"
#include "libdbg/dbg.h"

namespace {

// Seen by all processes of the test
struct Shared {
    volatile uint32_t go, count[8], value, signals;
};

abi::IoRing g_ring;
Shared* g_shared;
int g_bad = 0, g_checks = 0;
uint32_t g_parent = 0; // process id
volatile uint32_t g_private = 1111;
extern const volatile uint32_t kReadOnly;
const volatile uint32_t kReadOnly = 2222;
uint8_t g_untouched[32768];

bool check(bool ok, const char* what, long value = 0) {
    ++g_checks;
    if (ok) return true;
    ++g_bad;
    printf("[debugtest] %s failed (%ld)\n", what, value);
    return false;
}

void sleep_ms(long ms) {
    const timespec t{ms / 1000, ms % 1000 * 1000000};
    nanosleep(&t, nullptr);
}

// Waits a limited time for another process.
template <class Fn>
bool soon(Fn fn) {
    for (int i = 0; i < 300; ++i) {
        if (fn()) return true;
        sleep_ms(10);
    }
    return false;
}

[[gnu::noinline, gnu::aligned(64)]] uint32_t answer() {
    asm volatile("" ::: "memory");
    return 41;
}
[[gnu::noinline, gnu::aligned(64)]] uint32_t other_answer() {
    asm volatile("" ::: "memory");
    return 42;
}
[[noreturn, gnu::noinline]] void landing() {
    g_shared->value = 77;
    _exit(77);
}
uint32_t (*volatile g_answer)() = answer; // the compiler must not know the result
uintptr_t code(uint32_t (*fn)()) { return reinterpret_cast<uintptr_t>(fn); }

[[noreturn]] void busy(uint32_t i) {
    while (g_shared->go == 0) g_shared->count[i] = g_shared->count[i] + 1;
    _exit(static_cast<int>(g_private == 1111 && kReadOnly == 2222 ? g_answer() : 90));
}

template <class Fn>
pid_t start(Fn fn) {
    memset(const_cast<uint32_t*>(g_shared->count), 0, sizeof(g_shared->count));
    g_shared->go = 0;
    g_shared->value = 0;
    g_shared->signals = 0;
    const pid_t pid = fork();
    if (pid == 0) {
        fn();
        _exit(99);
    }
    check(pid > 0, "fork", errno);
    return pid;
}

bool moves(const volatile uint32_t& n) {
    const uint32_t before = n;
    return soon([&] { return n != before; });
}
bool stands(const volatile uint32_t& n) {
    const uint32_t before = n;
    sleep_ms(30);
    return n == before;
}

unsigned now_us() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<unsigned>(t.tv_sec) * 1000000u + static_cast<unsigned>(t.tv_nsec / 1000);
}

int exit_code(pid_t pid) {
    int st = -1;
    return waitpid(pid, &st, 0) == pid ? st : -1;
}

bool expect(dbg::Process& p, uint32_t kind, abi::DebugEvent& ev, const char* what) {
    ev = {};
    const int32_t rc = p.wait(ev, 3000);
    return check(rc == 0 && ev.kind == kind, what, rc != 0 ? rc : static_cast<long>(ev.kind));
}

bool attach(dbg::Process& p, abi::DebugEvent& ev) {
    const int32_t rc = p.attach();
    return check(rc == 0, "attach", rc) && expect(p, abi::kDebugStopped, ev, "stop after attach") && check(ev.pid == p.pid(), "event pid", ev.pid);
}

void running_process() {
    const pid_t pid = start([] { busy(0); });
    check(moves(g_shared->count[0]), "child runs");
    dbg::Process p(g_ring, static_cast<uint32_t>(pid));
    abi::DebugEvent ev{};
    check(p.stop() == abi::kErrPerm, "stop without attaching");
    if (!attach(p, ev)) return;
    check(stands(g_shared->count[0]), "stopped process stands");
    check(p.attach() == abi::kErrBusy, "attach twice");
    check(p.wait(ev, 20) == abi::kErrTimedOut, "time limit of wait");

    // Its CPU sleeps by now and has to be woken.
    unsigned slowest = 0;
    for (int i = 0; i < 5; ++i) {
        sleep_ms(15);
        const uint32_t before = g_shared->count[0];
        const unsigned t0 = now_us();
        check(p.cont() == 0, "continue");
        while (g_shared->count[0] == before && now_us() - t0 < 1000000u)
            for (volatile int spin = 0; spin < 1000;) spin = spin + 1;
        const unsigned dt = now_us() - t0;
        if (dt > slowest) slowest = dt;
        if (!(p.stop() == 0 && expect(p, abi::kDebugStopped, ev, "stop again"))) return;
    }
    check(slowest < 200000u, "time to continue", slowest);
    printf("[debugtest] continued within %u us\n", slowest);

    const pid_t sibling = fork(); // shares pages with the process, over their parent
    if (sibling == 0) busy(1);
    abi::DebugInfo info{};
    usr::Vec<abi::DebugThread> threads;
    check(p.info(info, &threads) == 1 && info.pid == static_cast<uint32_t>(pid) && info.parent == static_cast<uint32_t>(getpid()), "info");
    check(threads.size() == 1 && threads[0].tid == info.pid && threads[0].state == 'T', "thread state", threads.empty() ? 0 : threads[0].state);
    check(usr::str_eq(info.name, "debugtest"), "name");

    usr::Vec<abi::DebugReg> regs;
    const int32_t n = p.regs(p.pid(), regs), pc = dbg::find_reg(regs, abi::kDebugRegPc), sp = dbg::find_reg(regs, abi::kDebugRegSp);
    check(n > 8 && pc >= 0 && sp >= 0, "registers", n);
    if (pc >= 0) check(regs[pc].value >= info.code_lo && regs[pc].value < info.code_hi && regs[pc].value == ev.pc, "pc in the program");

    // Memory: changes are private to the process, also in pages it shares with parent and sibling
    const auto priv = reinterpret_cast<uintptr_t>(&g_private), ro = reinterpret_cast<uintptr_t>(&kReadOnly);
    uint32_t v = 0;
    check(p.read(priv, &v, sizeof(v)) == sizeof(v) && v == 1111, "read data", v);
    v = 3333;
    check(p.write(priv, &v, sizeof(v)) == sizeof(v), "write data");
    check(p.write(ro, &v, sizeof(v)) == sizeof(v), "write read-only data");
    v = 0;
    check(p.read(ro, &v, sizeof(v)) == sizeof(v) && v == 3333, "read back", v);
    check(g_private == 1111 && kReadOnly == 2222, "own memory unchanged");
    v = 1111;
    p.write(priv, &v, sizeof(v));
    v = 2222;
    p.write(ro, &v, sizeof(v));
    uint8_t text[32];
    check(p.read(code(other_answer), text, sizeof(text)) == sizeof(text) && memcmp(text, reinterpret_cast<void*>(code(other_answer)), sizeof(text)) == 0, "read code");
    check(p.write(code(answer), text, sizeof(text)) == sizeof(text), "write code");
    check(g_answer() == 41, "own code unchanged");

    uint8_t block[8192];
    const auto blank = ((reinterpret_cast<uintptr_t>(g_untouched) + 16383u) & ~uintptr_t{8191}) - 100u; // across two pages
    memset(block, 1, sizeof(block));
    check(p.read(blank, block, sizeof(block)) == sizeof(block) && block[0] == 0 && block[sizeof(block) - 1] == 0, "read untouched memory");
    memset(block, 5, sizeof(block));
    check(p.write(blank, block, sizeof(block)) == sizeof(block), "write untouched memory");
    memset(block, 1, sizeof(block));
    check(p.read(blank, block, sizeof(block)) == sizeof(block) && block[0] == 5 && block[sizeof(block) - 1] == 5, "read it back");
    check(*reinterpret_cast<uint8_t*>(blank + 100u) == 0, "own untouched memory unchanged");
    check(p.read(16, block, 4) == 0, "read unmapped memory");
    const auto shared = reinterpret_cast<uintptr_t>(g_shared);
    const uint32_t count = g_shared->count[0];
    check(p.read(shared + __builtin_offsetof(Shared, count), &v, sizeof(v)) == sizeof(v) && v == count, "read shared memory");
    check(p.write(shared + __builtin_offsetof(Shared, value), &v, sizeof(v)) == 0, "shared memory is not written");

    check(p.cont() == 0, "continue");
    check(moves(g_shared->count[0]), "continued process runs");
    g_shared->go = 1;
    if (expect(p, abi::kDebugExit, ev, "exit event")) check(ev.code == 42, "exit code in the event", ev.code);
    check(p.wait(ev, 20) == abi::kErrNoEnt, "wait after the exit");
    check(exit_code(pid) == 42, "changed code ran");
    check(exit_code(sibling) == 41, "code of the sibling unchanged");
}

// A process in a system call: what it waits for may come while it is stopped, and is not lost.
void blocked_process() {
    int data[2];
    if (!check(pipe(data) == 0, "pipe")) return;
    const pid_t pid = start([&] {
        char c = 0;
        g_shared->count[0] = 1;
        const ssize_t n = read(data[0], &c, 1);
        _exit(n == 1 ? c : 98);
    });
    dbg::Process p(g_ring, static_cast<uint32_t>(pid));
    abi::DebugInfo info{};
    usr::Vec<abi::DebugThread> threads;
    abi::DebugEvent ev{};
    soon([] { return g_shared->count[0] != 0; });
    sleep_ms(20);
    if (!attach(p, ev)) return;
    check(p.info(info, &threads) == 1 && threads[0].state == 'B', "blocked state", threads.empty() ? 0 : threads[0].state);
    p.cont();
    sleep_ms(20);
    check(p.wait(ev, 10) == abi::kErrTimedOut, "still blocked");
    check(p.stop() == 0 && expect(p, abi::kDebugStopped, ev, "stop again"), "stop");
    const char c = 55;
    check(write(data[1], &c, 1) == 1, "write");
    sleep_ms(30);
    check(waitpid(pid, nullptr, WNOHANG) == 0, "stopped reader stays");
    check(p.detach() == 0, "detach");
    check(exit_code(pid) == 55, "read result after the stop");
    close(data[0]);
    close(data[1]);
}

// Registers: any address of the program can be continued at, but no privilege gained.
void registers() {
    const pid_t pid = start([] { busy(0); });
    dbg::Process p(g_ring, static_cast<uint32_t>(pid));
    abi::DebugEvent ev{};
    moves(g_shared->count[0]);
    if (!attach(p, ev)) return;
#if defined(__x86_64__) || defined(__i386__)
    constexpr uint64_t kOpen = 0xCD5;
#elif defined(__aarch64__)
    constexpr uint64_t kOpen = 0xF0000000;
#elif defined(__sparc__)
    constexpr uint64_t kOpen = 0xFF00000000;
#else
    constexpr uint64_t kOpen = 0;
#endif
    usr::Vec<abi::DebugReg> regs, after;
    p.regs(p.pid(), regs);
    for (uint32_t i = 0; i < regs.size(); ++i) {
        if (regs[i].role != abi::kDebugRegStatus || usr::str_eq(regs[i].name, "cr") || usr::str_eq(regs[i].name, "xer")) continue;
        (void)p.set_reg(p.pid(), i, static_cast<uintptr_t>(~regs[i].value));
        p.regs(p.pid(), after);
        check((((after[i].value ^ regs[i].value) & ~kOpen)) == 0, regs[i].name, static_cast<long>(after[i].value));
        (void)p.set_reg(p.pid(), i, regs[i].value);
    }
    const int32_t pc = dbg::find_reg(regs, abi::kDebugRegPc);
    check(p.set_reg(p.pid(), static_cast<uint32_t>(pc), 64) == abi::kErrInval, "pc outside of user space");
    check(p.set_reg(p.pid(), static_cast<uint32_t>(regs.size()), 0) == abi::kErrInval, "register index");
    check(p.set_pc(p.pid(), reinterpret_cast<uintptr_t>(landing)) == 0, "set pc");
    p.cont();
    if (expect(p, abi::kDebugExit, ev, "exit after the jump")) check(ev.code == 77 && g_shared->value == 77, "jump", ev.code);
    exit_code(pid);
}

#if defined(__sparc__)
constexpr bool kPageFaults = true; // the CPU reports the page of a fault
#else
constexpr bool kPageFaults = false;
#endif

void faults() {
    auto fault = [] {
        *reinterpret_cast<volatile uint32_t*>(uintptr_t{64}) = 1;
        _exit(97);
    };
    auto held = [&] {
        while (g_shared->go == 0) sleep_ms(1);
        fault();
    };
    for (int round = 0; round < 2; ++round) {
        const pid_t pid = start(held);
        dbg::Process p(g_ring, static_cast<uint32_t>(pid));
        abi::DebugEvent ev{};
        if (!attach(p, ev)) return;
        p.cont();
        g_shared->go = 1;
        if (!expect(p, abi::kDebugFault, ev, "fault event")) return;
        check(ev.addr == (kPageFaults ? 0 : 64) && ev.tid == ev.pid, "fault address", static_cast<long>(ev.addr));
        if (round == 0) {
            check(p.set_pc(p.pid(), reinterpret_cast<uintptr_t>(landing)) == 0 && p.cont() == 0, "continue elsewhere");
            if (expect(p, abi::kDebugExit, ev, "exit after the fault")) check(ev.code == 77, "exit code", ev.code);
            exit_code(pid);
        } else {
            check(p.detach() == 0, "detach");
            const int st = exit_code(pid);
            check(st != 97 && st > 0, "fault without debugger", st);
        }
    }
}

// The debugger ends without detaching, in the second round by a fault.
void debugger_ends() {
    for (int round = 0; round < 2; ++round) {
        const pid_t debugger = start([&] {
            const pid_t target = fork();
            if (target == 0) busy(0);
            g_shared->value = static_cast<uint32_t>(target);
            usr::ring_init(g_ring);
            dbg::Process p(g_ring, static_cast<uint32_t>(target));
            abi::DebugEvent ev{};
            if (!moves(g_shared->count[0]) || !attach(p, ev)) _exit(1);
            if (!stands(g_shared->count[0])) _exit(2);
            g_shared->signals = 1;
            sleep_ms(30);
            if (round == 1) *reinterpret_cast<volatile uint32_t*>(uintptr_t{64}) = 1;
            _exit(0);
        });
        check(soon([] { return g_shared->signals == 1; }), "second debugger attaches");
        dbg::Process p(g_ring, g_shared->value);
        const int32_t rc = p.attach();
        check(rc == abi::kErrPerm || rc == abi::kErrBusy, "process of another", rc);
        const int st = exit_code(debugger);
        check(round == 0 ? st == 0 : st > 2, "debugger", st);
        check(moves(g_shared->count[0]), "process runs after its debugger ended");
        g_shared->go = 1;
        check(soon([] { return stands(g_shared->count[0]); }), "it ends");
    }
}

void refused(bool super) {
    dbg::Process me(g_ring, static_cast<uint32_t>(getpid())), none(g_ring, 0x3FFFFFFF), init(g_ring, 0), service(g_ring, 5);
    check(me.attach() == abi::kErrInval, "attach to oneself");
    check(init.attach() == abi::kErrInval, "attach to init");
    check(none.attach() == abi::kErrNoEnt, "attach to nobody");
    abi::DebugEvent ev{};
    if (!super) check(service.attach() == abi::kErrPerm, "attach to a service");
    // A child cannot debug its parent, and no process its debugger.
    const pid_t pid = start([] {
        while (g_shared->go == 0) sleep_ms(1);
        usr::ring_init(g_ring);
        _exit(dbg::Process(g_ring, g_parent).attach() == abi::kErrPerm ? 1 : 2);
    });
    dbg::Process p(g_ring, static_cast<uint32_t>(pid));
    if (!attach(p, ev)) return;
    p.cont();
    g_shared->go = 1;
    if (expect(p, abi::kDebugExit, ev, "exit of the child")) check(ev.code == 1, "attach to the parent", ev.code);
    exit_code(pid);
    if (!super) return;

    char mod[] = "debugtest", args[48];
    const int len = snprintf(args, sizeof(args), "debugtest attach %u", g_parent);
    abi::Sqe sp = usr::make_sqe(abi::OpCode::kSpawn, abi::kCapSuper, reinterpret_cast<uintptr_t>(mod), sizeof(mod) - 1, abi::kSpawnStopped, 0);
    sp.aux[0] = reinterpret_cast<uintptr_t>(args);
    sp.aux[1] = static_cast<uint64_t>(len);
    const int32_t id = usr::ring_call(g_ring, sp);
    dbg::Process other(g_ring, static_cast<uint32_t>(id));
    if (!check(id > 0, "spawn", id) || !attach(other, ev)) return;
    other.cont();
    check(other.wait(ev, 30) == abi::kErrTimedOut, "stopped by the spawn flag");
    kill(id, abi::kSigCont);
    if (expect(other, abi::kDebugExit, ev, "exit of the other")) check(ev.code == 1, "attach to the debugger", ev.code);
    exit_code(id);

    // A request to a stopped service is answered after it continues.
    const pid_t client = start([] {
        while (g_shared->go == 0) sleep_ms(1);
        const int fd = open("/fs/debugtest", O_CREAT | O_RDWR | O_TRUNC, 0644);
        g_shared->value = 1;
        const bool ok = fd >= 0 && write(fd, "held", 4) == 4 && close(fd) == 0 && unlink("/fs/debugtest") == 0;
        _exit(ok ? 12 : 13);
    });
    abi::DebugInfo info{};
    uint32_t server = 0;
    for (uint32_t id = 1; id < 4000 && server == 0; ++id) {
        dbg::Process s(g_ring, id);
        if (s.attach() != 0) continue;
        s.info(info);
        if (usr::str_eq(info.name, "fs-srv")) server = id;
        else s.detach();
    }
    dbg::Process s(g_ring, server);
    if (!check(server != 0, "find the service") || !expect(s, abi::kDebugStopped, ev, "stop the service")) return;
    g_shared->go = 1;
    sleep_ms(50);
    check(g_shared->value == 0, "client waits for the stopped service");
    check(s.detach() == 0 && exit_code(client) == 12, "client is answered");
}

void* count_thread(void* arg) {
    const auto i = reinterpret_cast<uintptr_t>(arg);
    while (g_shared->go == 0) g_shared->count[i] = g_shared->count[i] + 1;
    return nullptr;
}

void threads() {
    const pid_t pid = start([] {
        pthread_t t[3];
        for (uintptr_t i = 0; i < 3; ++i) pthread_create(&t[i], nullptr, count_thread, reinterpret_cast<void*>(i + 1u));
        count_thread(nullptr);
        for (pthread_t& th : t) pthread_join(th, nullptr);
        _exit(33);
    });
    auto all = [] { return g_shared->count[0] && g_shared->count[1] && g_shared->count[2] && g_shared->count[3]; };
    check(soon(all), "threads run");
    dbg::Process p(g_ring, static_cast<uint32_t>(pid));
    abi::DebugEvent ev{};
    if (!attach(p, ev)) return;
    uint32_t sum = 0;
    for (int i = 0; i < 4; ++i) sum += g_shared->count[i];
    sleep_ms(30);
    for (int i = 0; i < 4; ++i) sum -= g_shared->count[i];
    check(sum == 0, "all threads stand");
    abi::DebugInfo info{};
    usr::Vec<abi::DebugThread> list;
    usr::Vec<abi::DebugReg> regs;
    check(p.info(info, &list) == 4 && list.size() == 4, "thread list", static_cast<long>(list.size()));
    for (size_t i = 0; i < list.size(); ++i) check(p.regs(list[i].tid, regs) > 8, "thread registers");
    if (list.size() == 4) {
        uint32_t before[4], moved = 0;
        for (int i = 0; i < 4; ++i) before[i] = g_shared->count[i];
        check(p.cont_thread(list[1].tid) == 0, "continue a thread");
        check(soon([&] {
            moved = 0;
            for (int i = 0; i < 4; ++i) moved += g_shared->count[i] != before[i];
            return moved != 0;
        }) && moved == 1, "one thread runs", moved);
        check(p.regs(list[1].tid, regs) == abi::kErrBusy, "registers of a running thread");
    }
    check(p.stop() == 0 && expect(p, abi::kDebugStopped, ev, "stop the threads"), "stop");
    p.cont();
    check(moves(g_shared->count[0]) && moves(g_shared->count[2]), "all threads run");
    g_shared->go = 1;
    if (expect(p, abi::kDebugExit, ev, "exit with threads")) check(ev.code == 33, "exit code", ev.code);
    exit_code(pid);
}

void fork_and_exec() {
    const pid_t pid = start([] {
        while (g_shared->go == 0) sleep_ms(1);
        const pid_t child = fork();
        if (child == 0) {
            g_shared->count[1] = 1;
            _exit(static_cast<int>(g_private - 1111u));
        }
        const int st = exit_code(child);
        if (st != 5) _exit(st);
        char* const argv[] = {const_cast<char*>("hello"), nullptr};
        execv("/fs/bin/hello", argv);
        _exit(96);
    });
    dbg::Process p(g_ring, static_cast<uint32_t>(pid)), any(g_ring, 0);
    abi::DebugEvent ev{};
    if (!attach(p, ev)) return;
    uint32_t v = 1116;
    p.write(reinterpret_cast<uintptr_t>(&g_private), &v, sizeof(v));
    p.cont();
    g_shared->go = 1;
    if (!expect(any, abi::kDebugFork, ev, "fork event")) return;
    check(ev.code == p.pid() && ev.pid != p.pid() && g_shared->count[1] == 0, "child before it runs", ev.code);
    dbg::Process child(g_ring, ev.pid);
    v = 0;
    check(child.read(reinterpret_cast<uintptr_t>(&g_private), &v, sizeof(v)) == sizeof(v) && v == 1116, "memory of the child", v);
    check(child.detach() == 0, "detach the child");
    if (!expect(p, abi::kDebugExec, ev, "exec event")) return;
    abi::DebugInfo info{};
    p.info(info);
    check(ev.pc >= info.code_lo && ev.pc < info.code_hi && !usr::str_eq(info.name, "debugtest"), "new program", static_cast<long>(ev.pc));
    p.cont();
    if (expect(p, abi::kDebugExit, ev, "exit of the new program")) check(ev.code == 0, "its exit code", ev.code);
    exit_code(pid);
}

void count_signal(uintptr_t) {
    g_shared->signals = g_shared->signals + 1;
    abi::IoRing ring;
    usr::ring_init(ring);
    usr::ring_push(ring, usr::make_sqe(abi::OpCode::kSigReturn, 0, 0, 0, 0, 0));
    abi::sys_ring_enter(&ring, 0);
    for (;;) {}
}

void signals() {
    const pid_t pid = start([] {
        usr::ring_call(g_ring, usr::make_sqe(abi::OpCode::kSigAction, abi::kSigUsr1, reinterpret_cast<uintptr_t>(count_signal), 0, 0, 0));
        g_shared->value = 1;
        busy(0);
    });
    soon([] { return g_shared->value == 1; });
    dbg::Process p(g_ring, static_cast<uint32_t>(pid));
    abi::DebugEvent ev{};
    if (!attach(p, ev)) return;
    kill(pid, abi::kSigUsr1);
    kill(pid, abi::kSigCont);
    check(stands(g_shared->count[0]) && g_shared->signals == 0, "signals wait");
    p.cont();
    check(soon([] { return g_shared->signals == 1; }) && moves(g_shared->count[0]), "signal after the stop");
    p.stop();
    if (!expect(p, abi::kDebugStopped, ev, "stop")) return;
    kill(pid, SIGKILL);
    expect(p, abi::kDebugExit, ev, "killed while stopped");
    const int st = exit_code(pid);
    check(st != 41 && st > 0, "status of the killed process", st);
}

} // namespace

// debugtest [super]: the argument tells that it has kCapSuper, and "attach" that it runs under another debugtest
extern "C" int main(int argc, char** argv) {
    const bool super = argc > 1 && strcmp(argv[1], "super") == 0;
    usr::ring_init(g_ring);
    usr::init_heap(&g_ring);
    g_parent = static_cast<uint32_t>(getpid());
    if (argc > 2 && strcmp(argv[1], "attach") == 0)
        return dbg::Process(g_ring, static_cast<uint32_t>(strtoul(argv[2], nullptr, 10))).attach() == abi::kErrInval ? 1 : 2;
    g_shared = static_cast<Shared*>(mmap(nullptr, sizeof(Shared), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0));
    if (g_shared == MAP_FAILED) {
        printf("[debugtest] setup failed, errno=%d\n", errno);
        return 2;
    }
    refused(super);
    debugger_ends();
    if (!super) {
        running_process();
        blocked_process();
        registers();
        faults();
        threads();
        fork_and_exec();
        signals();
    }
    printf("[debugtest] %s: checks=%d failed=%d\n", super ? "super" : "parent", g_checks, g_bad);
    return g_bad == 0 ? 0 : 1;
}
