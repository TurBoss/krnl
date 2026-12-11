#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/unistd.h"

extern "C" int main(int argc, char** argv) {
    const char* file = (argc >= 2) ? argv[1] : nullptr;
    static char buf[1024];
    size_t len = 0;
    if (file) {
        FILE* f = fopen(file, "r");
        if (!f) { fprintf(stderr, "uniq: cannot open %s\n", file); return 1; }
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

    const char* prev = nullptr;
    bool first = true;
    char* tok = strtok(buf, "\n");
    while (tok) {
        if (!prev || strcmp(prev, tok) != 0) {
            if (!first) write(1, "\n", 1);
            write(1, tok, strlen(tok));
            first = false;
            prev = tok;
        }
        tok = strtok(nullptr, "\n");
    }
    return 0;
}
