// First program of the i386 Linux guest: echoes lines typed on the console, "disk" tests the first disk, "reset" ends it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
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
        else printf("init: echo %s\n", line);
    }
    return 1;
}
