// GfxIr shader optimization passes (DCE, copy/constant propagation)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/ir/ir.h"

namespace gpu::core::ir {
namespace {

bool is_const_all(const IrInst& inst, float val) {
    return inst.op == IrOp::kConst &&
           inst.imm[0] == val && inst.imm[1] == val &&
           inst.imm[2] == val && inst.imm[3] == val;
}

bool has_side_effect(IrOp op) {
    return op == IrOp::kStoreOut || op == IrOp::kKill;
}

uint8_t src_count(IrOp op) {
    switch (op) {
        case IrOp::kNop:
        case IrOp::kConst:
        case IrOp::kLoadIn:   return 0u;
        case IrOp::kStoreOut:
        case IrOp::kMov:
        case IrOp::kRcp:
        case IrOp::kRsq:
        case IrOp::kTex2d:
        case IrOp::kKill:     return 1u;
        case IrOp::kAdd:
        case IrOp::kSub:
        case IrOp::kMul:
        case IrOp::kDp3:
        case IrOp::kDp4:
        case IrOp::kMin:
        case IrOp::kMax:      return 2u;
        case IrOp::kMad:      return 3u;
    }
    return 0u;
}

} // namespace

void optimize(IrModule& mod) {
    const uint16_t n = mod.inst_count;
    if (n == 0u) return;

    // Pass 1: Copy propagation + constant folding + algebraic identities.
    for (uint16_t i = 0; i < n; ++i) {
        IrInst& ins = mod.insts[i];
        const uint8_t ns = src_count(ins.op);
        for (uint8_t k = 0; k < ns; ++k) {
            uint16_t s = ins.src[k];
            while (s < i && mod.insts[s].op == IrOp::kMov) {
                s = mod.insts[s].src[0];
            }
            ins.src[k] = s;
        }

        if (ins.op == IrOp::kMul && ins.src[0] < i && ins.src[1] < i) {
            const IrInst& a = mod.insts[ins.src[0]];
            const IrInst& b = mod.insts[ins.src[1]];
            if (a.op == IrOp::kConst && b.op == IrOp::kConst) {
                ins.op = IrOp::kConst;
                for (int c = 0; c < 4; ++c) ins.imm[c] = a.imm[c] * b.imm[c];
                ins.src[0] = ins.src[1] = kInvalidVal;
            } else if (is_const_all(b, 1.0f)) {
                ins.op = IrOp::kMov;
                ins.src[1] = kInvalidVal;
            } else if (is_const_all(a, 1.0f)) {
                ins.op = IrOp::kMov;
                ins.src[0] = ins.src[1];
                ins.src[1] = kInvalidVal;
            } else if (is_const_all(a, 0.0f) || is_const_all(b, 0.0f)) {
                ins.op = IrOp::kConst;
                for (int c = 0; c < 4; ++c) ins.imm[c] = 0.0f;
                ins.src[0] = ins.src[1] = kInvalidVal;
            }
        } else if (ins.op == IrOp::kAdd && ins.src[0] < i && ins.src[1] < i) {
            const IrInst& a = mod.insts[ins.src[0]];
            const IrInst& b = mod.insts[ins.src[1]];
            if (a.op == IrOp::kConst && b.op == IrOp::kConst) {
                ins.op = IrOp::kConst;
                for (int c = 0; c < 4; ++c) ins.imm[c] = a.imm[c] + b.imm[c];
                ins.src[0] = ins.src[1] = kInvalidVal;
            } else if (is_const_all(b, 0.0f)) {
                ins.op = IrOp::kMov;
                ins.src[1] = kInvalidVal;
            } else if (is_const_all(a, 0.0f)) {
                ins.op = IrOp::kMov;
                ins.src[0] = ins.src[1];
                ins.src[1] = kInvalidVal;
            }
        } else if (ins.op == IrOp::kSub && ins.src[0] < i && ins.src[1] < i) {
            const IrInst& a = mod.insts[ins.src[0]];
            const IrInst& b = mod.insts[ins.src[1]];
            if (a.op == IrOp::kConst && b.op == IrOp::kConst) {
                ins.op = IrOp::kConst;
                for (int c = 0; c < 4; ++c) ins.imm[c] = a.imm[c] - b.imm[c];
                ins.src[0] = ins.src[1] = kInvalidVal;
            } else if (is_const_all(b, 0.0f)) {
                ins.op = IrOp::kMov;
                ins.src[1] = kInvalidVal;
            }
        }
    }

    // Pass 2: Backward dead-code elimination (DCE) from side-effecting roots.
    bool live[kMaxInsts]{};
    for (int32_t i = static_cast<int32_t>(n) - 1; i >= 0; --i) {
        const IrInst& ins = mod.insts[i];
        if (has_side_effect(ins.op)) live[i] = true;
        if (!live[i]) continue;
        const uint8_t ns = src_count(ins.op);
        for (uint8_t k = 0; k < ns; ++k) {
            if (ins.src[k] < static_cast<uint16_t>(i)) live[ins.src[k]] = true;
        }
    }
    for (uint16_t i = 0; i < n; ++i) {
        if (!live[i]) {
            mod.insts[i] = IrInst{};
            mod.insts[i].op = IrOp::kNop;
        }
    }
}

} // namespace gpu::core::ir
