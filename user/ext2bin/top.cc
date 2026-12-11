#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/unistd.h"

extern "C" int main(int /*argc*/, char** /*argv*/) {
    int fd = open("/proc/top", O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "top: cannot open /proc/top\n");
        return 1;
    }
    static char buf[1024];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return 1;
    buf[n] = '\0';
    printf("%s", buf);
    if (buf[n - 1] != '\n') printf("\n");
    return 0;
}
