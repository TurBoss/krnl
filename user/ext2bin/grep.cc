#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/unistd.h"

namespace {

bool str_contains(const char* hay, size_t hlen, const char* pat, size_t plen) {
    if (plen == 0) return true;
    if (plen > hlen) return false;
    for (size_t i = 0; i + plen <= hlen; ++i) {
        size_t j = 0;
        while (j < plen && hay[i + j] == pat[j]) ++j;
        if (j == plen) return true;
    }
    return false;
}

} // namespace

extern "C" int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: grep <pattern> [file]\n");
        return 1;
    }
    const char* pat = argv[1];
    const size_t plen = strlen(pat);

    char buf[1024];
    size_t len = 0;
    if (argc >= 3) {
        FILE* f = fopen(argv[2], "r");
        if (!f) {
            fprintf(stderr, "grep: cannot open %s\n", argv[2]);
            return 1;
        }
        len = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
    } else {
        while (len + 1 < sizeof(buf)) {
            const ssize_t n = read(0, buf + len, sizeof(buf) - 1 - len);
            if (n <= 0) break;
            len += static_cast<size_t>(n);
        }
    }
    buf[len] = '\0';

    char out[1024];
    size_t out_len = 0;
    size_t line_start = 0;
    for (size_t i = 0; i <= len; ++i) {
        if (i == len || buf[i] == '\n') {
            const size_t llen = i - line_start;
            if (llen > 0 && str_contains(buf + line_start, llen, pat, plen)) {
                if (out_len > 0 && out_len + 1 < sizeof(out)) out[out_len++] = '\n';
                for (size_t k = 0; k < llen && out_len + 1 < sizeof(out); ++k) {
                    out[out_len++] = buf[line_start + k];
                }
            }
            line_start = i + 1;
        }
    }
    if (out_len > 0) write(1, out, out_len);
    return (out_len > 0) ? 0 : 1;
}
