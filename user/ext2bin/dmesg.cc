// User-space utility to print the kernel log (/proc/kmsg)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/unistd.h"

extern "C" int main(int /*argc*/, char** /*argv*/) {
    int fd = open("/dev/klog", O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "dmesg: cannot open /dev/klog\n");
        return 1;
    }
    static char buf[2048];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return 1;
    buf[n] = '\0';
    printf("%s", buf);
    if (buf[n - 1] != '\n') printf("\n");
    return 0;
}
