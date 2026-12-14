// Minimal POSIX process waitpid() declarations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once
#include "libc/unistd.h"

#define WNOHANG 1

#ifdef __cplusplus
extern "C" {
#endif

pid_t waitpid(pid_t pid, int* status, int options);

#ifdef __cplusplus
}
#endif
