// Hexadecimal and ASCII file dump utility
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/unistd.h"

extern "C" int main(void) {
    uint8_t in[32];
    size_t in_len = 0;
    for (;;) {
        const ssize_t n = read(0, in + in_len, sizeof(in) - in_len);
        if (n <= 0) break;
        in_len += static_cast<size_t>(n);
        if (in_len >= sizeof(in)) break;
    }

    static constexpr char kHex[] = "0123456789abcdef";
    char out[128];
    size_t pos = 0;
    const size_t lim = (in_len < 16) ? in_len : 16;
    for (size_t i = 0; i < lim && pos + 3 < sizeof(out); ++i) {
        if (i > 0) out[pos++] = ' ';
        out[pos++] = kHex[(in[i] >> 4) & 0xFu];
        out[pos++] = kHex[in[i] & 0xFu];
    }

    if (pos > 0) write(1, out, pos);
    close(0);
    close(1);
    return 0;
}
