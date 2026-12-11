#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/unistd.h"

extern "C" int main(int argc, char** argv) {
    int sig = 15; // SIGTERM
    int argi = 1;
    if (argc >= 3 && argv[1][0] == '-') {
        sig = atoi(argv[1] + 1);
        argi = 2;
    }
    if (argi >= argc) {
        fprintf(stderr, "usage: kill [-sig] <pid>\n");
        return 1;
    }
    const int pid = atoi(argv[argi]);
    if (kill(pid, sig) != 0) {
        fprintf(stderr, "kill: failed pid=%d sig=%d\n", pid, sig);
        return 1;
    }
    return 0;
}
