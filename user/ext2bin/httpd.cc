// Disk-resident minimal static HTTP server
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"
#include "libc/sys/socket.h"
#include "abi/endian.h"

namespace {
bool has_dotdot(const char* s) {
    for (size_t i = 0; s[i] != '\0'; ++i) {
        if (s[i] == '.' && s[i + 1] == '.') return true;
    }
    return false;
}
} // namespace

extern "C" int main(int argc, char** argv) {
    uint16_t port = 8082;
    bool once = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--once") == 0) {
            once = true;
        } else {
            const int p = atoi(argv[i]);
            if (p > 0 && p <= 65535) port = static_cast<uint16_t>(p);
        }
    }

    const int ls = socket(AF_INET, SOCK_STREAM, 0);
    if (ls < 0) return 1;

    struct sockaddr_in sin{};
    sin.sin_family = AF_INET;
    sin.sin_port = abi::cpu_to_be16(port);
    sin.sin_addr.s_addr = 0;
    if (bind(ls, reinterpret_cast<const struct sockaddr*>(&sin), sizeof(sin)) != 0) {
        close(ls);
        return 1;
    }
    if (listen(ls, 4) != 0) {
        close(ls);
        return 1;
    }

    for (;;) {
        const int cs = accept(ls, nullptr, nullptr);
        if (cs < 0) {
            if (once) break;
            continue;
        }
        char req[256]{};
        const ssize_t rn = recv(cs, req, sizeof(req) - 1, 0);
        if (rn > 0) {
            req[rn] = '\0';
            // Parse "GET <uri> ..."
            char fpath[128]{};
            if (strncmp(req, "GET ", 4) == 0) {
                const char* u = req + 4;
                size_t ul = 0;
                while (u[ul] != '\0' && u[ul] != ' ' && u[ul] != '\r' && u[ul] != '\n' && ul < 80) ++ul;
                if (ul == 0 || (ul == 1 && u[0] == '/')) {
                    strcpy(fpath, "/ext2/etc/hostname");
                } else {
                    strcpy(fpath, "/ext2");
                    size_t fp = 5;
                    if (u[0] != '/') fpath[fp++] = '/';
                    for (size_t k = 0; k < ul && fp + 1 < sizeof(fpath); ++k) fpath[fp++] = u[k];
                    fpath[fp] = '\0';
                }
            } else {
                strcpy(fpath, "/ext2/etc/hostname");
            }

            char body[256]{};
            size_t blen = 0;
            FILE* f = has_dotdot(fpath) ? nullptr : fopen(fpath, "r");
            if (f) {
                blen = fread(body, 1, sizeof(body) - 1, f);
                body[blen] = '\0';
                fclose(f);
                char resp[384]{};
                const int n = snprintf(resp, sizeof(resp),
                                       "HTTP/1.0 200 OK\r\nContent-Length: %u\r\n\r\n%s",
                                       static_cast<unsigned>(blen), body);
                if (n > 0) {
                    size_t wlen = static_cast<size_t>(n);
                    if (wlen >= sizeof(resp)) wlen = sizeof(resp) - 1;
                    send(cs, resp, wlen, 0);
                }
            } else {
                static constexpr char k404[] = "HTTP/1.0 404 Not Found\r\n\r\nnot found\n";
                send(cs, k404, strlen(k404), 0);
            }
        }
        close(cs);
        if (once) break;
    }

    close(ls);
    return 0;
}
