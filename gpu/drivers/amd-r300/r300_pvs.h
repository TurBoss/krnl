// R300 to R500 programmable vertex shader (PVS) compiler: shader IR vertex modules to PVS code
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

#include "core/shader/ir.h"
#include "core/vec.h"

// The PVS (R5xx_Acceleration_v1.5 chapter 7.5) runs 128-bit instructions of a vector and a math engine on floats
// only: integer IR values are kept as floats, exact within +-2^24, booleans are 1.0 / 0.0. R300 has static loops
// only, so branches become masks of 1.0 / 0.0 that select the results; R500 writes under its predicate bit
// set from the same masks. Loops whose end is decided at run time run kLoopCount times with the finished
// vertices masked off.
namespace fb::r300::pvs {

struct Limits {
    uint32_t insts, temps, consts, inputs, mem, loops; // mem: IVM / OVM / TRM vectors of all slots (7.5.2)
};
constexpr Limits kR300{256, 32, 256, 16, 72, 1}, kR500{1024, 32, 256, 16, 128, 4};
constexpr uint32_t kFcOps = 16, kLoopCount = 255, kNoSlot = 0xff;

// IR output that feeds a VAP output slot, mask 0 = unused
struct Slot {
    gpu::shader::Sem sem = gpu::shader::Sem::kGeneric;
    uint8_t index = 0, mask = 0;
};

// PVS constant k: vec4 `vec4` of constant buffer `buf`, its components in to_float converted from i32 at upload,
// or, imm, the float bits in value (the compiler converts and packs the immediates it uses)
struct Const {
    bool imm = false;
    uint16_t buf = 0;
    uint32_t vec4 = 0;
    uint8_t to_float = 0;
    uint32_t value[4] = {};
};

struct Program {
    gpu::Vec<uint32_t> code;                   // VAP_PVS_CODE words from PVS_CODE_START, 4 per instruction
    uint32_t code_cntl0 = 0, code_cntl1 = 0;   // VAP_PVS_CODE_CNTL_0/1
    uint32_t vap_cntl_slots = 0, vap_cntl_cntlrs = 0, temps = 0; // VAP_CNTL.PVS_NUM_SLOTS / PVS_NUM_CNTLRS (7.5.2)
    gpu::Vec<uint8_t> inputs;                  // PVS input register i reads IR input inputs[i] (Module::inputs index)
    uint32_t int_inputs = 0;                   // bit i: input register i read as integer, fetched unnormalized
    uint32_t out_fmt0 = 0, out_fmt1 = 0;       // VAP_OUT_VTX_FMT_0/1
    Slot color[4], tex[8];                     // what feeds each colour / texcoord slot
    // colours run from 0 without gaps, a back colour brings all four; mask 0 marks a filler: a front colour
    // is (0, 0, 0, 1), a back colour copies its front colour
    bool psize = false;
    uint8_t clip_tex = kNoSlot;                // first texcoord slot holding clip distances, consecutive ones follow
    uint8_t wpos_tex = kNoSlot;                // texcoord slot holding a copy of the clip-space position (Options::want_wpos)
    gpu::Vec<Const> consts;                    // in PVS constant order; PVS_MAX_CONST_ADDR is consts.size() - 1
    // Flow control: VAP_PVS_FLOW_CNTL_OPC, ADDRS_n (R300) or ADDRS_LW_n / ADDRS_UW_n (R500), LOOP_INDEX_n
    uint32_t fc_opc = 0, fc_addr[kFcOps] = {}, fc_uw[kFcOps] = {}, fc_loop_index[kFcOps] = {};
    uint32_t insts() const { return static_cast<uint32_t>(code.size() / 4); }
};

struct Options {
    bool want_wpos = false; // copy the position to a texcoord slot after all others, for gl_FragCoord
};

// false: declined, with the reason in why
bool compile(const gpu::shader::Module& vs, bool r500, Program& p, const char*& why, const Options& opt = {});

} // namespace fb::r300::pvs
