// Minimal POSIX network interface ioctl structures
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <sys/socket.h>

#define IFNAMSIZ     16
#define IFF_UP       0x1
#define IFF_BROADCAST 0x2
#define IFF_LOOPBACK 0x8
#define IFF_RUNNING  0x40

struct ifreq {
    char ifr_name[IFNAMSIZ];
    union {
        struct sockaddr ifr_addr;
        struct sockaddr ifr_netmask;
        short           ifr_flags;
    };
};

struct ifconf {
    int ifc_len;
    union {
        char*         ifc_buf;
        struct ifreq* ifc_req;
    };
};
