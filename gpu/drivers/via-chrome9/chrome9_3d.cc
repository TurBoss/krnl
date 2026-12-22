// VIA Chrome9 HD (VX900): 3D pipeline state emission, textures, blend/depth/stencil, pipe_clear, draw_tris
// Ported from René Rebe's Linux DRM Chrome9 driver (chrome9_engine.c).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/via-chrome9/chrome9_internal.h"

namespace fb::chrome9 {

namespace {

uint32_t f2u(float f) {
    uint32_t u = 0;
    __builtin_memcpy(&u, &f, 4u);
    return u;
}

uint32_t clamp_u8(float v) {
    if (v <= 0.0f) return 0u;
    if (v >= 1.0f) return 255u;
    return static_cast<uint32_t>(v * 255.0f + 0.5f);
}

uint32_t clamp_u10(float v) {
    if (v <= 0.0f) return 0u;
    if (v >= 1.0f) return 0x400u;
    return static_cast<uint32_t>(v * 1024.0f + 0.5f);
}

uint32_t ilog2_u32(uint32_t v) {
    uint32_t r = 0u;
    while (v > 1u) { v >>= 1; ++r; }
    return r;
}

bool is_pow2(uint32_t v) {
    return v != 0u && (v & (v - 1u)) == 0u;
}

// Chrome9 compare codes (0..7: NEVER, LESS, EQUAL, LEQUAL, GREATER, NOTEQUAL, GEQUAL, ALWAYS)
uint32_t encode_compare(abi::PipeCompare c) {
    switch (c) {
        case abi::PipeCompare::kNever:        return 0u;
        case abi::PipeCompare::kLess:         return 1u;
        case abi::PipeCompare::kEqual:        return 2u;
        case abi::PipeCompare::kLessEqual:    return 3u;
        case abi::PipeCompare::kGreater:      return 4u;
        case abi::PipeCompare::kNotEqual:     return 5u;
        case abi::PipeCompare::kGreaterEqual: return 6u;
        case abi::PipeCompare::kAlways:       return 7u;
        default:                              return 7u;
    }
}

uint32_t encode_stencil_op(abi::PipeStencilOp op) {
    switch (op) {
        case abi::PipeStencilOp::kKeep:     return 0u;
        case abi::PipeStencilOp::kZero:     return 1u;
        case abi::PipeStencilOp::kReplace:  return 2u;
        case abi::PipeStencilOp::kIncrSat:  return 3u;
        case abi::PipeStencilOp::kDecrSat:  return 4u;
        case abi::PipeStencilOp::kInvert:   return 5u;
        case abi::PipeStencilOp::kIncrWrap: return 6u;
        case abi::PipeStencilOp::kDecrWrap: return 7u;
        default:                            return 0u;
    }
}

// Hardware-verified Chrome9 blend factor codes (chrome9_engine.c:chrome9_blend_factor_code)
uint32_t blend_factor_code(abi::PipeBlendFactor f, bool alpha) {
    switch (f) {
        case abi::PipeBlendFactor::kZero:                 return alpha ? 0x09u : 0x05u;
        case abi::PipeBlendFactor::kOne:                  return alpha ? 0x19u : 0x15u;
        case abi::PipeBlendFactor::kSrcAlpha:             return alpha ? 0x01u : 0x02u;
        case abi::PipeBlendFactor::kOneMinusSrcAlpha:     return alpha ? 0x11u : 0x12u;
        case abi::PipeBlendFactor::kSrcColor:             return alpha ? 0x01u : 0x00u;
        case abi::PipeBlendFactor::kOneMinusSrcColor:     return alpha ? 0x11u : 0x10u;
        case abi::PipeBlendFactor::kDstAlpha:             return alpha ? 0x02u : 0x03u;
        case abi::PipeBlendFactor::kOneMinusDstAlpha:     return alpha ? 0x12u : 0x13u;
        case abi::PipeBlendFactor::kDstColor:             return alpha ? 0x02u : 0x01u;
        case abi::PipeBlendFactor::kOneMinusDstColor:     return alpha ? 0x12u : 0x11u;
        case abi::PipeBlendFactor::kSrcAlphaSaturate:     return alpha ? 0x19u : 0x08u;
        case abi::PipeBlendFactor::kConstColor:
        case abi::PipeBlendFactor::kConstAlpha:           return alpha ? 0x09u : 0x05u;
        case abi::PipeBlendFactor::kOneMinusConstColor:
        case abi::PipeBlendFactor::kOneMinusConstAlpha:   return alpha ? 0x19u : 0x15u;
        default:                                          return alpha ? 0x19u : 0x15u;
    }
}

void lower_blend_lane(abi::PipeBlendEq eq, abi::PipeBlendFactor sf, abi::PipeBlendFactor df,
                      bool alpha, uint32_t& a, uint32_t& b, abi::PipeBlendFactor out_f[2]) {
    uint32_t src = alpha ? 1u : 0u;
    uint32_t dst = alpha ? 2u : 1u;
    uint32_t op = 0u;
    if (eq == abi::PipeBlendEq::kSubtract) {
        op = 1u;
    } else if (eq == abi::PipeBlendEq::kReverseSubtract) {
        op = 1u;
        const uint32_t ts = src; src = dst; dst = ts;
        const auto tf = sf; sf = df; df = tf;
    } else if (eq == abi::PipeBlendEq::kMin || eq == abi::PipeBlendEq::kMax) {
        op = (eq == abi::PipeBlendEq::kMin) ? 3u : 2u;
        const uint32_t ts = src; src = dst; dst = ts;
        sf = abi::PipeBlendFactor::kOne;
        df = abi::PipeBlendFactor::kOne;
    }
    a = (src << 10) | (blend_factor_code(sf, alpha) << 4);
    b = (op << 14) | (dst << 8) | (blend_factor_code(df, alpha) << 2);
    out_f[0] = sf;
    out_f[1] = df;
}

uint32_t blend_const_lane(abi::PipeBlendFactor f, const uint32_t c10[4], uint32_t c) {
    switch (f) {
        case abi::PipeBlendFactor::kConstColor:
        case abi::PipeBlendFactor::kOneMinusConstColor:
            return c10[c];
        case abi::PipeBlendFactor::kConstAlpha:
        case abi::PipeBlendFactor::kOneMinusConstAlpha:
            return c10[3];
        default:
            return 0u;
    }
}

uint32_t encode_wrap(abi::PipeWrap w) {
    switch (w) {
        case abi::PipeWrap::kClampToBorder:     return 0u;
        case abi::PipeWrap::kClampToEdge:       return 1u;
        case abi::PipeWrap::kRepeat:            return 2u;
        case abi::PipeWrap::kMirroredRepeat:    return 3u;
        case abi::PipeWrap::kMirrorClampToEdge: return 7u;
        default:                                return 2u;
    }
}

uint32_t encode_tex_fmt(abi::PipeFmt fmt) {
    switch (fmt) {
        case abi::PipeFmt::kB8G8R8A8Unorm: return 0x99u;
        case abi::PipeFmt::kB5G6R5Unorm:   return 0x89u;
        case abi::PipeFmt::kB5G5R5A1Unorm: return 0x8Au;
        case abi::PipeFmt::kB4G4R4A4Unorm: return 0x8Bu;
        case abi::PipeFmt::kR8Unorm:       return 0x13u;
        case abi::PipeFmt::kR8G8Unorm:     return 0x15u;
        case abi::PipeFmt::kBc1Unorm:      return 0x29u;
        case abi::PipeFmt::kBc2Unorm:      return 0x2Au;
        case abi::PipeFmt::kBc3Unorm:      return 0x2Bu;
        case abi::PipeFmt::kR32Float:      return 0xF5u;
        default:                           return 0x99u;
    }
}

uint32_t encode_rt_fmt(abi::PipeFmt fmt) {
    switch (fmt) {
        case abi::PipeFmt::kB8G8R8A8Unorm: return 0x99u;
        case abi::PipeFmt::kB5G6R5Unorm:   return 0x89u;
        case abi::PipeFmt::kB5G5R5A1Unorm: return 0x8Au;
        case abi::PipeFmt::kB4G4R4A4Unorm: return 0x8Bu;
        default:                           return 0x99u;
    }
}

// Emit FE config (0xFE020000), ported from chrome9_fragment_fe_config()
void build_fe_config(const PsProgram& prog, uint32_t cfg[10]) {
    constexpr uint32_t kDef[10] = {
        0x00000001u, 0x01002521u, 0x08010100u,
        0x04000000u, 0x05000000u, 0x0D810000u,
        0x09000000u, 0x0A000000u,
        0x02000000u, 0x03000000u,
    };
    __builtin_memcpy(cfg, kDef, sizeof(kDef));
    cfg[0] |= (prog.active_texture_count << 4);
    cfg[2] |= prog.varying_count;
    for (uint32_t i = 0; i < prog.varying_count; ++i) {
        const uint32_t pw = prog.varying_width[i];
        uint32_t cap = prog.texture_count ? 3u : 4u;
        if (prog.varying_alu_width[i] > cap) cap = prog.varying_alu_width[i];
        const uint32_t cw = (pw < cap) ? pw : cap;
        const uint32_t cword  = (i < 3u) ? 1u : (i < 6u) ? 8u : 9u;
        const uint32_t cshift = ((i < 3u) ? i : (i < 6u) ? (i - 3u) : (i - 6u)) * 8u;
        cfg[cword] &= ~(0xFFu << cshift);
        cfg[cword] |= (0x20u | (i << 2) | (cw - 1u)) << cshift;

        uint32_t word = 2u, shift = 8u * (i + 1u);
        if (i >= 2u && i < 5u) { word = 6u; shift = 8u * (i - 2u); }
        else if (i >= 5u)      { word = 7u; shift = 8u * (i - 5u); }
        cfg[word] &= ~(0xFFu << shift);
        cfg[word] |= (pw - 1u) << shift;
    }
}

// Build raster/FVF state (0x00040000), ported from chrome9_fragment_raster_state()
uint32_t build_raster_state(const PsProgram& prog, uint32_t vertex_count, uint32_t raster[40]) {
    constexpr uint32_t kZeroVar[26] = {
        0x00000206u, 0x010000C2u, 0x020041D1u, 0x030052D0u,
        0x04006342u, 0x1200001Fu, 0x61800000u, 0x622081FFu,
        0x20000000u, 0x23004F02u, 0x24000000u, 0x25F6CC00u,
        0x28FFCC00u, 0x40800000u, 0x41400000u, 0x4200493Fu,
        0x43800000u, 0x44400000u, 0x4500493Fu, 0x46800000u,
        0x47400000u, 0x4800003Fu, 0x49000000u, 0x50000000u,
        0x51000000u, 0x52147FFFu,
    };
    static constexpr uint8_t kVarFmt[5]  = {0, 0x02u, 0x42u, 0x82u, 0xC2u};
    static constexpr uint8_t kVarLink[5] = {0, 0x8u,  0xCu,  0xEu,  0xFu};

    if (prog.varying_count == 0u) {
        __builtin_memcpy(raster, kZeroVar, sizeof(kZeroVar));
        raster[10] |= vertex_count;
        return 26u;
    }
    uint32_t stride = 6u;
    for (uint32_t i = 0; i < prog.varying_count; ++i) stride += prog.varying_width[i];
    raster[0] = ((2u + prog.varying_count) << 8) | stride;
    raster[1] = 0x010000C2u;
    raster[2] = 0x020041D1u;
    raster[3] = 0x030052D1u;
    uint32_t off = 6u;
    for (uint32_t i = 0; i < prog.varying_count; ++i) {
        const uint32_t w = prog.varying_width[i];
        raster[4u + i] = ((4u + i) << 24) | (off << 12) | ((3u + i) << 8) | kVarFmt[w];
        off += w;
    }
    uint32_t idx = 4u + prog.varying_count;
    raster[idx++] = 0x12000000u | ((1u << (3u + prog.varying_count)) - 1u);
    raster[idx++] = 0x61800000u | ((prog.varying_count > 4u) ? (4u << 20) : 0u);
    raster[idx++] = 0x620081FFu | ((2u + prog.varying_count) << 20);
    raster[idx++] = 0x20000000u;
    raster[idx++] = 0x23004F02u;
    raster[idx++] = 0x24000000u | vertex_count;

    uint32_t link[4] = {0x25F60000u, 0x26000000u, 0x28FF0000u, 0x29000000u};
    for (uint32_t v = 0; v < prog.varying_count; ++v) {
        const uint32_t pw = prog.varying_width[v];
        uint32_t cap = prog.texture_count ? 3u : 4u;
        if (prog.varying_alu_width[v] > cap) cap = prog.varying_alu_width[v];
        const uint32_t cw = (pw < cap) ? pw : cap;
        const uint32_t sh = 12u - 4u * (v & 3u);
        link[(v < 4u) ? 0u : 1u] |= static_cast<uint32_t>(kVarLink[pw]) << sh;
        link[(v < 4u) ? 2u : 3u] |= static_cast<uint32_t>(kVarLink[cw]) << sh;
    }
    for (uint32_t k = 0; k < 4u; ++k) raster[idx++] = link[k];

    raster[idx++] = 0x40800000u;
    raster[idx++] = 0x41400000u;
    raster[idx++] = 0x4200493Fu;
    raster[idx++] = 0x43800000u;
    raster[idx++] = 0x44400000u;
    raster[idx++] = 0x4500493Fu;
    raster[idx++] = 0x46800000u;
    raster[idx++] = 0x47400000u;
    raster[idx++] = 0x4800003Fu;
    raster[idx++] = 0x49000000u;
    raster[idx++] = 0x50000000u;
    raster[idx++] = 0x51000000u;
    raster[idx++] = 0x52147FFFu;
    return idx;
}

void emit_texture_unit(uint32_t*& p, uint32_t unit, const gpu::pipe::TexBinding& tb) {
    const auto& tv = tb.tex;
    const auto& samp = tb.samp;
    const uint32_t base = static_cast<uint32_t>(tv.mem.vram);
    const uint32_t w = tv.width, h = tv.height;
    const uint32_t log_sz = (ilog2_u32(h ? h : 1u) << 4) | ilog2_u32(w ? w : 1u);
    const bool pot = is_pow2(w) && is_pow2(h);

    uint32_t image[6] = {
        base >> 8,
        0x18001100u, // local SL 2D texture
        0x20000000u | (h << 12) | w,
        0x21000001u,
        0x22000000u | (pot ? (1u << 15) : 0u) | log_sz,
        0x30000000u | (encode_tex_fmt(tv.fmt) << 16),
    };
    emit_h2(p, 0x440u, 0x0000043Cu, (unit << 24) | 0x00020000u, image, 6u);

    const uint32_t mag = (samp.mag == abi::PipeFilter::kLinear) ? 1u : 0u;
    const uint32_t minf = (samp.min == abi::PipeFilter::kLinear) ? 1u : 0u;
    const uint32_t mipf = (samp.mip == abi::PipeMipFilter::kLinear) ? 2u
                        : (samp.mip == abi::PipeMipFilter::kNearest) ? 1u : 0u;
    const uint32_t ws = encode_wrap(samp.wrap[0]);
    const uint32_t wt = encode_wrap(samp.wrap[1]);

    uint32_t sampler[4] = {
        0x30000000u,
        0x31100000u | (mag << 13) | (minf << 10) | (mag << 7) | (minf << 4) | mipf,
        0x32000040u | (wt << 3) | ws,
        0xCCCCCCCCu,
    };
    emit_h2(p, 0x440u, 0x0000043Cu, (unit << 24) | 0x20020000u, sampler, 4u);
}

void emit_3d_tail(Chrome9Dev& d, uint32_t*& p) {
    uint32_t fence_id = 0u;
    (void)emit_fe33(d, p, fence_id);
    const uint32_t sync[2] = {kReg2dSync, 0x00800000u};
    const uint32_t status[4] = {0x1C000000u, 0x1D000000u, 0xCCCCCCCCu, 0xCCCCCCCCu};
    emit_h0(p, sync, 1u);
    emit_h2(p, 0x440u, 0x0000043Cu, 0x00010000u, status, 4u);
    emit_h2(p, 0x420u, 0x0000041Cu, 0x00300000u, nullptr, 0u);
}

} // namespace

void pipe_caps(FbDev*, abi::PipeCaps& caps) {
    caps.level          = static_cast<uint32_t>(abi::PipeLevel::kSm2);
    caps.hw_level       = static_cast<uint32_t>(abi::PipeLevel::kSm2);
    caps.features       = abi::kPipeFeatHw | abi::kPipeFeatFallback | abi::kPipeFeatNpot |
                          abi::kPipeFeatTexCompressed;
    caps.max_tex_size   = 2048u;
    caps.max_fs_units   = kPsMaxTextures;
    caps.max_targets    = 1u;
    caps.max_varyings   = kPsMaxVaryings;
    caps.max_cbuf_vec4s = kPsMaxConsts;
    caps.max_fs_insts   = kPsMaxAlu;
    caps.max_temps      = kPsMaxPhysTemps;
}

bool pipe_clear(FbDev* self, gpu::pipe::State& st, const gpu::pipe::Clear& clear) {
    Chrome9Dev* d = dev_of(self);
    if (!d->ring_ready) return false;

    const uint32_t fb_w = st.color[0].valid() ? st.color[0].width : st.zs.width;
    const uint32_t fb_h = st.color[0].valid() ? st.color[0].height : st.zs.height;
    const uint32_t x = st.scissor_en ? st.scissor.x : 0u;
    const uint32_t y = st.scissor_en ? st.scissor.y : 0u;
    const uint32_t w = st.scissor_en ? st.scissor.w : fb_w;
    const uint32_t h = st.scissor_en ? st.scissor.h : fb_h;
    if (w == 0u || h == 0u) return true;

    if ((clear.mask & abi::kPipeClearColor) != 0u && st.color[0].valid()) {
        const auto& cb = st.color[0];
        const uint32_t col = (clamp_u8(clear.color[3]) << 24) |
                             (clamp_u8(clear.color[0]) << 16) |
                             (clamp_u8(clear.color[1]) << 8) |
                             clamp_u8(clear.color[2]);
        if (!hw_fill_area(self, Area{cb.mem.vram, cb.pitch, x, y}, w, h, 4u, col)) return false;
    }
    if ((clear.mask & (abi::kPipeClearDepth | abi::kPipeClearStencil)) != 0u && st.zs.valid()) {
        const auto& zb = st.zs;
        if (zb.fmt == abi::PipeFmt::kZ24UnormS8Uint) {
            const uint32_t z24 = static_cast<uint32_t>(clear.depth * 16777215.0f + 0.5f) & 0x00FFFFFFu;
            const uint32_t val = (static_cast<uint32_t>(clear.stencil) << 24) | z24;
            if (!hw_fill_area(self, Area{zb.mem.vram, zb.pitch, x, y}, w, h, 4u, val)) return false;
        } else if (zb.fmt == abi::PipeFmt::kZ16Unorm) {
            const uint32_t z16 = static_cast<uint32_t>(clear.depth * 65535.0f + 0.5f) & 0xFFFFu;
            auto* dst = reinterpret_cast<volatile uint16_t*>(d->vram + zb.mem.vram);
            const uint32_t stride = zb.pitch / 2u;
            hw_wait_idle(self);
            for (uint32_t row = y; row < y + h; ++row) {
                for (uint32_t col = x; col < x + w; ++col) {
                    dst[row * stride + col] = abi::cpu_to_le16(static_cast<uint16_t>(z16));
                }
            }
        }
    }
    return true;
}

bool draw_tris(FbDev* self, const gpu::pipe::State& st, const tnl::Batch& batch) {
    Chrome9Dev* d = dev_of(self);
    if (!d->ring_ready || batch.verts < 3u || !st.color[0].valid()) return false;

    const auto& cb = st.color[0];
    if (cb.mem.vram >= d->base.vram_bytes || (cb.mem.vram & 255u) != 0u || (cb.pitch & 31u) != 0u) {
        return false;
    }

    // 1. Select active Pixel Shader (compiled IR shader or fixed-function builder).
    PsProgram ff_ps{};
    const PsProgram* prog = nullptr;
    uint32_t ps_consts[kPsMaxConsts * 4u]{};
    uint32_t tex_units = 0u;

    if (st.fs != nullptr) {
        const auto* sh = reinterpret_cast<const Chrome9Shader*>(st.fs);
        if (!sh->valid) return false;
        prog = &sh->ps;
        tex_units = prog->texture_count;
        __builtin_memcpy(ps_consts, prog->constants, prog->constant_count * 4u * sizeof(uint32_t));
        if (st.cb[1][0].cpu != nullptr) {
            const auto* cbd = reinterpret_cast<const uint32_t*>(st.cb[1][0].cpu);
            const uint32_t cb_vec4s = st.cb[1][0].bytes / 16u;
            for (uint32_t i = 0; i < prog->constant_count; ++i) {
                const uint32_t idx = sh->const_cb0_map[i];
                if (idx != 0xFFu && idx < cb_vec4s) {
                    for (uint32_t c = 0; c < 4u; ++c) ps_consts[i * 4u + c] = cbd[idx * 4u + c];
                }
            }
        }
    } else {
        for (uint32_t u = 0; u < 2u; ++u) {
            if (st.tex[1][u].bound() && st.tex[1][u].tex.width > 0u && st.tex[1][u].tex.height > 0u) {
                tex_units = u + 1u;
            }
        }
        if (!ps_build_fixed(tex_units, st.ff ? &st.ff->unit[0] : nullptr,
                            st.ff ? &st.ff->unit[1] : nullptr, ff_ps)) {
            return false;
        }
        prog = &ff_ps;
        __builtin_memcpy(ps_consts, prog->constants, prog->constant_count * 4u * sizeof(uint32_t));
    }

    const auto& zb = st.zs;
    const auto& bl = st.blend[0];
    const bool depth_active = (st.ds.depth_test || st.ds.depth_write) && zb.valid();
    const bool blend_en = bl.enable;
    const bool alpha_test_en = st.ff && (st.ff->alpha_func != abi::PipeCompare::kAlways);

    // 2. Build destination + blend + alpha test state words.
    uint32_t dst_state[16]{};
    dst_state[0] = 0x50000000u | (static_cast<uint32_t>(cb.mem.vram) >> 8);
    dst_state[1] = 0x51000000u; // local SL memory
    dst_state[2] = 0x52000000u | (encode_rt_fmt(cb.fmt) << 16) | (cb.pitch >> 5);

    const uint32_t c10[4] = {
        clamp_u10(st.blend_color[0]), clamp_u10(st.blend_color[1]),
        clamp_u10(st.blend_color[2]), clamp_u10(st.blend_color[3]),
    };
    uint32_t a00 = 0x00000001u;
    if (blend_en) a00 |= (1u << 4);
    if (alpha_test_en) a00 |= (1u << 20);

    uint32_t cmask = 0u;
    if (bl.color_mask & 1u) cmask |= (1u << 2); // R
    if (bl.color_mask & 2u) cmask |= (1u << 1); // G
    if (bl.color_mask & 4u) cmask |= (1u << 0); // B
    if (bl.color_mask & 8u) cmask |= (1u << 3); // A
    const uint32_t a53 = 0x53010C00u | cmask;

    uint32_t rgb_a = 0, rgb_b = 0, alp_a = 0, alp_b = 0;
    abi::PipeBlendFactor rgb_f[2]{}, alp_f[2]{};
    lower_blend_lane(bl.eq_rgb, bl.src_rgb, bl.dst_rgb, false, rgb_a, rgb_b, rgb_f);
    lower_blend_lane(bl.eq_a, bl.src_a, bl.dst_a, true, alp_a, alp_b, alp_f);
    const uint32_t rgb_clamp = (bl.eq_rgb == abi::PipeBlendEq::kSubtract ||
                                bl.eq_rgb == abi::PipeBlendEq::kReverseSubtract) ? (1u << 16) : 0u;
    const uint32_t alp_clamp = (bl.eq_a == abi::PipeBlendEq::kSubtract ||
                                bl.eq_a == abi::PipeBlendEq::kReverseSubtract) ? (1u << 16) : 0u;

    for (uint32_t i = 0; i < 8u; ++i) dst_state[3u + i] = (0x38u + i) << 24;
    for (uint32_t i = 0; i < 2u; ++i) {
        dst_state[3u + 1u + 3u * i] |= blend_const_lane(rgb_f[i], c10, 0u) << 12;
        dst_state[3u + 2u + 3u * i] |= (blend_const_lane(rgb_f[i], c10, 1u) << 12) |
                                        blend_const_lane(rgb_f[i], c10, 2u);
        dst_state[3u + 6u + i]      |= blend_const_lane(alp_f[i], c10, 3u);
    }
    dst_state[11] = 0x34000000u | rgb_clamp | rgb_a;
    dst_state[12] = 0x35000000u | rgb_b;
    dst_state[13] = 0x36000000u | alp_clamp | alp_a;
    dst_state[14] = 0x37000000u | alp_b;

    uint32_t aref = alpha_test_en ? clamp_u8(st.ff->alpha_ref) : 0u;
    aref = (aref == 255u) ? 0x400u : ((aref << 2) | (aref >> 6));
    const uint32_t afunc = alpha_test_en ? encode_compare(st.ff->alpha_func) : 7u;
    const uint32_t a33 = 0x33000000u | (afunc << 12) | aref;
    dst_state[15] = a33;

    // 3. Build common state (depth, stencil, Z clip).
    uint32_t common[32]{};
    common[0] = 0x860000FFu;
    common[1] = 0x870000FFu;
    common[2] = a53;
    common[3] = a00;
    common[4] = 0x01CE1540u;
    common[5] = 0x88001ED0u;
    common[6] = 0x89000800u;
    uint32_t common_n = 7u;

    if (depth_active) {
        common[4] = 0x01CE1548u | (st.ds.depth_write ? (1u << 2) : 0u);
        common[common_n++] = 0x10000000u | (static_cast<uint32_t>(zb.mem.vram) >> 8);
        common[common_n++] = 0x11000000u | ((zb.pitch >> 5) << 13); // local SL
        const bool d24 = (zb.fmt == abi::PipeFmt::kZ24UnormS8Uint);
        common[common_n++] = d24 ? 0x123E0000u : 0x12380000u;
        const uint32_t dfunc = st.ds.depth_test ? encode_compare(st.ds.depth_func) : 7u;
        common[common_n++] = 0x13000000u | (dfunc << 16) | (prog->depth_output ? (1u << 23) : 0u);
        common[common_n++] = 0x27000000u;
        common[common_n++] = 0x16000000u;
        common[common_n++] = 0x17000000u;
        common[common_n++] = 0x18000000u;
        common[common_n++] = 0x19800000u;
        common[common_n++] = 0x1A800000u;
        common[common_n++] = 0x1B803FBFu;
    }
    common[common_n++] = 0x1E000000u;
    common[common_n++] = 0x1F000000u;
    common[common_n++] = 0x20007FFFu;
    if (depth_active) {
        if (st.ds.stencil) {
            common[4] |= (1u << 4);
            const auto& f0 = st.ds.front;
            const auto& f1 = st.ds.back;
            common[common_n++] = 0x23000000u | (static_cast<uint32_t>(f0.ref) << 16) |
                                 (static_cast<uint32_t>(f0.mask) << 8) | f0.writemask;
            common[common_n++] = 0x24000000u | (encode_compare(f0.func) << 16) |
                                 (encode_stencil_op(f0.fail) << 6) |
                                 (encode_stencil_op(f0.zfail) << 3) | encode_stencil_op(f0.zpass);
            common[common_n++] = 0x25000000u | (static_cast<uint32_t>(f1.ref) << 16) |
                                 (static_cast<uint32_t>(f1.mask) << 8) | f1.writemask;
            common[common_n++] = 0x26000000u | (encode_compare(f1.func) << 16) |
                                 (encode_stencil_op(f1.fail) << 6) |
                                 (encode_stencil_op(f1.zfail) << 3) | encode_stencil_op(f1.zpass);
        } else {
            common[common_n++] = 0x2300FFFFu;
            common[common_n++] = 0x24070000u;
            common[common_n++] = 0x2500FFFFu;
            common[common_n++] = 0x26070000u;
        }
        common[common_n++] = a33;
    }

    // 4. Scissor & clip rectangle.
    uint32_t clip[4] = {
        0x80000000u | cb.height,
        0x81000000u | cb.width,
        0x82000000u | cb.height,
        0x83000000u | cb.width,
    };
    if (st.scissor_en) {
        const uint32_t x0 = st.scissor.x;
        const uint32_t y0 = st.scissor.y;
        const uint32_t x1 = (x0 + st.scissor.w < cb.width) ? (x0 + st.scissor.w) : cb.width;
        const uint32_t y1 = (y0 + st.scissor.h < cb.height) ? (y0 + st.scissor.h) : cb.height;
        clip[2] = 0x82000000u | (y0 << 12) | y1;
        clip[3] = 0x83000000u | (x0 << 12) | x1;
    }

    // 5. Build FE config and passthrough VS program.
    uint32_t fe_cfg[10]{};
    build_fe_config(*prog, fe_cfg);

    constexpr uint32_t kVsPrefix[16] = {
        0x00380150u, 0x00000000u, 0x00000000u, 0x0008010Fu,
        0x0008014Cu, 0x00100150u, 0x00384154u, 0x0004021Fu,
        0x0008414Cu, 0x00000000u, 0x00000000u, 0x0008422Fu,
        0x0008814Cu, 0x00000000u, 0x00000000u, 0x0008423Fu,
    };
    constexpr uint32_t kVsFloatConsts[8] = {
        0x3F800000u, 0x3F800000u, 0x3F800000u, 0x3F800000u,
        0x49400000u, 0x49400000u, 0x00000000u, 0x00000000u,
    };
    constexpr uint32_t kVsIntConsts[4] = {0u, 0u, 0u, 0u};

    uint32_t vs_prog[4u * (4u + kPsMaxVaryings)]{};
    __builtin_memcpy(vs_prog, kVsPrefix, sizeof(kVsPrefix));
    for (uint32_t i = 0; i < prog->varying_count; ++i) {
        uint32_t* rec = vs_prog + 16u + i * 4u;
        rec[0] = 0x0008C14Cu + i * 0x00004000u;
        rec[3] = (0x00080280u + i * 0x10u) | ((1u << prog->varying_width[i]) - 1u);
    }
    const uint32_t vs_ctl[1] = {0x60800000u | (3u + prog->varying_count)};

    // 6. Stream triangles in chunks fitting inside the 64 KiB staging buffer.
    uint32_t vtx_dw = 6u;
    for (uint32_t i = 0; i < prog->varying_count; ++i) vtx_dw += prog->varying_width[i];
    const uint32_t max_verts_chunk = ((kStagingDwords - 1024u) / vtx_dw) / 3u * 3u;
    if (max_verts_chunk < 3u) return false;

    uint32_t v = 0u;
    while (v + 3u <= batch.verts) {
        uint32_t chunk = batch.verts - v;
        chunk -= chunk % 3u;
        if (chunk > max_verts_chunk) chunk = max_verts_chunk;

        uint32_t* p = d->staging;
        const uint32_t pre_sync[2] = {kReg2dSync, 0x00800000u};
        emit_h0(p, pre_sync, 1u);
        emit_h2(p, 0x440u, 0x0000043Cu, 0x00010000u, dst_state, 16u);
        for (uint32_t u = 0; u < tex_units; ++u) {
            emit_texture_unit(p, u, st.tex[1][u]);
        }
        emit_h2(p, 0x440u, 0x0000043Cu, 0x00010000u, common, common_n);
        emit_h2(p, 0x440u, 0x0000043Cu, 0xFE020000u, fe_cfg, 10u);

        uint32_t raster[40]{};
        const uint32_t raster_n = build_raster_state(*prog, chunk, raster);
        emit_h2(p, 0x440u, 0x0000043Cu, 0x00040000u, raster, raster_n);

        if (prog->constant_count > 0u) {
            const uint32_t first = (prog->constant_count < 16u) ? prog->constant_count : 16u;
            emit_h3(p, 0x22030000u, ps_consts, first * 4u);
            if (prog->constant_count > 16u) {
                emit_h3(p, 0x22030080u, ps_consts + 64u, (prog->constant_count - 16u) * 4u);
            }
        }
        emit_h3(p, 0x32030400u, kVsFloatConsts, 8u);
        emit_h2(p, 0x440u, 0x0000043Cu, 0x33030000u, kVsIntConsts, 4u);
        emit_h2(p, 0x440u, 0x0000043Cu, 0x00010000u, clip, 4u);
        emit_h2(p, 0x440u, 0x0000043Cu, 0x31030000u, vs_prog, 4u * (4u + prog->varying_count));
        emit_h2(p, 0x440u, 0x0000043Cu, 0x00040000u, vs_ctl, 1u);

        if (prog->depth_output) {
            const uint32_t misc_z[1] = {0x8A820000u};
            emit_h2(p, 0x440u, 0x0000043Cu, 0x00010000u, misc_z, 1u);
        }
        emit_h2(p, 0x440u, 0x0000043Cu, 0x00010000u, prog->controls, 12u);
        emit_h3(p, 0x20030000u, &prog->alu[0][0], prog->alu_count * 4u);
        if (prog->tau_count > 0u) {
            emit_h3(p, 0x21030000u, prog->tau, prog->tau_count);
        }

        // Counted H3 screen-space vertex stream (prevents 0xFE color bytes being parsed as headers)
        while ((reinterpret_cast<uintptr_t>(p) & 15u) != 0u) *p++ = 0xCC000000u;
        uint32_t* vhdr = p;
        p += 4u;
        for (uint32_t i = 0; i < chunk; ++i) {
            const tnl::Vertex& vx = batch.vertex(v + i);
            *p++ = f2u(vx.x);
            *p++ = f2u(vx.y);
            *p++ = f2u(vx.z);
            *p++ = f2u(vx.rhw);
            *p++ = tnl::color_with_spec(vx);
            *p++ = 0u;
            for (uint32_t u = 0; u < prog->varying_count; ++u) {
                const float* tc = batch.tex(v + i, prog->varying_logical[u]);
                for (uint32_t c = 0; c < prog->varying_width[u]; ++c) {
                    *p++ = f2u(tc ? tc[c] : 0.0f);
                }
            }
        }
        vhdr[0] = 0xFE03043Cu;
        vhdr[1] = static_cast<uint32_t>(p - vhdr - 4u);
        vhdr[2] = 0x00000000u;
        vhdr[3] = 0xCC000000u;

        emit_3d_tail(*d, p);
        if (!submit_segment(*d, p, false)) return false;
        v += chunk;
    }
    return true;
}

} // namespace fb::chrome9
