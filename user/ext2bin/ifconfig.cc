// Shows and configures network interfaces (/net/interfaces, /net/<interface>/ctl)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/unistd.h"
#include "libc/fcntl.h"

namespace {

int show(const char* path) {
    const int fd = open(path, O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "ifconfig: cannot open %s\n", path);
        return 1;
    }
    char buf[1024];
    size_t at = 0;
    for (ssize_t n; (n = pread(fd, buf, sizeof(buf), at)) > 0; at += static_cast<size_t>(n)) write(1, buf, static_cast<size_t>(n));
    close(fd);
    return 0;
}

} // namespace

// ifconfig [interface [command argument...]]
extern "C" int main(int argc, char** argv) {
    if (argc < 2) return show("/dev/net/interfaces");
    char path[64];
    snprintf(path, sizeof(path), "/dev/net/%s/%s", argv[1], argc > 2 ? "ctl" : "status");
    if (argc == 2) return show(path);
    char cmd[256]{};
    size_t n = 0;
    for (int i = 2; i < argc; ++i) n += static_cast<size_t>(snprintf(cmd + n, sizeof(cmd) - n, "%s%s", i > 2 ? " " : "", argv[i])), n = n < sizeof(cmd) ? n : sizeof(cmd) - 1;
    const int fd = open(path, O_WRONLY);
    const bool ok = fd >= 0 && write(fd, cmd, n) > 0;
    if (fd >= 0) close(fd);
    if (!ok) fprintf(stderr, "ifconfig: %s: \"%s\" failed\n", argv[1], cmd);
    return ok ? 0 : 1;
}
