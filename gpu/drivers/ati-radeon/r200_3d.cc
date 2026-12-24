// ati-radeon: PipeLevel::kFixed on the R200 family, triangles of the shared T&L layer in window coordinates past the TCL
// engine; textures, blits and depth layout are those of radeon_3d.cc
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "radeon_internal.h"

namespace fb::radeon {

namespace R = r200;

// Sends what the card does not have yet; the caller has reserved kR200StateDwords
void r200_pipe_state(RadeonDev* r, const R200Draw& d) {
    const R::Regs& to = d.regs;
    R::Regs& has = r->r200_regs;
    // a new target: the old one may be a texture now
    const bool all = !r->pipe_valid || has.v[R::kRbColorOffset] != to.v[R::kRbColorOffset] || has.v[R::kRbDepthOffset] != to.v[R::kRbDepthOffset];
    if (all) radeon_sync_engines(r);
    for (uint32_t i = 0; i < R::kStateRegs; ++i)
        if (all || has.v[i] != to.v[i]) radeon_emit_reg(r, R::reg_addr(i), to.v[i]);
    has = to, r->pipe_valid = true;
    if (!(to.v[R::kReCntl] & R::kReStipple)) return;
    if (r->pipe_stipple_valid && !__builtin_memcmp(r->pipe_stipple, d.stipple, sizeof(d.stipple))) return;
    radeon_emit_reg(r, kRegReStippleAddr, 0u);
    for (uint32_t i = 0; i < 32u; ++i) radeon_emit_reg(r, kRegReStippleData, r->pipe_stipple[i] = d.stipple[i]);
    r->pipe_stipple_valid = true;
}

namespace {

void r200_base_regs(const RadeonDev* r, const pipe::Rect& clip, R::Regs& g) {
    g[R::kReCntl] = R::kReScissor | R::kRePerspective, g[R::kRbCntl] = R::kRbPlaneMaskEn, g[R::kSeCntl] = R::kSeValue;
    g[R::kVapCntlStatus] = r->chipset == RadeonChipset::kRs300 ? R::kVapTclBypass : 0u; // no TCL engine on the IGP
    g[R::kVapCntl] = R::kVapValue, g[R::kVteCntl] = R::kVteValue, g[R::kVtxFmt0] = R::kVtxFmt0Value;
    g[R::kReTopLeft] = clip.y << 16 | clip.x, g[R::kReWidthHeight] = (clip.y + clip.h - 1u) << 16 | (clip.x + clip.w - 1u);
    g[R::kReMisc] = 1u << 16; // the leftmost pixel of the stipple is the top bit
    g[R::kTamDebug3] = r->chipset == RadeonChipset::kR200 ? 6u : 0u; // the texture cache LRU hang of the first chip (Mesa)
    g[R::kRbBlendCntl] = g[R::kRbCBlend] = g[R::kRbABlend] = R::kBlendDefault, g[R::kRbRopCntl] = 12u << 8;
    g[R::kPpFogColor] = R::kFogSpecAlpha;
}

// Addresses of the targets; without a colour buffer the depth buffer is in its place, with no planes to write
bool r200_target_regs(const RadeonDev* r, const pipe::Surface& color, const pipe::Surface& zs, R::Regs& g) {
    uint32_t off = 0, pitch = 0, cpp = 4;
    bool tiled;
    if (zs.valid()) {
        if (!radeon_surface(r, zs, off, pitch, tiled)) return pipe_decline(r->base, "draw: depth buffer", zs.width);
        cpp = pipe::fmt_info(zs.fmt).bytes;
        g[R::kRbDepthOffset] = r->mc_fb_base + off, g[R::kRbDepthPitch] = pitch / cpp;
    }
    uint32_t format = R::color_format(cpp == 2u ? PipeFmt::kB5G6R5Unorm : PipeFmt::kB8G8R8A8Unorm);
    if (color.valid()) {
        if (!radeon_surface(r, color, off, pitch, tiled)) return pipe_decline(r->base, "draw: colour buffer", color.width);
        format = R::color_format(color.fmt), cpp = pipe::fmt_info(color.fmt).bytes;
        if (!format) return pipe_decline(r->base, "draw: colour format", static_cast<uint32_t>(color.fmt));
    }
    g[R::kRbCntl] |= format | (cpp == 2u ? R::kRbRound : 0u);
    g[R::kRbColorOffset] = r->mc_fb_base + off, g[R::kRbColorPitch] = pitch / cpp;
    return true;
}

// A clear colour in the bits of a target, twice for 16-bit ones
uint32_t r200_clear_pixel(PipeFmt f, const float* c) {
    auto q = [c](uint32_t i, float max) { return static_cast<uint32_t>(fm::iround(fm::clamp(c[i], 0.0f, 1.0f) * max)); };
    uint32_t p;
    switch (f) {
    case PipeFmt::kB5G6R5Unorm: p = q(0, 31.0f) << 11 | q(1, 63.0f) << 5 | q(2, 31.0f); break;
    case PipeFmt::kB5G5R5A1Unorm: p = q(3, 1.0f) << 15 | q(0, 31.0f) << 10 | q(1, 31.0f) << 5 | q(2, 31.0f); break;
    case PipeFmt::kB4G4R4A4Unorm: p = q(3, 15.0f) << 12 | q(0, 15.0f) << 8 | q(1, 15.0f) << 4 | q(2, 15.0f); break;
    default: return pack_constant(c);
    }
    return p | p << 16;
}

bool r200_pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& c) {
    auto* r = reinterpret_cast<RadeonDev*>(self);
    const bool all = c.mask & abi::kPipeClearNoMasks;
    pipe::Rect to;
    if (const pipe::Surface& s = st.color[0]; (c.mask & abi::kPipeClearColor) && st.ncolor && s.valid()) {
        uint32_t off, pitch;
        bool tiled;
        if (!radeon_surface(r, s, off, pitch, tiled)) return pipe_decline(*self, "clear: colour buffer", s.width);
        if (clip_rect(st, s.width, s.height, to))
            radeon_fill(r, off, pitch, pipe::fmt_info(s.fmt).bytes, to, r200_clear_pixel(s.fmt, c.color), plane_mask(s.fmt, all ? 15u : st.blend[0].color_mask));
    }
    const pipe::Surface& zs = st.zs;
    if (!(c.mask & (abi::kPipeClearDepth | abi::kPipeClearStencil)) || !zs.valid()) return true;
    // Depth and stencil as a rectangle of the 3D engine, which knows the tiles
    const bool z = (c.mask & abi::kPipeClearDepth) && (all || st.ds.depth_write), z24 = zs.fmt == PipeFmt::kZ24UnormS8Uint;
    const uint32_t planes = z24 && (c.mask & abi::kPipeClearStencil) ? (all ? 255u : st.ds.front.writemask) : 0u;
    R200Draw d;
    if (!clip_rect(st, zs.width, zs.height, to) || (!z && !planes)) return true;
    r200_base_regs(r, to, d.regs);
    if (!r200_target_regs(r, {}, zs, d.regs)) return false;
    d.regs[R::kPpMisc] = kCmpAlways << 8;
    d.regs[R::kRbCntl] |= (z ? R::kRbZ : 0u) | (planes ? R::kRbStencil : 0u);
    d.regs[R::kRbZsCntl] = (z24 ? kZs24 : 0u) | kCmpAlways << 4 | kCmpAlways << 12 | (planes ? 0x222u << 16 : 0u) | (z ? kZsZWrite : 0u);
    d.regs[R::kRbStencilRef] = c.stencil | 255u << 16 | planes << 24;
    R::combiner_regs(self, st, 0, d.regs);
    const float x[2] = {static_cast<float>(to.x), static_cast<float>(to.x + to.w)}, y[2] = {static_cast<float>(to.y), static_cast<float>(to.y + to.h)};
    r200_pipe_tris(r, d, 6, [&](uint32_t i, auto& put) {
        const uint32_t corner = i < 3u ? i : i - 2u; // 0 1 2, 1 2 3
        put(fm::bits(x[corner & 1u])), put(fm::bits(y[corner >> 1])), put(fm::bits(fm::clamp(c.depth, 0.0f, 1.0f)));
        put(fm::bits(1.0f)), put(0u), put(0xff000000u);
    });
    return true;
}

// False: nothing to draw, or with `failed` set nothing the hardware can do. coords: components of each unit, 3 bits each.
bool r200_prepare(RadeonDev* r, const pipe::State& st, const tnl::Batch& b, R200Draw& d, uint32_t& units, uint32_t& coords, bool& failed) {
    const FbDev* dev = &r->base;
    const pipe::Surface &zs = st.zs, none{}, &color = st.ncolor ? st.color[0] : none;
    failed = true;
    if (!color.valid() && !zs.valid()) return pipe_decline(*dev, "draw: no target");
    uint32_t w = R::kMaxDim, h = R::kMaxDim;
    if (color.valid()) w = color.width, h = color.height;
    if (zs.valid()) w = w < zs.width ? w : zs.width, h = h < zs.height ? h : zs.height;
    pipe::Rect clip;
    if (!clip_rect(st, w, h, clip)) return failed = false;
    r200_base_regs(r, clip, d.regs);
    if (!r200_target_regs(r, color, zs, d.regs)) return false;
    failed = false;

    units = tnl::tex_units(st);
    if (units >> R::kUnits) note(dev, "another texture unit"), units &= (1u << R::kUnits) - 1u;
    coords = 0;
    for (uint32_t u = 0; u < R::kUnits; ++u) {
        if (!(units >> u & 1u)) continue;
        const pipe::TexBinding& tb = st.tex[1][u];
        if (!R::texture_ok(tb.tex)) {
            note(dev, "texture of this size or format"), units &= ~(1u << u);
            continue;
        }
        R::texture_regs(dev, tb, u, r->mc_fb_base, d.regs);
        const bool cube = tb.tex.target == PipeTexTarget::kCube;
        bool q = false;
        for (uint32_t i = 0; i < b.verts && !q && !cube && u < b.units; ++i) q = b.tex(i, u)[3] != 1.0f;
        const uint32_t n = cube ? 3u : q ? 4u : 2u; // s, t, r of a cube map; q the fourth one of the others
        if (cube) d.regs[R::kReCntl] |= R::re_stq_d3d(u);
        d.regs[R::kVtxFmt1] |= R::vtx_coords(u, n), d.vtx_dwords += n, coords |= n << (3u * u);
    }
    R::combiner_regs(dev, st, units, d.regs);
    // The first chip hangs with only unit 0 sampling levels: unit 1 on as well, without lookups (Mesa)
    if (r->chipset == RadeonChipset::kR200 && (d.regs[R::kPpCntl] & 0x3f0u) == R::kPpTex0 && (d.regs.unit(0, R::kTxFilter) >> 1 & 15u) > 1u) {
        d.regs[R::kPpCntl] |= R::kPpTex0 << 1;
        d.regs.unit(1, R::kTxFormat) = 1u << 24 | R::kTxLookupDisable, d.regs.unit(1, R::kTxOffset) = d.regs.unit(0, R::kTxOffset);
    }
    R::fragment_regs(dev, st, d.regs);
    if (b.fill && (st.rs.flags & abi::kPipeRsPolyStipple)) d.regs[R::kReCntl] |= R::kReStipple, stipple_rows(st, h, d.stipple);
    return true;
}

bool r200_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    auto* r = reinterpret_cast<RadeonDev*>(self);
    R200Draw d;
    uint32_t units, coords;
    bool failed;
    if (!r200_prepare(r, st, b, d, units, coords, failed)) return !failed;
    r200_pipe_tris(r, d, b.verts, [&](uint32_t i, auto& put) {
        const tnl::Vertex& v = b.vertex(i);
        put(fm::bits(v.x)), put(fm::bits(v.y)), put(fm::bits(v.z)), put(fm::bits(v.rhw)), put(R::rgba(v.argb)), put(R::rgba(v.spec));
        for (uint32_t u = 0; u < R::kUnits; ++u) {
            static constexpr float kNone[4] = {0.0f, 0.0f, 0.0f, 1.0f}; // a unit the batch has no coordinates for
            const uint32_t n = coords >> (3u * u) & 7u;
            const float* t = u < b.units ? b.tex(i, u) : kNone;
            for (uint32_t k = 0; k < n; ++k) put(fm::bits(t[k]));
        }
    });
    return true;
}

void r200_pipe_caps(FbDev*, abi::PipeCaps& c) {
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed);
    c.features = abi::kPipeFeatHw | abi::kPipeFeatTexCube | abi::kPipeFeatCubeFaces | abi::kPipeFeatTexCompressed;
    c.max_tex_size = c.max_cube_size = R::kMaxDim, c.max_fs_units = R::kUnits, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(64.0f), c.max_aniso = 16;
    c.env_ops = 0xff;
    c.blend_src = 0x7fff, c.blend_dst = 0x3fff; // the factors blend_cntl() has
    c.blend_eqs = 0x1f;
    c.stencil_ops = 0xff;
    c.tex_wraps = 0x3f;
    c.fixed_flags = abi::kPipeFixedCrossbar | abi::kPipeFixedSepAlpha | abi::kPipeFixedLogicOp | abi::kPipeFixedPolyStipple | abi::kPipeFixedColorMask |
                    abi::kPipeFixedRect;
    c.target_align = 32; // narrower render targets do not work (Mesa r200_blit.c)
}

uint32_t r200_pipe_fmt_caps(FbDev*, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    if (R::sampled_fmt(f)) c |= abi::kFmtCapFilter | (pipe::fmt_texture_by_caps(f) ? abi::kFmtCapTexture : 0u);
    if (R::color_format(f)) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    return f == PipeFmt::kZ16Unorm || f == PipeFmt::kZ24UnormS8Uint ? c | abi::kFmtCapRender : c;
}

// FbDev::fixed_exact: the notes of the translation of st
bool r200_fixed_exact(FbDev* self, const pipe::State& st) {
    return fixed_exact_by_notes(*self, [&] {
        R200Draw d;
        uint32_t units, coords;
        bool failed;
        r200_prepare(reinterpret_cast<RadeonDev*>(self), st, {}, d, units, coords, failed);
    });
}

} // namespace

void r200_init_pipe(FbDev& b) {
    b.pipe_caps = r200_pipe_caps, b.pipe_fmt_caps = r200_pipe_fmt_caps;
    b.pipe_tex_size = radeon_pipe_tex_size, b.pipe_tex_write = radeon_pipe_tex_write, b.pipe_tex_read = radeon_pipe_tex_read;
    b.pipe_zs_size = radeon_pipe_zs_size;
    b.pipe_clear = r200_pipe_clear, b.pipe_blit = radeon_pipe_blit, b.draw_tris = r200_draw_tris;
    b.fixed_exact = r200_fixed_exact, b.cpu_tex_view = radeon_cpu_tex_view;
}

} // namespace fb::radeon
