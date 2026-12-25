// SGI O2 CRIME: fixed-function 3D on the rendering engine (PipeLevel::kFixed): triangle setup, fragment state,
// textures in the texture TLB layout, depth and stencil in TLB C, clears
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// A port of the Mesa amber crime driver (crime_render.c, crime_state.c, crime_tex.c), whose encodings were validated
// on the O2 with crmre and crimesim: vertices in 13.6 sorted by y with the edge code, colour, depth, fog and texture
// planes from the start vertex, IRIX blend selectors, GL compare order, texture levels in fixed TLB slots.

#include "drivers/sgi-crime/crime.h"
#include "drivers/common/fixed_util.h"
#include "drivers/common/tnl.h"
#include "core/util/sw_tex.h"

namespace fb::crime {

namespace {

namespace pipe = gpu::pipe;
using abi::PipeBlendFactor;
using abi::PipeCompare;
using abi::PipeEnvOp;
using abi::PipeEnvOperand;
using abi::PipeEnvSrc;
using abi::PipeFmt;
using fixed::note;

// --- textures: hardware level k = 10 - log2(largest size) + GL level ---
constexpr uint32_t kTexSlots = 112;
constexpr uint32_t kLevelBase[4] = {0, 64, 80, 88};
constexpr uint32_t kSmallOff[7] = {0x0, 0x8000, 0xc000, 0xe000, 0xf000, 0xf800, 0xfc00};
constexpr uint32_t kNoTile = 0xffffu;
constexpr uint32_t kTexMax = 1024;
enum : uint32_t { kTexRgb = 1, kTexRgba = 2 };

// TLB slot and byte offset of texel row v, byte column xb of hardware level k (crime_tex_addr)
void tex_addr(uint32_t k, uint32_t xb, uint32_t v, uint32_t& slot, uint32_t& off) {
    if (k <= 3) {
        slot = kLevelBase[k] + (v >> 7) * (k ? 4 : 8) + (xb >> 9), off = (v & 127) << 9 | (xb & 511);
        return;
    }
    slot = k == 4 || k == 6 ? 92 : 93, off = kSmallOff[k - 4] + (v << 9 | xb);
}

struct TexLayout {
    uint32_t p = 0, k0 = 0, levels = 0, tiles = 0;
    uint16_t slot_tile[kTexSlots]; // the texture's tile of each slot of the texture TLB, kNoTile: none
};

bool tex_fmt_ok(PipeFmt f) { return f == PipeFmt::kR8G8B8A8Unorm || f == PipeFmt::kB8G8R8A8Unorm; }

bool tex_layout(const pipe::Texture& t, TexLayout& l) {
    const bool flat = t.target == abi::PipeTexTarget::k2D || t.target == abi::PipeTexTarget::k1D;
    if (!flat || !tex_fmt_ok(t.fmt) || t.samples != 1 || t.depth != 1 || !t.width || !t.height || t.width > kTexMax || t.height > kTexMax ||
        !fixed::pow2(t.width) || !fixed::pow2(t.height))
        return false;
    l.p = fixed::log2_floor(t.width > t.height ? t.width : t.height), l.k0 = 10 - l.p;
    l.levels = t.levels < l.p + 1 ? t.levels : l.p + 1, l.tiles = 0;
    for (uint16_t& s : l.slot_tile) s = kNoTile;
    for (uint32_t lv = 0; lv < l.levels; ++lv) {
        const uint32_t lw = fixed::mip_dim(t.width, lv), lh = fixed::mip_dim(t.height, lv);
        for (uint32_t v = 0; v < lh; ++v)
            for (uint32_t xb = 0; xb < lw * 4; xb += kTileW - xb % kTileW) {
                uint32_t slot, off;
                tex_addr(l.k0 + lv, xb, v, slot, off);
                if (slot >= kTexSlots) return false;
                if (l.slot_tile[slot] == kNoTile) l.slot_tile[slot] = static_cast<uint16_t>(l.tiles++);
            }
    }
    return true;
}

// Byte of texel (x, y) of level lv from the start of the texture
uint64_t tex_at(const TexLayout& l, uint32_t lv, uint32_t x, uint32_t y) {
    uint32_t slot, off;
    tex_addr(l.k0 + lv, x * 4, y, slot, off);
    return uint64_t{l.slot_tile[slot]} << kTileShift | off;
}

uint64_t pipe_tex_size(FbDev*, const pipe::Texture& t) {
    TexLayout l;
    return tex_layout(t, l) && l.tiles ? uint64_t{l.tiles} << kTileShift : 0;
}
uint64_t pipe_tex_align(FbDev*, const pipe::Texture&) { return kTileBytes; }

// --- depth and stencil: words S 31:24, Z 23:0 in the colour tiles, through TLB C; the RE stores them as CPU words ---
uint32_t z24_enc(float z) { return static_cast<uint32_t>(static_cast<double>(gpu::fmath::clamp(z, 0.0f, 1.0f)) * 16777215.0 + 0.5); }
float z24_dec(uint32_t b) { return static_cast<float>(b & 0xffffffu) / 16777215.0f; }
const pipe::DepthCodec kZ24S8{z24_enc, z24_dec, 0xffffffu, 24, 8, true};

bool zs_size(uint32_t w, uint32_t h, uint32_t& cols, uint32_t& rows) {
    cols = (w * 4 + kTileW - 1) / kTileW, rows = (h + kTileH - 1) / kTileH;
    return w && h && cols <= kTlbCols && rows <= kTlbRows;
}

uint64_t pipe_zs_size(FbDev*, PipeFmt f, uint32_t w, uint32_t h, uint32_t) {
    uint32_t cols, rows;
    return f == PipeFmt::kZ24UnormS8Uint && zs_size(w, h, cols, rows) ? uint64_t{cols} * rows * kTileBytes : 0;
}
uint64_t pipe_zs_align(FbDev*, PipeFmt, uint32_t, uint32_t, uint32_t) { return kTileBytes; }

// A depth buffer as the colour buffer its tiles make
bool zs_surf(const CrimeDev* d, PipeFmt f, uint64_t off, uint32_t w, uint32_t h, ColorSurf& c) {
    uint32_t cols, rows;
    if (f != PipeFmt::kZ24UnormS8Uint || !zs_size(w, h, cols, rows)) return false;
    c.vram_off = off, c.fmt = PipeFmt::kR8G8B8A8Unorm, c.width = w, c.height = h, c.tiling = kTiling;
    c.pitch = cols * kTileW, c.bytes = uint64_t{cols} * rows * kTileBytes;
    return !(off & (kTileBytes - 1)) && off + c.bytes <= d->base.vram_bytes;
}

uint8_t* tile_byte(const CrimeDev* d, uint64_t base, uint32_t cols, uint32_t x, uint32_t y) {
    const uint32_t xb = x * 4;
    return pool(d, base + ((uint64_t{y / kTileH} * cols + xb / kTileW) << kTileShift) + (y % kTileH) * kTileW + xb % kTileW);
}
// Depth words of rows of a box, in the pipe format's word (the same S8 Z24 split as the RE's)
bool zs_words(CrimeDev* d, const pipe::Texture& t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t* words, bool write) {
    ColorSurf c;
    if (!t.driver_zs || !zs_surf(d, t.fmt, t.mem.vram, t.width, t.height, c) || x + w > t.width || y + h > t.height) return false;
    hw_wait_idle_hook(&d->base);
    const uint32_t cols = c.pitch / kTileW;
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t i = 0; i < w; ++i) {
            uint8_t* p = tile_byte(d, c.vram_off, cols, x + i, y + j);
            if (write) __builtin_memcpy(p, &words[size_t{j} * w + i], 4);
            else __builtin_memcpy(&words[size_t{j} * w + i], p, 4);
        }
    return true;
}

const pipe::DepthCodec* pipe_zs_words(FbDev* self, const pipe::Texture& zs, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t* words, bool write) {
    return zs_words(dev_of(self), zs, x, y, w, h, words, write) ? &kZ24S8 : nullptr;
}

// Texels in the RE's order R, G, B, A; BGRA ones swap red and blue
void texel_copy(PipeFmt f, uint8_t* to, const uint8_t* from) {
    const bool swap = f == PipeFmt::kB8G8R8A8Unorm;
    to[0] = from[swap ? 2 : 0], to[1] = from[1], to[2] = from[swap ? 0 : 2], to[3] = from[3];
}

bool tex_region(CrimeDev* d, const pipe::Texture& t, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    if (t.driver_zs) {
        if (!w || !h) return true;
        gpu::Vec<uint32_t>& z = d->zs_rows;
        if (!z.resize(size_t{w} * h)) return false;
        if (write) __builtin_memcpy(z.data(), data, size_t{w} * h * 4);
        if (!zs_words(d, t, x, y, w, h, z.data(), write)) return false;
        if (!write) __builtin_memcpy(data, z.data(), size_t{w} * h * 4);
        return true;
    }
    TexLayout l;
    if (!t.driver_layout || !tex_layout(t, l) || level >= l.levels) return false;
    const uint32_t lw = fixed::mip_dim(t.width, level), lh = fixed::mip_dim(t.height, level);
    if (x + w > lw || y + h > lh || t.mem.vram + (uint64_t{l.tiles} << kTileShift) > d->base.vram_bytes) return false;
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t i = 0; i < w; ++i) {
            uint8_t* p = pool(d, t.mem.vram + tex_at(l, level, x + i, y + j));
            uint8_t* q = data + (size_t{j} * w + i) * 4;
            write ? texel_copy(t.fmt, p, q) : texel_copy(t.fmt, q, p);
        }
    return true;
}

bool pipe_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data) {
    hw_wait_idle_hook(self);
    return tex_region(dev_of(self), t, level, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true);
}

bool pipe_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, void* data) {
    hw_wait_idle_hook(self);
    return tex_region(dev_of(self), t, level, x, y, w, h, static_cast<uint8_t*>(data), false);
}

// A texel of a level in place, for the software pipe
struct TexView {
    const CrimeDev* d;
    TexLayout l;
    uint64_t base;
    uint32_t level;
};
void tex_texel(const pipe::TexelView& v, uint32_t x, uint32_t y, uint32_t, float out[4]) {
    const TexView& tv = *static_cast<const TexView*>(v.ctx);
    const uint8_t* p = pool(tv.d, tv.base + tex_at(tv.l, tv.level, x, y));
    for (uint32_t k = 0; k < 4; ++k) out[k] = static_cast<float>(p[k]) / 255.0f;
}

// Views live until cpu_views_end: one record each, kept for the next series
bool cpu_tex_view(FbDev* self, const pipe::Texture& t, uint32_t level, pipe::TexelView& v) {
    CrimeDev* d = dev_of(self);
    TexLayout l;
    if (!t.driver_layout || !tex_layout(t, l) || level >= l.levels || t.mem.vram + (uint64_t{l.tiles} << kTileShift) > self->vram_bytes) return false;
    if (d->views_used == d->views.size()) {
        void* m = usr::malloc(sizeof(TexView));
        if (!m || !d->views.push(m)) return usr::free(m), false;
    }
    TexView* tv = static_cast<TexView*>(d->views[d->views_used++]);
    *tv = {d, l, t.mem.vram, level};
    v.off = t.mem.vram, v.width = fixed::mip_dim(t.width, level), v.height = fixed::mip_dim(t.height, level);
    v.fmt = PipeFmt::kR8G8B8A8Unorm, v.slice = uint64_t{l.tiles} << kTileShift, v.texel = tex_texel, v.ctx = tv;
    return true;
}
void cpu_views_end(FbDev* self) { dev_of(self)->views_used = 0; }

// --- fragment state (crime_update_hw_state) ---
int blend_factor(PipeBlendFactor f, bool src) {
    switch (f) {
    case PipeBlendFactor::kZero: return 0;
    case PipeBlendFactor::kOne: return 1;
    case PipeBlendFactor::kDstColor: return src ? 2 : -1;
    case PipeBlendFactor::kOneMinusDstColor: return src ? 3 : -1;
    case PipeBlendFactor::kSrcColor: return src ? -1 : 2;
    case PipeBlendFactor::kOneMinusSrcColor: return src ? -1 : 3;
    case PipeBlendFactor::kSrcAlpha: return 4;
    case PipeBlendFactor::kOneMinusSrcAlpha: return 5;
    case PipeBlendFactor::kDstAlpha: return 6;
    case PipeBlendFactor::kOneMinusDstAlpha: return 7;
    case PipeBlendFactor::kConstColor: return 8;
    case PipeBlendFactor::kOneMinusConstColor: return 9;
    case PipeBlendFactor::kConstAlpha: return 10;
    case PipeBlendFactor::kOneMinusConstAlpha: return 11;
    case PipeBlendFactor::kSrcAlphaSaturate: return src ? 12 : -1;
    default: return -1;
    }
}

int blend_eq(abi::PipeBlendEq e) {
    switch (e) {
    case abi::PipeBlendEq::kAdd: return 0;
    case abi::PipeBlendEq::kMin: return 1;
    case abi::PipeBlendEq::kMax: return 2;
    case abi::PipeBlendEq::kSubtract: return 3;
    case abi::PipeBlendEq::kReverseSubtract: return 4;
    }
    return -1;
}

uint32_t rgba8(const float* c) { // 0xRRGGBBAA
    return fixed::unorm8(c[0]) << 24 | fixed::unorm8(c[1]) << 16 | fixed::unorm8(c[2]) << 8 | fixed::unorm8(c[3]);
}

// glTexEnv of one unit as the RE's MODULATE, DECAL, BLEND and REPLACE (GL 1.1 table 3.11 of RGB and RGBA textures)
struct Env {
    const abi::PipeTexEnv& e;
    uint32_t unit;
    bool is(uint32_t src, uint32_t operand, PipeEnvSrc want, PipeEnvOperand op) const {
        if (operand != static_cast<uint32_t>(op)) return false;
        if (want == PipeEnvSrc::kTexture) return src == static_cast<uint32_t>(PipeEnvSrc::kTexture) || src == static_cast<uint32_t>(PipeEnvSrc::kTexture0) + unit;
        if (want == PipeEnvSrc::kPrimary) return src == static_cast<uint32_t>(PipeEnvSrc::kPrimary) || src == static_cast<uint32_t>(PipeEnvSrc::kPrevious);
        return src == static_cast<uint32_t>(want);
    }
    bool rgb(uint32_t i, PipeEnvSrc s, PipeEnvOperand o = PipeEnvOperand::kColor) const { return is(e.src_rgb[i], e.operand_rgb[i], s, o); }
    bool a(uint32_t i, PipeEnvSrc s) const { return is(e.src_a[i], e.operand_a[i], s, PipeEnvOperand::kAlpha); }
    bool pair_rgb() const { return (rgb(0, PipeEnvSrc::kTexture) && rgb(1, PipeEnvSrc::kPrimary)) || (rgb(0, PipeEnvSrc::kPrimary) && rgb(1, PipeEnvSrc::kTexture)); }
    bool pair_a() const { return (a(0, PipeEnvSrc::kTexture) && a(1, PipeEnvSrc::kPrimary)) || (a(0, PipeEnvSrc::kPrimary) && a(1, PipeEnvSrc::kTexture)); }
    PipeEnvOp op(uint32_t v) const { return static_cast<PipeEnvOp>(v); }
    bool a_prev() const { return op(e.op_a) == PipeEnvOp::kReplace && a(0, PipeEnvSrc::kPrimary); }
    bool a_mod() const { return op(e.op_a) == PipeEnvOp::kModulate && pair_a(); }
    // 0 MODULATE, 1 DECAL, 2 BLEND, 3 REPLACE; -1 none of them. rgb_tex: of a texture without alpha (alpha reads 1)
    int mode(bool& rgb_tex) const {
        const PipeEnvOp c = op(e.op_rgb);
        rgb_tex = false;
        if (c == PipeEnvOp::kModulate && pair_rgb()) {
            if (a_mod()) return 0;
            if (a_prev()) return rgb_tex = true, 0;
        }
        if (c == PipeEnvOp::kReplace && rgb(0, PipeEnvSrc::kTexture)) {
            if (op(e.op_a) == PipeEnvOp::kReplace && a(0, PipeEnvSrc::kTexture)) return 3;
            if (a_prev()) return rgb_tex = true, 3;
        }
        if (c == PipeEnvOp::kInterpolate && rgb(0, PipeEnvSrc::kTexture) && rgb(1, PipeEnvSrc::kPrimary) &&
            is(e.src_rgb[2], e.operand_rgb[2], PipeEnvSrc::kTexture, PipeEnvOperand::kAlpha) && a_prev())
            return 1;
        if (c == PipeEnvOp::kInterpolate && rgb(0, PipeEnvSrc::kConstant) && rgb(1, PipeEnvSrc::kPrimary) && rgb(2, PipeEnvSrc::kTexture)) {
            if (a_mod()) return 2;
            if (a_prev()) return rgb_tex = true, 2;
        }
        return -1;
    }
};

struct Tex {
    uint32_t mode = 0;
    uint64_t format = 0;
    uint32_t env = 0;
    double scale_s = 1, scale_t = 1;
    bool repeat_s = false, repeat_t = false, one_d = false;
    uint32_t unit = 0;
    TexLayout layout;
    uint64_t base = 0;
};

// Registers of a draw and how to set up its triangles
struct Hw {
    uint32_t drawmode = 0, bufmode = kBufTlbA | kBufMode32, colormask = 0, logicop = 3, depthfunc = 0, stencilmode = 0, stencilmask = 0xff;
    uint32_t alphatest = 0, blendconst = 0, blendfunc = 0, fogcolor = 0;
    uint64_t scissor = 0;
    bool sum = false; // the secondary colour added to the vertex colours
    bool sum_pass = false; // the secondary colour drawn first, each triangle added to it with blend ONE/ONE
    bool stipple = false; // polygon stipple spans of flat triangles
    bool stencil_stipple = false; // polygon stipple as the stencil test against the pattern (IRIX GLCRMSTIPPLEOPT)
    uint32_t stipple_bits = 0;    // the stencil bits that hold the pattern: all without a stencil test, else one GL leaves free
    bool stipple_noted = false;   // no bit free for the pattern: a closest mode
    bool lower = false;   // stipple rows counted from the bottom row `rows` - 1
    uint32_t rows = 0;
    const uint32_t* pattern = nullptr;
    pipe::Rect clip;
    Tex tex;
    ColorSurf color, zs;
    bool has_color = false, has_zs = false;
};

bool color_target(const CrimeDev* d, const pipe::Surface& s, ColorSurf& c) {
    if (s.tiling != kTiling || s.fmt != PipeFmt::kR8G8B8A8Unorm) return false;
    c.vram_off = s.mem.vram, c.fmt = s.fmt, c.width = s.width, c.height = s.height, c.tiling = s.tiling, c.pitch = s.pitch, c.bytes = s.mem.size;
    return c.pitch && !(c.pitch % kTileW) && c.pitch / kTileW <= kTlbCols && c.bytes / c.pitch / kTileH <= kTlbRows && !(c.vram_off & (kTileBytes - 1)) &&
           c.vram_off + c.bytes <= d->base.vram_bytes;
}

// The texture unit: false without one the RE samples; notes for what it samples in a closest mode
bool texture(const CrimeDev* d, const pipe::State& st, Tex& t) {
    const FbDev* dev = &d->base;
    uint32_t units = tnl::tex_units(st);
    if (!units) return false;
    t.unit = static_cast<uint32_t>(__builtin_ctz(units));
    if (units & (units - 1)) note(dev, "another texture unit");
    const pipe::TexBinding& b = st.tex[1][t.unit];
    const pipe::Texture& tx = b.tex;
    const pipe::Sampler& sm = b.samp;
    if (!tx.driver_layout || !tex_layout(tx, t.layout)) return note(dev, "texture of this size or format"), false;
    bool rgb_tex = false;
    int env = Env{st.ff->unit[t.unit].env, t.unit}.mode(rgb_tex);
    const abi::PipeTexEnv& e = st.ff->unit[t.unit].env;
    if (env < 0) note(dev, "texture environment"), env = 0;
    if (e.shift_rgb || e.shift_a) note(dev, "texture environment scale");
    const uint8_t* sw = tx.swizzle;
    const bool ident = sw[0] == abi::kPipeSwzR && sw[1] == abi::kPipeSwzG && sw[2] == abi::kPipeSwzB;
    if (!ident || (sw[3] != abi::kPipeSwzA && sw[3] != abi::kPipeSwz1)) note(dev, "texture swizzle");
    // an RGB texture keeps the fragment alpha, like REPLACE or MODULATE of the alpha of an opaque texture
    const uint32_t type = rgb_tex || sw[3] == abi::kPipeSwz1 ? kTexRgb : kTexRgba;
    // GL_CLAMP of nearest texels is CLAMP_TO_EDGE
    const bool linear = sm.mag == abi::PipeFilter::kLinear || tnl::min_filter(sm) == abi::PipeFilter::kLinear;
    auto wrap = [&](abi::PipeWrap w) -> uint32_t {
        if (w == abi::PipeWrap::kRepeat) return 1;
        if (w == abi::PipeWrap::kClampToEdge) return 2;
        if (w == abi::PipeWrap::kClamp) return linear ? (note(dev, "GL_CLAMP with a linear filter"), 2u) : 2u;
        return note(dev, "texture wrap mode"), 2u;
    };
    const bool one_d = tx.target == abi::PipeTexTarget::k1D;
    const uint32_t ws = wrap(sm.wrap[0]), wt = one_d ? 2u : wrap(sm.wrap[1]);
    // from the base level on, the levels sit where those of a texture of its size do
    const uint32_t base = tx.base_level < t.layout.levels ? tx.base_level : t.layout.levels - 1;
    if (base != tx.base_level) note(dev, "texture base level");
    const uint32_t p = t.layout.p - base;
    const abi::PipeFilter minf = tnl::min_filter(sm);
    bool mip = sm.mip != abi::PipeMipFilter::kNone && tx.max_level > base && sm.max_lod > 0.0f;
    if (mip && t.layout.levels < t.layout.p + 1) note(dev, "texture without all its levels"), mip = false;
    if (mip && (tx.max_level < t.layout.p || sm.min_lod > 0.0f || sm.max_lod < static_cast<float>(p))) note(dev, "texture level of detail clamp");
    if (mip && sm.lod_bias != 0.0f) note(dev, "texture level of detail bias");
    if (sm.compare != abi::kPipeNone) note(dev, "shadow texture");
    uint32_t filt = minf == abi::PipeFilter::kLinear ? 1 : 0;
    if (mip) filt = sm.mip == abi::PipeMipFilter::kNearest ? 2 + filt : 4 + filt;
    const uint32_t u = fixed::log2_floor(fixed::mip_dim(tx.width, base)), v = fixed::log2_floor(fixed::mip_dim(tx.height, base));
    t.mode = type << 20 | 2u << 18 | (t.layout.k0 + base) << 14 | p << 10 | filt << 7 | (sm.mag == abi::PipeFilter::kLinear ? 1u : 0u) << 6 | ws << 4 |
             wt << 2 | static_cast<uint32_t>(env);
    t.format = uint64_t{(10 - u) & 15} << 44 | uint64_t{(10 - v) & 15} << 40 | uint64_t{u & 15} << 36 | uint64_t{v & 15} << 32 |
               (((uint64_t{1} << (4 + u)) - 1) & 0xffff) << 16 | (((uint64_t{1} << (4 + v)) - 1) & 0xffff);
    t.env = rgba8(e.constant);
    t.repeat_s = ws == 1, t.repeat_t = wt == 1 && !one_d, t.one_d = one_d, t.base = tx.mem.vram;
    return tx.mem.vram + (uint64_t{t.layout.tiles} << kTileShift) <= d->base.vram_bytes && !(tx.mem.vram & (kTileBytes - 1));
}

// False: nothing to draw, with `failed` nothing the RE can draw
// The stencil bits a draw may borrow for the stipple pattern, 0: none. With the GL stencil test: one bit outside the
// write mask and (but for ALWAYS, NEVER) the compare mask, above the latter for orders, as the stencil test against the
// pattern and GL's at once. A failed test keeps the stencil; ops that carry into the bit or NOTEQUAL keep the note
uint32_t stipple_bits(const pipe::State& st, const Hw& h) {
    if (!h.has_zs) return 0;
    if (!st.ds.stencil) return 0xff;
    const pipe::Stencil &s = st.ds.front, &b = st.ds.back;
    if (s.func != b.func || s.fail != b.fail || s.zfail != b.zfail || s.zpass != b.zpass || s.ref != b.ref || s.mask != b.mask || s.writemask != b.writemask) return 0;
    auto bitwise = [](abi::PipeStencilOp o) { return o == abi::PipeStencilOp::kKeep || o == abi::PipeStencilOp::kZero || o == abi::PipeStencilOp::kReplace || o == abi::PipeStencilOp::kInvert; };
    if (s.fail != abi::PipeStencilOp::kKeep || !bitwise(s.zfail) || !bitwise(s.zpass) || s.func == PipeCompare::kNotEqual) return 0;
    const bool cmp = s.func != PipeCompare::kAlways && s.func != PipeCompare::kNever;
    const uint32_t used = s.writemask | (cmp ? s.mask : 0u);
    if (used == 0xff) return 0;
    const uint32_t bit = 0x80u >> __builtin_clz(~used << 24 & 0xff000000u);
    const bool order = s.func != PipeCompare::kEqual && cmp;
    return order && (s.mask & ~(bit - 1)) ? 0 : bit;
}
// The secondary colour pass adds what passes the same depth and stencil tests: without blending, logic op and alpha test;
// without fog, which GL applies to the sum after its clamp
bool sum_pass_free(const Hw& h) { return !(h.drawmode & (kDmBlend | kDmLogicOp | kDmAlphaTest | kDmFog)); }

bool prepare(const CrimeDev* d, const pipe::State& st, Hw& h, bool& failed) {
    const FbDev* dev = &d->base;
    const pipe::Surface &cs = st.color[0], &zs = st.zs;
    const pipe::Fixed& f = *st.ff;
    failed = true;
    h.has_color = st.ncolor && cs.valid();
    h.has_zs = zs.valid();
    if (h.has_color && !color_target(d, cs, h.color)) return pipe_decline(*dev, "draw: colour target layout", static_cast<uint32_t>(cs.fmt));
    if (h.has_zs && (!zs.driver_zs || !zs_surf(d, zs.fmt, zs.mem.vram, zs.width, zs.height, h.zs))) return pipe_decline(*dev, "draw: depth layout", static_cast<uint32_t>(zs.fmt));
    if (!h.has_color && !h.has_zs) return pipe_decline(*dev, "draw: no target");
    failed = false;
    uint32_t w = h.has_color ? cs.width : zs.width, ht = h.has_color ? cs.height : zs.height;
    if (h.has_color && h.has_zs) w = w < zs.width ? w : zs.width, ht = ht < zs.height ? ht : zs.height;
    pipe::Rect r;
    if (!fixed::clip_rect(st, w, ht, r)) return false;
    // the scissor keeps every pixel within the targets: beyond them the TLBs point at other buffers' tiles
    h.scissor = uint64_t{r.x} << 48 | uint64_t{r.y} << 32 | uint64_t{r.x + r.w} << 16 | (r.y + r.h);
    h.clip = r;
    h.drawmode = kDmGl | kDmColorMask | kDmByteMask | kDmScissor;

    const pipe::Blend& bl = st.blend[0];
    const uint32_t cm = h.has_color ? bl.color_mask : 0u;
    h.colormask = (cm & 1 ? 0xff000000u : 0u) | (cm & 2 ? 0xff0000u : 0u) | (cm & 4 ? 0xff00u : 0u) | (cm & 8 ? 0xffu : 0u);
    if (texture(d, st, h.tex)) h.drawmode |= kDmTexture;
    h.drawmode |= kDmShade;
    h.sum = pipe::color_sum(f) && h.has_color;
    // IRIX draws flat stippled polygons as spans; shaded ones are checked per batch. Others test the pattern written to
    // the stencil bytes, which a draw without stencil test leaves free
    if (st.rs.flags & abi::kPipeRsPolyStipple) {
        if (!(h.drawmode & kDmTexture) && f.fog == abi::PipeFog::kOff) h.stipple = true;
        else if ((h.stipple_bits = stipple_bits(st, h))) h.stencil_stipple = true;
        else note(dev, "polygon stipple with a texture or fog"), h.stipple_noted = true;
        h.lower = st.rs.flags & abi::kPipeRsFragCoordLowerLeft, h.pattern = st.rs.poly_stipple;
        h.rows = h.has_color ? cs.height : zs.height;
        if (st.rs.coord_row != abi::kPipeNone) h.rows = st.rs.coord_row;
    }

    const pipe::DepthStencil& ds = st.ds;
    if (ds.depth_test && h.has_zs) {
        h.drawmode |= kDmDepthTest;
        if (ds.depth_write) h.drawmode |= kDmDepthMask;
    }
    h.depthfunc = static_cast<uint32_t>(ds.depth_func) << 25 | 0xffffffu;
    if (ds.bounds) note(dev, "depth bounds test");
    if (ds.stencil && h.has_zs) {
        const pipe::Stencil &s = ds.front, &b = ds.back;
        if (s.func != b.func || s.fail != b.fail || s.zfail != b.zfail || s.zpass != b.zpass || s.ref != b.ref || s.mask != b.mask || s.writemask != b.writemask)
            note(dev, "two-sided stencil");
        auto op = [&](abi::PipeStencilOp o) {
            const uint32_t v = static_cast<uint32_t>(o);
            return v <= 5 ? v : (note(dev, "stencil operation"), v == 6 ? 3u : 4u);
        };
        h.drawmode |= kDmStencil;
        h.stencilmode = uint32_t{s.ref} << 24 | uint32_t{s.mask} << 16 | static_cast<uint32_t>(s.func) << 12 | op(s.fail) << 8 | op(s.zfail) << 4 | op(s.zpass);
        h.stencilmask = s.writemask;
    }
    if (f.alpha_func != PipeCompare::kAlways) {
        h.drawmode |= kDmAlphaTest;
        h.alphatest = static_cast<uint32_t>(f.alpha_func) << 8 | fixed::unorm8(f.alpha_ref);
    }
    h.blendconst = rgba8(st.blend_color);
    if (bl.enable && h.has_color) {
        const int eq = blend_eq(bl.eq_rgb), sf = blend_factor(bl.src_rgb, true), df = blend_factor(bl.dst_rgb, false);
        if (bl.eq_rgb != bl.eq_a || bl.src_rgb != bl.src_a || bl.dst_rgb != bl.dst_a) note(dev, "separate alpha blending");
        if (eq < 0) note(dev, "blend equation");
        if (sf < 0 || df < 0) note(dev, "blend factor");
        // MIN and MAX take no factors, as GL has it
        const bool minmax = eq == 1 || eq == 2;
        h.drawmode |= kDmBlend;
        h.blendfunc = static_cast<uint32_t>(eq < 0 ? 0 : eq) << 8 | static_cast<uint32_t>(minmax ? 1 : sf < 0 ? 1 : sf) << 4 | static_cast<uint32_t>(minmax ? 1 : df < 0 ? 0 : df);
    }
    if (bl.logic && h.has_color) h.drawmode |= kDmLogicOp, h.logicop = static_cast<uint32_t>(bl.logic_op) & 15u;
    if (f.fog != abi::PipeFog::kOff) {
        h.drawmode |= kDmFog;
        h.fogcolor = fixed::unorm8(f.fog_color[0]) << 24 | fixed::unorm8(f.fog_color[1]) << 16 | fixed::unorm8(f.fog_color[2]) << 8;
    }
    // the RE adds the secondary colour before the texture environment, GL after it
    if (h.sum && (h.drawmode & kDmTexture)) {
        if (sum_pass_free(h)) h.sum = false, h.sum_pass = true;
        else note(dev, "secondary colour with a texture"), h.sum = false;
    }
    return true;
}

// --- triangle setup (crime_triangle_core) ---
int32_t fix6(double v) { return static_cast<int32_t>(v * 64.0 + (v < 0 ? -0.5 : 0.5)); }
double floor_d(double v) {
    if (!(__builtin_fabs(v) < 0x1p52)) return v;
    const double i = static_cast<double>(static_cast<int64_t>(v));
    return i > v ? i - 1.0 : i;
}
double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

struct Geom {
    double x[3], y[3], x1, y1, x2, y2, inv;
    int x0, y0;
};
void gradient(const Geom& g, const double* a, double& dx, double& dy) {
    const double a1 = a[1] - a[0], a2 = a[2] - a[0];
    dx = (a1 * g.y2 - a2 * g.y1) * g.inv, dy = (a2 * g.x1 - a1 * g.x2) * g.inv;
}
struct Plane {
    int64_t s, dx, dy;
};
// value(x, y) = s + dx (x - x0) + dy (y - y0), scaled by 4096; the RE drops the 12 fraction bits, half a step rounds
Plane plane(const Geom& g, const double* a) {
    constexpr double half = 0.5;
    if (a[0] == a[1] && a[0] == a[2]) return {static_cast<int64_t>((a[0] + half) * 4096.0), 0, 0};
    double dx, dy;
    gradient(g, a, dx, dy);
    return {static_cast<int64_t>((a[0] + half + dx * (g.x0 - g.x[0]) + dy * (g.y0 - g.y[0])) * 4096.0), static_cast<int64_t>(dx * 4096.0),
            static_cast<int64_t>(dy * 4096.0)};
}

struct Vtx {
    int32_t fx, fy;
    double z, winv, fog;
    uint8_t c[4]; // R, G, B, A
    const float* tc;
};

// crime_shade_planes, rounded to the nearest step like GL's conversion of colours
void shade_planes(const Geom& g, const Vtx* const* o, uint64_t* out) {
    const double inv = g.inv * 4096.0, ox = g.x0 - g.x[0], oy = g.y0 - g.y[0];
    Plane c[4];
    for (uint32_t k = 0; k < 4; ++k) {
        const int a1 = o[1]->c[k] - o[0]->c[k], a2 = o[2]->c[k] - o[0]->c[k];
        const double dx = (a1 * g.y2 - a2 * g.y1) * inv, dy = (a2 * g.x1 - a1 * g.x2) * inv;
        c[k] = {static_cast<int64_t>(o[0]->c[k] * 4096.0 + 2048.0 + dx * ox + dy * oy), static_cast<int64_t>(dx), static_cast<int64_t>(dy)};
    }
    auto pair = [](int64_t a, int64_t b) { return uint64_t{static_cast<uint32_t>(a)} << 32 | static_cast<uint32_t>(b); };
    out[0] = pair(c[0].s, c[1].s), out[1] = pair(c[2].s, c[3].s);
    out[2] = pair(c[0].dx, c[1].dx), out[3] = pair(c[0].dy, c[1].dy);
    out[4] = pair(c[2].dx, c[3].dx), out[5] = pair(c[2].dy, c[3].dy);
}

// IRIX __glCrmFillTriangle texture setup (crime_tex_planes): W = 1/w times q normalised by the largest, S' = s + 1
// (less floor(min s) for REPEAT), the range flag choosing 2^39 over 2^43
void tex_planes(const Tex& ts, const Geom& g, uint32_t start, const Vtx* const* o, uint64_t* out) {
    double S[3], T[3], W[3], sw[3], tw[3];
    bool q1 = true;
    for (uint32_t i = 0; i < 3; ++i) q1 &= o[i]->tc[3] == 1.0f;
    for (uint32_t i = 0; i < 3; ++i) {
        const float* tc = o[i]->tc;
        double s = tc[0], t = tc[1], q = tc[3];
        if (!q1) {
            if (__builtin_fabs(q) < 0x1p-17) q = q < 0 ? -0x1p-17 : 0x1p-17;
            s /= q, t /= q;
        } else {
            q = 1;
        }
        W[i] = o[i]->winv * q, S[i] = s * ts.scale_s, T[i] = ts.one_d ? 0 : t * ts.scale_t;
    }
    auto min3 = [](const double* v) { return v[0] < v[1] ? (v[0] < v[2] ? v[0] : v[2]) : (v[1] < v[2] ? v[1] : v[2]); };
    auto max3 = [](const double* v) { return v[0] > v[1] ? (v[0] > v[2] ? v[0] : v[2]) : (v[1] > v[2] ? v[1] : v[2]); };
    const double wmin = min3(W);
    if (wmin <= 0)
        for (double& w : W) w += floor_d(wmin) - 0x1p-17;
    double wmax = max3(W);
    const double smin = min3(S), tmin = min3(T);
    wmax = wmax > 0 ? 1.0 / wmax : 1.0;
    for (uint32_t i = 0; i < 3; ++i) {
        W[i] *= wmax;
        S[i] += 1 - (ts.repeat_s ? floor_d(smin) : 0);
        T[i] += 1 - (ts.repeat_t ? floor_d(tmin) : 0);
    }
    const double smax = max3(S), tmax = max3(T);
    const bool fs = ts.repeat_s ? smax > 15 : (smax > 7 || min3(S) < -7);
    const bool ft = ts.one_d ? false : ts.repeat_t ? tmax > 15 : (tmax > 7 || min3(T) < -7);
    const double ss = fs ? 0x1p39 : 0x1p43, tsc = ft ? 0x1p39 : 0x1p43;
    for (uint32_t i = 0; i < 3; ++i) sw[i] = S[i] * W[i], tw[i] = T[i] * W[i];
    double dsx, dsy, dtx, dty, dwx, dwy;
    gradient(g, sw, dsx, dsy), gradient(g, tw, dtx, dty), gradient(g, W, dwx, dwy);
    dwx = clampd(dwx, -1.0, 1.0), dwy = clampd(dwy, -1.0, 1.0);
    out[0] = static_cast<uint64_t>(static_cast<int64_t>(dsx * ss));
    out[1] = static_cast<uint64_t>(static_cast<int64_t>(dsy * ss));
    out[2] = static_cast<uint64_t>(static_cast<int64_t>(dtx * tsc));
    out[3] = static_cast<uint64_t>(static_cast<int64_t>(dty * tsc));
    out[4] = uint64_t{static_cast<uint32_t>(static_cast<int32_t>(dwx * 0x1p29))} << 32 | static_cast<uint32_t>(static_cast<int32_t>(dwy * 0x1p29));
    const double* x = g.x;
    const double* y = g.y;
    double org = sw[start] + dsx * (g.x0 - x[start]) + dsy * (g.y0 - y[start]);
    out[5] = static_cast<uint64_t>(static_cast<int64_t>(org * ss) + 0x800);
    org = tw[start] + dtx * (g.x0 - x[start]) + dty * (g.y0 - y[start]);
    out[6] = static_cast<uint64_t>(static_cast<int64_t>(org * tsc) + 0x800);
    org = W[start] + dwx * (g.x0 - x[start]) + dwy * (g.y0 - y[start]);
    out[7] = uint64_t{static_cast<uint32_t>(static_cast<int32_t>(org * 0x1p29) + 0x800)} << 32 | (fs ? 1u : 0u) | (ft ? 2u : 0u);
}

void put32(CrimeDev* d, uint32_t off, uint32_t v) { re_w32(d, off, v); }
void put64(CrimeDev* d, uint32_t off, uint64_t v) { re_w64(d, off, v); }

int64_t floor_div(int64_t a, int64_t b) { return a / b - (a % b != 0 && (a < 0) != (b < 0)); } // b > 0
int64_t ceil_div(int64_t a, int64_t b) { return -floor_div(-a, b); }

// Polygon stipple as IRIX __glCrmDumpStippledFlatSpan: the covered pixels of each row (the crimesim tie rule) as GL
// rectangle spans of up to 32 pixels, masked MSB first by their Stipple.pattern commit
bool stipple_spans(CrimeDev* d, const Hw& h, const Vtx* const* o, const Plane* z, int x0, int y0, uint32_t dm, uint32_t fg) {
    static constexpr uint8_t kEdges[2][3][2] = {{{0, 1}, {1, 2}, {2, 0}}, {{0, 2}, {2, 1}, {1, 0}}};
    const int64_t x[3] = {o[0]->fx, o[1]->fx, o[2]->fx}, y[3] = {o[0]->fy, o[1]->fy, o[2]->fy};
    const bool cw = (x[1] - x[0]) * (y[2] - y[0]) - (y[1] - y[0]) * (x[2] - x[0]) < 0;
    const int64_t ylo = y[0] >> 6, yhi = (y[2] >> 6) + 1;
    const int64_t top = ylo > h.clip.y ? ylo : h.clip.y, bottom = yhi < int64_t{h.clip.y} + h.clip.h - 1 ? yhi : int64_t{h.clip.y} + h.clip.h - 1;
    bool first = true;
    for (int64_t py = top; py <= bottom; ++py) {
        const uint32_t row = h.pattern[static_cast<uint32_t>(h.lower ? int64_t{h.rows} - 1 - py : py) & 31];
        if (!row) continue;
        int64_t xl = h.clip.x, xr = int64_t{h.clip.x} + h.clip.w - 1;
        const int64_t Y = py << 6;
        for (const auto& ed : kEdges[cw]) { // edge function C - dy X, positive inside
            const int64_t dx = x[ed[1]] - x[ed[0]], dy = y[ed[1]] - y[ed[0]], c = dx * (Y - y[ed[0]]) + dy * x[ed[0]];
            if (dy > 0) {
                const int64_t m = floor_div(c - 1, 64 * dy);
                xr = m < xr ? m : xr;
            } else if (dy < 0) {
                const int64_t m = ceil_div(-c, -64 * dy);
                xl = m > xl ? m : xl;
            } else if (c < 0 || (c == 0 && dx <= 0)) {
                xl = xr + 1;
            }
        }
        if (xl > xr) continue;
        if (first) {
            if (!re_fifo(d, 5)) return false;
            put32(d, kPpDrawMode, (dm & ~kDmShade) | kDmPolyStipple), d->drawmode = ~0u;
            put32(d, kPpPrimitive, kPrimRect | kPrimTb); // edge type 2 of the IRIX stipple spans
            put32(d, kPpFgColor, fg);
            if (z) put64(d, kPpDepthZs + 8, static_cast<uint64_t>(z->dx)), put64(d, kPpDepthZs + 16, 0);
            first = false;
        }
        if (!re_fifo(d, 3)) return false;
        put32(d, kPpStippleMode, 0x001f0000);
        put32(d, kPpVertexGl0 + 4, static_cast<uint32_t>(py << 6));
        put32(d, kPpVertexGl0 + 12, static_cast<uint32_t>(py << 6));
        for (int64_t px = xl; px <= xr; px += 32) {
            const uint32_t r = static_cast<uint32_t>(px) & 31, n = xr - px + 1 < 32 ? static_cast<uint32_t>(xr - px + 1) : 32u;
            if (!re_fifo(d, 4)) return false;
            put32(d, kPpVertexGl0, static_cast<uint32_t>(px << 6));
            put32(d, kPpVertexGl0 + 8, static_cast<uint32_t>((px + n - 1) << 6));
            if (z) put64(d, kPpDepthZs, static_cast<uint64_t>(z->s + z->dx * (px - x0) + z->dy * (py - y0)));
            put32(d, kPpStipplePat | kReStart, r ? row << r | row >> (32 - r) : row);
        }
    }
    return true;
}

// One triangle; false when the RE did not take it
bool triangle(CrimeDev* d, const Hw& h, const Vtx& a, const Vtx& b, const Vtx& c) {
    const Vtx* o[3] = {&a, &b, &c};
    for (uint32_t i = 0; i < 2; ++i)
        for (uint32_t j = 0; j < 2 - i; ++j)
            if (o[j]->fy > o[j + 1]->fy) {
                const Vtx* t = o[j];
                o[j] = o[j + 1], o[j + 1] = t;
            }
    // zero area after snapping covers no samples; textured ones hang the RE
    const int64_t cross = int64_t{o[2]->fx - o[0]->fx} * (o[1]->fy - o[0]->fy) - int64_t{o[2]->fy - o[0]->fy} * (o[1]->fx - o[0]->fx);
    if (!cross) return true;
    Geom g;
    for (uint32_t i = 0; i < 3; ++i) g.x[i] = o[i]->fx / 64.0, g.y[i] = o[i]->fy / 64.0;
    const bool ltr = cross < 0;
    const bool down = ltr ? o[2]->fx >= o[0]->fx : o[2]->fx <= o[0]->fx;
    const uint32_t edge = (down ? 2u : 0u) | (ltr ? 0u : 1u), k = edge & 2 ? 0 : 2;
    g.x0 = o[k]->fx >> 6, g.y0 = o[k]->fy >> 6;
    g.x1 = g.x[1] - g.x[0], g.y1 = g.y[1] - g.y[0], g.x2 = g.x[2] - g.x[0], g.y2 = g.y[2] - g.y[0];
    g.inv = 1.0 / (g.x1 * g.y2 - g.x2 * g.y1);

    uint32_t dm = h.drawmode;
    // one colour at all vertices: the fgColor commit draws the same pixels without the planes
    const bool flat = !__builtin_memcmp(a.c, b.c, 4) && !__builtin_memcmp(a.c, c.c, 4);
    if (flat) dm &= ~kDmShade;
    uint64_t shade[6], tex[8];
    Plane zp{}, fp{};
    if (dm & kDmShade) shade_planes(g, o, shade);
    if (dm & kDmDepthTest) {
        const double z[3] = {o[0]->z, o[1]->z, o[2]->z};
        zp = plane(g, z);
    }
    if (dm & kDmFog) {
        const double fz[3] = {o[0]->fog, o[1]->fog, o[2]->fog};
        fp = plane(g, fz);
    }
    if (dm & kDmTexture) tex_planes(h.tex, g, k, o, tex);
    const uint32_t fg = uint32_t{a.c[0]} << 24 | a.c[1] << 16 | a.c[2] << 8 | a.c[3];
    if (h.stipple && flat) return ++d->tris, stipple_spans(d, h, o, (dm & kDmDepthTest) ? &zp : nullptr, g.x0, g.y0, dm, fg);
    if (!re_fifo(d, 26)) return false;
    if (dm != d->drawmode) put32(d, kPpDrawMode, dm), d->drawmode = dm;
    put32(d, kPpPrimitive, kPrimTriangle | edge << 16);
    for (uint32_t i = 0; i < 3; ++i) put64(d, kPpVertexGl0 + 8 * i, uint64_t{static_cast<uint32_t>(o[i]->fx)} << 32 | static_cast<uint32_t>(o[i]->fy));
    if (dm & kDmShade)
        for (uint32_t i = 0; i < 6; ++i) put64(d, kPpShade + 8 * i, shade[i]);
    if (dm & kDmDepthTest) {
        put64(d, kPpDepthZs, static_cast<uint64_t>(zp.s));
        put64(d, kPpDepthZs + 8, static_cast<uint64_t>(zp.dx));
        put64(d, kPpDepthZs + 16, static_cast<uint64_t>(zp.dy));
    }
    if (dm & kDmFog) {
        put32(d, kPpFogFs, static_cast<uint32_t>(fp.s));
        put32(d, kPpFogFs + 8, static_cast<uint32_t>(fp.dx));
        put32(d, kPpFogFs + 16, static_cast<uint32_t>(fp.dy));
    }
    if (dm & kDmTexture) {
        if (!(dm & kDmShade)) put32(d, kPpFgColor, fg);
        for (uint32_t i = 0; i < 5; ++i) put64(d, kPpTexDsqdx + 8 * i, tex[i]);
        put64(d, kPpTexSqs, tex[5]), put64(d, kPpTexTqs, tex[6]);
        put64(d, kPpTexQs | kReStart, tex[7]);
    } else if (dm & kDmShade) {
        put32(d, kPpFgColor, 0);
        put32(d, kPpNull | kReStart, 0);
    } else {
        put32(d, kPpFgColor | kReStart, fg);
    }
    ++d->tris;
    return true;
}

// The texture TLB onto the texture's tiles, its other slots on the scratch tile; IRIX writes mode and format after it
void tex_bind(CrimeDev* d, const Tex& t) {
    if (d->tex_bound != t.base || d->tex_tiles != t.layout.tiles) {
        if (d->done < d->seq) re_wait_idle(d);
        const uint16_t scratch = static_cast<uint16_t>(kTlbIdValid | tile_id(d, d->scratch_off));
        for (uint32_t r = 0; r < kReTlbTexRegs; ++r) {
            uint64_t e = 0;
            for (uint32_t lane = 0; lane < 4; ++lane) {
                const uint32_t n = t.layout.slot_tile[r * 4 + lane];
                const uint16_t id = n == kNoTile ? scratch : static_cast<uint16_t>(kTlbIdValid | tile_id(d, t.base + (uint64_t{n} << kTileShift)));
                e |= uint64_t{id} << (48 - 16 * lane);
            }
            re_w64(d, kReTlbTex + 8 * r, e);
        }
        re_w32(d, kReTlbSync, 0);
        d->tex_bound = t.base, d->tex_tiles = t.layout.tiles;
    }
    put32(d, kPpTexMode, t.mode);
    put64(d, kPpTexFormat, t.format);
    put32(d, kPpTexEnv, t.env);
}

// A framebuffer TLB onto nothing but the scratch tile, for draws without that buffer
bool tlb_scratch(CrimeDev* d, uint32_t tlb) {
    ColorSurf c;
    c.vram_off = d->scratch_off, c.pitch = kTileW, c.bytes = kTileBytes;
    return tlb_bind(d, tlb, c);
}

bool emit_state(CrimeDev* d, const Hw& h) {
    if (!(h.has_color ? tlb_bind(d, 0, h.color) : tlb_scratch(d, 0))) return false;
    if (h.has_zs && !tlb_bind(d, 2, h.zs)) return false;
    if (!re_fifo(d, 20)) return false;
    put32(d, kPpBufModeDst, h.bufmode);
    put32(d, kPpClipMode, 0);
    put32(d, kPpWinOffsetDst, 0);
    put32(d, kPpDrawMode, h.drawmode), d->drawmode = h.drawmode;
    put32(d, kPpColorMask, h.colormask);
    put32(d, kPpLogicOp, h.logicop);
    put32(d, kPpDepthFunc, h.depthfunc);
    put32(d, kPpStencilMode, h.stencilmode);
    put32(d, kPpStencilMask, h.stencilmask);
    put32(d, kPpAlphaTest, h.alphatest);
    put32(d, kPpBlendConst, h.blendconst);
    put32(d, kPpBlendFunc, h.blendfunc);
    put32(d, kPpFogColor, h.fogcolor);
    put64(d, kPpScissor, h.scissor);
    if (h.drawmode & kDmTexture) tex_bind(d, h.tex);
    return true;
}

// The registers that differ between the secondary colour pass and the primary one
bool sum_pass_state(CrimeDev* d, const Hw& h) {
    if (!re_fifo(d, 3)) return false;
    put32(d, kPpDrawMode, h.drawmode), d->drawmode = h.drawmode;
    put32(d, kPpStencilMode, h.stencilmode);
    put32(d, kPpBlendFunc, h.blendfunc);
    return true;
}

// spec: the secondary colour with alpha 0, for the pass before the primary one
Vtx vertex(const Hw& h, const tnl::Batch& b, uint32_t i, bool spec = false) {
    const tnl::Vertex& v = b.vertex(i);
    const uint32_t c = spec ? v.spec & 0xffffffu : h.sum ? tnl::color_with_spec(v) : v.argb;
    Vtx o;
    // GL samples pixel centres, the RE integer points
    o.fx = fix6(static_cast<double>(v.x) - 0.5), o.fy = fix6(static_cast<double>(v.y) - 0.5);
    o.z = static_cast<double>(gpu::fmath::clamp(v.z, 0.0f, 1.0f)) * 16777215.0, o.winv = v.rhw, o.fog = static_cast<double>(v.spec >> 24);
    o.c[0] = static_cast<uint8_t>(c >> 16), o.c[1] = static_cast<uint8_t>(c >> 8), o.c[2] = static_cast<uint8_t>(c), o.c[3] = static_cast<uint8_t>(c >> 24);
    o.tc = (h.drawmode & kDmTexture) ? b.tex(i, h.tex.unit) : nullptr;
    return o;
}

// The end of the triangles from `first` on whose pixel boxes do not overlap: their pass pairs need no order between them
uint32_t sum_group(CrimeDev* d, const Hw& h, const tnl::Batch& b, uint32_t first) {
    constexpr uint32_t kMax = 64; // bounds the box comparisons
    gpu::Vec<int32_t>& box = d->sum_boxes;
    if (!box.resize(kMax * 4)) return first + 3;
    uint32_t n = 0, i = first;
    for (; i + 3 <= b.verts && n < kMax; i += 3, ++n) {
        int32_t x0 = 0x7fffffff, y0 = x0, x1 = -x0, y1 = x1;
        for (uint32_t k = 0; k < 3; ++k) {
            const Vtx v = vertex(h, b, i + k);
            x0 = v.fx < x0 ? v.fx : x0, y0 = v.fy < y0 ? v.fy : y0, x1 = v.fx > x1 ? v.fx : x1, y1 = v.fy > y1 ? v.fy : y1;
        }
        // the RE samples integer points of the snapped coordinates
        x0 = (x0 + 63) >> 6, y0 = (y0 + 63) >> 6, x1 >>= 6, y1 >>= 6;
        for (uint32_t j = 0; j < n; ++j) {
            const int32_t* o = &box[j * 4];
            if (x0 <= o[2] && o[0] <= x1 && y0 <= o[3] && o[1] <= y1) return i;
        }
        int32_t* o = &box[n * 4];
        o[0] = x0, o[1] = y0, o[2] = x1, o[3] = y1;
    }
    return i;
}

// The sum of the colours at the vertices interpolates as the sum per pixel does while no vertex saturates
bool sum_saturates(const tnl::Batch& b) {
    for (uint32_t i = 0; i < b.verts; ++i) {
        const tnl::Vertex& v = b.vertex(i);
        for (uint32_t k = 0; k < 24; k += 8)
            if ((v.argb >> k & 255u) + (v.spec >> k & 255u) > 255u) return true;
    }
    return false;
}
constexpr const char* kSumNote = "secondary colour saturating at a vertex";

// Triangles with vertex colours of their own, which the stipple spans have not
bool shaded(const Hw& h, const tnl::Batch& b) {
    for (uint32_t i = 0; i + 3 <= b.verts; i += 3) {
        const Vtx v0 = vertex(h, b, i), v1 = vertex(h, b, i + 1), v2 = vertex(h, b, i + 2);
        if (__builtin_memcmp(v0.c, v1.c, 4) || __builtin_memcmp(v0.c, v2.c, 4)) return true;
    }
    return false;
}
constexpr const char* kShadedStippleNote = "polygon stipple of shaded triangles";

// The pixels a batch may cover, within the clip; false: none
bool batch_box(const Hw& h, const tnl::Batch& b, pipe::Rect& r) {
    float x0 = b.vertex(0).x, x1 = x0, y0 = b.vertex(0).y, y1 = y0;
    for (uint32_t i = 1; i < b.verts; ++i) {
        const tnl::Vertex& v = b.vertex(i);
        x0 = v.x < x0 ? v.x : x0, x1 = v.x > x1 ? v.x : x1, y0 = v.y < y0 ? v.y : y0, y1 = v.y > y1 ? v.y : y1;
    }
    const int64_t cx1 = int64_t{h.clip.x} + h.clip.w, cy1 = int64_t{h.clip.y} + h.clip.h;
    const int64_t l = static_cast<int64_t>(floor_d(x0)) - 1, t = static_cast<int64_t>(floor_d(y0)) - 1;
    const int64_t rr = static_cast<int64_t>(floor_d(x1)) + 2, bb = static_cast<int64_t>(floor_d(y1)) + 2;
    const int64_t xl = l > h.clip.x ? l : h.clip.x, yt = t > h.clip.y ? t : h.clip.y, xr = rr < cx1 ? rr : cx1, yb = bb < cy1 ? bb : cy1;
    if (xl >= xr || yt >= yb) return false;
    r = {static_cast<uint32_t>(xl), static_cast<uint32_t>(yt), static_cast<uint32_t>(xr - xl), static_cast<uint32_t>(yb - yt)};
    return true;
}

// The stencil bits Hw::stipple_bits of the box saved and set where the pattern has its bits (inverted: where not),
// cleared elsewhere; restore puts the saved ones back. The engine is idle: the CPU reaches the words in the tiles
bool stencil_pattern(CrimeDev* d, const Hw& h, const pipe::Rect& r, bool restore, bool inv) {
    gpu::Vec<uint8_t>& saved = d->stencil_saved;
    if (!restore && !saved.resize(size_t{r.w} * r.h)) return false;
    const uint32_t cols = h.zs.pitch / kTileW;
    for (uint32_t j = 0; j < r.h; ++j) {
        const uint32_t y = r.y + j, row = h.pattern[(h.lower ? h.rows - 1 - y : y) & 31];
        for (uint32_t i = 0; i < r.w; ++i) {
            const uint32_t x = r.x + i;
            uint8_t* p = tile_byte(d, h.zs.vram_off, cols, x, y);
            uint32_t w;
            __builtin_memcpy(&w, p, 4);
            uint8_t& s = saved[size_t{j} * r.w + i];
            const uint32_t v = restore ? s : ((row >> (31 - (x & 31)) & 1u) ^ inv) * 0xffu;
            if (!restore) s = static_cast<uint8_t>(w >> 24);
            w = (w & ~(h.stipple_bits << 24)) | (v & h.stipple_bits) << 24;
            __builtin_memcpy(p, &w, 4);
        }
    }
    return true;
}

bool draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    CrimeDev* d = dev_of(self);
    Hw h;
    bool failed;
    if (!d->re_ok || self->hw_lost) return pipe_decline(*self, "draw: rendering engine down");
    if (!prepare(d, st, h, failed)) return !failed;
    if (b.verts < 3) return true;
    if (h.sum && sum_saturates(b)) {
        if (sum_pass_free(h)) h.sum = false, h.sum_pass = true;
        else note(self, kSumNote);
    }
    if (h.stipple && shaded(h, b)) {
        if ((h.stipple_bits = stipple_bits(st, h))) h.stipple = false, h.stencil_stipple = true;
        else note(self, kShadedStippleNote), h.stipple_noted = true;
    }
    d->stencil_stipples_noted += h.stipple_noted;
    pipe::Rect box;
    bool inv = false;
    if (h.stencil_stipple && h.stipple_bits == 0xff) { // stencil EQUAL 0xff against the pattern, nothing written to it
        h.drawmode |= kDmStencil;
        h.stencilmode = 0xffu << 24 | 0xffu << 16 | static_cast<uint32_t>(PipeCompare::kEqual) << 12;
        h.stencilmask = 0;
    } else if (h.stencil_stipple) { // the pattern bit above the compared ones: set in the reference where s must be larger
        const pipe::Stencil& s = st.ds.front;
        const uint32_t bit = h.stipple_bits;
        uint32_t func = static_cast<uint32_t>(s.func), mask = s.mask | bit;
        inv = s.func == PipeCompare::kGreater || s.func == PipeCompare::kGreaterEqual;
        if (s.func == PipeCompare::kAlways) func = static_cast<uint32_t>(PipeCompare::kEqual), mask = bit;
        // REPLACE writes the reference within the write mask, which leaves the bit out
        const uint32_t ref = (s.ref & ~bit) | (inv ? 0u : bit);
        h.stencilmode = ref << 24 | mask << 16 | func << 12 | (h.stencilmode & 0xfffu);
    }
    if (h.stencil_stipple) {
        if (!batch_box(h, b, box)) return true;
        if (!re_wait_idle(d) || !stencil_pattern(d, h, box, false, inv)) return false;
        d->stencil_stipples_shared += h.stipple_bits != 0xff;
    }
    // the secondary colour pass: untextured, no depth or stencil writes; then the primary one added
    Hw hs = h;
    if (h.sum_pass) {
        hs.drawmode &= ~(kDmTexture | kDmDepthMask), hs.stencilmode &= ~0xfffu;
        h.drawmode |= kDmBlend;
        h.blendfunc = static_cast<uint32_t>(blend_eq(abi::PipeBlendEq::kAdd)) << 8 | static_cast<uint32_t>(blend_factor(PipeBlendFactor::kOne, true)) << 4 |
                      static_cast<uint32_t>(blend_factor(PipeBlendFactor::kOne, false));
    }
    bool ok = emit_state(d, h);
    for (uint32_t i = 0; ok && i + 3 <= b.verts;) {
        uint32_t end = i + 3;
        if (h.sum_pass) {
            end = sum_group(d, h, b, i);
            ok = sum_pass_state(d, hs);
            for (uint32_t k = i; ok && k < end; k += 3) {
                const Vtx s0 = vertex(h, b, k, true), s1 = vertex(h, b, k + 1, true), s2 = vertex(h, b, k + 2, true);
                ok = triangle(d, hs, s0, s1, s2);
            }
            ok = ok && sum_pass_state(d, h);
            d->sum_passes += (end - i) / 3, ++d->sum_groups;
        }
        for (uint32_t k = i; ok && k < end; k += 3) {
            const Vtx v0 = vertex(h, b, k), v1 = vertex(h, b, k + 1), v2 = vertex(h, b, k + 2);
            ok = triangle(d, h, v0, v1, v2);
        }
        i = end;
    }
    ++d->seq, ++d->draws;
    if (h.stencil_stipple) { // the GL stencil back, also after a failed draw
        ok = re_wait_idle(d) && ok;
        stencil_pattern(d, h, box, true, inv);
        ++d->stencil_stipples, d->stencil_stipple_px += uint64_t{box.w} * box.h;
    }
    return ok;
}

bool fixed_exact(FbDev* self, const pipe::State& st) {
    static const char* const kKept[] = {"GL_CLAMP with a linear filter", nullptr};
    return fixed_exact_by_notes(*self, [&] {
        Hw h;
        bool failed;
        prepare(dev_of(self), st, h, failed);
        self->fixed_batch_check |= h.sum || h.stipple;
    }, kKept);
}

bool fixed_batch_exact(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    Hw h;
    bool failed, on = false;
    fixed_exact_by_notes(*self, [&] { on = prepare(dev_of(self), st, h, failed); });
    if (on && h.sum && sum_saturates(b) && !sum_pass_free(h)) return pipe_decline(*self, kSumNote);
    return !on || !h.stipple || !shaded(h, b) || stipple_bits(st, h) || pipe_decline(*self, kShadedStippleNote);
}

// --- clears: colour with X mode fills, depth and stencil with the MTE ---
bool clear_color(CrimeDev* d, const ColorSurf& c, const pipe::Rect& r, uint32_t rgba, uint32_t mask) {
    if (!tlb_bind(d, 0, c) || !re_fifo(d, 10)) return false;
    put32(d, kPpBufModeDst, kBufTlbA | kBufMode32);
    put32(d, kPpClipMode, 0);
    put32(d, kPpWinOffsetDst, 0);
    put32(d, kPpColorMask, mask);
    put32(d, kPpLogicOp, 3);
    put32(d, kPpFgColor, rgba);
    put32(d, kPpDrawMode, kDmColorMask | kDmByteMask | kDmLogicOp), d->drawmode = ~0u;
    put32(d, kPpPrimitive, kPrimRect | kPrimTb);
    put64(d, kPpVertexX0 | kReStart, uint64_t{r.x << 16 | r.y} << 32 | ((r.x + r.w - 1) << 16 | (r.y + r.h - 1)));
    ++d->seq;
    return true;
}

// MTE clear of 32-bit words in TLB C, one command per 512 byte column (IRIX crime_clear_buffer); the MTE is not ordered
// with the pixel pipe, so the engine is idle before and after
bool clear_zs(CrimeDev* d, const ColorSurf& z, const pipe::Rect& r, uint32_t value, uint32_t bytemask) {
    if (!tlb_bind(d, 2, z) || !re_wait_idle(d) || !re_fifo(d, 4)) return false;
    put32(d, kMteFgValue, value);
    put32(d, kMteByteMask, bytemask);
    put32(d, kMteDstYStep, 1);
    put32(d, kMteMode, mte_depth(2) | mte_dst(2));
    for (uint32_t xb = r.x * 4, end = (r.x + r.w) * 4; xb < end;) {
        const uint32_t next = (xb / kTileW + 1) * kTileW < end ? (xb / kTileW + 1) * kTileW : end;
        if (!re_fifo(d, 2)) return false;
        put32(d, kMteDst0, xb << 16 | r.y);
        put32(d, kMteDst1 | kReStart, (next - 1) << 16 | (r.y + r.h - 1));
        xb = next;
    }
    if (!re_fifo(d, 1)) return false;
    put32(d, kMteFlush, 0);
    ++d->seq;
    return re_wait_idle(d);
}

// Depth and stencil through the pixel pipe: a rectangle that passes the depth test and replaces the stencil bits of smask
bool clear_zs_pipe(CrimeDev* d, const ColorSurf& z, const pipe::Rect& r, float depth, uint8_t stencil, bool write_depth, uint8_t smask) {
    Hw h;
    h.has_zs = true, h.zs = z;
    h.drawmode = kDmGl | kDmColorMask | kDmByteMask | kDmScissor | kDmDepthTest | (write_depth ? kDmDepthMask : 0u) | (smask ? kDmStencil : 0u);
    h.depthfunc = static_cast<uint32_t>(PipeCompare::kAlways) << 25 | 0xffffffu;
    h.stencilmode = uint32_t{stencil} << 24 | 0xffu << 16 | static_cast<uint32_t>(PipeCompare::kAlways) << 12 | 2u << 8 | 2u << 4 | 2u;
    h.stencilmask = smask;
    h.scissor = uint64_t{r.x} << 48 | uint64_t{r.y} << 32 | uint64_t{r.x + r.w} << 16 | (r.y + r.h);
    if (!emit_state(d, h)) return false;
    Vtx v[4] = {};
    for (uint32_t i = 0; i < 4; ++i) {
        v[i].fx = static_cast<int32_t>((i & 1 ? r.x + r.w + 1 : r.x - 1) * 64), v[i].fy = static_cast<int32_t>((i & 2 ? r.y + r.h + 1 : r.y - 1) * 64);
        v[i].z = static_cast<double>(z24_enc(depth)), v[i].winv = 1;
    }
    const bool ok = triangle(d, h, v[0], v[1], v[2]) && triangle(d, h, v[1], v[3], v[2]);
    ++d->seq;
    return ok;
}

bool pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& c) {
    CrimeDev* d = dev_of(self);
    if (!d->re_ok || self->hw_lost) return pipe_decline(*self, "clear: rendering engine down");
    const bool all = c.mask & abi::kPipeClearNoMasks;
    pipe::Rect r;
    if (const pipe::Surface& cs = st.color[0]; (c.mask & abi::kPipeClearColor) && st.ncolor && cs.valid()) {
        ColorSurf cc;
        if (!color_target(d, cs, cc)) return pipe_decline(*self, "clear: colour layout", static_cast<uint32_t>(cs.fmt));
        const uint32_t m = all ? 15u : st.blend[0].color_mask;
        const uint32_t mask = (m & 1 ? 0xff000000u : 0u) | (m & 2 ? 0xff0000u : 0u) | (m & 4 ? 0xff00u : 0u) | (m & 8 ? 0xffu : 0u);
        if (mask && fixed::clip_rect(st, cs.width, cs.height, r) && !clear_color(d, cc, r, rgba8(c.color), mask)) return pipe_decline(*self, "clear: colour");
    }
    if (const pipe::Surface& zs = st.zs; (c.mask & (abi::kPipeClearDepth | abi::kPipeClearStencil)) && zs.valid()) {
        ColorSurf z;
        if (!zs.driver_zs || !zs_surf(d, zs.fmt, zs.mem.vram, zs.width, zs.height, z)) return pipe_decline(*self, "clear: depth layout", zs.width);
        const bool depth = (c.mask & abi::kPipeClearDepth) && (all || st.ds.depth_write);
        const uint32_t smask = c.mask & abi::kPipeClearStencil ? (all ? 0xffu : st.ds.front.writemask) : 0u;
        // byteMask: one bit per byte, bit 3 of a nibble the stencil byte; a partial stencil mask takes the pixel pipe
        const uint32_t nib = (depth ? 7u : 0u) | (smask == 0xff ? 8u : 0u);
        const uint32_t value = z24_enc(c.depth) | uint32_t{c.stencil} << 24;
        if ((depth || smask) && fixed::clip_rect(st, zs.width, zs.height, r)) {
            const bool done = smask && smask != 0xff ? clear_zs_pipe(d, z, r, c.depth, c.stencil, depth, smask) : clear_zs(d, z, r, value, nib * 0x11111111u);
            if (!done) return pipe_decline(*self, "clear: depth");
        }
    }
    return true;
}

void pipe_caps(FbDev*, abi::PipeCaps& c) {
    auto bit = [](auto e) { return 1u << static_cast<uint32_t>(e); };
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed), c.features = abi::kPipeFeatHw;
    c.max_tex_size = kTexMax, c.max_fs_units = 1, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = gpu::fmath::bits(64.0f);
    c.env_ops = bit(PipeEnvOp::kReplace) | bit(PipeEnvOp::kModulate) | bit(PipeEnvOp::kInterpolate);
    c.blend_src = 0x7ff3; // the factors of blend_factor()
    c.blend_dst = 0x3fcf;
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd) | bit(abi::PipeBlendEq::kSubtract) | bit(abi::PipeBlendEq::kReverseSubtract) | bit(abi::PipeBlendEq::kMin) |
                  bit(abi::PipeBlendEq::kMax);
    c.stencil_ops = 0x3f;
    c.tex_wraps = bit(abi::PipeWrap::kRepeat) | bit(abi::PipeWrap::kClampToEdge);
    c.fixed_flags = abi::kPipeFixedLogicOp | abi::kPipeFixedColorMask | abi::kPipeFixedPolyStipple, c.target_align = 0;
}

uint32_t pipe_fmt_caps(FbDev*, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u;
    if (tex_fmt_ok(f)) c |= abi::kFmtCapFilter;
    if (f == PipeFmt::kR8G8B8A8Unorm) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    if (f == PipeFmt::kZ24UnormS8Uint) c |= abi::kFmtCapRender;
    return c;
}

} // namespace

void init_3d(CrimeDev* d) {
    FbDev& b = d->base;
    if (!d->re_ok) return;
    b.pipe_caps = pipe_caps, b.pipe_fmt_caps = pipe_fmt_caps;
    b.pipe_tex_size = pipe_tex_size, b.pipe_tex_align = pipe_tex_align, b.pipe_tex_write = pipe_tex_write, b.pipe_tex_read = pipe_tex_read;
    b.pipe_zs_size = pipe_zs_size, b.pipe_zs_align = pipe_zs_align, b.pipe_zs_words = pipe_zs_words;
    b.pipe_clear = pipe_clear, b.draw_tris = draw_tris, b.fixed_exact = fixed_exact, b.fixed_batch_exact = fixed_batch_exact, b.cpu_tex_view = cpu_tex_view, b.cpu_views_end = cpu_views_end;
    // 13.6 vertex coordinates (UNVERIFIED range: signed 13 integer bits)
    b.tnl_coord_min = -4095.0f, b.tnl_coord_max = 4095.0f;
}

} // namespace fb::crime
