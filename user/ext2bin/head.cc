#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"

extern "C" int main(int argc, char** argv) {
    int max_lines = 10;
    const char* file = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
            max_lines = atoi(argv[++i]);
        } else if (argv[i][0] >= '0' && argv[i][0] <= '9' && !file) {
            max_lines = atoi(argv[i]);
        } else {
            file = argv[i];
        }
    }
    if (max_lines < 0) max_lines = 0;

    char buf[1024];
    size_t len = 0;
    if (file) {
        FILE* f = fopen(file, "r");
        if (!f) {
            fprintf(stderr, "head: cannot open %s\n", file);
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
    size_t out_len = 0;
    int lines = 0;
    for (size_t i = 0; i < len && lines < max_lines; ++i) {
        if (buf[i] == '\n') {
            ++lines;
            if (lines == max_lines) break;
        }
        ++out_len;
    }
    if (out_len > 0) write(1, buf, out_len);
    return 0;
}
