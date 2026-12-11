#include "libc/stdio.h"
#include "libc/sys/stat.h"

extern "C" int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: mkdir <dir>...\n");
        return 1;
    }
    int rc = 0;
    for (int i = 1; i < argc; ++i) {
        if (mkdir(argv[i], 0755) != 0) {
            fprintf(stderr, "mkdir: cannot create %s\n", argv[i]);
            rc = 1;
        }
    }
    return rc;
}
