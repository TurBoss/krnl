// Remote shell daemon serving interactive sessions over /net/tcp
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/fcntl.h"
#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"

namespace {

int parse_id(const char* s) {
    if (s[0] < '0' || s[0] > '9') return -1;
    return atoi(s);
}

} // namespace

extern "C" int main(void) {
    // Open & reset PTY pair 0 (/dev/pts/0/{ctl,master,slave}).
    const int pty_ctl = open("/dev/pts/0/ctl", O_RDWR),
              pty_m   = open("/dev/pts/0/master", O_RDWR),
              pty_s   = open("/dev/pts/0/slave", O_RDWR);
    if (pty_ctl < 0 || pty_m < 0 || pty_s < 0) return 2;
    write(pty_ctl, "reset", 5);

    // Announce Plan 9 TCP listener on port 2323.
    const int l_clone = open("/net/tcp/clone", O_RDONLY);
    if (l_clone < 0) return 3;

    char idbuf[16]{};
    read(l_clone, idbuf, sizeof(idbuf) - 1);
    const int listen_cid = parse_id(idbuf);
    if (listen_cid < 0) return 4;

    char ctl_path[32], listen_path[32];
    snprintf(ctl_path, sizeof(ctl_path), "/net/tcp/%d/ctl", listen_cid);
    snprintf(listen_path, sizeof(listen_path), "/net/tcp/%d/listen", listen_cid);
    writefile(AT_FDCWD, ctl_path, "announce 2323", 13, O_WRONLY);

    const int l_fd = open(listen_path, O_RDONLY);
    if (l_fd < 0) return 5;

    // Wait for 1 remote shell TCP client session.
    int client_cid = -1;
    for (uint32_t tries = 0; tries < 200; ++tries) {
        memset(idbuf, 0, sizeof(idbuf));
        read(l_fd, idbuf, sizeof(idbuf) - 1);
        client_cid = parse_id(idbuf);
        if (client_cid >= 0) break;
        usleep(10000);
    }

    if (client_cid >= 0) {
        char data_path[32];
        snprintf(data_path, sizeof(data_path), "/net/tcp/%d/data", client_cid);
        const int c_fd = open(data_path, O_RDWR);
        if (c_fd >= 0) {
            bool running = true;
            for (uint32_t iter = 0; running && iter < 150; ++iter) {
                char rx[201]{};
                read(c_fd, rx, 200);
                if (rx[0] == '\0') {
                    usleep(10000);
                    continue;
                }
                const size_t rx_len = strlen(rx);

                // Feed TCP input through PTY master -> line discipline -> PTY slave!
                write(pty_m, rx, rx_len);

                // Read edited line(s) from PTY slave.
                char sbuf[201]{};
                read(pty_s, sbuf, 200);
                if (sbuf[0] == '\0') continue;

                char cmd[128]{};
                size_t clen = 0;
                while (clen + 1 < sizeof(cmd) && sbuf[clen] != '\0' &&
                       sbuf[clen] != '\n' && sbuf[clen] != '\r') {
                    cmd[clen] = sbuf[clen];
                    ++clen;
                }
                cmd[clen] = '\0';

                char reply[128]{};
                int rlen = 0;
                if (strcmp(cmd, "quit") == 0 || strcmp(cmd, "exit") == 0) {
                    rlen = snprintf(reply, sizeof(reply), "bye\n");
                    running = false;
                } else if (strcmp(cmd, "uname") == 0) {
                    rlen = snprintf(reply, sizeof(reply), "krnl\n");
                } else if (strncmp(cmd, "echo ", 5) == 0) {
                    rlen = snprintf(reply, sizeof(reply), "%s\n", cmd + 5);
                } else {
                    rlen = snprintf(reply, sizeof(reply), "ok\n");
                }

                // Slave writes output -> PTY master reads it -> send over TCP!
                if (rlen > 0) write(pty_s, reply, static_cast<size_t>(rlen));
                char tx[201]{};
                read(pty_m, tx, 200);
                const size_t tx_len = strlen(tx);
                if (tx_len > 0) write(c_fd, tx, tx_len);
            }
            close(c_fd);
        }
    }

    close(l_fd);
    close(l_clone);
    close(pty_s);
    close(pty_m);
    close(pty_ctl);
    return 0;
}
