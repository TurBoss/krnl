// POSIX and C standard numeric and path limits
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include_next <limits.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#ifndef PIPE_BUF
#define PIPE_BUF 4096
#endif

#ifndef NAME_MAX
#define NAME_MAX 255
#endif
