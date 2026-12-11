#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"

extern "C" int main(int argc, char** argv) {
    int want_lines = 10;
    const char* file = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
            want_lines = atoi(argv[++i]);
        } else if (argv[i][0] >= '0' && argv[i][0] <= '9' && !file) {
            want_lines = atoi(argv[i]);
        } else {
            file = argv[i];
        }
    }
    if (want_lines <= 0) return 0;

    char buf[1024];
    size_t len = 0;
    if (file) {
        FILE* f = fopen(file, "r");
        if (!f) {
            fprintf(stderr, "tail: cannot open %s\n", file);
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
    while (len > 0 && buf[len - 1] == '\n') --len;
    size_t start = len;
    int seen = 0;
    while (start > 0) {
        if (buf[start - 1] == '\n') {
            ++seen;
            if (seen == want_lines) break;
        }
        --start;
    }
    if (len > start) write(1, buf + start, len - start);
    return 0;
}
