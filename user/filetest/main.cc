// Files and descriptors: many at once, shared offsets, inheritance, close-on-exec, large reads and writes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/ring_client.h"
#include "libc/errno.h"
#include "libc/fcntl.h"
#include "libc/poll.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/sys/resource.h"
#include "libc/sys/socket.h"
#include "libc/sys/stat.h"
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

constexpr size_t kLarge = 10000;

bool fails(ssize_t r, int error) { return r == -1 && errno == error; }

void large() {
    static char out[kLarge], in[kLarge + 1];
    for (size_t i = 0; i < kLarge; ++i) out[i] = static_cast<char>(i % 64 == 63 ? '\n' : 'a' + i / 64 % 26);
    const int fd = open(kFile, O_RDWR | O_CREAT | O_TRUNC, 0644);
    ssize_t n = pwrite(fd, out, kLarge, 0);
    check(n == static_cast<ssize_t>(kLarge), "pwrite of 10000 bytes", static_cast<int>(n));
    n = pread(fd, in, sizeof(in), 0);
    check(n == static_cast<ssize_t>(kLarge) && memcmp(in, out, kLarge) == 0, "pread of 10000 bytes", static_cast<int>(n));
    n = pread(fd, in, 5000, 3000);
    check(n == 5000 && memcmp(in, out + 3000, 5000) == 0, "pread at an offset", static_cast<int>(n));
    check(read(fd, in, 1) == 1 && in[0] == out[0], "position after pwrite and pread", 0);
    close(fd);
    errno = 0;
    check(fails(pwrite(fd, out, kLarge, 0), EBADF) && fails(write(fd, out, 1), EBADF) && fails(pread(fd, in, kLarge, 0), EBADF), "closed file", errno);
    const int ro = open(kFile, O_RDONLY);
    errno = 0;
    check(pwrite(ro, out, kLarge, 0) == -1 && errno != 0, "pwrite without the right to write", errno);
    close(ro);

    check(writefile(AT_FDCWD, kFile, out, 5000, 0) == 5000 && readfile(AT_FDCWD, kFile, in, kLarge, 0) == 5000 && memcmp(in, out, 5000) == 0, "writefile and readfile", 5000);
    check(fails(readfile(AT_FDCWD, "/fs/none", in, 10, 0), ENOENT), "readfile without the file", errno);
    FILE* f = fopen(kFile, "w");
    const size_t put = f ? fwrite(out, 1, kLarge, f) : 0;
    if (f) fclose(f);
    f = fopen(kFile, "r");
    size_t lines = 0;
    while (f && fgets(in, 100, f) && memcmp(in, out + 64 * lines, strlen(in)) == 0) ++lines;
    check(put == kLarge && lines == (kLarge + 63) / 64 && f && feof(f) && !ferror(f), "lines of a stream", static_cast<int>(lines));
    if (f) fclose(f);

    int p[2];
    check(pipe(p) == 0 && fails(pwrite(p[1], out, 10, 0), ESPIPE) && fails(pread(p[0], in, 10, 0), ESPIPE) && fails(lseek(p[0], 0, SEEK_CUR), ESPIPE), "pipe without a position", errno);
    close(p[0]), close(p[1]);

    char* value = in;
    memset(value, 'v', 3000);
    value[3000] = '\0';
    const bool had_path = getenv("PATH") != nullptr;
    const bool set = setenv("FILETEST", value, 1) == 0;
    const char* got = getenv("FILETEST");
    check(set && got && strcmp(got, value) == 0 && had_path == (getenv("PATH") != nullptr), "long environment", got ? static_cast<int>(strlen(got)) : -1);
}

void environment() {
    constexpr char kValue[] = " two  words\tand\na = more ";
    const auto is = [](const char* name, const char* want) {
        const char* v = getenv(name);
        return v && want ? strcmp(v, want) == 0 : !v && !want;
    };
    check(setenv("SPACES", kValue, 0) == 0 && is("SPACES", kValue), "value with spaces", errno);
    check(setenv("SPACES", "x", 0) == 0 && is("SPACES", kValue), "setenv without overwriting", errno);
    check(setenv("SPACE", "", 1) == 0 && is("SPACE", "") && is("SPACES", kValue), "empty value", errno);
    check(setenv("SPACES", "y z", 1) == 0 && is("SPACES", "y z"), "setenv of a new value", errno);
    check(unsetenv("SPACES") == 0 && is("SPACES", nullptr) && is("SPACE", "") && unsetenv("SPACES") == 0, "unsetenv", errno);
    check(fails(setenv("", "x", 1), EINVAL) && fails(setenv("A=B", "x", 1), EINVAL) && fails(unsetenv("A=B"), EINVAL), "name of no variable", errno);
    unsetenv("SPACE");
}

void creation(const char* dir) {
    char path[64];
    snprintf(path, sizeof(path), "%s/filetest.new", dir);
    unlink(path);
    struct stat none = {};
    check(fails(open(path, O_WRONLY), ENOENT) && fails(open(path, O_RDWR | O_TRUNC | O_APPEND), ENOENT) &&
          fails(stat(path, &none), ENOENT), "open of no file without O_CREAT", errno);
    const int first = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
    check(first >= 0 && write(first, "x", 1) == 1 && close(first) == 0, "O_EXCL of a new file", first);
    errno = 0;
    check(fails(open(path, O_WRONLY | O_CREAT | O_EXCL | O_TRUNC, 0644), EEXIST), "O_EXCL of an existing file", errno);
    check(fails(open(dir, O_RDONLY | O_CREAT | O_EXCL, 0644), EEXIST), "O_EXCL of a directory", errno);
    struct stat st = {};
    check(stat(path, &st) == 0 && st.st_size == 1, "the file after O_EXCL", static_cast<int>(st.st_size));
    const int again = open(path, O_WRONLY | O_CREAT, 0644);
    check(again >= 0 && close(again) == 0 && unlink(path) == 0, "without O_EXCL", again);
}

// A terminal takes as much as fits: a short count, then EAGAIN.
void short_write() {
    const int ctl = open("/dev/pts/1/ctl", O_WRONLY), master = open("/dev/pts/1/master", O_RDWR | O_NONBLOCK);
    constexpr size_t kSize = 100000;
    char* text = static_cast<char*>(calloc(kSize, 1));
    if (ctl < 0 || master < 0 || !text || write(ctl, "reset", 5) != 5 || write(ctl, "rawon", 5) != 5) return check(false, "terminal", ctl);
    const ssize_t n = write(master, text, kSize);
    check(n > 4096 && n < static_cast<ssize_t>(kSize), "short write", static_cast<int>(n));
    errno = 0;
    check(fails(write(master, text, kSize), EAGAIN) && fails(write(master, text, 1), EAGAIN), "write to a full terminal", errno);
    write(ctl, "reset", 5);
    free(text);
    close(ctl), close(master);
}

int flag(int fd) { return fcntl(fd, F_GETFD); }

// The other program: argv has the descriptors it must have, and those it must not have after "-".
int after_exec(int argc, char** argv) {
    bool open = true;
    for (int i = 2; i < argc; ++i) {
        if (strcmp(argv[i], "-") == 0) open = false;
        else if (flag(atoi(argv[i])) != (open ? 0 : -1)) return i;
    }
    return 0;
}

constexpr char kProgram[] = "/boot/filetest";

int run(char* const argv[]) {
    const pid_t pid = fork();
    if (pid == 0) {
        execv(kProgram, argv);
        _exit(100);
    }
    int st = -1;
    return waitpid(pid, &st, 0) == pid ? st : -1;
}

// The other program: its argument i is a letter of i % 50 copies, the last has spaces and the one before nothing.
constexpr int kArgs = 300;

size_t argument(int i, char* out) {
    if (i == kArgs - 1) return strlen(strcpy(out, " two  words "));
    const size_t n = i == kArgs - 2 ? 0 : static_cast<size_t>(i % 50);
    memset(out, 'a' + i % 26, n);
    out[n] = '\0';
    return n;
}

int long_arguments(int argc, char** argv) {
    char want[64];
    for (int i = 2; i < argc; ++i) {
        (void)argument(i, want);
        if (strcmp(argv[i], want) != 0) return 1;
    }
    const char *env = getenv("LONG"), *last = getenv("LAST");
    return argc != kArgs ? 2 : !env || strlen(env) != 2000 ? 3 : !last || strcmp(last, " 1  2 ") != 0 ? 4 : getenv("PATH") ? 5 : 0;
}

void arguments() {
    static char text[kArgs][64], env[2006] = "LONG=";
    static char* argv[kArgs + 1];
    for (int i = 2; i < kArgs; ++i) (void)argument(i, text[i]), argv[i] = text[i];
    argv[0] = strcpy(text[0], "filetest"), argv[1] = strcpy(text[1], "--arguments");
    memset(env + 5, 'e', 2000);
    char* const envp[] = {env, const_cast<char*>("LAST= 1  2 "), nullptr};
    const pid_t pid = fork();
    if (pid == 0) {
        execve(kProgram, argv, envp);
        _exit(100);
    }
    int st = -1;
    check(pid > 0 && waitpid(pid, &st, 0) == pid && st == 0, "arguments of the other program", st);

    constexpr size_t kTooLong = 16u << 20;
    auto* big = static_cast<char*>(malloc(kTooLong + 1));
    if (!big) return check(false, "memory for an argument", 0);
    memset(big, 'x', kTooLong);
    big[kTooLong] = '\0';
    char* const huge[] = {argv[0], big, nullptr};
    check(fails(execve(kProgram, huge, nullptr), E2BIG), "too long an argument", errno);
    check(fails(execve(kProgram, huge, envp), E2BIG) && getenv("LAST") == nullptr && getenv("FILETEST") != nullptr, "environment after a failed exec", errno);
    check(fails(execve("/boot/none", argv, envp), ENOENT), "exec of no file", errno);
    check(mkdir("/fs/filetest.dir", 0755) == 0 && fails(execve("/fs/filetest.dir", argv, envp), EACCES), "exec of a directory", errno);
    rmdir("/fs/filetest.dir");
    free(big);
}

// Everything that system() writes into a pipe or terminal in place of descriptor to, with what is given as its input
bool system_gives(const char* command, int to, int out, int in, const char* input, const char* want) {
    int given[2];
    if (pipe(given) != 0) return false;
    write(given[1], input, strlen(input));
    close(given[1]);
    const int kept[2] = {dup(0), dup(to)};
    dup2(given[0], 0), dup2(out, to);
    const int st = system(command);
    dup2(kept[0], 0), dup2(kept[1], to);
    close(kept[0]), close(kept[1]), close(given[0]);
    char got[600] = {};
    size_t n = 0;
    struct pollfd p = {in, POLLIN, 0};
    while (n + 1 < sizeof(got) && poll(&p, 1, 0) == 1 && (p.revents & POLLIN)) {
        const ssize_t r = read(in, got + n, sizeof(got) - 1 - n);
        if (r <= 0) break;
        n += static_cast<size_t>(r);
    }
    if (st == 0 && strcmp(got, want) == 0) return true;
    printf("[filetest] system(%s) status %d gave: %s\n", command, st, got);
    return false;
}

// The other program: copies its input to descriptor argv[2], then writes its other arguments there.
int copy(int argc, char** argv) {
    const int to = atoi(argv[2]);
    char buf[64];
    for (ssize_t n; (n = read(0, buf, sizeof(buf))) > 0;) if (write(to, buf, static_cast<size_t>(n)) != n) return 1;
    for (int i = 3; i < argc; ++i) if (write(to, argv[i], strlen(argv[i])) < 0 || write(to, "\n", 1) != 1) return 1;
    return 0;
}

void shell_command() {
    int p[2];
    if (pipe(p) != 0) return check(false, "pipe for system", errno);
    check(system_gives("/boot/filetest --copy 1", 1, p[1], p[0], "some input\n", "some input\n"), "input and output of system", 1);
    check(system_gives("/boot/filetest --copy 2 err", 2, p[1], p[0], "", "err\n"), "errors of system", 2);
    check(system_gives("/boot/filetest --copy 1 'two  words' | /boot/filetest --copy 1 end", 1, p[1], p[0], "in\n", "in\ntwo  words\nend\n"), "pipeline of system", 1);
    char command[500] = "/boot/filetest --copy 1 ", want[400] = {};
    memset(want, 'w', 350);
    strcat(command, want), strcat(want, "\n");
    check(system_gives(command, 1, p[1], p[0], "", want), "long command of system", 350);
    check(WEXITSTATUS(system("/boot/filetest --copy")) != 0, "status of system", 0);
    close(p[0]), close(p[1]);
    const int ctl = open("/dev/pts/1/ctl", O_WRONLY), master = open("/dev/pts/1/master", O_RDWR), slave = open("/dev/pts/1/slave", O_RDWR);
    check(ctl >= 0 && master >= 0 && slave >= 0 && write(ctl, "reset", 5) == 5, "terminal for system", ctl);
    check(system_gives("/boot/filetest --copy 1 one; /boot/filetest --copy 1 two | /boot/filetest --copy 1", 1, slave, master, "", "one\ntwo\n"), "system in a terminal", 1);
    write(ctl, "reset", 5);
    close(slave), close(master), close(ctl);
}

void close_on_exec() {
    enum { kPlain, kMarked, kOpened, kCopy, kCopy2, kCopy3, kLow, kCleared, kSocket, kBound, kUdp, kPipe, kPipeOut, kTerminal, kCount };
    int fd[kCount];
    fd[kPlain] = open(kFile, O_RDONLY | O_CREAT);
    fd[kMarked] = dup(fd[kPlain]);
    check(flag(fd[kMarked]) == 0 && fcntl(fd[kMarked], F_SETFD, FD_CLOEXEC) == 0 && flag(fd[kMarked]) == FD_CLOEXEC, "F_SETFD", fd[kMarked]);
    check(flag(fd[kPlain]) == 0, "flag of the other descriptor", fd[kPlain]); // of the same open file
    fd[kOpened] = open(kFile, O_RDONLY | O_CLOEXEC);
    fd[kCopy] = dup(fd[kOpened]);
    fd[kCopy2] = dup2(fd[kOpened], 150);
    fd[kCopy3] = dup3(fd[kPlain], 151, O_CLOEXEC);
    fd[kLow] = fcntl(fd[kPlain], F_DUPFD_CLOEXEC, 100);
    fd[kCleared] = open(kFile, O_RDONLY | O_CLOEXEC);
    check(fcntl(fd[kCleared], F_SETFL, O_NONBLOCK) == 0 && flag(fd[kCleared]) == FD_CLOEXEC && fcntl(fd[kCleared], F_SETFD, 0) == 0 &&
              fcntl(fd[kCleared], F_GETFL) == (O_RDONLY | O_NONBLOCK), "flags beside each other", fd[kCleared]);
    fd[kSocket] = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    fd[kBound] = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    check(listen(fd[kBound], 1) == 0 && fcntl(fd[kBound], F_GETFL) == (O_RDWR | O_NONBLOCK), "listener", fd[kBound]); // its file is another one now
    fd[kUdp] = socket(AF_INET, SOCK_DGRAM, 0);
    check(pipe2(fd + kPipe, O_CLOEXEC | O_NONBLOCK) == 0, "pipe2", fd[kPipe]);
    char c;
    check(fails(read(fd[kPipe], &c, 1), EAGAIN), "pipe2 with O_NONBLOCK", errno);
    fd[kTerminal] = open("/dev/pts/1/slave", O_RDWR | O_CLOEXEC);
    check(fails(dup3(fd[kPlain], fd[kPlain], 0), EINVAL) && fails(dup3(fd[kPlain], 152, O_APPEND), EINVAL) && fails(pipe2(fd + kPipe, O_APPEND), EINVAL), "wrong flags", errno);

    constexpr bool kStays[kCount] = {true, false, false, true, true, false, false, true, false, false, true, false, false, false};
    char text[kCount][12];
    char* argv[kCount + 4] = {const_cast<char*>("filetest"), const_cast<char*>("--after-exec")};
    int n = 2;
    for (int stays = 1; stays >= 0; --stays) {
        if (!stays) argv[n++] = const_cast<char*>("-");
        for (int i = 0; i < kCount; ++i) {
            check(fd[i] >= 0 && flag(fd[i]) == (kStays[i] ? 0 : FD_CLOEXEC), "flag", i);
            if (kStays[i] != (stays != 0)) continue;
            snprintf(text[i], sizeof(text[i]), "%d", fd[i]);
            argv[n++] = text[i];
        }
    }
    const int st = run(argv);
    check(st == 0, "descriptors of the other program", st);
    // Spawn gives the standard streams of its request only, which the new program keeps.
    const char child[] = "filetest\0--after-exec\0" "0\0" "1\0" "2\0-\0" "150";
    static constexpr char kModule[] = "filetest";
    abi::Sqe sp = usr::make_sqe(abi::OpCode::kSpawn, 0, reinterpret_cast<uintptr_t>(kModule), sizeof(kModule) - 1, abi::kSpawnArgv, 0);
    sp.aux[0] = reinterpret_cast<uintptr_t>(child), sp.aux[1] = sizeof(child);
    sp.aux[2] = abi::spawn_stdio(fd[kOpened], fd[kPipeOut], fd[kMarked]);
    abi::IoRing ring;
    usr::ring_init(ring);
    const int32_t spawned = usr::ring_call(ring, sp);
    int status = -1;
    check(spawned > 0 && waitpid(spawned, &status, 0) == spawned && status == 0, "descriptors of a spawned program", spawned > 0 ? status : spawned);
    // An exec that fails closes nothing, and the end of the copy in the other program is told to readers.
    execv("/boot/none", argv);
    check(flag(fd[kMarked]) == FD_CLOEXEC, "after a failed exec", fd[kMarked]);
    int go[2], done[2];
    check(pipe(go) == 0 && pipe2(done, O_CLOEXEC) == 0, "pipes", go[0]);
    const pid_t pid = fork();
    if (pid == 0) {
        close(go[1]), dup2(go[0], 0);
        char* const wait[] = {const_cast<char*>("filetest"), const_cast<char*>("--wait"), nullptr};
        execv(kProgram, wait);
        _exit(100);
    }
    close(done[1]), close(go[0]);
    struct pollfd p = {done[0], POLLIN, 0};
    check(poll(&p, 1, 5000) == 1 && p.revents == POLLHUP && waitpid(pid, nullptr, WNOHANG) == 0, "hang-up by exec", p.revents);
    close(go[1]), close(done[0]);
    int end = -1;
    check(waitpid(pid, &end, 0) == pid && end == 0, "program after exec", end);
    for (const int one : fd) close(one);
}

} // namespace

// filetest [files] [pipes]; with --after-exec, --arguments, --copy and --wait it is the program that the test executes
extern "C" int main(int argc, char** argv) {
    if (argc > 1 && strcmp(argv[1], "--after-exec") == 0) return after_exec(argc, argv);
    if (argc > 1 && strcmp(argv[1], "--arguments") == 0) return long_arguments(argc, argv);
    if (argc > 1 && strcmp(argv[1], "--copy") == 0) return argc > 2 ? copy(argc, argv) : 7;
    if (argc > 1 && strcmp(argv[1], "--wait") == 0) return getchar() == EOF && feof(stdin) ? 0 : 1;
    struct rlimit rl = {};
    getrlimit(RLIMIT_NOFILE, &rl);
    const int nf = argc > 1 ? atoi(argv[1]) : 400, np = argc > 2 ? atoi(argv[2]) : 150;
    const int fd = open(kFile, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    check(fd >= 0 && write(fd, kText, 16) == 16 && close(fd) == 0, "create", fd);
    files(nf);
    pipes(np);
    sockets(4);
    large();
    environment();
    creation("/fs");
    if (access("/ext2/tmp", F_OK) == 0) creation("/ext2/tmp");
    short_write();
    close_on_exec();
    arguments();
    shell_command();
    unlink(kFile);
    printf("[filetest] files=%d pipes=%d limit=%lu failed=%d\n", nf, np, static_cast<unsigned long>(rl.rlim_cur), g_bad);
    return g_bad ? 1 : 0;
}
