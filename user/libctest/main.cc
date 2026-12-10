#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"
#include "libc/fcntl.h"
#include "libc/dirent.h"
#include "libc/sys/stat.h"
#include "libc/sys/socket.h"
#include "libc/sys/wait.h"
#include "abi/endian.h"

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

    // 4. POSIX mkdir + open/write + stat + rename + opendir/readdir + unlink.
    bool fs_ok = false;
    if (mkdir("/fs/lctmp", 0755) == 0) {
        const int f = open("/fs/lctmp/a", O_WRONLY | O_CREAT);
        if (f >= 0) {
            write(f, "posix-fs", 8);
            close(f);
            struct stat st{};
            if (stat("/fs/lctmp/a", &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 8 &&
                rename("/fs/lctmp/a", "/fs/lctmp/b") == 0) {
                DIR* dir = opendir("/fs/lctmp");
                bool saw_b = false;
                if (dir) {
                    struct dirent* ent;
                    while ((ent = readdir(dir)) != nullptr) {
                        if (strcmp(ent->d_name, "b") == 0) saw_b = true;
                    }
                    closedir(dir);
                }
                if (saw_b && unlink("/fs/lctmp/b") == 0) fs_ok = true;
            }
        }
    }

    // 5. POSIX BSD socket(AF_INET, SOCK_DGRAM) + connect + send + recv.
    bool sock_ok = false;
    const int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s >= 0) {
        struct sockaddr_in sin{};
        sin.sin_family = AF_INET;
        sin.sin_port = abi::cpu_to_be16(5555);
        sin.sin_addr.s_addr = abi::cpu_to_be32(0x0A000202u); // 10.0.2.2
        if (connect(s, reinterpret_cast<const struct sockaddr*>(&sin), sizeof(sin)) == 0) {
            const char* ping = "bsd-sock";
            if (send(s, ping, strlen(ping), 0) >= 0) {
                sock_ok = true;
            }
        }
        close(s);
    }

    // 6. POSIX FILE* stdio (fopen/fprintf/fclose/fgets) + setenv/getenv + TCP bind/listen.
    bool stdio_ok = false;
    {
        FILE* wf = fopen("/fs/lctmp/stdio.txt", "w");
        if (wf) {
            fprintf(wf, "hello-%d\n", 98);
            fclose(wf);
            FILE* rf = fopen("/fs/lctmp/stdio.txt", "r");
            if (rf) {
                char line[32]{};
                if (fgets(line, sizeof(line), rf) && strcmp(line, "hello-98\n") == 0) {
                    stdio_ok = true;
                }
                fclose(rf);
            }
            unlink("/fs/lctmp/stdio.txt");
        }
    }
    bool env_ok = (setenv("LIBC_KRNL", "yes98", 1) == 0);
    if (env_ok) {
        const char* v = getenv("LIBC_KRNL");
        env_ok = (v != nullptr && strcmp(v, "yes98") == 0);
    }
    bool srv_sock_ok = false;
    {
        const int ls = socket(AF_INET, SOCK_STREAM, 0);
        if (ls >= 0) {
            struct sockaddr_in sin{};
            sin.sin_family = AF_INET;
            sin.sin_port = abi::cpu_to_be16(9198);
            sin.sin_addr.s_addr = 0;
            if (bind(ls, reinterpret_cast<const struct sockaddr*>(&sin), sizeof(sin)) == 0 &&
                listen(ls, 2) == 0) {
                srv_sock_ok = true;
            }
            close(ls);
        }
    }

    return (fp_ok && mem_ok && rng_ok && fs_ok && sock_ok && stdio_ok && env_ok && srv_sock_ok) ? 0 : 1;
}
