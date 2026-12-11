#include "libc/stdio.h"
#include "libc/sys/stat.h"

extern "C" int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: chmod <octal> <path>\n");
        return 1;
    }
    uint32_t mode = 0;
    for (const char* p = argv[1]; *p >= '0' && *p <= '7'; ++p) {
        mode = (mode << 3) | static_cast<uint32_t>(*p - '0');
    }
    if (chmod(argv[2], mode) != 0) {
        fprintf(stderr, "chmod: failed %s\n", argv[2]);
        return 1;
    }
    return 0;
}
