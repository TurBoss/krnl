// Minimal POSIX dynamic linker interface declarations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define RTLD_LAZY   0x0001
#define RTLD_NOW    0x0002
#define RTLD_LOCAL  0x0000
#define RTLD_GLOBAL 0x0100

#define RTLD_DEFAULT ((void*)0)
#define RTLD_NEXT    ((void*)-1)

void* dlopen(const char* filename, int flags);
void* dlsym(void* handle, const char* symbol);
int   dlclose(void* handle);
char* dlerror(void);

#ifdef __cplusplus
}
#endif
