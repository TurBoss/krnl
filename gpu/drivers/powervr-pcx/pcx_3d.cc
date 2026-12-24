// PowerVR PCX2 3D: the pipe state as scene state (blend classes, alpha test, depth mapping, fog table or pass, texture
// environment), triangles of the shared T&L layer into the scene, clears as scene background, layers and rectangles
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/powervr-pcx/pcx_internal.h"

#include "core/shader/fmath.h"
#include "drivers/common/fixed_util.h"
#include "drivers/common/tnl.h"

namespace fb::pcx {

namespace fm = gpu::fmath;
using abi::PipeBlendFactor;
using abi::PipeCompare;
using abi::PipeEnvOp;
using abi::PipeEnvSrc;
using abi::PipeFmt;
using fixed::note;

namespace {

constexpr uint32_t kMaxTexSize = 1u << kMaxTexLog2, kLineWidthMax = 64;

constexpr uint32_t bit(auto e) { return 1u << static_cast<uint32_t>(e); }

enum Blend { kBlOpaque, kBlOver, kBlAdd, kBlAddAlpha, kBlPremul, kBlModulate, kBlModulateInv, kBlInvisible, kBlUnsupported };

Blend blend_class(const pipe::Blend& b) {
    using F = PipeBlendFactor;
    if (!b.enable || b.logic) return kBlOpaque;
    if (b.eq_rgb != abi::PipeBlendEq::kAdd) return kBlUnsupported;
    const F s = b.src_rgb, d = b.dst_rgb;
    if (s == F::kOne && d == F::kZero) return kBlOpaque;
    if (s == F::kZero && d == F::kOne) return kBlInvisible;
    if (s == F::kSrcAlpha && d == F::kOneMinusSrcAlpha) return kBlOver;
    if ((s == F::kOne || s == F::kOneMinusDstColor) && d == F::kOne) return kBlAdd;
    if (s == F::kSrcAlpha && d == F::kOne) return kBlAddAlpha;
    if (s == F::kOne && d == F::kOneMinusSrcAlpha) return kBlPremul;
    if ((s == F::kDstColor && (d == F::kZero || d == F::kSrcColor)) || (s == F::kZero && d == F::kSrcColor)) return kBlModulate;
    if ((s == F::kZero && d == F::kOneMinusSrcColor) || (s == F::kOneMinusDstColor && d == F::kZero)) return kBlModulateInv;
    return kBlUnsupported;
}

// The closest class of factors without a hardware path
Blend closest_blend(const pipe::Blend& b) {
    using F = PipeBlendFactor;
    if (b.dst_rgb == F::kZero) return kBlOpaque;
    if (b.dst_rgb == F::kOne) return kBlAdd;
    return kBlOver;
}

bool is_primary(uint32_t s) { return s == static_cast<uint32_t>(PipeEnvSrc::kPrimary) || s == static_cast<uint32_t>(PipeEnvSrc::kPrevious); }
bool is_texture(uint32_t s) { return s == static_cast<uint32_t>(PipeEnvSrc::kTexture) || s == static_cast<uint32_t>(PipeEnvSrc::kTexture0); }
constexpr uint32_t kOpColor = static_cast<uint32_t>(abi::PipeEnvOperand::kColor), kOpAlpha = static_cast<uint32_t>(abi::PipeEnvOperand::kAlpha);

// glTexEnv of unit 0 as the hardware's modulation: what the colour and the alpha take of the texel
enum EnvPart { kEnvPrim, kEnvTex, kEnvMod, kEnvDecal, kEnvOther };
void env_class(const abi::PipeTexEnv& e, EnvPart& rgb, EnvPart& al) {
    const auto op_rgb = static_cast<PipeEnvOp>(e.op_rgb), op_a = static_cast<PipeEnvOp>(e.op_a);
    auto modulate = [](const uint32_t* src, const uint32_t* opnd, uint32_t want) {
        return opnd[0] == want && opnd[1] == want && ((is_texture(src[0]) && is_primary(src[1])) || (is_primary(src[0]) && is_texture(src[1])));
    };
    rgb = al = kEnvOther;
    if (e.shift_rgb || e.shift_a) return;
    if (op_rgb == PipeEnvOp::kReplace && e.operand_rgb[0] == kOpColor) rgb = is_texture(e.src_rgb[0]) ? kEnvTex : is_primary(e.src_rgb[0]) ? kEnvPrim : kEnvOther;
    else if (op_rgb == PipeEnvOp::kModulate && modulate(e.src_rgb, e.operand_rgb, kOpColor)) rgb = kEnvMod;
    else if (op_rgb == PipeEnvOp::kInterpolate && is_texture(e.src_rgb[0]) && is_primary(e.src_rgb[1]) && is_texture(e.src_rgb[2]) &&
             e.operand_rgb[0] == kOpColor && e.operand_rgb[1] == kOpColor && e.operand_rgb[2] == kOpAlpha)
        rgb = kEnvDecal;
    if (op_a == PipeEnvOp::kReplace && e.operand_a[0] == kOpAlpha) al = is_texture(e.src_a[0]) ? kEnvTex : is_primary(e.src_a[0]) ? kEnvPrim : kEnvOther;
    else if (op_a == PipeEnvOp::kModulate && modulate(e.src_a, e.operand_a, kOpAlpha)) al = kEnvMod;
}

// Eye distance of a depth value through the projection and depth range
float fog_distance(const PcxDev* d, const pipe::State& st, float dv) {
    const float* P = st.ff->projection.m;
    const float n = st.vp.znear, f = st.vp.zfar;
    const float zw = d->polarity == 2 ? dv / kDepthScale : 1.0f - dv / kDepthScale;
    const float zn = f != n ? 2.0f * (zw - n) / (f - n) - 1.0f : 0.0f;
    const float den = zn * P[11] - P[10];
    if (fm::fabs(den) < 1e-20f) return 1e30f;
    return fm::fabs((P[14] - zn * P[15]) / den);
}

float gl_fog_amount(const pipe::Fixed& f, float z) {
    float v;
    switch (f.fog) {
    case abi::PipeFog::kLinear: v = f.fog_end != f.fog_start ? (f.fog_end - z) / (f.fog_end - f.fog_start) : 1.0f; break;
    case abi::PipeFog::kExp: v = fm::exp(-f.fog_density * z); break;
    default: v = fm::exp(-(f.fog_density * z) * (f.fog_density * z)); break;
    }
    return 1.0f - fm::clamp(v, 0.0f, 1.0f);
}

// Per pixel fog: the ISP looks up U depth >> FOGAMOUNT, 128 entries per octave, halving per octave (HWREF 8.7). With
// the whole depth range in the first octave the table is the GL fog curve itself; else the vendor's 2^-x table with the
// octave that puts its half point on GL's (CAPS 2.6), whichever is closer to GL over the depth range
uint32_t vendor_fog(uint32_t D, uint32_t amount) {
    const uint32_t i = D >> amount, j = i & (kFogEntries - 1), oct = i / kFogEntries;
    const uint32_t e = j ? static_cast<uint32_t>(256.0f * fm::exp2(-static_cast<float>(j) / kFogEntries)) : 255;
    return oct > 9 ? 0 : e >> oct;
}

// The fog table / octave and colour of the fog state; false: unchanged
bool fog_compute(PcxDev* d, const pipe::State& st, uint32_t* table, uint32_t& rgb32, uint32_t& amount, bool& custom) {
    const pipe::Fixed& f = *st.ff;
    const float dmax = kDepthScale * 2147483648.0f;
    const uint32_t shift = static_cast<uint32_t>(fm::ceil(fm::log2(dmax / kFogEntries)));
    constexpr uint32_t kSamples = 256;
    rgb32 = fixed::unorm8(f.fog_color[0]) << 16 | fixed::unorm8(f.fog_color[1]) << 8 | fixed::unorm8(f.fog_color[2]);
    for (uint32_t i = 0; i < kFogEntries; ++i) {
        const float dv = (static_cast<float>(i) + 0.5f) * static_cast<float>(1u << shift) / 2147483648.0f;
        table[i] = static_cast<uint32_t>(fm::iround(fm::clamp(gl_fog_amount(f, fog_distance(d, st, dv)), 0.0f, 1.0f) * 255.0f));
    }
    float lo = 0.0f, hi = kDepthScale;
    for (uint32_t i = 0; i < 40; ++i) {
        const float m = 0.5f * (lo + hi);
        if (gl_fog_amount(f, fog_distance(d, st, m)) > 0.5f) lo = m;
        else hi = m;
    }
    amount = static_cast<uint32_t>(cl<int32_t>(fm::iround(fm::log2(fm::max(lo * 2147483648.0f / 128.0f, 1.0f))), 0, 31));
    float err_table = 0.0f, err_vendor = 0.0f; // mean error of both lookups against GL (the blend scales by f / 256)
    for (uint32_t i = 0; i < kSamples; ++i) {
        const float df = (static_cast<float>(i) + 0.5f) * dmax / kSamples;
        const uint32_t D = static_cast<uint32_t>(df);
        const float a = gl_fog_amount(f, fog_distance(d, st, df / 2147483648.0f));
        err_table += fm::fabs(static_cast<float>(table[mn(D >> shift, kFogEntries - 1)]) / 256.0f - a);
        err_vendor += fm::fabs(static_cast<float>(vendor_fog(D, amount)) / 256.0f - a);
    }
    custom = err_table <= err_vendor;
    if (custom) amount = shift;
    return rgb32 != d->fog_rgb || amount != d->fog_amount || custom != d->fog_custom ||
           (custom && __builtin_memcmp(table, d->fog_table, sizeof(d->fog_table)));
}

// One table per render: a different fog while the scene holds fogged geometry goes to the per vertex pass (false)
bool update_fog(PcxDev* d, const pipe::State& st) {
    uint32_t table[kFogEntries], rgb32, amount;
    bool custom;
    if (!fog_compute(d, st, table, rgb32, amount, custom)) return true;
    if (d->scene_open && d->scene_fogged) return false;
    d->fog_rgb = rgb32, d->fog_amount = amount, d->fog_custom = custom;
    __builtin_memcpy(d->fog_table, table, sizeof(table));
    if (d->scene_open) d->scene.set_fog(d->fog_amount, d->fog_rgb);
    return true;
}

// The window or texture level the card renders into: 32 or 16 bit rows in display memory below 4 GiB
bool target_of(PcxDev* d, const pipe::Surface& s, Target& t) {
    const FbDev* fb = d->fb;
    if (s.fmt != PipeFmt::kB8G8R8A8Unorm && s.fmt != PipeFmt::kB5G6R5Unorm) return pipe_decline(*fb, "powervr-pcx: target format", static_cast<uint32_t>(s.fmt));
    if (s.tiling || s.samples > 1 || s.layer || s.driver_zs) return pipe_decline(*fb, "powervr-pcx: target layout");
    const uint32_t cpp = pipe::fmt_info(s.fmt).bytes;
    uint64_t at = s.mem.vram;
    uint32_t pitch = s.pitch;
    if (!pitch) { // a level of a texture in the driver's layout
        pipe::Texture tx;
        tx.fmt = s.fmt, tx.target = s.target, tx.width = s.tex_width, tx.height = s.tex_height, tx.levels = s.levels;
        SrcLayout l;
        if (s.target != abi::PipeTexTarget::k2D || !l.init(tx) || s.level >= l.levels) return pipe_decline(*fb, "powervr-pcx: target level");
        at += l.off[s.level], pitch = s.width * cpp;
    }
    if (!s.width || !s.height || s.width > kMaxDim || s.height > kMaxDim) return pipe_decline(*fb, "powervr-pcx: target size", s.width);
    if ((pitch & 3u) || (at & 3u) || pitch < s.width * cpp) return pipe_decline(*fb, "powervr-pcx: target pitch", pitch);
    const uint64_t end = at + uint64_t{s.height - 1} * pitch + fixed::align_to(s.width * cpp, 4u);
    if (!fb->vram_bus || end > fb->vram_bytes || fb->vram_bus + end > uint64_t{1} << 32)
        return pipe_decline(*fb, "powervr-pcx: target out of the card's reach");
    t.vram = at, t.pitch = pitch, t.width = s.width, t.height = s.height, t.fmt = s.fmt;
    return true;
}

// A new target: the scene of the old one renders
void set_target(PcxDev* d, const Target& t) {
    if (d->target.valid() && d->target.same(t)) return;
    if (d->scene_open) render_scene(d, false);
    d->target = t;
    d->clear_pending = false, d->depth_cleared = false, d->zclears.clear();
}

float clear_d(const PcxDev* d) { return d->depth_cleared ? depth_value(d, d->clear_depth, d->polarity) : 0.0f; }

// A depth tested draw with another depth mapping than the scene's: the first sets the mapping and the background depth
// (the depth clear value), a later change starts a depth layer (the depths do not compare)
void depth_start(PcxDev* d) {
    const int old = d->scene_polarity;
    d->scene_polarity = d->polarity;
    if (old) return scene_layer(d, 0.0f, false);
    if (!d->scene.layers() && d->scene.bg_depth() != clear_d(d)) {
        if (!d->scene.empty()) { // scissored clears and draws without depth so far: the background stays behind them
            scene_layer(d, clear_d(d), clear_d(d) != 0.0f);
        } else {
            scene_quiesce(d);
            d->scene.set_bg_depth(clear_d(d));
        }
    }
    for (size_t i = 0; i < d->zclears.size() && d->scene_polarity; ++i) scene_zclear(d, d->zclears[i], d->polarity);
}

// What a draw makes of the state (pcxUpdateHWState)
struct Draw {
    State ps;
    bool skip = false, textured = false;
    bool vertex_alpha = false; // the blend reads the vertices' alpha
};

bool build_state(PcxDev* d, const pipe::State& st, Draw& out) {
    const FbDev* fb = d->fb;
    const pipe::Fixed& f = *st.ff;
    State& ps = out.ps;
    ps = State{};
    ps.smooth = d->smooth, ps.us = ps.vs = 1.0f, ps.tex_size = 32.0f;
    const pipe::Blend& b = st.blend[0];
    Blend bl = blend_class(b);
    if (bl == kBlUnsupported) {
        note(fb, b.eq_rgb != abi::PipeBlendEq::kAdd ? "blend equation" : "blend factor");
        bl = closest_blend(b);
    }
    if (b.logic && b.logic_op != abi::PipeLogicOp::kCopy) note(fb, "logic operation");
    const uint32_t cmask = b.color_mask & 7u;
    if (cmask && cmask != 7) note(fb, "colour mask");
    const bool spec = pipe::color_sum(f);
    const bool smooth = !(st.rs.flags & abi::kPipeRsFlatShade);
    out.skip = bl == kBlInvisible || !cmask;

    // alpha test as a texel threshold
    int ref = -1;
    const int r = static_cast<int>(fixed::unorm8(f.alpha_ref));
    switch (f.alpha_func) {
    case PipeCompare::kAlways: break;
    case PipeCompare::kGreater:
        if (r >= 255) out.skip = true; // no alpha is greater than one
        else ref = r + 1;
        break;
    case PipeCompare::kGreaterEqual: ref = r; break;
    case PipeCompare::kNever: out.skip = true; break;
    default: note(fb, "alpha test function");
    }
    if (st.ds.stencil) note(fb, "stencil");
    if (st.rs.flags & abi::kPipeRsPolyStipple) note(fb, "polygon stipple");

    // depth: nearest wins; GREATER / GEQUAL by the reversed mapping
    int polarity = 1;
    if (!st.zs.valid() || !st.ds.depth_test || st.ds.depth_func == PipeCompare::kAlways) {
        ps.depth = kDepthPainter;
    } else {
        ps.depth = kDepthTest;
        if (st.ds.depth_func == PipeCompare::kNever) out.skip = true;
        if (st.ds.depth_func == PipeCompare::kGreater || st.ds.depth_func == PipeCompare::kGreaterEqual) polarity = 2;
        ps.tie_first = st.ds.depth_func == PipeCompare::kLess || st.ds.depth_func == PipeCompare::kGreater || st.ds.depth_func == PipeCompare::kNotEqual;
    }
    d->polarity = polarity;
    const bool zwrite = ps.depth == kDepthTest && st.ds.depth_write;

    // blending: native source over, the PCX2_003 factors, approximations by texture and vertex alpha modifications
    const bool factors = d->chip->blend_factors;
    TexMod mod = kModNone;
    const bool trans = bl != kBlOpaque && bl != kBlInvisible;
    if (trans) {
        ps.ctrl |= kTspTrans, ps.pass = kPassTrans, ps.alpha = kAlphaVertex;
        switch (bl) {
        case kBlAdd:
            if (factors) ps.ctrl |= kTspBlendOneSrc | kTspBlendOneDst;
            else mod = kModAdd, ps.alpha = kAlphaLum;
            break;
        case kBlAddAlpha:
            if (factors) ps.ctrl |= kTspBlendOneDst;
            else mod = kModAddAlpha, ps.alpha = kAlphaLumA;
            break;
        case kBlPremul:
            if (factors) ps.ctrl |= kTspBlendOneSrc;
            else mod = kModUnpremul, ps.alpha = kAlphaUnpremul;
            break;
        case kBlModulate: mod = kModModulate, ps.alpha = kAlphaInvLum; break; // dst x light: a black source at its transparency
        case kBlModulateInv: mod = kModModulateInv, ps.alpha = kAlphaLumDark; break;
        default: break;
        }
        ps.sortable = !st.ds.depth_write || ps.depth == kDepthPainter;
    } else if (ps.depth == kDepthTest && !st.ds.depth_write && !out.skip && ref < 0) {
        note(fb, "opaque geometry without depth writes"); // every object of the shared pass hides those behind it
    }
    // alpha test: thresholded texel alpha in a translucent pass (CAPS 3.7)
    if (ref >= 0 && mod == kModNone) {
        mod = trans ? kModAtest : kModAtestOpaque;
        if (!trans) { // the shared nearest-wins pass gives the whole area its depth: exact only without depth writes
            if (ps.depth == kDepthTest && !out.skip) // failing texels hide what follows; without writes the passes test each other
                note(fb, zwrite ? "depth of alpha tested texels" : "alpha tested geometry without depth writes");
            ps.ctrl |= kTspTrans;
            ps.pass = zwrite ? kPassOTrans : kPassTrans;
            ps.alpha = kAlphaConst;
        }
    } else if (ref >= 0) {
        note(fb, "alpha test with this blend function");
    }

    // fog: the scene's table or a per vertex fog pass
    const bool fog = f.fog != abi::PipeFog::kOff;
    bool fog_vertex = fog && ((f.frag_flags & abi::kPipeFragFogCoord) || (d->scene_open && d->scene.layers()));
    d->fog_on = fog && !fog_vertex;
    if (d->fog_on && !update_fog(d, st)) d->fog_on = false, fog_vertex = true;
    if (!d->fog_on) ps.ctrl |= kTspDisableFog;
    if (fog_vertex) {
        if (trans && !out.skip) note(fb, "fog of translucent geometry"); // the pass fogs what shows through as well
        if (ref >= 0 && !out.skip) note(fb, "fog of alpha tested geometry"); // the pass covers the failing texels too
        ps.fog_pass = true;
        ps.fog_color = fixed::unorm8(f.fog_color[0]) << 16 | fixed::unorm8(f.fog_color[1]) << 8 | fixed::unorm8(f.fog_color[2]);
    }

    // texture and environment (one unit; decal, blend, add and combine approximated)
    const uint32_t units = tnl::tex_units(st);
    if (units & ~1u) note(fb, "texture units");
    EnvPart env_rgb = kEnvMod, env_a = kEnvMod;
    if (units & 1u) {
        env_class(f.unit[0].env, env_rgb, env_a);
        if (env_rgb == kEnvOther || env_a == kEnvOther) note(fb, "texture environment");
        if (env_rgb == kEnvDecal && fmt_alpha(st.tex[1][0].tex)) note(fb, "decal of a texture with alpha"); // drawn as the texel's colour
    }
    if (ref >= 0 && !out.skip && (!(units & 1u) || env_a == kEnvPrim)) note(fb, "alpha test of vertex alpha"); // texel alpha only
    const pipe::Sampler& smp = st.tex[1][0].samp;
    if (ref >= 0 && !out.skip && (units & 1u) && (smp.min != abi::PipeFilter::kNearest || smp.mag != abi::PipeFilter::kNearest))
        note(fb, "alpha test of filtered texels"); // thresholded before the filter: soft edges
    const bool alpha_only = env_rgb == kEnvPrim;
    const bool opaque_tex = env_a == kEnvPrim || (!trans && ref < 0 && mod == kModNone);
    out.textured = (units & 1u) && !out.skip && tex_use(d, st, mod, ref < 0 ? 0 : static_cast<uint8_t>(ref), opaque_tex, alpha_only, ps);
    if (out.textured) {
        ps.kind = smooth ? kTexSmooth : kTex;
        if (ps.alpha == kAlphaLum || ps.alpha == kAlphaInvLum || ps.alpha == kAlphaLumDark) ps.alpha = kAlphaConst;
        else if (ps.alpha == kAlphaLumA || ps.alpha == kAlphaUnpremul) ps.alpha = kAlphaVertex;
        if ((env_rgb == kEnvTex || env_rgb == kEnvDecal) && !alpha_only) ps.white = true, ps.kind = kTex; // the texel's colour
        if (env_a == kEnvTex && ps.alpha == kAlphaVertex) ps.alpha = kAlphaConst;
        if (d->scene_filter < 0 && d->scene_open) d->scene_filter = d->tex_filter;
        const int sf = d->scene_filter >= 0 ? d->scene_filter : d->tex_filter;
        const bool surf = d->chip->surface_bilinear && d->tex_filter == static_cast<int>(kFilterBilinear);
        ps.half_texel = sf == static_cast<int>(kFilterBilinear) || surf ? 0.5f : 0.0f;
        if (surf) ps.ctrl |= kTspBilinear;
        if (!d->chip->surface_bilinear && d->scene_filter >= 0 && d->scene_filter != d->tex_filter) note(fb, "texture filter per draw");
        if (spec) {
            ps.highlight = true; // smooth: the flat word where the object's specular is one colour
            if (ps.kind == kTexSmooth) ps.hl_pass = true;
        }
    } else {
        ps.kind = smooth ? kSmooth : kFlat;
        if (spec) {
            if (smooth) ps.add_spec = true;
            else ps.highlight = true;
        }
        if (ps.ctrl & kTspTrans) { // untextured translucency through the white texel (GUIDE 7.4)
            ps.kind = smooth ? kTexSmooth : kTex;
            ps.const_uv = true, ps.texword = kWhiteTexWord;
            ps.highlight = ps.hl_pass = false;
            if (ref >= 0 && !trans) ps.alpha = kAlphaConst;
        }
    }

    out.vertex_alpha = trans && ps.alpha == kAlphaVertex && !(factors && bl == kBlAdd);
    // scissor planes inside the target, tiles outside skipped
    pipe::Rect rc;
    if (!fixed::clip_rect(st, d->target.width, d->target.height, rc)) out.skip = true;
    ps.sx0 = static_cast<int>(rc.x), ps.sy0 = static_cast<int>(rc.y);
    ps.sx1 = static_cast<int>(rc.x + rc.w), ps.sy1 = static_cast<int>(rc.y + rc.h);
    ps.scissor = rc.x || rc.y || rc.w < d->target.width || rc.h < d->target.height;
    return true;
}

// The open scene, its depth mapping and fog (pcx_ready)
bool ready(PcxDev* d, const Draw& dr) {
    if (!d->scene_open && !scene_open(d)) return false;
    if (dr.textured && d->cur_var && d->cur_var->scene_gen != d->scene_gen) {
        d->cur_var->scene_gen = d->scene_gen;
        if (d->scene_filter < 0) d->scene_filter = d->tex_filter;
    }
    if (dr.ps.depth == kDepthTest && d->scene_polarity != d->polarity) depth_start(d);
    d->scene_fogged |= d->fog_on;
    return true;
}

Vert vert_of(const PcxDev* d, const tnl::Batch& b, uint32_t i, bool textured) {
    const tnl::Vertex& v = b.vertex(i);
    Vert o;
    o.x = v.x, o.y = v.y, o.z = depth_value(d, fm::clamp(v.z, 0.0f, 1.0f), d->polarity), o.rhw = v.rhw;
    o.color = v.argb, o.spec = v.spec;
    o.s = o.t = 0.0f, o.q = 1.0f;
    if (textured) {
        const float* tc = b.tex(i, 0);
        o.s = tc[0], o.t = tc[1], o.q = tc[3];
    }
    return o;
}

bool pcx_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    PcxDev* d = dev_of(self);
    if (d->dead) return pipe_decline(*self, "powervr-pcx: card lost");
    if (!st.ncolor || !st.color[0].valid()) return pipe_decline(*self, "powervr-pcx: no colour target");
    Target t;
    if (!target_of(d, st.color[0], t)) return false;
    set_target(d, t);
    if (b.verts < 3) return true;
    if (!d->scene_open && !scene_open(d)) return pipe_decline(*self, "powervr-pcx: no scene");
    Draw dr;
    d->cur_var = nullptr;
    build_state(d, st, dr);
    if (dr.skip) return true;
    if (!ready(d, dr)) return pipe_decline(*self, "powervr-pcx: no scene");
    // the fog pass's ramp takes the scene's filter: BILINEAR 0 until a texture sets it
    dr.ps.ramp_bilinear = dr.ps.fog_pass && ((d->chip->pcx2_regs && d->scene_filter != static_cast<int>(kFilterPoint)) || (dr.ps.ctrl & kTspBilinear));
    if (dr.textured && (d->tc_lo[0] > -fm::inf() || d->tc_lo[1] > -fm::inf()))
        for (uint32_t i = 0; i < b.verts; ++i) {
            const float* tc = b.tex(i, 0);
            const float q = tc[3] != 0.0f ? tc[3] : 1.0f, s = tc[0] / q, t = tc[1] / q;
            if (s < d->tc_lo[0] || s > d->tc_hi[0] || t < d->tc_lo[1] || t > d->tc_hi[1]) {
                note(self, "texture coordinates beyond the clamp"); // the map repeats past its pad
                break;
            }
        }
    if (dr.vertex_alpha)
        for (uint32_t i = 0; i + 3 <= b.verts; i += 3) {
            const uint32_t a = b.vertex(i).argb >> 24;
            if (a != b.vertex(i + 1).argb >> 24 || a != b.vertex(i + 2).argb >> 24) {
                note(self, "vertex alpha across a triangle"); // one 4 bit translucency per object
                break;
            }
        }
    for (uint32_t i = 0; i + 3 <= b.verts; i += 3) {
        const Vert v0 = vert_of(d, b, i, dr.textured), v1 = vert_of(d, b, i + 1, dr.textured), v2 = vert_of(d, b, i + 2, dr.textured);
        dr.ps.proj = dr.textured && (v0.q != 1.0f || v1.q != 1.0f || v2.q != 1.0f);
        if (!d->scene.tri(dr.ps, &v0, &v1, &v2) && scene_full(d) && ready(d, dr)) d->scene.tri(dr.ps, &v0, &v1, &v2);
    }
    d->cur_var = nullptr;
    return true;
}

// Clear colour as the target stores it: 16 bit targets truncate, the nearest 5 / 6 bit value replicated
uint32_t clear_rgb(const Target& t, const float* c) {
    uint32_t rgb = 0;
    for (uint32_t j = 0; j < 3; ++j) {
        uint32_t ub = fixed::unorm8(c[j]);
        if (t.fmt == PipeFmt::kB5G6R5Unorm) {
            const uint32_t bits = j == 1 ? 6 : 5, v = static_cast<uint32_t>(fm::iround(fm::clamp(c[j], 0.0f, 1.0f) * static_cast<float>((1u << bits) - 1)));
            ub = (v << (8 - bits)) | (v >> (2 * bits - 8));
        }
        rgb |= ub << (16 - 8 * j);
    }
    return rgb;
}

// A whole colour clear replaces the scene so far by the background colour; scissored clears are rectangles just in
// front of the background in a new layer; depth needs nothing but a layer
bool pcx_pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& c) {
    PcxDev* d = dev_of(self);
    if (d->dead) return pipe_decline(*self, "powervr-pcx: card lost");
    const bool all = c.mask & abi::kPipeClearNoMasks;
    const bool color = (c.mask & abi::kPipeClearColor) && st.ncolor && st.color[0].valid();
    const bool depth = (c.mask & abi::kPipeClearDepth) && st.zs.valid() && (all || st.ds.depth_write);
    if (!color && !depth) return true;
    if (!st.ncolor || !st.color[0].valid()) return true; // a depth buffer alone: the card keeps none
    Target t;
    if (!target_of(d, st.color[0], t)) return false;
    set_target(d, t);
    pipe::Rect r;
    if (!fixed::clip_rect(st, t.width, t.height, r)) return true;
    const bool full = !r.x && !r.y && r.w == t.width && r.h == t.height;
    if (color) {
        const uint32_t cmask = all ? 7u : st.blend[0].color_mask & 7u;
        if (cmask && cmask != 7) note(self, "colour mask");
        const uint32_t rgb = clear_rgb(t, c.color);
        if (!cmask) {
        } else if (full) { // nothing drawn so far survives
            if (d->chain) close_scene(d);
            else if (d->scene_open) d->scene.reset(), d->scene_polarity = 0, d->scene_filter = -1, d->scene_fogged = false; // as a new scene
            d->clear_pending = true, d->clear_rgb = rgb;
            if (d->scene_open) d->scene.set_clear(true, rgb);
        } else {
            if (d->scene_open && !d->scene.empty()) scene_layer(d, 0.0f, false);
            if ((d->scene_open || scene_open(d)) &&
                !d->scene.rect(static_cast<int>(r.x), static_cast<int>(r.y), static_cast<int>(r.x + r.w), static_cast<int>(r.y + r.h), kDepthFloor, rgb) &&
                scene_full(d))
                d->scene.rect(static_cast<int>(r.x), static_cast<int>(r.y), static_cast<int>(r.x + r.w), static_cast<int>(r.y + r.h), kDepthFloor, rgb);
        }
    }
    if (depth) {
        const float z = fm::clamp(c.depth, 0.0f, 1.0f);
        if (full) {
            d->clear_depth = z, d->depth_cleared = true;
            d->zclears.clear();
            if (d->scene_open && d->scene_polarity) scene_layer(d, clear_d(d), clear_d(d) != 0.0f);
        } else {
            const ZClear zc{static_cast<int>(r.x), static_cast<int>(r.y), static_cast<int>(r.x + r.w), static_cast<int>(r.y + r.h), z};
            if (!d->zclears.push(zc)) return pipe_decline(*self, "powervr-pcx: out of memory");
            if (d->scene_open && d->scene_polarity) scene_zclear(d, zc, d->scene_polarity);
        }
    }
    return true;
}

uint32_t cpp_of(PipeFmt f) { return pipe::fmt_info(f).bytes; }

// Depth buffers hold nothing: the card resolves visibility per tile on chip
uint64_t pcx_pipe_zs_size(FbDev*, PipeFmt fmt, uint32_t w, uint32_t h, uint32_t) {
    return (fmt == PipeFmt::kZ16Unorm || fmt == PipeFmt::kZ24UnormS8Uint) && w && h && w <= kMaxDim && h <= kMaxDim ? 4096 : 0;
}

// Levels in their own format, tight rows: the maps are built from them when drawn
uint64_t pcx_pipe_tex_size(FbDev*, const pipe::Texture& t) {
    if (pipe::fmt_info(t.fmt).kind == pipe::kDepth) // attachments of render to texture: visibility stays on chip
        return t.target == abi::PipeTexTarget::k2D && t.levels <= 1 && t.depth == 1 ? pcx_pipe_zs_size(nullptr, t.fmt, t.width, t.height, 0) : 0;
    if (t.depth != 1 || t.samples > 1 || (t.target != abi::PipeTexTarget::k2D && t.target != abi::PipeTexTarget::k1D)) return 0;
    if (!tex_format_ok(t.fmt) || !t.width || !t.height || t.width > kMaxTexSize || t.height > kMaxTexSize) return 0;
    SrcLayout l;
    if (t.levels > fixed::log2_floor(mx(t.width, t.height)) + 1 || !l.init(t)) return 0;
    return l.bytes;
}

bool tex_rows(PcxDev* d, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    if (t.driver_zs || pipe::fmt_info(t.fmt).kind == pipe::kDepth)
        return pipe_decline(*d->fb, "powervr-pcx: the card keeps no depth buffer");
    const uint32_t cpp = cpp_of(t.fmt);
    uint64_t base = 0;
    uint32_t pitch;
    if (t.driver_layout) {
        SrcLayout l;
        if (!l.init(t) || level >= l.levels) return false;
        base = l.off[level], pitch = mx<uint32_t>(t.width >> level, 1u) * cpp;
    } else {
        pitch = t.pitch ? t.pitch : t.width * cpp;
    }
    if (layer || !w || !h) return false;
    const uint64_t start = t.mem.vram + base, bytes = uint64_t{y + h - 1} * pitch + uint64_t{x + w} * cpp;
    // the card renders into textures of the display's memory: those reads wait for it
    if (kick_writes(d, t.mem.vram, t.mem.size)) wait_render(d, d->seq_kicked);
    if (t.mem.vram < d->fb->vram_bytes && d->target.valid() && d->target.vram < t.mem.vram + t.mem.size && t.mem.vram < d->target.vram + uint64_t{d->target.pitch} * d->target.height) {
        render_scene(d, false);
        wait_render(d, d->seq_kicked);
    }
    uint8_t* mem = cpu_of(d, start, bytes);
    if (!mem) return false;
    for (uint32_t j = 0; j < h; ++j, data += w * cpp) {
        volatile uint8_t* row = mem + uint64_t{y + j} * pitch + x * cpp;
        if (write) for (uint32_t i = 0; i < w * cpp; ++i) row[i] = data[i];
        else for (uint32_t i = 0; i < w * cpp; ++i) data[i] = row[i];
    }
    if (write) tex_written(d, t, level, x, y, w, h);
    return true;
}

bool pcx_pipe_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data) {
    return tex_rows(dev_of(self), t, level, layer, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true);
}
bool pcx_pipe_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, void* data) {
    return tex_rows(dev_of(self), t, level, layer, x, y, w, h, static_cast<uint8_t*>(data), false);
}

void pcx_pipe_caps(FbDev* self, abi::PipeCaps& c) {
    using F = PipeBlendFactor;
    const PcxDev* d = dev_of(self);
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed);
    c.features = abi::kPipeFeatHw;
    c.max_tex_size = kMaxTexSize, c.max_fs_units = 1, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(static_cast<float>(kLineWidthMax));
    c.env_ops = bit(PipeEnvOp::kReplace) | bit(PipeEnvOp::kModulate) | bit(PipeEnvOp::kInterpolate);
    c.blend_src = bit(F::kZero) | bit(F::kOne) | bit(F::kSrcAlpha) | bit(F::kDstColor) | bit(F::kOneMinusDstColor);
    c.blend_dst = bit(F::kZero) | bit(F::kOne) | bit(F::kOneMinusSrcAlpha) | bit(F::kSrcColor) | bit(F::kOneMinusSrcColor);
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd);
    c.stencil_ops = 0;
    c.tex_wraps = bit(abi::PipeWrap::kRepeat) | bit(abi::PipeWrap::kClampToEdge) | bit(abi::PipeWrap::kClamp) |
                  bit(abi::PipeWrap::kClampToBorder) | bit(abi::PipeWrap::kMirroredRepeat);
    c.fixed_flags = 0;
    (void)d;
}

uint32_t pcx_pipe_fmt_caps(FbDev*, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    if (tex_format_ok(f)) c |= abi::kFmtCapFilter;
    if (f == PipeFmt::kB2G3R3Unorm) c |= abi::kFmtCapTexture; // 8-bit 3-3-2 maps, hwtexas.h MASK_8_16_MAPS
    if (f == PipeFmt::kB8G8R8A8Unorm || f == PipeFmt::kB5G6R5Unorm) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    if (f == PipeFmt::kZ16Unorm || f == PipeFmt::kZ24UnormS8Uint) c |= abi::kFmtCapRender;
    return c;
}

} // namespace

void init_pipe(PcxDev* d) {
    FbDev& b = *d->fb;
    b.pipe_caps = pcx_pipe_caps, b.pipe_fmt_caps = pcx_pipe_fmt_caps;
    b.pipe_tex_size = pcx_pipe_tex_size, b.pipe_tex_write = pcx_pipe_tex_write, b.pipe_tex_read = pcx_pipe_tex_read;
    b.pipe_zs_size = pcx_pipe_zs_size;
    b.tnl_coord_min = -1024.0f, b.tnl_coord_max = 2048.0f; // a guard band of a window around the tile grid (planes in floats)
    b.pipe_clear = pcx_pipe_clear, b.draw_tris = pcx_draw_tris;
    b.pipe_tex_sys = true;
}

} // namespace fb::pcx
