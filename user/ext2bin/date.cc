#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/unistd.h"

extern "C" int main(int /*argc*/, char** /*argv*/) {
    int fd = open("/dev/rtc", O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "date: cannot open /dev/rtc\n");
        return 1;
    }
    char buf[96]{};
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) {
        fprintf(stderr, "date: read error\n");
        return 1;
    }
    buf[n] = '\0';
    printf("%s\n", buf);
    return 0;
}
