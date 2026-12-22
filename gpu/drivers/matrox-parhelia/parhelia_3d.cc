// Matrox Parhelia: WARP microcode loader, 3D state emission, pipe_clear, and draw_tris
// Ported from René Rebe's Linux DRM & Mesa Parhelia drivers (parhelia_warp.c, p3d_state.c).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/matrox-parhelia/parhelia_internal.h"

namespace fb::parhelia {

namespace {

// Open-source assembled WARP microcode (from git-parhelia/driver/gpu/drm/parhelia/parhelia_warp.c).
constexpr uint32_t kWarpPassthrough[] = {
    0x00083E00u, 0x00440000u, 0xB89A2249u,
    0x0800BEBFu, 0x00440215u, 0xBA9A2249u,
    0x08087E00u, 0x00440015u, 0xB89A2249u,
    0x00000200u, 0x00040000u, 0x14C00000u,
    0x00080200u, 0x00440000u, 0x301A21A2u,
};

constexpr uint32_t kWarpTextured[] = {
    0x00083E00u, 0x00440000u, 0xB89A2249u,
    0x08087EBFu, 0x00440215u, 0xB89A2249u,
    0x0078023Fu, 0x00440200u, 0xB01A21A2u,
    0x00000200u, 0x00040000u, 0x14C00000u,
    0x00080200u, 0x00440000u, 0x301A21A2u,
};

constexpr uint32_t kWarpMultitex[] = {
    0x00083E00u, 0x00440000u, 0xB89A2249u,
    0x0800BEBFu, 0x00440215u, 0xBA9A2249u,
    0x08087E00u, 0x00440015u, 0xB89A2249u,
    0x0078023Fu, 0x00440200u, 0xB01A21A2u,
    0x0088024Fu, 0x00440200u, 0xB01A21A2u,
    0x00000200u, 0x00040000u, 0x14C00000u,
    0x00080200u, 0x00440000u, 0x301A21A2u,
};

void upload_warp_prog(ParheliaDev& d, uint32_t addr, const uint32_t* words, size_t count) {
    // WARP instruction store MMIO port: 0x0800 = address, 0x0804/0x0808/0x080C = 96-bit instruction.
    for (size_t i = 0; i + 2 < count; i += 3) {
        w32(d.mmio, 0x0800u, addr + static_cast<uint32_t>(i / 3));
        w32(d.mmio, 0x0804u, words[i + 0]);
        w32(d.mmio, 0x0808u, words[i + 1]);
        w32(d.mmio, 0x080Cu, words[i + 2]);
    }
}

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

uint32_t encode_blend_factor(abi::PipeBlendFactor f, bool alpha_pipe) {
    switch (f) {
        case abi::PipeBlendFactor::kZero:             return 0u;
        case abi::PipeBlendFactor::kOne:              return 1u;
        case abi::PipeBlendFactor::kSrcColor:         return alpha_pipe ? 4u : 2u;
        case abi::PipeBlendFactor::kOneMinusSrcColor: return alpha_pipe ? 5u : 3u;
        case abi::PipeBlendFactor::kSrcAlpha:         return 4u;
        case abi::PipeBlendFactor::kOneMinusSrcAlpha: return 5u;
        case abi::PipeBlendFactor::kDstAlpha:         return 6u;
        case abi::PipeBlendFactor::kOneMinusDstAlpha: return 7u;
        case abi::PipeBlendFactor::kDstColor:         return alpha_pipe ? 6u : 8u;
        case abi::PipeBlendFactor::kOneMinusDstColor: return alpha_pipe ? 7u : 9u;
        case abi::PipeBlendFactor::kSrcAlphaSaturate: return 10u;
        default:                                      return 1u;
    }
}

uint32_t encode_blend_eq(abi::PipeBlendEq op) {
    switch (op) {
        case abi::PipeBlendEq::kAdd:             return 0u;
        case abi::PipeBlendEq::kSubtract:        return 1u;
        case abi::PipeBlendEq::kReverseSubtract: return 2u;
        case abi::PipeBlendEq::kMin:             return 3u;
        case abi::PipeBlendEq::kMax:             return 4u;
        default:                                 return 0u;
    }
}

uint32_t encode_wrap(abi::PipeWrap w) {
    switch (w) {
        case abi::PipeWrap::kRepeat:         return 0u;
        case abi::PipeWrap::kClampToEdge:    return 1u;
        case abi::PipeWrap::kMirroredRepeat: return 4u;
        case abi::PipeWrap::kClampToBorder:  return 7u;
        default:                             return 0u;
    }
}

uint32_t f2u(float f) {
    uint32_t u = 0;
    __builtin_memcpy(&u, &f, sizeof(u));
    return u;
}

} // namespace

bool warp_init(ParheliaDev& d) {
    upload_warp_prog(d, kWarpAddrPassthrough, kWarpPassthrough, sizeof(kWarpPassthrough) / 4u);
    upload_warp_prog(d, kWarpAddrTextured, kWarpTextured, sizeof(kWarpTextured) / 4u);
    upload_warp_prog(d, kWarpAddrMultitex, kWarpMultitex, sizeof(kWarpMultitex) / 4u);
    return true;
}

void pipe_caps(FbDev* self, abi::PipeCaps& caps) {
    auto* d = reinterpret_cast<ParheliaDev*>(self);
    caps.hw_level = static_cast<uint32_t>(abi::PipeLevel::kFixed);
    caps.max_fs_units = d && d->chip ? d->chip->tex_units : 2u;
    caps.max_targets = 1u;
    caps.max_tex_size = 2048u;
}

bool pipe_clear(FbDev* self, gpu::pipe::State& st, const gpu::pipe::Clear& clear) {
    auto* d = reinterpret_cast<ParheliaDev*>(self);
    if (!d || !d->engine_ok || d->hung) return false;

    const uint32_t x = st.scissor_en ? st.scissor.x : 0u;
    const uint32_t y = st.scissor_en ? st.scissor.y : 0u;
    const uint32_t w = st.scissor_en ? st.scissor.w : st.color[0].width;
    const uint32_t h = st.scissor_en ? st.scissor.h : st.color[0].height;
    if (w == 0u || h == 0u) return true;

    if ((clear.mask & abi::kPipeClearColor) != 0u && st.color[0].valid()) {
        auto cl = [](float v) -> uint32_t {
            if (v <= 0.0f) return 0u;
            if (v >= 1.0f) return 255u;
            return static_cast<uint32_t>(v * 255.0f + 0.5f);
        };
        const uint32_t argb = (cl(clear.color[3]) << 24) | (cl(clear.color[0]) << 16) |
                              (cl(clear.color[1]) << 8) | cl(clear.color[2]);
        const uint32_t cpp = (st.color[0].fmt == gpu::pipe::PipeFmt::kB5G6R5Unorm) ? 2u : 4u;
        const uint32_t val = (cpp == 2u)
            ? (((cl(clear.color[0]) >> 3) << 11) | ((cl(clear.color[1]) >> 2) << 5) | (cl(clear.color[2]) >> 3))
            : argb;
        if (!hw_fill_area(self, Area{st.color[0].mem.vram, st.color[0].pitch, x, y}, w, h, cpp, val)) {
            return false;
        }
    }

    if ((clear.mask & (abi::kPipeClearDepth | abi::kPipeClearStencil)) != 0u && st.zs.valid()) {
        const float zd = clear.depth < 0.0f ? 0.0f : (clear.depth > 1.0f ? 1.0f : clear.depth);
        const uint32_t z24 = static_cast<uint32_t>(static_cast<double>(zd) * 16777215.0 + 0.5) & 0xFFFFFFu;
        const uint32_t s8 = static_cast<uint32_t>(clear.stencil & 0xFFu);
        const uint32_t word = (s8 << 24) | z24;
        uint32_t mask = 0u;
        if (clear.mask & abi::kPipeClearDepth)   mask |= 0x00FFFFFFu;
        if (clear.mask & abi::kPipeClearStencil) mask |= 0xFF000000u;

        const uint32_t cfg = surf_cfg(st.zs.pitch / 4u, kFmtS8Z24);
        const Rw rw[11] = {
            {kRSurf0Base,     static_cast<uint32_t>(st.zs.mem.vram)},
            {kRSurf0Base + 4, cfg},
            {kRSurf1Base,     static_cast<uint32_t>(st.zs.mem.vram)},
            {kRSurf1Base + 4, cfg},
            {kRPlanemaskHi,   0xFFFFFFFFu},
            {kRColMask,       mask},
            {kRDwgCtl,        kDwgCtlSolid},
            {kRFcol,          word},
            {kRSrcXy,         0u},
            {kRDstXy,         (y << 16) | (x & 0xFFFFu)},
            {kRLen,           (h << 16) | (w & 0xFFFFu)},
        };
        if (!cs_reglist(*d, rw, 11u) || !cs_submit(*d, false)) return false;
    }
    return true;
}

bool draw_tris(FbDev* self, const gpu::pipe::State& st, const tnl::Batch& batch) {
    auto* d = reinterpret_cast<ParheliaDev*>(self);
    if (!d || !d->engine_ok || !d->warp_ok || d->hung || !d->vtx_cpu) return false;
    if (batch.verts < 3u) return true;
    if (!st.color[0].valid()) return false;

    const uint32_t units = batch.units > 2u ? 2u : batch.units;
    const uint32_t dw_per_vtx = 5u + units * 2u; // x, y, z, rhw, argb [, s0, t0 [, s1, t1]]
    const uint32_t warp_entry = (units == 0u) ? kWarpAddrPassthrough
                              : (units == 1u) ? kWarpAddrTextured
                                              : kWarpAddrMultitex;

    if (!cs_begin(*d)) return false;

    // 1. Emit render target, depth, blend, alpha, scissor, and combiner state.
    const auto& bl = st.blend[0];
    const uint32_t color_cpp = (st.color[0].fmt == gpu::pipe::PipeFmt::kB5G6R5Unorm) ? 2u : 4u;
    const uint32_t color_fmt = (color_cpp == 2u) ? kFmtRgb565 : kFmtArgb8888;
    const uint32_t col_mask =
        ((bl.color_mask & 1u) ? 0x00FF0000u : 0u) |
        ((bl.color_mask & 2u) ? 0x0000FF00u : 0u) |
        ((bl.color_mask & 4u) ? 0x000000FFu : 0u) |
        ((bl.color_mask & 8u) ? 0xFF000000u : 0u);

    uint32_t blend_reg = 0u;
    if (bl.enable) {
        const uint32_t eq = encode_blend_eq(bl.eq_rgb);
        blend_reg = 1u |
                    (encode_blend_factor(bl.src_rgb, false) << 1) |
                    (encode_blend_factor(bl.dst_rgb, false) << 5) |
                    (encode_blend_factor(bl.src_a, true) << 9) |
                    (encode_blend_factor(bl.dst_a, true) << 13) |
                    (eq << 17) | (eq << 20);
    }

    const uint32_t zfunc_reg = (st.ds.depth_test ? 1u : 0u) |
                               (encode_compare(st.ds.depth_func) << 1) |
                               (8u << 17);
    const uint32_t zwrite_reg = st.ds.depth_write ? (1u << 8) : 0u;
    const uint32_t alpha_reg = 0u;

    const uint32_t sc_x0 = st.scissor_en ? st.scissor.x : 0u;
    const uint32_t sc_y0 = st.scissor_en ? st.scissor.y : 0u;
    const uint32_t sc_x1 = st.scissor_en ? (st.scissor.x + st.scissor.w) : st.color[0].width;
    const uint32_t sc_y1 = st.scissor_en ? (st.scissor.y + st.scissor.h) : st.color[0].height;

    Rw state_rw[24];
    size_t n = 0;
    state_rw[n++] = {kRSurf0Base,     static_cast<uint32_t>(st.color[0].mem.vram)};
    state_rw[n++] = {kRSurf0Base + 4, surf_cfg(st.color[0].pitch / color_cpp, color_fmt)};
    if (st.zs.valid()) {
        state_rw[n++] = {kRSurf1Base,     static_cast<uint32_t>(st.zs.mem.vram)};
        state_rw[n++] = {kRSurf1Base + 4, surf_cfg(st.zs.pitch / 4u, kFmtS8Z24)};
    }
    state_rw[n++] = {kRColMask,       col_mask};
    state_rw[n++] = {kRZFunc,         zfunc_reg};
    state_rw[n++] = {kRZWrite,        zwrite_reg};
    state_rw[n++] = {kRAlphaTest,     alpha_reg};
    state_rw[n++] = {kRBlend,         blend_reg};
    state_rw[n++] = {kRScissorMin,    (sc_y0 << 16) | (sc_x0 & 0xFFFFu)};
    state_rw[n++] = {kRScissorMax,    (sc_y1 << 16) | (sc_x1 & 0xFFFFu)};
    state_rw[n++] = {kRStride0,       dw_per_vtx};
    state_rw[n++] = {kRAttrPresent,   units == 0u ? 0x003u : (units == 1u ? 0x103u : 0x303u)};
    state_rw[n++] = {kRPipeCtl,       0x02000000u}; // triangles
    state_rw[n++] = {kRDwgCtl,        kDwgCtlTri3d};
    if (!cs_reglist(*d, state_rw, n)) return false;

    // 2. Bind active texture units (0..units-1).
    for (uint32_t u = 0; u < units; ++u) {
        const auto& tb = st.tex[1][u];
        if (!tb.bound() || tb.tex.width == 0u || tb.tex.height == 0u) continue;
        const auto& tex = tb.tex;
        const auto& smp = tb.samp;
        const uint32_t minf = (smp.min == abi::PipeFilter::kLinear) ? 2u : 0u;
        const uint32_t magf = (smp.mag == abi::PipeFilter::kLinear) ? 2u : 0u;
        const uint32_t filt = 0x01C01000u | minf | (magf << 3);
        const uint32_t wrap = 0xF0000000u | encode_wrap(smp.wrap[0]) | (encode_wrap(smp.wrap[1]) << 3);
        const uint32_t t_fmt = (tex.fmt == gpu::pipe::PipeFmt::kB5G6R5Unorm) ? kFmtRgb565 : kFmtArgb8888;
        const Rw tex_rw[6] = {
            {kRTexEnable + u * 4u, 1u << u},
            {kRTexFilter,          filt},
            {kRTexWrap,            wrap},
            {kRTexSurfBase,        static_cast<uint32_t>(tex.mem.vram)},
            {kRTexSurfW,           (tex.width & 0xFFFFu) | (t_fmt << 24)},
            {kRTexSurfH,           (tex.height & 0xFFFFu) | (1u << 16)},
        };
        if (!cs_reglist(*d, tex_rw, 6u)) return false;
    }

    // 3. Bind WARP vertex program.
    const Rw bind_rw[6] = {
        {kRStrobe,     0u},
        {kP3dBreak,    0u},
        {kRWarpMode,   kWarpModeTri},
        {kRWarpMode,   kWarpModeTri},
        {kRWarpEntry,  warp_entry},
        {kRWarpEntry2, warp_entry},
    };
    if (!cs_reglist(*d, bind_rw, 6u)) return false;

    // 4. Pack vertices into DMA vertex buffer and emit 0x97 draw packets.
    // Parhelia erratum: never emit an exact 9-vertex packet (split into 6 + 3).
    const uint32_t max_verts_buf = (kVtxBytes / 4u) / dw_per_vtx;
    uint32_t v = 0;
    while (v + 3u <= batch.verts) {
        uint32_t chunk = batch.verts - v;
        chunk -= chunk % 3u;
        if (chunk > 24u) chunk = 24u; // Vendor 8-triangle cadence
        if (chunk == 9u) chunk = 6u;  // Avoid Parhelia 9-vertex hardware erratum
        if (d->vtx_len + chunk * dw_per_vtx > max_verts_buf * dw_per_vtx) {
            if (!cs_submit(*d, true) || !cs_begin(*d)) return false;
        }
        const uint32_t vstart_dw = d->vtx_len;
        uint32_t* out = d->vtx_cpu + vstart_dw;
        for (uint32_t i = 0; i < chunk; ++i) {
            const tnl::Vertex& vx = batch.vertex(v + i);
            *out++ = abi::cpu_to_le32(f2u(vx.x));
            *out++ = abi::cpu_to_le32(f2u(vx.y));
            *out++ = abi::cpu_to_le32(f2u(vx.z));
            *out++ = abi::cpu_to_le32(f2u(vx.rhw));
            *out++ = abi::cpu_to_le32(tnl::color_with_spec(vx));
            for (uint32_t u = 0; u < units; ++u) {
                const float* tc = batch.tex(v + i, u);
                *out++ = abi::cpu_to_le32(f2u(tc[0]));
                *out++ = abi::cpu_to_le32(f2u(tc[1]));
            }
        }
        d->vtx_len += chunk * dw_per_vtx;
        const uint32_t bus_start = d->vtx_bus + vstart_dw * 4u;
        const uint32_t bus_end   = d->vtx_bus + d->vtx_len * 4u;
        if (!cs_draw_vtx(*d, dw_per_vtx, bus_start, bus_end)) return false;
        v += chunk;
    }

    return cs_submit(*d, false);
}

} // namespace fb::parhelia
