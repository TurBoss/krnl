#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/unistd.h"

extern "C" int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: tee <file>\n");
        return 1;
    }
    static char buf[1024];
    ssize_t n = read(0, buf, sizeof(buf) - 1);
    if (n < 0) n = 0;
    if (n > 0) {
        write(1, buf, static_cast<size_t>(n));
    }
    FILE* out = fopen(argv[1], "w");
    if (!out) {
        fprintf(stderr, "tee: cannot open %s\n", argv[1]);
        return 1;
    }
    if (n > 0) {
        fwrite(buf, 1, static_cast<size_t>(n), out);
    }
    fclose(out);
    return 0;
}
