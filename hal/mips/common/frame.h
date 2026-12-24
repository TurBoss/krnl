/* MIPS32 trap frame layout, shared by trap.S and the HAL */
/* Copyright (C) 2026 René Rebe <rene@exactco.de> */
/* SPDX-License-Identifier: GPL-2.0-only */

#pragma once

#define FR_GPR      0
#define FR_LO       128
#define FR_HI       132
#define FR_EPC      136
#define FR_STATUS   140
#define FR_CAUSE    144
#define FR_BADVADDR 148
#define FR_SIZE     160

#ifndef __ASSEMBLER__
#include <stddef.h>
#include <stdint.h>

struct TrapFrame {
    uint32_t gpr[32];
    uint32_t lo;
    uint32_t hi;
    uint32_t epc;
    uint32_t status;
    uint32_t cause;
    uint32_t badvaddr;
    uint32_t pad[2];
};
static_assert(offsetof(TrapFrame, lo) == FR_LO && offsetof(TrapFrame, hi) == FR_HI);
static_assert(offsetof(TrapFrame, epc) == FR_EPC && offsetof(TrapFrame, status) == FR_STATUS);
static_assert(offsetof(TrapFrame, cause) == FR_CAUSE && offsetof(TrapFrame, badvaddr) == FR_BADVADDR);
static_assert(sizeof(TrapFrame) == FR_SIZE);
#endif
