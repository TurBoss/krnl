// Host-side end-to-end driver for krnl rshd remote login over a QEMU hostfwd port
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>

namespace {

using Clock = std::chrono::steady_clock;

class Client {
public:
    Client(const char* name, bool telnet) : name_(name), telnet_(telnet) {}
    ~Client() { drop(false); }

    bool connect_to(int port) {
        fd_ = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(static_cast<uint16_t>(port));
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(fd_, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) return false;
        int one = 1;
        setsockopt(fd_, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        return true;
    }

    void send(const std::string& s) {
        mark_ = text_.size();
        (void)::write(fd_, s.data(), s.size());
    }

    // Waits for `token` after the last send; telnet commands are answered and stripped.
    bool expect(const std::string& token, double seconds = 15.0, bool report = true) {
        const auto end = Clock::now() + std::chrono::duration<double>(seconds);
        for (;;) {
            const size_t at = text_.find(token, mark_);
            if (at != std::string::npos) {
                mark_ = at + token.size();
                return true;
            }
            const int left = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(end - Clock::now()).count());
            if (left <= 0 || closed_) break;
            pollfd p{fd_, POLLIN, 0};
            if (poll(&p, 1, left) <= 0) continue;
            char buf[4096];
            const ssize_t n = ::read(fd_, buf, sizeof(buf));
            if (n <= 0) {
                closed_ = true;
                continue;
            }
            feed(buf, static_cast<size_t>(n));
        }
        if (!report) return false;
        std::printf("  [%s] missing %s; tail: %s\n", name_, printable(token).c_str(),
                    printable(text_.substr(text_.size() > 300 ? text_.size() - 300 : 0)).c_str());
        return false;
    }

    bool wait_closed(double seconds) {
        expect(std::string("\x01never", 7), seconds, false);
        return closed_;
    }

    // Abortive close (RST) models a dropped link more harshly than FIN.
    void drop(bool reset) {
        if (fd_ < 0) return;
        if (reset) {
            linger l{1, 0};
            setsockopt(fd_, SOL_SOCKET, SO_LINGER, &l, sizeof(l));
        }
        close(fd_);
        fd_ = -1;
    }

    const std::string& text() const { return text_; }
    size_t negotiations() const { return negotiations_; }

    static std::string printable(const std::string& s) {
        std::string o;
        for (unsigned char c : s) {
            if (c == '\r') o += "\\r";
            else if (c == '\n') o += "\\n";
            else if (c < 0x20 || c >= 0x7F) { char b[8]; std::snprintf(b, sizeof(b), "\\x%02x", c); o += b; }
            else o += static_cast<char>(c);
        }
        return o;
    }

private:
    void feed(const char* p, size_t n) {
        for (size_t i = 0; i < n; ++i) {
            const unsigned char c = static_cast<unsigned char>(p[i]);
            if (iac_ == 0 && c == 255) { iac_ = 1; continue; }
            if (iac_ == 1) {
                if (c == 255) { text_ += static_cast<char>(255); iac_ = 0; }
                else if (c >= 251) { cmd_ = c; iac_ = 2; }
                else iac_ = 0;
                continue;
            }
            if (iac_ == 2) {
                ++negotiations_;
                if (telnet_ && cmd_ == 251) { // WILL x -> DO x
                    const char r[3] = {'\xff', '\xfd', static_cast<char>(c)};
                    (void)::write(fd_, r, 3);
                }
                iac_ = 0;
                continue;
            }
            text_ += static_cast<char>(c);
        }
    }

    const char* name_;
    bool telnet_;
    int fd_ = -1;
    bool closed_ = false;
    int iac_ = 0;
    unsigned char cmd_ = 0;
    size_t mark_ = 0, negotiations_ = 0;
    std::string text_;
};

int g_fail = 0;

void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) ++g_fail;
}

bool login(Client& c, int port, const char* pw) {
    if (!c.connect_to(port)) return false;
    if (!c.expect("Password: ")) return false;
    c.send(std::string(pw) + "\r\n");
    return c.expect("$ ");
}

std::string top(Client& c) {
    const size_t from = c.text().size();
    c.send("cat /proc/top\r");
    return c.expect(" c0(t=") && c.expect("$ ") ? c.text().substr(from) : std::string();
}

// How often the processes with that name have run
long switches(const std::string& list, const std::string& name) {
    long sum = 0;
    for (size_t at = 0; (at = list.find(":" + name + "(", at)) != std::string::npos; ++at)
        if (const size_t sw = list.find("sw=", at); sw != std::string::npos) sum += std::atol(list.c_str() + sw + 3);
    return sum;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s <port> <password>\n", argv[0]);
        return 2;
    }
    const int port = std::atoi(argv[1]);
    const char* pw = argv[2];

    {
        Client a("a", true);
        check(login(a, port, pw), "telnet login");
        check(a.negotiations() >= 2, "server offered WILL ECHO / WILL SGA");
        constexpr int kIdle = 10; // seconds
        const std::string first = top(a), before = top(a); // what the question itself takes
        sleep(kIdle);
        const std::string after = top(a);
        for (const char* name : {"rshd", "cons-srv", "net-srv", "sh"}) {
            const long start = switches(before, name), idle = switches(after, name) - start - (start - switches(first, name));
            std::printf("  %s with an idle session: %.1f task switches per second\n", name, static_cast<double>(idle) / kIdle);
            if (std::string(name) == "rshd") check(start > 0 && idle < 5 * kIdle, "rshd does nothing for an idle session");
        }
        a.send("ls\r");
        check(a.expect("dev/") && a.expect("$ "), "ls");
        a.send("cat /proc/cmdline\r");
        check(a.expect("rshd.password=") && a.expect("$ "), "cat /proc/cmdline");
        a.send("/ext2/bin/cat\r");
        check(a.expect("/ext2/bin/cat\r\n"), "external ELF started");
        usleep(500000);
        a.send("stdin-line\r");
        check(a.expect("stdin-line\r\n"), "PTY echoes cooked input of an external ELF");
        // rivr cat buffers stdout until EOF.
        a.send("\x04");
        check(a.expect("stdin-line\r\n") && a.expect("$ "), "Ctrl-D: ELF read stdin from the PTY and wrote stdout to it");
        a.send("cat /proc/cmdline\r");
        check(a.expect("cat /proc/cmdline\r\n[sh] ") && a.expect("rshd.password=") && a.expect("$ "), "pasted line echoes intact");
        a.send("/ext2/bin/cat\r");
        a.expect("/ext2/bin/cat\r\n");
        usleep(500000);
        a.send("\x03");
        check(a.expect("^C") && a.expect("$ "), "Ctrl-C interrupts a foreground ELF");
        a.send("echo hist-one\r");
        a.expect("hist-one\r\n");
        a.expect("$ ");
        a.send("\x1b[A");
        check(a.expect("echo hist-one"), "up arrow recalls history");
        a.send("\r");
        check(a.expect("hist-one\r\n") && a.expect("$ "), "recalled line runs");
        a.send("ech\t");
        check(a.expect("echo"), "tab completion");
        a.send("\x15\r");
        a.expect("$ ");

        Client b("b", false);
        check(login(b, port, pw), "second concurrent session (raw client)");
        b.send("echo from-b\n");
        a.send("echo from-a\r");
        check(b.expect("from-b\r\n") && a.expect("from-a\r\n"), "both sessions answer independently");
        b.expect("$ ");
        a.expect("$ ");
        b.send("ps\n");
        check(b.expect("$ "), "ps in session b");
        std::printf("  [b] ps: %s\n", Client::printable(b.text().substr(b.text().rfind("ps\r\n"))).c_str());
        a.send("exit\r");
        check(a.wait_closed(10), "exit closes session a");
        b.send("\x04");
        check(b.wait_closed(10), "Ctrl-D on empty line closes session b");
    }
    {
        Client w("wrong", true);
        check(w.connect_to(port) && w.expect("Password: "), "connect for wrong password");
        const auto t0 = Clock::now();
        for (int i = 0; i < 3; ++i) {
            w.send("not-the-password\r\n");
            w.expect("Login incorrect");
            if (i < 2) w.expect("Password: ");
        }
        const double secs = std::chrono::duration<double>(Clock::now() - t0).count();
        std::printf("  three failures took %.1f s\n", secs);
        check(secs >= 3.5, "failed attempts are delayed");
        check(w.wait_closed(10), "connection closed after 3 failures");
    }
    {
        Client d("drop", true);
        check(login(d, port, pw), "login before drop");
        d.send("/ext2/bin/cat\r");
        d.expect("/ext2/bin/cat\r\n");
        usleep(500000);
        d.drop(true);
        sleep(4);
        Client e("after", true);
        check(login(e, port, pw), "new session after dropped connection");
        e.send("cat /dev/pts/2/ctl\r");
        check(e.expect("pty=2") && e.expect("$ "), "PTY 2 reused (freed after drop)");
        e.send("ps\r");
        e.expect("$ ");
        std::printf("  [after] ps: %s\n", Client::printable(e.text().substr(e.text().rfind("ps\r\n"))).c_str());
        e.send("exit\r");
        e.wait_closed(10);
    }
    std::printf("%s (%d failures)\n", g_fail ? "E2E FAILED" : "E2E PASSED", g_fail);
    return g_fail ? 1 : 0;
}
