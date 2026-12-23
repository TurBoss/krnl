// Adreno 7xx layouts of gpu-srv textures and surfaces
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/qcom-adreno/surf.h"

#include "drivers/qcom-adreno/fmt.h"

namespace fb::adreno::surf {

namespace {

using T = abi::PipeTexTarget;
using P = abi::PipeFmt;

bool plane(const Shape& s, P f, layout::Layout& out) {
    const fmt::Info fi = fmt::info(f);
    if (!fi.cpp) return false;
    layout::Desc d;
    d.width = s.width, d.height = s.height, d.levels = s.levels, d.samples = s.samples;
    d.cpp = fi.cpp, d.block_w = fi.block_w, d.block_h = fi.block_h;
    d.rg8 = fi.flags & fmt::kRg8;
    d.depth_stencil = fi.flags & (fmt::kDepth | fmt::kStencil);
    switch (s.target) {
        case T::k3D: d.depth = s.depth, d.is_3d = true; break;
        case T::k1D: case T::k1DArray: d.height = 1, d.layers = s.depth; break;
        case T::kBuffer: return false;
        default: d.layers = s.depth;
    }
    // The display reads linear rows; UBWC of storage images is not used yet
    if (s.use & abi::kTexUseScanout) d.tile = layout::Tile::kLinear, d.ubwc = false;
    if ((s.use & abi::kTexUseStorage) || !fmt::ubwc_ok(f)) d.ubwc = false;
    return layout::compute(d, out);
}

} // namespace

Shape shape(const gpu::pipe::Texture& t) {
    return {t.fmt, t.target, t.width, t.height, t.depth, t.levels, t.samples, t.use};
}

Shape shape(const gpu::pipe::Surface& s) {
    return {s.fmt, s.target, s.tex_width, s.tex_height, s.depth, s.levels, s.samples, s.use};
}

bool planes(const Shape& s, Planes& out) {
    out.stencil_offset = 0, out.size = 0;
    if (!s.width || !s.height || !s.depth || !s.levels || !s.samples) return false;
    if (s.fmt == P::kZ32FloatS8X24Uint) {
        if (!plane(s, P::kZ32Float, out.main) || !plane(s, P::kS8Uint, out.stencil)) return false;
        out.stencil_offset = (out.main.size + kAlign - 1) & ~(kAlign - 1);
        out.size = out.stencil_offset + out.stencil.size;
        return true;
    }
    if (!plane(s, s.fmt, out.main)) return false;
    out.size = out.main.size;
    return true;
}

bool view(const gpu::pipe::Texture& t, desc::View& v, bool& stencil_plane) {
    v = desc::View{};
    stencil_plane = false;
    v.format = t.fmt;
    if (t.fmt == P::kZ32FloatS8X24Uint) {
        stencil_plane = t.stencil;
        v.format = t.stencil ? P::kS8Uint : P::kZ32Float;
    } else if (t.stencil) {
        if (t.fmt != P::kZ24UnormS8Uint) return false;
        v.z24s8_stencil = true;
    }
    switch (t.target) {
        case T::k1D: case T::k1DArray: v.type = desc::Type::k1d; break;
        case T::k3D: v.type = desc::Type::k3d; break;
        case T::kCube: case T::kCubeArray: v.type = desc::Type::kCube; break;
        case T::kBuffer: return false;
        default: v.type = desc::Type::k2d;
    }
    if (t.base_level >= t.levels) return false;
    const uint32_t last = t.max_level < t.levels - 1 ? t.max_level : t.levels - 1;
    if (last < t.base_level) return false;
    v.base_level = t.base_level, v.levels = last - t.base_level + 1;
    if (v.type == desc::Type::k3d) {
        v.base_layer = 0, v.layers = 1;
    } else {
        v.base_layer = t.first_layer, v.layers = gpu::pipe::view_layers(t);
        if (!v.layers || uint64_t(v.base_layer) + v.layers > t.depth) return false;
    }
    for (uint32_t c = 0; c < 4; ++c) {
        if (t.swizzle[c] > abi::kPipeSwz1) return false;
        v.swiz[c] = static_cast<fmt::Swiz>(t.swizzle[c]); // the selectors share their numbering
    }
    return true;
}

bool target(const gpu::pipe::Surface& s, const Planes& p, uint64_t bo_iova, bool stencil_plane, rt::Surface& out) {
    const bool split = p.stencil_offset != 0;
    if (stencil_plane && !split) return false;
    const layout::Layout& l = stencil_plane ? p.stencil : p.main;
    if (s.level >= l.levels.size() || !s.layers) return false;
    const uint32_t layers = s.target == T::k3D ? (l.depth >> s.level ? l.depth >> s.level : 1) : s.depth;
    if (uint64_t(s.layer) + s.layers > layers) return false;
    abi::PipeFmt f = s.fmt;
    if (split) f = stencil_plane ? P::kS8Uint : P::kZ32Float;
    out = rt::Surface{&l, bo_iova + (stencil_plane ? p.stencil_offset : 0), f, s.level, s.layer, s.layers};
    return true;
}

} // namespace fb::adreno::surf
