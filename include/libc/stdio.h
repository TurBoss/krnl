// Minimal POSIX buffered I/O and formatted printing declarations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdarg.h>
#include <stddef.h>
#include "sys/types.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef EOF
#define EOF (-1)
#endif
#ifndef SEEK_SET
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#endif
#ifndef BUFSIZ
#define BUFSIZ 4096
#endif
#ifndef FILENAME_MAX
#define FILENAME_MAX 4096
#endif
#define _IOFBF 0
#define _IOLBF 1
#define _IONBF 2

typedef struct krnl_file FILE;

extern FILE* stdin;
extern FILE* stdout;
extern FILE* stderr;

FILE*  fopen(const char* path, const char* mode);
FILE*  fopen64(const char* path, const char* mode);
FILE*  fdopen(int fd, const char* mode);
int    fclose(FILE* stream);
int    fflush(FILE* stream);
int    fileno(FILE* stream);
int    setvbuf(FILE* stream, char* buf, int mode, size_t size);
size_t fread(void* ptr, size_t size, size_t nmemb, FILE* stream);
size_t fwrite(const void* ptr, size_t size, size_t nmemb, FILE* stream);
int    fseek(FILE* stream, long offset, int whence);
long   ftell(FILE* stream);
int     fseeko(FILE* stream, off_t offset, int whence);
off_t   ftello(FILE* stream);
int     fseeko64(FILE* stream, off64_t offset, int whence);
off64_t ftello64(FILE* stream);
void   rewind(FILE* stream);
int    feof(FILE* stream);
int    ferror(FILE* stream);
void   clearerr(FILE* stream);
int    fgetc(FILE* stream);
int    getc(FILE* stream);
int    getchar(void);
int    ungetc(int c, FILE* stream);
int    fputc(int c, FILE* stream);
int    putc(int c, FILE* stream);
void   flockfile(FILE* stream);
int    ftrylockfile(FILE* stream);
void   funlockfile(FILE* stream);
int    putchar(int c);
char*  fgets(char* s, int size, FILE* stream);
int    fputs(const char* s, FILE* stream);
int    puts(const char* s);
int    vfprintf(FILE* stream, const char* fmt, va_list ap);
int    fprintf(FILE* stream, const char* fmt, ...);
int    vprintf(const char* fmt, va_list ap);
int    printf(const char* fmt, ...);
int    vsnprintf(char* buf, size_t cap, const char* fmt, va_list ap);
int    snprintf(char* buf, size_t cap, const char* fmt, ...);
int    vsprintf(char* buf, const char* fmt, va_list ap);
int    sprintf(char* buf, const char* fmt, ...);
#ifndef _KRNL_SSIZE_T_DEFINED
#define _KRNL_SSIZE_T_DEFINED
typedef __PTRDIFF_TYPE__ ssize_t;
#endif

int    vasprintf(char** strp, const char* fmt, va_list ap);
int    asprintf(char** strp, const char* fmt, ...);
ssize_t getdelim(char** lineptr, size_t* n, int delim, FILE* stream);
ssize_t getline(char** lineptr, size_t* n, FILE* stream);
int    vsscanf(const char* str, const char* fmt, va_list ap);
int    sscanf(const char* str, const char* fmt, ...);
int    vfscanf(FILE* stream, const char* fmt, va_list ap);
int    fscanf(FILE* stream, const char* fmt, ...);
int    vscanf(const char* fmt, va_list ap);
int    scanf(const char* fmt, ...);
int    remove(const char* path);
int    rename(const char* oldpath, const char* newpath);
void   perror(const char* s);

#ifdef __cplusplus
}
#endif
