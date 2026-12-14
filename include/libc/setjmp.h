// Standard C non-local jump (setjmp/longjmp) declarations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__aarch64__)
typedef intptr_t jmp_buf[21]; // x19-x30, d8-d15, sp
#elif defined(__riscv) && __riscv_xlen == 64
typedef intptr_t jmp_buf[26]; // ra, sp, s0-s11, fs0-fs11
#else
typedef intptr_t jmp_buf[16];
#endif

int  setjmp(jmp_buf env) __attribute__((returns_twice));
void longjmp(jmp_buf env, int val) __attribute__((noreturn));

#ifdef __cplusplus
}
#endif
