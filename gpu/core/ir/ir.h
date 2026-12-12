// Freestanding GPU shader intermediate representation (GfxIr)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/state.h"
#include <stddef.h>
#include <stdint.h>

namespace gpu::core::ir {

enum class ShaderStage : uint8_t {
    kVertex   = 0,
    kFragment = 1,
};

enum class Semantic : uint8_t {
    kNone     = 0,
    kPosition = 1,
    kColor    = 2,
    kGeneric0 = 3,
    kGeneric1 = 4,
};

enum class InterpMode : uint8_t {
    kNone        = 0,
    kColor       = 1,
    kPerspective = 2,
    kFlat        = 3,
};

enum class IrOp : uint8_t {
    kNop = 0,
    kConst,    // dst = vec4(imm[0..3])
    kLoadIn,   // dst = IN[slot]
    kStoreOut, // OUT[slot] = src[0]
    kMov,      // dst = src[0]
    kAdd,      // dst = src[0] + src[1]
    kSub,      // dst = src[0] - src[1]
    kMul,      // dst = src[0] * src[1]
    kMad,      // dst = src[0] * src[1] + src[2]
    kDp3,      // dst = dot3(src[0], src[1])
    kDp4,      // dst = dot4(src[0], src[1])
    kRcp,      // dst = 1 / src[0].x
    kRsq,      // dst = 1 / sqrt(src[0].x)
    kMin,      // dst = min(src[0], src[1])
    kMax,      // dst = max(src[0], src[1])
    kTex2d,    // dst = tex2D(SAMP[slot], src[0])
    kKill,     // discard fragment if src[0].x < 0
};

constexpr uint16_t kInvalidVal = 0xFFFFu;
constexpr size_t   kMaxIoDecls = 8;
constexpr size_t   kMaxInsts   = 128;

struct IrIoDecl {
    uint8_t    slot   = 0u;
    Semantic   sem    = Semantic::kNone;
    InterpMode interp = InterpMode::kNone;
};

struct IrInst {
    IrOp     op    = IrOp::kNop;
    uint8_t  slot  = 0u; // IO slot or sampler index
    uint8_t  flags = 0u;
    uint8_t  pad   = 0u;
    uint16_t src[3] = {kInvalidVal, kInvalidVal, kInvalidVal};
    float    imm[4] = {0.0f, 0.0f, 0.0f, 0.0f};
};

// Compact, arena-free SSA shader module (fits in ~4 KiB, zero heap allocation).
struct IrModule {
    ShaderStage stage = ShaderStage::kVertex;
    uint8_t     in_count = 0u, out_count = 0u, sampler_mask = 0u;
    uint16_t    inst_count = 0u;
    IrIoDecl    inputs[kMaxIoDecls]{};
    IrIoDecl    outputs[kMaxIoDecls]{};
    IrInst      insts[kMaxInsts]{};

    uint8_t decl_in(Semantic sem = Semantic::kNone, InterpMode interp = InterpMode::kNone) {
        if (in_count >= kMaxIoDecls) return 0u;
        const uint8_t slot = in_count++;
        inputs[slot] = IrIoDecl{slot, sem, interp};
        return slot;
    }

    uint8_t decl_out(Semantic sem) {
        if (out_count >= kMaxIoDecls) return 0u;
        const uint8_t slot = out_count++;
        outputs[slot] = IrIoDecl{slot, sem, InterpMode::kNone};
        return slot;
    }

    void use_sampler(uint8_t samp_idx) {
        if (samp_idx < 8u) sampler_mask |= static_cast<uint8_t>(1u << samp_idx);
    }

    uint16_t emit(const IrInst& inst) {
        if (inst_count >= kMaxInsts) return kInvalidVal;
        const uint16_t id = inst_count++;
        insts[id] = inst;
        return id;
    }

    uint16_t emit_const(float x, float y, float z, float w) {
        IrInst i{};
        i.op = IrOp::kConst;
        i.imm[0] = x; i.imm[1] = y; i.imm[2] = z; i.imm[3] = w;
        return emit(i);
    }

    uint16_t emit_load_in(uint8_t slot) {
        IrInst i{};
        i.op = IrOp::kLoadIn;
        i.slot = slot;
        return emit(i);
    }

    uint16_t emit_store_out(uint8_t slot, uint16_t val) {
        IrInst i{};
        i.op = IrOp::kStoreOut;
        i.slot = slot;
        i.src[0] = val;
        return emit(i);
    }

    uint16_t emit_unop(IrOp op, uint16_t a) {
        IrInst i{};
        i.op = op;
        i.src[0] = a;
        return emit(i);
    }

    uint16_t emit_binop(IrOp op, uint16_t a, uint16_t b) {
        IrInst i{};
        i.op = op;
        i.src[0] = a;
        i.src[1] = b;
        return emit(i);
    }

    uint16_t emit_tex2d(uint8_t samp, uint16_t coord) {
        use_sampler(samp);
        IrInst i{};
        i.op = IrOp::kTex2d;
        i.slot = samp;
        i.src[0] = coord;
        return emit(i);
    }
};

// Shared optimization pipeline (const-fold, copy-prop, algebraic simplify, DCE).
void optimize(IrModule& mod);

// Lower GL fixed-function vertex/fragment shading key into GfxIr.
void lower_fixed_func_vs(const FixedFuncKey& key, IrModule& out);
void lower_fixed_func_fs(const FixedFuncKey& key, IrModule& out);

// Decode a binary SPIR-V 1.0+ shader module into GfxIr.
// Returns true on valid SPIR-V with a supported vertex or fragment entry point.
bool parse_spirv(const uint32_t* words, size_t word_count, IrModule& out);

// Emit VirGL-compatible ASCII TGSI text from an optimized IrModule.
// Returns length excluding NUL terminator (0 on overflow/error).
size_t emit_tgsi(const IrModule& mod, char* out, size_t out_cap);

} // namespace gpu::core::ir
