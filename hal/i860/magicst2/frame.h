// i860 trap frame and the FP trap handlers working on it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "hal/hal.h"
#include "i860.h"

// The FP pipelines of the interrupted code; 8-byte values aligned to 8.
struct FpPipe {
    uint32_t m[3][2], a[3][2], l[3][2]; // last stage first
    uint32_t g[2], kr[2], ki[2], t[2], merge[2];
    uint32_t fsr[3];                    // the status of each round
    uint32_t used;
};

// Register state as saved on a trap: the head of hal::TaskContext for a user task, on the stack for the kernel.
struct I860Frame {
    uint32_t gpr[32]; // r0 slot is unused
    uint32_t psr, epsr;
    uint32_t fir;     // resume address
    uint32_t fsr;
    uint32_t orig_fir, orig_psr; // the trap instruction and mode of a system call
    uint8_t pad[FR_FPR - 152];
    uint32_t fpr[32]; // f0/f1 read as zero
    FpPipe pipe;
};
static_assert(sizeof(I860Frame) == FR_SIZE && sizeof(FpPipe) == 128);
static_assert(offsetof(I860Frame, psr) == FR_PSR && offsetof(I860Frame, fir) == FR_FIR);
static_assert(offsetof(I860Frame, fpr) == FR_FPR && offsetof(I860Frame, pipe) == FR_PIPE);
static_assert(offsetof(FpPipe, g) == PIPE_G && offsetof(FpPipe, merge) == PIPE_MERGE);
static_assert(offsetof(FpPipe, fsr) == PIPE_FSR && offsetof(FpPipe, used) == PIPE_USED);
static_assert(offsetof(hal::TaskContext, fpu) == FR_FPR);
static_assert(sizeof(hal::TaskContext::fpu) >= FR_SIZE - FR_FPR);

// fpemu.cc: a pending result exception of the task, and the instruction at fir that took a source exception
bool i860_fp_result_pending(uint32_t fsr);
void i860_fp_result(I860Frame* f);
int i860_fp_source(I860Frame* f, uint32_t insn);
