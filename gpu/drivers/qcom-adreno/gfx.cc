// Adreno 7xx fixed function graphics state: rasterizer, viewports, depth/stencil and blending
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Register fields from a6xx.xml; values as freedreno and turnip program a7xx (fd6_rasterizer.cc, fd6_zsa.cc,
// fd6_blend.cc, tu_pipeline.cc)

#include "drivers/qcom-adreno/gfx.h"

#include "drivers/qcom-adreno/regs.h"

namespace fb::adreno::gfx {

namespace {

using namespace reg;
using abi::PipeBlendEq;
using abi::PipeBlendFactor;

constexpr uint32_t kMaxGuardband = 0x1ff;

uint32_t f32(float v) { return __builtin_bit_cast(uint32_t, v); }
float minf(float a, float b) { return a < b ? a : b; }
float maxf(float a, float b) { return a > b ? a : b; }
float absf(float v) { return v < 0 ? -v : v; }
uint32_t ufixed(float v, float scale, uint32_t max) {
    const float f = v * scale;
    return !(f > 0) ? 0 : f >= float(max) ? max : uint32_t(f);
}
uint32_t clamp_u(int64_t v, int64_t lo, int64_t hi) { return uint32_t(v < lo ? lo : v > hi ? hi : v); }

// adreno_rb_blend_factor
uint32_t factor(PipeBlendFactor f) {
    switch (f) {
        case PipeBlendFactor::kZero: return 0;
        case PipeBlendFactor::kOne: return 1;
        case PipeBlendFactor::kSrcColor: return 4;
        case PipeBlendFactor::kOneMinusSrcColor: return 5;
        case PipeBlendFactor::kSrcAlpha: return 6;
        case PipeBlendFactor::kOneMinusSrcAlpha: return 7;
        case PipeBlendFactor::kDstColor: return 8;
        case PipeBlendFactor::kOneMinusDstColor: return 9;
        case PipeBlendFactor::kDstAlpha: return 10;
        case PipeBlendFactor::kOneMinusDstAlpha: return 11;
        case PipeBlendFactor::kConstColor: return 12;
        case PipeBlendFactor::kOneMinusConstColor: return 13;
        case PipeBlendFactor::kConstAlpha: return 14;
        case PipeBlendFactor::kOneMinusConstAlpha: return 15;
        case PipeBlendFactor::kSrcAlphaSaturate: return 16;
        case PipeBlendFactor::kSrc1Color: return 20;
        case PipeBlendFactor::kOneMinusSrc1Color: return 21;
        case PipeBlendFactor::kSrc1Alpha: return 22;
        case PipeBlendFactor::kOneMinusSrc1Alpha: return 23;
    }
    return 0;
}

// a3xx_rb_blend_opcode
uint32_t blend_op(PipeBlendEq e) {
    switch (e) {
        case PipeBlendEq::kAdd: return 0;
        case PipeBlendEq::kSubtract: return 1;
        case PipeBlendEq::kReverseSubtract: return 2;
        case PipeBlendEq::kMin: return 3;
        case PipeBlendEq::kMax: return 4;
    }
    return 0;
}

// a3xx_rop_code numbers the operations with the source and destination bits swapped against GL's order
uint32_t rop(abi::PipeLogicOp op) {
    const uint32_t g = uint32_t(op) & 0xf;
    return (g & 1) << 3 | (g & 2) << 1 | (g & 4) >> 1 | (g & 8) >> 3;
}

// adreno_compare_func and adreno_stencil_op number as the API enums
uint32_t cmp(abi::PipeCompare c) { return uint32_t(c) & 7; }
uint32_t sop(abi::PipeStencilOp s) { return uint32_t(s) & 7; }

uint32_t poly(abi::PipePolyMode m) {
    return m == abi::PipePolyMode::kPoint ? kPolyPoints : m == abi::PipePolyMode::kLine ? kPolyLines : kPolyTriangles;
}

uint32_t scissor_xy(uint32_t x, uint32_t y) { return (x & 0xffff) | y << 16; }

bool emit_raster(pm4::Writer& o, const gpu::pipe::State& st, bool polygons) {
    const gpu::pipe::Raster& rs = st.rs;
    abi::PipePolyMode mode = abi::PipePolyMode::kFill;
    if (polygons && !polygon_mode(rs, mode)) return false;
    const bool clamp = rs.flags & abi::kPipeRsDepthClamp;
    o.reg(kGrasClCntl, (clamp ? kClZnearClipDisable | kClZfarClipDisable : 0) | kClZClampEnable |
                           (rs.flags & abi::kPipeRsClipHalfZ ? kClZeroGbScaleZ : 0) | kClVpClipCodeIgnore);

    const uint32_t offset_flag = mode == abi::PipePolyMode::kPoint  ? abi::kPipeRsOffsetPoint
                                 : mode == abi::PipePolyMode::kLine ? abi::kPipeRsOffsetLine
                                                                    : abi::kPipeRsOffsetFill;
    const bool cull_front = rs.cull == abi::PipeCull::kFront || rs.cull == abi::PipeCull::kFrontAndBack;
    const bool cull_back = rs.cull == abi::PipeCull::kBack || rs.cull == abi::PipeCull::kFrontAndBack;
    o.reg(kGrasSuCntl, (polygons && cull_front ? kSuCullFront : 0) | (polygons && cull_back ? kSuCullBack : 0) |
                           (rs.flags & abi::kPipeRsFrontCcw ? 0 : kSuFrontCw) |
                           ufixed(rs.line_width / 2, 4, 0x7f) << kSuLineHalfWidthShift |
                           (polygons && (rs.flags & offset_flag) ? kSuPolyOffset : 0) |
                           (rs.flags & abi::kPipeRsMultisample ? kSuLineModeRect : 0));
    // Points from the shader: clamped to [1, 4092] unless they are sprites, smooth or multisampled
    const bool prog = rs.flags & abi::kPipeRsProgPointSize;
    const bool any = rs.flags & (abi::kPipeRsPointSprite | abi::kPipeRsPointSmooth | abi::kPipeRsMultisample);
    const float pmin = prog ? (any ? 0.0f : 1.0f) : rs.point_size, pmax = prog ? 4092.0f : rs.point_size;
    o.reg(kGrasSuPointMinmax, ufixed(pmin, 16, 0xffff) | ufixed(pmax, 16, 0xffff) << 16);
    o.reg(kGrasSuPointSize, ufixed(rs.point_size, 16, 0x7fff));
    o.put(pm4::type4(kGrasSuPolyOffsetScale, 3));
    o.put(f32(rs.offset_factor)), o.put(f32(rs.offset_units)), o.put(f32(rs.offset_clamp));

    const uint32_t pc = (st.ib.index_bytes && st.ib.restart_fits() ? kPcPrimitiveRestart : 0) |
                        (rs.flags & abi::kPipeRsFlatFirst ? 0 : kPcProvokingVtxLast);
    o.reg(kPcCntl, pc), o.reg(kVpcPcCntl, pc);
    const uint32_t pm = poly(mode);
    o.reg(kVpcRastCntl, pm), o.reg(kPcDgenRastCntl, pm), o.reg(kVpcPsRastCntl, pm);
    o.reg(kVpcRastStreamCntl, rs.flags & abi::kPipeRsDiscard ? kRastStreamDiscard : 0);
    return true;
}

bool emit_viewports(pm4::Writer& o, const gpu::pipe::State& st, const Targets& t) {
    const uint32_t n = st.views ? st.views : 1;
    if (n > kMaxViewports) return false;
    const bool half_z = st.rs.flags & abi::kPipeRsClipHalfZ, clamp = st.rs.flags & abi::kPipeRsDepthClamp;
    uint32_t gx = kMaxGuardband, gy = kMaxGuardband;
    for (uint32_t i = 0; i < n; ++i) {
        const gpu::pipe::View v = gpu::pipe::view(st, i);
        const gpu::pipe::Viewport& vp = v.vp;
        const float sx = vp.w / 2, sy = vp.h / 2, ox = vp.x + sx, oy = vp.y + sy;
        const float sz = half_z ? vp.zfar - vp.znear : (vp.zfar - vp.znear) / 2;
        const float oz = half_z ? vp.znear : (vp.zfar + vp.znear) / 2;
        o.put(pm4::type4(kGrasClViewport + i * kGrasClViewportStride, 6));
        o.put(f32(ox)), o.put(f32(sx)), o.put(f32(oy)), o.put(f32(sy)), o.put(f32(oz)), o.put(f32(sz));
        const uint32_t ax = guardband(ox, sx), ay = guardband(oy, sy);
        gx = ax < gx ? ax : gx, gy = ay < gy ? ay : gy;

        // Rasterization stays within the viewport rectangle (at least one pixel) and the user scissor
        const float x0 = minf(vp.x, vp.x + vp.w), x1 = maxf(vp.x, vp.x + vp.w);
        const float y0 = minf(vp.y, vp.y + vp.h), y1 = maxf(vp.y, vp.y + vp.h);
        uint32_t vx0 = clamp_u(int64_t(x0), 0, rt::kMaxSize), vy0 = clamp_u(int64_t(y0), 0, rt::kMaxSize);
        uint32_t vx1 = clamp_u(int64_t(__builtin_ceilf(x1)), 0, rt::kMaxSize);
        uint32_t vy1 = clamp_u(int64_t(__builtin_ceilf(y1)), 0, rt::kMaxSize);
        if (vx1 <= vx0) vx1 = vx0 + 1;
        if (vy1 <= vy0) vy1 = vy0 + 1;
        o.put(pm4::type4(kGrasScViewportScissor + 2 * i, 2));
        o.put(scissor_xy(vx0, vy0)), o.put(scissor_xy(vx1 - 1, vy1 - 1));
        uint32_t sx0 = 0, sy0 = 0, sx1 = t.width ? t.width - 1 : 0, sy1 = t.height ? t.height - 1 : 0;
        if (v.scissor_en) {
            const gpu::pipe::Rect& r = v.scissor;
            if (!r.w || !r.h) {
                sx0 = sy0 = 1, sx1 = sy1 = 0; // nothing passes
            } else {
                sx0 = r.x < 0x7fff ? r.x : 0x7fff, sy0 = r.y < 0x7fff ? r.y : 0x7fff;
                const uint64_t ex = uint64_t(r.x) + r.w - 1, ey = uint64_t(r.y) + r.h - 1;
                sx1 = ex < 0x7fff ? uint32_t(ex) : 0x7fff, sy1 = ey < 0x7fff ? uint32_t(ey) : 0x7fff;
            }
        }
        o.put(pm4::type4(kGrasScScreenScissor + 2 * i, 2));
        o.put(scissor_xy(sx0, sy0)), o.put(scissor_xy(sx1, sy1));

        // Depth is always clamped on a7xx: to the depth range with depth clamping, else to [0, 1]
        const float zmin = clamp ? minf(vp.znear, vp.zfar) : 0.0f, zmax = clamp ? maxf(vp.znear, vp.zfar) : 1.0f;
        o.put(pm4::type4(kGrasClViewportZclamp + 2 * i, 2));
        o.put(f32(zmin)), o.put(f32(zmax));
        if (i == 0) o.reg(kRbViewportZclampMin, f32(zmin)), o.reg(kRbViewportZclampMax, f32(zmax));
    }
    o.reg(kGrasClGuardbandClipAdj, gx | gy << 10);
    return true;
}

void emit_depth_stencil(pm4::Writer& o, const gpu::pipe::DepthStencil& ds, const Targets& t) {
    const bool test = t.depth && ds.depth_test, bounds = t.depth && ds.bounds;
    const abi::PipeCompare f = ds.depth_func;
    const bool reads = (test && f != abi::PipeCompare::kNever && f != abi::PipeCompare::kAlways) || bounds;
    o.reg(kRbDepthCntl, (test ? kDepthTest | cmp(f) << kDepthFuncShift : 0) | (test && ds.depth_write ? kDepthWrite : 0) |
                            (t.depth ? kDepthClamp : 0) | (reads ? kDepthRead : 0) | (bounds ? kDepthBounds : 0));
    o.reg(kGrasSuDepthCntl, test ? 1 : 0);
    o.put(pm4::type4(kRbDepthBoundMin, 2));
    o.put(f32(bounds ? ds.zmin : 0.0f)), o.put(f32(bounds ? ds.zmax : 1.0f));

    const bool st = t.stencil && ds.stencil;
    const gpu::pipe::Stencil& fr = ds.front;
    const gpu::pipe::Stencil& bk = ds.back;
    o.reg(kRbStencilCntl, st ? kStencilEnable | kStencilEnableBf | kStencilRead | cmp(fr.func) << 8 | sop(fr.fail) << 11 |
                                   sop(fr.zpass) << 14 | sop(fr.zfail) << 17 | cmp(bk.func) << 20 | sop(bk.fail) << 23 |
                                   sop(bk.zpass) << 26 | sop(bk.zfail) << 29
                             : 0);
    o.reg(kGrasSuStencilCntl, st ? 1 : 0);
    o.put(pm4::type4(kRbStencilRefCntl, 3));
    o.put(uint32_t(fr.ref) | uint32_t(bk.ref) << 8);
    o.put(uint32_t(fr.mask) | uint32_t(bk.mask) << 8);
    o.put(uint32_t(fr.writemask) | uint32_t(bk.writemask) << 8);
    o.reg(kRbAlphaTestCntl, 0);
}

void emit_blend(pm4::Writer& o, const gpu::pipe::State& st, const Targets& t) {
    uint32_t reads = 0, blends = 0;
    const bool dual = st.blend[0].dual_source();
    for (uint32_t i = 0; i < rt::kMaxColor; ++i) {
        const gpu::pipe::Blend& b = st.blend[i];
        const abi::PipeFmt f = t.color[i];
        uint32_t control = 0, bc = 0;
        if (f != abi::PipeFmt::kNone) {
            const uint8_t kind = gpu::pipe::fmt_info(f).kind;
            const bool integer = kind == gpu::pipe::kUint || kind == gpu::pipe::kSint, fp = kind == gpu::pipe::kFloat;
            // GL: no blending into integer targets, logic ops only on normalized and integer ones
            const bool logic = b.logic && !fp;
            const bool blend = b.enable && !integer && !logic;
            control = (b.color_mask & 0xfu) << kMrtComponentShift;
            if (blend) control |= kMrtColorBlend | kMrtAlphaBlend, blends |= 1u << i, reads |= 1u << i;
            if (logic) {
                control |= kMrtRop | rop(b.logic_op) << kMrtRopShift;
                const abi::PipeLogicOp op = b.logic_op;
                if (op != abi::PipeLogicOp::kClear && op != abi::PipeLogicOp::kCopy && op != abi::PipeLogicOp::kCopyInverted &&
                    op != abi::PipeLogicOp::kSet)
                    reads |= 1u << i;
            } else {
                control |= rop(abi::PipeLogicOp::kCopy) << kMrtRopShift;
            }
            // Min and max ignore the factors (GL 4.6 17.3.6.3)
            const bool rgb_mm = b.eq_rgb == PipeBlendEq::kMin || b.eq_rgb == PipeBlendEq::kMax;
            const bool a_mm = b.eq_a == PipeBlendEq::kMin || b.eq_a == PipeBlendEq::kMax;
            bc = (rgb_mm ? 1 : factor(b.src_rgb)) | blend_op(b.eq_rgb) << 5 | (rgb_mm ? 1 : factor(b.dst_rgb)) << 8 |
                 (a_mm ? 1 : factor(b.src_a)) << 16 | blend_op(b.eq_a) << 21 | (a_mm ? 1 : factor(b.dst_a)) << 24;
        }
        o.put(pm4::type4(kRbMrt + i * kRbMrtStride + kRbMrtControl, 2));
        o.put(control), o.put(bc);
    }
    o.reg(kRbDitherCntl, 0);
    const uint32_t common = kBlendIndependent | (dual ? kBlendDualColor : 0) |
                            (st.ms.alpha_to_coverage && t.samples > 1 ? kBlendAlphaToCoverage : 0);
    o.reg(kSpBlendCntl, blends | common);
    o.reg(kRbBlendCntl, reads | common | (st.ms.alpha_to_one && t.samples > 1 ? kBlendAlphaToOne : 0) |
                            (st.ms.mask & 0xffffu) << kBlendSampleMaskShift);
    o.put(pm4::type4(kRbBlendConstant, 4));
    for (uint32_t c = 0; c < 4; ++c) o.put(f32(st.blend_color[c]));
}

} // namespace

bool polygon_mode(const gpu::pipe::Raster& rs, abi::PipePolyMode& mode) {
    if (rs.cull == abi::PipeCull::kBack || rs.poly_front == rs.poly_back) return mode = rs.poly_front, true;
    if (rs.cull == abi::PipeCull::kFront) return mode = rs.poly_back, true;
    if (rs.cull == abi::PipeCull::kFrontAndBack) return mode = abi::PipePolyMode::kFill, true;
    return false;
}

uint32_t guardband(float offset, float scale) {
    const float s = absf(scale);
    if (!(s > 0)) return kMaxGuardband;
    const float adj = minf((offset + 32768.0f) / s, (32767.0f - offset) / s);
    if (!(adj >= 1.0f) || adj > 3.4e38f) return kMaxGuardband;
    // Exponent e with adj in [2^e, 2^(e+1)), rounded down to 6 mantissa bits
    const uint32_t bits = f32(adj);
    const int32_t e = int32_t(bits >> 23 & 0xff) - 127;
    if (e > 7) return kMaxGuardband;
    return uint32_t(e) << 6 | (bits >> 17 & 0x3f);
}

bool emit(pm4::Writer& o, const gpu::pipe::State& st, const Targets& t, bool polygons) {
    if (!emit_raster(o, st, polygons) || !emit_viewports(o, st, t)) return false;
    emit_depth_stencil(o, st.ds, t);
    emit_blend(o, st, t);
    return o.ok;
}

} // namespace fb::adreno::gfx
