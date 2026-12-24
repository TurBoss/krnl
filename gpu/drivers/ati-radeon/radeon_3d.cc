// ati-radeon: radeon_3d
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "radeon_internal.h"

namespace fb::radeon {

// --- PipeLevel::kFixed: triangles of the shared T&L layer, clears, textures and blits of the pipe commands ---

bool radeon_tiled_depth(const RadeonDev* r) { return r->chipset != RadeonChipset::kRv100; }
Layout radeon_layout(const RadeonDev* r, const pipe::Texture& t) { return Layout(t, radeon_tiled_depth(r), radeon_is_r200(r->chipset)); }

// First pixel of a surface and its pitch in bytes; `tiled`: a depth buffer in macro tiles
bool radeon_surface(const RadeonDev* r, const pipe::Surface& s, uint32_t& off, uint32_t& pitch, bool& tiled) {
    const pipe::FmtInfo& fi = pipe::fmt_info(s.fmt);
    tiled = fi.kind == pipe::kDepth && radeon_tiled_depth(r);
    off = static_cast<uint32_t>(s.mem.vram), pitch = s.pitch;
    if (!s.pitch) {
        pipe::Texture t;
        t.fmt = s.fmt, t.target = s.target, t.width = s.tex_width, t.height = s.tex_height, t.levels = s.levels;
        const Layout layout = radeon_layout(r, t);
        off += layout.offset(s.level) + s.layer * layout.offset(s.levels), pitch = layout.pitch(s.level);
    } else if (tiled && !s.driver_zs) {
        return false;
    }
    return !(pitch & ((tiled ? radeon_depth_align(r) : 64u) - 1u)) && pitch / fi.bytes >= 32u && s.width <= kMaxDim && s.height <= kMaxDim;
}

// Sends what the card does not have yet; the caller has reserved kStateDwords
void radeon_pipe_state(RadeonDev* r, const RadeonDraw& d) {
    const Regs& to = d.regs;
    Regs& has = r->pipe_regs;
    // a new target: the old one may be a texture now
    const bool all = !r->pipe_valid || has.v[kRbColorOffset] != to.v[kRbColorOffset] || has.v[kRbDepthOffset] != to.v[kRbDepthOffset];
    if (all) radeon_sync_engines(r);
    for (uint32_t i = 0; i < kStateRegs; ++i)
        if (all || has.v[i] != to.v[i]) radeon_emit_reg(r, reg_addr(i), to.v[i]);
    has = to, r->pipe_valid = true;
    if (!(to.v[kPpCntl] & kPpStipple)) return;
    if (r->pipe_stipple_valid && !__builtin_memcmp(r->pipe_stipple, d.stipple, sizeof(d.stipple))) return;
    radeon_emit_reg(r, kRegReStippleAddr, 0u);
    for (uint32_t i = 0; i < 32u; ++i) radeon_emit_reg(r, kRegReStippleData, r->pipe_stipple[i] = d.stipple[i]);
    r->pipe_stipple_valid = true;
}

void radeon_base_regs(const pipe::Rect& clip, Regs& g) {
    g[kPpCntl] = kPpScissor, g[kRbCntl] = kRbPlaneMaskEn | kRbZBlock16;
    g[kSeCntl] = kSeCntlValue, g[kSeCoordFmt] = kSeCoordValue, g[kSeCntlStatus] = kSeBypass;
    g[kReTopLeft] = clip.y << 16 | clip.x, g[kReWidthHeight] = (clip.y + clip.h - 1u) << 16 | (clip.x + clip.w - 1u);
    g[kReMisc] = 1u << 16; // the leftmost pixel of the stipple is the top bit
}

// Addresses of the targets; without a colour buffer the depth buffer is in its place, with no planes to write
bool radeon_target_regs(const RadeonDev* r, const pipe::Surface& color, const pipe::Surface& zs, Regs& g) {
    uint32_t off = 0, pitch = 0, cpp = 4;
    bool tiled;
    if (zs.valid()) {
        if (!radeon_surface(r, zs, off, pitch, tiled)) return pipe_decline(r->base, "draw: depth buffer", zs.width);
        cpp = pipe::fmt_info(zs.fmt).bytes;
        g[kRbDepthOffset] = r->mc_fb_base + off, g[kRbDepthPitch] = pitch / cpp;
    }
    uint32_t format = cpp == 2u ? color_format(PipeFmt::kB5G6R5Unorm) : color_format(PipeFmt::kB8G8R8A8Unorm);
    if (color.valid()) {
        if (!radeon_surface(r, color, off, pitch, tiled)) return pipe_decline(r->base, "draw: colour buffer", color.width);
        format = color_format(color.fmt), cpp = pipe::fmt_info(color.fmt).bytes;
        if (!format) return pipe_decline(r->base, "draw: colour format", static_cast<uint32_t>(color.fmt));
    }
    g[kRbCntl] |= format | (cpp == 2u ? kRbRound : 0u);
    g[kRbColorOffset] = r->mc_fb_base + off, g[kRbColorPitch] = pitch / cpp;
    return true;
}

bool radeon_pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& c) {
    auto* r = reinterpret_cast<RadeonDev*>(self);
    const bool all = c.mask & abi::kPipeClearNoMasks;
    pipe::Rect to;
    if (const pipe::Surface& s = st.color[0]; (c.mask & abi::kPipeClearColor) && st.ncolor && s.valid()) {
        uint32_t off, pitch;
        bool tiled;
        if (!radeon_surface(r, s, off, pitch, tiled)) return pipe_decline(*self, "clear: colour buffer", s.width);
        const uint32_t cpp = pipe::fmt_info(s.fmt).bytes;
        uint32_t px = pack_constant(c.color);
        if (cpp == 2u) {
            auto field = [&c](uint32_t i, float max) { return static_cast<uint32_t>(fm::iround(fm::clamp(c.color[i], 0.0f, 1.0f) * max)); };
            px = field(0, 31.0f) << 11 | field(1, 63.0f) << 5 | field(2, 31.0f), px |= px << 16;
        }
        if (clip_rect(st, s.width, s.height, to))
            radeon_fill(r, off, pitch, cpp, to, px, plane_mask(s.fmt, all ? 15u : st.blend[0].color_mask));
    }
    const pipe::Surface& zs = st.zs;
    if (!(c.mask & (abi::kPipeClearDepth | abi::kPipeClearStencil)) || !zs.valid()) return true;
    // Depth and stencil as a rectangle of the 3D engine, which knows the tiles
    const bool z = (c.mask & abi::kPipeClearDepth) && (all || st.ds.depth_write), z24 = zs.fmt == PipeFmt::kZ24UnormS8Uint;
    const uint32_t planes = z24 && (c.mask & abi::kPipeClearStencil) ? (all ? 255u : st.ds.front.writemask) : 0u;
    RadeonDraw d;
    if (!clip_rect(st, zs.width, zs.height, to) || (!z && !planes)) return true;
    radeon_base_regs(to, d.regs);
    if (!radeon_target_regs(r, {}, zs, d.regs)) return false;
    d.regs[kPpMisc] = kCmpAlways << 8;
    d.regs[kRbBlendCntl] = 33u << 16 | 32u << 24, d.regs[kRbRopCntl] = 12u << 8;
    d.regs[kRbCntl] |= (z ? kRbZ : 0u) | (planes ? kRbStencil : 0u);
    d.regs[kRbZsCntl] = (z24 ? kZs24 : 0u) | kCmpAlways << 4 | kCmpAlways << 12 | (planes ? 0x222u << 16 : 0u) | (z ? kZsZWrite : 0u);
    d.regs[kRbStencilRef] = c.stencil | 255u << 16 | planes << 24;
    d.regs[kPpCntl] |= kPpBlend0, d.regs.unit(0, kTxColorBlend) = kTxClamp | kTxColorPrimary, d.regs.unit(0, kTxAlphaBlend) = kTxClamp | kTxAlphaPrimary;
    const float x[2] = {static_cast<float>(to.x), static_cast<float>(to.x + to.w)}, y[2] = {static_cast<float>(to.y), static_cast<float>(to.y + to.h)};
    radeon_pipe_tris(r, d, 6, [&](uint32_t i, auto& put) {
        const uint32_t corner = i < 3u ? i : i - 2u; // 0 1 2, 1 2 3
        put(fm::bits(x[corner & 1u] + kSubpixel)), put(fm::bits(y[corner >> 1] + kSubpixel)), put(fm::bits(fm::clamp(c.depth, 0.0f, 1.0f)));
        put(fm::bits(1.0f)), put(0u), put(0xff000000u);
    });
    return true;
}

// False: nothing to draw, or with `failed` set nothing the hardware can do
bool radeon_prepare(RadeonDev* r, const pipe::State& st, const tnl::Batch& b, RadeonDraw& d, uint32_t& units, uint32_t& with_q, bool& failed) {
    const FbDev* dev = &r->base;
    const pipe::Surface &zs = st.zs, none{}, &color = st.ncolor ? st.color[0] : none;
    failed = true;
    if (!color.valid() && !zs.valid()) return pipe_decline(*dev, "draw: no target");
    uint32_t w = kMaxDim, h = kMaxDim;
    if (color.valid()) w = color.width, h = color.height;
    if (zs.valid()) w = w < zs.width ? w : zs.width, h = h < zs.height ? h : zs.height;
    pipe::Rect clip;
    if (!clip_rect(st, w, h, clip)) return failed = false;
    radeon_base_regs(clip, d.regs);
    if (!radeon_target_regs(r, color, zs, d.regs)) return false;
    failed = false;

    units = tnl::tex_units(st);
    if (units >> kUnits) note(dev, "another texture unit"), units &= (1u << kUnits) - 1u;
    with_q = 0;
    for (uint32_t u = 0; u < kUnits; ++u) {
        if (!(units >> u & 1u)) continue;
        const pipe::TexBinding& tb = st.tex[1][u];
        if (!texture_ok(tb.tex)) {
            note(dev, "texture of this size or format"), units &= ~(1u << u);
            continue;
        }
        texture_regs(dev, tb, u, r->mc_fb_base, d.regs);
        if (texel_coords(tb)) d.regs[kSeCoordFmt] |= kSeTexels0 << u;
        bool q = tb.tex.target == PipeTexTarget::kCube; // has r in its place
        for (uint32_t i = 0; i < b.verts && !q; ++i) q = b.tex(i, u)[3] != 1.0f;
        d.vtx_fmt |= vtx_st(u) | (q ? vtx_q(u) : 0u), d.vtx_dwords += q ? 3u : 2u, with_q |= uint32_t{q} << u;
    }
    combiner_regs(dev, st, units, d.regs);
    fragment_regs(dev, st, r->chipset == RadeonChipset::kR100, d.regs);
    if (b.fill && (st.rs.flags & abi::kPipeRsPolyStipple)) d.regs[kPpCntl] |= kPpStipple, stipple_rows(st, h, d.stipple);
    return true;
}

bool radeon_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    auto* r = reinterpret_cast<RadeonDev*>(self);
    RadeonDraw d;
    uint32_t units, with_q;
    bool failed;
    if (!radeon_prepare(r, st, b, d, units, with_q, failed)) return !failed;
    radeon_pipe_tris(r, d, b.verts, [&](uint32_t i, auto& put) {
        const tnl::Vertex& v = b.vertex(i);
        put(fm::bits(v.x + kSubpixel)), put(fm::bits(v.y + kSubpixel)), put(fm::bits(v.z)), put(fm::bits(v.rhw)), put(v.argb), put(v.spec);
        for (uint32_t u = 0; u < kUnits; ++u) {
            if (!(units >> u & 1u)) continue;
            const float* t = b.tex(i, u);
            put(fm::bits(t[0])), put(fm::bits(t[1]));
            if (with_q >> u & 1u) put(fm::bits(t[st.tex[1][u].tex.target == PipeTexTarget::kCube ? 2 : 3]));
        }
    });
    return true;
}

// FbDev::fixed_exact: the notes of the translation of st
bool radeon_fixed_exact(FbDev* self, const pipe::State& st) {
    return fixed_exact_by_notes(*self, [&] {
        RadeonDraw d;
        uint32_t units, with_q;
        bool failed;
        radeon_prepare(reinterpret_cast<RadeonDev*>(self), st, {}, d, units, with_q, failed);
    });
}

// FbDev::cpu_tex_view, of both families: levels and faces follow each other in rows (Layout); depth tiles have none.
// Z24S8 as the pipe's: Z 23:0, S 31:24 (Mesa 7.0 radeon_span.c:208, r200_span.c:195)
bool radeon_cpu_tex_view(FbDev* self, const pipe::Texture& t, uint32_t level, pipe::TexelView& v) {
    const auto* r = reinterpret_cast<const RadeonDev*>(self);
    const Layout layout = radeon_layout(r, t);
    if (layout.tiled || level >= t.levels) return false;
    v.off = t.mem.vram + layout.offset(level), v.slice = layout.offset(t.levels), v.pitch = t.pitch ? t.pitch : layout.pitch(level);
    v.width = Layout::dim(t.width, level), v.height = Layout::dim(t.height, level), v.fmt = t.fmt;
    return v.off + v.slice * (t.depth - 1u) + layout.size(level) <= self->vram_bytes;
}

uint64_t radeon_pipe_tex_size(FbDev* self, const pipe::Texture& t) {
    const auto* r = reinterpret_cast<const RadeonDev*>(self);
    const pipe::FmtInfo& fi = pipe::fmt_info(t.fmt);
    const bool depth = t.fmt == PipeFmt::kZ16Unorm || t.fmt == PipeFmt::kZ24UnormS8Uint, cube = t.target == PipeTexTarget::kCube;
    const bool flat = t.target == PipeTexTarget::k2D || t.target == PipeTexTarget::k1D || t.target == PipeTexTarget::kRect;
    if (!(flat && t.depth == 1) && !(cube && t.depth == 6 && !depth)) return 0;
    const bool sampled = radeon_is_r200(r->chipset) ? r200::sampled_fmt(t.fmt) : sampled_fmt(t.fmt);
    if (t.samples > 1 || t.width > kMaxDim || t.height > kMaxDim || !(sampled || depth)) return 0;
    if ((!pow2(t.width) || !pow2(t.height)) && (t.levels > 1 || cube || fi.compressed)) return 0; // rectangles and render targets
    return uint64_t{radeon_layout(r, t).offset(t.levels)} * t.depth;
}

// Window depth buffers get the pitch of their rows, in whole tiles; 0: linear
uint64_t radeon_pipe_zs_size(FbDev* self, PipeFmt, uint32_t, uint32_t h, uint32_t pitch) {
    const auto* r = reinterpret_cast<const RadeonDev*>(self);
    return radeon_tiled_depth(r) && !(pitch & (radeon_depth_align(r) - 1u)) ? depth_size(pitch, h) : 0;
}

// Bytes through the aperture, which is read and written in words as it may swap them
void radeon_vram_bytes(RadeonDev* r, uint32_t at, uint8_t* data, uint32_t n, bool write) {
    while (n) {
        const uint32_t k = at & 3u, part = n < 4u - k ? n : 4u - k;
        volatile uint32_t& word = r->base.pixels[at >> 2];
        uint8_t b[4] = {};
        if (!write || part < 4u) abi::wr_le32(b, word);
        __builtin_memcpy(write ? b + k : data, write ? data : b + k, part);
        if (write) word = abi::rd_le32(b);
        at += part, data += part, n -= part;
    }
}

// Region of a level in rows of memory order
bool radeon_tex_rows(RadeonDev* r, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                     uint8_t* data, bool write) {
    const Layout layout = radeon_layout(r, t);
    const bool r200 = radeon_is_r200(r->chipset);
    const uint32_t block = layout.block(), cpp = pipe::fmt_info(t.fmt).bytes, pitch = t.pitch ? t.pitch : layout.pitch(level);
    const uint32_t row = (w + block - 1u) / block * cpp, rows = (h + block - 1u) / block;
    const uint64_t base = t.mem.vram + layer * uint64_t{layout.offset(t.levels)} + layout.offset(level);
    if (base + (layout.tiled ? depth_size(pitch, layout.rows(level)) : pitch * layout.rows(level)) > r->base.vram_bytes) return false;
    x /= block, y /= block;
    for (uint32_t j = 0; j < rows; ++j, data += row) {
        if (!layout.tiled) {
            radeon_vram_bytes(r, static_cast<uint32_t>(base) + (y + j) * pitch + x * cpp, data, row, write);
            continue;
        }
        for (uint32_t i = 0; i < w; ++i) {
            const uint32_t at = r200 ? r200::depth_offset(x + i, y + j, pitch, cpp) : depth_offset(x + i, y + j, pitch, cpp);
            radeon_vram_bytes(r, static_cast<uint32_t>(base) + at, data + i * cpp, cpp, write);
        }
    }
    rad_mb();
    return true;
}

bool radeon_pipe_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                           const void* data) {
    auto* r = reinterpret_cast<RadeonDev*>(self);
    radeon_wait_idle(self);
    r->pipe_valid = false; // the next draw loads the texture again
    return radeon_tex_rows(r, t, level, layer, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true);
}

bool radeon_pipe_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                          void* data) {
    radeon_wait_idle(self);
    return radeon_tex_rows(reinterpret_cast<RadeonDev*>(self), t, level, layer, x, y, w, h, static_cast<uint8_t*>(data), false);
}

// Copies of one format and size; gpu-srv does the others on the CPU
bool radeon_pipe_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr,
                      abi::PipeFilter, bool mirror_x, bool mirror_y) {
    auto* r = reinterpret_cast<RadeonDev*>(self);
    uint32_t dst, dpitch, src, spitch;
    bool tiled;
    if (mirror_x || mirror_y || ds.fmt != ss.fmt || dr.w != sr.w || dr.h != sr.h) return pipe_decline(*self, "blit: scaled, mirrored or converting");
    if (!radeon_surface(r, ds, dst, dpitch, tiled) || !radeon_surface(r, ss, src, spitch, tiled) || tiled) return pipe_decline(*self, "blit: layout");
    radeon_copy(r, dst, dpitch, dr.x, dr.y, src, spitch, sr.x, sr.y, sr.w, sr.h, pipe::fmt_info(ds.fmt).bytes);
    return true;
}

void radeon_pipe_caps(FbDev* self, abi::PipeCaps& c) {
    const auto* r = reinterpret_cast<const RadeonDev*>(self);
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed);
    c.features = abi::kPipeFeatHw | abi::kPipeFeatTexCube | abi::kPipeFeatCubeFaces | abi::kPipeFeatTexCompressed;
    c.max_tex_size = c.max_cube_size = kMaxDim, c.max_fs_units = kUnits, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(64.0f), c.max_aniso = 16;
    auto bit = [](auto e) { return 1u << static_cast<uint32_t>(e); };
    c.env_ops = 0xff;
    c.blend_src = 0x43ff, c.blend_dst = 0x3ff; // the factors blend_cntl() has
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd) | bit(abi::PipeBlendEq::kSubtract);
    c.stencil_ops = 0xff;
    if (r->chipset == RadeonChipset::kR100) c.stencil_ops &= ~(bit(abi::PipeStencilOp::kDecrSat) | bit(abi::PipeStencilOp::kIncrWrap));
    c.tex_wraps = 0x3f;
    c.fixed_flags = abi::kPipeFixedCrossbar | abi::kPipeFixedLogicOp | abi::kPipeFixedPolyStipple | abi::kPipeFixedColorMask | abi::kPipeFixedRect;
    c.target_align = 32; // narrower render targets do not work
}

uint32_t radeon_pipe_fmt_caps(FbDev*, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    if (sampled_fmt(f)) c |= abi::kFmtCapFilter | (pipe::fmt_texture_by_caps(f) ? abi::kFmtCapTexture : 0u);
    if (color_format(f)) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    return f == PipeFmt::kZ16Unorm || f == PipeFmt::kZ24UnormS8Uint ? c | abi::kFmtCapRender : c;
}

void radeon_init_pipe(FbDev& b) {
    b.pipe_caps = radeon_pipe_caps, b.pipe_fmt_caps = radeon_pipe_fmt_caps;
    b.pipe_tex_size = radeon_pipe_tex_size, b.pipe_tex_write = radeon_pipe_tex_write, b.pipe_tex_read = radeon_pipe_tex_read;
    b.pipe_zs_size = radeon_pipe_zs_size;
    b.pipe_clear = radeon_pipe_clear, b.pipe_blit = radeon_pipe_blit, b.draw_tris = radeon_draw_tris;
    b.fixed_exact = radeon_fixed_exact, b.cpu_tex_view = radeon_cpu_tex_view;
}

} // namespace fb::radeon
