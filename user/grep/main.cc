// Pattern-matching line filter utility
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/string.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/unistd.h"

namespace {

bool find_pat(const char* hay, size_t hay_len, const char* pat, size_t pat_len, size_t from, size_t& out) {
    if (pat_len == 0) { out = from; return true; }
    if (pat_len > hay_len) return false;
    for (size_t i = from; i + pat_len <= hay_len; ++i) {
        if (memcmp(hay + i, pat, pat_len) == 0) { out = i; return true; }
    }
    return false;
}

bool write_colored(const char* line, size_t text_len, bool has_nl, const char* pat, size_t pat_len) {
    static constexpr char kStart[] = "\x1b[01;31m";
    static constexpr char kEnd[]   = "\x1b[m";
    size_t pos = 0;
    size_t hit = 0;
    while (pat_len > 0 && pos < text_len && find_pat(line, text_len, pat, pat_len, pos, hit)) {
        if (hit > pos && fwrite(line + pos, 1, hit - pos, stdout) != hit - pos) return false;
        if (fwrite(kStart, 1, sizeof(kStart) - 1, stdout) != sizeof(kStart) - 1) return false;
        if (fwrite(line + hit, 1, pat_len, stdout) != pat_len) return false;
        if (fwrite(kEnd, 1, sizeof(kEnd) - 1, stdout) != sizeof(kEnd) - 1) return false;
        pos = hit + pat_len;
    }
    if (pos < text_len && fwrite(line + pos, 1, text_len - pos, stdout) != text_len - pos) return false;
    if (has_nl && fputc('\n', stdout) == EOF) return false;
    return true;
}

} // namespace

extern "C" int main(int argc, char** argv) {
    bool use_color = false;
    int argi = 1;
    for (; argi < argc; ++argi) {
        const char* a = argv[argi];
        if (strcmp(a, "--") == 0) { ++argi; break; }
        if (strcmp(a, "--color") == 0 || strcmp(a, "--colour") == 0) {
            use_color = true;
        } else if (strncmp(a, "--color=", 8) == 0 || strncmp(a, "--colour=", 9) == 0) {
            const char* v = (a[5] == 'r') ? (a + 8) : (a + 9);
            if (strcmp(v, "always") == 0 || strcmp(v, "yes") == 0 || strcmp(v, "force") == 0) use_color = true;
            else if (strcmp(v, "never") == 0 || strcmp(v, "no") == 0 || strcmp(v, "none") == 0) use_color = false;
            else if (strcmp(v, "auto") == 0 || strcmp(v, "tty") == 0 || strcmp(v, "if-tty") == 0) use_color = isatty(1) != 0;
            else {
                fprintf(stderr, "grep: invalid argument '%s' for '--color'\n", v);
                return 2;
            }
        } else {
            break;
        }
    }
    const char* pat = (argi < argc) ? argv[argi] : ((argc == 1) ? argv[0] : "");
    const size_t pat_len = strlen(pat);

    char* line = nullptr;
    size_t capacity = 0;
    int status = 0;
    for (;;) {
        const ssize_t n = getline(&line, &capacity, stdin);
        if (n < 0) {
            if (!feof(stdin) || ferror(stdin)) status = 2;
            break;
        }
        const size_t len = static_cast<size_t>(n);
        const bool has_nl = len > 0 && line[len - 1] == '\n';
        const size_t text_len = len - (has_nl ? 1u : 0u);
        size_t hit = 0;
        if (find_pat(line, text_len, pat, pat_len, 0, hit)) {
            const bool ok = use_color
                ? write_colored(line, text_len, has_nl, pat, pat_len)
                : (fwrite(line, 1, len, stdout) == len);
            if (!ok) {
                status = 2;
                break;
            }
        }
    }
    free(line);
    return status;
}
