// System log daemon persisting kernel and server messages
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/sys/stat.h"
#include "libc/unistd.h"

extern "C" int main(void) {
    uint32_t ticks = 0;
    readfile(AT_FDCWD, "/dev/ticks", &ticks, sizeof(ticks), 0);

    char kbuf[384]{};
    ssize_t klen = readfile(AT_FDCWD, "/dev/klog", kbuf, sizeof(kbuf) - 1, 0);
    if (klen < 0) klen = 0;
    kbuf[klen] = '\0';

    mkdir("/fs/var", 0755);

    char out[512]{};
    const int n = snprintf(out, sizeof(out), "[syslogd] t=%u\n%s",
                           static_cast<unsigned>(ticks), kbuf);
    if (n <= 0) return 1;
    const size_t len = (static_cast<size_t>(n) < sizeof(out)) ? static_cast<size_t>(n) : (sizeof(out) - 1);
    if (writefile(AT_FDCWD, "/fs/var/syslog", out, len, O_WRONLY | O_CREAT) < 0) {
        return 2;
    }

    // FIFO sync barrier via stat before exiting.
    struct stat st{};
    stat("/fs/var/syslog", &st);
    return 0;
}
