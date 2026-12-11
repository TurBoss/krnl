#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"

namespace {

void process_line(const char* line, size_t len, char delim, int field) {
    int cur = 1;
    size_t start = 0;
    for (size_t i = 0; i <= len; ++i) {
        if (i == len || line[i] == delim) {
            if (cur == field) {
                for (size_t k = start; k < i; ++k) printf("%c", line[k]);
                printf("\n");
                return;
            }
            ++cur;
            start = i + 1;
        }
    }
    printf("\n");
}

} // namespace

extern "C" int main(int argc, char** argv) {
    char delim = '\t';
    int field = 1;
    const char* file = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-d") == 0 && i + 1 < argc) {
            delim = argv[++i][0];
        } else if (strncmp(argv[i], "-d", 2) == 0 && argv[i][2] != '\0') {
            delim = argv[i][2];
        } else if (strcmp(argv[i], "-f") == 0 && i + 1 < argc) {
            field = atoi(argv[++i]);
        } else if (strncmp(argv[i], "-f", 2) == 0 && argv[i][2] != '\0') {
            field = atoi(argv[i] + 2);
        } else {
            file = argv[i];
        }
    }
    if (field < 1) field = 1;

    static char buf[1024];
    size_t total = 0;
    if (file) {
        FILE* f = fopen(file, "r");
        if (!f) { fprintf(stderr, "cut: cannot open %s\n", file); return 1; }
        while (total + 1 < sizeof(buf)) {
            size_t n = fread(buf + total, 1, sizeof(buf) - 1 - total, f);
            if (n == 0) break;
            total += n;
            if (n < 256) break;
        }
        fclose(f);
    } else {
        ssize_t n = read(0, buf, sizeof(buf) - 1);
        if (n > 0) total = static_cast<size_t>(n);
    }
    buf[total] = '\0';

    size_t i = 0;
    while (i < total) {
        size_t s = i;
        while (i < total && buf[i] != '\n' && buf[i] != '\r') ++i;
        process_line(buf + s, i - s, delim, field);
        while (i < total && (buf[i] == '\n' || buf[i] == '\r')) ++i;
    }
    return 0;
}
