// Minimal POSIX file status structure and stat() declarations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define S_IFMT  0xF000u
#define S_IFREG 0x8000u
#define S_IFDIR 0x4000u
#define S_ISREG(m) (((m) & S_IFMT) == S_IFREG)
#define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)

struct stat {
    uint32_t st_ino;
    uint32_t st_mode;
    uint32_t st_size;
    uint32_t st_blocks;
};

int stat(const char* path, struct stat* st);
int mkdir(const char* path, uint32_t mode);
int chmod(const char* path, uint32_t mode);

#ifdef __cplusplus
}
#endif
