// login: starts a user's shell; su: the same from a running shell of root; passwd: sets a password
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/tty.h"
#include "common/accounts.h"
#include "common/random.h"
#include "crypto/sha512_crypt.h"
#include "crypto/wipe.h"
#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/sys/stat.h"
#include "libc/termios.h"
#include "libc/unistd.h"
#include "../libc/internal.h"

namespace {

using crypto::Sha512Crypt;

constexpr unsigned kTries = 5, kFailDelay = 3, kLoginTimeout = 60;
constexpr size_t kPasswordMax = 256;

// One line from the terminal without its end; false at the end of input
bool ask(const char* prompt, bool echo, usr::Vec<char>& out) {
    termios old{};
    const bool hide = !echo && tcgetattr(0, &old) == 0;
    if (hide) {
        termios quiet = old;
        quiet.c_lflag &= ~static_cast<tcflag_t>(ECHO);
        if (tcsetattr(0, TCSAFLUSH, &quiet) != 0) return false; // never show a password
    }
    (void)write(1, prompt, strlen(prompt));
    if (!out.empty()) crypto::wipe(out.data(), out.size());
    out.clear();
    char c = 0;
    // Room for the longest line at once, so that no copies of a password stay behind
    bool ok = out.reserve(kPasswordMax + 1);
    while (ok && (ok = read(0, &c, 1) == 1) && c != '\n' && c != '\r')
        if (out.size() < kPasswordMax) out.push(c);
    if (hide) {
        tcsetattr(0, TCSANOW, &old);
        (void)write(1, "\n", 1);
    }
    return out.push('\0') && ok;
}

bool password_ok(const usr::Vec<char>& password, const char* hash) {
    // Takes the same time for users that do not exist or have no password.
    static constexpr char kNobody[] = "$6$........$"
        "......................................................................................";
    const bool known = hash && !strncmp(hash, "$6$", 3);
    return Sha512Crypt::verify(password.data(), password.size() - 1, known ? hash : kNobody) && known;
}

void time_limit(unsigned seconds) {
    usr::ring_call(krnl_libc::ring(), usr::make_sqe(abi::OpCode::kAlarm, 0, 0, 0, seconds * 1000u, 0));
}

// Gives up the rights of root for good and starts the shell, with -c if there is a command.
int start_shell(const usr::Accounts& accounts, const usr::Account& a, const char* command) {
    usr::Vec<uint16_t> groups;
    if (!accounts.groups(a.name, groups)) return 1;
    uint32_t owner = a.uid;
    (void)krnl_libc::tty_control(0, abi::TtyControl::kSetOwner, &owner, sizeof(owner), true); // only pseudo-terminals have one
    abi::IoRing& ring = krnl_libc::ring();
    if (usr::ring_call(ring, usr::make_sqe(abi::OpCode::kGroups, 0, reinterpret_cast<uintptr_t>(groups.data()),
                                           static_cast<uint32_t>(groups.size()), abi::kGroupsSet, 0)) != abi::kErrOk ||
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kSetUid, a.uid, 0, 0, a.gid, 0)) != abi::kErrOk) {
        fputs("login: cannot change the user\n", stderr);
        return 1;
    }
    if (!a.home[0] || chdir(a.home) != 0) (void)chdir("/");
    setenv("HOME", a.home[0] ? a.home : "/", 1);
    setenv("USER", a.name, 1);
    setenv("LOGNAME", a.name, 1);
    // Accounts of a Linux disk may name a shell that does not run here.
    const char* const shells[] = {a.shell, "/boot/sh"};
    for (const char* shell : shells) {
        if (!shell[0]) continue;
        setenv("SHELL", shell, 1);
        const char* args[] = {strrchr(shell, '/') ? strrchr(shell, '/') + 1 : shell, command ? "-c" : nullptr, command, nullptr};
        execv(shell, const_cast<char* const*>(args));
    }
    perror("login: cannot start a shell");
    return 1;
}

int login(const usr::Accounts& accounts) {
    usr::Vec<char> name, password;
    time_limit(kLoginTimeout);
    for (unsigned i = 0; i < kTries; ++i) {
        do {
            if (!ask("login: ", true, name)) return 1;
        } while (name.size() == 1);
        if (!ask("Password: ", false, password)) return 1;
        usr::Account a;
        const bool known = accounts.by_name(name.data(), a);
        const bool ok = password_ok(password, known ? accounts.hash(a.name) : nullptr);
        crypto::wipe(password.data(), password.size());
        if (ok) {
            time_limit(0);
            return start_shell(accounts, a, nullptr);
        }
        sleep(kFailDelay);
        puts("Login incorrect");
        fflush(stdout);
    }
    return 1;
}

int su(const usr::Accounts& accounts, int argc, char** argv) {
    const char *name = "root", *command = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "-c") && i + 1 < argc) command = argv[++i];
        else if (argv[i][0] != '-') name = argv[i];
        else if (strcmp(argv[i], "-")) {
            fputs("usage: su [user] [-c command]\n", stderr);
            return 1;
        }
    }
    usr::Account a;
    if (!accounts.by_name(name, a)) {
        fprintf(stderr, "su: no user %s\n", name);
        return 1;
    }
    return start_shell(accounts, a, command);
}

// The new shadow file takes the place of the old one at once.
int passwd(const usr::Accounts& accounts, const char* name) {
    usr::Account a;
    if (!accounts.by_name(name, a)) {
        fprintf(stderr, "passwd: no user %s\n", name);
        return 1;
    }
    usr::Vec<char> first, second;
    if (!ask("New password: ", false, first) || !ask("Again: ", false, second)) return 1;
    const bool same = first.size() == second.size() && crypto::equal(first.data(), second.data(), first.size());
    uint8_t random[Sha512Crypt::kSaltMax];
    if (!same || first.size() == 1) {
        fputs(same ? "passwd: a password is needed\n" : "passwd: the passwords differ\n", stderr);
        return 1;
    }
    if (!usr::wait_random(krnl_libc::ring(), random, sizeof(random))) {
        fputs("passwd: no random numbers\n", stderr);
        return 1;
    }
    char salt[sizeof(random)], hash[Sha512Crypt::kHashLen];
    for (size_t i = 0; i < sizeof(salt); ++i) salt[i] = Sha512Crypt::kDigits[random[i] & 63];
    Sha512Crypt::hash(hash, first.data(), first.size() - 1, salt, sizeof(salt), 5000);
    crypto::wipe(first.data(), first.size()), crypto::wipe(second.data(), second.size());

    usr::Vec<char> path, next, old, text;
    if (!path.fmt("%sshadow", accounts.dir()) || !path.push('\0') || !next.fmt("%sshadow.new", accounts.dir()) || !next.push('\0')) return 1;
    (void)usr::read_all(krnl_libc::ring(), path.data(), old);
    bool found = false;
    auto put_user = [&](const char* rest) {
        found = true;
        return text.fmt("%s:$6$%.*s$%.*s%s\n", a.name, static_cast<int>(sizeof(salt)), salt, static_cast<int>(sizeof(hash)), hash, rest);
    };
    for (char* p = old.begin(); p && p + 1 < old.end();) {
        char* end = strchr(p, '\n');
        if (end) *end = '\0';
        char* const colon = strchr(p, ':');
        const bool mine = colon && static_cast<size_t>(colon - p) == strlen(a.name) && !strncmp(p, a.name, strlen(a.name));
        const char* const rest = mine ? strchr(colon + 1, ':') : nullptr;
        if (!(mine ? put_user(rest ? rest : "") : text.fmt("%s\n", p))) return 1;
        p = end ? end + 1 : old.end();
    }
    if (!found && !put_user("::0:99999:7:::")) return 1;
    (void)unlink(next.data());
    const int fd = open(next.data(), O_WRONLY | O_CREAT | O_EXCL, 0600);
    const bool ok = fd >= 0 && write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size()) && fsync(fd) == 0;
    if (fd >= 0) close(fd);
    if (!ok || rename(next.data(), path.data()) != 0) {
        perror("passwd: cannot write the shadow file");
        return 1;
    }
    return 0;
}

} // namespace

extern "C" int main(int argc, char** argv) {
    const char* const slash = argc ? strrchr(argv[0], '/') : nullptr;
    const char* const name = slash ? slash + 1 : argc ? argv[0] : "login";
    if (getuid() != 0) {
        fprintf(stderr, "%s: only root may do that\n", name);
        return 1;
    }
    usr::Accounts accounts;
    if (!accounts.load(krnl_libc::ring())) {
        fprintf(stderr, "%s: no users in /etc/passwd\n", name);
        return 1;
    }
    if (!strcmp(name, "su")) return su(accounts, argc, argv);
    if (!strcmp(name, "passwd")) return passwd(accounts, argc > 1 ? argv[1] : "root");
    return login(accounts);
}
