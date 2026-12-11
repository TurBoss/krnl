#include "abi/endian.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/sys/socket.h"

extern "C" int main(int argc, char** argv) {
    const char* host = (argc >= 2) ? argv[1] : "10.0.2.2";
    uint32_t ip_be = 0;
    if (dns_resolve(host, &ip_be) != 0) {
        fprintf(stderr, "ping: cannot resolve %s\n", host);
        return 1;
    }
    const uint32_t ip = abi::be32_to_cpu(ip_be);
    FILE* f = fopen("/net/ping", "r");
    if (!f) {
        fprintf(stderr, "ping: /net/ping unavailable\n");
        return 1;
    }
    char buf[128]{};
    const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    printf("PING %s (%u.%u.%u.%u): %s\n",
           host,
           static_cast<unsigned>((ip >> 24) & 0xFFu),
           static_cast<unsigned>((ip >> 16) & 0xFFu),
           static_cast<unsigned>((ip >> 8) & 0xFFu),
           static_cast<unsigned>(ip & 0xFFu),
           buf);
    return 0;
}
