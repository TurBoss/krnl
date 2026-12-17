// Minimal POSIX terminal I/O attribute declarations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t tcflag_t;
typedef uint8_t  cc_t;

#define NCCS 32
#define TCSANOW   0
#define TCSADRAIN 1
#define TCSAFLUSH 2
#define ISIG    0000001
#define ECHO    0000010
#define ICANON  0000002
#define VTIME   5
#define VMIN    6

struct termios {
    tcflag_t c_iflag;
    tcflag_t c_oflag;
    tcflag_t c_cflag;
    tcflag_t c_lflag;
    cc_t     c_cc[NCCS];
};

void cfmakeraw(struct termios* termios_p);
int tcgetattr(int fd, struct termios* termios_p);
int tcsetattr(int fd, int optional_actions, const struct termios* termios_p);

#ifdef __cplusplus
}
#endif
