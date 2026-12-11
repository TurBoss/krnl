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
        }
    }
    return ((parts[0] & 0xFFu) << 24) | ((parts[1] & 0xFFu) << 16) |
           ((parts[2] & 0xFFu) << 8) | (parts[3] & 0xFFu);
}

} // namespace

extern "C" int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: nc <ip> <port> [http-path]\n");
        return 1;
    }
    const uint32_t ip = parse_ipv4(argv[1]);
    const int port = atoi(argv[2]);
    if (port <= 0 || port > 65535) return 1;

    const int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return 1;

    struct sockaddr_in sin{};
    sin.sin_family = AF_INET;
    sin.sin_port = abi::cpu_to_be16(static_cast<uint16_t>(port));
    if (dns_resolve(argv[1], &sin.sin_addr.s_addr) != 0) {
        sin.sin_addr.s_addr = abi::cpu_to_be32(ip);
    }
    if (connect(s, reinterpret_cast<const struct sockaddr*>(&sin), sizeof(sin)) != 0) {
        close(s);
        return 1;
    }

    if (argc >= 4) {
        char req[160]{};
        const int rn = snprintf(req, sizeof(req), "GET %s HTTP/1.0\r\n\r\n", argv[3]);
        if (rn > 0) send(s, req, static_cast<size_t>(rn), 0);
    }

    char rx[384]{};
    const ssize_t n = recv(s, rx, sizeof(rx) - 1, 0);
    if (n > 0) {
        rx[n] = '\0';
        fwrite(rx, 1, strlen(rx), stdout);
    }
    close(s);
    return (n > 0) ? 0 : 1;
}
