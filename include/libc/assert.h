// Standard C assertion macro
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

void __krnl_assert_fail(const char* expr, const char* file, int line) __attribute__((noreturn));

#ifdef NDEBUG
#define assert(expr) ((void)0)
#else
#define assert(expr) ((expr) ? (void)0 : __krnl_assert_fail(#expr, __FILE__, __LINE__))
#endif

#ifdef __cplusplus
}
#endif
