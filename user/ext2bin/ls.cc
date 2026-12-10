#include "libc/dirent.h"
#include "libc/stdio.h"

extern "C" int main(int argc, char** argv) {
    const char* path = (argc >= 2) ? argv[1] : "/";
    DIR* dir = opendir(path);
    if (!dir) {
        fprintf(stderr, "ls: cannot open %s\n", path);
        return 1;
    }
    bool first = true;
    while (struct dirent* de = readdir(dir)) {
        if (!first) printf(" ");
        printf("%s", de->d_name);
        first = false;
    }
    printf("\n");
    closedir(dir);
    return 0;
}
