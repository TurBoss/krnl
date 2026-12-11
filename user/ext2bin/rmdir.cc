#include "libc/stdio.h"
#include "libc/sys/stat.h"
#include "libc/unistd.h"

extern "C" int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: rmdir <dir>\n");
        return 1;
    }
    struct stat st{};
    if (stat(argv[1], &st) != 0 || !S_ISDIR(st.st_mode)) {
        fprintf(stderr, "rmdir: not a directory: %s\n", argv[1]);
        return 1;
    }
    if (unlink(argv[1]) != 0) {
        fprintf(stderr, "rmdir: failed to remove %s (not empty?)\n", argv[1]);
        return 1;
    }
    return 0;
}
