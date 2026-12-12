#include "libc/stdio.h"
#include "libc/string.h"

namespace {
const char* host_arch() {
#if defined(__riscv)
    return "riscv64";
#elif defined(__aarch64__)
    return "aarch64";
#elif defined(__x86_64__)
    return "x86_64";
#elif defined(__i386__)
    return "x86";
#elif defined(__sparc__)
    return "sparc64";
#elif defined(__powerpc64__)
    return "ppc64";
#elif defined(__powerpc__)
    return "ppc";
#elif defined(__mips__)
    return "mips64";
#else
    return "unknown";
#endif
}
} // namespace

extern "C" int main(int argc, char** argv) {
    if (argc >= 2 && strcmp(argv[1], "-m") == 0) {
        printf("%s\n", host_arch());
    } else if (argc >= 2 && strcmp(argv[1], "-s") == 0) {
        printf("krnl\n");
    } else if (argc >= 2 && strcmp(argv[1], "-a") == 0) {
        printf("krnl 0.16 %s planB\n", host_arch());
    } else {
        printf("krnl %s planB\n", host_arch());
    }
    return 0;
}
