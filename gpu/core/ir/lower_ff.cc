// Fixed-function OpenGL pipeline lowering to GfxIr shaders
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/ir/ir.h"

namespace gpu::core::ir {

void lower_fixed_func_vs(const FixedFuncKey& key, IrModule& out) {
    out = IrModule{};
    out.stage = ShaderStage::kVertex;

    const uint8_t in_pos = out.decl_in();
    const uint8_t in_col = out.decl_in();
    const uint8_t in_uv  = key.has_tex0 ? out.decl_in() : 0u;

    const uint8_t out_pos = out.decl_out(Semantic::kPosition);
    const uint8_t out_col = out.decl_out(Semantic::kColor);
    const uint8_t out_uv  = key.has_tex0 ? out.decl_out(Semantic::kGeneric0) : 0u;

    const uint16_t v_pos = out.emit_load_in(in_pos);
    const uint16_t v_col = key.has_color ? out.emit_load_in(in_col)
                                         : out.emit_const(1.0f, 1.0f, 1.0f, 1.0f);
    out.emit_store_out(out_pos, v_pos);
    out.emit_store_out(out_col, v_col);
    if (key.has_tex0) {
        const uint16_t v_uv = out.emit_load_in(in_uv);
        out.emit_store_out(out_uv, v_uv);
    }
}

void lower_fixed_func_fs(const FixedFuncKey& key, IrModule& out) {
    out = IrModule{};
    out.stage = ShaderStage::kFragment;

    const uint8_t in_col  = out.decl_in(Semantic::kColor, InterpMode::kColor);
    const uint8_t in_uv   = key.has_tex0
        ? out.decl_in(Semantic::kGeneric0, key.perspective ? InterpMode::kPerspective : InterpMode::kFlat)
        : 0u;
    const uint8_t out_col = out.decl_out(Semantic::kColor);

    const uint16_t v_col = key.has_color ? out.emit_load_in(in_col)
                                         : out.emit_const(1.0f, 1.0f, 1.0f, 1.0f);
    if (key.has_tex0) {
        const uint16_t v_uv  = out.emit_load_in(in_uv);
        const uint16_t v_tex = out.emit_tex2d(0u, v_uv);
        const uint16_t v_res = key.modulate_tex ? out.emit_binop(IrOp::kMul, v_tex, v_col) : v_tex;
        out.emit_store_out(out_col, v_res);
    } else {
        out.emit_store_out(out_col, v_col);
    }
}

} // namespace gpu::core::ir
