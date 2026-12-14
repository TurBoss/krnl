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
    // The log is read to its end; each read continues at the descriptor's offset.
    char buf[1024];
    char last = '\n';
    bool any = false;
    for (ssize_t n; (n = read(fd, buf, sizeof(buf))) > 0;) {
        fwrite(buf, 1, static_cast<size_t>(n), stdout);
        last = buf[n - 1];
        any = true;
    }
    close(fd);
    if (!any) return 1;
    if (last != '\n') printf("\n");
    return 0;
}
