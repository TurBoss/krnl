// Sun FFB/AFB fixed-function 3D: triangles of the T&L layer through the FBC vertex registers, clears by 3D-RAM fills
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/common/fixed_util.h"
#include "drivers/sun-ffb/ffb_3d.h"

namespace fb::ffb {

namespace fm = gpu::fmath;
namespace pipe = gpu::pipe;
using abi::PipeBlendFactor;
using abi::PipeCompare;
using abi::PipeFmt;
using abi::PipeStencilOp;
using fixed::note;

namespace {

// Compare codes of the magnitude tests (CMP), the X clip (alpha test) and the stencil test, by PipeCompare
constexpr uint32_t kCmpCode[8] = {4, 7, 2, 5, 1, 6, 3, 0};
constexpr uint32_t kCmpMatchEq = 0x82;
constexpr float kSubX = -0.5f, kSubY = -0.5f + 0.125f; // the Mesa driver's sample position

template <typename E> constexpr uint32_t bit(E e) { return 1u << static_cast<uint32_t>(e); }

int32_t fix(float v, float scale) {
    const float s = v * scale;
    return static_cast<int32_t>(s < 0.0f ? s - 0.5f : s + 0.5f);
}
uint32_t c230(uint32_t c8) { return static_cast<uint32_t>(fix(static_cast<float>(c8) * (1.0f / 255.0f), 1073741824.0f)); }
uint32_t z230(float z) { return static_cast<uint32_t>(fix(fm::clamp(z, 0.0f, 1.0f), 1073741824.0f)); }
uint32_t xy16(float v) { return static_cast<uint32_t>(fix(v, 65536.0f)); }

// 0xAARRGGBB to the pixel word 0xXXBBGGRR, the top byte as the X channel source
uint32_t pixel_of(uint32_t argb) {
    return (argb & 0xff000000u) | (argb & 0xffu) << 16 | (argb & 0xff00u) | (argb >> 16 & 0xffu);
}
uint32_t pixel_of(const float* c) { return pixel_of(fixed::pack_constant(c)); }

uint32_t pmask_of(uint32_t mask) { return (mask & 1u ? 0xffu : 0u) | (mask & 2u ? 0xff00u : 0u) | (mask & 4u ? 0xff0000u : 0u); }

// The engine writes the bytes X, B, G, R; X is the window ID, never alpha
bool color_fmt(PipeFmt f) { return f == PipeFmt::kX8B8G8R8Unorm; }

// Blend factor codes of BLENDC: 0 zero, 1 one, 2 one minus alpha, 3 alpha (of the source or, on AFB, the constant)
bool blend_code(PipeBlendFactor f, uint32_t& code, uint32_t& nalpha, uint32_t& nconst) {
    switch (f) {
    case PipeBlendFactor::kZero: code = 0; return true;
    case PipeBlendFactor::kOne: code = 1; return true;
    case PipeBlendFactor::kOneMinusSrcAlpha: code = 2, ++nalpha; return true;
    case PipeBlendFactor::kSrcAlpha: code = 3, ++nalpha; return true;
    case PipeBlendFactor::kOneMinusConstAlpha: code = 2, ++nconst; return true;
    case PipeBlendFactor::kConstAlpha: code = 3, ++nconst; return true;
    default: return false;
    }
}

// FFB stencil operations; the wrapping ones are not in the hardware
uint32_t stencil_op(const FbDev* dev, PipeStencilOp op) {
    switch (op) {
    case PipeStencilOp::kZero: return 0;
    case PipeStencilOp::kKeep: return 1;
    case PipeStencilOp::kInvert: return 2;
    case PipeStencilOp::kReplace: return 3;
    case PipeStencilOp::kIncrSat: return 4;
    case PipeStencilOp::kDecrSat: return 5;
    case PipeStencilOp::kIncrWrap: note(dev, "stencil increment with wrap (saturating)"); return 4;
    case PipeStencilOp::kDecrWrap: note(dev, "stencil decrement with wrap (saturating)"); return 5;
    }
    return 1;
}

// The colour target of a draw or clear as a rectangle of plane A or B
bool target(const FfbDev& d, const pipe::State& st, Spot& at, uint32_t& w, uint32_t& h) {
    const pipe::Surface& c = st.color[0];
    if (!st.ncolor || !c.valid()) return pipe_decline(d.base, "no colour target in 3D-RAM: depth lives in plane C under it");
    if (!color_fmt(c.fmt) || c.samples > 1) return pipe_decline(d.base, "colour target format", static_cast<uint32_t>(c.fmt));
    if (!c.pitch || !spot_of(d, c.mem.vram, c.pitch, c.width, c.height, at))
        return pipe_decline(d.base, "colour target outside the 3D-RAM planes");
    w = c.width, h = c.height;
    if (st.zs.valid()) {
        if (!(d.caps & kCapZ)) return pipe_decline(d.base, "depth buffer without Z planes");
        w = w < st.zs.width ? w : st.zs.width, h = h < st.zs.height ? h : st.zs.height;
    }
    return true;
}

bool prepare(FfbDev& d, const pipe::State& st, const tnl::Batch& b, Draw& r) {
    const FbDev* dev = &d.base;
    uint32_t w, h;
    if (!target(d, st, r.at, w, h)) return false;
    pipe::Rect clip;
    if (!fixed::clip_rect(st, w, h, clip)) return false;
    r.vclip_min = (r.at.y + clip.y) << 16 | (r.at.x + clip.x);
    r.vclip_max = (r.at.y + clip.y + clip.h - 1u) << 16 | (r.at.x + clip.x + clip.w - 1u);

    const pipe::Fixed& ff = *st.ff;
    const pipe::Blend& bl = st.blend[0];
    const bool zbuf = st.zs.valid(), ztest = zbuf && st.ds.depth_test;
    const bool stencil = zbuf && st.ds.stencil && (d.caps & kCapStencil);
    if (zbuf && st.ds.stencil && !stencil) note(dev, "stencil test (Creator: no stencil planes)");
    r.flat = st.rs.flags & abi::kPipeRsFlatShade;

    // blending, and on the Elite3D the alpha test, run in the blend unit on the X channel
    const bool alpha_test = ff.alpha_func != PipeCompare::kAlways;
    if (alpha_test && !afb(d)) note(dev, "alpha test (Creator)");
    const bool atest = alpha_test && afb(d);
    uint32_t src = 1, dst = 0, nalpha = 0, nconst = 0;
    bool blend = bl.enable;
    if (blend && (!blend_code(bl.src_rgb, src, nalpha, nconst) || !blend_code(bl.dst_rgb, dst, nalpha, nconst) ||
                  bl.eq_rgb != abi::PipeBlendEq::kAdd)) {
        note(dev, "blend factor or equation"), blend = false, src = 1, dst = 0;
    }
    if (blend && nconst && (!afb(d) || nalpha || atest)) note(dev, "constant alpha with source alpha or the alpha test"), nconst = 0;
    r.blend_const = blend && nconst;
    r.blendc = 0x10 | src | dst << 2;
    r.fg_alpha = r.blend_const ? fixed::unorm8(st.blend_color[3]) << 24 : 0u;
    r.alpha = blend || atest;
    if (blend && bl.logic && bl.logic_op != abi::PipeLogicOp::kCopy) note(dev, "blending with a logic operation (blending)");

    r.ppc = kPpcFwDisable | kPpcAceDisable | kPpcVce3d | kPpcTbeOpaque | kPpcYsConst | kPpcZsVar | (r.flat ? kPpcCsConst : kPpcCsVar);
    r.ppc |= r.alpha ? kPpcAbeEnable | (r.blend_const || r.flat ? kPpcXsConst : kPpcXsVar) : kPpcAbeDisable | kPpcXsWid;
    r.stipple = b.fill && (st.rs.flags & abi::kPipeRsPolyStipple);
    r.ppc |= r.stipple ? kPpcApeEnable : kPpcApeDisable;
    r.fog = ff.fog != abi::PipeFog::kOff;
    if (r.fog && (!afb(d) || (ff.frag_flags & abi::kPipeFragFogCoord) || !fog_regs(st, r.dc)))
        note(dev, afb(d) ? "fog coordinates (depth cue of window Z)" : "fog (Creator)"), r.fog = false;
    r.ppc |= r.fog ? kPpcDceEnable : kPpcDceDisable;
    if (pipe::color_sum(ff)) note(dev, "secondary colour (added per vertex)");

    r.xclip = atest ? kCmpCode[static_cast<uint32_t>(ff.alpha_func) & 7u] << 16 | fixed::unorm8(ff.alpha_ref) : 0u;
    r.rop = 0x838300u | (bl.logic && !blend ? 0x80u | (static_cast<uint32_t>(bl.logic_op) & 15u) : kRopNew);
    r.pmask = pmask_of(bl.color_mask);

    r.fbc = fbc_wb(r.at.plane) | fbc_rb(r.at.plane) | kFbcWeForceOn | kFbcWmCombined | kFbcSbBoth | kFbcXeOff |
            (r.pmask ? kFbcRgbeOn : kFbcRgbeOff);
    r.fbc |= ztest ? kFbcWbC : 0u; // the depth test reads plane C also without depth writes (Sun)
    r.fbc |= ztest && st.ds.depth_write ? kFbcZeOn : kFbcZeOff;
    r.fbc |= stencil ? kFbcWbC | kFbcYeMask : kFbcYeOff; // Y writes under YPMASK
    r.magnc = ztest ? kZMax : 0u;
    r.cmp = (stencil ? kCmpMatchEq : 0x80u) << 24 | (0x80u | (ztest ? kCmpCode[static_cast<uint32_t>(st.ds.depth_func) & 7u] : 0u)) << 16 |
            0x8080u;
    if (stencil) {
        const pipe::Stencil &s = st.ds.front, &k = st.ds.back;
        if (k.func != s.func || k.fail != s.fail || k.zfail != s.zfail || k.zpass != s.zpass || k.ref != s.ref || k.mask != s.mask ||
            k.writemask != s.writemask)
            note(dev, "two-sided stencil (front state)");
        if (s.ref > 15u || ((s.mask & 0xf0u) && (s.mask & 0xf0u) != 0xf0u) || ((s.writemask & 0xf0u) && (s.writemask & 0xf0u) != 0xf0u))
            note(dev, "stencil values above 15 (4 stencil bits)");
        r.stencilctl = stencil_op(dev, s.fail) << 28 | stencil_op(dev, s.zfail) << 24 | stencil_op(dev, s.zpass) << 20 |
                       kCmpCode[static_cast<uint32_t>(s.func) & 7u] << 16; // the X clip test codes
        r.stencil = kStencilDefault | (s.mask & 0xfu) << 20;
        r.consty = s.ref & 0xfu, r.ypmask = s.writemask & 0xfu;
    }
    if (r.stipple) {
        const pipe::CoordRows cr = pipe::coord_rows(st.rs.flags, st.rs.coord_row, h);
        const uint32_t xo = r.at.x & 31u; // the pattern repeats on the screen: it moves with the target
        for (uint32_t y = 0; y < 32; ++y) {
            const uint32_t v = st.rs.poly_stipple[static_cast<uint32_t>(fm::ifloor(cr.scale * (static_cast<float>(y) + 0.5f) + cr.offset)) & 31u];
            r.pattern[(r.at.y + y) & 31u] = xo ? v >> xo | v << (32u - xo) : v;
        }
    }
    return true;
}

bool emit_state(FfbDev& d, const Draw& r) {
    if (!fifo_reserve(d, 20)) return false;
    set(d, kRegPpc, r.ppc);
    set(d, kRegFbc, r.fbc);
    set(d, kRegCmp, r.cmp);
    set(d, kRegMagnC, r.magnc);
    set(d, kRegRop, r.rop);
    set(d, kRegPmask, r.pmask);
    set(d, kRegXpmask, 0);
    set(d, kRegZpmask, kZMax);
    set(d, kRegYpmask, r.ypmask);
    set(d, kRegXclip, r.xclip);
    set(d, kRegBlendc, r.blendc);
    set(d, kRegWid, d.wid);
    set(d, kRegVclipMin, r.vclip_min);
    set(d, kRegVclipMax, r.vclip_max);
    set(d, kRegVclipZMin, 0);
    set(d, kRegVclipZMax, kZMax);
    set(d, kRegDrawOp, kDrawTriangle);
    if (d.caps & kCapStencil) {
        set(d, kRegStencil, r.stencil);
        set(d, kRegStencilCtl, r.stencilctl);
        set(d, kRegConstY, r.consty);
    }
    if (r.fog) {
        static constexpr uint32_t kDcz[5] = {kRegDczf, kRegDczb, kRegDcd2, kRegDcd3, kRegDcd4};
        static constexpr uint32_t kDcs[5] = {kRegDcsf, kRegDcsb, kRegDcs2, kRegDcs3, kRegDcs4};
        static constexpr uint32_t kDcss[4] = {kRegDcss, kRegDcss1, kRegDcss2, kRegDcss3};
        if (!fifo_reserve(d, 16)) return false;
        for (uint32_t i = 0; i < 5; ++i) set(d, kDcz[i], r.dc.dcz[i]), set(d, kDcs[i], r.dc.dcs[i]);
        for (uint32_t i = 0; i < 4; ++i) set(d, kDcss[i], r.dc.dcss[i]);
        set(d, kRegBlendc1, r.dc.c1);
        set(d, kRegBlendc2, r.dc.c2);
    }
    if (r.stipple) {
        if (!fifo_reserve(d, 32)) return false;
        for (uint32_t i = 0; i < 32; ++i) set(d, kRegPattern0 + i * 4u, r.pattern[i]);
    }
    if (r.blend_const && !r.flat) {
        if (!fifo_reserve(d, 1)) return false;
        set(d, kRegFg, r.fg_alpha);
    }
    return true;
}

bool draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    FfbDev& d = dev_of(self);
    Draw r;
    if (!accel(d)) return pipe_decline(*self, "Elite3D without float microcode");
    if (!prepare(d, st, b, r)) return !self->pipe_reason; // nothing inside the scissor is done
    if (!emit_state(d, r)) return pipe_decline(*self, "engine timeout");
    const float ox = static_cast<float>(r.at.x) + kSubX, oy = static_cast<float>(r.at.y) + kSubY;
    const bool va = r.alpha && !r.blend_const && !r.flat;
    const uint32_t per_vtx = 3u + (r.flat ? 0u : 3u) + (va ? 1u : 0u);
    for (uint32_t t = 0; t + 2 < b.verts; t += 3) {
        if (!fifo_reserve(d, 1u + 3u * per_vtx)) return pipe_decline(*self, "engine timeout");
        if (r.flat) { // the T&L layer gave every vertex the provoking colour
            const uint32_t px = pixel_of(b.vertex(t).argb);
            put(d, kRegFg, r.blend_const ? (px & 0xffffffu) | r.fg_alpha : px);
        }
        for (uint32_t k = 0; k < 3; ++k) {
            const tnl::Vertex& v = b.vertex(t + k);
            if (!r.flat) {
                if (va) put(d, kRegAlpha, c230(v.argb >> 24));
                put(d, kRegRed, c230(v.argb >> 16 & 0xffu));
                put(d, kRegGreen, c230(v.argb >> 8 & 0xffu));
                put(d, kRegBlue, c230(v.argb & 0xffu));
            }
            put(d, kRegZ, z230(v.z));
            put(d, k ? kRegY : kRegRyf, xy16(v.y + oy));
            put(d, k ? kRegX : kRegRxf, xy16(v.x + ox));
        }
        ++d.n_tris;
    }
    return true;
}

// Colour, depth and stencil of the target in one rectangle; fast fills when nothing is masked
// Constant colour into the pmask planes of A or B, constant Z and the ymask planes of Y into C
bool clear_rect(FfbDev& d, uint32_t plane, const pipe::Rect& r, uint32_t pmask, bool z, uint32_t ymask, uint32_t pixel, uint32_t zv,
                uint32_t yv) {
    uint32_t fbcv = (pmask ? fbc_wb(plane) : 0u) | fbc_rb(plane) | kFbcWeForceOn | kFbcWmCombined | kFbcSbBoth | kFbcXeOff |
                    (pmask ? kFbcRgbeOn : kFbcRgbeOff) | (z ? kFbcZeOn : kFbcZeOff) | (ymask ? kFbcYeOn : kFbcYeOff);
    if (z || ymask) fbcv |= kFbcWbC;
    if (!fifo_reserve(d, 16)) return false;
    set(d, kRegPpc, kPpcRaw | kPpcZsConst | kPpcCsConst);
    set(d, kRegFg, pixel);
    set(d, kRegConstZ, zv);
    set(d, kRegCmp, kCmpAllAlways);
    set(d, kRegRop, kRopAllNew);
    set(d, kRegPmask, pmask);
    set(d, kRegXpmask, 0);
    set(d, kRegZpmask, kZMax);
    set(d, kRegYpmask, ymask ? ymask : 0xfu);
    set(d, kRegXclip, 0);
    set(d, kRegWid, d.wid);
    set(d, kRegVclipMin, 0);
    set(d, kRegVclipMax, 0x7fff7fffu);
    if (d.caps & kCapStencil) {
        set(d, kRegConstY, yv & 0xfu);
        set(d, kRegStencil, kStencilDefault);
        set(d, kRegStencilCtl, ymask ? kStencilCtlReplace : kStencilCtlOff);
    }
    const bool fast = (!pmask || pmask == 0xffffffu) && (!ymask || ymask == 0xfu); // fast fills ignore plane masks
    if (!fill_area(d, fbcv, r.x, r.y, r.w, r.h, fast)) return false;
    ++d.n_clears;
    return true;
}

bool pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& c) {
    FfbDev& d = dev_of(self);
    if (!accel(d)) return pipe_decline(*self, "Elite3D without float microcode");
    const bool all = c.mask & abi::kPipeClearNoMasks;
    Spot at;
    uint32_t w, h;
    if (!target(d, st, at, w, h)) return false;
    pipe::Rect r;
    if (!fixed::clip_rect(st, w, h, r)) return true;
    const uint32_t pmask = c.mask & abi::kPipeClearColor ? (all ? 0xffffffu : pmask_of(st.blend[0].color_mask)) : 0u;
    const bool z = st.zs.valid() && (c.mask & abi::kPipeClearDepth) && (all || st.ds.depth_write);
    const bool ys = st.zs.valid() && (c.mask & abi::kPipeClearStencil) && (d.caps & kCapStencil);
    const uint32_t ymask = ys ? (all ? 0xfu : st.ds.front.writemask & 0xfu) : 0u;
    if (!pmask && !z && !ymask) return true;
    r.x += at.x, r.y += at.y;
    if (!clear_rect(d, at.plane, r, pmask, z, ymask, pixel_of(c.color) & 0xffffffu, zs_value(c.depth), c.stencil))
        return pipe_decline(*self, "engine timeout");
    return true;
}

// gpu-srv's depth buffers: kVramC ranges, cleared on first use by whole rows; the CPU has no view of plane C
bool zs_write(FbDev* self, uint64_t off, const void* src, uint32_t bytes) {
    FfbDev& d = dev_of(self);
    const uint64_t rel = off - kVramC, end = rel + bytes;
    if (src || off < kVramC || end > self->fb_bytes) return false;
    pipe::Rect r;
    r.x = 0, r.y = static_cast<uint32_t>(rel / kPitch), r.w = self->width;
    r.h = static_cast<uint32_t>((end + kPitch - 1u) / kPitch) - r.y;
    return !bytes || clear_rect(d, 0, r, 0, true, d.caps & kCapStencil ? 0xfu : 0u, 0, 0, 0);
}

bool zs_read(FbDev*, uint64_t, void*, uint32_t) { return false; }

void pipe_caps(FbDev* self, abi::PipeCaps& c) {
    const FfbDev& d = dev_of(self);
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed), c.features = abi::kPipeFeatHw;
    c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(64.0f);
    c.blend_src = c.blend_dst = bit(PipeBlendFactor::kZero) | bit(PipeBlendFactor::kOne) | bit(PipeBlendFactor::kSrcAlpha) |
                                bit(PipeBlendFactor::kOneMinusSrcAlpha) |
                                (afb(d) ? bit(PipeBlendFactor::kConstAlpha) | bit(PipeBlendFactor::kOneMinusConstAlpha) : 0u);
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd);
    if (d.caps & kCapStencil) c.stencil_bits = 4; // Y of plane C
    if (d.caps & kCapStencil)
        c.stencil_ops = bit(PipeStencilOp::kKeep) | bit(PipeStencilOp::kZero) | bit(PipeStencilOp::kReplace) |
                        bit(PipeStencilOp::kIncrSat) | bit(PipeStencilOp::kDecrSat) | bit(PipeStencilOp::kInvert);
    c.fixed_flags = abi::kPipeFixedLogicOp | abi::kPipeFixedColorMask | abi::kPipeFixedPolyStipple;
}

uint32_t pipe_fmt_caps(FbDev* self, PipeFmt f) {
    const FfbDev& d = dev_of(self);
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    if (color_fmt(f)) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    if (f == PipeFmt::kZ24UnormS8Uint && (d.caps & kCapZ)) c |= abi::kFmtCapRender;
    return c;
}

// Depth and stencil live in plane C under the colour target: the BO only names them
uint64_t pipe_zs_size(FbDev* self, PipeFmt f, uint32_t, uint32_t, uint32_t) {
    return f == PipeFmt::kZ24UnormS8Uint && (dev_of(self).caps & kCapZ) ? 4096u : 0u;
}

} // namespace

uint32_t zs_value(float depth) { return static_cast<uint32_t>(static_cast<double>(fm::clamp(depth, 0.0f, 1.0f)) * kZMax + 0.5); }

void init_pipe(FbDev& b) {
    b.pipe_caps = pipe_caps, b.pipe_fmt_caps = pipe_fmt_caps, b.pipe_zs_size = pipe_zs_size;
    b.pipe_clear = pipe_clear, b.draw_tris = draw_tris;
    b.hw_3d_accel = true, b.hw_stencil = dev_of(&b).caps & kCapStencil;
    if (dev_of(&b).caps & kCapZ) {
        b.high_start = kVramC, b.high_end = kVramC + b.fb_bytes;
        b.high_write = zs_write, b.high_read = zs_read, b.zs_high = true;
    }
}

} // namespace fb::ffb
