// Minimal POSIX BSD socket types and function declarations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once
#include <stddef.h>
#include <stdint.h>
#include "libc/unistd.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AF_INET     2
#define SOCK_STREAM 1
#define SOCK_DGRAM  2

struct sockaddr {
    uint16_t sa_family;
    char     sa_data[14];
};

struct in_addr {
    uint32_t s_addr; // network byte order (big-endian IPv4)
};

struct sockaddr_in {
    uint16_t       sin_family;
    uint16_t       sin_port; // network byte order
    struct in_addr sin_addr;
    uint8_t        sin_zero[8];
};

int socket(int domain, int type, int protocol);
int bind(int sockfd, const struct sockaddr* addr, uint32_t addrlen);
int listen(int sockfd, int backlog);
int accept(int sockfd, struct sockaddr* addr, uint32_t* addrlen);
int connect(int sockfd, const struct sockaddr* addr, uint32_t addrlen);
ssize_t send(int sockfd, const void* buf, size_t len, int flags);
ssize_t recv(int sockfd, void* buf, size_t len, int flags);
int dns_resolve(const char* host, uint32_t* ipv4_be_out);

#ifdef __cplusplus
}
#endif
