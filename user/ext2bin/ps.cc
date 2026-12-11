#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/unistd.h"

extern "C" int main(int /*argc*/, char** /*argv*/) {
    const int fd = open("/proc/ps", O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "ps: cannot open /proc/ps\n");
        return 1;
    }
    char buf[512]{};
    const ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n > 0) {
        buf[n] = '\0';
        write(1, buf, static_cast<size_t>(n));
        write(1, "\n", 1);
    }
    return 0;
}
