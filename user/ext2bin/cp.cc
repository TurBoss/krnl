#include "libc/stdio.h"

extern "C" int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: cp <src> <dst>\n");
        return 1;
    }
    FILE* in = fopen(argv[1], "r");
    if (!in) {
        fprintf(stderr, "cp: cannot open %s\n", argv[1]);
        return 1;
    }
    FILE* out = fopen(argv[2], "w");
    if (!out) {
        fclose(in);
        fprintf(stderr, "cp: cannot create %s\n", argv[2]);
        return 1;
    }
    char buf[512];
    for (;;) {
        const size_t n = fread(buf, 1, sizeof(buf), in);
        if (n == 0) break;
        if (fwrite(buf, 1, n, out) != n) {
            fclose(in);
            fclose(out);
            return 1;
        }
        if (n < sizeof(buf)) break;
    }
    fclose(in);
    fclose(out);
    return 0;
}
