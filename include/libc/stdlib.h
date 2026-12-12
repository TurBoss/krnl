// Minimal POSIX memory allocation, conversion, and exit declarations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
#define RAND_MAX     0x7fffffff
#ifndef alloca
#define alloca(size) __builtin_alloca(size)
#endif

void*  malloc(size_t size);
void*  calloc(size_t nmemb, size_t size);
void*  realloc(void* ptr, size_t size);
void   free(void* ptr);
int    abs(int j);
long   labs(long j);
int    atoi(const char* s);
long   atol(const char* s);
double atof(const char* s);
long   strtol(const char* nptr, char** endptr, int base);
unsigned long strtoul(const char* nptr, char** endptr, int base);
double strtod(const char* nptr, char** endptr);
float  strtof(const char* nptr, char** endptr);
int    rand(void);
void   srand(unsigned int seed);
char*  getenv(const char* name);
int    setenv(const char* name, const char* value, int overwrite);
void   qsort(void* base, size_t nmemb, size_t size, int (*compar)(const void*, const void*));
void*  bsearch(const void* key, const void* base, size_t nmemb, size_t size,
               int (*compar)(const void*, const void*));
int    atexit(void (*func)(void));
int    system(const char* command);
void   abort(void) __attribute__((noreturn));
void   exit(int status) __attribute__((noreturn));

#ifdef __cplusplus
}
#endif
