// KYRO II 3D: pipe state as chain scenes (ISP and TSP state, combiners of the texture environments, per-vertex fog
// through the offset colour), triangles clipped to the scissor in software, clears as background or quads, twiddled and
// linear textures, D28S4 depth buffers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/powervr-kyro/kyro_internal.h"

#include "core/fixed.h"
#include "core/shader/fmath.h"
#include "drivers/common/fixed_util.h"
#include "drivers/common/tnl.h"

namespace fb::kyro {

namespace fm = gpu::fmath;
namespace pipe = gpu::pipe;
using abi::PipeBlendFactor;
using abi::PipeCompare;
using abi::PipeEnvOp;
using abi::PipeEnvSrc;
using abi::PipeFmt;
using fixed::note;

namespace {

constexpr uint32_t kMaxTex = KYRO_MAX_TEXTURE_SIZE, kMinTex = 8, kMaxHeight = 2032;

constexpr uint32_t bit(auto e) { return 1u << static_cast<uint32_t>(e); }
uint32_t fbits(float f) { return fm::bits(f); }
uint32_t mx(uint32_t a, uint32_t b) { return a > b ? a : b; }
uint32_t mn(uint32_t a, uint32_t b) { return a < b ? a : b; }

// --- texture layout ---

// Level 0 at the texture's address; with levels, every level twiddled to 1x1 after it (§§47.5-47.6), else linear rows of
// 32 texel units. Sides below 8 texels are stretched to 8 by repeating texels.
struct TexLayout {
    uint32_t w = 0, h = 0;   // stored level 0
    uint32_t sx = 1, sy = 1; // stretch
    uint32_t levels = 1;     // stored levels
    uint32_t format = 0;     // KYRO_TEXFMT_*, with KYRO_TEXFMT_TWIDDLED
    uint32_t cpp = 4;        // bytes of a texel, of a 4x4 block for DXT1
    bool dxt = false, twiddled = false, swap_rb = false;
    uint32_t pitch = 0;
    uint64_t bytes = 0;

    bool init(const pipe::Texture& t) {
        switch (t.fmt) {
        case PipeFmt::kB8G8R8A8Unorm: format = KYRO_TEXFMT_ARGB8888, cpp = 4; break;
        case PipeFmt::kR8G8B8A8Unorm: format = KYRO_TEXFMT_ARGB8888, cpp = 4, swap_rb = true; break;
        case PipeFmt::kB5G6R5Unorm: format = KYRO_TEXFMT_RGB565, cpp = 2; break;
        case PipeFmt::kB5G5R5A1Unorm: format = KYRO_TEXFMT_ARGB1555, cpp = 2; break;
        case PipeFmt::kB4G4R4A4Unorm: format = KYRO_TEXFMT_ARGB4444, cpp = 2; break;
        case PipeFmt::kBc1Unorm: format = KYRO_TEXFMT_DXT1, cpp = 8, dxt = true; break;
        default: return false;
        }
        const bool d2 = t.target == abi::PipeTexTarget::k2D || (t.target == abi::PipeTexTarget::k1D && t.height == 1);
        if (!d2 || t.depth != 1 || t.samples > 1 || !t.width || !t.height || t.width > kMaxTex || t.height > kMaxTex) return false;
        if (!fixed::pow2(t.width) || !fixed::pow2(t.height)) return false;
        const uint32_t full = fixed::log2_floor(mx(t.width, t.height)) + 1;
        if (t.levels > 1 && (t.width < kMinTex || t.height < kMinTex || t.levels > full)) return false; // a chain cannot be stretched
        if (dxt && (t.width < kMinTex || t.height < kMinTex)) return false;
        w = mx(t.width, kMinTex), h = mx(t.height, kMinTex), sx = w / t.width, sy = h / t.height;
        levels = t.levels > 1 ? full : 1;
        // twiddled samples fastest and expands 16-bit channels exactly; single levels that are drawn to stay linear
        twiddled = levels > 1 || dxt || !(t.use & abi::kTexUseTarget);
        if (twiddled && !dxt) format |= KYRO_TEXFMT_TWIDDLED;
        pitch = twiddled ? 0 : fixed::align_to(w, 32) * cpp;
        bytes = twiddled ? level_off(levels) : uint64_t{pitch} * h;
        return true;
    }
    uint32_t lw(uint32_t l) const { return fixed::mip_dim(w, l); }
    uint32_t lh(uint32_t l) const { return fixed::mip_dim(h, l); }
    uint32_t units(uint32_t l) const { // texels, or blocks, of a level
        return dxt ? mx(lw(l) / 4, 1u) * mx(lh(l) / 4, 1u) : lw(l) * lh(l);
    }
    uint64_t level_off(uint32_t l) const {
        uint64_t o = 0;
        for (uint32_t i = 0; i < l; ++i) o += uint64_t{units(i)} * cpp;
        return o;
    }
    // A texel (a block for DXT1) of a stored level
    uint64_t at(uint32_t l, uint32_t x, uint32_t y) const {
        if (!twiddled) return uint64_t{y} * pitch + uint64_t{x} * cpp;
        const uint32_t bw = dxt ? mx(lw(l) / 4, 1u) : lw(l), bh = dxt ? mx(lh(l) / 4, 1u) : lh(l);
        return level_off(l) + uint64_t{kyro_twiddle_index(x, y, bw, bh)} * cpp;
    }
};

// A texel of the pipe format as the card stores it, and back
uint32_t to_card(const TexLayout& l, uint32_t v) { return l.swap_rb ? (v & 0xff00ff00u) | (v & 0xff) << 16 | (v >> 16 & 0xff) : v; }

// --- texture environments as combiners (René Rebe's kyro_screen.c equation encoder) ---

struct Operand {
    uint32_t source = KYRO_COMBINE_PRIMARY;
    bool alpha = false, complement = false;
};
enum EqMode { kEqReplace, kEqModulate, kEqAdd, kEqAddSigned, kEqInterpolate, kEqSubtract };
struct Equation {
    EqMode mode = kEqModulate;
    Operand arg[3];
    uint32_t scale = 0;
};
struct Factor {
    Operand operand;
    bool one = false;
};

int factor_code(const Factor& f, uint32_t slot, bool rgb) {
    if (f.one) return (slot & 1) ? 3 : -1;
    if (rgb && f.operand.alpha) return (slot & 1) ? -1 : static_cast<int>(f.operand.source + KYRO_COMBINE_REPLICATE_ALPHA);
    switch (slot) {
    case 0:
    case 2: return static_cast<int>(f.operand.source);
    case 1: return f.operand.source == KYRO_COMBINE_CONSTANT ? -1 : static_cast<int>(f.operand.source);
    default:
        if (f.operand.source == KYRO_COMBINE_PRIMARY) return -1;
        return f.operand.source == KYRO_COMBINE_CONSTANT ? 0 : static_cast<int>(f.operand.source);
    }
}

bool place_terms(const Factor term[2][2], bool rgb, drm_kyro_combine_half& half) {
    for (uint32_t st = 0; st < 2; ++st)
        for (uint32_t s0 = 0; s0 < 2; ++s0)
            for (uint32_t s1 = 0; s1 < 2; ++s1) {
                const Factor* f[4] = {&term[st][s0], &term[st][!s0], &term[!st][s1], &term[!st][!s1]};
                int code[4];
                bool ok = true;
                uint32_t comp = 0;
                for (uint32_t slot = 0; slot < 4 && ok; ++slot) {
                    code[slot] = factor_code(*f[slot], slot, rgb);
                    ok = code[slot] >= 0;
                    if (f[slot]->operand.complement) comp |= 1u << slot;
                }
                if (!ok) continue;
                for (uint32_t slot = 0; slot < 4; ++slot) half.source[slot] = static_cast<uint8_t>(code[slot]);
                half.complement = static_cast<uint8_t>(comp);
                return true;
            }
    return false;
}

bool same_operand(const Operand& a, const Operand& b) { return a.source == b.source && a.alpha == b.alpha && a.complement == b.complement; }

// Interpolations equal to fewer terms: a0 a2 + a0 (1 - a2) is a0; with a1 = a2 and a0 = 1 - a2 both terms are one
void simplify(Equation& eq) {
    if (eq.mode != kEqInterpolate) return;
    Operand inv = eq.arg[2];
    inv.complement = !inv.complement;
    if (same_operand(eq.arg[0], eq.arg[1])) eq.mode = kEqReplace;
    else if (same_operand(eq.arg[1], eq.arg[2]) && same_operand(eq.arg[0], inv) && eq.scale < 2) eq.mode = kEqModulate, eq.arg[1] = eq.arg[2], ++eq.scale;
}

bool encode_equation(Equation eq, bool rgb, drm_kyro_combine_half& half) {
    simplify(eq);
    Factor one, zero_a, zero_b, term[2][2];
    one.one = true, zero_b = one, zero_b.operand.complement = true;
    half = drm_kyro_combine_half{};
    auto op = [](const Operand& o) { Factor f; f.operand = o; return f; };
    switch (eq.mode) {
    case kEqReplace: term[0][0] = zero_a, term[0][1] = zero_b, term[1][0] = op(eq.arg[0]), term[1][1] = one; break;
    case kEqModulate: term[0][0] = zero_a, term[0][1] = zero_b, term[1][0] = op(eq.arg[0]), term[1][1] = op(eq.arg[1]); break;
    case kEqAdd:
    case kEqAddSigned:
        term[0][0] = op(eq.arg[0]), term[0][1] = one, term[1][0] = op(eq.arg[1]), term[1][1] = one;
        half.bias = eq.mode == kEqAddSigned;
        break;
    case kEqInterpolate:
        term[0][0] = op(eq.arg[0]), term[0][1] = op(eq.arg[2]), term[1][0] = op(eq.arg[1]), term[1][1] = op(eq.arg[2]);
        term[1][1].operand.complement = !term[1][1].operand.complement;
        break;
    case kEqSubtract:
        term[0][0] = op(eq.arg[0]), term[0][0].operand.complement = !term[0][0].operand.complement;
        term[0][1] = one, term[1][0] = op(eq.arg[1]), term[1][1] = one;
        half.mode = KYRO_COMBINE_INVERT;
        break;
    }
    if (place_terms(term, rgb, half)) {
        if (eq.mode != kEqSubtract) half.mode = static_cast<uint8_t>(eq.scale);
        return true;
    }
    // a a + (1 - a)(1 - a) is 2 (a a + (1 - a) - 1/2): one factor of a in an odd slot fewer, the next scale
    Operand inv = eq.arg[0];
    inv.complement = !inv.complement;
    if (eq.mode != kEqInterpolate || !same_operand(eq.arg[1], inv) || !same_operand(eq.arg[2], eq.arg[0])) return false;
    half = drm_kyro_combine_half{};
    if (eq.scale) { // at least one half doubled: always one, the inverse of zero
        term[0][0] = term[1][0] = zero_a, term[0][1] = term[1][1] = zero_b;
        if (!place_terms(term, rgb, half)) return false;
        half.mode = KYRO_COMBINE_INVERT;
        return true;
    }
    term[0][0] = term[0][1] = op(eq.arg[0]), term[1][0] = op(inv), term[1][1] = one;
    if (!place_terms(term, rgb, half)) return false;
    half.bias = 1, half.mode = 1;
    return true;
}

// One half of a unit's environment as an equation of stage `stage` sampling unit `unit`
bool env_equation(const abi::PipeTexEnv& e, bool rgb, uint32_t stage, uint32_t unit, Equation& eq, bool& uses_const) {
    const auto op = static_cast<PipeEnvOp>(rgb ? e.op_rgb : e.op_a);
    const uint32_t shift = rgb ? e.shift_rgb : e.shift_a;
    switch (op) {
    case PipeEnvOp::kReplace: eq.mode = kEqReplace; break;
    case PipeEnvOp::kModulate: eq.mode = kEqModulate; break;
    case PipeEnvOp::kAdd: eq.mode = kEqAdd; break;
    case PipeEnvOp::kAddSigned: eq.mode = kEqAddSigned; break;
    case PipeEnvOp::kInterpolate: eq.mode = kEqInterpolate; break;
    case PipeEnvOp::kSubtract: eq.mode = kEqSubtract; break;
    default: return false;
    }
    if (shift > 2 || (shift && eq.mode == kEqSubtract)) return false;
    eq.scale = shift;
    const uint32_t n = eq.mode == kEqReplace ? 1 : eq.mode == kEqInterpolate ? 3 : 2;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t src = rgb ? e.src_rgb[i] : e.src_a[i], o = rgb ? e.operand_rgb[i] : e.operand_a[i];
        Operand& a = eq.arg[i];
        if (src == static_cast<uint32_t>(PipeEnvSrc::kTexture) || src == static_cast<uint32_t>(PipeEnvSrc::kTexture0) + unit)
            a.source = KYRO_COMBINE_TEXTURE;
        else if (src == static_cast<uint32_t>(PipeEnvSrc::kConstant)) a.source = KYRO_COMBINE_CONSTANT, uses_const = true;
        else if (src == static_cast<uint32_t>(PipeEnvSrc::kPrimary)) a.source = KYRO_COMBINE_PRIMARY;
        else if (src == static_cast<uint32_t>(PipeEnvSrc::kPrevious)) a.source = stage ? KYRO_COMBINE_PREVIOUS : KYRO_COMBINE_PRIMARY;
        else return false; // the texture of another unit
        a.alpha = o >= 2, a.complement = o & 1u;
    }
    return true;
}

// Fog of one stage folded into the primary colour: its RGB result scales with the primary colour, or a REPLACE becomes
// a MODULATE by it; not with RGB_SCALE, as GL clamps the scaled result before the fog (the fold would scale the fog)
enum FogFold { kFoldNone, kFoldScale, kFoldReplace };
FogFold fog_fold(Equation& eq) {
    if (eq.scale) return kFoldNone;
    auto plain_primary = [](const Operand& o) { return o.source == KYRO_COMBINE_PRIMARY && !o.alpha && !o.complement; };
    if (eq.mode == kEqReplace) {
        if (plain_primary(eq.arg[0])) return kFoldScale;
        eq.mode = kEqModulate, eq.arg[1] = Operand{};
        return kFoldReplace;
    }
    // exactly one factor the primary colour's RGB, unchanged
    auto rgb_primary = [](const Operand& o) { return o.source == KYRO_COMBINE_PRIMARY && !o.alpha; };
    if (eq.mode == kEqModulate && rgb_primary(eq.arg[0]) != rgb_primary(eq.arg[1]) && (plain_primary(eq.arg[0]) || plain_primary(eq.arg[1])))
        return kFoldScale;
    return kFoldNone;
}

} // namespace

uint32_t zs_pitch(uint32_t width) { return fixed::align_to(width, kTileW) * 4; }
uint32_t zs_rows(uint32_t height) { return fixed::align_to(height, kTileH) + kTileH; }

// The environments of the stages' units as combiners and the constant they share; on false why names what is missing
// and out holds MODULATE
bool env_combiners(const pipe::Fixed& f, const uint32_t* unit, uint32_t stages, drm_kyro_combiner* out, uint32_t& constant,
                   const char*& why) {
    constant = 0;
    bool have_const = false;
    for (uint32_t s = 0; s < stages; ++s) {
        const abi::PipeTexEnv& e = f.unit[unit[s]].env;
        Equation rgb, a;
        bool uses = false;
        if (!env_equation(e, true, s, unit[s], rgb, uses) || !env_equation(e, false, s, unit[s], a, uses) ||
            !encode_equation(rgb, true, out[s].rgb) || !encode_equation(a, false, out[s].alpha)) {
            why = "texture environment";
            return false;
        }
        if (!uses) continue;
        const uint32_t c = fixed::pack_constant(e.constant);
        if (have_const && c != constant) {
            why = "texture environment colour of each unit";
            return false;
        }
        constant = c, have_const = true;
    }
    return true;
}

namespace {

// --- targets ---

bool target_of(KyroDev* d, const pipe::Surface& s, Target& t) {
    const FbDev& fb = d->base;
    if (s.fmt != PipeFmt::kB8G8R8A8Unorm && s.fmt != PipeFmt::kB5G6R5Unorm && s.fmt != PipeFmt::kB5G5R5A1Unorm && s.fmt != PipeFmt::kB4G4R4A4Unorm)
        return pipe_decline(fb, "powervr-kyro: target format", static_cast<uint32_t>(s.fmt));
    if (s.tiling || s.samples > 1 || s.layer || s.driver_zs) return pipe_decline(fb, "powervr-kyro: target layout");
    const uint32_t cpp = pipe::fmt_info(s.fmt).bytes;
    uint32_t pitch = s.pitch;
    if (!pitch) { // a texture of the driver's layout: single linear levels only
        pipe::Texture tx;
        tx.fmt = s.fmt, tx.target = s.target, tx.width = s.tex_width, tx.height = s.tex_height, tx.levels = s.levels, tx.use = s.use;
        TexLayout l;
        if (!l.init(tx) || l.twiddled || l.sx != 1 || l.sy != 1 || s.level) return pipe_decline(fb, "powervr-kyro: target in a twiddled texture"); // no target use
        pitch = l.pitch;
    }
    if (!s.width || !s.height || s.width > kMaxRender || s.height > kMaxHeight) return pipe_decline(fb, "powervr-kyro: target size", s.width);
    // the target is the texture of the background that loads it: rows of 32 texel units
    if ((s.mem.vram & 127u) || pitch % (32 * cpp) || pitch / (32 * cpp) > 63) return pipe_decline(fb, "powervr-kyro: target pitch", pitch);
    if (s.mem.vram + uint64_t{pitch} * s.height > d->vram) return pipe_decline(fb, "powervr-kyro: target beyond memory");
    t.vram = s.mem.vram, t.pitch = pitch, t.width = s.width, t.height = s.height, t.fmt = s.fmt;
    return true;
}

bool zs_of(KyroDev* d, const pipe::State& st, const Target& t, ZsTarget& z) {
    z = {};
    if (!st.zs.valid()) return true;
    const pipe::Surface& s = st.zs;
    if ((!s.driver_zs && s.pitch) || s.layer || s.level || s.samples > 1) return pipe_decline(d->base, "powervr-kyro: depth layout"); // pitch 0: a texture
    if (fixed::align_to(s.width, kTileW) != fixed::align_to(t.width, kTileW) || s.height < t.height)
        return pipe_decline(d->base, "powervr-kyro: depth buffer of another width"); // its stride is the target's tiles
    z.vram = s.mem.vram, z.width = s.width, z.height = s.height, z.fmt = s.fmt;
    return true;
}

bool has_stencil(PipeFmt f) { return f == PipeFmt::kZ24UnormS8Uint; }
bool target_alpha(PipeFmt f) { return f != PipeFmt::kB5G6R5Unorm; }

// Blend factor codes of the TSP (KYRO UAPI): the other colour, source alpha; destination alpha exact only where the
// target has none
int blend_code(PipeBlendFactor f, bool src, bool dst_alpha) {
    using F = PipeBlendFactor;
    switch (f) {
    case F::kZero: return 0;
    case F::kOne: return 1;
    case F::kDstColor: return src ? 2 : -1;
    case F::kOneMinusDstColor: return src ? 3 : -1;
    case F::kSrcColor: return src ? -1 : 2;
    case F::kOneMinusSrcColor: return src ? -1 : 3;
    case F::kSrcAlpha: return 4;
    case F::kOneMinusSrcAlpha: return 5;
    case F::kDstAlpha: return dst_alpha ? -1 : 1;
    case F::kOneMinusDstAlpha: return dst_alpha ? -1 : 0;
    case F::kSrcAlphaSaturate: return src && !dst_alpha ? 0 : -1; // min(As, 1 - Ad) with Ad one
    default: return -1;
    }
}

// --- draws ---

struct Draw {
    SceneItem item;
    uint32_t stages = 0, unit[2] = {};
    FogFold fold = kFoldNone;
    bool fog = false, spec = false, offset = false;
    float fog_rgb[3] = {};
    uint32_t wrap[2][2] = {};
    mutable bool fog_noted = false;
};

uint32_t wrap_code(const FbDev* fb, abi::PipeWrap w, bool linear) {
    switch (w) {
    case abi::PipeWrap::kRepeat: return 0;
    case abi::PipeWrap::kMirroredRepeat: return 1;
    case abi::PipeWrap::kClampToEdge: return 2;
    case abi::PipeWrap::kClamp:
        if (linear) note(fb, "texture clamp with the border");
        return 2;
    default: note(fb, "texture border"); return 2;
    }
}

// A stage's sampler: wrap, filter, level of detail bias in quarter levels, the mipmap filter over the whole chain
bool stage_state(KyroDev* d, const pipe::TexBinding& tb, Draw& dr, uint32_t s) {
    const FbDev* fb = &d->base;
    TexLayout l;
    if (!tb.tex.driver_layout || !l.init(tb.tex)) return pipe_decline(*fb, "powervr-kyro: texture layout");
    if (tb.tex.mem.vram & 127u) return pipe_decline(*fb, "powervr-kyro: texture alignment"); // word B addresses 128 bytes
    const pipe::Texture& t = tb.tex;
    const pipe::Sampler& sm = tb.samp;
    for (uint32_t k = 0; k < 4; ++k)
        if (t.swizzle[k] != k) note(fb, "texture swizzle");
    // the level of detail clamped to zero or above it decides the filter (GL 4.6 8.14)
    bool linear = sm.min == abi::PipeFilter::kLinear;
    if (sm.max_lod <= 0.0f) linear = sm.mag == abi::PipeFilter::kLinear;
    else if (sm.min != sm.mag && sm.min_lod <= 0.0f) note(fb, "texture filter of each direction");
    // a base level is a texture of its own: the chain after it has the layout of one (§47.6)
    uint32_t base = l.levels > 1 ? t.base_level : 0;
    if (base && (l.lw(base) < kMinTex || l.lh(base) < kMinTex || (l.level_off(base) & 127u))) note(fb, "texture base level"), base = 0;
    uint32_t flags = 0;
    const bool mip = l.levels > 1 && sm.mip != abi::PipeMipFilter::kNone && sm.max_lod > 0.0f;
    if (mip) {
        const uint32_t last = l.levels - 1;
        if (t.levels != l.levels || t.max_level < last || sm.min_lod > 0.0f || sm.max_lod < static_cast<float>(last - base)) note(fb, "level of detail clamp");
        float bias = sm.lod_bias + (sm.mip == abi::PipeMipFilter::kNearest ? 0.5f : 0.0f); // the nearest level is the one below
        if (bias < -1.75f || bias > 2.0f) note(fb, "level of detail bias");
        bias = fm::clamp(bias, -1.75f, 2.0f);
        flags |= sm.mip == abi::PipeMipFilter::kLinear ? KYRO_STATE_MIP_LINEAR : KYRO_STATE_MIP_NEAREST;
        flags |= static_cast<uint32_t>(fm::iround((bias + 1.75f) * 4.0f)) << KYRO_STATE_LOD_BIAS_SHIFT;
    }
    dr.wrap[s][0] = wrap_code(fb, sm.wrap[0], linear), dr.wrap[s][1] = wrap_code(fb, sm.wrap[1], linear);
    if (l.sx * l.sy > 1 && linear) note(fb, "filter of textures below 8 texels");
    if (!l.twiddled && l.cpp == 2) note(fb, "16-bit channels of a linear texture"); // shifted, not replicated (HANDOVER.md)
    drm_kyro_chain_scene& sc = dr.item.scene;
    if (!s) {
        sc.state.flags |= KYRO_STATE_TEXTURE | flags;
        sc.state.wrap_u = dr.wrap[0][0], sc.state.wrap_v = dr.wrap[0][1], sc.state.filter = linear;
    } else {
        sc.stage.flags = flags, sc.stage.wrap_u = dr.wrap[1][0], sc.stage.wrap_v = dr.wrap[1][1], sc.stage.filter = linear;
        sc.stage.texture_format = l.format;
    }
    dr.item.tex[s] = static_cast<uint32_t>(t.mem.vram + l.level_off(base)), dr.item.tex_format[s] = l.format;
    dr.item.tex_w[s] = l.lw(base), dr.item.tex_h[s] = l.lh(base);
    return true;
}

bool build_state(KyroDev* d, const pipe::State& st, Draw& dr) {
    const FbDev* fb = &d->base;
    const pipe::Fixed& f = *st.ff;
    const Scene& s = d->scene;
    drm_kyro_state& k = dr.item.scene.state;
    k = drm_kyro_state{};
    k.depth_func = k.alpha_func = k.stencil_func = KYRO_COMPARE_ALWAYS, k.blend_src = 1;

    const pipe::Blend& b = st.blend[0];
    if (b.logic && b.logic_op != abi::PipeLogicOp::kCopy) note(fb, "logic operation");
    if (b.enable && !b.logic) {
        const bool da = target_alpha(s.target.fmt);
        int src = blend_code(b.src_rgb, true, da), dst = blend_code(b.dst_rgb, false, da);
        if (b.eq_rgb != abi::PipeBlendEq::kAdd) note(fb, "blend equation");
        if (src < 0 || dst < 0) note(fb, "blend factor");
        k.blend_src = static_cast<uint32_t>(src < 0 ? 1 : src), k.blend_dst = static_cast<uint32_t>(dst < 0 ? 0 : dst);
    }
    const uint32_t cmask = b.color_mask & 7u;
    if (!cmask) k.flags |= KYRO_STATE_COLOR_DISABLE;
    else if (cmask != 7) note(fb, "colour mask");
    if (st.rs.flags & abi::kPipeRsPolyStipple) note(fb, "polygon stipple");

    if (s.zs.valid() && st.ds.depth_test) {
        k.flags |= KYRO_STATE_DEPTH, k.depth_func = static_cast<uint32_t>(st.ds.depth_func);
        if (st.ds.depth_write) k.flags |= KYRO_STATE_DEPTH_WRITE;
    }
    if (s.zs.valid() && st.ds.stencil && has_stencil(s.zs.fmt)) { // four bits, one face (KYRO UAPI)
        const pipe::Stencil& sf = st.ds.front;
        const pipe::Stencil& sb = st.ds.back;
        if (sb.func != sf.func || sb.fail != sf.fail || sb.zfail != sf.zfail || sb.zpass != sf.zpass || sb.ref != sf.ref ||
            ((sb.mask ^ sf.mask) & 15u) || ((sb.writemask ^ sf.writemask) & 15u))
            note(fb, "two-sided stencil");
        k.flags |= KYRO_STATE_STENCIL;
        k.stencil_func = static_cast<uint32_t>(sf.func);
        k.stencil_fail = static_cast<uint32_t>(sf.fail), k.stencil_zfail = static_cast<uint32_t>(sf.zfail), k.stencil_zpass = static_cast<uint32_t>(sf.zpass);
        k.stencil_ref = mn(sf.ref, 15u), k.stencil_compare_mask = sf.mask & 15u, k.stencil_write_mask = sf.writemask & 15u;
    }
    if (f.alpha_func != PipeCompare::kAlways) {
        if (k.flags & KYRO_STATE_STENCIL) note(fb, "alpha test with stencil");
        else k.alpha_func = static_cast<uint32_t>(f.alpha_func), k.alpha_ref = fixed::unorm8(f.alpha_ref);
    }

    // texture stages: the units in use in order, two at most
    const uint32_t units = tnl::tex_units(st);
    for (uint32_t u = 0; u < abi::kPipeFixedUnits; ++u) {
        if (!(units >> u & 1u)) continue;
        if (dr.stages == 2) {
            note(fb, "texture units");
            break;
        }
        dr.unit[dr.stages] = u;
        if (!stage_state(d, st.tex[1][u], dr, dr.stages)) return false;
        ++dr.stages;
    }
    drm_kyro_chain_scene& sc = dr.item.scene;
    sc.stage_count = dr.stages;
    dr.spec = pipe::color_sum(f);
    dr.fog = f.fog != abi::PipeFog::kOff;
    for (uint32_t c = 0; c < 3; ++c) dr.fog_rgb[c] = fm::clamp(f.fog_color[c], 0.0f, 1.0f);
    if (dr.stages) {
        const char* why = nullptr;
        uint32_t constant = 0;
        if (!env_combiners(f, dr.unit, dr.stages, sc.combine, constant, why)) {
            note(fb, why);
            for (uint32_t i = 0; i < dr.stages; ++i) { // MODULATE (kyro_combiner_preset)
                drm_kyro_combine_half h{};
                h.source[0] = KYRO_COMBINE_PRIMARY, h.source[1] = 3, h.source[2] = i ? KYRO_COMBINE_PREVIOUS : KYRO_COMBINE_PRIMARY;
                h.source[3] = KYRO_COMBINE_TEXTURE, h.complement = 1u << 1;
                sc.combine[i].rgb = sc.combine[i].alpha = h;
            }
        }
        sc.constant_argb = constant, sc.flags = KYRO_CHAIN_SCENE_COMBINER;
        if (dr.fog && dr.stages == 1) { // the RGB equation again, to fold the fog into the primary colour
            Equation rgb;
            bool uses = false;
            if (env_equation(f.unit[dr.unit[0]].env, true, 0, dr.unit[0], rgb, uses)) dr.fold = fog_fold(rgb);
            if (dr.fold == kFoldReplace) encode_equation(rgb, true, sc.combine[0].rgb);
            if (dr.fold == kFoldNone) note(fb, "fog of this texture environment");
        }
    } else if (dr.fog) {
        dr.fold = kFoldScale;
    }
    if (dr.stages == 2 && dr.fog) note(fb, "fog with two textures"), dr.fog = false;
    if (dr.stages == 2 && dr.spec) note(fb, "secondary colour with two textures"), dr.spec = false;
    if (dr.fold == kFoldNone) dr.fog = false;
    dr.offset = dr.spec || dr.fog;
    if (dr.offset) k.flags |= KYRO_STATE_SPECULAR;
    return true;
}

bool same_item(const SceneItem& a, const SceneItem& b) {
    const drm_kyro_chain_scene &x = a.scene, &y = b.scene;
    return !__builtin_memcmp(&x.state, &y.state, sizeof(x.state)) && !__builtin_memcmp(&x.stage, &y.stage, sizeof(x.stage)) &&
           !__builtin_memcmp(x.combine, y.combine, sizeof(x.combine)) && x.stage_count == y.stage_count && x.constant_argb == y.constant_argb &&
           x.flags == y.flags && !__builtin_memcmp(a.tex, b.tex, sizeof(a.tex)) && !__builtin_memcmp(a.tex_format, b.tex_format, sizeof(a.tex_format)) &&
           !__builtin_memcmp(a.tex_w, b.tex_w, sizeof(a.tex_w)) && !__builtin_memcmp(a.tex_h, b.tex_h, sizeof(a.tex_h));
}

// Vertex attributes linear on the screen: position, depth, 1/w, colour, offset colour with the fog factor, then for
// each stage s, t and q, each times 1/w
constexpr uint32_t kAttrX = 0, kAttrY = 1, kAttrZ = 2, kAttrW = 3, kAttrCol = 4, kAttrSpec = 8, kAttrTex = 12, kAttrs = 18;
struct CVert {
    float a[kAttrs];
};

void cvert_of(const tnl::Batch& b, uint32_t i, const Draw& dr, CVert& o) {
    const tnl::Vertex& v = b.vertex(i);
    o.a[kAttrX] = v.x, o.a[kAttrY] = v.y, o.a[kAttrZ] = fm::clamp(v.z, 0.0f, 1.0f), o.a[kAttrW] = v.rhw;
    for (uint32_t c = 0; c < 4; ++c) { // a r g b
        o.a[kAttrCol + c] = static_cast<float>(v.argb >> (24 - 8 * c) & 255u) / 255.0f;
        o.a[kAttrSpec + c] = static_cast<float>(v.spec >> (24 - 8 * c) & 255u) / 255.0f;
    }
    for (uint32_t s = 0; s < 2; ++s) {
        const float* tc = s < dr.stages ? b.tex(i, dr.unit[s]) : nullptr;
        o.a[kAttrTex + 3 * s] = tc ? tc[0] * v.rhw : 0.0f;
        o.a[kAttrTex + 3 * s + 1] = tc ? tc[1] * v.rhw : 0.0f;
        o.a[kAttrTex + 3 * s + 2] = tc ? tc[3] * v.rhw : v.rhw;
    }
}

// Sutherland-Hodgman against x >= x0, x <= x1, y >= y0, y <= y1; n stays at most 7
uint32_t clip_poly(CVert* p, uint32_t n, const pipe::Rect& r) {
    const float lim[4] = {static_cast<float>(r.x), static_cast<float>(r.x + r.w), static_cast<float>(r.y), static_cast<float>(r.y + r.h)};
    CVert tmp[7];
    for (uint32_t e = 0; e < 4 && n; ++e) {
        const uint32_t ax = e < 2 ? kAttrX : kAttrY;
        const float sgn = (e & 1) ? -1.0f : 1.0f;
        uint32_t m = 0;
        for (uint32_t i = 0; i < n; ++i) {
            const CVert& a = p[i];
            const CVert& c = p[(i + 1) % n];
            const float da = sgn * (a.a[ax] - lim[e]), dc = sgn * (c.a[ax] - lim[e]);
            if (da >= 0) tmp[m++] = a;
            if ((da >= 0) != (dc >= 0)) {
                const float t = da / (da - dc);
                CVert& o = tmp[m++];
                for (uint32_t k = 0; k < kAttrs; ++k) o.a[k] = a.a[k] + (c.a[k] - a.a[k]) * t;
                o.a[ax] = lim[e];
            }
        }
        n = m;
        for (uint32_t i = 0; i < n; ++i) p[i] = tmp[i];
    }
    return n;
}

uint32_t unorm(float v) { return fixed::unorm8(v); }

// The value of a 16-bit texture coordinate (kyro_uv_half): 0.1m x 2^e, below one half 0.m
float uv_value(uint32_t h) {
    const uint32_t e = h >> 11 & 15, m = h & 0x7ff;
    const float v = e ? static_cast<float>(2048 + m) * fm::from_bits((115u + e) << 23) : static_cast<float>(m) * (1.0f / 2048);
    return h & 0x8000 ? -v : v;
}
// kyro_uv_half truncates: the nearer of the two codes around a coordinate, as the float it encodes exactly
uint32_t uv_round(float f) {
    const uint32_t h = kyro_uv_half(fbits(f));
    if ((h & 0x7fff) == 0x7fff) return fbits(uv_value(h));
    const float a = uv_value(h), b = uv_value(h + 1);
    return fbits(fm::fabs(b - f) < fm::fabs(a - f) ? b : a);
}

// The closest mode of the folded fog over a triangle, null for none
const char* fog_note(const Draw& dr, const CVert* const v[3]) {
    // the folded fog is linear per vertex: exact where the factor or the colours it scales hold still over the triangle
    bool still_f = true, still_c = true;
    for (uint32_t j = 1; j < 3; ++j) {
        still_f &= fm::fabs(v[j]->a[kAttrSpec] - v[0]->a[kAttrSpec]) < 0.5f / 255;
        for (uint32_t c = 1; c < 4; ++c)
            still_c &= v[j]->a[kAttrCol + c] == v[0]->a[kAttrCol + c] && (!dr.spec || v[j]->a[kAttrSpec + c] == v[0]->a[kAttrSpec + c]);
    }
    if (!still_f && !still_c) return "fog factor across a triangle";
    // GL clamps the colour sum before the fog, the card after it: equal while the sum stays below one
    for (uint32_t j = 0; dr.spec && j < 3; ++j)
        for (uint32_t c = 1; c < 4; ++c)
            if ((dr.fold == kFoldReplace ? 1.0f : v[j]->a[kAttrCol + c]) + v[j]->a[kAttrSpec + c] > 1.0f + 0.5f / 255)
                return "fog after a saturated secondary colour";
    return nullptr;
}

// One triangle of clipped vertices for the card: 16.16 positions in the target, 1/w scaled to the largest being one, the
// coordinates of repeated and mirrored textures moved by whole periods to the start of their range
bool card_tri(KyroDev* d, const Draw& dr, const CVert* v[3], drm_kyro_triangle_state& t, drm_kyro_triangle_uv& uv,
              drm_kyro_triangle_specular& sp) {
    const Target& tg = d->scene.target;
    float rhw[3], u[2][3][2];
    float top = 0.0f;
    for (uint32_t j = 0; j < 3; ++j) {
        const float q = v[j]->a[kAttrTex + 2];
        rhw[j] = q > 0.0f ? q : 1e-30f, top = top > rhw[j] ? top : rhw[j];
        for (uint32_t s = 0; s < dr.stages; ++s)
            for (uint32_t c = 0; c < 2; ++c) u[s][j][c] = v[j]->a[kAttrTex + 3 * s + c] / rhw[j];
    }
    for (uint32_t s = 0; s < dr.stages; ++s)
        for (uint32_t c = 0; c < 2; ++c) {
            const uint32_t w = dr.wrap[s][c];
            if (w == 2) continue;
            const float lo = fm::min(fm::min(u[s][0][c], u[s][1][c]), u[s][2][c]);
            const float period = w == 1 ? 2.0f : 1.0f, shift = fm::floor(lo / period) * period;
            for (uint32_t j = 0; j < 3; ++j) u[s][j][c] -= shift;
        }
    if (dr.fog && !dr.fog_noted) {
        if (const char* why = fog_note(dr, v)) note(&d->base, why), dr.fog_noted = true;
    }
    for (uint32_t j = 0; j < 3; ++j) {
        drm_kyro_vertex_state& o = t.v[j];
        const float* a = v[j]->a;
        o.x = static_cast<uint32_t>(fm::clamp(a[kAttrX], 0.0f, static_cast<float>(tg.width)) * 65536.0f + 0.5f);
        o.y = static_cast<uint32_t>(fm::clamp(a[kAttrY], 0.0f, static_cast<float>(tg.height)) * 65536.0f + 0.5f);
        o.z = fbits(fm::clamp(a[kAttrZ], 0.0f, 1.0f));
        o.rhw = fbits(fm::clamp(rhw[j] / top, 5.9604645e-8f, 1.0f));
        const float f = dr.fog ? fm::clamp(a[kAttrSpec], 0.0f, 1.0f) : 1.0f;
        uint32_t col = unorm(a[kAttrCol]) << 24, off = 0;
        for (uint32_t c = 1; c < 4; ++c) {
            const float p = a[kAttrCol + c];
            col |= unorm(dr.fold == kFoldReplace && dr.fog ? f : p * f) << (24 - 8 * c);
            const float sv = (dr.spec ? a[kAttrSpec + c] : 0.0f) * f + (dr.fog ? (1.0f - f) * dr.fog_rgb[c - 1] : 0.0f);
            off |= unorm(sv) << (24 - 8 * c);
        }
        o.argb = col, sp.argb[j] = off;
        o.u = o.v = 0;
        for (uint32_t s = 0; s < dr.stages; ++s) {
            const float cu = fm::clamp(u[s][j][0], -32768.0f, 32768.0f), cv = fm::clamp(u[s][j][1], -32768.0f, 32768.0f);
            if (!s) o.u = uv_round(cu), o.v = uv_round(cv);
            else uv.v[j].u = uv_round(cu), uv.v[j].v = uv_round(cv);
        }
    }
    const int64_t ax = int64_t{t.v[1].x} - t.v[0].x, ay = int64_t{t.v[1].y} - t.v[0].y;
    const int64_t bx = int64_t{t.v[2].x} - t.v[0].x, by = int64_t{t.v[2].y} - t.v[0].y;
    return ax * by != ay * bx; // zero area: never listed
}

// Adds a triangle of the draw's item, rendering the scene first when the parameter block is full
bool add_tri(KyroDev* d, const Draw& dr, bool& open, const drm_kyro_triangle_state& t, const drm_kyro_triangle_uv& uv,
             const drm_kyro_triangle_specular& sp) {
    Scene& s = d->scene;
    uint32_t span[4], tiles = 0;
    if (kyro_triangle_tiles(&t, s.cols, s.rows, span)) tiles = (span[1] - span[0] + 1) * (span[3] - span[2] + 1);
    if (!open && !same_item(s.items.back(), dr.item)) open = true;
    if (!scene_room(d, dr.item.scene, open, tiles)) {
        ++d->rstats.full;
        if (!render_scene(d, false)) return false;
        open = true;
    }
    if (open) {
        if (!scene_open_item(d, dr.item)) return pipe_decline(d->base, "powervr-kyro: out of memory");
        if (dr.item.scene.state.flags & (KYRO_STATE_DEPTH | KYRO_STATE_STENCIL)) s.ds = true;
        open = false;
    }
    if (!scene_add_tri(d, t, uv, sp)) return pipe_decline(d->base, "powervr-kyro: out of memory");
    return true;
}

// The clipped polygon of a triangle as a fan
bool add_poly(KyroDev* d, const Draw& dr, bool& open, CVert* p, uint32_t n) {
    for (uint32_t i = 1; i + 1 < n; ++i) {
        const CVert* v[3] = {&p[0], &p[i], &p[i + 1]};
        drm_kyro_triangle_state t{};
        drm_kyro_triangle_uv uv{};
        drm_kyro_triangle_specular sp{};
        if (card_tri(d, dr, v, t, uv, sp) && !add_tri(d, dr, open, t, uv, sp)) return false;
    }
    return true;
}

bool scene_ready(KyroDev* d, const pipe::State& st, bool& empty_rect, pipe::Rect& rc) {
    if (d->dead) return pipe_decline(d->base, "powervr-kyro: card lost");
    if (!st.ncolor || !st.color[0].valid()) return pipe_decline(d->base, "powervr-kyro: no colour target");
    Target t;
    ZsTarget z;
    if (!target_of(d, st.color[0], t) || !zs_of(d, st, t, z) || !scene_target(d, t, z)) return false;
    empty_rect = !fixed::clip_rect(st, t.width, t.height, rc);
    return true;
}

bool two_q(const Draw& dr, const tnl::Batch& b) {
    for (uint32_t i = 0; dr.stages == 2 && i < b.verts; ++i)
        if (b.tex(i, dr.unit[0])[3] != b.tex(i, dr.unit[1])[3]) return true;
    return false;
}

bool kyro_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    KyroDev* d = dev_of(self);
    bool empty = false;
    pipe::Rect rc;
    if (!scene_ready(d, st, empty, rc)) return false;
    d->rstats.input += b.verts / 3;
    if (b.verts < 3 || empty) return true;
    Draw dr;
    if (!build_state(d, st, dr)) return false;
    if (two_q(dr, b)) note(self, "projective coordinates of two textures"); // one 1/w for both
    const Scene& s = d->scene;
    bool open = s.items.empty() || !same_item(s.items.back(), dr.item);
    for (uint32_t i = 0; i + 3 <= b.verts; i += 3) {
        CVert p[7];
        for (uint32_t j = 0; j < 3; ++j) cvert_of(b, i + j, dr, p[j]);
        bool inside = true;
        for (uint32_t j = 0; j < 3 && inside; ++j)
            inside = p[j].a[kAttrX] >= static_cast<float>(rc.x) && p[j].a[kAttrX] <= static_cast<float>(rc.x + rc.w) &&
                     p[j].a[kAttrY] >= static_cast<float>(rc.y) && p[j].a[kAttrY] <= static_cast<float>(rc.y + rc.h);
        const uint32_t n = inside ? 3 : clip_poly(p, 3, rc);
        d->rstats.clipped += !inside;
        if (n >= 3 && !add_poly(d, dr, open, p, n)) return false;
    }
    return true;
}

// --- clears ---

// A rectangle as one strip pair (kyro_quad_pair) of the item
bool clear_quad(KyroDev* d, Draw& dr, const pipe::Rect& r, float z, uint32_t argb) {
    drm_kyro_triangle_state q[2]{};
    const uint32_t x0 = r.x << 16, x1 = (r.x + r.w) << 16, y0 = r.y << 16, y1 = (r.y + r.h) << 16;
    const uint32_t xs[4] = {x0, x1, x0, x1}, ys[4] = {y0, y0, y1, y1};
    for (uint32_t t = 0; t < 2; ++t)
        for (uint32_t j = 0; j < 3; ++j) {
            drm_kyro_vertex_state& v = q[t].v[j];
            const uint32_t k = t + j;
            v.x = xs[k], v.y = ys[k], v.z = fbits(z), v.rhw = fbits(1.0f), v.argb = argb;
        }
    bool open = true;
    const drm_kyro_triangle_uv uv{};
    const drm_kyro_triangle_specular sp{};
    return add_tri(d, dr, open, q[0], uv, sp) && add_tri(d, dr, open, q[1], uv, sp);
}

bool cpu_access(KyroDev* d, uint64_t off, uint64_t bytes);

// A depth buffer without a colour target: the CPU clears it, as the ISP renders only to a target
bool zs_clear_alone(KyroDev* d, const pipe::State& st, const pipe::Clear& c) {
    const pipe::Surface& zs = st.zs;
    const bool all = c.mask & abi::kPipeClearNoMasks;
    const bool depth = (c.mask & abi::kPipeClearDepth) && (all || st.ds.depth_write);
    const uint32_t smask = (c.mask & abi::kPipeClearStencil) && has_stencil(zs.fmt) ? (all ? 15u : st.ds.front.writemask & 15u) : 0u;
    if (!zs.valid() || (!depth && !smask)) return true;
    if ((!zs.driver_zs && zs.pitch) || zs.layer || zs.level || zs.samples > 1) return pipe_decline(d->base, "powervr-kyro: depth layout");
    pipe::Rect r;
    if (!fixed::clip_rect(st, zs.width, zs.height, r)) return true;
    Scene& s = d->scene;
    if (!cpu_access(d, zs.mem.vram, zs.mem.size)) return false;
    if (s.zclear && s.zs.vram == zs.mem.vram) zs_fill(d, s.zs, kyro_depth_pack(s.zclear_depth, s.zclear_stencil)), s.zclear = false;
    const uint32_t word = kyro_depth_pack(fbits(fm::clamp(c.depth, 0.0f, 1.0f)), c.stencil & 15u), keep = (depth ? 0u : ~15u) | (~smask & 15u);
    const uint32_t pitch = zs_pitch(zs.width) / 4;
    volatile uint32_t* base = d->base.pixels + zs.mem.vram / 4;
    for (uint32_t y = r.y; y < r.y + r.h; ++y)
        for (uint32_t x = r.x; x < r.x + r.w; ++x) {
            volatile uint32_t& w = base[size_t{y} * pitch + x];
            w = (w & keep) | (word & ~keep);
        }
    return true;
}

bool kyro_pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& c) {
    KyroDev* d = dev_of(self);
    const bool all = c.mask & abi::kPipeClearNoMasks;
    bool empty = false;
    pipe::Rect r;
    if (!st.ncolor || !st.color[0].valid()) return zs_clear_alone(d, st, c);
    if (!scene_ready(d, st, empty, r)) return false;
    if (empty) return true;
    Scene& s = d->scene;
    const Target& t = s.target;
    const bool full = !r.x && !r.y && r.w == t.width && r.h == t.height;
    const uint32_t cmask = all ? 7u : st.blend[0].color_mask & 7u;
    const bool color = (c.mask & abi::kPipeClearColor) && cmask;
    const bool stencil_buf = s.zs.valid() && has_stencil(s.zs.fmt);
    const uint32_t smask = all ? 15u : st.ds.front.writemask & 15u;
    const bool depth = (c.mask & abi::kPipeClearDepth) && s.zs.valid() && (all || st.ds.depth_write);
    const bool stencil = (c.mask & abi::kPipeClearStencil) && stencil_buf && smask;
    if (color && cmask != 7) note(self, "colour mask");
    const uint32_t argb = fixed::pack_constant(c.color);
    const float z = fm::clamp(c.depth, 0.0f, 1.0f);
    const bool full_color = color && full, full_ds = full && depth && (!stencil_buf || (stencil && smask == 15u));
    if ((full_color || full_ds) && !s.empty()) {
        if (full_color && (full_ds || !s.ds)) scene_reset(d); // nothing drawn so far shows
        else if (!render_scene(d, false)) return false;
    }
    if (full_color) s.clear = true, s.clear_argb = argb;
    if (full_ds) s.zclear = true, s.zclear_depth = fbits(z), s.zclear_stencil = stencil_buf ? c.stencil & 15u : 0u;
    const bool part_color = color && !full_color, part_ds = (depth || stencil) && !full_ds;
    if (!part_color && !part_ds) return true;
    Draw dr;
    drm_kyro_state& k = dr.item.scene.state;
    k.depth_func = k.alpha_func = k.stencil_func = KYRO_COMPARE_ALWAYS, k.blend_src = 1;
    if (!part_color) k.flags |= KYRO_STATE_COLOR_DISABLE;
    if (part_ds && depth) k.flags |= KYRO_STATE_DEPTH | KYRO_STATE_DEPTH_WRITE;
    if (part_ds && stencil) {
        k.flags |= KYRO_STATE_STENCIL;
        k.stencil_zpass = k.stencil_fail = k.stencil_zfail = static_cast<uint32_t>(abi::PipeStencilOp::kReplace);
        k.stencil_ref = c.stencil & 15u, k.stencil_compare_mask = 15u, k.stencil_write_mask = smask;
    }
    return clear_quad(d, dr, r, z, argb);
}

// --- textures and depth buffers ---

// Whether the open scene samples or renders memory of [off, off + bytes)
bool scene_uses(const KyroDev* d, uint64_t off, uint64_t bytes) {
    const Scene& s = d->scene;
    auto hit = [&](uint64_t a, uint64_t n) { return a < off + bytes && off < a + n; };
    if (s.target.valid() && hit(s.target.vram, uint64_t{s.target.pitch} * s.target.height)) return true;
    if (s.zs.valid() && hit(s.zs.vram, uint64_t{zs_pitch(s.zs.width)} * zs_rows(s.zs.height))) return true;
    for (size_t i = 0; i < s.items.size(); ++i)
        for (uint32_t k = 0; k < s.items[i].scene.stage_count; ++k)
            if (hit(s.items[i].tex[k], 1)) return true;
    return false;
}

// The CPU reaches memory the card may render or sample: the scene renders first, the render ends
bool cpu_access(KyroDev* d, uint64_t off, uint64_t bytes) {
    if (scene_uses(d, off, bytes)) return render_scene(d, true);
    return render_wait(d);
}

uint64_t kyro_pipe_zs_size(FbDev*, PipeFmt fmt, uint32_t w, uint32_t h, uint32_t) {
    if (fmt != PipeFmt::kZ16Unorm && fmt != PipeFmt::kZ24UnormS8Uint && fmt != PipeFmt::kZ32Float) return 0;
    if (!w || !h || w > kMaxRender || h > kMaxHeight) return 0;
    return uint64_t{zs_pitch(w)} * zs_rows(h);
}

// D28S4 words and the depth formats: unorm depth through binary32, the low four bits of stencil
bool zs_rows_io(KyroDev* d, const pipe::Texture& t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    Scene& s = d->scene;
    if (!cpu_access(d, t.mem.vram, t.mem.size)) return false;
    if (s.zclear && s.zs.vram == t.mem.vram) {
        zs_fill(d, s.zs, kyro_depth_pack(s.zclear_depth, s.zclear_stencil));
        s.zclear = false;
    }
    const uint32_t pitch = zs_pitch(t.width), n = pipe::fmt_info(t.fmt).bytes;
    if (x + w > t.width || y + h > t.height) return false;
    volatile uint32_t* base = d->base.pixels + t.mem.vram / 4;
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t i = 0; i < w; ++i) {
            volatile uint32_t& word = base[size_t{y + j} * (pitch / 4) + x + i];
            uint8_t* px = data + (size_t{j} * w + i) * n;
            uint32_t v = 0;
            if (write) {
                __builtin_memcpy(&v, px, n);
                float z;
                uint32_t sv = 0;
                if (t.fmt == PipeFmt::kZ16Unorm) z = static_cast<float>(v & 0xffff) / 65535.0f;
                else if (t.fmt == PipeFmt::kZ24UnormS8Uint) z = static_cast<float>(v & 0xffffff) / 16777215.0f, sv = v >> 24 & 15u;
                else z = fm::clamp(fm::from_bits(v), 0.0f, 1.0f);
                word = kyro_depth_pack(fbits(z), sv);
            } else {
                const uint32_t wv = word;
                const float z = fm::from_bits(kyro_depth_unpack(wv));
                if (t.fmt == PipeFmt::kZ16Unorm) v = static_cast<uint32_t>(fm::iround(fm::clamp(z, 0.0f, 1.0f) * 65535.0f));
                else if (t.fmt == PipeFmt::kZ24UnormS8Uint) v = static_cast<uint32_t>(fm::iround(fm::clamp(z, 0.0f, 1.0f) * 16777215.0f)) | (wv & 15u) << 24;
                else v = fbits(z);
                __builtin_memcpy(px, &v, n);
            }
        }
    return true;
}

uint64_t kyro_pipe_tex_size(FbDev* self, const pipe::Texture& t) {
    if (pipe::fmt_info(t.fmt).kind == pipe::kDepth)
        return t.target == abi::PipeTexTarget::k2D && t.levels <= 1 && t.depth == 1 ? kyro_pipe_zs_size(self, t.fmt, t.width, t.height, 0) : 0;
    TexLayout l;
    return l.init(t) ? l.bytes : 0;
}

bool tex_rows(KyroDev* d, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data,
              bool write) {
    if (t.driver_zs || pipe::fmt_info(t.fmt).kind == pipe::kDepth) {
        if (level || layer) return false;
        return zs_rows_io(d, t, x, y, w, h, data, write);
    }
    TexLayout l;
    if (!l.init(t) || level >= mx(t.levels, 1u) || layer || !w || !h) return false;
    const uint32_t pw = fixed::mip_dim(t.width, level), ph = fixed::mip_dim(t.height, level);
    if (x + w > pw || y + h > ph) return false;
    if (!cpu_access(d, t.mem.vram, l.bytes)) return false;
    volatile uint8_t* mem = reinterpret_cast<volatile uint8_t*>(d->base.pixels) + t.mem.vram;
    if (l.dxt) { // whole blocks in rows of blocks
        const uint32_t bx = x / 4, by = y / 4, bw = (w + 3) / 4, bh = (h + 3) / 4;
        for (uint32_t j = 0; j < bh; ++j)
            for (uint32_t i = 0; i < bw; ++i) {
                volatile uint8_t* p = mem + l.at(level, bx + i, by + j);
                uint8_t* q = data + (size_t{j} * bw + i) * 8;
                for (uint32_t k = 0; k < 8; ++k) {
                    if (write) p[k] = q[k];
                    else q[k] = p[k];
                }
            }
        return true;
    }
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t i = 0; i < w; ++i) {
            uint8_t* q = data + (size_t{j} * w + i) * l.cpp;
            const uint32_t sx = (x + i) * l.sx, sy = (y + j) * l.sy;
            if (!write) {
                volatile uint8_t* p = mem + l.at(level, sx, sy);
                uint32_t v = 0;
                for (uint32_t k = 0; k < l.cpp; ++k) v |= uint32_t{p[k]} << 8 * k;
                v = to_card(l, v);
                __builtin_memcpy(q, &v, l.cpp);
                continue;
            }
            uint32_t v = 0;
            __builtin_memcpy(&v, q, l.cpp);
            v = to_card(l, v);
            for (uint32_t yy = 0; yy < l.sy; ++yy)
                for (uint32_t xx = 0; xx < l.sx; ++xx) {
                    volatile uint8_t* p = mem + l.at(level, sx + xx, sy + yy);
                    for (uint32_t k = 0; k < l.cpp; ++k) p[k] = static_cast<uint8_t>(v >> 8 * k);
                }
        }
    return true;
}

bool kyro_pipe_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                         const void* data) {
    return tex_rows(dev_of(self), t, level, layer, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true);
}
bool kyro_pipe_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                        void* data) {
    return tex_rows(dev_of(self), t, level, layer, x, y, w, h, static_cast<uint8_t*>(data), false);
}

// D28S4 words as the software pipe takes them (FbDev::pipe_zs_words): depth through binary32, the zero marker above all;
// S 3:0, mantissa 21:4, sign 22, exponent 31:23 (KYRO-Architecture-Notes.md:4131-4143)
uint32_t d28_enc(float z) { return kyro_depth_pack(fbits(z), 0); }
float d28_dec(uint32_t w) { return fm::from_bits(kyro_depth_unpack(w)); }
const pipe::DepthCodec kD28S4{d28_enc, d28_dec, ~15u, 0, 4, false}, kD28{d28_enc, d28_dec, ~15u, 0, 0, false};

// FbDev::pipe_zs_words: the words of a depth buffer, which hold them only between scenes
const pipe::DepthCodec* kyro_pipe_zs_words(FbDev* self, const pipe::Texture& t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t* words, bool write) {
    KyroDev* d = dev_of(self);
    Scene& s = d->scene;
    if (!kyro_pipe_zs_size(self, t.fmt, t.width, t.height, 0) || x + w > t.width || y + h > t.height || !cpu_access(d, t.mem.vram, t.mem.size)) return nullptr;
    if (s.zclear && s.zs.vram == t.mem.vram) zs_fill(d, s.zs, kyro_depth_pack(s.zclear_depth, s.zclear_stencil)), s.zclear = false;
    const uint32_t pitch = zs_pitch(t.width) / 4;
    volatile uint32_t* base = d->base.pixels + t.mem.vram / 4;
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t i = 0; i < w; ++i) {
            volatile uint32_t& word = base[size_t{y + j} * pitch + x + i];
            if (write) word = words[size_t{j} * w + i];
            else words[size_t{j} * w + i] = word;
        }
    return t.fmt == PipeFmt::kZ24UnormS8Uint ? &kD28S4 : &kD28;
}

// FbDev::fixed_exact: the state without closest modes; batches with two textures or fog need their vertices
bool kyro_fixed_exact(FbDev* self, const pipe::State& st) {
    return fixed_exact_by_notes(*self, [&] {
        Draw dr;
        if (build_state(dev_of(self), st, dr)) self->fixed_batch_check = dr.stages == 2 || dr.fog;
    });
}

// FbDev::fixed_batch_exact: the closest modes the vertices of b choose
bool kyro_fixed_batch_exact(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    Draw dr;
    bool on = false;
    fixed_exact_by_notes(*self, [&] { on = build_state(dev_of(self), st, dr); });
    if (!on) return true;
    if (two_q(dr, b)) return pipe_decline(*self, "projective coordinates of two textures");
    for (uint32_t i = 0; dr.fog && i + 3 <= b.verts; i += 3) {
        CVert p[3];
        for (uint32_t j = 0; j < 3; ++j) cvert_of(b, i + j, dr, p[j]);
        const CVert* v[3] = {&p[0], &p[1], &p[2]};
        if (const char* why = fog_note(dr, v)) return pipe_decline(*self, why);
    }
    return true;
}

// --- the device ---

void kyro_flush(FbDev* self) { (void)render_scene(dev_of(self), false); }
void kyro_wait_idle(FbDev* self) { (void)render_scene(dev_of(self), true); }

void kyro_vram_free(FbDev* self, uint64_t off, uint64_t bytes) {
    KyroDev* d = dev_of(self);
    if (scene_uses(d, off, bytes)) {
        (void)render_scene(d, true);
        Scene& s = d->scene;
        const auto in = [&](uint64_t a) { return a >= off && a < off + bytes; };
        if (in(s.target.vram) || (s.zs.valid() && in(s.zs.vram))) s.target = {}, s.zs = {}, s.zclear = false;
    }
    render_wait(d);
}

// A buffer shown is complete
bool kyro_set_scanout_3d(FbDev* self, uint32_t vram_off, bool vsync) {
    KyroDev* d = dev_of(self);
    if (d->scene.target.valid() && d->scene.target.vram == vram_off) (void)render_scene(d, true);
    else render_wait(d);
    return kyro_hw_set_scanout(self, vram_off, vsync);
}

void kyro_pipe_caps(FbDev*, abi::PipeCaps& c) {
    using F = PipeBlendFactor;
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed);
    c.features = abi::kPipeFeatHw;
    c.max_tex_size = kMaxTex, c.max_fs_units = 2, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(64.0f);
    c.env_ops = bit(PipeEnvOp::kReplace) | bit(PipeEnvOp::kModulate) | bit(PipeEnvOp::kAdd) | bit(PipeEnvOp::kAddSigned) |
                bit(PipeEnvOp::kInterpolate) | bit(PipeEnvOp::kSubtract);
    c.blend_src = bit(F::kZero) | bit(F::kOne) | bit(F::kDstColor) | bit(F::kOneMinusDstColor) | bit(F::kSrcAlpha) | bit(F::kOneMinusSrcAlpha);
    c.blend_dst = bit(F::kZero) | bit(F::kOne) | bit(F::kSrcColor) | bit(F::kOneMinusSrcColor) | bit(F::kSrcAlpha) | bit(F::kOneMinusSrcAlpha);
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd);
    c.stencil_ops = 0xff, c.stencil_bits = 4;
    c.tex_wraps = bit(abi::PipeWrap::kRepeat) | bit(abi::PipeWrap::kMirroredRepeat) | bit(abi::PipeWrap::kClampToEdge) | bit(abi::PipeWrap::kClamp);
    c.fixed_flags = 0;
}

uint32_t kyro_pipe_fmt_caps(FbDev*, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    pipe::Texture t;
    t.fmt = f, t.width = t.height = 64;
    TexLayout l;
    if (l.init(t)) c |= abi::kFmtCapFilter;
    if (f == PipeFmt::kB8G8R8A8Unorm || f == PipeFmt::kB5G6R5Unorm || f == PipeFmt::kB5G5R5A1Unorm || f == PipeFmt::kB4G4R4A4Unorm)
        c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    if (f == PipeFmt::kZ16Unorm || f == PipeFmt::kZ24UnormS8Uint || f == PipeFmt::kZ32Float) c |= abi::kFmtCapRender;
    return c;
}

} // namespace

void init_pipe(KyroDev* d) {
    FbDev& b = d->base;
    d->scene_off = d->cursor_off - scene_bytes(d->vram);
    d->scene_off &= ~(KYRO_SCENE_PB_OFFSET - 1);
    d->pb_dwords = (d->cursor_off - d->scene_off - KYRO_SCENE_PB_OFFSET) / 4;
    d->reserved = (d->vram < kVramMin ? d->vram : kVramMin) - d->scene_off;
    b.vram_low_end = d->scene_off;
    b.hw_3d_accel = true;
    b.pipe_caps = kyro_pipe_caps, b.pipe_fmt_caps = kyro_pipe_fmt_caps;
    b.pipe_tex_size = kyro_pipe_tex_size, b.pipe_tex_write = kyro_pipe_tex_write, b.pipe_tex_read = kyro_pipe_tex_read;
    b.pipe_zs_size = kyro_pipe_zs_size;
    b.tnl_coord_min = -2.0f * kMaxRender, b.tnl_coord_max = 3.0f * kMaxRender; // clipped to the target here
    b.pipe_clear = kyro_pipe_clear, b.draw_tris = kyro_draw_tris;
    b.fixed_exact = kyro_fixed_exact, b.fixed_batch_exact = kyro_fixed_batch_exact, b.pipe_zs_words = kyro_pipe_zs_words;
    b.hw_flush = kyro_flush, b.hw_wait_idle = kyro_wait_idle, b.hw_stop = kyro_wait_idle, b.hw_vram_free = kyro_vram_free;
    b.hw_set_scanout = kyro_set_scanout_3d;
    b.target_row_align = kTileH;
}

} // namespace fb::kyro
