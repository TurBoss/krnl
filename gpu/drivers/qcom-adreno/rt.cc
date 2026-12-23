// Adreno 7xx render targets and the direct (sysmem) render pass
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Register usage as freedreno's a7xx sysmem path (fd6_gmem.cc: fd6_emit_sysmem_prep, emit_mrt, emit_zs, emit_msaa)

#include "drivers/qcom-adreno/rt.h"

#include "drivers/qcom-adreno/fmt.h"
#include "drivers/qcom-adreno/pm4.h"
#include "drivers/qcom-adreno/regs.h"

namespace fb::adreno::rt {

namespace {

using namespace reg;

// Sysmem cache split, freedreno_devices.py a7xx_base and a7xx_gen3
constexpr uint32_t kDepthCachePerCcu = 256u << 10, kColorCachePerCcu = 64u << 10;
constexpr uint32_t kAttrBufSize = 0x20000;
constexpr uint32_t kGrasModeCntlSysmem = 2; // freedreno's a7xx value; the field is undocumented

constexpr uint32_t minify(uint32_t v, uint32_t l) { return v >> l ? v >> l : 1; }
constexpr uint32_t xy(uint32_t x, uint32_t y) { return x | y << 16; }
constexpr uint32_t log2(uint32_t v) { return 31 - __builtin_clz(v); }

struct Bound {
    const layout::Level* lv = nullptr;
    uint64_t base = 0, stride = 0, flags = 0;
};

// Checks one surface against the framebuffer and resolves its addresses
bool resolve(const Surface& s, const Framebuffer& fb, uint32_t cpp, Bound& b) {
    const layout::Layout& l = *s.layout;
    if (s.level >= l.levels.size() || !s.layers || l.samples != fb.samples || l.cpp != cpp * fb.samples) return false;
    if (minify(l.width, s.level) < fb.width || minify(l.height, s.level) < fb.height) return false;
    const layout::Level& lv = l.levels[s.level];
    const uint64_t last = s.layer + uint64_t(s.layers) - 1;
    if (last >= (l.depth > 1 ? minify(l.depth, s.level) : 0xffffffffu)) return false;
    if (l.surface_offset(s.level, uint32_t(last)) + lv.size0 > l.size) return false;
    b.lv = &lv;
    b.base = s.iova + l.surface_offset(s.level, s.layer);
    b.stride = l.layer_first ? l.layer_stride : lv.size0;
    b.flags = lv.ubwc ? s.iova + l.meta_offset(s.level, s.layer) : 0;
    return b.base % 64 == 0 && lv.pitch % 64 == 0;
}

// RB_*_FLAG_BUFFER_PITCH as freedreno fills it: the array pitch field holds layer bytes >> 2, shifted right by 7
uint32_t flag_pitch(const layout::Layout& l, const layout::Level& lv) {
    return lv.meta_pitch >> 6 | uint32_t(l.meta_layer_stride >> 9) << kFlagArrayPitchShift;
}

bool emit_mrt(pm4::Writer& o, const Framebuffer& fb, uint32_t& layers) {
    uint32_t srgb = 0, mrt0 = 0;
    for (uint32_t i = 0; i < kMaxColor; ++i) {
        const Surface& s = fb.color[i];
        if (!s.layout) continue;
        const fmt::Info fi = fmt::info(s.format);
        Bound b;
        if (!fi.cpp || fi.rt == fmt::kFmtNone || !resolve(s, fb, fi.cpp, b)) return false;
        const layout::Level& lv = *b.lv;
        if (lv.pitch >> 6 > 0xffff || b.stride % 64 || b.stride >> 6 > 0x1fffffff) return false;
        if (lv.ubwc && (lv.meta_pitch % 64 || lv.meta_pitch >> 6 > 0x7ff || s.layout->meta_layer_stride >> 9 > 0x3ffff))
            return false;
        const bool tiled = lv.tile == layout::Tile::kTiled;
        const fmt::Swap swap = tiled ? fmt::Swap::kWzyx : fi.swap;
        const uint32_t r = kRbMrt + i * kRbMrtStride;
        o.put(pm4::type4(r + kRbMrtBufInfo, 6));
        o.put(fi.rt | uint32_t(lv.tile) << kMrtBufTileShift | (lv.ubwc ? kMrtBufLossless : 0) |
              uint32_t(swap) << kMrtBufSwapShift);
        o.put(lv.pitch >> 6);
        o.put(static_cast<uint32_t>(b.stride >> 6));
        o.put(static_cast<uint32_t>(b.base)), o.put(static_cast<uint32_t>(b.base >> 32));
        o.put(0); // BASE_GMEM
        const fmt::IntInfo ii = fmt::int_info(s.format);
        o.reg(kSpPsMrt + i, fi.rt | (ii.bits ? (ii.sint ? kPsMrtSint : kPsMrtUint) : 0));
        const uint32_t f = kRbColorFlagBuffer + i * kRbColorFlagBufferStride;
        o.put(pm4::type4(f, 3));
        o.put(static_cast<uint32_t>(b.flags)), o.put(static_cast<uint32_t>(b.flags >> 32));
        o.put(lv.ubwc ? flag_pitch(*s.layout, lv) : 0);
        if (fi.flags & fmt::kSrgb) srgb |= 1u << i;
        if (i == 0) mrt0 = fi.rt;
        if (s.layers < layers) layers = s.layers;
    }
    o.reg(kGrasLrzMrtBufferInfo0, mrt0);
    o.reg(kRbSrgbCntl, srgb);
    o.reg(kSpSrgbCntl, srgb);
    return true;
}

// The separate stencil buffer: an S8 stencil-only target, or the stencil plane of Z32F_S8
bool emit_stencil(pm4::Writer& o, const Framebuffer& fb, uint32_t& layers, const Surface* only = nullptr) {
    const Surface& s = only ? *only : fb.stencil;
    if (s.format != abi::PipeFmt::kS8Uint) return false;
    Bound b;
    if (!resolve(s, fb, 1, b)) return false;
    const layout::Level& lv = *b.lv;
    if (lv.tile != layout::Tile::kTiled || b.stride % 64 || lv.pitch >> 6 > 0xfff || b.stride >> 6 > 0xffffff)
        return false;
    if (s.layers < layers) layers = s.layers;
    o.put(pm4::type4(kRbStencilBufferInfo, 6));
    o.put(kStencilBufSeparate | uint32_t(layout::Tile::kTiled) << kStencilBufTileShift);
    o.put(lv.pitch >> 6);
    o.put(static_cast<uint32_t>(b.stride >> 6));
    o.put(static_cast<uint32_t>(b.base)), o.put(static_cast<uint32_t>(b.base >> 32));
    o.put(0); // RB_STENCIL_GMEM_BASE
    return true;
}

bool emit_zs(pm4::Writer& o, const Framebuffer& fb, uint32_t& layers) {
    const Surface& s = fb.zs;
    const uint32_t tile = uint32_t(layout::Tile::kTiled);
    if (!s.layout) {
        o.put(pm4::type4(kRbDepthBufferInfo, 6));
        for (uint32_t i = 0; i < 6; ++i) o.put(0);
        o.reg(kGrasSuDepthBufferInfo, kDepth6None);
        o.reg(kRbStencilBufferInfo, 0);
        return true;
    }
    const bool stencil_only = s.format == abi::PipeFmt::kS8Uint;
    uint32_t depth_fmt;
    switch (s.format) {
        case abi::PipeFmt::kZ16Unorm: depth_fmt = kDepth6_16; break;
        case abi::PipeFmt::kZ24UnormS8Uint: depth_fmt = kDepth6_24_8; break;
        case abi::PipeFmt::kZ32Float: depth_fmt = kDepth6_32; break;
        case abi::PipeFmt::kS8Uint: depth_fmt = kDepth6_32; break; // as freedreno: no depth buffer behind it
        default: return false;
    }
    if (fb.stencil.layout && s.format != abi::PipeFmt::kZ32Float) return false;
    if (stencil_only) {
        o.put(pm4::type4(kRbDepthBufferInfo, 6));
        o.put(depth_fmt | tile << kDepthBufTileShift);
        for (uint32_t i = 0; i < 5; ++i) o.put(0);
        o.reg(kGrasSuDepthBufferInfo, depth_fmt);
        return emit_stencil(o, fb, layers, &s);
    }
    Bound b;
    if (!resolve(s, fb, fmt::info(s.format).cpp, b)) return false;
    const layout::Level& lv = *b.lv;
    if (lv.tile != layout::Tile::kTiled || b.stride % 64) return false;
    if (s.layers < layers) layers = s.layers;
    const uint32_t info = depth_fmt | tile << kDepthBufTileShift | (lv.ubwc ? kDepthBufLossless : 0);
    o.put(pm4::type4(kRbDepthBufferInfo, 6));
    o.put(info);
    if (lv.pitch >> 6 > 0x3fff || b.stride >> 6 > 0xfffffff) return false;
    if (lv.ubwc && (lv.meta_pitch % 64 || lv.meta_pitch >> 6 > 0x7f || s.layout->meta_layer_stride >> 9 > 0x1ffff))
        return false;
    o.put(lv.pitch >> 6);
    o.put(static_cast<uint32_t>(b.stride >> 6));
    o.put(static_cast<uint32_t>(b.base)), o.put(static_cast<uint32_t>(b.base >> 32));
    o.put(0); // RB_DEPTH_GMEM_BASE
    o.reg(kGrasSuDepthBufferInfo, depth_fmt);
    o.put(pm4::type4(kRbDepthFlagBufferBase, 3));
    o.put(static_cast<uint32_t>(b.flags)), o.put(static_cast<uint32_t>(b.flags >> 32));
    o.put(lv.ubwc ? flag_pitch(*s.layout, lv) : 0);
    if (!fb.stencil.layout) {
        o.reg(kRbStencilBufferInfo, 0); // Z24S8 keeps its stencil in the depth buffer
        return true;
    }
    return emit_stencil(o, fb, layers);
}

void emit_msaa(pm4::Writer& o, uint32_t samples) {
    const uint32_t s = log2(samples), dest = s | (samples == 1 ? kMsaaDisable : 0);
    o.reg(kTpl1RasMsaaCntl, s), o.reg(kTpl1DestMsaaCntl, dest);
    o.reg(kGrasScRasMsaaCntl, s), o.reg(kGrasScDestMsaaCntl, dest);
    o.reg(kRbRasMsaaCntl, s), o.reg(kRbDestMsaaCntl, dest);
    o.reg(kRbResolveGmemBufferInfo, s << kResolveGmemSamplesShift);
}

} // namespace

Ccu sysmem_ccu(const ChipInfo& chip) {
    Ccu c{};
    c.depth_offset = 0;
    c.color_offset = c.depth_offset + chip.num_ccu * kDepthCachePerCcu;
    if (a750_family(chip)) c.attr_offset = c.color_offset + chip.num_ccu * kColorCachePerCcu, c.attr_size = kAttrBufSize;
    return c;
}

void emit_ccu(pm4::Writer& o, const ChipInfo& chip) {
    const Ccu ccu = sysmem_ccu(chip);
    o.reg(kRbCcuCacheCntl, (ccu.depth_offset >> 21 & 1) << kCcuDepthOffsetHiShift |
                               (ccu.color_offset >> 21 & 1) << kCcuColorOffsetHiShift |
                               (ccu.depth_offset & kCcuOffsetLowMask) |
                               (ccu.color_offset & kCcuOffsetLowMask) << kCcuColorOffsetShift); // full sizes
    if (ccu.attr_size) {
        o.reg(kVpcAttrBufGmemSize, ccu.attr_size), o.reg(kVpcAttrBufGmemBase, ccu.attr_offset);
        o.reg(kPcAttrBufGmemSize, ccu.attr_size);
    }
}

bool begin_sysmem(usr::Vec<uint32_t>& ib, const ChipInfo& chip, const Framebuffer& fb) {
    if (!fb.width || !fb.height || fb.width > kMaxSize || fb.height > kMaxSize) return false;
    if (fb.samples != 1 && fb.samples != 2 && fb.samples != 4 && fb.samples != 8) return false;
    const Ccu ccu = sysmem_ccu(chip);
    if (ccu.color_offset + chip.num_ccu * kColorCachePerCcu + chip.num_ccu * ccu.attr_size > chip.gmem_bytes ||
        ccu.color_offset >= 1u << 22)
        return false;
    const size_t start = ib.size();
    pm4::Writer o{ib};

    o.pkt(pm4::kSetMarker, 1), o.put(pm4::kRmDirectRender);
    const uint32_t tl = xy(0, 0), br = xy(fb.width - 1, fb.height - 1);
    o.put(pm4::type4(kGrasScWindowScissorTl, 2)), o.put(tl), o.put(br);
    o.put(pm4::type4(kGrasA2dScissorTl, 2)), o.put(tl), o.put(br);
    o.reg(reg::kGrasModeCntl, kGrasModeCntlSysmem);
    constexpr uint32_t kWindowOffsets[] = {kRbWindowOffset, kRbResolveWindowOffset, kSpWindowOffset, kTpl1WindowOffset,
                                           kTpl1A2dWindowOffset};
    for (uint32_t r : kWindowOffsets) o.reg(r, xy(0, 0));
    // Rendering pass without bins; LRZ is not used, so no LRZ feedback
    o.reg(kGrasScBinCntl, 0), o.reg(kRbCntl, 0), o.reg(kVfdRenderMode, 0), o.reg(kRbResolveCntl3, 0);
    o.reg(kRbBufferCntl, kBufferCntlAllSysmem);
    o.reg(kGrasLrzCbCntl, 0);
    o.reg(kVpcSoOverride, 0);
    o.reg(kRbClearTarget, 0); // CLEAR_MODE_SYSMEM
    o.pkt(pm4::kSetMarker, 1), o.put(pm4::kRmDirectRender);
    o.pkt(pm4::kSkipIb2EnableGlobal, 1), o.put(0);
    o.pkt(pm4::kSkipIb2EnableLocal, 1), o.put(1);
    o.pkt(pm4::kSetVisibilityOverride, 1), o.put(1);

    uint32_t layers = kMaxLayers;
    if (!emit_zs(o, fb, layers) || !emit_mrt(o, fb, layers)) {
        ib.resize(start);
        return false;
    }
    o.reg(kGrasClArraySize, layers == kMaxLayers ? 0 : layers - 1);
    emit_msaa(o, fb.samples);

    emit_ccu(o, chip);
    o.reg(kRbRenderCntl, 0); // tiled raster order, left to right, top to bottom
    o.reg(kGrasSuRenderCntl, 0);
    if (!o.ok) ib.resize(start);
    return o.ok;
}

void end_sysmem(pm4::Writer& o) {
    o.event(pm4::kCcuCleanColor), o.event(pm4::kCcuCleanDepth);
    o.event(pm4::kCacheClean);
    o.pkt(pm4::kWaitForIdle, 0);
}

} // namespace fb::adreno::rt
