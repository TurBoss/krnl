// User-space utility to display process environment variables
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/stdio.h"

extern "C" int main(int /*argc*/, char** /*argv*/) {
    FILE* f = fopen("/proc/env", "r");
    if (!f) {
        fprintf(stderr, "env: cannot open /proc/env\n");
        return 1;
    }
    for (int c; (c = fgetc(f)) != EOF;) putchar(c == '\0' ? '\n' : c);
    fclose(f);
    return 0;
}
