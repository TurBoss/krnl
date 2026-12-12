// Network interface configuration and status utility (/net/status)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/stdio.h"
#include "libc/string.h"

namespace {

void show_net(const char* label, const char* path) {
    FILE* f = fopen(path, "r");
    if (!f) return;
    char buf[128]{};
    const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    if (n > 0) {
        buf[n] = '\0';
        size_t len = strlen(buf);
        while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) buf[--len] = '\0';
        printf("%s: %s\n", label, buf);
    }
}

} // namespace

extern "C" int main(int /*argc*/, char** /*argv*/) {
    show_net("eth0", "/net/ip");
    show_net("arp", "/net/arp");
    return 0;
}
