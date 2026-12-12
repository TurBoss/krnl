// Standard POSIX timeval, gettimeofday, and select declarations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>
#include <sys/types.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

struct timeval {
    time_t      tv_sec;
    suseconds_t tv_usec;
};

struct timezone {
    int tz_minuteswest;
    int tz_dsttime;
};

#define FD_SETSIZE 64
typedef struct {
    uint64_t bits;
} fd_set;

#define FD_ZERO(set)      ((set)->bits = 0ULL)
#define FD_SET(fd, set)   ((set)->bits |= (1ULL << ((fd) & 63)))
#define FD_CLR(fd, set)   ((set)->bits &= ~(1ULL << ((fd) & 63)))
#define FD_ISSET(fd, set) ((((set)->bits >> ((fd) & 63)) & 1ULL) != 0)

int gettimeofday(struct timeval* tv, struct timezone* tz);
int select(int nfds, fd_set* readfds, fd_set* writefds, fd_set* exceptfds, struct timeval* timeout);

#ifdef __cplusplus
}
#endif
