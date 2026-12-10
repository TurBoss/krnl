#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"
#include "libc/fcntl.h"
#include "libc/sys/wait.h"

extern "C" int main(void) {
    // 1. Standard POSIX pipe + fork + write + read + waitpid.
    int p[2] = {-1, -1};
    bool fp_ok = false;
    if (pipe(p) == 0) {
        const pid_t pid = fork();
        if (pid == 0) {
            close(p[0]);
            const char* msg = "LIBC-PIPE";
            write(p[1], msg, strlen(msg));
            close(p[1]);
            exit(0);
        }
        if (pid > 0) {
            close(p[1]);
            char buf[32];
            memset(buf, 0, sizeof(buf));
            const ssize_t n = read(p[0], buf, sizeof(buf) - 1);
            close(p[0]);
            int st = -1;
            const pid_t w = waitpid(pid, &st, 0);
            fp_ok = (w == pid && st == 0 && n == 9 && strcmp(buf, "LIBC-PIPE") == 0);
        }
    }

    // 2. Standard malloc + calloc + realloc + free + snprintf.
    bool mem_ok = false;
    char* a = static_cast<char*>(calloc(1, 32));
    if (a && a[0] == 0 && a[31] == 0) {
        strcpy(a, "krnl-");
        a = static_cast<char*>(realloc(a, 128));
        if (a && strcmp(a, "krnl-") == 0) {
            char fmtbuf[64];
            snprintf(fmtbuf, sizeof(fmtbuf), "%s%d-%x", a, 83, 0x2a);
            mem_ok = (strcmp(fmtbuf, "krnl-83-2a") == 0);
        }
    }
    free(a);

    // 3. Standard open + read + close on /dev/urandom.
    bool rng_ok = false;
    const int rfd = open("/dev/urandom", O_RDONLY);
    if (rfd >= 0) {
        uint8_t r[8];
        memset(r, 0, sizeof(r));
        const ssize_t n = read(rfd, r, sizeof(r));
        close(rfd);
        bool nz = false;
        for (size_t i = 0; i < sizeof(r); ++i) {
            if (r[i] != 0) nz = true;
        }
        rng_ok = (n == 8 && nz);
    }

    return (fp_ok && mem_ok && rng_ok) ? 0 : 1;
}
