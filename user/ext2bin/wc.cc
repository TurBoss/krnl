#include "libc/stdio.h"
#include "libc/unistd.h"

extern "C" int main(int argc, char** argv) {
    char buf[1024];
    size_t bytes = 0;
    if (argc >= 2) {
        FILE* f = fopen(argv[1], "r");
        if (!f) {
            fprintf(stderr, "wc: cannot open %s\n", argv[1]);
            return 1;
        }
        bytes = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
    } else {
        while (bytes + 1 < sizeof(buf)) {
            const ssize_t n = read(0, buf + bytes, sizeof(buf) - 1 - bytes);
            if (n <= 0) break;
            bytes += static_cast<size_t>(n);
        }
    }
    size_t lines = 0, words = 0;
    bool in_word = false;
    for (size_t i = 0; i < bytes; ++i) {
        const char c = buf[i];
        if (c == '\n') ++lines;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            in_word = false;
        } else if (!in_word) {
            in_word = true;
            ++words;
        }
    }
    if (bytes > 0 && lines == 0) lines = 1;
    printf("lines=%u words=%u bytes=%u",
           static_cast<unsigned>(lines),
           static_cast<unsigned>(words),
           static_cast<unsigned>(bytes));
    return 0;
}
