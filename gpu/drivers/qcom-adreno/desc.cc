// Adreno 7xx texture, image and buffer descriptors (TEX_MEMOBJ) and samplers (TEX_SAMP)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Field layout from a6xx_descriptors.xml; values filled as freedreno's fdl6 view code does

#include "drivers/qcom-adreno/desc.h"

namespace fb::adreno::desc {

namespace {

constexpr uint32_t kMinLayerSzMax = 0xfu << 12; // TEX_MEMOBJ_3 MIN_LAYERSZ: 4 bits of 4K
constexpr uint32_t kBaseAlign = 32;              // TEX_MEMOBJ_4 BASE_LO starts at bit 5
constexpr uint32_t kBufferAlign = 64;            // buffers: the rest is a texel offset

constexpr uint32_t log2_ceil(uint32_t v) { return v <= 1 ? 0 : 32 - __builtin_clz(v - 1); }
constexpr uint32_t minify(uint32_t v, uint32_t l) { return v >> l ? v >> l : 1; }

uint32_t swizzle(const fmt::Info& fi, const fmt::Swiz (&view)[4]) {
    uint32_t w = 0;
    for (uint32_t c = 0; c < 4; ++c) {
        const fmt::Swiz s = view[c] <= fmt::kW ? fi.swiz[view[c]] : view[c];
        w |= uint32_t(s) << (4 + 3 * c);
    }
    return w;
}

int32_t fixed8(float v, int32_t lo, int32_t hi) {
    const float f = v * 256.0f;
    const int32_t i = f >= 0 ? int32_t(f + 0.5f) : -int32_t(-f + 0.5f);
    return i < lo ? lo : i > hi ? hi : i;
}

} // namespace

bool image(uint32_t d[kDwords], const layout::Layout& l, uint64_t iova, const View& v) {
    // Stencil of Z24S8: 8_8_8_8_UINT with the stencil byte swapped into X also when tiled (freedreno X24S8_UINT)
    if (v.z24s8_stencil && v.format != abi::PipeFmt::kZ24UnormS8Uint) return false;
    const fmt::Info fi = fmt::info(v.z24s8_stencil ? abi::PipeFmt::kR8G8B8A8Uint : v.format);
    if (!fi.cpp || fi.tex == fmt::kFmtNone || !v.levels || !v.layers || v.base_level + v.levels > l.levels.size())
        return false;
    if (v.type == Type::kBuffer || (v.type == Type::kCube && v.layers % 6) || iova % kBaseAlign) return false;
    const layout::Level& lv = l.levels[v.base_level];
    if (l.cpp != uint32_t(fi.cpp) * l.samples) return false; // views keep the block size
    const uint32_t width = minify(l.width, v.base_level), height = minify(l.height, v.base_level);
    if (width > 0x7fff || height > 0x7fff) return false;
    const uint32_t depth = v.type == Type::k3d ? minify(l.depth, v.base_level) : v.type == Type::kCube ? v.layers / 6 : v.layers;
    const uint64_t layer = l.layer_first ? l.layer_stride : lv.size0;
    if (layer % 4096 || (layer >> 12) > 0x7fffff || depth > 0x1fff) return false;

    for (uint32_t i = 0; i < kDwords; ++i) d[i] = 0;
    const bool tiled = lv.tile == layout::Tile::kTiled;
    const fmt::Swap swap = v.z24s8_stencil ? fmt::Swap::kXyzw : tiled ? fmt::Swap::kWzyx : fi.swap;
    d[0] = uint32_t(lv.tile) | (fi.flags & fmt::kSrgb ? 1u << 2 : 0) | swizzle(fi, v.swiz) | (v.levels - 1) << 16 |
           log2_ceil(l.samples) << 20 | uint32_t(fi.tex) << 22 | uint32_t(swap) << 30;
    d[1] = width | height << 15;
    d[2] = (l.pitch_log2 - 6) | lv.pitch << 7 | uint32_t(v.type) << 29;
    d[3] = static_cast<uint32_t>(layer >> 12) | (l.tile_all ? 1u << 27 : 0);
    const uint64_t base = iova + l.surface_offset(v.base_level, v.base_layer);
    d[4] = static_cast<uint32_t>(base);
    d[5] = (static_cast<uint32_t>(base >> 32) & 0x1ffffu) | depth << 17;
    d[6] = v.min_lod_clamp & 0xfffu;
    if (lv.ubwc) {
        const uint64_t flags = iova + l.meta_offset(v.base_level, v.base_layer);
        d[3] |= 1u << 28;
        d[7] = static_cast<uint32_t>(flags);
        d[8] = static_cast<uint32_t>(flags >> 32) & 0x1ffffu;
        // FLAG_BUFFER_ARRAY_PITCH as freedreno programs it: layer bytes >> 6
        d[9] = static_cast<uint32_t>(l.meta_layer_stride >> 6) & 0x1ffffu;
        d[10] = (lv.meta_pitch >> 6) | log2_ceil((width + l.meta_block_w - 1) / l.meta_block_w) << 8 |
                log2_ceil((height + l.meta_block_h - 1) / l.meta_block_h) << 12;
    }
    // 3D: slice size of the last level, at which slices stop shrinking
    if (v.type == Type::k3d && l.levels.size() > 1) {
        const uint64_t min = l.levels[l.levels.size() - 1].size0;
        if (min > kMinLayerSzMax) return false;
        d[3] |= static_cast<uint32_t>(min >> 12) << 23;
    }
    return true;
}

bool buffer(uint32_t d[kDwords], abi::PipeFmt format, uint64_t iova, uint32_t bytes) {
    const fmt::Info fi = fmt::info(format);
    if (!fi.cpp || fi.tex == fmt::kFmtNone || fi.block_w != 1) return false;
    const uint32_t elements = bytes / fi.cpp;
    if (elements >= 1u << 30) return false;
    // The base is 64 byte aligned, the rest a texel offset; 3 component texels may need the base moved down further
    uint64_t base = iova & ~uint64_t(kBufferAlign - 1);
    uint32_t off = static_cast<uint32_t>(iova - base);
    for (uint32_t i = 0; off % fi.cpp && i < 2; ++i) base -= kBufferAlign, off += kBufferAlign;
    if (off % fi.cpp || off / fi.cpp > 63) return false;

    for (uint32_t i = 0; i < kDwords; ++i) d[i] = 0;
    const fmt::Swiz id[4] = {fmt::kX, fmt::kY, fmt::kZ, fmt::kW};
    d[0] = (fi.flags & fmt::kSrgb ? 1u << 2 : 0) | swizzle(fi, id) | uint32_t(fi.tex) << 22 | uint32_t(fi.swap) << 30;
    d[1] = elements;
    d[2] = (off / fi.cpp) << 16 | uint32_t(Type::kBuffer) << 29;
    d[4] = static_cast<uint32_t>(base);
    d[5] = static_cast<uint32_t>(base >> 32) & 0x1ffffu;
    return true;
}

bool sampler(uint32_t d[kSamplerDwords], const Sampler& s, uint32_t* saturate) {
    using W = abi::PipeWrap;
    uint32_t wraps = 0, sat = 0;
    for (uint32_t i = 0; i < 3; ++i) {
        uint32_t hw;
        switch (s.wrap[i]) {
            case W::kRepeat: hw = 0; break;
            case W::kClampToEdge: hw = 1; break;
            case W::kMirroredRepeat: hw = 2; break;
            case W::kClampToBorder: hw = 3; break;
            case W::kMirrorClampToEdge: hw = 4; break;
            // GL_CLAMP: coordinates clamped in the shader, then the border blends in at the edges
            case W::kClamp: hw = 3, sat |= 1u << i; break;
            default: return false;
        }
        wraps |= hw << (5 + 3 * i);
    }
    if (s.border >= 1u << 25 || s.max_aniso == 0) return false;
    uint32_t aniso = 0;
    while (aniso < 4 && (2u << aniso) <= s.max_aniso) ++aniso;
    auto filter = [&](abi::PipeFilter f) { return f == abi::PipeFilter::kLinear ? (aniso ? 2u : 1u) : 0u; };
    const int32_t bias = fixed8(s.lod_bias, -4096, 4095);
    d[0] = (s.mip && s.mip_linear ? 1u : 0) | filter(s.mag) << 1 | filter(s.min) << 3 | wraps | aniso << 14 |
           (static_cast<uint32_t>(bias) & 0x1fffu) << 19;
    const uint32_t min_lod = static_cast<uint32_t>(fixed8(s.min_lod, 0, 4095));
    const uint32_t max_lod = static_cast<uint32_t>(fixed8(s.max_lod, 0, 4095));
    d[1] = (s.compare ? uint32_t(s.func) << 1 : 0) | (s.seamless_cube ? 0 : 1u << 4) | (s.unnormalized ? 1u << 5 : 0) |
           (s.mip ? 0 : 1u << 6) | max_lod << 8 | min_lod << 20;
    const bool both_linear = s.min == abi::PipeFilter::kLinear && s.mag == abi::PipeFilter::kLinear;
    d[2] = (both_linear ? 1u << 5 : 0) | s.border << 7;
    d[3] = 0;
    if (saturate) *saturate = sat;
    return true;
}

} // namespace fb::adreno::desc
