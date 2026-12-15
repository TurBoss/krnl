// Standard <inttypes.h> format macros and integer conversion functions
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if __SIZEOF_LONG__ == 8
#define __KRNL_PRI64 "l"
#else
#define __KRNL_PRI64 "ll"
#endif
#if __SIZEOF_POINTER__ == 8
#define __KRNL_PRIPTR "l"
#else
#define __KRNL_PRIPTR ""
#endif

#define PRId8  "d"
#define PRIi8  "i"
#define PRIo8  "o"
#define PRIu8  "u"
#define PRIx8  "x"
#define PRIX8  "X"
#define PRId16 "d"
#define PRIi16 "i"
#define PRIo16 "o"
#define PRIu16 "u"
#define PRIx16 "x"
#define PRIX16 "X"
#define PRId32 "d"
#define PRIi32 "i"
#define PRIo32 "o"
#define PRIu32 "u"
#define PRIx32 "x"
#define PRIX32 "X"
#define PRId64 __KRNL_PRI64 "d"
#define PRIi64 __KRNL_PRI64 "i"
#define PRIo64 __KRNL_PRI64 "o"
#define PRIu64 __KRNL_PRI64 "u"
#define PRIx64 __KRNL_PRI64 "x"
#define PRIX64 __KRNL_PRI64 "X"
#define PRIdMAX "jd"
#define PRIiMAX "ji"
#define PRIoMAX "jo"
#define PRIuMAX "ju"
#define PRIxMAX "jx"
#define PRIXMAX "jX"
#define PRIdPTR __KRNL_PRIPTR "d"
#define PRIiPTR __KRNL_PRIPTR "i"
#define PRIoPTR __KRNL_PRIPTR "o"
#define PRIuPTR __KRNL_PRIPTR "u"
#define PRIxPTR __KRNL_PRIPTR "x"
#define PRIXPTR __KRNL_PRIPTR "X"

#define SCNd8  "hhd"
#define SCNi8  "hhi"
#define SCNu8  "hhu"
#define SCNx8  "hhx"
#define SCNd16 "hd"
#define SCNi16 "hi"
#define SCNu16 "hu"
#define SCNx16 "hx"
#define SCNd32 "d"
#define SCNi32 "i"
#define SCNu32 "u"
#define SCNx32 "x"
#define SCNd64 __KRNL_PRI64 "d"
#define SCNi64 __KRNL_PRI64 "i"
#define SCNu64 __KRNL_PRI64 "u"
#define SCNx64 __KRNL_PRI64 "x"
#define SCNdMAX "jd"
#define SCNuMAX "ju"
#define SCNxMAX "jx"
#define SCNdPTR __KRNL_PRIPTR "d"
#define SCNuPTR __KRNL_PRIPTR "u"
#define SCNxPTR __KRNL_PRIPTR "x"

typedef struct { intmax_t quot; intmax_t rem; } imaxdiv_t;

intmax_t  imaxabs(intmax_t j);
imaxdiv_t imaxdiv(intmax_t num, intmax_t den);
intmax_t  strtoimax(const char* nptr, char** endptr, int base);
uintmax_t strtoumax(const char* nptr, char** endptr, int base);

#ifdef __cplusplus
}
#endif
