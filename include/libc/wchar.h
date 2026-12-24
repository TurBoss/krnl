// <wchar.h>: wide characters are Unicode's, multibyte text is UTF-8
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef WEOF
typedef unsigned int wint_t;
#define WEOF 0xffffffffu
#endif

// The first bytes of a character that is not complete
typedef struct { unsigned char bytes[4]; unsigned char count; } mbstate_t;

int     mbsinit(const mbstate_t* state);
size_t  mbrtowc(wchar_t* wc, const char* s, size_t n, mbstate_t* state);
size_t  mbrlen(const char* s, size_t n, mbstate_t* state);
size_t  wcrtomb(char* s, wchar_t wc, mbstate_t* state);
size_t  mbsrtowcs(wchar_t* dst, const char** src, size_t len, mbstate_t* state);
size_t  wcsrtombs(char* dst, const wchar_t** src, size_t len, mbstate_t* state);
wint_t  btowc(int c);
int     wctob(wint_t c);
size_t  wcslen(const wchar_t* s);
int     wcwidth(wchar_t wc);
int     wcswidth(const wchar_t* s, size_t n);

#ifdef __cplusplus
}
#endif
