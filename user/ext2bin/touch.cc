#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/unistd.h"

extern "C" int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: touch <path>\n");
        return 1;
    }
    const char* path = argv[1];
    if (strncmp(path, "/ext2/", 6) == 0) {
        int cfd = open("/ext2/.ctl", O_RDWR);
        if (cfd >= 0) {
            char cmd[128];
            int n = snprintf(cmd, sizeof(cmd), "touch %s", path + 6);
            if (n > 0) write(cfd, cmd, static_cast<size_t>(n));
            char resp[16]{};
            read(cfd, resp, sizeof(resp) - 1);
            close(cfd);
            return (resp[0] == 'o' && resp[1] == 'k') ? 0 : 1;
        }
    }
    int fd = open(path, O_WRONLY | O_CREAT);
    if (fd < 0) {
        fprintf(stderr, "touch: cannot touch %s\n", path);
        return 1;
    }
    close(fd);
    return 0;
}
