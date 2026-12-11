#include "libc/stdio.h"
#include "libc/string.h"

extern "C" int main(int argc, char** argv) {
    int start = 1;
    bool no_nl = false;
    if (argc >= 2 && strcmp(argv[1], "-n") == 0) {
        no_nl = true;
        start = 2;
    }
    for (int i = start; i < argc; ++i) {
        if (i > start) printf(" ");
        printf("%s", argv[i]);
    }
    if (!no_nl) printf("\n");
    return 0;
}
