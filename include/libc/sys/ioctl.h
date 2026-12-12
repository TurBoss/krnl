// Minimal POSIX ioctl constants and declaration
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define FIONBIO       0x5421u
#define FIONREAD      0x541Bu
#define SIOCGIFCONF   0x8912u
#define SIOCGIFFLAGS  0x8913u
#define SIOCGIFADDR   0x8915u
#define SIOCGIFNETMASK 0x891Bu

int ioctl(int fd, unsigned long request, ...);

#ifdef __cplusplus
}
#endif
