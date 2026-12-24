// Disk-resident minimal static HTTP server
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"
#include "libc/fcntl.h"
#include "libc/sys/stat.h"
#include "libc/sys/socket.h"
#include "abi/endian.h"

namespace {
bool has_dotdot(const char* s) {
    for (size_t i = 0; s[i] != '\0'; ++i) {
        if (s[i] == '.' && s[i + 1] == '.') return true;
    }
    return false;
}

void send_all(int s, const char* p, size_t n) {
    while (n > 0) {
        const ssize_t sent = send(s, p, n, 0);
        if (sent <= 0) return;
        p += sent;
        n -= static_cast<size_t>(sent);
    }
}

// "GET <path> ...", the path below root; "/" names the machine.
void answer(int s, const char* root) {
    constexpr size_t kPiece = 4096;
    char* piece = static_cast<char*>(malloc(kPiece));
    if (!piece) return;
    size_t have = 0;
    for (ssize_t n; have + 1 < kPiece && !memchr(piece, '\n', have) && (n = recv(s, piece + have, kPiece - 1 - have, 0)) > 0;) have += static_cast<size_t>(n);
    piece[have] = '\0';
    const char* uri = strncmp(piece, "GET ", 4) == 0 ? piece + 4 : "";
    const size_t len = strcspn(uri, " \r\n");
    const bool host = len == 0 || (len == 1 && uri[0] == '/');
    const size_t cap = strlen(root) + len + sizeof("/etc/hostname");
    char* path = static_cast<char*>(malloc(cap));
    int fd = -1;
    struct stat st{};
    if (path) {
        if (host) strcpy(path, "/etc/hostname");
        else snprintf(path, cap, "%s%s%.*s", root, uri[0] == '/' ? "" : "/", static_cast<int>(len), uri);
        if (!has_dotdot(path)) fd = open(path, O_RDONLY);
    }
    if (fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
        const int n = snprintf(piece, kPiece, "HTTP/1.0 200 OK\r\nContent-Length: %llu\r\n\r\n", static_cast<unsigned long long>(st.st_size));
        send_all(s, piece, static_cast<size_t>(n));
        for (ssize_t r; (r = read(fd, piece, kPiece)) > 0;) send_all(s, piece, static_cast<size_t>(r));
    } else {
        static constexpr char k404[] = "HTTP/1.0 404 Not Found\r\n\r\nnot found\n";
        send_all(s, k404, sizeof(k404) - 1);
    }
    if (fd >= 0) close(fd);
    free(path);
    free(piece);
}
} // namespace

// httpd [port] [directory] [--once]: the files below the directory, / by default
extern "C" int main(int argc, char** argv) {
    uint16_t port = 8082;
    bool once = false;
    const char* root = "";
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--once") == 0) {
            once = true;
        } else if (argv[i][0] == '/') {
            root = argv[i];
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
        answer(cs, root);
        close(cs);
        if (once) break;
    }

    close(ls);
    return 0;
}
