// Minimal POSIX buffered I/O and formatted printing declarations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once
#include <stddef.h>
#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct krnl_file FILE;

extern FILE* stdin;
extern FILE* stdout;
extern FILE* stderr;

FILE* fopen(const char* path, const char* mode);
int fclose(FILE* stream);
size_t fread(void* ptr, size_t size, size_t nmemb, FILE* stream);
size_t fwrite(const void* ptr, size_t size, size_t nmemb, FILE* stream);
char* fgets(char* s, int size, FILE* stream);
int fprintf(FILE* stream, const char* fmt, ...);
int printf(const char* fmt, ...);
int vsnprintf(char* buf, size_t cap, const char* fmt, va_list ap);
int snprintf(char* buf, size_t cap, const char* fmt, ...);
int puts(const char* s);

#ifdef __cplusplus
}
#endif
