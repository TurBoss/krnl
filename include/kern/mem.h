// Freestanding kernel memory routines (implemented in kern/mem.cc)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>

extern "C" {

void* memset(void* dst, int c, size_t n);
void* memcpy(void* dst, const void* src, size_t n);
void* memmove(void* dst, const void* src, size_t n);
int memcmp(const void* a, const void* b, size_t n);

} // extern "C"

// Under -ffreestanding, compilers disable implicit builtin recognition for
// standard C library names; map them to __builtin_* so small fixed-size ops
// still inline to direct loads/stores while large ops call kern/mem.cc.
#if !defined(KRNL_MEM_IMPL) && !__STDC_HOSTED__
#define memset  __builtin_memset
#define memcpy  __builtin_memcpy
#define memmove __builtin_memmove
#define memcmp  __builtin_memcmp
#endif
