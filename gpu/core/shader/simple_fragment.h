// Recognize a colour varying or a single filtered texture lookup in validated IR.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "core/shader/ir.h"

namespace gpu::shader {

// Follow the value of color 0 backwards through identity copies. This also
// handles temporary registers written more than once. Partial definitions,
// control flow, side effects and operations on the result need a full shader.
struct SimpleFragment {
    uint32_t input = 0;
    uint32_t sampler = kNoRel;

    bool match(const Module& ir) {
        *this = {};
        if (ir.stage != Stage::kFragment || ir.outputs.size() != 1 || ir.outputs[0].sem != Sem::kColor ||
            ir.outputs[0].index || ir.outputs[0].mask != kMaskAll || !ir.images.empty() || !ir.sbufs.empty())
            return false;
        File file = File::kOutput;
        uint32_t index = 0;
        uint8_t need = kMaskAll;
        for (size_t n = ir.code.size(); n; --n) {
            const auto& i = ir.code[n - 1];
            if (i.op == Op::kNop) continue;
            if ((i.op != Op::kMov && i.op != Op::kTex) || i.dst.rel != kNoRel) return false;
            if (i.dst.file != file || i.dst.index != index || !(i.dst.mask & need)) continue;
            if ((i.dst.mask & need) != need || i.dst.sat) return false;
            if (i.op == Op::kTex) {
                if (sampler != kNoRel || i.target != TexTarget::k2D || has_tex_offset(i)) return false;
                for (const auto& s : ir.samplers)
                    if (s.unit == i.unit && s.target == i.target && s.ret == TexRet::kFloat) sampler = s.unit;
                if (sampler == kNoRel) return false;
                need = 3;
            }
            const auto& src = i.src[0];
            if (src.abs || src.neg || src.rel != kNoRel) return false;
            for (uint8_t c = 0; c < 4; ++c)
                if ((need >> c & 1) && swz_comp(src.swizzle, c) != c) return false;
            file = src.file;
            index = src.index;
        }
        input = index;
        return file == File::kInput && input < ir.inputs.size() && (ir.inputs[input].mask & need) == need;
    }
};

} // namespace gpu::shader
