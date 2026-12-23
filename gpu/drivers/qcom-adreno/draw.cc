// Adreno 7xx: one draw of gpu-srv in a direct render pass
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/qcom-adreno/draw.h"

#include "drivers/qcom-adreno/cs.h"
#include "drivers/qcom-adreno/regs.h"
#include "drivers/qcom-adreno/tex.h"

namespace fb::adreno::draw {

namespace {

bool consts(pm4::Writer& o, const Stage& s, uint32_t constlen, bool frag) {
    if (!s.const_vec4) return true;
    if (!s.consts || s.const_vec4 > constlen || s.const_vec4 > cs::kMaxConstVec4) return false;
    o.pkt(frag ? pm4::kLoadState6Frag : pm4::kLoadState6Geom, 3 + 4 * s.const_vec4);
    o.put(pm4::load_state6(0, pm4::kStConstants, pm4::kSsDirect, frag ? pm4::kSbFsShader : pm4::kSbVsShader,
                           s.const_vec4));
    o.put(0), o.put(0);
    for (uint32_t i = 0; i < 4 * s.const_vec4; ++i) o.put(s.consts[i]);
    return true;
}

} // namespace

bool emit(usr::Vec<uint32_t>& ib, const ChipInfo& chip, const gpu::pipe::State& st, const Inputs& in) {
    if (!in.vs || !in.fs) return false;
    const size_t start = ib.size();
    pm4::Writer o{ib};
    const bool ok = gfx::emit(o, st, in.targets, in.polygons) && prog::emit(o, chip, *in.vs, *in.fs, in.opt) &&
                    vfd::emit(o, st, in.attribs, in.nattribs, in.mem) &&
                    consts(o, in.vs_stage, in.vs->prog.constlen, false) &&
                    consts(o, in.fs_stage, in.fs->prog.constlen, true) &&
                    tex::emit(o, tex::Stage::kVs, in.vs_stage.textures, in.vs_stage.ntex, in.vs_stage.samplers,
                              in.vs_stage.nsamp) &&
                    tex::emit(o, tex::Stage::kFs, in.fs_stage.textures, in.fs_stage.ntex, in.fs_stage.samplers,
                              in.fs_stage.nsamp);
    if (ok && in.border) o.reg64(reg::kTpl1GfxBorderColorBase, in.border);
    if (ok) vfd::draw_params(o, in.index_offset, in.first_instance, in.restart, in.restart_index);
    if (!ok || !prim::emit(o, in.draw) || !o.ok) {
        (void)ib.resize(start);
        return false;
    }
    return true;
}

} // namespace fb::adreno::draw
