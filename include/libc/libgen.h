// Standard POSIX pathname manipulation declarations (basename, dirname)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

char* basename(char* path);
char* dirname(char* path);

#ifdef __cplusplus
}
#endif
