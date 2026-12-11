#include "libc/stdlib.h"
#include "libc/unistd.h"

extern "C" int main(int argc, char** argv) {
    int ms = (argc >= 2) ? atoi(argv[1]) : 10;
    if (ms < 1) ms = 1;
    usleep(static_cast<uint32_t>(ms) * 1000u);
    return 0;
}
