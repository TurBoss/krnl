// Minimal POSIX memory allocation, conversion, and exit declarations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void* malloc(size_t size);
void* calloc(size_t nmemb, size_t size);
void* realloc(void* ptr, size_t size);
void free(void* ptr);
int atoi(const char* s);
char* getenv(const char* name);
int setenv(const char* name, const char* value, int overwrite);
void qsort(void* base, size_t nmemb, size_t size, int (*compar)(const void*, const void*));
int system(const char* command);
void exit(int status) __attribute__((noreturn));

#ifdef __cplusplus
}
#endif
