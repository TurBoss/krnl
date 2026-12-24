// Standard <stdlib.h> general utilities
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
#define MB_CUR_MAX   4 // UTF-8
#ifndef alloca
#define alloca(size) __builtin_alloca(size)
#endif

typedef struct { int quot; int rem; } div_t;
typedef struct { long quot; long rem; } ldiv_t;
typedef struct { long long quot; long long rem; } lldiv_t;

void*  malloc(size_t size);
void*  calloc(size_t nmemb, size_t size);
void*  realloc(void* ptr, size_t size);
void   free(void* ptr);
void*  aligned_alloc(size_t alignment, size_t size);
int    posix_memalign(void** memptr, size_t alignment, size_t size);
int    abs(int j);
long   labs(long j);
long long llabs(long long j);
div_t   div(int num, int den);
ldiv_t  ldiv(long num, long den);
lldiv_t lldiv(long long num, long long den);
int    atoi(const char* s);
long   atol(const char* s);
long long atoll(const char* s);
double atof(const char* s);
long   strtol(const char* nptr, char** endptr, int base);
unsigned long strtoul(const char* nptr, char** endptr, int base);
long long strtoll(const char* nptr, char** endptr, int base);
unsigned long long strtoull(const char* nptr, char** endptr, int base);
double strtod(const char* nptr, char** endptr);
float  strtof(const char* nptr, char** endptr);
long double strtold(const char* nptr, char** endptr);
int    rand(void);
void   srand(unsigned int seed);
long   random(void);
void   srandom(unsigned int seed);
double drand48(void);
long   lrand48(void);
long   mrand48(void);
void   srand48(long seed);
char*  getenv(const char* name);
int    setenv(const char* name, const char* value, int overwrite);
int    unsetenv(const char* name);
int    putenv(char* string);
char*  realpath(const char* path, char* resolved);
int    mkstemp(char* tmpl);
char*  mkdtemp(char* tmpl);
void   qsort(void* base, size_t nmemb, size_t size, int (*compar)(const void*, const void*));
void*  bsearch(const void* key, const void* base, size_t nmemb, size_t size,
               int (*compar)(const void*, const void*));
int    atexit(void (*func)(void));
int    system(const char* command);
int    mblen(const char* s, size_t n);
int    mbtowc(wchar_t* wc, const char* s, size_t n);
int    wctomb(char* s, wchar_t wc);
size_t mbstowcs(wchar_t* dst, const char* src, size_t len);
size_t wcstombs(char* dst, const wchar_t* src, size_t len);
void   abort(void) __attribute__((noreturn));
void   exit(int status) __attribute__((noreturn));
void   _Exit(int status) __attribute__((noreturn));

#ifdef __cplusplus
}
#endif
