// Rendition Verite V2x00: fixed-function triangles of the shared T&L layer through the GL microcode, textures, clears
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/rendition-verite/verite_internal.h"

#include "core/shader/fmath.h"
#include "drivers/common/fixed_util.h"
#include "core/util/sw_tex.h"

namespace fb::verite {

namespace fm = gpu::fmath;
using abi::PipeBlendFactor;
using abi::PipeCompare;
using abi::PipeEnvOp;
using abi::PipeEnvOperand;
using abi::PipeEnvSrc;
using abi::PipeTexTarget;
using abi::PipeWrap;
using fixed::note;

namespace {

constexpr uint32_t kMaxLevels = 12, kMaxTexLog2 = 11;

constexpr uint32_t bit(auto e) { return 1u << static_cast<uint32_t>(e); }

uint32_t z_mode(PipeCompare f) {
    constexpr uint8_t kZ[8] = {kZNever, kZLess, kZEqual, kZLequal, kZGreater, kZNotEqual, kZGequal, kZAlways};
    return kZ[static_cast<uint32_t>(f) & 7u];
}

// Every GL 1.x factor but the constant ones, for source and destination
constexpr uint32_t kFactors = bit(PipeBlendFactor::kZero) | bit(PipeBlendFactor::kOne) | bit(PipeBlendFactor::kSrcColor) |
                              bit(PipeBlendFactor::kOneMinusSrcColor) | bit(PipeBlendFactor::kDstColor) |
                              bit(PipeBlendFactor::kOneMinusDstColor) | bit(PipeBlendFactor::kSrcAlpha) |
                              bit(PipeBlendFactor::kOneMinusSrcAlpha) | bit(PipeBlendFactor::kDstAlpha) |
                              bit(PipeBlendFactor::kOneMinusDstAlpha) | bit(PipeBlendFactor::kSrcAlphaSaturate);

// BlendSrcFunc / BlendDstFunc; without destination alpha GL reads it as one
uint32_t blend_code(PipeBlendFactor f, bool dst, bool dst_alpha) {
    switch (f) {
    case PipeBlendFactor::kZero: return kBZero;
    case PipeBlendFactor::kSrcColor: return dst ? kBDstColor : kBSrcColor; // destination codes 0/1 and 10/11 swap
    case PipeBlendFactor::kOneMinusSrcColor: return dst ? kBDstColorInv : kBSrcColorInv;
    case PipeBlendFactor::kDstColor: return dst ? kBSrcColor : kBDstColor;
    case PipeBlendFactor::kOneMinusDstColor: return dst ? kBSrcColorInv : kBDstColorInv;
    case PipeBlendFactor::kSrcAlpha: return kBSrcAlpha;
    case PipeBlendFactor::kOneMinusSrcAlpha: return kBSrcAlphaInv;
    case PipeBlendFactor::kDstAlpha: return dst_alpha ? kBDstAlpha : kBOne;
    case PipeBlendFactor::kOneMinusDstAlpha: return dst_alpha ? kBDstAlphaInv : kBZero;
    case PipeBlendFactor::kSrcAlphaSaturate: return dst_alpha ? kBSrcAlphaSat : kBZero;
    default: return kBOne;
    }
}

bool is_primary(uint32_t src) { return src == static_cast<uint32_t>(PipeEnvSrc::kPrimary) || src == static_cast<uint32_t>(PipeEnvSrc::kPrevious); }
bool is_texture(uint32_t src) { return src == static_cast<uint32_t>(PipeEnvSrc::kTexture) || src == static_cast<uint32_t>(PipeEnvSrc::kTexture0); }
constexpr uint32_t kOpColor = static_cast<uint32_t>(PipeEnvOperand::kColor), kOpAlpha = static_cast<uint32_t>(PipeEnvOperand::kAlpha);

uint32_t dst_format(PipeFmt f) {
    switch (f) {
    case PipeFmt::kB8G8R8A8Unorm: return kFmt8888;
    case PipeFmt::kB5G6R5Unorm: return kFmt565;
    case PipeFmt::kB5G5R5A1Unorm: return kFmt1555;
    case PipeFmt::kB4G4R4A4Unorm: return kFmt4444;
    case PipeFmt::kB2G3R3Unorm: return kFmt332;
    default: return 0;
    }
}
bool has_alpha(PipeFmt f) { return f != PipeFmt::kB5G6R5Unorm && f != PipeFmt::kB2G3R3Unorm; }

// Levels of a texture one after the other, each with the smallest pitch the stride codes address
struct Layout {
    uint32_t cpp = 0, levels = 0;
    uint32_t pitch[kMaxLevels] = {}, off[kMaxLevels + 1] = {};
    bool init(PipeFmt fmt, uint32_t w, uint32_t h, uint32_t n) {
        cpp = pipe::fmt_info(fmt).bytes, levels = n;
        if (!w || !h || !n || n > kMaxLevels || !dst_format(fmt)) return false;
        off[0] = 0;
        for (uint32_t l = 0; l < n; ++l) {
            pitch[l] = stride_fit(fm::max(w >> l, 1u) * cpp);
            if (!pitch[l]) return false;
            off[l + 1] = fixed::align_to(off[l] + pitch[l] * fm::max(h >> l, 1u), 8);
        }
        return true;
    }
};

uint32_t z_pitch(uint32_t w) { return stride_fit(w * 2); }

// Rows the CPU reads and writes directly, in the engine's order only at the pixel size of the aperture mode
bool linear(const pipe::Surface& s) { return s.pitch && !s.driver_zs; }

// Local address and pitch of a linear surface or of a level in the driver's layout
bool surface_at(const pipe::Surface& s, uint32_t& addr, uint32_t& pitch) {
    if (s.tiling || s.samples > 1 || s.layer || s.mem.vram + kUcReserve > UINT32_MAX) return false;
    if (linear(s)) {
        addr = local(s.mem.vram), pitch = s.pitch;
    } else if (s.fmt == PipeFmt::kZ16Unorm) {
        addr = local(s.mem.vram), pitch = z_pitch(s.tex_width);
    } else {
        Layout l;
        if (!l.init(s.fmt, s.tex_width, s.tex_height, s.levels) || s.level >= s.levels) return false;
        addr = local(s.mem.vram) + l.off[s.level], pitch = l.pitch[s.level];
    }
    return !(addr & 3u) && stride_code(pitch) >= 0 && s.width && s.height && s.width <= kMaxCoord && s.height <= kMaxCoord &&
           pitch >= s.width * pipe::fmt_info(s.fmt).bytes;
}

// Registers and vertex layout of a draw
struct Ctx {
    uint32_t dst_base = 0, dst_fmt = 0, z_base = 0, dst_mode = 0, pmask = 0, fog = 0, thres = 0, scissor_x = 0, scissor_y = 0;
    uint32_t dst_code = 0, z_code = 0;
    uint32_t vfmt = 0;
    bool none = false, white = false, opaque = false, spec_add = false, fog_on = false, z = false;
    // texture
    bool tex = false, per_tri = false;
    uint32_t src_mode = 0, filter_min = 0, filter_mag = 0, fmt = 0, base = 0, levels = 1;
    uint32_t tex_addr[kMaxLevels] = {}, tex_code[kMaxLevels] = {}, w = 0, h = 0;
    float min_lod = 0.0f, max_lod = 0.0f;
};

// The environment as SrcFunc and the vertex colour; a: the texture has alpha (else At is 1)
//                      rgb             alpha
//   replace            Ct              At
//   modulate           CfCt            AfAt
//   decal              Cf(1-At)+CtAt   Af
// Modulate with white vertex colour gives Ct with AfAt, with opaque vertices CfCt with At.
bool texenv(const abi::PipeTexEnv& e, bool a, Ctx& c) {
    const auto op_rgb = static_cast<PipeEnvOp>(e.op_rgb), op_a = static_cast<PipeEnvOp>(e.op_a);
    if (e.shift_rgb || e.shift_a) return false;
    auto modulate = [](const uint32_t* src, const uint32_t* opnd, uint32_t want) {
        return opnd[0] == want && opnd[1] == want && ((is_texture(src[0]) && is_primary(src[1])) || (is_primary(src[0]) && is_texture(src[1])));
    };
    enum { kPrim, kTex, kMod, kDecal, kOne, kOther };
    int rgb = kOther, al = kOther;
    if (op_rgb == PipeEnvOp::kReplace && e.operand_rgb[0] == kOpColor) rgb = is_texture(e.src_rgb[0]) ? kTex : is_primary(e.src_rgb[0]) ? kPrim : kOther;
    else if (op_rgb == PipeEnvOp::kModulate && modulate(e.src_rgb, e.operand_rgb, kOpColor)) rgb = kMod;
    else if (op_rgb == PipeEnvOp::kInterpolate && is_texture(e.src_rgb[0]) && is_primary(e.src_rgb[1]) && is_texture(e.src_rgb[2]) &&
             e.operand_rgb[0] == kOpColor && e.operand_rgb[1] == kOpColor && e.operand_rgb[2] == kOpAlpha)
        rgb = kDecal;
    if (op_a == PipeEnvOp::kReplace && e.operand_a[0] == kOpAlpha) al = is_texture(e.src_a[0]) ? kTex : is_primary(e.src_a[0]) ? kPrim : kOther;
    else if (op_a == PipeEnvOp::kModulate && modulate(e.src_a, e.operand_a, kOpAlpha)) al = kMod;
    if (!a && rgb == kDecal) rgb = kTex; // At = 1
    if (!a && al == kMod) al = kPrim;
    // what each hardware choice gives, with At = 1 for textures without alpha
    const int tex_a = a ? kTex : kOne, mod_a = a ? kMod : kPrim, decal = a ? kDecal : kTex;
    struct Choice {
        int rgb, al;
        uint32_t func;
        bool white, opaque;
    };
    const Choice choices[] = {{kPrim, kPrim, kFuncNone, false, false},   {kTex, tex_a, kFuncReplace, false, false},
                              {kMod, mod_a, kFuncModulate, false, false}, {kTex, mod_a, kFuncModulate, true, false},
                              {kMod, tex_a, kFuncModulate, false, true},  {decal, kPrim, kFuncDecal, false, false}};
    for (const Choice& ch : choices)
        if (ch.rgb == rgb && (ch.al == al || (ch.al == kOne && al == kTex))) {
            c.src_mode = ch.func << kSrcFuncShift, c.white = ch.white, c.opaque = ch.opaque;
            return true;
        }
    return false;
}

uint32_t field(float v, uint32_t max) { return static_cast<uint32_t>(fm::iround(fm::clamp(v, 0.0f, 1.0f) * static_cast<float>(max))); }

uint32_t pack_pixel(uint32_t fmt, const float* c) {
    switch (fmt) {
    case kFmt565: return field(c[0], 31) << 11 | field(c[1], 63) << 5 | field(c[2], 31);
    case kFmt1555: return field(c[3], 1) << 15 | field(c[0], 31) << 10 | field(c[1], 31) << 5 | field(c[2], 31);
    case kFmt4444: return field(c[3], 15) << 12 | field(c[0], 15) << 8 | field(c[1], 15) << 4 | field(c[2], 15);
    case kFmt332: return field(c[0], 7) << 5 | field(c[1], 7) << 2 | field(c[2], 3);
    default: return fixed::pack_constant(c);
    }
}

// Registers of st; what the hardware does not have goes to mode_missing and is drawn with the closest mode
bool build_context(const FbDev* dev, const pipe::State& st, Ctx& c) {
    c = {};
    if (!st.ncolor || !st.color[0].valid()) return pipe_decline(*dev, "verite: no colour target");
    const pipe::Surface& cs = st.color[0];
    uint32_t pitch;
    c.dst_fmt = dst_format(cs.fmt);
    if (!c.dst_fmt || !surface_at(cs, c.dst_base, pitch)) return pipe_decline(*dev, "verite: colour target", static_cast<uint32_t>(cs.fmt));
    if (linear(cs) && !native(dev_of(const_cast<FbDev*>(dev)), pipe::fmt_info(cs.fmt).bytes))
        return pipe_decline(*dev, "verite: linear target of another pixel size than the aperture mode");
    c.dst_code = static_cast<uint32_t>(stride_code(pitch));
    const pipe::Fixed& f = *st.ff;
    const bool dst_alpha = has_alpha(cs.fmt);

    // 16 bit depth, no stencil; without the depth test nothing is read or written
    c.z_base = c.dst_base, c.z_code = c.dst_code;
    uint32_t mode = 0;
    if (st.zs.valid() && st.ds.depth_test) {
        uint32_t zp;
        if (st.zs.fmt != PipeFmt::kZ16Unorm || !surface_at(st.zs, c.z_base, zp) || (c.z_base & 1u) || st.zs.width < cs.width ||
            st.zs.height < cs.height || (linear(st.zs) && !native(dev_of(const_cast<FbDev*>(dev)), 2)))
            return pipe_decline(*dev, "verite: depth target");
        c.z_code = static_cast<uint32_t>(stride_code(zp));
        mode |= z_mode(st.ds.depth_func) << kZModeShift | (st.ds.depth_write ? kZWrite : 0u);
        c.z = true;
        if (st.ds.depth_func == PipeCompare::kNever) c.none = true; // Z mode 7 still writes Z with ZBufWrMode
    }
    if (st.ds.stencil && st.zs.valid()) note(dev, "stencil");
    if (st.rs.flags & abi::kPipeRsPolyStipple) note(dev, "polygon stipple");

    pipe::Rect r;
    if (!fixed::clip_rect(st, cs.width, cs.height, r)) c.none = true;
    else c.scissor_x = r.x << 16 | (r.x + r.w), c.scissor_y = r.y << 16 | (r.y + r.h);

    const pipe::Blend& b = st.blend[0];
    if (b.logic) {
        mode |= fixed::logic_rop(b.logic_op);
    } else {
        mode |= kAluCopy;
        if (b.enable) {
            if (b.eq_rgb != abi::PipeBlendEq::kAdd || (dst_alpha && b.eq_a != abi::PipeBlendEq::kAdd)) note(dev, "blend equation");
            if (dst_alpha && (b.src_a != b.src_rgb || b.dst_a != b.dst_rgb)) note(dev, "separate alpha blending");
            if (!(kFactors & bit(b.src_rgb)) || !(kFactors & bit(b.dst_rgb))) note(dev, "blend factor");
            const uint32_t s = blend_code(b.src_rgb, false, dst_alpha), dd = blend_code(b.dst_rgb, true, dst_alpha);
            if (s != kBOne || dd != kBZero) mode |= kBlendEn | s << kBlendSrcShift | dd << kBlendDstShift;
        }
    }
    c.pmask = fixed::plane_mask(cs.fmt, b.color_mask);
    if (c.dst_fmt == kFmt332) {
        const uint32_t m = b.color_mask;
        const uint32_t p = (m & 1u ? 0xe0u : 0u) | (m & 2u ? 0x1cu : 0u) | (m & 4u ? 0x03u : 0u);
        c.pmask = p * 0x01010101u;
    }

    // TranspReject drops alpha <= threshold
    switch (f.alpha_func) {
    case PipeCompare::kAlways: break;
    case PipeCompare::kNever: mode |= kTranspReject, c.thres = 255; break;
    case PipeCompare::kGreater: mode |= kTranspReject, c.thres = fixed::unorm8(f.alpha_ref); break;
    case PipeCompare::kGreaterEqual:
        if (const uint32_t ref = fixed::unorm8(f.alpha_ref)) mode |= kTranspReject, c.thres = ref - 1;
        break;
    default: note(dev, "alpha test function");
    }
    if (f.fog != abi::PipeFog::kOff) { // vertex fog: the T&L layer's factor in the specular alpha, 255 is none
        mode |= kFogEn, c.fog_on = true;
        c.fog = fixed::unorm8(f.fog_color[0]) << 16 | fixed::unorm8(f.fog_color[1]) << 8 | fixed::unorm8(f.fog_color[2]);
    }
    c.dst_mode = mode;

    const uint32_t units = tnl::tex_units(st);
    if (units & ~1u) note(dev, "texture units");
    const bool sum = pipe::color_sum(f);
    if (units & 1u) {
        const pipe::TexBinding& tb = st.tex[1][0];
        const pipe::Texture& t = tb.tex;
        const pipe::Sampler& sm = tb.samp;
        Layout l;
        c.fmt = dst_format(t.fmt);
        if (!c.fmt || (t.target != PipeTexTarget::k2D && t.target != PipeTexTarget::k1D) || !t.driver_layout ||
            !l.init(t.fmt, t.width, t.height, t.levels))
            return pipe_decline(*dev, "verite: texture", static_cast<uint32_t>(t.fmt));
        if (!texenv(f.unit[0].env, has_alpha(t.fmt), c)) note(dev, "texture environment"), c.src_mode = kFuncModulate << kSrcFuncShift, c.white = c.opaque = false;
        c.tex = c.src_mode != 0;
        if (sum && c.tex) note(dev, "separate specular colour with a texture");
        c.base = t.base_level < t.levels ? t.base_level : t.levels - 1;
        c.w = fm::max(t.width >> c.base, 1u), c.h = fm::max(t.height >> c.base, 1u);
        // No level of detail unit: the driver selects a level and the filter per triangle
        if (sm.mip != abi::PipeMipFilter::kNone && sm.max_lod > 0.0f) {
            const uint32_t last = fm::min(t.max_level + 1, t.levels);
            c.levels = last > c.base ? last - c.base : 1u;
        }
        c.min_lod = sm.min_lod, c.max_lod = fm::min(sm.max_lod, c.levels > 1 ? static_cast<float>(c.levels - 1) : sm.max_lod);
        c.filter_mag = sm.mag == abi::PipeFilter::kLinear ? kSrcFilter : 0u;
        c.filter_min = tnl::min_filter(sm) == abi::PipeFilter::kLinear ? kSrcFilter : 0u;
        // lambda clamped to one side of 0 has one filter
        if (c.max_lod <= 0.0f) c.filter_min = c.filter_mag;
        else if (c.min_lod > 0.0f) c.filter_mag = c.filter_min;
        if (sm.mip == abi::PipeMipFilter::kLinear && c.levels > 1) note(dev, "trilinear filter");
        if (c.levels > 1 || c.filter_mag != c.filter_min) c.per_tri = true, note(dev, "texture level of detail per triangle");
        if (sm.lod_bias != 0.0f && (c.levels > 1 || c.filter_mag != c.filter_min)) note(dev, "texture level of detail bias");
        c.src_mode |= c.filter_mag;
        const bool nearest = !c.filter_mag && !c.filter_min;
        for (uint32_t i = 0; i < 2; ++i) {
            const PipeWrap wr = i && t.target == PipeTexTarget::k1D ? PipeWrap::kRepeat : sm.wrap[i];
            if (wr == PipeWrap::kRepeat) continue;
            if (wr != PipeWrap::kClampToEdge && wr != PipeWrap::kClamp) note(dev, "texture wrap");
            else if (wr == PipeWrap::kClamp && !nearest) note(dev, "GL_CLAMP with a linear filter");
            if (wr != PipeWrap::kMirroredRepeat) c.src_mode |= i ? kSrcVClamp : kSrcUClamp;
        }
        c.src_mode |= c.fmt;
        for (uint32_t i = 0; i < c.levels; ++i)
            c.tex_addr[i] = local(t.mem.vram) + l.off[c.base + i], c.tex_code[i] = static_cast<uint32_t>(stride_code(l.pitch[c.base + i]));
    }
    c.spec_add = sum && !c.tex;
    c.vfmt = vertex_format(c.tex ? (c.z ? kXyzUvq : kXyUvq) : (c.z ? kXyz : kXy), c.fog_on ? kKaf : kKa);
    return true;
}

void emit_level(VeriteDev* d, const Ctx& c, uint32_t level, uint32_t filter) {
    const uint32_t w = fm::max(c.w >> level, 1u), h = fm::max(c.h >> level, 1u);
    spr(d, kSrcBase, c.tex_addr[level]);
    spr(d, kSrcMask, (h - 1) << 16 | (w - 1));
    spr(d, kStride, c.tex_code[level] | c.dst_code << 8 | c.z_code << 16);
    spr(d, kSrcMode, (c.src_mode & ~kSrcFilter) | filter);
    uv_scale(d, w << 16, h << 16);
}

void emit_context(VeriteDev* d, const Ctx& c) {
    spr(d, kDstBase, c.dst_base), spr(d, kDstFmt, c.dst_fmt), spr(d, kZBase, c.z_base), spr(d, kDstMode, c.dst_mode);
    spr(d, kPMask, c.pmask), spr(d, kFogColor, c.fog), spr(d, kAlphaThres, c.thres);
    if (c.tex) {
        emit_level(d, c, 0, c.src_mode & kSrcFilter);
    } else { // no texture: the source is the colour
        spr(d, kStride, c.dst_code << 8 | c.z_code << 16);
        spr(d, kSrcBase, c.dst_base), spr(d, kSrcMask, 0), spr(d, kSrcMode, 0);
    }
    spr(d, kScissorX, c.scissor_x), spr(d, kScissorY, c.scissor_y);
}

// Level of a triangle from its texel to pixel area ratio, nearest with GL's rounding; the filter of its side of lambda 0
void choose_level(VeriteDev* d, const Ctx& c, const float (*xy)[2], const float (*uv)[2]) {
    const float ex = xy[1][0] - xy[0][0], ey = xy[1][1] - xy[0][1], fx = xy[2][0] - xy[0][0], fy = xy[2][1] - xy[0][1];
    const float tw = static_cast<float>(c.w), th = static_cast<float>(c.h);
    const float eu = (uv[1][0] - uv[0][0]) * tw, ev = (uv[1][1] - uv[0][1]) * th, fu = (uv[2][0] - uv[0][0]) * tw, fv = (uv[2][1] - uv[0][1]) * th;
    const float apix = fm::fabs(ex * fy - ey * fx), atex = fm::fabs(eu * fv - ev * fu);
    float lambda = apix > 0.0f && atex > apix ? 0.5f * fm::log2(atex / apix) : 0.0f;
    lambda = fm::clamp(lambda, c.min_lod, c.max_lod);
    const uint32_t level = c.levels > 1 ? static_cast<uint32_t>(fm::clamp(fm::ceil(lambda + 0.5f) - 1.0f, 0.0f, static_cast<float>(c.levels - 1))) : 0u;
    emit_level(d, c, level, lambda > 0.0f ? c.filter_min : c.filter_mag);
}

void unpack(uint32_t argb, float* rgba) {
    rgba[0] = static_cast<float>(argb >> 16 & 255u), rgba[1] = static_cast<float>(argb >> 8 & 255u);
    rgba[2] = static_cast<float>(argb & 255u), rgba[3] = static_cast<float>(argb >> 24);
}

} // namespace

bool verite_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    VeriteDev* d = dev_of(self);
    if (d->dead || !d->uc_running) return pipe_decline(*self, "verite: engine not running");
    Ctx c;
    if (!build_context(self, st, c)) return false;
    if (c.none || b.verts < 3) return true;
    emit_context(d, c);
    const uint32_t words = vertex_words(c.vfmt);
    for (uint32_t i = 0; i + 3 <= b.verts; i += 3) {
        float xy[3][2], uv[3][2], q[3], qmax = 0.0f;
        for (uint32_t k = 0; k < 3; ++k) {
            const tnl::Vertex& v = b.vertex(i + k);
            xy[k][0] = v.x, xy[k][1] = v.y;
            q[k] = v.rhw, uv[k][0] = uv[k][1] = 0.0f;
            if (c.tex) { // the microcode interpolates U Q, V Q and Q and divides per pixel
                const float* tc = b.tex(i + k, 0);
                const float tq = tc[3] != 0.0f ? tc[3] : 1.0f;
                uv[k][0] = tc[0] / tq, uv[k][1] = tc[1] / tq, q[k] = v.rhw * tq;
            }
            qmax = fm::max(qmax, fm::fabs(q[k]));
        }
        if (c.per_tri) choose_level(d, c, xy, uv);
        const float qs = qmax > 0.0f ? 1.0f / qmax : 1.0f;
        cmd(d, c.vfmt << 16 | kCmdTriangle);
        for (uint32_t k = 0; k < 3; ++k) {
            const tnl::Vertex& v = b.vertex(i + k);
            float col[4], spec[4];
            unpack(v.argb, col), unpack(v.spec, spec);
            if (c.spec_add) // the pixel engine saturates after the interpolation
                for (uint32_t j = 0; j < 3; ++j) col[j] += spec[j];
            if (c.white) col[0] = col[1] = col[2] = 255.0f;
            if (c.opaque) col[3] = 255.0f;
            uint32_t out[12], n = 0;
            out[n++] = fm::bits(col[0]), out[n++] = fm::bits(col[3]), out[n++] = fm::bits(col[1]), out[n++] = fm::bits(col[2]);
            if (c.fog_on) out[n++] = fm::bits(spec[3]);
            out[n++] = fm::bits(xy[k][0] - 0.5f), out[n++] = fm::bits(xy[k][1] - 0.5f); // the engine samples at integer positions
            if (c.z) out[n++] = fm::bits(fm::clamp(v.z, 0.0f, 1.0f) * 65535.0f);
            if (c.tex) out[n++] = fm::bits(uv[k][0]), out[n++] = fm::bits(uv[k][1]), out[n++] = fm::bits(q[k] * qs);
            cmd_words(d, out, words);
        }
        ++d->triangles;
    }
    return true;
}

namespace {

bool verite_pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& clr) {
    VeriteDev* d = dev_of(self);
    if (d->dead || !d->uc_running) return pipe_decline(*self, "verite: engine not running");
    const bool all = clr.mask & abi::kPipeClearNoMasks;
    pipe::Rect r;
    if (const pipe::Surface& s = st.color[0]; (clr.mask & abi::kPipeClearColor) && st.ncolor && s.valid()) {
        uint32_t addr, pitch;
        const uint32_t fmt = dst_format(s.fmt);
        if (!fmt || !surface_at(s, addr, pitch)) return pipe_decline(*self, "verite: clear target", static_cast<uint32_t>(s.fmt));
        const uint32_t m = all ? 15u : st.blend[0].color_mask;
        uint32_t pmask = fixed::plane_mask(s.fmt, m);
        if (fmt == kFmt332) pmask = ((m & 1u ? 0xe0u : 0u) | (m & 2u ? 0x1cu : 0u) | (m & 4u ? 0x03u : 0u)) * 0x01010101u;
        const uint32_t cpp = pipe::fmt_info(s.fmt).bytes;
        const uint32_t px = pack_pixel(fmt, clr.color);
        if (fixed::clip_rect(st, s.width, s.height, r) &&
            !(linear(s) ? fill_cpu(d, addr, pitch, cpp, r.x, r.y, r.w, r.h, px, pmask) : fill_rect(d, {addr, pitch, fmt, cpp}, r.x, r.y, r.w, r.h, px, pmask)))
            return pipe_decline(*self, "verite: clear");
    }
    if (const pipe::Surface& s = st.zs; (clr.mask & abi::kPipeClearDepth) && s.valid() && (all || st.ds.depth_write)) {
        uint32_t addr, pitch;
        if (s.fmt != PipeFmt::kZ16Unorm || !surface_at(s, addr, pitch) || (addr & 3u)) return pipe_decline(*self, "verite: clear depth target");
        const uint32_t z = static_cast<uint32_t>(fm::clamp(clr.depth, 0.0f, 1.0f) * 65535.0f + 0.5f); // verite_ioctl.c:558
        if (fixed::clip_rect(st, s.width, s.height, r) &&
            !(linear(s) ? fill_cpu(d, addr, pitch, 2, r.x, r.y, r.w, r.h, z, ~0u) : fill_rect(d, {addr, pitch, kFmt565, 2}, r.x, r.y, r.w, r.h, z, ~0u)))
            return pipe_decline(*self, "verite: clear depth");
    }
    return true;
}

// Depth buffers in rows of an encodable pitch, read and written by the driver in the engine's order
uint64_t verite_pipe_zs_size(FbDev*, PipeFmt fmt, uint32_t w, uint32_t h, uint32_t) {
    return fmt == PipeFmt::kZ16Unorm && w <= kMaxCoord && h <= kMaxCoord ? uint64_t{z_pitch(w)} * h : 0;
}

uint64_t verite_pipe_tex_size(FbDev*, const pipe::Texture& t) {
    if (t.depth != 1 || t.samples > 1 || (t.target != PipeTexTarget::k2D && t.target != PipeTexTarget::k1D)) return 0;
    if (t.fmt == PipeFmt::kZ16Unorm) {
        if (t.levels != 1 || t.width > kMaxCoord || t.height > kMaxCoord || !z_pitch(t.width)) return 0;
        return uint64_t{z_pitch(t.width)} * t.height;
    }
    const uint32_t max = 1u << kMaxTexLog2;
    Layout l;
    if (!fixed::pow2(t.width) || !fixed::pow2(t.height) || t.width > max || t.height > max ||
        t.levels > fixed::log2_floor(t.width > t.height ? t.width : t.height) + 1 || !l.init(t.fmt, t.width, t.height, t.levels))
        return 0;
    return l.off[t.levels];
}

// Pixels are big-endian in an engine word (the left one in the high bits); the aperture swaps by the screen's mode
uint32_t eng_word(VeriteDev* d, uint32_t addr) { return aperture_word(d->aperture, abi::le32_to_cpu(*word_at(d, addr))); }
void eng_put(VeriteDev* d, uint32_t addr, uint32_t e) { *word_at(d, addr) = abi::cpu_to_le32(aperture_word(d->aperture, e)); }

// Bytes of pixels of cpp bytes (little-endian values) to or from local memory at addr
void pixel_bytes(VeriteDev* d, uint32_t addr, uint8_t* data, uint32_t n, uint32_t cpp, bool write) {
    for (uint32_t i = 0; i < n;) {
        const uint32_t a = addr + i, wa = a & ~3u;
        uint32_t e = eng_word(d, wa);
        const uint32_t end = fm::min(n, i + 4 - (a & 3u));
        for (; i < end; ++i) {
            const uint32_t k = (addr + i) & 3u, shift = 24 - 8 * k;
            const uint32_t src = i - i % cpp + (cpp - 1 - i % cpp); // the pixel's bytes reversed
            if (write) e = (e & ~(0xffu << shift)) | uint32_t{data[src]} << shift;
            else data[src] = static_cast<uint8_t>(e >> shift);
        }
        if (write) eng_put(d, wa, e);
    }
}

bool tex_rows(VeriteDev* d, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
              uint8_t* data, bool write) {
    const uint32_t cpp = pipe::fmt_info(t.fmt).bytes;
    const bool cpu = !t.driver_layout && !t.driver_zs; // rows as the CPU sees them
    uint32_t pitch, base = 0;
    if (cpu) {
        pitch = t.pitch ? t.pitch : t.width * cpp;
    } else if (t.fmt == PipeFmt::kZ16Unorm) {
        pitch = z_pitch(t.width);
    } else {
        Layout l;
        if (!l.init(t.fmt, t.width, t.height, t.levels) || level >= t.levels) return false;
        pitch = l.pitch[level], base = l.off[level];
    }
    const uint64_t start = t.mem.vram + base;
    if (layer || !w || !h || !pitch || start + uint64_t{y + h - 1} * pitch + uint64_t{x + w} * cpp > d->base.vram_bytes) return false;
    verite_wait_idle(&d->base);
    auto* mem = reinterpret_cast<volatile uint8_t*>(d->base.pixels);
    for (uint32_t j = 0; j < h; ++j, data += w * cpp) {
        const uint64_t at = start + uint64_t{y + j} * pitch + x * cpp;
        if (!cpu) pixel_bytes(d, local(at), data, w * cpp, cpp, write);
        else if (write) for (uint32_t i = 0; i < w * cpp; ++i) mem[at + i] = data[i];
        else for (uint32_t i = 0; i < w * cpp; ++i) data[i] = mem[at + i];
    }
    return true;
}

// Texel of a level in the engine's order, for apertures of another pixel size (pitch as in Layout)
void engine_texel(const pipe::TexelView& v, uint32_t x, uint32_t y, uint32_t, float out[4]) {
    VeriteDev* d = static_cast<VeriteDev*>(const_cast<void*>(v.ctx));
    const uint32_t cpp = pipe::fmt_info(v.fmt).bytes;
    const uint32_t a = local(v.off + uint64_t{y} * stride_fit(v.width * cpp) + x * cpp), k = a & 3u;
    const uint32_t e = eng_word(d, a & ~3u) >> (32 - 8 * (k + cpp)); // the left pixel in the high bits
    const uint8_t b[4] = {static_cast<uint8_t>(e), static_cast<uint8_t>(e >> 8), static_cast<uint8_t>(e >> 16), static_cast<uint8_t>(e >> 24)};
    if (!gpu::sw::texel_unpack(v.fmt, b, out)) out[0] = out[1] = out[2] = 0.0f, out[3] = 1.0f;
}

bool verite_pipe_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
                           uint32_t h, const void* data) {
    return tex_rows(dev_of(self), t, level, layer, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true);
}
bool verite_pipe_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
                          uint32_t h, void* data) {
    return tex_rows(dev_of(self), t, level, layer, x, y, w, h, static_cast<uint8_t*>(data), false);
}

// Copies of one format and size by Next_Bitblt; gpu-srv does the others
bool verite_pipe_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr,
                      abi::PipeFilter, bool mirror_x, bool mirror_y) {
    uint32_t da, dp, sa, sp;
    const uint32_t cpp = pipe::fmt_info(ds.fmt).bytes;
    if (mirror_x || mirror_y || ds.fmt != ss.fmt || dr.w != sr.w || dr.h != sr.h || (cpp != 1 && cpp != 2 && cpp != 4))
        return pipe_decline(*self, "blit: scaled, mirrored or converting");
    VeriteDev* d = dev_of(self);
    if (ds.driver_zs || ss.driver_zs || !surface_at(ds, da, dp) || !surface_at(ss, sa, sp)) return pipe_decline(*self, "blit: layout");
    // linear rows in the CPU's order, the driver's in the engine's: both the same at the aperture's pixel size
    const bool cpu = linear(ds) && !native(d, cpp);
    if (cpu != (linear(ss) && !native(d, cpp))) return pipe_decline(*self, "blit: byte orders");
    const bool ok = cpu ? copy_cpu(d, da, dp, dr.x, dr.y, sa, sp, sr.x, sr.y, sr.w, sr.h, cpp)
                        : copy_rect(d, {da, dp, 0, cpp}, dr.x, dr.y, {sa, sp, 0, cpp}, sr.x, sr.y, sr.w, sr.h);
    return ok || pipe_decline(*self, "blit: engine");
}

void verite_pipe_caps(FbDev*, abi::PipeCaps& c) {
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed);
    c.features = abi::kPipeFeatHw;
    c.max_tex_size = 1u << kMaxTexLog2, c.max_fs_units = 1, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(64.0f);
    c.env_ops = bit(PipeEnvOp::kReplace) | bit(PipeEnvOp::kModulate) | bit(PipeEnvOp::kInterpolate);
    c.blend_src = c.blend_dst = kFactors;
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd);
    c.stencil_ops = 0;
    c.tex_wraps = bit(PipeWrap::kRepeat) | bit(PipeWrap::kClampToEdge) | bit(PipeWrap::kClamp);
    c.fixed_flags = abi::kPipeFixedLogicOp | abi::kPipeFixedColorMask;
}

uint32_t verite_pipe_fmt_caps(FbDev*, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    if (dst_format(f)) c |= abi::kFmtCapFilter | abi::kFmtCapRender | abi::kFmtCapBlend;
    if (dst_format(f) && pipe::fmt_texture_by_caps(f)) c |= abi::kFmtCapTexture; // V2200 SrcFmt 1: 3-3-2
    return f == PipeFmt::kZ16Unorm ? c | abi::kFmtCapRender : c;
}

} // namespace

// FbDev::fixed_exact: the notes of build_context, except closest modes of common paths (docs/gpu-3d-interface.md)
bool verite_fixed_exact(FbDev* self, const pipe::State& st) {
    static const char* const kKept[] = {"texture level of detail per triangle", "trilinear filter", "GL_CLAMP with a linear filter", nullptr};
    return fixed_exact_by_notes(*self, [&] {
        Ctx c;
        build_context(self, st, c);
    }, kKept);
}

// FbDev::cpu_tex_view: levels in rows at the aperture's pixel size, texels in the engine's order otherwise
bool verite_cpu_tex_view(FbDev* self, const pipe::Texture& t, uint32_t level, pipe::TexelView& v) {
    Layout l;
    if (!t.driver_layout || !l.init(t.fmt, t.width, t.height, t.levels) || level >= t.levels) return false;
    VeriteDev* d = dev_of(self);
    v.off = t.mem.vram + l.off[level], v.slice = l.off[level + 1] - l.off[level], v.fmt = t.fmt;
    v.width = fixed::mip_dim(t.width, level), v.height = fixed::mip_dim(t.height, level);
    if (native(d, l.cpp)) v.pitch = l.pitch[level];
    else v.texel = engine_texel, v.ctx = d;
    return v.off + uint64_t{l.pitch[level]} * v.height <= self->vram_bytes;
}

void init_pipe(FbDev& b) {
    b.pipe_caps = verite_pipe_caps, b.pipe_fmt_caps = verite_pipe_fmt_caps;
    b.pipe_tex_size = verite_pipe_tex_size, b.pipe_tex_write = verite_pipe_tex_write, b.pipe_tex_read = verite_pipe_tex_read;
    b.pipe_zs_size = verite_pipe_zs_size;
    b.tnl_coord_min = -32767.0f, b.tnl_coord_max = 32767.0f; // the microcode's range
    b.pipe_clear = verite_pipe_clear, b.pipe_blit = verite_pipe_blit, b.draw_tris = verite_draw_tris;
    b.fixed_exact = verite_fixed_exact, b.cpu_tex_view = verite_cpu_tex_view;
}

} // namespace fb::verite
