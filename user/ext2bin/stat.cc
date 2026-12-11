#include "libc/stdio.h"
#include "libc/sys/stat.h"

extern "C" int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: stat <path>\n");
        return 1;
    }
    struct stat st{};
    if (stat(argv[1], &st) != 0) {
        fprintf(stderr, "stat: cannot stat %s\n", argv[1]);
        return 1;
    }
    printf("%s kind=%s size=%u\n",
           argv[1], S_ISDIR(st.st_mode) ? "dir" : "file",
           static_cast<unsigned>(st.st_size));
    return 0;
}
