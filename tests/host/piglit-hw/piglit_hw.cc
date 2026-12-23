// Runs Piglit tests on krnl hardware over the serial console or rshd (telnet) and collects the PIGLIT result of each.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// usage: piglit_hw <tty|host[:port]> <list> <outdir> [timeout_s] [recover_cmd]
//   A target without a leading '/' is an rshd login (port 2323, RSHD_PASSWORD or "test"); a dropped connection
//   counts as a reboot. Driver messages are not seen over telnet, so "gpulost" is only detected on the serial console.
//   list: one "label<TAB>command" per line, lines starting with # are comments; outdir receives results.tsv and <n>.log
//   for non-passing tests.
//   results.tsv: label, result, seconds, and the gpu-srv software stand-in / failed operation counts the test
//   added (pipe_sw[...] / pipe_fail[...] of /dev/fb0/ctl, space separated, "-" for none).
#include <fcntl.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>

#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

bool net = false;          // rshd instead of a serial console
bool link_down = false;    // the connection closed: the machine rebooted
const char* prompt = "krnl$ ";

int open_tty(const char* path) {
    const int fd = open(path, O_RDWR | O_NOCTTY);
    if (fd < 0) return -1;
    termios t{};
    tcgetattr(fd, &t);
    cfmakeraw(&t);
    cfsetispeed(&t, B115200);
    cfsetospeed(&t, B115200);
    t.c_cflag |= CLOCAL | CREAD;
    t.c_cflag &= ~(CRTSCTS | CSTOPB | PARENB);
    tcsetattr(fd, TCSANOW, &t);
    return fd;
}

void send(int fd, const std::string& s) {
    size_t off = 0;
    while (off < s.size()) {
        const ssize_t n = net ? ::send(fd, s.data() + off, s.size() - off, MSG_NOSIGNAL) : write(fd, s.data() + off, s.size() - off);
        if (n <= 0) return;
        off += static_cast<size_t>(n);
    }
}

// Telnet negotiation (IAC sequences) and NUL bytes are dropped.
void append_text(std::string& out, const char* buf, size_t n) {
    static int iac = 0;
    for (size_t i = 0; i < n; ++i) {
        const auto c = static_cast<unsigned char>(buf[i]);
        if (!net) out.push_back(static_cast<char>(c));
        else if (iac == 1) iac = c >= 251 && c <= 254 ? 2 : 0;
        else if (iac == 2) iac = 0;
        else if (c == 255) iac = 1;
        else if (c) out.push_back(static_cast<char>(c));
    }
}

bool read_until(int fd, std::string& out, const char* tail, double timeout_s) {
    const auto end = Clock::now() + std::chrono::duration<double>(timeout_s);
    char buf[512];
    while (Clock::now() < end) {
        pollfd p{fd, POLLIN, 0};
        const int ms = static_cast<int>(std::chrono::duration<double, std::milli>(end - Clock::now()).count());
        if (poll(&p, 1, ms > 0 ? ms : 0) <= 0) continue;
        const ssize_t n = read(fd, buf, sizeof(buf));
        if (n <= 0) return false;
        append_text(out, buf, static_cast<size_t>(n));
        if (out.find(tail) != std::string::npos) return true;
    }
    return false;
}

// Reads into out until the shell prompt follows a newline or the timeout passes.
bool read_prompt(int fd, std::string& out, double timeout_s) {
    const auto end = Clock::now() + std::chrono::duration<double>(timeout_s);
    char buf[4096];
    while (Clock::now() < end) {
        pollfd p{fd, POLLIN, 0};
        const int ms = static_cast<int>(std::chrono::duration<double, std::milli>(end - Clock::now()).count());
        if (poll(&p, 1, ms > 0 ? ms : 0) <= 0) continue;
        const ssize_t n = read(fd, buf, sizeof(buf));
        if (n <= 0) {
            if (!net) continue;
            link_down = true;
            return false;
        }
        append_text(out, buf, static_cast<size_t>(n));
        const size_t at = out.rfind(prompt);
        // The short rshd prompt must also end the output.
        if (at != std::string::npos && (at == 0 || out[at - 1] == '\n' || out[at - 1] == '\r') &&
            (!net || at + std::strlen(prompt) == out.size()))
            return true;
    }
    return false;
}

// Logs in to rshd, retrying until wait_s passes.
int open_net(const std::string& target, double wait_s) {
    const size_t colon = target.rfind(':');
    const std::string host = target.substr(0, colon), port = colon == std::string::npos ? "2323" : target.substr(colon + 1);
    const char* pw = std::getenv("RSHD_PASSWORD");
    for (const auto end = Clock::now() + std::chrono::duration<double>(wait_s); Clock::now() < end;
         std::this_thread::sleep_for(std::chrono::seconds(2))) {
        addrinfo hints{}, *ai = nullptr;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(host.c_str(), port.c_str(), &hints, &ai) != 0) continue;
        const int fd = socket(ai->ai_family, SOCK_STREAM, 0);
        const bool up = fd >= 0 && connect(fd, ai->ai_addr, ai->ai_addrlen) == 0;
        freeaddrinfo(ai);
        std::string s;
        link_down = false;
        if (up && read_until(fd, s, "assword: ", 8.0)) {
            send(fd, std::string(pw ? pw : "test") + "\n");
            s.clear();
            if (read_prompt(fd, s, 8.0)) return fd;
        }
        if (fd >= 0) close(fd);
    }
    return -1;
}

int open_target(const char* target, double wait_s) {
    return net ? open_net(target, wait_s) : open_tty(target);
}

std::string result_of(const std::string& out) {
    std::string r;
    for (size_t at = out.find("PIGLIT:"); at != std::string::npos; at = out.find("PIGLIT:", at + 7)) {
        const size_t k = out.find("\"result\"", at);
        const size_t eol = out.find('\n', at);
        if (k == std::string::npos || (eol != std::string::npos && k > eol)) continue;
        const size_t q1 = out.find('"', out.find(':', k + 8));
        const size_t q2 = q1 == std::string::npos ? q1 : out.find('"', q1 + 1);
        if (q2 != std::string::npos) r = out.substr(q1 + 1, q2 - q1 - 1);
    }
    return r;
}

using Counters = std::map<std::string, unsigned long long>;

// pipe_sw[<op>:<reason>]=n and pipe_fail[...]=n tokens of gpu-srv's /dev/fb0/ctl status line.
Counters read_counters(int fd) {
    std::string out;
    send(fd, "cat /dev/fb0/ctl\n");
    read_prompt(fd, out, 10.0);
    Counters c;
    for (const char* key : {"pipe_sw[", "pipe_fail["}) {
        for (size_t at = out.find(key); at != std::string::npos; at = out.find(key, at + 1)) {
            if (at && out[at - 1] != ' ' && out[at - 1] != '\n') continue;
            const size_t eq = out.find("]=", at), end = out.find_first_of(" \r\n", at);
            if (eq == std::string::npos || (end != std::string::npos && eq > end)) continue;
            c[out.substr(at, eq + 1 - at)] = std::strtoull(out.c_str() + eq + 2, nullptr, 10);
        }
    }
    return c;
}

// Counts added since prev; a restarted gpu-srv starts from zero.
std::string deltas(const Counters& prev, const Counters& now) {
    std::string r;
    for (const auto& [k, v] : now) {
        const auto p = prev.find(k);
        const unsigned long long base = p != prev.end() && p->second <= v ? p->second : 0;
        if (v > base) r += (r.empty() ? "" : " ") + k + "=" + std::to_string(v - base);
    }
    return r.empty() ? "-" : r;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: %s <tty> <list> <outdir> [timeout_s] [recover_cmd]\n", argv[0]);
        return 2;
    }
    const double timeout = argc > 4 ? std::atof(argv[4]) : 30.0;
    const char* recover = argc > 5 ? argv[5] : nullptr;
    net = argv[1][0] != '/';
    if (net) prompt = "$ ";
    int fd = open_target(argv[1], 60.0);
    if (fd < 0) {
        std::perror(argv[1]);
        return 2;
    }
    std::vector<std::pair<std::string, std::string>> tests;
    std::ifstream list(argv[2]);
    for (std::string line; std::getline(list, line);) {
        const size_t tab = line.find('\t');
        if (!line.empty() && line[0] != '#' && tab != std::string::npos) tests.emplace_back(line.substr(0, tab), line.substr(tab + 1));
    }
    const std::string dir = argv[3];
    if (mkdir(dir.c_str(), 0755) && errno != EEXIST) return perror(dir.c_str()), 1;
    std::ofstream tsv(dir + "/results.tsv");
    if (!tsv) return fprintf(stderr, "%s/results.tsv: cannot write\n", dir.c_str()), 1;
    if (tests.empty()) return fprintf(stderr, "%s: no tests\n", argv[2]), 1;
    std::map<std::string, int> count;

    std::string sync;
    send(fd, "\n");
    read_prompt(fd, sync, 5.0);
    Counters counters = read_counters(fd);
    for (size_t i = 0; i < tests.size(); ++i) {
        std::string out;
        const auto t0 = Clock::now();
        send(fd, tests[i].second + "\n");
        bool done = read_prompt(fd, out, timeout);
        std::string res = result_of(out);
        if (!done && !link_down) {
            send(fd, "\003");
            std::string rest;
            read_prompt(fd, rest, 10.0);
            out += rest;
            if (res.empty()) res = "timeout";
        }
        const bool reset = link_down || out.find("krnl booting on") != std::string::npos;
        // A GPU trap disables acceleration until reboot: later tests would fail for nothing.
        const bool lost = out.find("channel lost") != std::string::npos || out.find("gr: trap") != std::string::npos ||
                          out.find("fifo: timeout") != std::string::npos;
        if (reset) res = "reset";
        else if (lost) res = "gpulost";
        else if (out.find("user fault") != std::string::npos || out.find("killing task") != std::string::npos) res = "crash";
        if (res.empty()) res = out.find("unknown command") != std::string::npos ? "noexec" : "noresult";
        const double secs = std::chrono::duration<double>(Clock::now() - t0).count();
        ++count[res];
        std::string sw = "?"; // unknown after a reboot or a lost GPU
        if (!reset && !lost) {
            const Counters now = read_counters(fd);
            sw = deltas(counters, now), counters = now;
        }
        tsv << tests[i].first << '\t' << res << '\t' << secs << '\t' << sw << '\n';
        tsv.flush();
        std::printf("[%4zu/%zu] %-9s %5.1fs %s%s%s\n", i + 1, tests.size(), res.c_str(), secs, tests[i].first.c_str(),
                    sw != "-" ? " " : "", sw != "-" ? sw.c_str() : "");
        std::fflush(stdout);
        if (res != "pass") std::ofstream(dir + "/" + std::to_string(i + 1) + ".log") << tests[i].second << "\n" << out;
        // The machine rebooted: bring its servers up again before the next test.
        if ((reset || lost) && (recover || link_down)) {
            close(fd);
            if (recover) {
                std::printf("recovering: %s\n", recover);
                std::fflush(stdout);
                if (std::system(recover) != 0) std::printf("recovery command failed\n");
            }
            fd = open_target(argv[1], 240.0);
            if (fd < 0) {
                std::perror(argv[1]);
                return 2;
            }
            std::string s2;
            send(fd, "\n");
            read_prompt(fd, s2, 5.0);
            counters = read_counters(fd);
        }
    }
    std::printf("SUMMARY:");
    for (const auto& [k, v] : count) std::printf(" %s=%d", k.c_str(), v);
    std::printf(" total=%zu\n", tests.size());
    close(fd);
    return 0;
}
