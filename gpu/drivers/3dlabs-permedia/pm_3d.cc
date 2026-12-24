// 3Dlabs Permedia 2 / 2v / 3: fixed-function triangles through the Delta unit, textures in their native layouts,
// clears and blits
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/fixed.h"
#include "core/shader/fmath.h"
#include "core/util/sw_tex.h"
#include "drivers/3dlabs-common/tex_env.h"
#include "drivers/3dlabs-permedia/pm_internal.h"
#include "drivers/common/tnl.h"

namespace fb::pm {

namespace {

using namespace glint;
using namespace fixed;
namespace fm = gpu::fmath;
using abi::PipeBlendEq;
using abi::PipeBlendFactor;
using abi::PipeCompare;
using abi::PipeEnvOp;
using abi::PipeEnvOperand;
using abi::PipeEnvSrc;
using abi::PipeStencilOp;
using abi::PipeWrap;

constexpr uint32_t kPm2TexAlign = 64; // level offsets (Mesa PM2_TEX_ALIGN)
constexpr uint32_t kMaxTex = 2048;

template <typename E> constexpr uint32_t bit(E e) { return 1u << static_cast<uint32_t>(e); }
uint32_t dim(uint32_t v, uint32_t l) { return v >> l ? v >> l : 1u; }
uint32_t ceil_log2(uint32_t v) { return v > 1 ? log2_floor(v - 1) + 1 : 0; }

// --- formats ---

struct TexFmt {
    PipeFmt f;
    uint8_t cpp, pm2, pm3; // 0xff: not on that chip
    bool alpha;
};
constexpr TexFmt kTexFmts[] = {
    {PipeFmt::kB8G8R8A8Unorm, 4, kFmt8888, kPm3Tex8888, true},
    {PipeFmt::kB5G6R5Unorm, 2, kFmt565, kPm3Tex565, false},
    {PipeFmt::kB4G4R4A4Unorm, 2, kFmt4444, kPm3Tex4444, true},
    {PipeFmt::kB5G5R5A1Unorm, 2, kFmt5551, kPm3Tex5551, true},
    {PipeFmt::kB2G3R3Unorm, 1, kFmt332, kPm3TexB2G3R3, false},
};
const TexFmt* tex_fmt(const PmDev* d, PipeFmt f) {
    for (const TexFmt& t : kTexFmts)
        if (t.f == f && (is_pm3(d) ? t.pm3 : t.pm2) != 0xff) return &t;
    return nullptr;
}
bool depth_fmt(const PmDev* d, PipeFmt f) { return f == PipeFmt::kZ16Unorm || (is_pm3(d) && f == PipeFmt::kZ24UnormS8Uint); }

// Frame buffer format codes of AlphaBlendMode / DitherMode, ~0 if the chip cannot draw into it
uint32_t render_fmt(const PmDev* d, PipeFmt f) {
    switch (f) {
    case PipeFmt::kB8G8R8A8Unorm: return is_pm3(d) ? kPm3Fmt8888 : kFmt8888;
    case PipeFmt::kB5G6R5Unorm: return is_pm3(d) ? kPm3Fmt565 : kFmt565;
    case PipeFmt::kB5G5R5A1Unorm: return is_pm3(d) ? ~0u : kFmt5551;
    case PipeFmt::kB4G4R4A4Unorm: return is_pm3(d) ? ~0u : kFmt4444;
    default: return ~0u;
    }
}
bool fmt_alpha(PipeFmt f) { return f == PipeFmt::kB8G8R8A8Unorm || f == PipeFmt::kB5G5R5A1Unorm || f == PipeFmt::kB4G4R4A4Unorm; }

// A colour as a pixel of the format
uint32_t pack_pixel(PipeFmt f, const float* c) {
    auto field = [c](uint32_t i, uint32_t max) {
        return static_cast<uint32_t>(fm::iround(fm::clamp(c[i], 0.0f, 1.0f) * static_cast<float>(max)));
    };
    switch (f) {
    case PipeFmt::kB5G6R5Unorm: return field(0, 31) << 11 | field(1, 63) << 5 | field(2, 31);
    case PipeFmt::kB5G5R5A1Unorm: return field(3, 1) << 15 | field(0, 31) << 10 | field(1, 31) << 5 | field(2, 31);
    case PipeFmt::kB4G4R4A4Unorm: return field(3, 15) << 12 | field(0, 15) << 8 | field(1, 15) << 4 | field(2, 15);
    case PipeFmt::kB2G3R3Unorm: return field(0, 7) << 5 | field(1, 7) << 2 | field(2, 3);
    default: return pack_constant(c);
    }
}

// --- texture layouts ---

// Level `level` of a texture: Permedia 2 rows of a partial product width, 32 x 32 subpatches for sampled-only
// textures; Permedia 3 rows of at least 2 x 2 texels, its 2 x 2 patches for sampled-only textures
struct Level {
    uint64_t off = 0; // from the texture start
    uint32_t w = 1, h = 1, pitch = 0, rows = 0;
    bool tiled = false;
};
bool sampled_only(uint32_t use) {
    return use && !(use & (abi::kTexUseTarget | abi::kTexUseDepth | abi::kTexUseScanout | abi::kTexUseStorage));
}
bool tex_level(const PmDev* d, const pipe::Texture& t, uint32_t level, Level& out) {
    const uint32_t cpp = pipe::fmt_info(t.fmt).bytes;
    if (!cpp) return false;
    if (t.pitch && !t.driver_layout) { // linear rows of a surface, one level
        out = Level{0, t.width, t.height, t.pitch / cpp, t.height, false};
        return !level && !(t.pitch % cpp);
    }
    const bool tile = sampled_only(t.use);
    uint64_t off = 0;
    for (uint32_t l = 0;; ++l) {
        Level v;
        v.w = dim(t.width, l), v.h = dim(t.height, l);
        if (is_pm3(d)) {
            const uint32_t w = v.w < 2 ? 2 : v.w;
            v.tiled = tile, v.rows = align_to(v.h < 2 ? 2 : v.h, 2);
            v.pitch = tile ? align_to(w, 2) : align_to(w, cpp == 1 ? 16 : 16 / cpp);
            off = (off + kPm3AddrAlign - 1) & ~uint64_t{kPm3AddrAlign - 1};
        } else {
            v.pitch = pp_width(v.w), v.rows = v.h;
            v.tiled = tile && v.w >= 32 && v.h >= 32;
            if (!v.pitch) return false;
            off = (off + kPm2TexAlign - 1) & ~uint64_t{kPm2TexAlign - 1};
        }
        v.off = off;
        if (l == level) return out = v, true;
        off += uint64_t{v.pitch} * v.rows * cpp;
    }
}
uint64_t tex_bytes(const PmDev* d, const pipe::Texture& t) {
    Level v;
    if (!t.levels || !tex_level(d, t, t.levels - 1, v)) return 0;
    return v.off + uint64_t{v.pitch} * v.rows * pipe::fmt_info(t.fmt).bytes;
}

uint32_t morton5(uint32_t v) { return (v & 1) | (v & 2) << 1 | (v & 4) << 2 | (v & 8) << 3 | (v & 16) << 4; }
// Texel index of (x, y) in a level
uint64_t texel_at(const PmDev* d, const Level& v, uint32_t x, uint32_t y) {
    if (!v.tiled) return uint64_t{y} * v.pitch + x;
    if (is_pm3(d)) return uint64_t{y & ~1u} * v.pitch + (y & 1) * 2 + (x & ~1u) * 2 + (x & 1);
    return uint64_t{y >> 5} * 32 * v.pitch + (morton5(y & 31) << 1) + (x >> 5) * 1024 + morton5(x & 31);
}

uint64_t pm_tex_size(FbDev* self, const pipe::Texture& t) {
    const PmDev* d = dev_of(self);
    const bool flat = t.target == abi::PipeTexTarget::k2D || t.target == abi::PipeTexTarget::k1D || t.target == abi::PipeTexTarget::kRect;
    if (!flat || t.depth != 1 || t.samples > 1 || !t.width || !t.height || t.width > kMaxTex || t.height > kMaxTex ||
        t.levels > kMaxLevels || !(tex_fmt(d, t.fmt) || depth_fmt(d, t.fmt)))
        return 0;
    // the map size is a power of two; other sizes only as targets
    if (!(pow2(t.width) && pow2(t.height)) && !(t.use && !(t.use & abi::kTexUseSampled) && t.levels == 1)) return 0;
    return tex_bytes(d, t);
}

// The CPU's texels through the aperture: rows of linear levels, texel by texel in patches. Permedia 3 levels of one
// texel width or height are stored twice as wide or high, both copies written.
bool tex_rows(PmDev* d, const pipe::Texture& t, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    Level v;
    const uint32_t cpp = pipe::fmt_info(t.fmt).bytes;
    if (!tex_level(d, t, level, v) || x + w > v.w || y + h > v.h) return false;
    const uint64_t base = (t.driver_layout ? t.mem.vram : t.mem.vram) + v.off;
    if (base + uint64_t{v.pitch} * v.rows * cpp > d->base.vram_bytes) return false;
    pm_wait_idle(&d->base);
    volatile uint8_t* vram = d->vram + base;
    const bool twice_x = is_pm3(d) && v.w == 1, twice_y = is_pm3(d) && v.h == 1;
    auto put = [&](uint32_t tx, uint32_t ty, const uint8_t* src) {
        volatile uint8_t* p = vram + texel_at(d, v, tx, ty) * cpp;
        if (cpp == 4) *reinterpret_cast<volatile uint32_t*>(p) = abi::cpu_to_le32(abi::rd_le32(src));
        else if (cpp == 2) *reinterpret_cast<volatile uint16_t*>(p) = abi::cpu_to_le16(abi::rd_le16(src));
        else *p = *src;
    };
    for (uint32_t r = 0; r < h; ++r) {
        uint8_t* row = data + size_t{r} * w * cpp;
        for (uint32_t i = 0; i < w; ++i) {
            uint8_t* px = row + size_t{i} * cpp;
            if (!write) {
                volatile uint8_t* p = vram + texel_at(d, v, x + i, y + r) * cpp;
                if (cpp == 4) abi::wr_le32(px, abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(p)));
                else if (cpp == 2) abi::wr_le16(px, abi::le16_to_cpu(*reinterpret_cast<volatile uint16_t*>(p)));
                else *px = *p;
                continue;
            }
            put(x + i, y + r, px);
            if (twice_x) put(1, y + r, px);
            if (twice_y) put(x + i, 1, px);
            if (twice_x && twice_y) put(1, 1, px);
        }
    }
    mb();
    // the Permedia 3 texture cache keeps old texels: the next draw invalidates it
    d->engine_dirty = true;
    return true;
}

bool pm_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
                  uint32_t h, const void* data) {
    return !layer && tex_rows(dev_of(self), t, level, x, y, w, h, static_cast<uint8_t*>(const_cast<void*>(data)), true);
}
bool pm_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
                 uint32_t h, void* data) {
    return !layer && tex_rows(dev_of(self), t, level, x, y, w, h, static_cast<uint8_t*>(data), false);
}

// Permedia 2 depth buffers in rows of a partial product width, the local buffer has no other; Permedia 3 linear rows
uint64_t pm_zs_size(FbDev* self, PipeFmt f, uint32_t w, uint32_t h, uint32_t) {
    if (is_pm3(dev_of(self)) || f != PipeFmt::kZ16Unorm) return 0;
    const uint32_t p = pp_width(w);
    return p ? uint64_t{p} * h * 2 : 0;
}

// --- targets ---

// Permedia 2 colour buffers whose width has no partial products: linear rows of the next width that has them
constexpr uint32_t kPpRows = 1;

// Where a surface is and how its rows go; false with the reason if the chip cannot draw there
bool target_of(const PmDev* d, const pipe::Surface& s, Target& t, const char*& why) {
    const uint32_t cpp = pipe::fmt_info(s.fmt).bytes;
    why = "pitch";
    if (!cpp || (s.tiling && s.tiling != kPpRows) || s.samples > 1) return why = "layout", false;
    t.cpp = cpp, t.w = s.width, t.h = s.height;
    if (s.tiling) {
        t.off = s.mem.vram, t.pitch = s.pitch / cpp;
    } else if (s.driver_zs) {
        t.off = s.mem.vram, t.pitch = is_pm3(d) ? s.width : pp_width(s.width);
    } else if (s.pitch) {
        if (s.pitch % cpp) return false;
        t.off = s.mem.vram, t.pitch = s.pitch / cpp;
    } else {
        pipe::Texture tx;
        tx.fmt = s.fmt, tx.width = s.tex_width, tx.height = s.tex_height, tx.levels = s.levels, tx.use = s.use;
        tx.driver_layout = true;
        Level v;
        if (!tex_level(d, tx, s.level, v)) return false;
        if (v.tiled) return why = "sampled-only texture layout", false;
        // the units read such levels from a second copy, which drawing would leave behind
        if (is_pm3(d) && (v.w == 1 || v.h == 1)) return why = "level of one texel row or column", false;
        t.off = s.mem.vram + v.off, t.pitch = v.pitch;
    }
    if (t.off % cpp || t.off + uint64_t{t.pitch} * t.h * cpp > d->base.vram_bytes) return why = "offset", false;
    if (is_pm3(d)) return (t.off % kPm3AddrAlign ? (why = "offset", false) : t.pitch <= kPm3MaxCoord);
    uint32_t pp;
    return pp_code(t.pitch, pp) && t.off / cpp < (1u << 24);
}

// --- clears ---

bool pm_clear(FbDev* self, pipe::State& st, const pipe::Clear& c) {
    PmDev* d = dev_of(self);
    const bool all = c.mask & abi::kPipeClearNoMasks;
    const char* why;
    Target t;
    pipe::Rect r;
    if (const pipe::Surface& s = st.color[0]; (c.mask & abi::kPipeClearColor) && st.ncolor && s.valid()) {
        if (!target_of(d, s, t, why)) return pipe_decline(*self, "clear: colour", s.width);
        const uint32_t mask = plane_mask(s.fmt, all ? 15u : st.blend[0].color_mask);
        if (mask && clip_rect(st, s.width, s.height, r) && !fill(d, t.off, t.pitch, t.cpp, r, pack_pixel(s.fmt, c.color), mask))
            return pipe_decline(*self, "clear: colour fill", s.width);
    }
    if (const pipe::Surface& s = st.zs; (c.mask & (abi::kPipeClearDepth | abi::kPipeClearStencil)) && s.valid()) {
        if (!target_of(d, s, t, why)) return pipe_decline(*self, "clear: depth", s.width);
        const bool z16 = s.fmt == PipeFmt::kZ16Unorm, z = (c.mask & abi::kPipeClearDepth) && (all || st.ds.depth_write);
        const double depth = static_cast<double>(fm::clamp(c.depth, 0.0f, 1.0f));
        const uint32_t v = static_cast<uint32_t>(depth * (z16 ? 65535.0 : 16777215.0) + 0.5);
        const uint32_t sten = !z16 && (c.mask & abi::kPipeClearStencil) ? (all ? 255u : st.ds.front.writemask) : 0u;
        // PM3 stencil at bit 24 above the depth (mesa-remeber pm2_regs.h:219, GLINT gamma_regs.h:196 LBRF_StencilPos24)
        const uint32_t px = z16 ? v : v | uint32_t{c.stencil} << 24, mask = (z ? (z16 ? 0xffffu : 0xffffffu) : 0u) | sten << 24;
        if (mask && clip_rect(st, s.width, s.height, r) && !fill(d, t.off, t.pitch, t.cpp, r, px, mask))
            return pipe_decline(*self, "clear: depth fill", s.width);
    }
    (void)ring_kick(d->ring);
    return true;
}

// --- derived state ---

bool src_alpha(PipeBlendFactor f) {
    return f == PipeBlendFactor::kSrcAlpha || f == PipeBlendFactor::kOneMinusSrcAlpha || f == PipeBlendFactor::kSrcAlphaSaturate;
}

// Permedia 2 AlphaBlendMode: the four factor pairs of the X and Mesa drivers (PRM table 5.9)
uint32_t pm2_blend(const PmDev* d, const pipe::Blend& b, PipeFmt fmt, bool dst_alpha) {
    const FbDev* dev = &d->base;
    using F = PipeBlendFactor;
    if (!b.enable || (b.src_rgb == F::kOne && b.dst_rgb == F::kZero)) return 0;
    if (b.eq_rgb != PipeBlendEq::kAdd || (dst_alpha && b.eq_a != PipeBlendEq::kAdd)) note(dev, "blend equation");
    if (dst_alpha && (b.src_a != b.src_rgb || b.dst_a != b.dst_rgb)) note(dev, "separate alpha blend factors");
    uint32_t op;
    if (b.src_rgb == F::kSrcAlpha && b.dst_rgb == F::kOneMinusSrcAlpha) op = 84;
    else if (b.src_rgb == F::kOne && b.dst_rgb == F::kOneMinusSrcAlpha) op = 81 | kAbmRamp >> kAbmOpShift;
    else if (b.src_rgb == F::kZero && b.dst_rgb == F::kOne) op = 16;
    else {
        note(dev, "blend factor");
        if (!src_alpha(b.src_rgb) && !src_alpha(b.dst_rgb)) return 0;
        op = 84;
    }
    return kAbmEnable | op << kAbmOpShift | abm_format(render_fmt(d, fmt)) | kAbmRgb |
           (dst_alpha ? 0u : kAbmNoAlpha);
}

// Permedia 3 AlphaBlendColorMode / AlphaBlendAlphaMode factor codes, ~0 if missing
uint32_t pm3_src_factor(PipeBlendFactor f) {
    using F = PipeBlendFactor;
    switch (f) {
    case F::kZero: return 0;
    case F::kOne: return 1;
    case F::kDstColor: return 2;
    case F::kOneMinusDstColor: return 3;
    case F::kSrcAlpha: return 4;
    case F::kOneMinusSrcAlpha: return 5;
    case F::kDstAlpha: return 6;
    case F::kOneMinusDstAlpha: return 7;
    case F::kSrcAlphaSaturate: return 8;
    default: return ~0u;
    }
}
uint32_t pm3_dst_factor(PipeBlendFactor f) {
    using F = PipeBlendFactor;
    switch (f) {
    case F::kZero: return 0;
    case F::kOne: return 1;
    case F::kSrcColor: return 2;
    case F::kOneMinusSrcColor: return 3;
    case F::kSrcAlpha: return 4;
    case F::kOneMinusSrcAlpha: return 5;
    case F::kDstAlpha: return 6;
    case F::kOneMinusDstAlpha: return 7;
    default: return ~0u;
    }
}
constexpr uint32_t kPm3BlendSrc = bit(PipeBlendFactor::kZero) | bit(PipeBlendFactor::kOne) | bit(PipeBlendFactor::kDstColor) |
                                  bit(PipeBlendFactor::kOneMinusDstColor) | bit(PipeBlendFactor::kSrcAlpha) |
                                  bit(PipeBlendFactor::kOneMinusSrcAlpha) | bit(PipeBlendFactor::kDstAlpha) |
                                  bit(PipeBlendFactor::kOneMinusDstAlpha) | bit(PipeBlendFactor::kSrcAlphaSaturate);
constexpr uint32_t kPm3BlendDst = bit(PipeBlendFactor::kZero) | bit(PipeBlendFactor::kOne) | bit(PipeBlendFactor::kSrcColor) |
                                  bit(PipeBlendFactor::kOneMinusSrcColor) | bit(PipeBlendFactor::kSrcAlpha) |
                                  bit(PipeBlendFactor::kOneMinusSrcAlpha) | bit(PipeBlendFactor::kDstAlpha) |
                                  bit(PipeBlendFactor::kOneMinusDstAlpha);

void pm3_blend(const FbDev* dev, const pipe::Blend& b, uint32_t fmt, bool dst_alpha, Draw& o) {
    if (!b.enable) return;
    auto factor = [dev](uint32_t code, uint32_t fallback) {
        if (code != ~0u) return code;
        note(dev, "blend factor");
        return fallback;
    };
    const uint32_t sc = factor(pm3_src_factor(b.src_rgb), 1), dc = factor(pm3_dst_factor(b.dst_rgb), 0);
    const uint32_t sa = factor(pm3_src_factor(b.src_a), 1), da = factor(pm3_dst_factor(b.dst_a), 0);
    o.blend = kPm3AbmEnable | sc << kPm3AbmSrcShift | dc << kPm3AbmDstShift | fmt << kPm3AbcmFormatShift | kPm3AbcmRgb |
              static_cast<uint32_t>(b.eq_rgb) << kPm3AbcmEqShift;
    o.blend_alpha = kPm3AbmEnable | sa << kPm3AbmSrcShift | da << kPm3AbmDstShift | (dst_alpha ? 0u : kPm3AbamNoDstAlpha) |
                    static_cast<uint32_t>(b.eq_a) << kPm3AbamEqShift;
}

// Permedia 3 stencil operation codes: the saturating ones, no wrapping
uint32_t pm3_stencil_op(const FbDev* dev, PipeStencilOp op) {
    switch (op) {
    case PipeStencilOp::kIncrWrap: note(dev, "stencil operation"); return 3;
    case PipeStencilOp::kDecrWrap: note(dev, "stencil operation"); return 4;
    default: return static_cast<uint32_t>(op);
    }
}

// Sampler and levels of a texture on a hardware unit; false if this texture cannot be sampled
bool tex_unit(const PmDev* d, const pipe::TexBinding& tb, uint32_t unit, TexUnit& u) {
    const FbDev* dev = &d->base;
    const pipe::Texture& t = tb.tex;
    const pipe::Sampler& s = tb.samp;
    const TexFmt* f = tex_fmt(d, t.fmt);
    if (!f || t.depth != 1 || !(t.driver_layout || t.pitch) || t.width > kMaxTex || t.height > kMaxTex) return false;
    const uint32_t first = t.driver_layout ? (t.base_level < t.levels ? t.base_level : t.levels - 1) : 0;
    uint32_t last = t.driver_layout ? (t.max_level < t.levels ? t.max_level : t.levels - 1) : 0;
    if (last < first) last = first;
    u = TexUnit{};
    u.unit = unit, u.cpp = f->cpp, u.fmt = is_pm3(d) ? f->pm3 : f->pm2, u.alpha = f->alpha;
    const uint32_t w = dim(t.width, first), h = dim(t.height, first);
    u.wl = ceil_log2(w), u.hl = ceil_log2(h), u.w = static_cast<float>(w), u.h = static_cast<float>(h);
    u.scale[0] = static_cast<float>(w) / static_cast<float>(1u << u.wl), u.scale[1] = static_cast<float>(h) / static_cast<float>(1u << u.hl);
    const bool npot = u.scale[0] != 1.0f || u.scale[1] != 1.0f;
    if (t.target == abi::PipeTexTarget::kRect) { // coordinates in texels
        u.scale[0] = 1.0f / static_cast<float>(1u << u.wl), u.scale[1] = 1.0f / static_cast<float>(1u << u.hl);
        u.w = u.h = 1.0f;
    }
    if (npot) last = first; // the levels of such a texture do not halve the map size
    u.levels = last - first + 1;
    for (uint32_t l = 0; l < u.levels; ++l) {
        Level v;
        if (!tex_level(d, t, first + l, v)) return false;
        u.addr[l] = t.mem.vram + v.off, u.pitch[l] = v.pitch, u.tiled[l] = v.tiled;
        if (!is_pm3(d) && (u.addr[l] % u.cpp || u.addr[l] / u.cpp >= (1u << 24))) return false;
    }
    u.mag_linear = s.mag == abi::PipeFilter::kLinear;
    u.min_linear = s.min == abi::PipeFilter::kLinear;
    u.mip = s.mip != abi::PipeMipFilter::kNone && u.levels > 1, u.mip_linear = u.mip && s.mip == abi::PipeMipFilter::kLinear;
    u.bias = s.lod_bias, u.min_lod = s.min_lod, u.max_lod = s.max_lod < s.min_lod ? s.min_lod : s.max_lod;
    for (uint32_t a = 0; a < 2; ++a) {
        switch (s.wrap[a]) {
        case PipeWrap::kRepeat: u.wrap[a] = kTrmRepeat, u.period[a] = 1.0f; break;
        case PipeWrap::kMirroredRepeat: u.wrap[a] = kTrmMirror, u.period[a] = 2.0f; break;
        case PipeWrap::kClampToEdge: u.wrap[a] = is_pm3(d) ? 3u : kTrmClamp; break;
        case PipeWrap::kClamp:
            // nearest filters never reach the border; linear ones take the Permedia 3 border clamp (documented)
            if (!u.mag_linear && !u.min_linear) {
                u.wrap[a] = is_pm3(d) ? 3u : kTrmClamp;
                break;
            }
            [[fallthrough]];
        case PipeWrap::kClampToBorder:
            // Permedia 3 clamps sample the border colour; the Permedia 2 has none
            if (!is_pm3(d)) note(dev, "wrap mode");
            u.wrap[a] = kTrmClamp;
            // one texel levels are read as two: the repeated texel instead of the border
            if (is_pm3(d) && dim(a ? t.height : t.width, first) == 1) note(dev, "border of a one texel level"), u.wrap[a] = 3u;
            // and smaller levels of a mipmap, whose coordinates also keep shrinking along such an axis
            else if (is_pm3(d) && u.mip && dim(a ? t.height : t.width, last) == 1) note(dev, "border of a one texel level");
            break;
        default: note(dev, "wrap mode"), u.wrap[a] = is_pm3(d) ? 3u : kTrmClamp; break;
        }
        if (npot && u.period[a] != 0.0f) note(dev, "repeat of a texture of this size"), u.period[a] = 0.0f, u.wrap[a] = is_pm3(d) ? 3u : kTrmClamp;
    }
    return true;
}

// Permedia 2 TextureColorMode of a unit's environment: COPY, DECAL or MODULATE (PRM p.170)
uint32_t pm2_env(const FbDev* dev, const abi::PipeTexEnv& e, uint32_t unit, bool alpha) {
    using O = PipeEnvOperand;
    using S = PipeEnvSrc;
    auto rgb2 = [&](PipeEnvOp op) {
        return e.op_rgb == static_cast<uint32_t>(op) &&
               ((env_is(e.src_rgb[0], e.operand_rgb[0], S::kTexture, O::kColor, unit) && env_is(e.src_rgb[1], e.operand_rgb[1], S::kPrevious, O::kColor, unit)) ||
                (env_is(e.src_rgb[1], e.operand_rgb[1], S::kTexture, O::kColor, unit) && env_is(e.src_rgb[0], e.operand_rgb[0], S::kPrevious, O::kColor, unit)));
    };
    const bool c_tex = e.op_rgb == static_cast<uint32_t>(PipeEnvOp::kReplace) && env_is(e.src_rgb[0], e.operand_rgb[0], S::kTexture, O::kColor, unit);
    const bool c_mod = rgb2(PipeEnvOp::kModulate);
    const bool c_decal = e.op_rgb == static_cast<uint32_t>(PipeEnvOp::kInterpolate) &&
                         env_is(e.src_rgb[0], e.operand_rgb[0], S::kTexture, O::kColor, unit) &&
                         env_is(e.src_rgb[1], e.operand_rgb[1], S::kPrevious, O::kColor, unit) &&
                         env_is(e.src_rgb[2], e.operand_rgb[2], S::kTexture, O::kAlpha, unit);
    const bool a_tex = e.op_a == static_cast<uint32_t>(PipeEnvOp::kReplace) && env_is(e.src_a[0], e.operand_a[0], S::kTexture, O::kAlpha, unit);
    const bool a_frag = e.op_a == static_cast<uint32_t>(PipeEnvOp::kReplace) && env_is(e.src_a[0], e.operand_a[0], S::kPrevious, O::kAlpha, unit);
    const bool a_mod = e.op_a == static_cast<uint32_t>(PipeEnvOp::kModulate) &&
                       ((env_is(e.src_a[0], e.operand_a[0], S::kTexture, O::kAlpha, unit) && env_is(e.src_a[1], e.operand_a[1], S::kPrevious, O::kAlpha, unit)) ||
                        (env_is(e.src_a[1], e.operand_a[1], S::kTexture, O::kAlpha, unit) && env_is(e.src_a[0], e.operand_a[0], S::kPrevious, O::kAlpha, unit)));
    const bool shift = e.shift_rgb || e.shift_a;
    // a texture without alpha reads alpha 1: its alpha terms are those of the fragment
    if (!shift && c_tex && (a_tex || (!alpha && a_frag))) return kTcmEnable | (alpha ? kTcmCopy : kTcmDecal);
    if (!shift && c_mod && (a_mod || (!alpha && a_frag))) return kTcmEnable | kTcmModulate;
    if (!shift && ((c_decal && a_frag) || (c_tex && a_frag && !alpha))) return kTcmEnable | kTcmDecal;
    if (!shift && c_tex && a_frag) { // RGB of the texture, alpha of the fragment: decal with texel alpha 1 only
        note(dev, "texture environment");
        return kTcmEnable | kTcmDecal;
    }
    note(dev, "texture environment");
    return kTcmEnable | kTcmModulate;
}

// --- Permedia 3 texture composition (Mesa pm3_tex.c) ---

uint32_t pm3_tc(uint32_t arg1, uint32_t arg2, uint32_t i, uint32_t op, bool arg2_only) {
    return kPm3TcDefault | arg1 << kPm3TcArg1Shift | arg2 << kPm3TcArg2Shift | i << kPm3TcIShift | op << kPm3TcOpShift |
           (arg2_only ? kPm3TcSelectArg2 : 0u);
}

// Composite argument of a source on a stage, false where the stage has no such input
bool pm3_arg(const Draw& o, uint32_t stage, uint32_t src, uint32_t operand, uint32_t& arg, bool& inv) {
    const bool alpha = operand == static_cast<uint32_t>(PipeEnvOperand::kAlpha) || operand == static_cast<uint32_t>(PipeEnvOperand::kOneMinusAlpha);
    inv = operand == static_cast<uint32_t>(PipeEnvOperand::kOneMinusColor) || operand == static_cast<uint32_t>(PipeEnvOperand::kOneMinusAlpha);
    if (src == static_cast<uint32_t>(PipeEnvSrc::kPrimary)) arg = kTcFragColor;
    else if (src == static_cast<uint32_t>(PipeEnvSrc::kPrevious)) arg = stage ? kTcPrevColor : kTcFragColor;
    else if (src == static_cast<uint32_t>(PipeEnvSrc::kConstant)) arg = kTcConstColor;
    else {
        const uint32_t k0 = static_cast<uint32_t>(PipeEnvSrc::kTexture0);
        const uint32_t su = src == static_cast<uint32_t>(PipeEnvSrc::kTexture) ? o.tex[stage].unit : src >= k0 ? src - k0 : ~0u;
        uint32_t hw = 0;
        while (hw < o.ntex && o.tex[hw].unit != su) ++hw;
        if (hw == o.ntex) return false;
        arg = hw ? kTcTex1Color : kTcTex0Color;
    }
    if (alpha) arg += 1;
    return true;
}

int pm3_interp(uint32_t arg) {
    switch (arg) {
    case kTcPrevAlpha: return kTcIPrevAlpha;
    case kTcFragAlpha: return kTcIFragAlpha;
    case kTcConstAlpha: return kTcIConstAlpha;
    case kTcTex0Alpha: return kTcITex0Alpha;
    case kTcTex1Alpha: return kTcITex1Alpha;
    default: return -1;
    }
}

// One combiner function as composite stage word: interpolants are alphas only, no dot products
bool pm3_combine(const Draw& o, uint32_t stage, uint32_t mode, const uint32_t* src, const uint32_t* operand, uint32_t shift, uint32_t& out) {
    uint32_t a[3] = {}, op, i = 0;
    bool inv[3] = {};
    const auto m = static_cast<PipeEnvOp>(mode);
    const uint32_t n = m == PipeEnvOp::kReplace ? 1 : m == PipeEnvOp::kInterpolate ? 3 : 2;
    for (uint32_t k = 0; k < n; ++k)
        if (!pm3_arg(o, stage, src[k], operand[k], a[k], inv[k])) return false;
    switch (m) {
    case PipeEnvOp::kReplace: op = kTcOpArg, a[1] = a[0], inv[1] = inv[0]; break;
    case PipeEnvOp::kModulate: op = kTcOpModulate; break;
    case PipeEnvOp::kAdd: op = kTcOpAdd; break;
    case PipeEnvOp::kAddSigned: op = kTcOpAddSigned; break;
    case PipeEnvOp::kSubtract: op = kTcOpSubtract; break;
    case PipeEnvOp::kInterpolate: {
        // s0 * s2 + s1 * (1 - s2) = Arg1 * (1 - I) + Arg2 * I
        const int ic = pm3_interp(a[2]);
        if (ic < 0) return false;
        op = kTcOpLerp, i = static_cast<uint32_t>(ic) | (inv[2] ? kPm3TcInvI >> kPm3TcIShift : 0u);
        const uint32_t t = a[0];
        const bool ti = inv[0];
        a[0] = a[1], inv[0] = inv[1], a[1] = t, inv[1] = ti;
        break;
    }
    default: return false;
    }
    out = (kPm3TcDefault & ~(3u << kPm3TcScaleShift)) | (shift + 1) << kPm3TcScaleShift | a[0] << kPm3TcArg1Shift |
          (inv[0] ? kPm3TcInvArg1 : 0u) | a[1] << kPm3TcArg2Shift | (inv[1] ? kPm3TcInvArg2 : 0u) | i << kPm3TcIShift | op << kPm3TcOpShift;
    return true;
}

uint32_t pack_abgr(const float* c, float a) {
    return unorm8(a) << 24 | unorm8(c[2]) << 16 | unorm8(c[1]) << 8 | unorm8(c[0]);
}

// GL_BLEND of a single texture by TextureApplicationMode with the composite unit off (Windows driver): C = Cf (1 - Ct) + Cc Ct
uint32_t pm3_env_blend(const abi::PipeTexEnv& e, uint32_t unit) {
    using O = PipeEnvOperand;
    using S = PipeEnvSrc;
    if (e.shift_rgb || e.shift_a || e.op_rgb != static_cast<uint32_t>(PipeEnvOp::kInterpolate) ||
        !env_is(e.src_rgb[0], e.operand_rgb[0], S::kConstant, O::kColor, unit) ||
        !env_is(e.src_rgb[1], e.operand_rgb[1], S::kPrevious, O::kColor, unit) ||
        !env_is(e.src_rgb[2], e.operand_rgb[2], S::kTexture, O::kColor, unit))
        return 0;
    uint32_t tam = kPm3TamEnable | kPm3TamSelCc << kPm3TamCbShift | kPm3TamICt << kPm3TamCiShift | kPm3TamOpLerp << kPm3TamCopShift;
    if (e.op_a == static_cast<uint32_t>(PipeEnvOp::kReplace) && env_is(e.src_a[0], e.operand_a[0], S::kPrevious, O::kAlpha, unit))
        return tam | kPm3TamOpA << kPm3TamAopShift;
    if (e.op_a == static_cast<uint32_t>(PipeEnvOp::kModulate) &&
        ((env_is(e.src_a[0], e.operand_a[0], S::kTexture, O::kAlpha, unit) && env_is(e.src_a[1], e.operand_a[1], S::kPrevious, O::kAlpha, unit)) ||
         (env_is(e.src_a[1], e.operand_a[1], S::kTexture, O::kAlpha, unit) && env_is(e.src_a[0], e.operand_a[0], S::kPrevious, O::kAlpha, unit))))
        return tam | kPm3TamOpModulate << kPm3TamAopShift;
    if (e.op_a == static_cast<uint32_t>(PipeEnvOp::kInterpolate) && env_is(e.src_a[0], e.operand_a[0], S::kConstant, O::kAlpha, unit) &&
        env_is(e.src_a[1], e.operand_a[1], S::kPrevious, O::kAlpha, unit) && env_is(e.src_a[2], e.operand_a[2], S::kTexture, O::kAlpha, unit))
        return tam | kPm3TamSelAc << kPm3TamAbShift | kPm3TamIAt << kPm3TamAiShift | kPm3TamOpLerp << kPm3TamAopShift;
    return 0;
}

uint32_t pm3_tim_wrap(uint32_t w) { return w == kTrmMirror ? kTrmRepeat : w; } // TextureCoordMode does the mirroring
uint32_t pm3_tcm_wrap(uint32_t w) { return w == 3 ? 0u : w; }                     // it takes clamp to edge as clamp

uint32_t pm3_min_code(const TexUnit& u) {
    if (!u.mip) return u.min_linear ? 1 : 0;
    return 2 + (u.min_linear ? 2u : 0u) + (u.mip_linear ? 1u : 0u);
}

void pm3_textures(const PmDev* d, const pipe::State& st, Draw& o) {
    const FbDev* dev = &d->base;
    const bool two = o.ntex == 2;
    for (uint32_t i = 0; i < o.ntex; ++i) {
        TexUnit& u = o.tex[i];
        const abi::PipeTexEnv& e = st.ff->unit[u.unit].env;
        o.comp_factor[i] = pack_abgr(e.constant, e.constant[3]);
        const pipe::Sampler& s = st.tex[1][u.unit].samp;
        o.border[i] = pack_abgr(s.border, u.alpha ? s.border[3] : 1.0f);
        uint32_t min = pm3_min_code(u);
        if (two && (min == 3 || min == 5)) note(dev, "trilinear filter with two textures"), --min;
        const bool lod = min >= 2 || (min & 1) != u.mag_linear;
        o.index_mode[i] = kPm3TimEnable | u.wl << kPm3TimWidthShift | u.hl << kPm3TimHeightShift |
                          pm3_tim_wrap(u.wrap[0]) << kPm3TimSWrapShift | pm3_tim_wrap(u.wrap[1]) << kPm3TimTWrapShift | kPm3Tim2D |
                          (u.mag_linear ? kPm3TimMagLinear : 0u) | min << kPm3TimMinShift | (lod ? kPm3TimLod : 0u) | kPm3TimDefault21;
        o.filter_mode |= u.fmt << (i ? kPm3TfmFormat1Shift : kPm3TfmFormat0Shift) | (i ? kPm3TfmOrder1 : kPm3TfmOrder0);
        if (!i) {
            // the half level for nearest mipmaps also moves the switch to the magnification filter to -0.5
            if ((min == 2 || min == 4) && u.min_linear != u.mag_linear && u.max_lod > 0.0f && u.min_lod <= 0.0f) note(dev, "magnification filter with nearest mipmaps");
            const float b = fm::clamp(u.bias + (min == 2 || min == 4 ? 0.5f : 0.0f), -16.0f, 15.0f) * 256.0f;
            o.lod_bias = static_cast<uint32_t>(fm::iround(b));
            o.lod_range = (static_cast<uint32_t>(fm::clamp(u.min_lod, 0.0f, 15.0f) * 256.0f) & 0xfff) |
                          (static_cast<uint32_t>(fm::clamp(u.max_lod, 0.0f, 15.0f) * 256.0f) & 0xfff) << 12;
            o.coord_mode = kPm3TcmEnable | pm3_tcm_wrap(u.wrap[0]) << kPm3TcmSWrapShift | pm3_tcm_wrap(u.wrap[1]) << kPm3TcmTWrapShift |
                           kPm3TcmDefault5 | (lod && !two ? kPm3TcmLod : 0u) | u.wl << kPm3TcmWidthShift | u.hl << kPm3TcmHeightShift | kPm3Tcm2D;
        }
        if (two ? i == 1 : true)
            o.coord_mode |= pm3_tcm_wrap(u.wrap[0]) << kPm3TcmUnit1SWrapShift | pm3_tcm_wrap(u.wrap[1]) << kPm3TcmUnit1TWrapShift;
        if (two && u.mip) o.lod_tri = true;
    }
    o.filter_mode |= kPm3TfmEnable;
    if (!two) o.filter_mode |= o.tex[0].fmt << kPm3TfmFormat1Shift | kPm3TfmOrder1;
    // the composite unit, or the application unit for GL_BLEND of a single texture
    const abi::PipeTexEnv& e0 = st.ff->unit[o.tex[0].unit].env;
    if (!two && (o.app_mode = pm3_env_blend(e0, o.tex[0].unit))) {
        o.env_color = pack_abgr(e0.constant, e0.constant[3]);
        return;
    }
    o.app_mode = kPm3TamComposite, o.composite = 1;
    for (uint32_t i = 0; i < o.ntex; ++i) {
        const abi::PipeTexEnv& e = st.ff->unit[o.tex[i].unit].env;
        if (pm3_combine(o, i, e.op_rgb, e.src_rgb, e.operand_rgb, e.shift_rgb, o.comp_color[i]) &&
            pm3_combine(o, i, e.op_a, e.src_a, e.operand_a, e.shift_a, o.comp_alpha[i]))
            continue;
        note(dev, "texture environment");
        const uint32_t pc = i ? kTcPrevColor : kTcFragColor, pa = i ? kTcPrevAlpha : kTcFragAlpha;
        const uint32_t tc = i ? kTcTex1Color : kTcTex0Color, ta = i ? kTcTex1Alpha : kTcTex0Alpha;
        o.comp_color[i] = pm3_tc(pc, tc, 0, kTcOpModulate, false), o.comp_alpha[i] = pm3_tc(pa, ta, 0, kTcOpModulate, false);
    }
    if (!two) o.comp_color[1] = pm3_tc(kTcPrevColor, 0, 0, kTcOpArg, false), o.comp_alpha[1] = pm3_tc(kTcPrevAlpha, 0, 0, kTcOpArg, false);
}

// --- the draw state ---

uint32_t pm3_pixel_size(uint32_t cpp, uint32_t lb_cpp) {
    const uint32_t g = cpp == 4 ? 0 : 1, lb = lb_cpp == 4 ? 0 : 1;
    if (!lb_cpp || g == lb) return g;
    return kPm3PixelSizeIndividual | ((g * kPm3PixelSizeAllUnits) & ~(3u << kPm3PixelSizeLbShift)) | lb << kPm3PixelSizeLbShift;
}

// False: nothing to draw, or with `failed` set nothing the hardware can do
bool prepare_uncached(PmDev* d, const pipe::State& st, const tnl::Batch& b, Draw& o, bool& failed) {
    const FbDev* dev = &d->base;
    const pipe::Surface &cs = st.color[0], &zs = st.zs;
    const char* why = "";
    o = Draw{};
    failed = true;
    o.color = st.ncolor && cs.valid();
    // the local buffer only for depth and stencil tests: a buffer of another format is no reason to decline
    const bool zuse = zs.valid() && (st.ds.depth_test || st.ds.stencil);
    if (o.color && render_fmt(d, cs.fmt) == ~0u) return pipe_decline(*dev, "draw: colour format", static_cast<uint32_t>(cs.fmt));
    if (o.color && !target_of(d, cs, o.fb, why)) return pipe_decline(*dev, why, cs.width);
    if (zuse && !depth_fmt(d, zs.fmt)) return pipe_decline(*dev, "draw: depth format", static_cast<uint32_t>(zs.fmt));
    if (zuse && !target_of(d, zs, o.lb, why)) return pipe_decline(*dev, why, zs.width);
    if (!o.color && !zs.valid()) return pipe_decline(*dev, "draw: no target");
    failed = false;
    if (!o.color && !zuse) return false;
    uint32_t w = o.color ? cs.width : zs.width, h = o.color ? cs.height : zs.height;
    if (o.color && zuse) w = w < zs.width ? w : zs.width, h = h < zs.height ? h : zs.height;
    const uint32_t lim = (is_pm3(d) ? kPm3MaxCoord : kPm2MaxCoord) + 1;
    if (w > lim || h > lim) note(dev, "target larger than the rasterizer"), w = w < lim ? w : lim, h = h < lim ? h : lim;
    if (!clip_rect(st, w, h, o.clip)) return false;
    if (!o.color) o.fb = o.lb;

    // depth and stencil
    const bool z = zuse, z24 = z && zs.fmt == PipeFmt::kZ24UnormS8Uint, dtest = z && st.ds.depth_test;
    const bool stencil = z24 && st.ds.stencil, dwrite = dtest && st.ds.depth_write;
    const pipe::Stencil& sf = st.ds.front;
    const bool swrite = stencil && sf.writemask &&
                        (sf.fail != PipeStencilOp::kKeep || sf.zfail != PipeStencilOp::kKeep || sf.zpass != PipeStencilOp::kKeep);
    const bool lb_reads = dtest || stencil, lb_writes = dwrite || swrite;
    o.depth = dtest;
    o.depth_mode = dtest ? kDepthEnable | (dwrite ? kDepthWrite : 0u) | static_cast<uint32_t>(st.ds.depth_func) << kDepthFuncShift : 0u;
    if (is_pm3(d)) {
        const uint32_t mode = z ? o.lb.pitch << kPm3LbmWidthShift | (z24 ? 0u : kPm3LbmPacked16) : 0u;
        o.lb_format = z24 ? kPm3LbDepth24 | kPm3LbStencil8 : 0u;
        o.lb_write = (lb_writes ? kPm3LbmEnable | kPm3LbwmByteEnables : 0u) | mode;
        o.lb_read = (lb_reads ? kPm3LbmEnable : 0u) | mode;
        if (stencil) {
            const pipe::Stencil& sb = st.ds.back;
            if (sb.func != sf.func || sb.fail != sf.fail || sb.zfail != sf.zfail || sb.zpass != sf.zpass || sb.ref != sf.ref ||
                sb.mask != sf.mask || sb.writemask != sf.writemask)
                note(dev, "two-sided stencil");
            o.stencil_mode = kStencilEnable | kPm3StencilWidth8 | pm3_stencil_op(dev, sf.zpass) << kStencilPassShift |
                             pm3_stencil_op(dev, sf.zfail) << kStencilZFailShift | pm3_stencil_op(dev, sf.fail) << kStencilFailShift |
                             static_cast<uint32_t>(sf.func) << kStencilFuncShift;
            o.stencil_data = uint32_t{sf.ref} | uint32_t{sf.mask} << 8 | uint32_t{sf.writemask} << 16;
        } else if (z24 && dwrite) { // depth writes keep the stencil byte
            o.stencil_mode = kStencilEnable | kPm3StencilWidth8 | static_cast<uint32_t>(PipeCompare::kAlways) << kStencilFuncShift;
            o.stencil_data = 0xffu << 8;
        }
        o.pixel_size = pm3_pixel_size(o.color ? o.fb.cpp : o.lb.cpp, z ? o.lb.cpp : 0);
    } else {
        uint32_t pp = 0;
        if (z) (void)pp_code(o.lb.pitch, pp);
        o.lb_format = kLbDepth16;
        o.lb_read = pp | (lb_reads ? kLbReadDest : 0u);
        o.lb_write = lb_writes ? 1u : 0u;
        o.window = lb_writes ? 0u : kWindowDisableLbUpdate;
    }

    // colour
    const pipe::Blend& bl = st.blend[0];
    bool dst_alpha = false;
    if (o.color) {
        const uint32_t fmt = render_fmt(d, cs.fmt);
        dst_alpha = fmt_alpha(cs.fmt) && (bl.color_mask & 8);
        o.fb_mask = plane_mask(cs.fmt, bl.color_mask);
        if (bl.logic && bl.logic_op != abi::PipeLogicOp::kCopy) o.logic = kLogicOpEnable | static_cast<uint32_t>(bl.logic_op) << 1;
        else if (is_pm3(d)) pm3_blend(dev, bl, fmt, fmt_alpha(cs.fmt), o);
        else o.blend = pm2_blend(d, bl, cs.fmt, dst_alpha);
        const bool reads = o.blend || o.logic;
        o.dither = kDitherUnit | kDitherRgb | dither_format(fmt);
        if (is_pm3(d)) {
            o.fb_read = reads ? kPm3FbdrmRead : 0u;
            o.fb_write = o.fb_mask ? kPm3FbwmWriteEnable | kPm3FbwmEnable0 : 0u;
        } else {
            uint32_t pp = 0;
            (void)pp_code(o.fb.pitch, pp);
            o.fb_read = pp | (reads ? kFbReadDest : 0u);
            o.fb_write = o.fb_mask ? 1u : 0u;
        }
    } else if (!is_pm3(d)) {
        uint32_t pp = 0;
        (void)pp_code(o.lb.pitch, pp);
        o.fb_read = pp, o.fb_mask = 0;
    }

    // textures: Permedia 2 one unit, Permedia 3 two in state unit order
    const uint32_t max_units = is_pm3(d) ? 2 : 1;
    for (uint32_t n = tnl::tex_units(st); n; n &= n - 1) {
        const auto u = static_cast<uint32_t>(__builtin_ctz(n));
        if (o.ntex == max_units) {
            note(dev, "more textures than units");
            break;
        }
        if (tex_unit(d, st.tex[1][u], u, o.tex[o.ntex])) ++o.ntex;
        else note(dev, "texture of this size or format");
    }
    const pipe::Fixed& ff = *st.ff;
    o.sum = pipe::color_sum(ff);
    if (o.sum && o.ntex) note(dev, "colour sum");
    if (o.ntex) {
        if (is_pm3(d)) {
            pm3_textures(d, st, o);
        } else {
            const TexUnit& u = o.tex[0];
            o.tcm = pm2_env(dev, ff.unit[u.unit].env, u.unit, u.alpha);
            o.tdf = tdf_format(u.fmt) | kTdfRgb | (u.alpha ? 0u : kTdfNoAlpha);
        }
    }

    // alpha test: Permedia 3 AlphaTestMode, the Permedia 2 decides per primitive (Mesa pm2UpdateAlphaTest)
    const bool atest = ff.alpha_func != PipeCompare::kAlways;
    const uint32_t ref = unorm8(ff.alpha_ref);
    if (is_pm3(d)) {
        if (atest) o.alpha_test = 1u | static_cast<uint32_t>(ff.alpha_func) << kPm3AtmFuncShift | ref << kPm3AtmRefShift;
    } else {
        const uint32_t op = o.tcm & 0xe;
        if (atest) {
            o.alpha_func = ff.alpha_func, o.alpha_ref = static_cast<uint8_t>(ref);
            if (!o.ntex || ff.alpha_func == PipeCompare::kNever || op == kTcmDecal || (op == kTcmModulate && !o.tex[0].alpha))
                o.alpha_mode = 1;
            else
                o.alpha_mode = 2, o.alpha_modulate = op == kTcmModulate;
        }
        // no alpha interpolation (PRM p.115): one vertex alpha per primitive where it matters
        const bool vertex_alpha = !(o.ntex && op == kTcmCopy);
        o.alpha_flat = vertex_alpha && !(st.rs.flags & abi::kPipeRsFlatShade) &&
                       ((o.blend && (src_alpha(bl.src_rgb) || src_alpha(bl.dst_rgb))) || atest || dst_alpha);
    }

    // fog, Delta unit and render command
    o.fog = ff.fog != abi::PipeFog::kOff;
    o.fog_color = pack_abgr(ff.fog_color, 0.0f) & 0xffffffu;
    const uint32_t depth_fmt_bits = z24 ? kDeltaDepth24 : kDeltaDepth16;
    o.delta = depth_fmt_bits | (o.depth ? kDeltaDepth : 0u) | kDeltaSmooth | kDeltaSubPixel | kDeltaDiamondExit | kDeltaClamp |
              (o.ntex ? kDeltaTexture | (is_pm3(d) ? 0u : kDeltaTexNormalize) : 0u) | (o.ntex == 2 ? kDeltaTexture1 : 0u) |
              (o.fog ? kDeltaFog : 0u);
    o.render = kRenderTrapezoid | kRenderSubPixel | (o.ntex ? kRenderTexture : 0u) | (o.fog ? kRenderFog : 0u);
    if (b.fill && (st.rs.flags & abi::kPipeRsPolyStipple)) note(dev, "polygon stipple");
    return true;
}

bool prepare(PmDev* d, const pipe::State& st, const tnl::Batch& b, bool& failed) {
    if (&st == d->prep_st && st.gen_render && st.gen_render == d->prep_gen && b.fill == d->prep_fill) {
        failed = d->prep_failed;
        return d->prep_ok;
    }
    const bool ok = prepare_uncached(d, st, b, d->prep, failed);
    d->prep_st = &st, d->prep_gen = st.gen_render, d->prep_fill = b.fill, d->prep_ok = ok, d->prep_failed = failed;
    if (!++d->prep_id) ++d->prep_id;
    return ok;
}

// --- emission ---

uint32_t texel_code(uint32_t cpp) { return cpp == 1 ? 0u : cpp == 2 ? kTexel16 : kTexel32; }

// Permedia 2 level `level` of the texture with the filter of the primitive (kernel pm2 TEXTURE packet)
void pm2_bind(PmDev* d, const TexUnit& u, uint32_t level, bool bilinear) {
    uint32_t pp = 0;
    (void)pp_code(u.pitch[level], pp);
    const uint32_t wl = u.wl > level ? u.wl - level : 0, hl = u.hl > level ? u.hl - level : 0;
    reg(d, kTextureMapFormat, pp | texel_code(u.cpp) << kTmfTexelShift | (u.tiled[level] ? kTmfSubpatch : 0u));
    reg(d, kTextureBaseAddress, static_cast<uint32_t>(u.addr[level] / u.cpp));
    reg(d, kTextureReadMode, kTrmEnable | u.wrap[0] << kTrmSWrapShift | u.wrap[1] << kTrmTWrapShift | wl << kTrmWidthShift |
                                 hl << kTrmHeightShift | (bilinear ? kTrmBilinear : 0u));
    d->tex_level = level, d->tex_bilinear = bilinear;
}

void pm3_unit_slots(PmDev* d, const TexUnit& u, uint32_t first, uint32_t n, uint32_t read_mode_tag) {
    for (uint32_t l = 0; l < n; ++l) {
        reg(d, kTextureBaseAddr0 + first + l, static_cast<uint32_t>(u.addr[l]));
        reg(d, kTextureMapWidth0 + first + l, u.pitch[l] | (u.tiled[l] ? kPm3TmwPatch2 : 0u));
    }
    reg(d, read_mode_tag, kPm3TrmEnable | u.wl << kPm3TrmWidthShift | u.hl << kPm3TrmHeightShift |
                              texel_code(u.cpp) << kPm3TrmTexelShift | first << kPm3TrmBaseShift | (first + n - 1) << kPm3TrmMaxShift);
}

constexpr uint32_t kStateWords = 2 * 96;

void emit_state(PmDev* d, const Draw& o) {
    const uint32_t lim = (is_pm3(d) ? kPm3MaxCoord : kPm2MaxCoord) + 1;
    const uint32_t sw = o.fb.w < lim ? o.fb.w : lim, sh = o.fb.h < lim ? o.fb.h : lim;
    if (!room(d, kStateWords)) return;
    // reads of what earlier work writes wait for it (PRM p.211)
    reg(d, kWaitForCompletion, 0);
    reg(d, kRasterizerMode, 0);
    reg(d, kScissorMode, kScissorUser | kScissorScreen);
    reg(d, kScissorMinXY, o.clip.y << 16 | o.clip.x);
    reg(d, kScissorMaxXY, (o.clip.y + o.clip.h) << 16 | (o.clip.x + o.clip.w));
    reg(d, kScreenSize, sh << 16 | sw);
    reg(d, kFbHardwareWriteMask, o.fb_mask);
    reg(d, kFbSoftwareWriteMask, ~0u);
    reg(d, kDitherMode, o.dither);
    reg(d, kLogicalOpMode, o.logic);
    reg(d, kColorDdaMode, kCddaEnable | kCddaGouraud);
    reg(d, kFogMode, o.fog ? 1u : 0u);
    reg(d, kFogColor, o.fog_color);
    reg(d, kDepthMode, o.depth_mode);
    reg(d, kLbReadFormat, o.lb_format);
    reg(d, kLbWriteFormat, o.lb_format);
    reg(d, kLbWriteMode, o.lb_write);
    reg(d, kFbWriteMode, o.fb_write);
    reg(d, kDeltaMode, o.delta);
    if (!is_pm3(d)) {
        reg(d, kFbReadPixel, o.fb.cpp == 4 ? 2u : o.fb.cpp == 2 ? 1u : 0u);
        reg(d, kFbWindowBase, static_cast<uint32_t>(o.fb.off / o.fb.cpp));
        reg(d, kLbWindowBase, static_cast<uint32_t>(o.lb.off / 2));
        reg(d, kFbReadMode, o.fb_read);
        reg(d, kLbReadMode, o.lb_read);
        reg(d, kWindow, o.window);
        reg(d, kStencilMode, 0);
        reg(d, kAlphaBlendMode, o.blend);
        reg(d, kTextureAddressMode, o.ntex ? kTamEnable | kTamPerspective : 0u);
        reg(d, kTextureColorMode, o.tcm);
        reg(d, kTextureDataFormat, o.tdf);
        reg(d, kTexelLutMode, 0);
        reg(d, kYuvMode, 0);
        d->tex_level = ~0u, d->alpha_scaled = ~0u;
        if (o.ntex) pm2_bind(d, o.tex[0], 0, o.tex[0].mag_linear);
        else reg(d, kTextureReadMode, 0);
        return;
    }
    reg(d, kPixelSize, o.pixel_size);
    reg(d, kFbWriteBufferAddr0, static_cast<uint32_t>(o.fb.off));
    reg(d, kFbWriteBufferOffset0, 0);
    reg(d, kFbWriteBufferWidth0, o.fb.pitch);
    reg(d, kFbDestReadBufferAddr0, static_cast<uint32_t>(o.fb.off));
    reg(d, kFbDestReadBufferOffset0, 0);
    reg(d, kFbDestReadBufferWidth0, o.fb.pitch);
    reg(d, kFbDestReadMode, o.fb_read);
    reg(d, kLbWriteBufferAddr, static_cast<uint32_t>(o.lb.off));
    reg(d, kLbWriteBufferOffset, 0);
    reg(d, kLbDestReadBufferAddr, static_cast<uint32_t>(o.lb.off));
    reg(d, kLbDestReadBufferOffset, 0);
    reg(d, kLbDestReadMode, o.lb_read);
    reg(d, kStencilMode, o.stencil_mode);
    reg(d, kStencilData, o.stencil_data);
    reg(d, kAlphaBlendColorMode, o.blend);
    reg(d, kAlphaBlendAlphaMode, o.blend_alpha);
    reg(d, kAlphaTestMode, o.alpha_test);
    // textures (Mesa pm3EmitTexture, kernel PM3_TEXTURE packet): the cache invalidated before the slots change
    reg(d, kTextureCacheControl, kPm3TccInvalidate);
    reg(d, kTextureCacheReplacementMode, kPm3TcrmDefault);
    d->lod[0] = d->lod[1] = ~0u;
    if (!o.ntex) {
        reg(d, kTextureReadMode0, 0);
        reg(d, kTextureReadMode1, 0);
        reg(d, kTextureCoordMode, 0);
        reg(d, kTextureIndexMode0, 0);
        reg(d, kTextureIndexMode1, 0);
        reg(d, kTextureFilterMode, 0);
        reg(d, kTextureCompositeMode, 0);
        reg(d, kTextureApplicationMode, 0);
        return;
    }
    const TexUnit& u0 = o.tex[0];
    const uint32_t n0 = u0.levels < kPm3Tex1Slot ? u0.levels : kPm3Tex1Slot;
    pm3_unit_slots(d, u0, 0, n0, kTextureReadMode0);
    if (o.ntex == 2) {
        const TexUnit& u1 = o.tex[1];
        pm3_unit_slots(d, u1, kPm3Tex1Slot, u1.levels < kPm3TexSlots - kPm3Tex1Slot ? u1.levels : kPm3TexSlots - kPm3Tex1Slot, kTextureReadMode1);
    } else { // the second read unit serves alternate levels of a mipmap
        reg(d, kTextureReadMode1, u0.mip ? kPm3TrmEnable | u0.wl << kPm3TrmWidthShift | u0.hl << kPm3TrmHeightShift |
                                               texel_code(u0.cpp) << kPm3TrmTexelShift | (n0 - 1) << kPm3TrmMaxShift
                                         : 0u);
    }
    reg(d, kTextureMapSize, 0);
    reg(d, kTextureCoordMode, o.coord_mode);
    reg(d, kTextureIndexMode0, o.index_mode[0]);
    reg(d, kTextureIndexMode1, o.index_mode[1]);
    reg(d, kTextureFilterMode, o.filter_mode);
    reg(d, kYuvMode, 0);
    reg(d, kTextureLodBiasS, o.lod_bias);
    reg(d, kTextureLodBiasT, o.lod_bias);
    reg(d, kLodRange0, o.lod_range);
    reg(d, kLodRange1, o.lod_range);
    reg(d, kTextureEnvColor, o.env_color);
    reg(d, kTextureCompositeFactor0, o.comp_factor[0]);
    reg(d, kTextureCompositeFactor1, o.comp_factor[1]);
    reg(d, kTextureBorderColor0, o.border[0]);
    reg(d, kTextureBorderColor1, o.ntex == 2 ? o.border[1] : o.border[0]);
    reg(d, kTextureCompositeMode, o.composite);
    reg(d, kTextureCompositeColor0, o.comp_color[0]);
    reg(d, kTextureCompositeAlpha0, o.comp_alpha[0]);
    reg(d, kTextureCompositeColor1, o.comp_color[1]);
    reg(d, kTextureCompositeAlpha1, o.comp_alpha[1]);
    reg(d, kTextureApplicationMode, o.app_mode);
}

// --- primitives ---

bool alpha_pass(PipeCompare f, uint32_t a, uint32_t ref) {
    switch (f) {
    case PipeCompare::kNever: return false;
    case PipeCompare::kLess: return a < ref;
    case PipeCompare::kEqual: return a == ref;
    case PipeCompare::kLessEqual: return a <= ref;
    case PipeCompare::kGreater: return a > ref;
    case PipeCompare::kNotEqual: return a != ref;
    case PipeCompare::kGreaterEqual: return a >= ref;
    default: return true;
    }
}

// Permedia 2 chroma test bounds on the texel alpha t for the fragment alpha round(t * va / 255) (Mesa pm2UpdateAlphaTest)
void pm2_chroma(PmDev* d, const Draw& o, uint32_t va) {
    const float scale = o.alpha_modulate && va ? 255.0f / static_cast<float>(va) : 1.0f;
    // texels from ceil(rl) round to ref or more, those from ceil(rh) to more than ref
    const int32_t rl = static_cast<int32_t>(fm::ceil((o.alpha_ref - 0.5f) * scale)), rh = static_cast<int32_t>(fm::ceil((o.alpha_ref + 0.5f) * scale));
    int32_t lo = 0, hi = 255;
    uint32_t yuv = kYuvTestAccept;
    // zero alpha after modulation: the primitive passes as a whole or was skipped
    switch (o.alpha_modulate && !va ? PipeCompare::kAlways : o.alpha_func) {
    case PipeCompare::kLess: hi = rl - 1; break;
    case PipeCompare::kLessEqual: hi = rh - 1; break;
    case PipeCompare::kGreater: lo = rh; break;
    case PipeCompare::kGreaterEqual: lo = rl; break;
    case PipeCompare::kEqual: lo = rl, hi = rh - 1; break;
    case PipeCompare::kNotEqual: lo = rl, hi = rh - 1, yuv = kYuvTestReject; break;
    default: break;
    }
    if (lo > 255 || hi < 0 || lo > hi) lo = 255, hi = 0; // an empty range fails every texel
    lo = lo < 0 ? 0 : lo > 255 ? 255 : lo, hi = hi < 0 ? 0 : hi > 255 ? 255 : hi;
    reg(d, kYuvMode, yuv);
    reg(d, kChromaLower, static_cast<uint32_t>(lo) << 24);
    reg(d, kChromaUpper, static_cast<uint32_t>(hi) << 24 | 0xffffffu);
    d->alpha_scaled = va;
}

// Squared texels per pixel along the longest edge in texels of the base level; Mesa pm3_tri_lod
float tri_rho2(const tnl::Batch& b, uint32_t i, uint32_t unit, float w0, float h0) {
    float st[3][2], r = -1.0f;
    for (uint32_t k = 0; k < 3; ++k) {
        const float* t = b.tex(i + k, unit);
        const float q = t[3] != 0.0f ? t[3] : 1.0f;
        st[k][0] = t[0] / q * w0, st[k][1] = t[1] / q * h0;
    }
    for (uint32_t k = 0; k < 3; ++k) {
        const uint32_t j = (k + 1) % 3;
        const float dx = b.vertex(i + j).x - b.vertex(i + k).x, dy = b.vertex(i + j).y - b.vertex(i + k).y;
        const float ds = st[j][0] - st[k][0], dt = st[j][1] - st[k][1], len2 = dx * dx + dy * dy;
        if (len2 > 1e-6f) r = fm::max(r, (ds * ds + dt * dt) / len2);
    }
    return r;
}
float rho_lod(float r2) { return r2 > 0.0f ? 0.5f * fm::log2(r2) : 0.0f; }

// Whole periods to move coordinates in [min, max] by, when outside +-range
float period_offset(float min, float max, float period, float range) {
    if (period == 0.0f || (min >= -range && max <= range)) return 0.0f;
    return fm::floor(min / period) * period;
}

// Map units of the bound level to hardware coordinates: Permedia 2 texels, Permedia 3 map units
float tex_units(const PmDev* d, const TexUnit& u, uint32_t axis) {
    if (is_pm3(d)) return u.scale[axis];
    const uint32_t l = axis ? u.hl : u.wl, lv = d->tex_level == ~0u ? 0 : d->tex_level;
    return u.scale[axis] * static_cast<float>(1u << (l > lv ? l - lv : 0));
}

// What the Delta unit interpolates linearly on the screen: colour 0..1, fog, position, s, t, q times rhw per unit
struct Corner {
    float x, y, z, rgba[4], f, h[2][3];
};
constexpr uint32_t kMaxCorners = 3 + 2 * 4; // a triangle cut by two lines per unit and axis
constexpr uint32_t kMaxStrips = 64;          // pieces of a periodic axis before its coordinates are left as they are
constexpr uint32_t kMaxCuts = 2 * 4 + 4 * 6; // two clamp cuts per unit and axis, kMaxStrips halved on each periodic one

float hw_coord(const Corner& c, uint32_t k, uint32_t a, float unit) {
    const float q = c.h[k][2];
    return (q != 0.0f ? c.h[k][a] / q : c.h[k][a]) * unit;
}

// Map units a Permedia 3 unit samples right on a clamped axis (Mesa pm3_tex_range_ok, measured)
constexpr float kPm3ClampMin = -8.0f, kPm3ClampMax = 7.875f, kCutSlack = 1.0f / 1024;

// The Permedia 3 level of detail per pixel comes from the coordinates the unit interpolates: parts beyond the edge of a
// clamped axis keep their gradient and are moved into the range, a constant there would select level 0
bool lod_per_pixel(const PmDev* d, const Draw& o, const TexUnit& u) { return is_pm3(d) && u.mip && (o.coord_mode & kPm3TcmLod); }

// Offset that moves a part beyond the edge of a clamped axis (below -1 or above unit + 1 map units) into the range
float beyond_edge_offset(const PmDev* d, float lo, float hi, float unit) {
    if (lo >= kPm3ClampMin && hi < kPm3ClampMax) return 0.0f;
    const float mid = (lo + hi) * 0.5f;
    if (hi <= -1.0f + kCutSlack && hi - lo < -1.0f - kPm3ClampMin) return mid - (kPm3ClampMin - 1.0f) * 0.5f;
    if (lo >= unit + 1.0f - kCutSlack && hi - lo < kPm3ClampMax - unit - 1.0f) return mid - (kPm3ClampMax + unit + 1.0f) * 0.5f;
    note(&d->base, "texture coordinates beyond the sampled range");
    return 0.0f;
}

// Repeat offsets and the Permedia 3 S, T, Q scale of a primitive (Mesa pm2_repeat_offset, pm3_stq_normalize)
void tex_coords(PmDev* d, const Draw& o, const Corner* c) {
    const float range = is_pm3(d) ? 2.0f : 1024.0f;
    for (uint32_t k = 0; k < o.ntex; ++k) {
        const TexUnit& u = o.tex[k];
        for (uint32_t a = 0; a < 2; ++a) {
            const float unit = tex_units(d, u, a);
            float lo = 0, hi = 0;
            for (uint32_t v = 0; v < 3; ++v) {
                const float x = hw_coord(c[v], k, a, unit);
                lo = v ? fm::min(lo, x) : x, hi = v ? fm::max(hi, x) : x;
            }
            d->tex_off[k][a] = u.period[a] == 0.0f && lod_per_pixel(d, o, u) ? beyond_edge_offset(d, lo, hi, unit) : period_offset(lo, hi, u.period[a] * unit, range);
        }
        if (!is_pm3(d)) continue;
        float m = 0;
        for (uint32_t v = 0; v < 3; ++v) {
            const float* h = c[v].h[k];
            m = fm::max(m, fm::fabs(h[0] * u.scale[0] - d->tex_off[k][0] * h[2]));
            m = fm::max(m, fm::fabs(h[1] * u.scale[1] - d->tex_off[k][1] * h[2]));
            m = fm::max(m, fm::fabs(h[2]));
        }
        float kk = d->tex_k[k];
        if (!(m * kk <= kPm3StqMax && (kk >= 1.0f || m * kk * 2.0f > kPm3StqMax))) {
            kk = 1.0f;
            for (uint32_t n = 0; n < 64 && m * kk > kPm3StqMax; ++n) kk *= 0.5f;
        }
        d->tex_k[k] = kk;
    }
}

// Payload of a vertex store: R, G, B, A, F, X, Y, Z, then S, T, Q per unit
uint32_t vertex_words(const PmDev* d, const Draw& o, const Corner& c, uint32_t* w) {
    uint32_t n = 0;
    for (const float v : c.rgba) w[n++] = fm::bits(v);
    w[n++] = fm::bits(c.f), w[n++] = fm::bits(c.x), w[n++] = fm::bits(c.y), w[n++] = fm::bits(c.z);
    for (uint32_t k = 0; k < o.ntex; ++k) {
        const TexUnit& u = o.tex[k];
        const float* h = c.h[k];
        const float ks = is_pm3(d) ? d->tex_k[k] : kPm2StUnit, kq = is_pm3(d) ? d->tex_k[k] : 1.0f;
        w[n++] = fm::bits((h[0] * tex_units(d, u, 0) - d->tex_off[k][0] * h[2]) * ks);
        w[n++] = fm::bits((h[1] * tex_units(d, u, 1) - d->tex_off[k][1] * h[2]) * ks);
        w[n++] = fm::bits(h[2] * kq);
    }
    return n;
}

constexpr uint32_t kTriWords = kDeltaTriWords + 2 * 8;

void emit_triangle(PmDev* d, const Draw& o, const Corner* c) {
    if (!d->query && !room(d, kTriWords)) return;
    if (o.ntex) tex_coords(d, o, c);
    if (d->query) return;
    uint32_t w[3][kDeltaMaxWords], n[3];
    for (uint32_t k = 0; k < 3; ++k) n[k] = vertex_words(d, o, c[k], w[k]);
    delta_triangle(d->ring, d->stores, w, n, o.render, kPm3VsS1Below);
    ++d->tris;
}

// A line s = at (in hardware units) on unit k, axis a, to cut a polygon at; clamp: -1 / 1 the part below / above
// takes that coordinate, as everything beyond the edge samples the same
struct Cut {
    uint32_t k, a;
    float at, unit;
    int clamp;
};

// Coordinates the units sample right (Mesa pm3_tex_range_ok, measured): Permedia 3 clamped axes in [-8, 8) map units,
// mirrored repeat spanning less than 6; Permedia 2 within +-2048 texels
bool find_cut(const PmDev* d, const Draw& o, const Corner* p, uint32_t n, Cut& cut) {
    const bool pm3 = is_pm3(d);
    for (uint32_t k = 0; k < o.ntex; ++k) {
        const TexUnit& u = o.tex[k];
        for (uint32_t i = 0; i < n; ++i)
            if (!(p[i].h[k][2] > 0.0f)) return false;
        for (uint32_t a = 0; a < 2; ++a) {
            const float unit = tex_units(d, u, a);
            float lo = 0, hi = 0;
            for (uint32_t i = 0; i < n; ++i) {
                const float x = hw_coord(p[i], k, a, unit);
                lo = i ? fm::min(lo, x) : x, hi = i ? fm::max(hi, x) : x;
            }
            cut.k = k, cut.a = a, cut.unit = unit;
            if (u.period[a] == 0.0f) {
                // beyond one texel of the edge only the border or edge texels are read (the Permedia 2 has no border)
                const float from = pm3 ? kPm3ClampMin : -2048.0f, to = pm3 ? kPm3ClampMax : 2048.0f;
                if (lo >= from && hi < to) continue;
                if (lod_per_pixel(d, o, u)) { // cut at the edges, then into parts that fit the range beyond them
                    cut.clamp = 0;
                    const float edges[2] = {-1.0f, unit + 1.0f};
                    for (const float edge : edges)
                        if (lo < edge - kCutSlack && hi > edge + kCutSlack) return cut.at = edge, true;
                    const float room = lo < from ? -1.0f - from : to - unit - 1.0f;
                    if (hi - lo >= room - 0.25f) return cut.at = (lo + hi) * 0.5f, true;
                    continue;
                }
                if (lo < from) return cut.at = pm3 ? -1.0f : 0.0f, cut.clamp = -1, true;
                if (hi >= to) return cut.at = pm3 ? unit + 1.0f : unit, cut.clamp = 1, true;
                continue;
            }
            const float period = u.period[a] * unit, limit = pm3 ? (u.period[a] == 2.0f ? 6.0f : 0.0f) : 2048.0f - period;
            if (limit < period || hi - lo < limit) continue;
            if (hi - lo > limit * kMaxStrips) {
                note(&d->base, "texture coordinates beyond the sampled range");
                continue;
            }
            cut.at = fm::floor((lo + hi) * 0.5f / period + 0.5f) * period, cut.clamp = 0;
            if (cut.at > lo + period * 0.5f && cut.at < hi - period * 0.5f) return true;
        }
    }
    return false;
}

void clip_lerp(const Corner& a, const Corner& b, float t, Corner& o) {
    auto mix = [t](float x, float y) { return x + (y - x) * t; };
    o.x = mix(a.x, b.x), o.y = mix(a.y, b.y), o.z = mix(a.z, b.z), o.f = mix(a.f, b.f);
    for (uint32_t i = 0; i < 4; ++i) o.rgba[i] = mix(a.rgba[i], b.rgba[i]);
    for (uint32_t k = 0; k < 2; ++k)
        for (uint32_t i = 0; i < 3; ++i) o.h[k][i] = mix(a.h[k][i], b.h[k][i]);
}

// Draws a convex polygon, cut where its texture coordinates leave what the units sample
void draw_piece(PmDev* d, const Draw& o, const Corner* p, uint32_t n, uint32_t depth) {
    Cut cut;
    if (n < 3) return;
    if (n + 1 > kMaxCorners || depth > kMaxCuts || !find_cut(d, o, p, n, cut)) {
        for (uint32_t i = 1; i + 1 < n; ++i) {
            const Corner t[3] = {p[0], p[i], p[i + 1]};
            emit_triangle(d, o, t);
        }
        return;
    }
    Corner part[kMaxCorners];
    for (int side = -1; side <= 1; side += 2) {
        uint32_t m = 0;
        auto f = [&](const Corner& c) { return (c.h[cut.k][cut.a] * cut.unit - cut.at * c.h[cut.k][2]) * static_cast<float>(-side); };
        for (uint32_t i = 0; i < n; ++i) {
            const Corner &a = p[i], &b = p[(i + 1) % n];
            const float fa = f(a), fb = f(b);
            if (fa <= 0.0f) part[m++] = a;
            if ((fa < 0.0f && fb > 0.0f) || (fa > 0.0f && fb < 0.0f)) clip_lerp(a, b, fa / (fa - fb), part[m++]);
        }
        if (cut.clamp == side)
            for (uint32_t i = 0; i < m; ++i) part[i].h[cut.k][cut.a] = cut.at * part[i].h[cut.k][2] / cut.unit;
        draw_piece(d, o, part, m, depth + 1);
    }
}

void triangle(PmDev* d, const Draw& o, const tnl::Batch& b, uint32_t i) {
    const FbDev* dev = &d->base;
    uint32_t alpha[3];
    for (uint32_t k = 0; k < 3; ++k) alpha[k] = b.vertex(i + k).argb >> 24;
    if (o.alpha_flat && (alpha[0] != alpha[1] || alpha[0] != alpha[2])) {
        note(dev, "interpolated alpha");
        alpha[0] = alpha[1] = alpha[2] = (alpha[0] + alpha[1] + alpha[2] + 1) / 3;
    }
    // the secondary colour added at the vertices: exact unless a sum saturates there
    for (uint32_t k = 0; o.sum && k < 3; ++k) {
        const tnl::Vertex& v = b.vertex(i + k);
        for (uint32_t sh = 0; sh < 24; sh += 8)
            if ((v.argb >> sh & 255) + (v.spec >> sh & 255) > 255) {
                note(dev, "saturated colour sum");
                k = 3;
                break;
            }
    }
    if (!d->query && !room(d, kTriWords)) return;
    if (!is_pm3(d)) {
        if (o.alpha_mode == 1 && !alpha_pass(o.alpha_func, alpha[0], o.alpha_ref)) return;
        if (o.alpha_mode == 2) {
            const uint32_t va = o.alpha_modulate ? alpha[0] : 255;
            if (!va && !alpha_pass(o.alpha_func, 0, o.alpha_ref)) return;
            if (va != d->alpha_scaled && !d->query) pm2_chroma(d, o, va);
        }
        if (o.ntex) { // level and filter of the primitive's level of detail (Mesa pm2SelectTexLevel)
            const TexUnit& u = o.tex[0];
            float lod = fm::clamp(rho_lod(tri_rho2(b, i, u.unit, u.w, u.h)) + u.bias, u.min_lod, u.max_lod);
            bool bilinear = u.mag_linear;
            uint32_t level = 0;
            if (lod > 0.0f) {
                bilinear = u.min_linear;
                if (u.mip && lod > 0.5f) {
                    const float l = fm::ceil(lod + 0.5f) - 1.0f;
                    level = l >= static_cast<float>(u.levels - 1) ? u.levels - 1 : static_cast<uint32_t>(l);
                }
            }
            if (d->query) d->tex_level = level, d->tex_bilinear = bilinear;
            else if (level != d->tex_level || bilinear != d->tex_bilinear) pm2_bind(d, u, level, bilinear);
        }
    } else if (o.lod_tri && !d->query) {
        for (uint32_t k = 0; k < 2; ++k) {
            const TexUnit& u = o.tex[k];
            uint32_t lod = 0;
            if (u.mip) {
                const float l = fm::clamp(fm::floor(rho_lod(tri_rho2(b, i, u.unit, u.w, u.h)) + u.bias + 0.5f), 0.0f,
                                          static_cast<float>(k ? (u.levels < 4 ? u.levels - 1 : 3) : u.levels - 1));
                lod = static_cast<uint32_t>(l) << 8;
            }
            if (lod != d->lod[k]) reg(d, k ? kLod1 : kLod, lod), d->lod[k] = lod;
        }
    }
    constexpr float k255 = 1.0f / 255.0f;
    Corner c[3];
    for (uint32_t k = 0; k < 3; ++k) {
        const tnl::Vertex& v = b.vertex(i + k);
        const uint32_t col = o.sum ? tnl::color_with_spec(v) : v.argb;
        Corner& p = c[k];
        p.x = v.x, p.y = v.y, p.z = fm::clamp(v.z, 0.0f, 1.0f), p.f = o.fog ? static_cast<float>(v.spec >> 24) * k255 : 1.0f;
        p.rgba[0] = static_cast<float>(col >> 16 & 255) * k255, p.rgba[1] = static_cast<float>(col >> 8 & 255) * k255;
        p.rgba[2] = static_cast<float>(col & 255) * k255, p.rgba[3] = static_cast<float>(alpha[k]) * k255;
        for (uint32_t u = 0; u < 2; ++u) {
            const float* t = u < o.ntex ? b.tex(i + k, o.tex[u].unit) : nullptr;
            for (uint32_t a = 0; a < 3; ++a) p.h[u][a] = t ? t[a == 2 ? 3 : a] * v.rhw : 0.0f;
        }
    }
    draw_piece(d, o, c, 3, 0);
}

bool pm_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    PmDev* d = dev_of(self);
    bool failed = false;
    if (self->hw_lost) return false;
    if (!prepare(d, st, b, failed)) return !failed;
    const Draw& o = d->prep;
    if (d->engine_dirty || d->sent_id != d->prep_id) {
        emit_state(d, o);
        d->engine_dirty = false, d->engine_3d = true, d->sent_id = d->prep_id;
        d->stores.forget();
        d->tex_k[0] = d->tex_k[1] = 1.0f;
    }
    for (uint32_t i = 0; i + 3 <= b.verts; i += 3) triangle(d, o, b, i);
    ++d->draws;
    (void)ring_kick(d->ring);
    return !self->hw_lost;
}

// --- blits, capabilities ---

// 1:1 copies of one format by the 2D engine, others as a textured rectangle sampling the source rows in place
bool pm_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr,
             abi::PipeFilter filter, bool mirror_x, bool mirror_y) {
    PmDev* d = dev_of(self);
    Target dt, st_;
    const char* why;
    if (ds.driver_zs || ss.driver_zs) return pipe_decline(*self, "blit: depth buffer layout", ds.width);
    if (!target_of(d, ds, dt, why)) return pipe_decline(*self, "blit: destination", ds.width);
    const bool src_target = target_of(d, ss, st_, why);
    if (src_target && !mirror_x && !mirror_y && ds.fmt == ss.fmt && dr.w == sr.w && dr.h == sr.h && self->hw_copy_area) {
        const Area to{dt.off, dt.pitch * dt.cpp, dr.x, dr.y}, from{st_.off, st_.pitch * st_.cpp, sr.x, sr.y};
        if (self->hw_copy_area(self, to, from, sr.w, sr.h, dt.cpp)) return true;
    }
    if (!tex_fmt(d, ss.fmt) || render_fmt(d, ds.fmt) == ~0u) return pipe_decline(*self, "blit: format", static_cast<uint32_t>(ss.fmt));
    pipe::Fixed ff{};
    abi::PipeTexEnv& e = ff.unit[0].env;
    ff.unit[0].flags = abi::kPipeEnvEnable;
    e.op_rgb = e.op_a = static_cast<uint32_t>(PipeEnvOp::kReplace);
    e.src_rgb[0] = e.src_a[0] = static_cast<uint32_t>(PipeEnvSrc::kTexture);
    e.operand_rgb[0] = static_cast<uint32_t>(PipeEnvOperand::kColor), e.operand_a[0] = static_cast<uint32_t>(PipeEnvOperand::kAlpha);
    pipe::State st{};
    st.ff = &ff, st.ncolor = 1, st.color[0] = ds;
    pipe::TexBinding& tb = st.tex[1][0];
    tb.tex.target = abi::PipeTexTarget::k2D, tb.tex.fmt = ss.fmt, tb.tex.width = ss.width, tb.tex.height = ss.height;
    tb.tex.depth = tb.tex.levels = tb.tex.samples = 1;
    if (ss.pitch && (!ss.tiling || ss.tiling == kPpRows)) {
        tb.tex.pitch = ss.pitch, tb.tex.mem = ss.mem;
        if (!is_pm3(d) && !pp_width(ss.pitch / pipe::fmt_info(ss.fmt).bytes)) return pipe_decline(*self, "blit: source pitch", ss.pitch);
    } else if (!ss.pitch && !ss.tiling) {
        tb.tex.width = ss.tex_width, tb.tex.height = ss.tex_height, tb.tex.levels = ss.levels, tb.tex.use = ss.use;
        tb.tex.mem = ss.mem, tb.tex.driver_layout = true, tb.tex.base_level = tb.tex.max_level = ss.level;
    } else {
        return pipe_decline(*self, "blit: source layout");
    }
    tb.samp.min = tb.samp.mag = filter, tb.samp.mip = abi::PipeMipFilter::kNone;
    tb.samp.wrap[0] = tb.samp.wrap[1] = PipeWrap::kClampToEdge;
    const float sw = static_cast<float>(ss.width), sh = static_cast<float>(ss.height);
    float u0 = static_cast<float>(sr.x) / sw, u1 = static_cast<float>(sr.x + sr.w) / sw;
    float v0 = static_cast<float>(sr.y) / sh, v1 = static_cast<float>(sr.y + sr.h) / sh;
    if (mirror_x) { const float t = u0; u0 = u1, u1 = t; }
    if (mirror_y) { const float t = v0; v0 = v1, v1 = t; }
    constexpr uint32_t kStride = sizeof(tnl::Vertex) / sizeof(float) + 4u;
    float verts[6 * kStride];
    auto put = [&](uint32_t k, float x, float y, float u, float v) {
        float* p = verts + k * kStride;
        auto& vx = *reinterpret_cast<tnl::Vertex*>(p);
        vx.x = x, vx.y = y, vx.z = 0.0f, vx.rhw = 1.0f, vx.argb = 0xffffffffu, vx.spec = 0xff000000u;
        p[kStride - 4] = u, p[kStride - 3] = v, p[kStride - 2] = 0.0f, p[kStride - 1] = 1.0f;
    };
    const float x0 = static_cast<float>(dr.x), y0 = static_cast<float>(dr.y), x1 = static_cast<float>(dr.x + dr.w), y1 = static_cast<float>(dr.y + dr.h);
    put(0, x0, y0, u0, v0), put(1, x1, y0, u1, v0), put(2, x1, y1, u1, v1);
    put(3, x0, y0, u0, v0), put(4, x1, y1, u1, v1), put(5, x0, y1, u0, v1);
    const tnl::Batch batch{verts, kStride, 6u, 1u, true};
    d->prep_st = nullptr; // a state on the stack
    const bool ok = pm_draw_tris(self, st, batch);
    d->prep_st = nullptr;
    return ok;
}

// --- Permedia 2 colour buffer layout ---

bool pm2_color_layout(FbDev*, ColorSurf& s) {
    const uint32_t cpp = pipe::fmt_info(s.fmt).bytes, p = pp_width(s.width);
    uint32_t code;
    if (!(s.use & (abi::kTexUseTarget | abi::kTexUseScanout)) || !cpp || pp_code(s.width, code) || !p) return false;
    s.tiling = kPpRows, s.pitch = p * cpp, s.align = 4096, s.bytes = uint64_t{s.pitch} * s.height, s.shows = false;
    return true;
}
bool pm2_color_show(FbDev*, const ColorSurf&, bool) { return false; }
bool pm2_color_cpu_begin(FbDev* self, const ColorSurf& s, const pipe::Rect& r, bool, CpuRows& out) {
    PmDev* d = dev_of(self);
    pm_wait_idle(self);
    out.pitch = s.pitch, out.at = const_cast<uint8_t*>(d->vram) + s.vram_off + uint64_t{r.y} * s.pitch + r.x * pipe::fmt_info(s.fmt).bytes;
    return true;
}
void pm2_color_cpu_end(FbDev*, const ColorSurf&, const pipe::Rect&, bool) { mb(); }
bool pm2_color_2d(FbDev* self, const ColorOp& op) {
    PmDev* d = dev_of(self);
    const ColorSurf& ds = *op.dst;
    if (op.kind == ColorOpKind::kFill) {
        if (!fill(d, ds.vram_off, ds.pitch / op.bytes, op.bytes, pipe::Rect{op.x, op.y, op.w, op.h}, op.pixel, ~0u)) return false;
        (void)ring_kick(d->ring);
        return true;
    }
    if (op.kind != ColorOpKind::kCopy || !op.src || !self->hw_copy_area) return false;
    return self->hw_copy_area(self, Area{ds.vram_off, ds.pitch, op.x, op.y}, Area{op.src->vram_off, op.src->pitch, op.sx, op.sy}, op.w, op.h, op.bytes);
}

void pm_caps(FbDev* self, abi::PipeCaps& c) {
    const PmDev* d = dev_of(self);
    const bool pm3 = is_pm3(d);
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed), c.features = abi::kPipeFeatHw;
    c.max_tex_size = kMaxTex, c.max_fs_units = pm3 ? 2 : 1, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(64.0f);
    c.env_ops = bit(PipeEnvOp::kReplace) | bit(PipeEnvOp::kModulate) | bit(PipeEnvOp::kInterpolate);
    if (pm3) c.env_ops |= bit(PipeEnvOp::kAdd) | bit(PipeEnvOp::kAddSigned) | bit(PipeEnvOp::kSubtract);
    if (pm3) {
        c.blend_src = kPm3BlendSrc, c.blend_dst = kPm3BlendDst;
        c.blend_eqs = bit(PipeBlendEq::kAdd) | bit(PipeBlendEq::kSubtract) | bit(PipeBlendEq::kReverseSubtract) |
                      bit(PipeBlendEq::kMin) | bit(PipeBlendEq::kMax);
        c.stencil_ops = 0xffu & ~(bit(PipeStencilOp::kIncrWrap) | bit(PipeStencilOp::kDecrWrap));
        c.tex_wraps = bit(PipeWrap::kRepeat) | bit(PipeWrap::kMirroredRepeat) | bit(PipeWrap::kClampToEdge) |
                      bit(PipeWrap::kClampToBorder) | bit(PipeWrap::kClamp);
        c.fixed_flags = abi::kPipeFixedCrossbar | abi::kPipeFixedSepAlpha | abi::kPipeFixedLogicOp | abi::kPipeFixedColorMask;
        c.target_align = kPm3AddrAlign;
    } else {
        // only the pairs ONE/ZERO, SRC_ALPHA/ONE_MINUS_SRC_ALPHA, ONE/ONE_MINUS_SRC_ALPHA and ZERO/ONE
        c.blend_src = bit(PipeBlendFactor::kZero) | bit(PipeBlendFactor::kOne) | bit(PipeBlendFactor::kSrcAlpha);
        c.blend_dst = bit(PipeBlendFactor::kZero) | bit(PipeBlendFactor::kOne) | bit(PipeBlendFactor::kOneMinusSrcAlpha);
        c.blend_eqs = bit(PipeBlendEq::kAdd), c.stencil_ops = 0;
        c.tex_wraps = bit(PipeWrap::kRepeat) | bit(PipeWrap::kMirroredRepeat) | bit(PipeWrap::kClampToEdge);
        c.fixed_flags = abi::kPipeFixedLogicOp | abi::kPipeFixedColorMask;
        c.target_align = 32;
    }
}

uint32_t pm_fmt_caps(FbDev* self, PipeFmt f) {
    const PmDev* d = dev_of(self);
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    if (tex_fmt(d, f)) c |= abi::kFmtCapFilter;
    // PM2 PRM table 4.1: RGB 3:3:2 Front; UNVERIFIED on the PM3: Mesa permedia/pm2_regs.h:281 PM3_TEXFMT_B2G3R3 (measured)
    if (tex_fmt(d, f) && pipe::fmt_texture_by_caps(f)) c |= abi::kFmtCapTexture;
    if (render_fmt(d, f) != ~0u) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    return depth_fmt(d, f) ? c | abi::kFmtCapRender : c;
}

// FbDev::fixed_exact: the notes of prepare, except closest modes of common paths (docs/gpu-3d-interface.md)
bool pm_fixed_exact(FbDev* self, const pipe::State& st) {
    static const char* const kKept[] = {"trilinear filter with two textures", "wrap mode", "border of a one texel level", nullptr};
    return fixed_exact_by_notes(*self, [&] {
        const tnl::Batch b; // filled polygons: the stipple applies
        Draw o;
        bool failed;
        prepare_uncached(dev_of(self), st, b, o, failed);
        self->fixed_batch_check = o.alpha_flat || o.sum || o.ntex;
    }, kKept);
}

// FbDev::fixed_batch_exact: the notes the triangles of b raise, with nothing sent and the engine's shadows kept
bool pm_fixed_batch_exact(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    PmDev* d = dev_of(self);
    Draw o;
    bool failed, on = false;
    fixed_exact_by_notes(*self, [&] { on = prepare_uncached(d, st, b, o, failed); });
    if (!on) return true;
    const uint32_t level = d->tex_level;
    const bool bilinear = d->tex_bilinear;
    float k[2], off[2][2];
    __builtin_memcpy(k, d->tex_k, sizeof k), __builtin_memcpy(off, d->tex_off, sizeof off);
    d->query = true;
    const bool exact = fixed_exact_by_notes(*self, [&] {
        for (uint32_t i = 0; i + 3 <= b.verts; i += 3) triangle(d, o, b, i);
    });
    d->query = false, d->tex_level = level, d->tex_bilinear = bilinear;
    __builtin_memcpy(d->tex_k, k, sizeof k), __builtin_memcpy(d->tex_off, off, sizeof off);
    return exact;
}

// A texel of a level in subpatches (Permedia 2) or 2 x 2 patches (Permedia 3)
void patch_texel(const pipe::TexelView& v, uint32_t x, uint32_t y, uint32_t, float out[4]) {
    const PmDev* d = static_cast<const PmDev*>(v.ctx);
    Level lv;
    lv.w = v.width, lv.h = v.height, lv.tiled = true;
    lv.pitch = is_pm3(d) ? align_to(v.width < 2 ? 2 : v.width, 2) : pp_width(v.width);
    const uint32_t cpp = pipe::fmt_info(v.fmt).bytes;
    const uint8_t* at = const_cast<const uint8_t*>(d->vram) + v.off + texel_at(d, lv, x, y) * cpp;
    if (!gpu::sw::texel_unpack(v.fmt, at, out)) out[0] = out[1] = out[2] = 0.0f, out[3] = 1.0f;
}

// FbDev::cpu_tex_view: rows of linear levels, texels of patches one by one; depth stays with pipe_tex_read
bool pm_cpu_tex_view(FbDev* self, const pipe::Texture& t, uint32_t level, pipe::TexelView& v) {
    const PmDev* d = dev_of(self);
    const uint32_t cpp = pipe::fmt_info(t.fmt).bytes;
    Level lv;
    if (!t.driver_layout || depth_fmt(d, t.fmt) || level >= t.levels || !tex_level(d, t, level, lv)) return false;
    v.off = t.mem.vram + lv.off, v.width = lv.w, v.height = lv.h, v.fmt = t.fmt, v.slice = uint64_t{lv.pitch} * lv.rows * cpp;
    if (lv.tiled) v.texel = patch_texel, v.ctx = d;
    else v.pitch = lv.pitch * cpp;
    return v.off + v.slice <= self->vram_bytes;
}

} // namespace

void pm_init_pipe(FbDev& b) {
    PmDev* d = dev_of(&b);
    b.hw_3d_accel = true, b.hw_stencil = is_pm3(d);
    // Delta unit x, y: 16.16 fixed point (PRM table 5.1)
    b.tnl_coord_min = -kDeltaCoord, b.tnl_coord_max = kDeltaCoord;
    b.pipe_caps = pm_caps, b.pipe_fmt_caps = pm_fmt_caps;
    b.pipe_tex_size = pm_tex_size, b.pipe_tex_write = pm_tex_write, b.pipe_tex_read = pm_tex_read, b.pipe_zs_size = pm_zs_size;
    b.pipe_clear = pm_clear, b.pipe_blit = pm_blit, b.draw_tris = pm_draw_tris;
    b.fixed_exact = pm_fixed_exact, b.fixed_batch_exact = pm_fixed_batch_exact, b.cpu_tex_view = pm_cpu_tex_view;
    if (!is_pm3(d)) {
        b.color_layout = pm2_color_layout, b.color_show = pm2_color_show;
        b.color_cpu_begin = pm2_color_cpu_begin, b.color_cpu_end = pm2_color_cpu_end, b.color_2d = pm2_color_2d;
    }
}

} // namespace fb::pm
