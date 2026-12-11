#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/sys/stat.h"
#include "libc/unistd.h"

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
    if (strncmp(argv[1], "/ext2/", 6) == 0) {
        int cfd = open("/ext2/.ctl", O_RDWR);
        if (cfd >= 0) {
            char cmd[128];
            int n = snprintf(cmd, sizeof(cmd), "stat %s", argv[1] + 6);
            if (n > 0) write(cfd, cmd, static_cast<size_t>(n));
            char resp[96]{};
            ssize_t rn = read(cfd, resp, sizeof(resp) - 1);
            close(cfd);
            if (rn > 0 && strncmp(resp, "mode=", 5) == 0) {
                while (rn > 0 && (resp[rn - 1] == '\n' || resp[rn - 1] == '\r')) resp[--rn] = '\0';
                printf("%s kind=%s %s\n", argv[1], S_ISDIR(st.st_mode) ? "dir" : "file", resp);
                return 0;
            }
        }
    }
    printf("%s kind=%s size=%u\n",
           argv[1], S_ISDIR(st.st_mode) ? "dir" : "file",
           static_cast<unsigned>(st.st_size));
    return 0;
}
