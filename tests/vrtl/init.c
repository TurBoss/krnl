// First program of the i386 Linux guest: echoes lines typed on the console, "reset" ends it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <stdio.h>
#include <string.h>
#include <sys/reboot.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

int main(void) {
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
        printf("init: echo %s\n", line);
    }
    return 1;
}
