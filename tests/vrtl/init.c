// First program of the i386 Linux guest: echoes lines typed on the console, "disk" tests the first disk, "net PORT" the network, "reset" ends it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <linux/in.h>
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

int main(void) {
    mount("dev", "/dev", "devtmpfs", 0, 0);
    struct utsname u;
    uname(&u);
    printf("init: %s %s on %s, pid %d\n", u.sysname, u.release, u.machine, getpid());

    // The timer interrupt has to run for this.
    struct timespec a, b, nap = {0, 200000000};
    clock_gettime(CLOCK_MONOTONIC, &a);
    nanosleep(&nap, 0);
    clock_gettime(CLOCK_MONOTONIC, &b);
    const long ms = (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000;
    printf("init: slept %s\n", ms >= 200 && ms < 1000 ? "200 ms" : "for a wrong time");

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
        else printf("init: echo %s\n", line);
    }
    return 1;
}
