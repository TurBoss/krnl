// Network server: any number of interfaces, IPv4/IPv6 routing, TCP and UDP behind /net
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "net.h"

namespace net {

abi::IoRing g_ring;
uint32_t g_now = 0;
uint32_t g_pid = 0;

namespace {

constexpr uint32_t kIdleMs = 1000;
uint32_t g_timers_at = 0;
int32_t g_time_fd = -1, g_random_fd = -1;

// Milliseconds since boot from the "us=" field of /dev/time.
void read_clock() {
    char t[96];
    const int32_t n = usr::p9_read(g_ring, g_time_fd, t, sizeof(t));
    for (int32_t i = 0; i + 3 < n; ++i) {
        if (t[i] != 'u' || t[i + 1] != 's' || t[i + 2] != '=') continue;
        uint64_t us = 0;
        for (i += 3; i < n && t[i] >= '0' && t[i] <= '9'; ++i) us = us * 10u + static_cast<uint32_t>(t[i] - '0');
        g_now = static_cast<uint32_t>(abi::divmod_u64_u32(us, 1000));
        return;
    }
}

void run_timers() {
    if (!due(g_timers_at)) return;
    g_timers_at = g_now + kIdleMs;
    ifaces_timers();
    routes_timers();
    ip_timers();
    tcp_timers();
    queries_timers();
    files_timers();
}

[[noreturn]] void serve() {
    bool more = true;
    for (;;) {
        read_clock();
        more = poll_all();
        run_timers();
        tcp_flush();
        files_retry();
        tcp_flush();
        abi::IpcMsg msg;
        abi::Sqe recv = usr::make_sqe(abi::OpCode::kIpcRecv, abi::kIpcRecvAny, reinterpret_cast<uintptr_t>(&msg), sizeof(msg), 0, 0);
        const uint32_t wait = due(g_timers_at) ? 0 : g_timers_at - g_now;
        bool blocking = false;
        if (more || !wait) recv.op_flags = abi::kIpcRecvNoWait;
        else blocking = arm_wait(recv, wait);
        const int32_t r = usr::ring_call(g_ring, recv);
        if (r > 0) {
            files_message(msg);
        } else if (blocking) {
            const uint32_t since = g_now;
            read_clock();
            note_wakeup(g_now - since, static_cast<uint32_t>(recv.aux[1]));
        }
    }
}

}

void wake_at(uint32_t t) {
    if (static_cast<int32_t>(t - g_timers_at) < 0) g_timers_at = t;
}

uint32_t random32() {
    uint32_t v = 0;
    if (g_random_fd < 0) g_random_fd = usr::p9_open(g_ring, "/dev/urandom", abi::kOpenRead);
    (void)usr::p9_read(g_ring, g_random_fd, &v, sizeof(v));
    return v;
}

} // namespace net

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t task_id) {
    using namespace net;
    usr::ring_init(g_ring);
    usr::init_heap(&g_ring);
    g_pid = static_cast<uint32_t>(task_id);
    g_time_fd = usr::p9_open(g_ring, "/dev/time", abi::kOpenRead);
    read_clock();
    if (ifaces_init() && files_init()) {
        scan_nics(false);
        serve();
    }
    usr::exit(g_ring, 1);
}
