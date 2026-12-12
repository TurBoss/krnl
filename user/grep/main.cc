// Pattern-matching line filter utility
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/string.h"
#include "libc/unistd.h"

namespace {

bool contains(const char* hay, size_t hay_len, const char* pat, size_t pat_len) {
    if (pat_len == 0) return true;
    if (pat_len > hay_len) return false;
    for (size_t i = 0; i + pat_len <= hay_len; ++i) {
        if (memcmp(hay + i, pat, pat_len) == 0) return true;
    }
    return false;
}

} // namespace

extern "C" int main(int argc, char** argv) {
    const char* pat = (argc >= 2) ? argv[1] : ((argc == 1) ? argv[0] : "");
    const size_t pat_len = strlen(pat);

    char in[256];
    size_t in_len = 0;
    for (;;) {
        const ssize_t n = read(0, in + in_len, sizeof(in) - 1 - in_len);
        if (n <= 0) break;
        in_len += static_cast<size_t>(n);
        if (in_len + 1 >= sizeof(in)) break;
    }
    in[in_len] = '\0';

    char out[256];
    size_t out_len = 0, line_start = 0;
    for (size_t i = 0; i <= in_len; ++i) {
        if (i == in_len || in[i] == '\n') {
            const size_t llen = i - line_start;
            if (llen > 0 && contains(in + line_start, llen, pat, pat_len)) {
                if (out_len > 0 && out_len + 1 < sizeof(out)) out[out_len++] = '\n';
                for (size_t k = 0; k < llen && out_len + 1 < sizeof(out); ++k) {
                    out[out_len++] = in[line_start + k];
                }
            }
            line_start = i + 1;
        }
    }

    if (out_len > 0) write(1, out, out_len);
    close(0);
    close(1);
    return 0;
}
