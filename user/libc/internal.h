// Shared internals of the libc modules
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/ring.h"

namespace krnl_libc {

abi::IoRing& ring();

// A socket's descriptor is the one of its current file below /net.
int sock_index(int fd); // -1 for other files
inline bool is_sock(int fd) { return sock_index(fd) >= 0; }
bool set_sock(int fd, int index);
bool last_ref(int fd);               // no other descriptor shares the open file
bool replace_fd(int fd, int by);     // fd stays with what `by` refers to, `by` is closed
void sock_closed(int fd);            // forgets the socket; the descriptor is closed by the caller
int sock_poll(int fd, int events); // the events that are true now
int sock_fcntl(int fd, int cmd, long arg);
void sock_forked();

} // namespace krnl_libc
