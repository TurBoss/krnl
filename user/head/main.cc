// File prefix (leading lines) printing utility
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/stdlib.h"
#include "libc/unistd.h"

extern "C" int main(int argc, char** argv) {
    uint32_t max_lines = 5;
    const char* arg = (argc >= 2) ? argv[1] : ((argc == 1) ? argv[0] : nullptr);
    if (arg) {
        const int v = atoi(arg);
        if (v > 0) max_lines = static_cast<uint32_t>(v);
    }

    char in[256];
    size_t in_len = 0;
    for (;;) {
        const ssize_t n = read(0, in + in_len, sizeof(in) - 1 - in_len);
        if (n <= 0) break;
        in_len += static_cast<size_t>(n);
        if (in_len + 1 >= sizeof(in)) break;
    }

    size_t out_len = 0;
    uint32_t lines = 0;
    for (size_t i = 0; i < in_len; ++i) {
        if (in[i] == '\n') {
            ++lines;
            if (lines >= max_lines) break;
        }
        out_len = i + 1;
    }

    if (out_len > 0) write(1, in, out_len);
    close(0);
    close(1);
    return 0;
}
