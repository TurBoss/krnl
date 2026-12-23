// Plain C interface between the krnl Gen12 encoder test and Mesa 21.3.9's brw_eu_emit reference encoder
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <stddef.h>
#include <stdint.h>

extern "C" {

// Operand with region element counts; type uses the krnl eu::Type order (UB B UW W UD D HF F UV V VF).
struct RefReg {
    uint8_t file, type, nr, subnr, vstride, width, hstride, neg, abs, indirect, addr_subnr;
    int16_t addr_imm;
    uint32_t imm;
};

struct RefInst {
    uint8_t op, exec, group, cmod, pred, pred_inv, flag, sat, nomask, acc_wr;
    uint8_t swsb_regdist, swsb_sbid, swsb_mode;
    uint8_t sfid, eot;
    uint32_t desc, ex_desc;
    RefReg dst, src[3];
};

void ref_begin(void);
// Emits one instruction through the matching Mesa emitter (flow ops: brw_IF/ELSE/ENDIF/DO/WHILE/BREAK/CONT);
// returns 0 when the operation has no Mesa emitter.
int ref_emit(const RefInst* i);
// brw_set_uip_jip() and copy of the program; returns its size in bytes.
size_t ref_end(void* out, size_t cap);
}
