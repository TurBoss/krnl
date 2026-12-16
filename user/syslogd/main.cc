// System log daemon persisting kernel and server messages
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/sys/stat.h"
#include "libc/unistd.h"

extern "C" int main(void) {
    uint32_t ticks = 0;
    readfile(AT_FDCWD, "/dev/ticks", &ticks, sizeof(ticks), 0);

    // The log may grow while it is read.
    size_t cap = 65536, len = 0;
    char* text = static_cast<char*>(malloc(cap));
    if (!text) return 1;
    len = static_cast<size_t>(snprintf(text, cap, "[syslogd] t=%u\n", static_cast<unsigned>(ticks)));
    const int fd = open("/dev/klog", O_RDONLY);
    for (ssize_t n; fd >= 0 && (n = read(fd, text + len, cap - len)) > 0;) {
        len += static_cast<size_t>(n);
        if (len < cap) continue;
        char* more = static_cast<char*>(realloc(text, cap * 2u));
        if (!more) break;
        text = more;
        cap *= 2u;
    }
    if (fd >= 0) close(fd);

    mkdir("/fs/var", 0755);
    if (writefile(AT_FDCWD, "/fs/var/syslog", text, len, O_WRONLY | O_CREAT | O_TRUNC) < 0) return 2;

    // FIFO sync barrier via stat before exiting.
    struct stat st{};
    stat("/fs/var/syslog", &st);
    return 0;
}
