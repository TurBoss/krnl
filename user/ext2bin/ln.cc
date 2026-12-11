#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/unistd.h"

extern "C" int main(int argc, char** argv) {
    if (argc < 4 || strcmp(argv[1], "-s") != 0) {
        fprintf(stderr, "usage: ln -s <target> <linkpath>\n");
        return 1;
    }
    if (symlink(argv[2], argv[3]) != 0) {
        fprintf(stderr, "ln: failed %s -> %s\n", argv[3], argv[2]);
        return 1;
    }
    return 0;
}
