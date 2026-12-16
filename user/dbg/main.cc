// Command-line debugger for user processes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/ring_client.h"
#include "common/shm_map.h"
#include "libdbg/dbg.h"
#include "libdbg/symbols.h"

#include "libc/ctype.h"
#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/poll.h"
#include "libc/signal.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/sys/wait.h"
#include "libc/unistd.h"

namespace {

using Word = uintptr_t;

abi::IoRing g_ring;
volatile uint32_t g_running = 0; // process that Ctrl-C stops
volatile bool g_interrupted = false;

// Runs while the main ring waits for an event, so it needs its own.
void on_interrupt(uintptr_t) {
    abi::IoRing ring;
    usr::ring_init(ring);
    g_interrupted = true;
    if (g_running != 0) (void)dbg::Process(ring, g_running).stop();
    usr::ring_push(ring, usr::make_sqe(abi::OpCode::kSigReturn, 0, 0, 0, 0, 0));
    abi::sys_ring_enter(&ring, 0);
    for (;;) {}
}

const char* error_text(int32_t rc) {
    switch (rc) {
        case abi::kErrInval: return "invalid";
        case abi::kErrNoEnt: return "does not exist";
        case abi::kErrPerm: return "not permitted";
        case abi::kErrNoMem: return "out of memory";
        case abi::kErrNotImpl: return "not supported by this CPU";
        case abi::kErrExists: return "exists already";
        case abi::kErrBusy: return "busy, or has a debugger";
        case abi::kErrTimedOut: return "timed out";
        default: return "failed";
    }
}

class Tool {
public:
    Tool(uint32_t pid, bool child) : s_(g_ring, pid), tid_(pid), child_(child) {}

    bool attach() {
        abi::DebugEvent ev{};
        int32_t rc = s_.attach();
        if (rc == 0) rc = s_.next(ev);
        if (rc != 0) {
            printf("dbg: process %u: %s\n", s_.pid(), error_text(rc));
            return false;
        }
        active_ = true;
        s_.info(info_);
        if (!child_) show(ev);
        return true;
    }

    // Lets the child go on to the new program.
    bool start(const char* path) {
        abi::DebugEvent ev{};
        if (s_.resume() != 0 || s_.next(ev) != 0 || ev.kind != abi::kDebugExec) {
            active_ = false;
            int st = 0;
            waitpid(static_cast<pid_t>(s_.pid()), &st, 0);
            return false;
        }
        s_.info(info_);
        syms_.load(path, info_.code_lo, info_.code_hi);
        show(ev);
        return true;
    }

    bool symbols(const char* path) {
        if (syms_.load(path, info_.code_lo, info_.code_hi)) return true;
        printf("%s: no symbols of this program\n", path);
        return false;
    }

    // Returns false if the command failed.
    bool command(const char* text);
    bool done() const { return quit_; }
    void leave() {
        if (!active_) return;
        active_ = false;
        s_.release();
        printf("process %u continues\n", s_.pid());
    }

private:
    struct Command {
        const char *name, *brief, *args, *help;
        bool (Tool::*run)();
        bool needs_process;
    };
    static const Command kCommands[];

    size_t count() const { return words_.size(); }
    const char* arg(size_t i) const { return i < words_.size() ? words_[i] : ""; }

    void where(uint64_t addr) const {
        uint64_t offset = 0;
        const char* name = syms_.name_of(addr, offset);
        printf("0x%llx", static_cast<unsigned long long>(addr));
        if (name) printf(" %s+0x%llx", name, static_cast<unsigned long long>(offset));
    }

    void show(const abi::DebugEvent& ev) {
        tid_ = ev.tid;
        if (ev.kind == abi::kDebugExit) {
            active_ = false;
            if (child_) {
                int st = 0;
                waitpid(static_cast<pid_t>(s_.pid()), &st, 0);
            }
            printf("process %u ended, code %u\n", ev.pid, ev.code);
            return;
        }
        static constexpr const char* kTexts[] = {"event", "stopped", "fault", "exit", "new process", "program started", "breakpoint", "step"};
        printf("thread %u: %s at ", ev.tid, ev.kind < sizeof(kTexts) / sizeof(kTexts[0]) ? kTexts[ev.kind] : kTexts[0]);
        if (ev.kind == abi::kDebugExec) s_.info(info_);
        where(ev.pc);
        if (ev.kind == abi::kDebugFault) printf(", cause 0x%x, address 0x%llx", ev.code, static_cast<unsigned long long>(ev.addr));
        printf("\n");
    }

    bool failed(const char* what, int32_t rc) const {
        if (rc >= 0) return true;
        printf("%s: %s\n", what, error_text(rc));
        return false;
    }

    // number, symbol or $register, followed by any number of +number and -number
    bool value(const char* text, uint64_t& out) {
        size_t len = 0;
        while (text[len] != '\0' && text[len] != '+' && text[len] != '-') ++len;
        usr::Vec<char> base;
        if (len == 0 || !base.append(text, len) || !base.push('\0')) return unknown(text);
        char* end = nullptr;
        if (isdigit(static_cast<unsigned char>(text[0]))) {
            out = strtoull(base.data(), &end, 0);
            if (*end != '\0') return unknown(text);
        } else if (text[0] == '$') {
            usr::Vec<abi::DebugReg> r;
            s_.regs(tid_, r);
            const int32_t i = reg_index(r, base.data() + 1);
            if (i < 0) return unknown(text);
            out = r[static_cast<size_t>(i)].value;
        } else if (!syms_.find(base.data(), out)) {
            return unknown(text);
        }
        for (const char* p = text + len; *p != '\0'; p = end) {
            const unsigned long long n = strtoull(p + 1, &end, 0);
            if (end == p + 1 || (*end != '\0' && *end != '+' && *end != '-')) return unknown(text);
            out = *p == '+' ? out + n : out - n;
        }
        out = static_cast<Word>(out);
        return true;
    }
    static bool unknown(const char* text) {
        printf("%s: unknown value\n", text);
        return false;
    }

    static int32_t reg_index(const usr::Vec<abi::DebugReg>& r, const char* name) {
        const int32_t i = dbg::find_reg(r, name);
        if (i >= 0) return i;
        if (strcmp(name, "pc") == 0) return dbg::find_reg(r, abi::kDebugRegPc);
        if (strcmp(name, "sp") == 0) return dbg::find_reg(r, abi::kDebugRegSp);
        return -1;
    }

    bool help();
    bool information();
    bool threads();
    bool registers();
    bool examine();
    bool write();
    bool set_break();
    bool delete_break();
    bool step();
    bool proceed();
    bool backtrace();
    bool load_symbols() { return count() == 2 ? symbols(arg(1)) : unknown(arg(0)); }
    bool kill_process();
    bool detach() {
        leave();
        return quit_ = true;
    }

    dbg::Session s_;
    uint32_t tid_; // thread that commands refer to
    bool child_, active_ = false, quit_ = false;
    abi::DebugInfo info_{};
    dbg::Symbols syms_;
    usr::Vec<char> line_;
    usr::Vec<const char*> words_;
};

constexpr Tool::Command Tool::kCommands[] = {
    {"help", "h", "", "this list", &Tool::help, false},
    {"info", "i", "", "the process and its threads", &Tool::information, true},
    {"thread", "t", "id", "thread for the other commands", &Tool::threads, true},
    {"registers", "r", "[name value]", "show registers or set one", &Tool::registers, true},
    {"examine", "x", "address [bytes]", "show memory", &Tool::examine, true},
    {"write", "w", "address byte...", "change memory", &Tool::write, true},
    {"break", "b", "[address]", "set a breakpoint or list all", &Tool::set_break, true},
    {"delete", "d", "address", "delete a breakpoint", &Tool::delete_break, true},
    {"step", "s", "[count]", "execute instructions of the thread", &Tool::step, true},
    {"continue", "c", "", "run until something happens or Ctrl-C", &Tool::proceed, true},
    {"backtrace", "bt", "", "pc and likely return addresses on the stack", &Tool::backtrace, true},
    {"symbols", "y", "file", "read symbols of a program file", &Tool::load_symbols, true},
    {"kill", "k", "", "end the process", &Tool::kill_process, true},
    {"quit", "q", "", "detach, the process continues", &Tool::detach, false},
};

bool Tool::help() {
    for (const Command& c : kCommands) printf("%-10s %-2s %-16s %s\n", c.name, c.brief, c.args, c.help);
    printf("Addresses and values: number, 0x number, symbol or $register, also with +n or -n\n");
    return true;
}

bool Tool::information() {
    usr::Vec<abi::DebugThread> list;
    const int32_t rc = s_.info(info_, &list);
    if (rc < 0) return failed("info", rc);
    printf("process %u (%s), parent %u, capabilities 0x%x, code 0x%llx-0x%llx\n", info_.pid, info_.name, info_.parent, info_.caps,
           static_cast<unsigned long long>(info_.code_lo), static_cast<unsigned long long>(info_.code_hi));
    for (const abi::DebugThread& t : list) {
        usr::Vec<abi::DebugReg> r;
        printf("%c thread %u %c ", t.tid == tid_ ? '*' : ' ', t.tid, t.state);
        const int32_t pc = s_.regs(t.tid, r) < 0 ? -1 : dbg::find_reg(r, abi::kDebugRegPc);
        if (pc >= 0) where(r[static_cast<size_t>(pc)].value);
        printf("\n");
    }
    return true;
}

bool Tool::threads() {
    uint64_t id = 0;
    if (!value(arg(1), id)) return false;
    usr::Vec<abi::DebugReg> r;
    const int32_t rc = s_.regs(static_cast<uint32_t>(id), r);
    if (rc < 0) return failed(arg(1), rc);
    tid_ = static_cast<uint32_t>(id);
    return true;
}

bool Tool::registers() {
    usr::Vec<abi::DebugReg> r;
    const int32_t rc = s_.regs(tid_, r);
    if (rc < 0) return failed("registers", rc);
    if (count() >= 3) {
        const int32_t i = reg_index(r, arg(1)[0] == '$' ? arg(1) + 1 : arg(1));
        uint64_t v = 0;
        if (i < 0) return unknown(arg(1));
        if (!value(arg(2), v)) return false;
        if (r[static_cast<size_t>(i)].role == abi::kDebugRegPc) return failed(arg(1), s_.set_pc(tid_, v));
        return failed(arg(1), s_.set_reg(tid_, static_cast<uint32_t>(i), v));
    }
    const size_t columns = sizeof(Word) == 8 ? 3 : 4;
    for (size_t i = 0; i < r.size(); ++i)
        printf("%-6.8s 0x%0*llx%s", r[i].name, static_cast<int>(2 * sizeof(Word)), static_cast<unsigned long long>(r[i].value),
               (i + 1) % columns == 0 || i + 1 == r.size() ? "\n" : "  ");
    return true;
}

bool Tool::examine() {
    uint64_t addr = 0, left = 64;
    if (!value(arg(1), addr) || (count() > 2 && !value(arg(2), left))) return false;
    while (left != 0) {
        uint8_t row[16];
        const size_t want = left < sizeof(row) ? static_cast<size_t>(left) : sizeof(row);
        const size_t got = s_.memory(addr, row, want);
        if (got != 0) {
            printf("0x%0*llx ", static_cast<int>(2 * sizeof(Word)), static_cast<unsigned long long>(addr));
            for (size_t i = 0; i < sizeof(row); ++i) i < got ? printf(" %02x", row[i]) : printf("   ");
            printf("  ");
            for (size_t i = 0; i < got; ++i) printf("%c", isprint(row[i]) ? row[i] : '.');
            printf("\n");
        }
        if (got != want) {
            printf("no memory at 0x%llx\n", static_cast<unsigned long long>(addr + got));
            return false;
        }
        addr += got, left -= got;
    }
    return true;
}

bool Tool::write() {
    uint64_t addr = 0;
    usr::Vec<uint8_t> bytes;
    if (count() < 3) return unknown(arg(1));
    if (!value(arg(1), addr)) return false;
    for (size_t i = 2; i < count(); ++i) {
        uint64_t v = 0;
        if (!value(arg(i), v)) return false;
        if (v > 0xFF) return unknown(arg(i));
        if (!bytes.push(static_cast<uint8_t>(v))) return failed("write", abi::kErrNoMem);
    }
    const size_t n = s_.set_memory(addr, bytes.data(), bytes.size());
    if (n == bytes.size()) return true;
    printf("cannot write at 0x%llx\n", static_cast<unsigned long long>(addr + n));
    return false;
}

bool Tool::set_break() {
    if (count() < 2) {
        for (size_t i = 0; i < s_.break_count(); ++i) {
            where(s_.break_at(i));
            printf("\n");
        }
        return true;
    }
    uint64_t addr = 0;
    if (!value(arg(1), addr) || !failed(arg(1), s_.set_break(addr))) return false;
    printf("breakpoint at ");
    where(addr);
    printf("\n");
    return true;
}

bool Tool::delete_break() {
    uint64_t addr = 0;
    return value(arg(1), addr) && failed(arg(1), s_.clear_break(addr));
}

bool Tool::step() {
    uint64_t n = 1;
    if (count() > 1 && !value(arg(1), n)) return false;
    abi::DebugEvent ev{};
    for (; n != 0; --n) {
        const int32_t rc = s_.step(tid_, ev);
        if (rc < 0) return failed("step", rc);
        if (ev.kind != abi::kDebugStepped) break;
    }
    if (ev.kind != 0) show(ev);
    return true;
}

bool Tool::proceed() {
    abi::DebugEvent ev{};
    g_running = s_.pid();
    int32_t rc = s_.resume();
    if (rc == 0) rc = s_.next(ev);
    g_running = 0;
    if (rc < 0) return failed("continue", rc);
    show(ev);
    return true;
}

// Without unwind tables: words above the stack pointer that are addresses in the code.
bool Tool::backtrace() {
    constexpr size_t kScanWords = 2048, kMaxLines = 24;
    usr::Vec<abi::DebugReg> r;
    const int32_t rc = s_.regs(tid_, r);
    if (rc < 0) return failed("backtrace", rc);
    auto line = [&](const char* from, uint64_t addr) {
        printf("%-5s ", from);
        where(addr);
        printf("\n");
    };
    auto reg = [&](abi::DebugRegRole role) {
        const int32_t i = dbg::find_reg(r, role);
        return i < 0 ? uint64_t{0} : r[static_cast<size_t>(i)].value;
    };
    auto in_code = [&](uint64_t a) { return a >= info_.code_lo && a < info_.code_hi; };
    line("pc", reg(abi::kDebugRegPc));
    if (in_code(reg(abi::kDebugRegRa))) line("ra", reg(abi::kDebugRegRa));
    uint64_t sp = reg(abi::kDebugRegSp);
#if defined(__sparc__)
    if ((sp & 1u) != 0) sp += 2047; // stack bias
#endif
    size_t lines = 0;
    for (size_t i = 0; i < kScanWords && lines < kMaxLines;) {
        Word chunk[64];
        const size_t n = s_.memory(sp + i * sizeof(Word), chunk, sizeof(chunk)) / sizeof(Word);
        for (size_t k = 0; k < n && lines < kMaxLines; ++k) {
            if (!in_code(chunk[k])) continue;
            line("stack", chunk[k]);
            ++lines;
        }
        if (n < sizeof(chunk) / sizeof(Word)) break;
        i += n;
    }
    return true;
}

bool Tool::kill_process() {
    if (kill(static_cast<pid_t>(s_.pid()), SIGKILL) != 0) return failed("kill", abi::kErrPerm);
    abi::DebugEvent ev{};
    while (s_.next(ev) == 0 && ev.kind != abi::kDebugExit) {}
    show(ev);
    return true;
}

bool Tool::command(const char* text) {
    line_.clear();
    words_.clear();
    if (!line_.append(text, strlen(text) + 1)) return failed("command", abi::kErrNoMem);
    for (char* p = line_.data(); *p != '\0';) {
        while (isspace(static_cast<unsigned char>(*p))) *p++ = '\0';
        if (*p == '\0') break;
        if (!words_.push(p)) return failed("command", abi::kErrNoMem);
        while (*p != '\0' && !isspace(static_cast<unsigned char>(*p))) ++p;
    }
    if (words_.empty()) return true;
    for (const Command& c : kCommands) {
        if (strcmp(arg(0), c.name) != 0 && strcmp(arg(0), c.brief) != 0) continue;
        if (!c.needs_process || active_) return (this->*c.run)();
        printf("the process has ended\n");
        return false;
    }
    printf("%s: unknown command, help shows all\n", arg(0));
    return false;
}

// As the shell looks for programs
bool find_program(const char* name, usr::Vec<char>& path) {
    static constexpr const char* kDirs[] = {"", "/ext2/bin/", "/fs/bin/", "/boot/"};
    const bool has_dir = strchr(name, '/') != nullptr;
    for (size_t i = has_dir ? 0 : 1; i < (has_dir ? 1u : sizeof(kDirs) / sizeof(kDirs[0])); ++i) {
        path.clear();
        if (!path.append(kDirs[i], strlen(kDirs[i])) || !path.append(name, strlen(name) + 1)) return false;
        const int fd = open(path.data(), O_RDONLY);
        if (fd < 0) continue;
        close(fd);
        return true;
    }
    return false;
}

// A child that waits for a byte in the pipe before it becomes the program.
pid_t start_child(const char* path, char** argv, int& go) {
    int ends[2];
    if (pipe(ends) != 0) return -1;
    const pid_t pid = fork();
    if (pid == 0) {
        char c = 0;
        close(ends[1]);
        const bool ready = read(ends[0], &c, 1) == 1;
        close(ends[0]);
        if (ready) execv(path, argv);
        _exit(127);
    }
    close(ends[0]);
    go = ends[1];
    return pid;
}

class Input {
public:
    explicit Input(bool terminal) : page_(g_ring), terminal_(terminal) {}

    // False at the end of the input. Ctrl-C ends the line, not the input.
    bool next(usr::Vec<char>& line) {
        line.clear();
        for (;;) {
            if (at_ == len_ && !fill()) {
                if (!g_interrupted) return !line.empty() && line.push('\0');
                line.clear();
                return line.push('\0');
            }
            const char c = data_[at_++];
            if (c == '\n' || c == '\r') return line.push('\0');
            if (!line.push(c)) return false;
        }
    }

private:
    bool fill() {
        at_ = len_ = 0;
        g_interrupted = false;
        ssize_t n = 0;
        if (terminal_) {
            do {
                pollfd input{0, POLLIN, 0};
                n = poll(&input, 1, -1) > 0 ? page_.read(0, 0, false) : errno == EINTR ? abi::kErrAgain : -1;
            } while (n == abi::kErrAgain && !g_interrupted);
            data_ = page_.data();
        } else {
            n = read(0, buffer_, sizeof(buffer_));
            data_ = buffer_;
        }
        if (n > 0) len_ = static_cast<size_t>(n);
        return n > 0;
    }

    usr::SharedPage page_;
    const bool terminal_;
    const char* data_ = nullptr;
    size_t at_ = 0, len_ = 0;
    char buffer_[512];
};

int usage() {
    printf("usage: dbg [-c command]... [-y file] -p pid\n       dbg [-c command]... program [argument]...\n");
    return 2;
}

} // namespace

extern "C" int main(int argc, char** argv) {
    usr::ring_init(g_ring);
    usr::init_heap(&g_ring);
    usr::Vec<const char*> commands;
    const char* symbol_file = nullptr;
    uint32_t pid = 0;
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i += 2) {
        if (i + 1 >= argc) return usage();
        if (strcmp(argv[i], "-c") == 0) commands.push(argv[i + 1]);
        else if (strcmp(argv[i], "-y") == 0) symbol_file = argv[i + 1];
        else if (strcmp(argv[i], "-p") == 0) pid = static_cast<uint32_t>(strtoul(argv[i + 1], nullptr, 10));
        else return usage();
    }
    const bool child = pid == 0;
    if (child != (i < argc)) return usage();

    usr::Vec<char> path;
    int go = -1;
    if (child) {
        if (!find_program(argv[i], path)) {
            printf("dbg: %s: no such program\n", argv[i]);
            return 1;
        }
        const pid_t started = start_child(path.data(), argv + i, go);
        if (started < 0) {
            printf("dbg: cannot start a process: %s\n", strerror(errno));
            return 1;
        }
        pid = static_cast<uint32_t>(started);
    }
    Tool tool(pid, child);
    if (!tool.attach()) return 1;
    if (child) {
        const char byte = 0;
        const bool sent = ::write(go, &byte, 1) == 1;
        close(go);
        if (!sent || !tool.start(path.data())) {
            printf("dbg: cannot start %s\n", path.data());
            return 1;
        }
    }
    if (symbol_file) tool.symbols(symbol_file);

    usr::ring_call(g_ring, usr::make_sqe(abi::OpCode::kSigAction, abi::kSigInt, reinterpret_cast<uintptr_t>(on_interrupt), 0, 0, 0));
    bool ok = true;
    for (size_t k = 0; k < commands.size() && !tool.done(); ++k) ok = tool.command(commands[k]) && ok;
    if (commands.empty()) {
        const bool prompt = usr::call_service(g_ring, usr::make_sqe(abi::OpCode::kIsatty, 0, 0, 0, 0, 0)) == 1;
        Input input(prompt);
        usr::Vec<char> line;
        while (!tool.done()) {
            if (prompt) {
                printf("(dbg) ");
                fflush(stdout);
            }
            if (!input.next(line)) break;
            tool.command(line.data());
        }
    }
    tool.leave();
    return ok ? 0 : 1;
}
