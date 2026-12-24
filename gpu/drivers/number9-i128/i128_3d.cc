// Number Nine Revolution IV (T2R4): fixed-function triangles of the shared T&L layer, textures, clears and copies
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/number9-i128/state.h"

#include "core/shader/fmath.h"
#include "drivers/common/fixed_util.h"

namespace fb::i128 {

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

constexpr uint32_t bit(auto e) { return 1u << static_cast<uint32_t>(e); }

uint32_t compare(PipeCompare f) {
    constexpr uint8_t kCmp[8] = {kCmpNever, kCmpLess, kCmpEqual, kCmpLequal, kCmpGreater, kCmpNotequal, kCmpGequal, kCmpAlways};
    return kCmp[static_cast<uint32_t>(f) & 7u];
}

// Blend factors of GL 1.1: codes 2 and 3 are the destination colour for the source, the source colour for the destination
constexpr uint32_t kSrcFactors = bit(PipeBlendFactor::kZero) | bit(PipeBlendFactor::kOne) | bit(PipeBlendFactor::kDstColor) |
                                 bit(PipeBlendFactor::kOneMinusDstColor) | bit(PipeBlendFactor::kSrcAlpha) |
                                 bit(PipeBlendFactor::kOneMinusSrcAlpha) | bit(PipeBlendFactor::kDstAlpha) | bit(PipeBlendFactor::kOneMinusDstAlpha);
constexpr uint32_t kDstFactors = bit(PipeBlendFactor::kZero) | bit(PipeBlendFactor::kOne) | bit(PipeBlendFactor::kSrcColor) |
                                 bit(PipeBlendFactor::kOneMinusSrcColor) | bit(PipeBlendFactor::kSrcAlpha) |
                                 bit(PipeBlendFactor::kOneMinusSrcAlpha) | bit(PipeBlendFactor::kDstAlpha) | bit(PipeBlendFactor::kOneMinusDstAlpha);

uint32_t blend_code(PipeBlendFactor f) {
    switch (f) {
    case PipeBlendFactor::kZero: return kBlendZero;
    case PipeBlendFactor::kSrcColor:
    case PipeBlendFactor::kDstColor: return kBlendOther;
    case PipeBlendFactor::kOneMinusSrcColor:
    case PipeBlendFactor::kOneMinusDstColor: return kBlendOmOther;
    case PipeBlendFactor::kSrcAlpha: return kBlendSrcAlpha;
    case PipeBlendFactor::kOneMinusSrcAlpha: return kBlendOmSrcAlpha;
    case PipeBlendFactor::kDstAlpha: return kBlendDstAlpha;
    case PipeBlendFactor::kOneMinusDstAlpha: return kBlendOmDstAlpha;
    default: return kBlendOne;
    }
}

bool is_primary(uint32_t src) { return src == static_cast<uint32_t>(PipeEnvSrc::kPrimary) || src == static_cast<uint32_t>(PipeEnvSrc::kPrevious); }
bool is_texture(uint32_t src) { return src == static_cast<uint32_t>(PipeEnvSrc::kTexture) || src == static_cast<uint32_t>(PipeEnvSrc::kTexture0); }
constexpr uint32_t kOpColor = static_cast<uint32_t>(PipeEnvOperand::kColor), kOpAlpha = static_cast<uint32_t>(PipeEnvOperand::kAlpha);

// Texture environment of the one unit as RSL / RM / DAB and ASL / AMD:
//            texel     modulate    decal
//   rgb      Ct        CfCt        Cf(1-At)+CtAt
//   alpha    At        AfAt        (ASL) Af
// RSL and ASL take the vertex value alone. False: the hardware has no such environment.
bool texenv(const abi::PipeTexEnv& e, uint32_t& tex, uint32_t& ctrl, uint32_t& ac) {
    const auto op_rgb = static_cast<PipeEnvOp>(e.op_rgb), op_a = static_cast<PipeEnvOp>(e.op_a);
    bool ok = !e.shift_rgb && !e.shift_a;
    auto modulate = [](const uint32_t* src, const uint32_t* opnd, uint32_t want) {
        return opnd[0] == want && opnd[1] == want && ((is_texture(src[0]) && is_primary(src[1])) || (is_primary(src[0]) && is_texture(src[1])));
    };
    if (op_rgb == PipeEnvOp::kReplace && e.operand_rgb[0] == kOpColor && is_texture(e.src_rgb[0])) {
    } else if (op_rgb == PipeEnvOp::kReplace && e.operand_rgb[0] == kOpColor && is_primary(e.src_rgb[0])) {
        ctrl |= kTcRsl;
    } else if (op_rgb == PipeEnvOp::kModulate && modulate(e.src_rgb, e.operand_rgb, kOpColor)) {
        tex |= kTxRm;
    } else if (op_rgb == PipeEnvOp::kInterpolate && is_texture(e.src_rgb[0]) && is_primary(e.src_rgb[1]) && is_texture(e.src_rgb[2]) &&
               e.operand_rgb[0] == kOpColor && e.operand_rgb[1] == kOpColor && e.operand_rgb[2] == kOpAlpha) {
        ac |= kAcDab;
    } else {
        ok = false, tex |= kTxRm;
    }
    if (op_a == PipeEnvOp::kReplace && e.operand_a[0] == kOpAlpha && is_texture(e.src_a[0])) {
    } else if (op_a == PipeEnvOp::kReplace && e.operand_a[0] == kOpAlpha && is_primary(e.src_a[0])) {
        ac |= kAcAsl;
    } else if (op_a == PipeEnvOp::kModulate && modulate(e.src_a, e.operand_a, kOpAlpha)) {
        ac |= kAcAmd;
    } else {
        ok = false, ac |= kAcAmd;
    }
    return ok;
}

// Modulated alpha is (At Af + 128) >> 8 (GPLGPU de3d_texel_pipe.v): the reference whose threshold in the product, 256 k
// + or - 128, is nearest GL's for alpha rounded to 8 bits, 255 ref + or - 127.5 (GL 2.1 section 4.1.4)
uint32_t modulated_ref(PipeCompare func, uint32_t ref) {
    const bool below = func == PipeCompare::kLess || func == PipeCompare::kGreaterEqual || func == PipeCompare::kEqual || func == PipeCompare::kNotEqual;
    return (255 * ref + (below ? 128 : 127)) / 256;
}

uint32_t field(float v, uint32_t max) { return static_cast<uint32_t>(fm::iround(fm::clamp(v, 0.0f, 1.0f) * static_cast<float>(max))); }

} // namespace

bool Layout::init(PipeFmt fmt, uint32_t w, uint32_t h, uint32_t n) {
    const pipe::FmtInfo& fi = pipe::fmt_info(fmt);
    cpp = fi.bytes, levels = n;
    if (!w || !h || !n || n > kMaxLevels || fi.compressed || (cpp != 1 && cpp != 2 && cpp != 4)) return false;
    pitch0 = 16;
    for (uint32_t l = 0; l < n; ++l)
        if (!l || h >> l > 1) pitch0 = fm::max(pitch0, fixed::align_to(fm::max(w >> l, 1u) * cpp, 16) << l);
    off[0] = 0;
    for (uint32_t l = 0; l < n; ++l) off[l + 1] = off[l] + fixed::align_to((pitch0 >> l) * fm::max(h >> l, 1u) + kTexGuard, 16);
    return true;
}

uint32_t texel_format(PipeFmt fmt) {
    switch (fmt) {
    case PipeFmt::kB8G8R8A8Unorm: return kTf8888;
    case PipeFmt::kB5G6R5Unorm: return kTf565;
    case PipeFmt::kB4G4R4A4Unorm: return kTf4444;
    case PipeFmt::kB5G5R5A1Unorm: return kTf1555;
    case PipeFmt::kB2G3R3Unorm: return kTf332; // 8 bpt 0332, 3D_CTRL P8 clear (manual 5-75)
    default: return 0;
    }
}

bool target_format(PipeFmt fmt, uint32_t& dsize, uint32_t& cpp) {
    switch (fmt) {
    case PipeFmt::kB8G8R8A8Unorm: return dsize = kDsize8888, cpp = 4, true;
    case PipeFmt::kB5G6R5Unorm: return dsize = kDsize565, cpp = 2, true;
    case PipeFmt::kB5G5R5A1Unorm: return dsize = kDsize1555, cpp = 2, true;
    default: return false;
    }
}

uint32_t pack_pixel(PipeFmt fmt, const float* c) {
    switch (fmt) {
    case PipeFmt::kB5G6R5Unorm: return field(c[0], 31) << 11 | field(c[1], 63) << 5 | field(c[2], 31);
    case PipeFmt::kB5G5R5A1Unorm: return field(c[3], 1) << 15 | field(c[0], 31) << 10 | field(c[1], 31) << 5 | field(c[2], 31);
    default: return fixed::pack_constant(c);
    }
}

// Origin and pitch of a linear surface or of a level of a texture in the driver's layout
bool surface_at(const pipe::Surface& s, uint32_t& off, uint32_t& pitch) {
    const uint32_t cpp = pipe::fmt_info(s.fmt).bytes;
    if (s.tiling || s.driver_zs || s.samples > 1 || s.layer || s.mem.vram > UINT32_MAX) return false;
    if (s.pitch) {
        off = static_cast<uint32_t>(s.mem.vram), pitch = s.pitch;
    } else if (s.fmt == PipeFmt::kZ16Unorm || s.fmt == PipeFmt::kZ24UnormS8Uint) {
        off = static_cast<uint32_t>(s.mem.vram), pitch = fixed::align_to(s.tex_width * cpp, 16);
    } else {
        Layout l;
        if (!l.init(s.fmt, s.tex_width, s.tex_height, s.levels) || s.level >= s.levels) return false;
        off = static_cast<uint32_t>(s.mem.vram) + l.off[s.level], pitch = fm::max(l.pitch(s.level), 16u);
    }
    return !(off & 15u) && !(pitch & 15u) && pitch >= s.width * cpp && pitch <= kMax2dX * cpp && s.width && s.height &&
           s.width <= kMaxTarget && s.height <= kMaxTarget;
}

bool build_context(const FbDev* dev, const pipe::State& st, Ctx3d& c) {
    c = {};
    if (!st.ncolor || !st.color[0].valid()) return pipe_decline(*dev, "i128: no colour target");
    const pipe::Surface& cs = st.color[0];
    uint32_t dsize, cpp;
    if (!target_format(cs.fmt, dsize, cpp) || !surface_at(cs, c.dorg, c.dptch)) return pipe_decline(*dev, "i128: colour target", static_cast<uint32_t>(cs.fmt));
    c.width = cs.width, c.height = cs.height;
    c.buf_ctrl = dsize << kDsizeShift;
    const pipe::Fixed& f = *st.ff;

    // Depth follows the colour: 24 bits in 32 bit words at 32 bpp, 16 bits at 16 bpp; no stencil. With the depth test the
    // hither and yon comparators are live: they always pass.
    c.ctrl = kTcSh | kTcZs;
    const PipeFmt zf = cpp == 4 ? PipeFmt::kZ24UnormS8Uint : PipeFmt::kZ16Unorm;
    if (st.zs.valid() && st.ds.depth_test) {
        if (st.zs.fmt != zf) note(dev, "depth buffer of another size than the colour pixels");
        else if (!surface_at(st.zs, c.zorg, c.zptch) || st.zs.width < cs.width || st.zs.height < cs.height) return pipe_decline(*dev, "i128: depth target");
        else
            c.zbits = cpp == 4 ? 24 : 16,
            c.ctrl |= kTcZe | compare(st.ds.depth_func) << kTcZopShift | kCmpAlways << kTcYopShift | kCmpAlways << kTcHopShift | (st.ds.depth_write ? 0u : kTcZro);
    }
    if (st.ds.stencil && st.zs.valid()) note(dev, "stencil");
    if (st.rs.flags & abi::kPipeRsPolyStipple) note(dev, "polygon stipple");

    pipe::Rect r;
    if (!fixed::clip_rect(st, cs.width, cs.height, r)) c.none = true;
    else c.clptl = r.x << 16 | r.y, c.clpbr = (r.x + r.w - 1) << 16 | (r.y + r.h - 1);

    // Blending, logic operations, the colour mask
    const pipe::Blend& b = st.blend[0];
    uint32_t rop = kRopCopy;
    const uint32_t channels = cs.fmt == PipeFmt::kB5G6R5Unorm ? 7u : 15u, mask = b.color_mask & channels;
    if (b.logic) {
        rop = fixed::logic_rop(b.logic_op);
    } else if (b.enable) {
        if (b.eq_rgb != abi::PipeBlendEq::kAdd || b.eq_a != abi::PipeBlendEq::kAdd) note(dev, "blend equation");
        if (b.src_a != b.src_rgb || b.dst_a != b.dst_rgb) note(dev, "separate alpha blending");
        const bool src_ok = kSrcFactors & bit(b.src_rgb), dst_ok = kDstFactors & bit(b.dst_rgb);
        if (!src_ok || !dst_ok) note(dev, "blend factor");
        const uint32_t s = src_ok ? blend_code(b.src_rgb) : kBlendOne, d = dst_ok ? blend_code(b.dst_rgb) : kBlendZero;
        if (s != kBlendOne || d != kBlendZero) c.acntrl |= kAcBe | s << kAcSrcShift | d << kAcDstShift; // ONE is 255/256 in the blender
    }
    if (!mask) rop = kRopNoop;
    else if (mask != channels) note(dev, "colour mask");
    c.cmd = kOpcTrian3d | rop << kRopShift | kClipIn;
    // A 565 target has no alpha: the destination alpha comes from ALPHA[15:8] (else from the top bits of red)
    if (cs.fmt == PipeFmt::kB5G6R5Unorm) c.acntrl |= kAcDre, c.alpha |= 0xffu << 8;
    if (f.alpha_func != PipeCompare::kAlways) c.acntrl |= kAcAen | compare(f.alpha_func) << kAcAopShift, c.alpha |= fixed::unorm8(f.alpha_ref) << 16;
    if (pipe::color_sum(f)) c.ctrl |= kTcSpe, c.spec = true;
    if (f.fog != abi::PipeFog::kOff) { // vertex fog: the T&L layer's factor in the specular alpha
        c.ctrl |= kTcFen, c.spec = true;
        c.fog_col = fixed::unorm8(f.fog_color[0]) << 16 | fixed::unorm8(f.fog_color[1]) << 8 | fixed::unorm8(f.fog_color[2]);
    }

    // The texture of unit 0
    const uint32_t units = tnl::tex_units(st);
    if (units & ~1u) note(dev, "texture units");
    if (!(units & 1u)) {
        c.ctrl |= kTcRsl, c.acntrl |= kAcAsl;
        return true;
    }
    const pipe::TexBinding& tb = st.tex[1][0];
    const pipe::Texture& t = tb.tex;
    const pipe::Sampler& sm = tb.samp;
    uint32_t tex = kTxTm | kTxPm | kTxUvs | kTxTct;
    if (!texenv(f.unit[0].env, tex, c.ctrl, c.acntrl)) note(dev, "texture environment");
    if ((c.acntrl & kAcAen) && (c.acntrl & kAcAmd)) c.alpha = (c.alpha & ~(0xffu << 16)) | modulated_ref(f.alpha_func, c.alpha >> 16 & 0xff) << 16;
    if ((c.ctrl & kTcRsl) && (c.acntrl & kAcAsl)) return true; // the texel is not seen
    Layout l;
    const uint32_t fmt = texel_format(t.fmt);
    if (!fmt || (t.target != PipeTexTarget::k2D && t.target != PipeTexTarget::k1D) || !t.driver_layout || !l.init(t.fmt, t.width, t.height, t.levels))
        return pipe_decline(*dev, "i128: texture", static_cast<uint32_t>(t.fmt));
    const uint32_t base = t.base_level < t.levels ? t.base_level : t.levels - 1;
    const uint32_t w = fm::max(t.width >> base, 1u), h = fm::max(t.height >> base, 1u);
    c.log2w = fixed::log2_floor(w), c.log2h = fixed::log2_floor(h);
    // The engine selects from the whole chain: level and level of detail clamps have no registers
    uint32_t levels = 1;
    const bool mip = sm.mip != abi::PipeMipFilter::kNone && sm.max_lod > 0.0f;
    if (mip) {
        levels = fm::max(c.log2w, c.log2h) + 1;
        if (base + levels > t.levels || t.max_level < base + levels - 1 || sm.min_lod > 0.0f || sm.max_lod < static_cast<float>(levels - 1)) {
            note(dev, "texture level clamp");
            if (base + levels > t.levels) levels = t.levels - base;
        }
        if (sm.lod_bias != 0.0f) note(dev, "texture level of detail bias");
        if (levels > 1) tex |= kTxMm;
    }
    if (levels > 1 && sm.mip == abi::PipeMipFilter::kLinear) {
        // two passes: the second adds its level with the blender and the equal depth of the first
        if ((c.acntrl & (kAcBe | kAcAen)) || (c.ctrl & kTcFen) || rop != kRopCopy) note(dev, "trilinear filter with blending, alpha test, fog or a raster operation");
        else tex |= kTxMlm, c.trilinear = true;
    }
    const bool nearest = sm.mag == abi::PipeFilter::kNearest && tnl::min_filter(sm) == abi::PipeFilter::kNearest;
    if (sm.mag == abi::PipeFilter::kNearest) tex |= kTxNmg;
    if (tnl::min_filter(sm) == abi::PipeFilter::kNearest) tex |= kTxNmn;
    // TCU / TCV clamp an axis; one CCS bit selects the edge or the border colour for both
    bool edge = false, border = false;
    for (uint32_t i = 0; i < 2; ++i) {
        const PipeWrap wr = i && t.target == PipeTexTarget::k1D ? PipeWrap::kRepeat : sm.wrap[i]; // one row: t is not seen
        if (wr == PipeWrap::kRepeat || wr == PipeWrap::kMirroredRepeat) {
            if (wr != PipeWrap::kRepeat) note(dev, "mirrored texture wrap");
            (i ? c.repeat_v : c.repeat_u) = true;
            continue;
        }
        tex |= i ? kTxTcv : kTxTcu;
        if (wr == PipeWrap::kClampToBorder) border = true;
        else edge = true;
        if (wr == PipeWrap::kClamp && !nearest) note(dev, "GL_CLAMP with a linear filter");
        else if (wr == PipeWrap::kMirrorClampToEdge) note(dev, "mirrored texture clamp");
    }
    if (edge && border) note(dev, "edge and border clamps of one texture");
    if (border) tex |= kTxCcs;
    float bc[4];
    pipe::fmt_border(t.fmt, sm.border, bc);
    c.border = fixed::pack_constant(bc);
    c.last_level = levels - 1;
    c.tex_cntrl = tex | (levels - 1) << kTxMmnShift | c.log2w << kTxSizeXShift | c.log2h << kTxSizeYShift | fmt << kTxFmtShift;
    c.tptch = fm::max(l.pitch(base), 16u);
    for (uint32_t i = 0; i < kMaxLevels; ++i) c.lod[i] = static_cast<uint32_t>(t.mem.vram) + l.off[base + (i < levels ? i : levels - 1)];
    c.tex = true;
    return true;
}

namespace {

// A vertex as the setup engine takes it; u w and v w are linear on the screen like the rest
struct HwVert {
    float x, y, z, w, uw, vw;
    float c[4], s[4]; // ARGB of the colour and of the specular colour with the fog factor
};

uint32_t pack(const float* v) {
    uint32_t r = 0;
    for (int i = 0; i < 4; ++i) r |= fixed::unorm8(v[i]) << (24 - 8 * i);
    return r;
}
void unpack(uint32_t argb, float* o) {
    for (int i = 0; i < 4; ++i) o[i] = static_cast<float>(argb >> (24 - 8 * i) & 255u) / 255.0f;
}

// Half a texel of the level the engine picks per pixel, from the texel to pixel ratio of the triangle (exact for a constant
// scale): texel centres sit at integer coordinates of the selected level, GL's half a texel further. up: the second
// trilinear pass, one level smaller
void uv_bias(const Ctx3d& c, const float (*v)[4], float* bias, uint32_t up) {
    const float w = static_cast<float>(1u << c.log2w), h = static_cast<float>(1u << c.log2h);
    bias[0] = 0.5f / w, bias[1] = 0.5f / h;
    if (!c.last_level) return;
    const float dx1 = v[1][0] - v[0][0], dy1 = v[1][1] - v[0][1], dx2 = v[2][0] - v[0][0], dy2 = v[2][1] - v[0][1];
    const float ds1 = (v[1][2] - v[0][2]) * w, ds2 = (v[2][2] - v[0][2]) * w, dt1 = (v[1][3] - v[0][3]) * h, dt2 = (v[2][3] - v[0][3]) * h;
    const float det = dx1 * dy2 - dx2 * dy1;
    if (det == 0.0f) return;
    const float sx = ds1 * dy2 - ds2 * dy1, tx = dt1 * dy2 - dt2 * dy1, sy = ds2 * dx1 - ds1 * dx2, ty = dt2 * dx1 - dt1 * dx2;
    const float rho2 = fm::max(sx * sx + tx * tx, sy * sy + ty * ty) / (det * det);
    if (!(rho2 > 1.0f) || !fm::isfinite(rho2)) return;
    // the nearest level rounds lambda: floor(log2(2 rho^2)) / 2; trilinear passes take the level below
    int e;
    (void)__builtin_frexpf(c.trilinear ? rho2 : 2.0f * rho2, &e);
    const uint32_t level = fm::min(static_cast<uint32_t>(e - 1) / 2 + up, c.last_level);
    bias[0] = 0.5f / static_cast<float>(1u << (c.log2w > level ? c.log2w - level : 0));
    bias[1] = 0.5f / static_cast<float>(1u << (c.log2h > level ? c.log2h - level : 0));
}

struct Draw {
    I128Dev* d;
    const Ctx3d& c;
    float zscale;
};

// One triangle in the vertex registers, in the order of its vertices that rewrites the fewest of them
void emit(Draw& dr, const HwVert* v) {
    I128Dev* d = dr.d;
    const Ctx3d& c = dr.c;
    uint32_t vals[3][8];
    float uv[3][4], uv2[3][2] = {};
    for (uint32_t i = 0; i < 3; ++i) uv[i][0] = v[i].x, uv[i][1] = v[i].y, uv[i][2] = v[i].uw / v[i].w, uv[i][3] = v[i].vw / v[i].w;
    if (c.tex) {
        float bias[2], bias2[2] = {};
        uv_bias(c, uv, bias, 0);
        if (c.trilinear) uv_bias(c, uv, bias2, 1);
        for (uint32_t k = 0; k < 2; ++k) {
            const bool repeat = k ? c.repeat_v : c.repeat_u;
            const float shift = repeat ? fm::floor(fm::min(uv[0][2 + k], fm::min(uv[1][2 + k], uv[2][2 + k]))) : 0.0f;
            for (uint32_t i = 0; i < 3; ++i) {
                const float t = uv[i][2 + k] - shift;
                uv[i][2 + k] = fm::clamp(t - bias[k], -kMaxVertexUV, kMaxVertexUV), uv2[i][k] = fm::clamp(t - bias2[k], -kMaxVertexUV, kMaxVertexUV);
            }
        }
    }
    // one factor on all w keeps the perspective division: the largest becomes 1
    const float wmax = fm::max(v[0].w, fm::max(v[1].w, v[2].w)), wk = wmax > 0.0f ? 1.0f / wmax : 1.0f;
    for (uint32_t i = 0; i < 3; ++i) {
        vals[i][kVcX] = fm::bits(v[i].x - 0.5f), vals[i][kVcY] = fm::bits(v[i].y - 0.5f); // the engine samples pixel corners
        vals[i][kVcZ] = fm::bits(fm::clamp(v[i].z, 0.0f, 1.0f) * dr.zscale);
        vals[i][kVcW] = fm::bits(fm::clamp(v[i].w * wk, 1.0f / 65536.0f, 1.0f));
        vals[i][kVcC] = pack(v[i].c), vals[i][kVcS] = pack(v[i].s);
        vals[i][kVcU] = fm::bits(uv[i][2]), vals[i][kVcV] = fm::bits(uv[i][3]);
    }
    const uint32_t mask = 1u << kVcX | 1u << kVcY | 1u << kVcZ | 1u << kVcC | (c.spec ? 1u << kVcS : 0u) | (c.tex ? 1u << kVcW | 1u << kVcU | 1u << kVcV : 0u);
    static constexpr uint8_t kPerm[6][3] = {{0, 1, 2}, {1, 2, 0}, {2, 0, 1}, {0, 2, 1}, {2, 1, 0}, {1, 0, 2}};
    uint32_t best = 0, best_hits = 0;
    for (uint32_t p = 0; p < 6; ++p) {
        uint32_t hits = 0;
        for (uint32_t s = 0; s < 3; ++s)
            for (uint32_t k = 0; k < 8; ++k) {
                const uint32_t i = vertex_reg(s, k) / 4;
                hits += (mask >> k & 1) && d->shadow_valid[i] && d->shadow[i] == vals[kPerm[p][s]][k];
            }
        if (hits > best_hits) best = p, best_hits = hits;
    }
    dl_reserve(d, 24 + 1 + (c.trilinear ? 21u : 0u));
    for (uint32_t s = 0; s < 3; ++s)
        for (uint32_t k = 0; k < 8; ++k)
            if (mask >> k & 1) dl_reg(d, vertex_reg(s, k), vals[kPerm[best][s]][k]);
    dl_trigger(d, k3dTrig, 1);
    ++d->triangles;
    if (!c.trilinear) return;
    // the other level, weighted by the composite mode and added to the first; it adds no alpha
    uint32_t ctrl2 = (c.ctrl | kTcFen) & ~kTcSpe;
    if ((c.ctrl & kTcZe) && !(c.ctrl & kTcZro)) ctrl2 = (ctrl2 & ~(7u << kTcZopShift)) | kTcZro | kCmpEqual << kTcZopShift;
    dl_reg(d, kAlpha, 0);
    dl_reg(d, kAcntrl, kAcBe | kAcAsl | (c.acntrl & kAcDab) | kBlendOne << kAcSrcShift | kBlendOne << kAcDstShift);
    for (uint32_t s = 0; s < 3; ++s) dl_reg(d, vertex_reg(s, kVcC), vals[kPerm[best][s]][kVcC] & 0x00ffffffu);
    for (uint32_t s = 0; s < 3; ++s) dl_reg(d, vertex_reg(s, kVcU), fm::bits(uv2[kPerm[best][s]][0])), dl_reg(d, vertex_reg(s, kVcV), fm::bits(uv2[kPerm[best][s]][1]));
    dl_reg(d, k3dCtrl, ctrl2);
    dl_reg(d, kTexCntrl, c.tex_cntrl | kTxMlp2);
    dl_trigger(d, k3dTrig, 1);
    dl_reg(d, kAlpha, c.alpha);
    dl_reg(d, kAcntrl, c.acntrl);
    dl_reg(d, k3dCtrl, c.ctrl | kTcFen);
    dl_reg(d, kTexCntrl, c.tex_cntrl);
}

void emit_context(I128Dev* d, const Ctx3d& c) {
    if (d->ctx_2d) dl_shadow_reset(d), d->ctx_2d = false;
    const uint32_t ctrl = c.ctrl | (c.trilinear ? kTcFen : 0u); // with MLM, FEN is the composite mode bit of both passes
    dl_reserve(d, 20 + 4 + kMaxLevels);
    dl_reg(d, kBufCtrl, c.buf_ctrl);
    dl_reg(d, kDeDorg, c.dorg);
    dl_reg(d, kDeDptch, c.dptch);
    if (c.zbits) dl_reg(d, kDeZorg, c.zorg), dl_reg(d, kDeZptch, c.zptch);
    dl_reg(d, kMask, ~0u);
    dl_reg(d, k3dCtrl, ctrl);
    dl_reg(d, kAcntrl, c.acntrl);
    dl_reg(d, kAlpha, c.alpha);
    dl_reg(d, kHith, 0);
    dl_reg(d, kYon, 0);
    dl_reg(d, kFogCol, c.fog_col);
    dl_reg(d, kCmd, c.cmd);
    dl_reg(d, cp(0), 0);
    dl_reg(d, kClptl, c.clptl);
    dl_reg(d, kClpbr, c.clpbr);
    if (!c.tex) return dl_reg(d, kTexCntrl, 0);
    // the texture registers, then the cache invalidation for each draw: the texture memory may have changed
    dl_reg(d, kTexCntrl, c.tex_cntrl);
    dl_reg(d, kDeTptch, c.tptch);
    dl_reg(d, kTexBorder, c.border);
    for (uint32_t i = 0; i < kMaxLevels; ++i) dl_reg(d, lod_org(i), c.lod[i]);
    dl_reg(d, kCmd, kOpcTexInv);
    dl_trigger(d, kXy1, 0);
    dl_reg(d, kCmd, c.cmd);
}

} // namespace

bool i128_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    I128Dev* d = dev_of(self);
    if (d->dead) return pipe_decline(*self, "i128: engine locked up");
    Ctx3d c;
    if (!build_context(self, st, c)) return false;
    if (c.none || b.verts < 3) return true;
    emit_context(d, c);
    Draw dr{d, c, c.zbits == 24 ? 16777215.0f / 16777216.0f : 65535.0f / 65536.0f}; // ZS scales by 2^n: 1.0 would wrap
    for (uint32_t i = 0; i + 3 <= b.verts; i += 3) {
        HwVert v[3];
        for (uint32_t k = 0; k < 3; ++k) {
            const tnl::Vertex& t = b.vertex(i + k);
            HwVert& o = v[k];
            o.x = t.x, o.y = t.y, o.z = t.z, o.w = t.rhw, o.uw = o.vw = 0.0f;
            unpack(t.argb, o.c), unpack(t.spec, o.s);
            if (c.tex) { // u = s / q at w = rhw q: the engine divides the interpolated u w by w
                const float* tc = b.tex(i + k, 0);
                o.w = t.rhw * tc[3], o.uw = tc[0] * t.rhw, o.vw = tc[1] * t.rhw;
            }
            if (!(o.w > 0.0f)) o.w = 1.0f / 65536.0f; // q of 0 or below: no perspective the engine can do
        }
        emit(dr, v);
    }
    return true;
}

namespace {

// Colour and depth by 2D fills inside the scissor, the masks as logic operations
bool i128_pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& clr) {
    I128Dev* d = dev_of(self);
    if (d->dead) return pipe_decline(*self, "i128: engine locked up");
    const bool all = clr.mask & abi::kPipeClearNoMasks;
    pipe::Rect r;
    if (const pipe::Surface& s = st.color[0]; (clr.mask & abi::kPipeClearColor) && st.ncolor && s.valid()) {
        uint32_t off, pitch, dsize, cpp;
        if (!target_format(s.fmt, dsize, cpp) || !surface_at(s, off, pitch)) return pipe_decline(*self, "i128: clear target", static_cast<uint32_t>(s.fmt));
        const uint32_t mask = fixed::plane_mask(s.fmt, all ? 15u : st.blend[0].color_mask);
        if (fixed::clip_rect(st, s.width, s.height, r) && !fill_2d(d, {off, pitch, cpp}, r.x, r.y, r.w, r.h, pack_pixel(s.fmt, clr.color), mask))
            return pipe_decline(*self, "i128: clear");
    }
    if (const pipe::Surface& s = st.zs; (clr.mask & abi::kPipeClearDepth) && s.valid() && (all || st.ds.depth_write)) {
        const bool z16 = s.fmt == PipeFmt::kZ16Unorm;
        uint32_t off, pitch;
        if ((!z16 && s.fmt != PipeFmt::kZ24UnormS8Uint) || !surface_at(s, off, pitch)) return pipe_decline(*self, "i128: clear depth target");
        // the engine compares whole words: the byte of the stencil it does not have stays 0. Z in 23:0: the manual scales to
        // 2^24 (SHAPPA.txt:705) without its place in the word; the mesa-remeber driver clears with d * 0xffffff
        const double z = static_cast<double>(fm::clamp(clr.depth, 0.0f, 1.0f));
        const uint32_t v = static_cast<uint32_t>(static_cast<int32_t>(z * (z16 ? 65535.0 : 16777215.0) + 0.5));
        if (fixed::clip_rect(st, s.width, s.height, r) && !fill_2d(d, {off, pitch, z16 ? 2u : 4u}, r.x, r.y, r.w, r.h, v, ~0u))
            return pipe_decline(*self, "i128: clear depth");
    }
    return true;
}

uint64_t i128_pipe_tex_size(FbDev*, const pipe::Texture& t) {
    if (t.depth != 1 || t.samples > 1 || (t.target != PipeTexTarget::k2D && t.target != PipeTexTarget::k1D)) return 0;
    if (t.fmt == PipeFmt::kZ16Unorm || t.fmt == PipeFmt::kZ24UnormS8Uint) { // render targets only
        if (t.levels != 1 || t.width > kMaxTarget || t.height > kMaxTarget) return 0;
        return uint64_t{fixed::align_to(t.width * pipe::fmt_info(t.fmt).bytes, 16)} * t.height;
    }
    const uint32_t max = 1u << kMaxTexLog2;
    Layout l;
    if (!texel_format(t.fmt) || !fixed::pow2(t.width) || !fixed::pow2(t.height) || t.width > max || t.height > max ||
        t.levels > fixed::log2_floor(t.width > t.height ? t.width : t.height) + 1 || !l.init(t.fmt, t.width, t.height, t.levels))
        return 0;
    return l.off[t.levels];
}

// Rows of a level through the memory window, after the engine finished
bool tex_rows(I128Dev* d, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
              uint8_t* data, bool write) {
    const uint32_t cpp = pipe::fmt_info(t.fmt).bytes;
    uint32_t pitch, base = 0;
    if (t.pitch || !t.driver_layout) {
        pitch = t.pitch ? t.pitch : t.width * cpp;
    } else if (t.fmt == PipeFmt::kZ16Unorm || t.fmt == PipeFmt::kZ24UnormS8Uint) {
        pitch = fixed::align_to(t.width * cpp, 16);
    } else {
        Layout l;
        if (!l.init(t.fmt, t.width, t.height, t.levels) || level >= t.levels) return false;
        pitch = l.pitch(level), base = l.off[level];
    }
    const uint64_t start = t.mem.vram + base;
    if (layer || !w || !h || start + uint64_t{y + h - 1} * pitch + uint64_t{x + w} * cpp > d->base.vram_bytes) return false;
    i128_wait_idle(&d->base);
    for (uint32_t j = 0; j < h; ++j, data += w * cpp) vram_bytes(d, static_cast<uint32_t>(start + uint64_t{y + j} * pitch + x * cpp), data, w * cpp, write);
    return true;
}

bool i128_pipe_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
                         uint32_t h, const void* data) {
    return tex_rows(dev_of(self), t, level, layer, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true);
}
bool i128_pipe_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
                        uint32_t h, void* data) {
    return tex_rows(dev_of(self), t, level, layer, x, y, w, h, static_cast<uint8_t*>(data), false);
}

// Copies of one format and size by the 2D engine; gpu-srv does the others
bool i128_pipe_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr,
                    abi::PipeFilter, bool mirror_x, bool mirror_y) {
    I128Dev* d = dev_of(self);
    uint32_t doff, dpitch, soff, spitch;
    const uint32_t cpp = pipe::fmt_info(ds.fmt).bytes;
    if (mirror_x || mirror_y || ds.fmt != ss.fmt || dr.w != sr.w || dr.h != sr.h) return pipe_decline(*self, "blit: scaled, mirrored or converting");
    if (!surface_at(ds, doff, dpitch) || !surface_at(ss, soff, spitch)) return pipe_decline(*self, "blit: layout");
    if (!copy_2d(d, {doff, dpitch, cpp}, dr.x, dr.y, {soff, spitch, cpp}, sr.x, sr.y, sr.w, sr.h)) return pipe_decline(*self, "blit: 2D engine");
    return true;
}

void i128_pipe_caps(FbDev*, abi::PipeCaps& c) {
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed);
    c.features = abi::kPipeFeatHw;
    c.max_tex_size = 1u << kMaxTexLog2, c.max_fs_units = 1, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(64.0f);
    c.env_ops = bit(PipeEnvOp::kReplace) | bit(PipeEnvOp::kModulate) | bit(PipeEnvOp::kInterpolate);
    c.blend_src = kSrcFactors, c.blend_dst = kDstFactors;
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd);
    c.stencil_ops = 0;
    c.tex_wraps = bit(PipeWrap::kRepeat) | bit(PipeWrap::kClampToEdge) | bit(PipeWrap::kClampToBorder);
    c.fixed_flags = abi::kPipeFixedLogicOp;
}

uint32_t i128_pipe_fmt_caps(FbDev*, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    uint32_t dsize, cpp;
    if (texel_format(f)) c |= abi::kFmtCapFilter | (pipe::fmt_texture_by_caps(f) ? abi::kFmtCapTexture : 0u);
    if (target_format(f, dsize, cpp)) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    return f == PipeFmt::kZ16Unorm || f == PipeFmt::kZ24UnormS8Uint ? c | abi::kFmtCapRender : c;
}

} // namespace

// FbDev::fixed_exact: the notes of build_context, except closest modes of common paths (docs/gpu-3d-interface.md)
bool i128_fixed_exact(FbDev* self, const pipe::State& st) {
    static const char* const kKept[] = {"GL_CLAMP with a linear filter", "trilinear filter with blending, alpha test, fog or a raster operation", nullptr};
    return fixed_exact_by_notes(*self, [&] {
        Ctx3d c;
        build_context(self, st, c);
    }, kKept);
}

// FbDev::cpu_tex_view: levels in rows of the halved pitch; a level of one row has none
bool i128_cpu_tex_view(FbDev* self, const pipe::Texture& t, uint32_t level, pipe::TexelView& v) {
    Layout l;
    if (!t.driver_layout || !texel_format(t.fmt) || !l.init(t.fmt, t.width, t.height, t.levels) || level >= t.levels) return false;
    v.width = fm::max(t.width >> level, 1u), v.height = fm::max(t.height >> level, 1u);
    v.off = t.mem.vram + l.off[level], v.pitch = fm::max(l.pitch(level), v.width * l.cpp), v.slice = l.off[level + 1] - l.off[level], v.fmt = t.fmt;
    return v.off + v.slice <= self->vram_bytes;
}

void init_pipe(FbDev& b) {
    b.tnl_coord_min = 0.5f - kMaxVertexXY + 1.0f, b.tnl_coord_max = kMaxVertexXY - 1.0f; // the setup engine's range, x and y less 0.5
    b.pipe_caps = i128_pipe_caps, b.pipe_fmt_caps = i128_pipe_fmt_caps;
    b.pipe_tex_size = i128_pipe_tex_size, b.pipe_tex_write = i128_pipe_tex_write, b.pipe_tex_read = i128_pipe_tex_read;
    b.pipe_clear = i128_pipe_clear, b.pipe_blit = i128_pipe_blit, b.draw_tris = i128_draw_tris;
    b.fixed_exact = i128_fixed_exact, b.cpu_tex_view = i128_cpu_tex_view;
}

} // namespace fb::i128
