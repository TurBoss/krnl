// On-board CNC controller: start, stop and inspect cnc_host / cnc_panel / feed
// Copyright (C) 2026 TurBoss <j.l.toledano.l@gmail.com>
// SPDX-License-Identifier: GPL-2.0-only

#include "../common/ring_client.h"
#include "../common/read_all.h"
#include "usr/usr.h"

namespace {

abi::IoRing g_ring;

constexpr const char* kRegistry = "/ext2/cnc_hal.cnc_hal";
constexpr const char* kMachineConfig = "/boot/cnc_machine.json";
constexpr const char* kBootGcode = "/boot/cnc_arc.ngc";
constexpr const char* kFatGcode = "/fat/cnc_arc.ngc";
constexpr const char* kRegion = "cnc_hal";
constexpr int kMaxTasks = 128;

enum class Comp { kAll, kHal, kPanel, kFeed };

struct Task {
    uint32_t pid;
    char name[24];
    char state;
};

void out(const char* s) {
    (void)usr::ring_call(g_ring, usr::make_sqe(abi::OpCode::kWrite, 1,
                                              reinterpret_cast<uintptr_t>(s),
                                              static_cast<uint32_t>(usr::cstr_len(s)), 0, 0));
}

bool same(const char* a, const char* b) {
    if (!a || !b) return false;
    while (*a && *a == *b) { ++a; ++b; }
    return *a == '\0' && *b == '\0';
}

bool same_n(const char* a, size_t n, const char* b) {
    if (usr::cstr_len(b) != n) return false;
    for (size_t i = 0; i < n; ++i)
        if (a[i] != b[i]) return false;
    return true;
}

bool is_app(const char* name) {
    return same(name, "cnc_host") || same(name, "cnc_panel") || same(name, "feed");
}

bool matches(const char* name, Comp c) {
    if (c == Comp::kAll) return is_app(name);
    if (c == Comp::kHal) return same(name, "cnc_host");
    if (c == Comp::kPanel) return same(name, "cnc_panel");
    return same(name, "feed");
}

bool parse_comp(const char* s, Comp* out) {
    if (!s || s[0] == '\0' || same(s, "all")) { *out = Comp::kAll; return true; }
    if (same(s, "hal") || same(s, "host") || same(s, "cnc_host")) { *out = Comp::kHal; return true; }
    if (same(s, "panel") || same(s, "cnc_panel")) { *out = Comp::kPanel; return true; }
    if (same(s, "feed")) { *out = Comp::kFeed; return true; }
    return false;
}

int scan_tasks(Task* tasks, int cap) {
    usr::Vec<char> ps;
    if (!usr::read_all(g_ring, "/proc/ps", ps)) return 0;
    const char* p = ps.data();
    const char* const end = p + ps.size();
    int n = 0;
    while (p < end && n < cap) {
        while (p < end && (*p == ' ' || *p == '\n' || *p == '\t')) ++p;
        if (p >= end || *p != '#') break;
        ++p;
        uint32_t pid = 0;
        while (p < end && *p >= '0' && *p <= '9') pid = pid * 10u + static_cast<uint32_t>(*p++ - '0');
        while (p < end && (*p == ' ' || *p == '\t')) ++p;
        char name[24];
        int nl = 0;
        while (p < end && *p != ' ' && *p != '\n' && *p != '\t' && nl + 1 < static_cast<int>(sizeof(name))) {
            name[nl++] = *p++;
        }
        name[nl] = '\0';
        while (p < end && (*p == ' ' || *p == '\t')) ++p;
        char st = '?';
        if (p < end) st = *p++;
        while (p < end && *p != ' ' && *p != '\n' && *p != '\t') ++p;
        if (pid != 0) {
            tasks[n].pid = pid;
            for (int i = 0; i < nl; ++i) tasks[n].name[i] = name[i];
            tasks[n].name[nl] = '\0';
            tasks[n].state = st;
            ++n;
        }
    }
    return n;
}

int count_comp(Comp c) {
    Task tasks[kMaxTasks];
    const int n = scan_tasks(tasks, kMaxTasks);
    int count = 0;
    for (int i = 0; i < n; ++i) {
        if (tasks[i].state == 'Z' || !matches(tasks[i].name, c)) continue;
        ++count;
    }
    return count;
}

const char* gcode_path() {
    // Edits saved by the panel go to /fat so they persist and are picked up by
    // feed and the next cnc restart; otherwise use the built-in sample.
    usr::Vec<char> v;
    if (usr::read_all(g_ring, kFatGcode, v) && v.size() > 1) return kFatGcode;
    return kBootGcode;
}

bool registry_info(uint64_t* shm_id) {
    usr::Vec<char> v;
    if (!usr::read_all(g_ring, kRegistry, v) || v.size() < 25) return false;
    const unsigned char* p = reinterpret_cast<const unsigned char*>(v.data());
    if (p[0] != 'C' || p[1] != 'N' || p[2] != 'C' || p[3] != '1') return false;
    uint64_t id = 0;
    for (int i = 0; i < 8; ++i) id |= static_cast<uint64_t>(p[8 + i]) << (i * 8);
    if (id == 0 || id > 0x7fffffffULL) return false;
    if (shm_id) *shm_id = id;
    return true;
}

bool set_hal_stop() {
    uint64_t id = 0;
    if (!registry_info(&id)) return false;
    const uintptr_t va = usr::shm_map(g_ring, static_cast<uint32_t>(id), 0);
    if (va == 0) return false;
    volatile uint32_t* hdr = reinterpret_cast<volatile uint32_t*>(va);
    hdr[5] = 1; // Hdr.stop (magic, version, size, count, data_used, stop)
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    usr::shm_unmap(g_ring, static_cast<uint32_t>(id));
    return true;
}

void unlink_registry() {
    usr::ring_call(g_ring, usr::make_sqe(abi::OpCode::kUnlink, 0,
                                         reinterpret_cast<uintptr_t>(kRegistry),
                                         static_cast<uint32_t>(usr::cstr_len(kRegistry)), 0, 0));
}

int32_t spawn_module(const char* mod, const char* const* argv, int argc) {
    char args[384];
    size_t len = 0;
    for (int i = 0; i < argc; ++i) {
        const size_t n = usr::cstr_len(argv[i]) + 1u;
        if (len + n > sizeof(args)) return abi::kErrTooBig;
        for (size_t k = 0; k < n; ++k) args[len + k] = argv[i][k];
        len += n;
    }
    const int32_t nullfd = usr::p9_open(g_ring, "/dev/null", abi::kOpenRead | abi::kOpenWrite);
    abi::Sqe sq = usr::make_sqe(abi::OpCode::kSpawn, 0, reinterpret_cast<uintptr_t>(mod),
                                static_cast<uint32_t>(usr::cstr_len(mod)), abi::kSpawnArgv, 0);
    sq.aux[0] = reinterpret_cast<uintptr_t>(args);
    sq.aux[1] = len;
    if (nullfd >= 0) sq.aux[2] = abi::spawn_stdio(nullfd, nullfd, nullfd);
    const int32_t tid = usr::ring_call(g_ring, sq);
    if (nullfd >= 0) usr::close(g_ring, nullfd);
    return tid;
}

void kill_task(uint32_t pid) {
    const int32_t r = usr::ring_call(g_ring, usr::make_sqe(abi::OpCode::kSignal, pid, 0, 0, abi::kSigKill, 0));
    if (r < 0) {
        (void)usr::ring_call(g_ring, usr::make_sqe(abi::OpCode::kKill, pid, 0, 0, 0, 0));
    }
}

void signal_comp(Comp c) {
    Task tasks[kMaxTasks];
    const int n = scan_tasks(tasks, kMaxTasks);
    for (int i = 0; i < n; ++i) {
        if (tasks[i].state == 'Z' || !matches(tasks[i].name, c)) continue;
        kill_task(tasks[i].pid);
    }
}

void print_status(Comp c) {
    Task tasks[kMaxTasks];
    const int n = scan_tasks(tasks, kMaxTasks);
    int count = 0;
    for (int i = 0; i < n; ++i) {
        if (tasks[i].state == 'Z' || !matches(tasks[i].name, c)) continue;
        char line[96];
        size_t pos = usr::append_str(line, 0, "cnc: ");
        pos = usr::append_str(line, pos, tasks[i].name);
        pos = usr::append_str(line, pos, " pid=");
        pos = usr::append_uint(line, pos, tasks[i].pid);
        pos = usr::append_str(line, pos, " state=");
        if (pos + 2 < sizeof(line)) {
            line[pos++] = tasks[i].state;
            line[pos++] = '\n';
            line[pos] = '\0';
            out(line);
        }
        ++count;
    }
    if (count == 0) out("cnc: stopped\n");
}

int start_hal() {
    if (count_comp(Comp::kHal) > 0) {
        out("cnc: hal already running\n");
        return 0;
    }
    unlink_registry();
    const char* host_argv[] = {"cnc_host", kMachineConfig, "--region", kRegion};
    const int32_t host = spawn_module("cnc_host", host_argv, 4);
    if (host < 0) {
        out("cnc: cannot start cnc_host\n");
        return 1;
    }
    bool ready = false;
    for (int i = 0; i < 150; ++i) {
        if (registry_info(nullptr)) { ready = true; break; }
        if (count_comp(Comp::kHal) == 0) break;
        usr::sleep_ms(g_ring, 20);
    }
    if (!ready) {
        out("cnc: cnc_host did not create the HAL region\n");
        signal_comp(Comp::kHal);
        return 1;
    }
    char line[96];
    size_t pos = usr::append_str(line, 0, "cnc: started cnc_host=");
    pos = usr::append_uint(line, pos, static_cast<uint64_t>(host));
    pos = usr::append_str(line, pos, "\n");
    line[pos] = '\0';
    out(line);
    return 0;
}

int start_panel() {
    if (count_comp(Comp::kPanel) > 0) {
        out("cnc: cnc_panel already running\n");
        return 0;
    }
    if (!registry_info(nullptr))
        out("cnc: warning: hal not running, cnc_panel starts offline\n");
    const char* gcode = gcode_path();
    const char* panel_argv[] = {"cnc_panel", "--gcode", gcode, "--region", kRegion};
    const int32_t panel = spawn_module("cnc_panel", panel_argv, 5);
    if (panel < 0) {
        out("cnc: cannot start cnc_panel\n");
        return 1;
    }
    char line[96];
    size_t pos = usr::append_str(line, 0, "cnc: started cnc_panel=");
    pos = usr::append_uint(line, pos, static_cast<uint64_t>(panel));
    pos = usr::append_str(line, pos, "\n");
    line[pos] = '\0';
    out(line);
    return 0;
}

int start_feed() {
    if (count_comp(Comp::kFeed) > 0) {
        out("cnc: feed already running\n");
        return 0;
    }
    if (!registry_info(nullptr)) {
        out("cnc: hal not running (start it with 'cnc start hal')\n");
        return 1;
    }
    const char* gcode = gcode_path();
    const char* feed_argv[] = {"feed", gcode, kRegion};
    const int32_t feed = spawn_module("feed", feed_argv, 3);
    if (feed < 0) {
        out("cnc: cannot start feed\n");
        return 1;
    }
    char line[96];
    size_t pos = usr::append_str(line, 0, "cnc: started feed=");
    pos = usr::append_uint(line, pos, static_cast<uint64_t>(feed));
    pos = usr::append_str(line, pos, "\n");
    line[pos] = '\0';
    out(line);
    return 0;
}

int start_comp(Comp c) {
    if (c == Comp::kHal) return start_hal();
    if (c == Comp::kPanel) return start_panel();
    if (c == Comp::kFeed) return start_feed();
    if (start_hal() != 0) return 1;
    const int panel_rc = start_panel();
    const int feed_rc = start_feed();
    return panel_rc == 0 && feed_rc == 0 ? 0 : 1;
}

int stop_hal() {
    if (count_comp(Comp::kHal) == 0 && !registry_info(nullptr)) {
        out("cnc: hal not running\n");
        return 0;
    }
    const bool signaled_hal = set_hal_stop();
    bool host_stopped = false;
    if (signaled_hal) {
        for (int i = 0; i < 100; ++i) {
            if (count_comp(Comp::kHal) == 0) { host_stopped = true; break; }
            usr::sleep_ms(g_ring, 20);
        }
    }
    if (!host_stopped) signal_comp(Comp::kHal);
    usr::sleep_ms(g_ring, 20);
    signal_comp(Comp::kHal);
    unlink_registry();
    out(host_stopped ? "cnc: stopped hal (hal stop)\n" : "cnc: stopped hal\n");
    return 0;
}

int stop_comp(Comp c) {
    if (c == Comp::kHal) return stop_hal();
    if (c == Comp::kAll) {
        Task tasks[kMaxTasks];
        const int n = scan_tasks(tasks, kMaxTasks);
        bool any = false;
        for (int i = 0; i < n; ++i)
            if (tasks[i].state != 'Z' && is_app(tasks[i].name)) any = true;
        if (!any) {
            unlink_registry();
            out("cnc: not running\n");
            return 0;
        }
        const bool signaled_hal = set_hal_stop();
        signal_comp(Comp::kFeed);
        signal_comp(Comp::kPanel);
        bool host_stopped = false;
        if (signaled_hal) {
            for (int i = 0; i < 100; ++i) {
                if (count_comp(Comp::kHal) == 0) { host_stopped = true; break; }
                usr::sleep_ms(g_ring, 20);
            }
        }
        if (!host_stopped) signal_comp(Comp::kHal);
        usr::sleep_ms(g_ring, 20);
        signal_comp(Comp::kAll);
        unlink_registry();
        out(host_stopped ? "cnc: stopped (hal stop)\n" : "cnc: stopped\n");
        return 0;
    }
    if (count_comp(c) == 0) {
        if (c == Comp::kPanel) out("cnc: cnc_panel not running\n");
        else out("cnc: feed not running\n");
        return 0;
    }
    signal_comp(c);
    if (c == Comp::kPanel) out("cnc: stopped cnc_panel\n");
    else out("cnc: stopped feed\n");
    return 0;
}

void usage() {
    out("usage: cnc start|stop|restart|status [all|hal|panel|feed]\n");
}

bool get_command(char* action, size_t acap, char* comp, size_t ccap) {
    usr::Vec<char> args;
    if (!usr::read_all(g_ring, "/proc/argv", args)) return false;
    const char* const names[] = {"start", "stop", "restart", "status", "help"};
    size_t pos = 0;
    int idx = 0;
    bool have_action = false;
    while (pos < args.size()) {
        const char* tok = args.data() + pos;
        size_t n = 0;
        while (pos + n < args.size() && tok[n] != '\0') ++n;
        if (n > 0) {
            if (idx > 0) {
                if (!have_action) {
                    for (const char* name : names) {
                        if (n < acap && same_n(tok, n, name)) {
                            for (size_t i = 0; i < n; ++i) action[i] = tok[i];
                            action[n] = '\0';
                            have_action = true;
                            break;
                        }
                    }
                } else if (comp[0] == '\0' && n < ccap) {
                    for (size_t i = 0; i < n; ++i) comp[i] = tok[i];
                    comp[n] = '\0';
                    break;
                }
            }
            ++idx;
        }
        pos += n + 1;
    }
    return have_action;
}

int run() {
    char action[16]{};
    char comp_name[16]{};
    if (!get_command(action, sizeof(action), comp_name, sizeof(comp_name))) {
        usage();
        return 1;
    }
    Comp comp = Comp::kAll;
    if (!parse_comp(comp_name, &comp)) {
        out("cnc: unknown component (use all, hal, panel or feed)\n");
        return 1;
    }
    if (same(action, "start")) return start_comp(comp);
    if (same(action, "stop")) return stop_comp(comp);
    if (same(action, "restart")) {
        (void)stop_comp(comp);
        return start_comp(comp);
    }
    if (same(action, "status")) {
        print_status(comp);
        return count_comp(comp) > 0 ? 0 : 1;
    }
    usage();
    return 0;
}

} // namespace

extern "C" [[gnu::section(".text.user_entry")]] void _start(uintptr_t /*task_id*/) {
    usr::ring_init(g_ring);
    usr::init_heap(&g_ring);
    const int rc = run();
    usr::exit(g_ring, static_cast<uint32_t>(rc));
}
