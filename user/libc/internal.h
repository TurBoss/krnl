// Shared internals of the libc modules
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/ring.h"

namespace krnl_libc {

abi::IoRing& ring();

// Sockets have descriptors above those of the kernel.
constexpr int kSockFdBase = 100;
inline bool is_sock(int fd) { return fd >= kSockFdBase; }
int sock_close(int fd);
int sock_poll(int fd, int events); // the events that are true now
int sock_fcntl(int fd, int cmd, long arg);
void sock_forked();

} // namespace krnl_libc
