// User-space utility to display process environment variables
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/unistd.h"

extern "C" int main(int /*argc*/, char** /*argv*/) {
    int fd = open("/proc/env", O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "env: cannot open /proc/env\n");
        return 1;
    }
    char buf[256]{};
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = '\0';
    for (ssize_t i = 0; i < n; ++i) {
        if (buf[i] == ' ') printf("\n");
        else printf("%c", buf[i]);
    }
    if (buf[n - 1] != '\n') printf("\n");
    return 0;
}
