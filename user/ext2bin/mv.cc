#include "libc/stdio.h"
#include "libc/unistd.h"

extern "C" int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: mv <old> <new>\n");
        return 1;
    }
    if (rename(argv[1], argv[2]) != 0) {
        fprintf(stderr, "mv: failed %s -> %s\n", argv[1], argv[2]);
        return 1;
    }
    return 0;
}
