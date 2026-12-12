// Minimal HTTP/1.1 fetch utility over /net/tcp
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"
#include "libc/sys/socket.h"
#include "abi/endian.h"

namespace {

uint32_t parse_ipv4(const char* s) {
    uint32_t parts[4] = {0, 0, 0, 0};
    int idx = 0;
    for (const char* p = s; *p != '\0' && idx < 4; ++p) {
        if (*p == '.') {
            ++idx;
        } else if (*p >= '0' && *p <= '9') {
            parts[idx] = parts[idx] * 10u + static_cast<uint32_t>(*p - '0');
        } else {
            break;
        }
    }
    return ((parts[0] & 0xFFu) << 24) | ((parts[1] & 0xFFu) << 16) |
           ((parts[2] & 0xFFu) << 8) | (parts[3] & 0xFFu);
}

bool parse_url(const char* url, char* host_out, size_t host_cap, int& port_out, const char*& path_out) {
    if (strncmp(url, "http://", 7) != 0) return false;
    const char* p = url + 7;
    size_t hlen = 0;
    while (*p != '\0' && *p != ':' && *p != '/') {
        if (hlen + 1 < host_cap) host_out[hlen++] = *p;
        ++p;
    }
    host_out[hlen] = '\0';
    port_out = 80;
    if (*p == ':') {
        ++p;
        int port = 0;
        while (*p >= '0' && *p <= '9') {
            port = port * 10 + (*p - '0');
            ++p;
        }
        if (port > 0 && port <= 65535) port_out = port;
    }
    path_out = (*p == '/') ? p : "/";
    return hlen > 0;
}

} // namespace

extern "C" int main(int argc, char** argv) {
    const char* host = nullptr;
    int port = 0;
    const char* path = nullptr;
    const char* out_path = nullptr;
    char host_buf[64]{};

    int arg_idx = 1;
    if (argc >= 2 && strncmp(argv[1], "http://", 7) == 0) {
        if (!parse_url(argv[1], host_buf, sizeof(host_buf), port, path)) {
            fprintf(stderr, "fetch: invalid url %s\n", argv[1]);
            return 1;
        }
        host = host_buf;
        arg_idx = 2;
    } else if (argc >= 4) {
        host = argv[1];
        port = atoi(argv[2]);
        path = argv[3];
        arg_idx = 4;
    } else {
        fprintf(stderr, "usage: fetch <http://ip[:port]/path | ip port path> [-o file]\n");
        return 1;
    }

    for (int i = arg_idx; i < argc; ++i) {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            out_path = argv[++i];
        }
    }

    if (!host || port <= 0 || port > 65535 || !path) return 1;

    const int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return 1;

    struct sockaddr_in sin{};
    sin.sin_family = AF_INET;
    sin.sin_port = abi::cpu_to_be16(static_cast<uint16_t>(port));
    if (dns_resolve(host, &sin.sin_addr.s_addr) != 0) {
        sin.sin_addr.s_addr = abi::cpu_to_be32(parse_ipv4(host));
    }
    if (connect(s, reinterpret_cast<const struct sockaddr*>(&sin), sizeof(sin)) != 0) {
        close(s);
        fprintf(stderr, "fetch: connect failed\n");
        return 1;
    }

    char req[256]{};
    const int rn = snprintf(req, sizeof(req), "GET %s HTTP/1.0\r\nHost: %s\r\n\r\n", path, host);
    if (rn <= 0 || send(s, req, static_cast<size_t>(rn), 0) <= 0) {
        close(s);
        return 1;
    }

    char rx[1024]{};
    size_t total = 0;
    const char* body = nullptr;
    size_t content_len = 0;
    bool has_clen = false;
    while (total + 1 < sizeof(rx)) {
        const ssize_t n = recv(s, rx + total, sizeof(rx) - 1 - total, 0);
        if (n <= 0) break;
        total += static_cast<size_t>(n);
        rx[total] = '\0';
        if (!body) {
            for (size_t i = 0; i + 3 < total; ++i) {
                if (rx[i] == '\r' && rx[i + 1] == '\n' && rx[i + 2] == '\r' && rx[i + 3] == '\n') {
                    body = rx + i + 4;
                    // Parse optional Content-Length header.
                    for (size_t j = 0; j + 15 < i; ++j) {
                        if (strncmp(rx + j, "Content-Length:", 15) == 0) {
                            const char* cl = rx + j + 15;
                            while (*cl == ' ') ++cl;
                            content_len = static_cast<size_t>(atoi(cl));
                            has_clen = true;
                            break;
                        }
                    }
                    break;
                }
            }
        }
        if (body) {
            const size_t have_body = total - static_cast<size_t>(body - rx);
            if (!has_clen || have_body >= content_len) break;
        }
    }
    close(s);
    if (total == 0) return 1;

    if (!body) body = rx;
    size_t body_len = total - static_cast<size_t>(body - rx);
    if (has_clen && body_len > content_len) body_len = content_len;
    // Check for HTTP 200 status if response starts with HTTP/.
    if (strncmp(rx, "HTTP/", 5) == 0) {
        const char* sp = rx;
        while (*sp != '\0' && *sp != ' ') ++sp;
        while (*sp == ' ') ++sp;
        if (strncmp(sp, "200", 3) != 0) {
            fprintf(stderr, "fetch: non-200 HTTP response\n");
            return 1;
        }
    }

    if (out_path) {
        FILE* f = fopen(out_path, "w");
        if (!f) {
            fprintf(stderr, "fetch: cannot write %s\n", out_path);
            return 1;
        }
        const size_t w = (body_len > 0) ? fwrite(body, 1, body_len, f) : 0;
        fclose(f);
        if (w != body_len) return 1;
        printf("fetch: %d bytes -> %s\n", static_cast<int>(body_len), out_path);
    } else if (body_len > 0) {
        fwrite(body, 1, body_len, stdout);
    }
    return 0;
}
