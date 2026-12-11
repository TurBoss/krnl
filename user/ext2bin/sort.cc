#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"

namespace {

bool g_reverse = false;

int cmp_lines(const void* a, const void* b) {
    const char* sa = *static_cast<const char* const*>(a);
    const char* sb = *static_cast<const char* const*>(b);
    const int c = strcmp(sa, sb);
    return g_reverse ? -c : c;
}

} // namespace

extern "C" int main(int argc, char** argv) {
    const char* file = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-r") == 0) g_reverse = true;
        else file = argv[i];
    }
    static char buf[1024];
    size_t len = 0;
    if (file) {
        FILE* f = fopen(file, "r");
        if (!f) { fprintf(stderr, "sort: cannot open %s\n", file); return 1; }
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

    const char* lines[64]{};
    size_t nlines = 0;
    char* tok = strtok(buf, "\n");
    while (tok && nlines < 64) {
        lines[nlines++] = tok;
        tok = strtok(nullptr, "\n");
    }
    qsort(lines, nlines, sizeof(lines[0]), cmp_lines);
    for (size_t i = 0; i < nlines; ++i) {
        if (i > 0) write(1, "\n", 1);
        write(1, lines[i], strlen(lines[i]));
    }
    return 0;
}
