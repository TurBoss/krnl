#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/unistd.h"

extern "C" int main(int argc, char** argv) {
    if (argc == 4 && strcmp(argv[1], "-s") == 0) {
        if (symlink(argv[2], argv[3]) != 0) {
            fprintf(stderr, "ln: failed %s -> %s\n", argv[3], argv[2]);
            return 1;
        }
        return 0;
    }
    if (argc == 3 && strncmp(argv[1], "/ext2/", 6) == 0 && strncmp(argv[2], "/ext2/", 6) == 0) {
        int cfd = open("/ext2/.ctl", O_RDWR);
        if (cfd < 0) return 1;
        char cmd[128];
        int n = snprintf(cmd, sizeof(cmd), "link %s %s", argv[1] + 6, argv[2] + 6);
        if (n > 0) write(cfd, cmd, static_cast<size_t>(n));
        char resp[16]{};
        read(cfd, resp, sizeof(resp) - 1);
        close(cfd);
        return (resp[0] == 'o' && resp[1] == 'k') ? 0 : 1;
    }
    fprintf(stderr, "usage: ln [-s] <target> <linkpath>\n");
    return 1;
}
