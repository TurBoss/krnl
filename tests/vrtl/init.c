// First program of the Linux guests: echoes lines typed on the console, "disk" tests the first disk, "net PORT" the network, "serve PORT" connections to the guest, "share TYPE NAME" files of the host, "clear" discards and zeroes on the second disk, "cpus" all CPUs, "reset" ends it, "input" shows what the input devices send
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <linux/fs.h>
#include <linux/in.h>
#include <linux/input.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

// "disk": reads a file of the first disk, and writes a big one that another mount has to find again.
static const char *disk(void) {
    enum { WORDS = 1 << 18 };
    static unsigned int data[1024];
    char text[64];
    if (mount("/dev/vda", "/mnt", "ext2", 0, 0)) return "cannot mount";
    int fd = open("/mnt/hello.txt", O_RDONLY);
    const ssize_t n = fd >= 0 ? read(fd, text, sizeof(text) - 1) : -1;
    close(fd);
    if (n <= 0) return "cannot read";
    text[n] = 0;
    printf("init: file says %s", text);
    fd = open("/mnt/numbers", O_CREAT | O_TRUNC | O_WRONLY, 0644);
    for (unsigned int i = 0; i < WORDS;) {
        for (unsigned int k = 0; k < 1024; ++k, ++i) data[k] = i * 2654435761u;
        if (write(fd, data, sizeof(data)) != sizeof(data)) return "cannot write";
    }
    close(fd);
    if (umount2("/mnt", 0) || mount("/dev/vda", "/mnt", "ext2", MS_RDONLY, 0)) return "cannot mount again";
    fd = open("/mnt/numbers", O_RDONLY);
    for (unsigned int i = 0; i < WORDS;) {
        if (read(fd, data, sizeof(data)) != sizeof(data)) return "file too short";
        for (unsigned int k = 0; k < 1024; ++k, ++i)
            if (data[k] != i * 2654435761u) return "wrong data";
    }
    close(fd);
    return umount2("/mnt", 0) ? "cannot unmount" : "OK";
}

static int dial(int type, int port) {
    const struct sockaddr_in to = {.sin_family = 2, .sin_port = __builtin_bswap16(port), .sin_addr.s_addr = __builtin_bswap32(0x0A000202)};
    const int fd = syscall(__NR_socket, 2, type, 0);
    return fd >= 0 && syscall(__NR_connect, fd, &to, sizeof(to)) ? -1 : fd;
}

// "net PORT": numbers go to the test's TCP server until it sees the end, then others come from there; a big datagram comes back.
static const char *net(int port) {
    enum { OUT = 1 << 18, IN = 1 << 20 };
    static unsigned int data[1024];
    int fd = dial(1, port);
    if (fd < 0) return "cannot connect";
    for (unsigned int i = 0; i < OUT;) {
        for (unsigned int k = 0; k < 1024; ++k, ++i) data[k] = i * 2654435761u;
        for (size_t at = 0; at < sizeof(data);) {
            const ssize_t n = write(fd, (char *)data + at, sizeof(data) - at);
            if (n <= 0) return "cannot send";
            at += n;
        }
    }
    syscall(__NR_shutdown, fd, 1);
    size_t got = 0;
    for (ssize_t n; (n = read(fd, (char *)data + got % sizeof(data), sizeof(data) - got % sizeof(data))) > 0;) {
        got += n;
        if (got % sizeof(data)) continue;
        for (unsigned int k = 0, i = got / 4 - 1024; k < 1024; ++k, ++i)
            if (data[k] != i * 1664525u) return "wrong data";
    }
    close(fd);
    if (got != IN * 4) return "stream too short";
    if (dial(1, 1) >= 0) return "a closed port answers";
    fd = dial(2, port);
    for (unsigned int k = 0; k < 1024; ++k) data[k] = k;
    if (write(fd, data, 3000) != 3000) return "cannot send a datagram";
    memset(data, 0, sizeof(data));
    if (read(fd, data, sizeof(data)) != 3000) return "wrong datagram";
    for (unsigned int k = 0; k < 750; ++k)
        if (data[k] != k) return "wrong datagram data";
    close(fd);
    return "OK";
}

// "serve PORT": sends back what one connection and then one datagram bring.
static const char *serve(int port) {
    static char data[4096];
    struct sockaddr_in at = {.sin_family = 2, .sin_port = __builtin_bswap16(port)};
    const int tcp = syscall(__NR_socket, 2, 1, 0), udp = syscall(__NR_socket, 2, 2, 0);
    if (syscall(__NR_bind, tcp, &at, sizeof(at)) || syscall(__NR_bind, udp, &at, sizeof(at)) || syscall(__NR_listen, tcp, 1)) return "cannot listen";
    printf("init: serving\n");
    int fd = syscall(__NR_accept4, tcp, 0, 0, 0);
    size_t all = 0;
    for (ssize_t n; (n = read(fd, data, sizeof(data))) > 0; all += n)
        for (ssize_t at = 0, w; at < n; at += w)
            if ((w = write(fd, data + at, n - at)) <= 0) return "cannot send";
    close(fd);
    unsigned int size = sizeof(at);
    const ssize_t n = syscall(__NR_recvfrom, udp, data, sizeof(data), 0, &at, &size);
    if (n <= 0 || syscall(__NR_sendto, udp, data, n, 0, &at, size) != n) return "cannot answer";
    close(tcp), close(udp);
    printf("init: %zu bytes came\n", all);
    return "OK";
}

// "clear": the second disk
static const char *clear(void) {
    enum { SIZE = 1 << 20, AT = 1 << 16, BYTES = 1 << 19 };
    static unsigned char data[SIZE];
    const int fd = open("/dev/vdb", O_RDWR);
    memset(data, 0xA5, sizeof(data));
    if (fd < 0 || write(fd, data, sizeof(data)) != sizeof(data) || fsync(fd)) return "cannot write";
    unsigned long long range[2] = {AT, BYTES};
    if (ioctl(fd, BLKZEROOUT, range)) return "cannot zero";
    if (ioctl(fd, BLKDISCARD, range)) return "cannot discard";
    range[0] = AT + BYTES, range[1] = 4096;
    if (ioctl(fd, BLKZEROOUT, range)) return "cannot zero";
    ioctl(fd, BLKFLSBUF, 0);
    lseek(fd, 0, SEEK_SET);
    if (read(fd, data, sizeof(data)) != sizeof(data)) return "cannot read";
    for (int i = 0; i < SIZE; ++i)
        if (data[i] != (i >= AT && i < AT + BYTES + 4096 ? 0 : 0xA5)) return "wrong data";
    close(fd);
    return "OK";
}

static long ms_since(const struct timespec *a);

// "vsock OWN HOST": a port of the host leads to an own one, and sends back all.
static const char *vsock(unsigned int own, unsigned int host) {
    enum { SIZE = 3 << 20, STREAM = 1, SEND = 1, FAMILY = 40 };
    struct { unsigned short family, zero; unsigned int port, cid, more; } a = {FAMILY, 0, own, -1u, 0};
    static unsigned int sent[16384], got[16384];
    const int listener = syscall(__NR_socket, FAMILY, STREAM, 0), s = syscall(__NR_socket, FAMILY, STREAM, 0);
    if (syscall(__NR_bind, listener, &a, sizeof(a)) || syscall(__NR_listen, listener, 1)) return "cannot listen";
    if (fork() == 0) {
        const int c = syscall(__NR_accept4, listener, 0, 0, 0);
        for (ssize_t n; (n = read(c, got, sizeof(got))) > 0;)
            for (ssize_t at = 0, w; at < n; at += w)
                if ((w = write(c, (char *)got + at, n - at)) <= 0) exit(1);
        exit(0);
    }
    a.port = host, a.cid = 2;
    if (syscall(__NR_connect, s, &a, sizeof(a))) return "cannot connect";
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (int part = 0; part < SIZE / (int)sizeof(sent); ++part) {
        for (size_t k = 0; k < sizeof(sent) / sizeof(sent[0]); ++k) sent[k] = (k + part) * 2654435761u;
        for (size_t at = 0; at < sizeof(sent);) {
            const ssize_t n = write(s, (char *)sent + at, sizeof(sent) - at);
            if (n <= 0) return "cannot write";
            at += n;
        }
        for (size_t at = 0; at < sizeof(got);) {
            const ssize_t n = read(s, (char *)got + at, sizeof(got) - at);
            if (n <= 0) return "cannot read";
            at += n;
        }
        if (memcmp(sent, got, sizeof(got))) return "wrong data";
    }
    printf("init: 3 MiB there and back in %ld ms\n", ms_since(&start));
    int status = 1;
    if (syscall(__NR_shutdown, s, SEND) || read(s, got, 1) != 0 || wait(&status) < 0 || status) return "no end";
    close(s);
    a.port = 1;
    const int none = syscall(__NR_socket, FAMILY, STREAM, 0);
    if (syscall(__NR_connect, none, &a, sizeof(a)) == 0 || errno != ECONNRESET) return "a closed port answers";
    return "OK";
}

// "share TYPE NAME": works with files in a directory of the host.
static const char *share(const char *type, const char *name) {
    enum { SIZE = 3 << 20, FILES = 300 };
    static unsigned int data[1 << 18];
    static char list[4096], text[64];
    struct stat st;
    if (mount(name, "/mnt", type, 0, !strcmp(type, "9p") ? "trans=virtio,version=9p2000.L,msize=262144" : 0)) return "cannot mount";
    int fd = open("/mnt/hello.txt", O_RDONLY);
    if (fd < 0 || read(fd, text, sizeof(text) - 1) <= 0) return "cannot read";
    close(fd);
    printf("init: file says %s", text);
    if (open("/mnt/none", O_RDONLY) >= 0 || errno != ENOENT) return "a missing file opens";

    if (mkdir("/mnt/dir", 0750) || stat("/mnt/dir", &st) || (st.st_mode & 07777) != 0750 || !S_ISDIR(st.st_mode)) return "wrong directory";
    fd = open("/mnt/dir/big", O_CREAT | O_EXCL | O_RDWR, 0640);
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (int part = 0; part < SIZE / (int)sizeof(data); ++part) {
        for (unsigned int k = 0; k < 1 << 18; ++k) data[k] = (k + part) * 2654435761u;
        for (size_t at = 0; at < sizeof(data);) {
            const ssize_t n = write(fd, (char *)data + at, sizeof(data) - at);
            if (n <= 0) return "cannot write";
            at += n;
        }
    }
    if (fsync(fd) || fstat(fd, &st) || st.st_size != SIZE || (st.st_mode & 07777) != 0640) return "wrong size or mode";
    const long written = ms_since(&start);
    if (syscall(__NR_renameat2, AT_FDCWD, "/mnt/dir/big", AT_FDCWD, "/mnt/dir/large", 0) || symlink("dir/large", "/mnt/link")) return "cannot rename or link";
    close(fd);
    if (umount2("/mnt", 0) || mount(name, "/mnt", type, 0, !strcmp(type, "9p") ? "trans=virtio,version=9p2000.L,msize=262144" : 0)) return "cannot mount again";
    clock_gettime(CLOCK_MONOTONIC, &start);
    fd = open("/mnt/link", O_RDWR);
    for (int part = 0; part < SIZE / (int)sizeof(data); ++part) {
        for (size_t at = 0; at < sizeof(data);) {
            const ssize_t n = read(fd, (char *)data + at, sizeof(data) - at);
            if (n <= 0) return "file too short";
            at += n;
        }
        for (unsigned int k = 0; k < 1 << 18; ++k)
            if (data[k] != (k + part) * 2654435761u) return "wrong data";
    }
    printf("init: %s wrote in %ld ms, read in %ld ms\n", type, written, ms_since(&start));
    if (ftruncate(fd, 5) || lseek(fd, 0, SEEK_END) != 5) return "cannot truncate";
    if (unlink("/mnt/dir/large") || fstat(fd, &st) || st.st_size != 5) return "an open file goes away";
    close(fd);

    for (int i = 0; i < FILES; ++i) {
        snprintf(text, sizeof(text), "/mnt/dir/file%d", i);
        if ((fd = open(text, O_CREAT | O_WRONLY, 0600)) < 0) return "cannot create";
        close(fd);
    }
    int count = 0;
    fd = open("/mnt/dir", O_RDONLY | O_DIRECTORY);
    for (long n; (n = syscall(__NR_getdents64, fd, list, sizeof(list))) > 0;)
        for (long at = 0; at < n; at += *(unsigned short *)(list + at + 16)) ++count;
    close(fd);
    if (count != FILES + 2) return "wrong count of names";
    if (!rmdir("/mnt/dir") || errno != ENOTEMPTY) return "a full directory goes away";
    for (int i = 0; i < FILES; ++i) {
        snprintf(text, sizeof(text), "/mnt/dir/file%d", i);
        if (unlink(text)) return "cannot remove";
    }
    if (rmdir("/mnt/dir") || unlink("/mnt/link")) return "cannot remove the directory";
    fd = open("/mnt/from-guest", O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (write(fd, "written by the guest\n", 21) != 21) return "cannot write the last file";
    close(fd);
    return umount2("/mnt", 0) ? "cannot unmount" : "OK";
}

static long ms_since(const struct timespec *a) {
    struct timespec b;
    clock_gettime(CLOCK_MONOTONIC, &b);
    return (b.tv_sec - a->tv_sec) * 1000 + (b.tv_nsec - a->tv_nsec) / 1000000;
}

// "cpus": a process on each CPU passes a token to the next one by pipes, which takes an interrupt between CPUs each time.
static const char *cpus(void) {
    enum { MAX = 64, ROUNDS = 1000 };
    static int pipes[MAX][2];
    unsigned long set[16] = {0};
    int n = 0, status, bad = 0;
    if (syscall(__NR_sched_getaffinity, 0, sizeof(set), set) < 0) return "cannot count";
    while (n < MAX && set[n / (8 * sizeof(long))] >> n % (8 * sizeof(long)) & 1) ++n;
    for (int i = 0; i < n; ++i)
        if (pipe(pipes[i])) return "no pipes";
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (int i = 0; i < n; ++i) {
        if (fork()) continue;
        unsigned long one[16] = {0};
        unsigned int cpu = ~0u, token = 0;
        one[i / (8 * sizeof(long))] = 1ul << i % (8 * sizeof(long));
        syscall(__NR_sched_setaffinity, 0, sizeof(one), one);
        syscall(__NR_getcpu, &cpu, 0, 0);
        for (int r = 0; r < ROUNDS; ++r) {
            if (r || i) read(pipes[i][0], &token, sizeof(token));
            ++token;
            if (r + 1 < ROUNDS || i + 1 < n) write(pipes[(i + 1) % n][1], &token, sizeof(token));
        }
        exit(cpu == (unsigned int)i && token == (ROUNDS - 1u) * n + i + 1u ? 0 : 1);
    }
    for (int i = 0; i < n; ++i)
        if (wait(&status) < 0 || status) ++bad;
    printf("init: %d CPUs, %ld ms\n", n, ms_since(&start));
    return bad ? "wrong" : "OK";
}

// "input": the events of all input devices, until none has come for three seconds
static const char *input(void) {
    struct pollfd fds[8];
    char name[32];
    int n = 0, count = 0;
    for (; n < (int)(sizeof(fds) / sizeof(fds[0])); ++n) {
        snprintf(name, sizeof(name), "/dev/input/event%d", n);
        if ((fds[n].fd = open(name, O_RDONLY)) < 0) break;
        fds[n].events = POLLIN;
    }
    if (!n) return "no device";
    printf("init: %d input devices\n", n);
    while (poll(fds, n, 3000) > 0)
        for (int i = 0; i < n; ++i) {
            struct input_event e;
            if (!(fds[i].revents & POLLIN) || read(fds[i].fd, &e, sizeof(e)) != sizeof(e)) continue;
            printf("init: event%d type %u code %u value %d\n", i, e.type, e.code, e.value);
            ++count;
        }
    for (int i = 0; i < n; ++i) close(fds[i].fd);
    return count ? "OK" : "nothing came";
}

int main(void) {
    mount("dev", "/dev", "devtmpfs", 0, 0);
    struct utsname u;
    uname(&u);
    printf("init: %s %s on %s, pid %d\n", u.sysname, u.release, u.machine, getpid());

    // The timer interrupt has to run for this.
    struct timespec a, nap = {0, 200000000};
    clock_gettime(CLOCK_MONOTONIC, &a);
    nanosleep(&nap, 0);
    const long ms = ms_since(&a);
    printf(ms >= 200 && ms < 1000 ? "init: slept 200 ms\n" : "init: slept %ld ms, not 200\n", ms);

    char line[128];
    size_t n = 0;
    printf("init: ready\n");
    for (char c; read(0, &c, 1) == 1;) {
        if (c != '\n') {
            if (n + 1 < sizeof(line)) line[n++] = c;
            continue;
        }
        line[n] = 0;
        n = 0;
        if (!strcmp(line, "reset")) reboot(LINUX_REBOOT_CMD_RESTART);
        if (!strcmp(line, "disk")) printf("init: disk %s\n", disk());
        else if (!strncmp(line, "net ", 4)) printf("init: net %s\n", net(atoi(line + 4)));
        else if (!strncmp(line, "serve ", 6)) printf("init: serve %s\n", serve(atoi(line + 6)));
        else if (!strncmp(line, "vsock ", 6)) printf("init: vsock %s\n", vsock(atoi(line + 6), atoi(strchr(line + 6, ' ') + 1)));
        else if (!strncmp(line, "share ", 6)) {
            char *name = strchr(line + 6, ' ');
            *name = 0;
            printf("init: share %s\n", share(line + 6, name + 1));
        } else if (!strcmp(line, "clear")) printf("init: clear %s\n", clear());
        else if (!strcmp(line, "input")) printf("init: input %s\n", input());
        else if (!strcmp(line, "cpus")) printf("init: cpus %s\n", cpus());
        else printf("init: echo %s\n", line);
    }
    return 1;
}
