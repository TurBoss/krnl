#include "libc/stdio.h"
#include "libc/unistd.h"

extern "C" int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: cat <file>...\n");
        return 1;
    }
    char buf[512];
    for (int i = 1; i < argc; ++i) {
        FILE* f = fopen(argv[i], "r");
        if (!f) {
            fprintf(stderr, "cat: cannot open %s\n", argv[i]);
            return 1;
        }
        for (;;) {
            const size_t n = fread(buf, 1, sizeof(buf), f);
            if (n == 0) break;
            fwrite(buf, 1, n, stdout);
            if (n < sizeof(buf)) break;
        }
        fclose(f);
    }
    return 0;
}
