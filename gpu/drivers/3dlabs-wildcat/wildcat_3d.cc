// 3Dlabs Wildcat II fixed-function 3D: triangles of the shared T&L layer through the GA microcode, clears, textures in
// texture memory and the caps, in the command stream form of the vendor ICD (mesa-remeber dri/wildcat2, GL3D-NOTES,
// GASTATE-NOTES, TEXTURE-NOTES)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Every command buffer starts like the ICD's: the GA context image, the rasteriser state image, the texture unit and the
// GA parameters, then primitives and the end words. The GA takes clip-space positions and does the divide and the
// viewport; the T&L layer's screen vertices go back to clip space for the viewport of the whole target.

#include "wildcat.h"
#include "wildcat_ga.h"
#include "drivers/3dlabs-wildcat/mmio.h"
#include "drivers/common/fixed_util.h"
#include "drivers/common/tnl.h"
#include "core/util/sw_fmt.h"
#include "abi/endian.h"

namespace fb::wildcat {

namespace pipe = gpu::pipe;
using abi::PipeFmt;
using fixed::note;

namespace {

namespace fm = gpu::fmath;

constexpr uint32_t kBlockOpen[] = {0x5b000002, 0x5a000000}, kBlockClose[] = {0x5a000001, 0x5b000001};
constexpr uint32_t kGaCtxLoad = 0x48000000, kGaEnd = 0x61c00000, kBeginTriangles = 0x6201433a;
constexpr uint32_t kAttrColor = 0x30004801, kAttrTex2 = 0x30002002, kAttrTex4 = 0x30002004;
constexpr uint32_t kVtxXyzw = 0x74000600; // routine of plain and textured triangles, layout xyzw (wc2_vtxhdr[0], [4])
constexpr uint32_t kVtxMax = 256; // the ICD's default, the limit is 504
constexpr uint32_t kG1Always = 0x00201000, kG1Scissor = 1u << 20, kG1AlphaTest = 1u << 23, kG1Stencil = 1u << 24,
                   kG1Depth = 1u << 25, kG1Blend = 3u << 26, kG1Texture = 1u << 17;
constexpr uint32_t kG3DepthWrite = 1u << 31, kG3_7Image = 0x00f00000;
constexpr uint32_t kG4_9NoAlpha = 0x80000000;
constexpr uint32_t kTexLevels = 16;
constexpr uint32_t kMaxTex = 2048; // the cap below the bank limit (inf: g2[0] has 4 bit log2 sizes)
constexpr float kDepthScale = 4294967040.0f; // 0xffffff00: Z in bits 8..31 of the depth word
constexpr uint32_t kTexPage = 2048;

// The 32 bit word of a float
uint32_t fu(float f) { return fm::bits(f); }

// Words through the FIFO, in runs
struct Out {
    Dev& d;
    uint32_t buf[256];
    uint32_t n = 0;
    bool ok = true;
    explicit Out(Dev& dev) : d(dev) {}
    void put(uint32_t w) {
        buf[n++] = w;
        if (n == 256) flush();
    }
    template <size_t N> void put(const uint32_t (&w)[N]) {
        for (uint32_t v : w) put(v);
    }
    bool flush() {
        ok = ok && (!n || fifo_write(d, buf, n));
        n = 0;
        return ok;
    }
};

// GL compare functions are the pipe's order from NEVER
uint32_t cmp(abi::PipeCompare c) { return static_cast<uint32_t>(c) & 7u; }

// Stencil operations KEEP .. INVERT (probe stencilfuncs); the wrapping ones saturate
uint32_t stencil_op(const Dev& d, abi::PipeStencilOp op) {
    using Op = abi::PipeStencilOp;
    if (op == Op::kIncrWrap) return note(&d.base, "stencil operation"), 3u;
    if (op == Op::kDecrWrap) return note(&d.base, "stencil operation"), 4u;
    return static_cast<uint32_t>(op);
}

// g3[10]: blend factors in the pipe's order up to SRC_ALPHA_SATURATE, equations ADD .. MAX at bits 20 and 28
uint32_t blend_word(const Dev& d, const pipe::Blend& b) {
    using F = abi::PipeBlendFactor;
    auto factor = [&](F f, bool dst) -> uint32_t {
        const auto i = static_cast<uint32_t>(f);
        if (i > static_cast<uint32_t>(F::kSrcAlphaSaturate) || (dst && f == F::kSrcAlphaSaturate))
            return note(&d.base, "blend factor"), 1u;
        return i;
    };
    uint32_t srgb = factor(b.src_rgb, false), drgb = factor(b.dst_rgb, true), sa = factor(b.src_a, false), da = factor(b.dst_a, true);
    uint32_t eq = static_cast<uint32_t>(b.eq_rgb), eqa = static_cast<uint32_t>(b.eq_a);
    // separate equations are not checked on the board (FEATURES-NOTES 2): one for both
    if (eq != eqa) note(&d.base, "separate blend equations"), eqa = eq;
    if (eq >= 3) srgb = drgb = 1;
    if (eqa >= 3) sa = da = 1;
    if (sa == static_cast<uint32_t>(F::kSrcAlphaSaturate)) sa = 1;
    if (d.hw.fb96) {
        // 8880 pixels: destination alpha is one
        auto one = [](uint32_t& f) {
            if (f == static_cast<uint32_t>(F::kDstAlpha)) f = 1;
            else if (f == static_cast<uint32_t>(F::kOneMinusDstAlpha)) f = 0;
        };
        one(srgb), one(drgb), one(sa), one(da);
    }
    return eqa << 28 | eq << 20 | srgb | sa << 4 | drgb << 8 | da << 12;
}

// g3[0] of unit 0: RGB modes replace 1, modulate 2, decal 3, blend 4; alpha modes replace 8, modulate 0x10, blend
// 0x20. The vendor's table by base format and glTexEnv (TEXTURE-NOTES 5) is made of these; 0: none of its entries.
uint32_t env_word(const abi::PipeTexEnv& e, uint32_t& flags) {
    using Op = abi::PipeEnvOp;
    using Src = abi::PipeEnvSrc;
    using Opd = abi::PipeEnvOperand;
    auto src = [](uint32_t s) { return static_cast<Src>(s); };
    auto prev = [&](uint32_t s) { return src(s) == Src::kPrevious || src(s) == Src::kPrimary; };
    auto tex = [&](uint32_t s) { return src(s) == Src::kTexture || src(s) == Src::kTexture0; };
    if (e.shift_rgb || e.shift_a) return 0;
    const auto orgb = static_cast<Op>(e.op_rgb), oa = static_cast<Op>(e.op_a);
    const bool col0 = e.operand_rgb[0] == static_cast<uint32_t>(Opd::kColor), col1 = e.operand_rgb[1] == static_cast<uint32_t>(Opd::kColor);
    uint32_t rgb = 0xff, a = 0xff;
    if (orgb == Op::kReplace && tex(e.src_rgb[0]) && col0) rgb = 1;
    else if (orgb == Op::kReplace && prev(e.src_rgb[0]) && col0) rgb = 0;
    else if (orgb == Op::kModulate && col0 && col1 && ((tex(e.src_rgb[0]) && prev(e.src_rgb[1])) || (prev(e.src_rgb[0]) && tex(e.src_rgb[1])))) rgb = 2;
    else if (orgb == Op::kInterpolate && tex(e.src_rgb[0]) && prev(e.src_rgb[1]) && tex(e.src_rgb[2]) && col0 && col1 &&
             e.operand_rgb[2] == static_cast<uint32_t>(Opd::kAlpha))
        rgb = 3;
    else if (orgb == Op::kInterpolate && src(e.src_rgb[0]) == Src::kConstant && prev(e.src_rgb[1]) && tex(e.src_rgb[2]) && col0 &&
             col1 && e.operand_rgb[2] == static_cast<uint32_t>(Opd::kColor))
        rgb = 4;
    const bool a0 = e.operand_a[0] == static_cast<uint32_t>(Opd::kAlpha), a1 = e.operand_a[1] == static_cast<uint32_t>(Opd::kAlpha);
    if (oa == Op::kReplace && tex(e.src_a[0]) && a0) a = 8;
    else if (oa == Op::kReplace && prev(e.src_a[0]) && a0) a = 0;
    else if (oa == Op::kModulate && a0 && a1 && ((tex(e.src_a[0]) && prev(e.src_a[1])) || (prev(e.src_a[0]) && tex(e.src_a[1])))) a = 0x10;
    else if (oa == Op::kInterpolate && src(e.src_a[0]) == Src::kConstant && prev(e.src_a[1]) && tex(e.src_a[2]) && a0 && a1 &&
             e.operand_a[2] == static_cast<uint32_t>(Opd::kAlpha))
        a = 0x20;
    // the combinations of the vendor table
    static constexpr uint8_t kKnown[] = {0x12, 0x09, 0x14, 0x03, 0x02, 0x01, 0x04, 0x10, 0x08, 0x24};
    if (rgb == 0xff || a == 0xff) return 0;
    const uint32_t w = rgb | a;
    for (uint8_t k : kKnown)
        if (k == w) {
            // REPLACE without the vertex colour: RGB and RGBA bases (gastate.py flags)
            flags |= w == 0x01 ? 0x10000u : w == 0x09 ? 0x20000u : 0u;
            return w;
        }
    return 0;
}

uint32_t wrap_code(const Dev& d, abi::PipeWrap w) {
    using W = abi::PipeWrap;
    switch (w) {
    case W::kRepeat: return 0;
    case W::kClamp: return 1;
    case W::kClampToEdge: return 2;
    case W::kClampToBorder: return 3;
    default: return note(&d.base, "mirrored texture wrap"), 0;
    }
}

// s5.10 level of detail, saturated to +-31
uint32_t lod_word(float v) { return static_cast<uint32_t>(fm::iround(fm::clamp(v, -31.0f, 31.0f) * 1024.0f)) & 0xffffu; }

uint32_t abgr(const float* c) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < 4; ++i) v |= fixed::unorm8(c[i]) << (8 * i);
    return v;
}

// Texture memory as the GPU-only heap: bank 0 below the middle, bank 1 above it. gpu-srv splits its heap at 4 GiB, so
// with the middle there no allocation crosses a bank.
constexpr uint64_t kFourGiB = uint64_t{1} << 32;
uint64_t bank_half(const Dev& d) { return d.hw.cfg.memsize / 2; }
bool tex_addr(const Dev& d, uint64_t off, uint32_t& addr) {
    const uint64_t start = d.base.high_start, mid = start + bank_half(d);
    if (off < start || off >= d.base.high_end) return false;
    addr = off < mid ? static_cast<uint32_t>((off - start) / 4) : 0x80000000u | static_cast<uint32_t>((off - mid) / 4);
    return true;
}

// 2 KiB pages of a 2D level with 32 bit texels: 16x32 tiles (TEXTURE-NOTES 4)
uint64_t level_bytes(bool one_d, uint32_t w, uint32_t h) {
    return (one_d ? uint64_t{(w + 511) / 512} : uint64_t{(w + 15) / 16} * ((h + 31) / 32)) * kTexPage;
}
uint32_t mip(uint32_t v, uint32_t l) { return v >> l ? v >> l : 1u; }
uint64_t level_offset(const pipe::Texture& t, uint32_t level) {
    uint64_t o = 0;
    for (uint32_t l = 0; l < level; ++l) o += level_bytes(t.target == abi::PipeTexTarget::k1D, mip(t.width, l), mip(t.height, l));
    return o;
}

bool tex_fmt_ok(PipeFmt f) {
    switch (f) {
    case PipeFmt::kB8G8R8A8Unorm: case PipeFmt::kR8G8B8A8Unorm: case PipeFmt::kB5G6R5Unorm: case PipeFmt::kB4G4R4A4Unorm:
    case PipeFmt::kB5G5R5A1Unorm: case PipeFmt::kR8Unorm: case PipeFmt::kR8G8Unorm: case PipeFmt::kB8G8R8Unorm:
    case PipeFmt::kB2G3R3Unorm:
        return true;
    default:
        return false;
    }
}

// Texels of the format to float RGBA and back
void unpack(PipeFmt f, const uint8_t* p, float o[4]) {
    using namespace gpu::sw;
    switch (f) {
#define WC_FMT(F) case PipeFmt::F: Px<PipeFmt::F>::unpack(p, o); return;
    WC_FMT(kB8G8R8A8Unorm) WC_FMT(kR8G8B8A8Unorm) WC_FMT(kB5G6R5Unorm) WC_FMT(kB4G4R4A4Unorm) WC_FMT(kB5G5R5A1Unorm)
    WC_FMT(kR8Unorm) WC_FMT(kR8G8Unorm) WC_FMT(kB8G8R8Unorm) WC_FMT(kB2G3R3Unorm)
#undef WC_FMT
    default: o[0] = o[1] = o[2] = 0, o[3] = 1;
    }
}
void pack(PipeFmt f, const float c[4], uint8_t* p) {
    using namespace gpu::sw;
    switch (f) {
#define WC_FMT(F) case PipeFmt::F: Px<PipeFmt::F>::pack(c, p); return;
    WC_FMT(kB8G8R8A8Unorm) WC_FMT(kR8G8B8A8Unorm) WC_FMT(kB5G6R5Unorm) WC_FMT(kB4G4R4A4Unorm) WC_FMT(kB5G5R5A1Unorm)
    WC_FMT(kR8Unorm) WC_FMT(kR8G8Unorm) WC_FMT(kB8G8R8Unorm) WC_FMT(kB2G3R3Unorm)
#undef WC_FMT
    default: break;
    }
}

// RGBA8 texture word of a texel through the swizzle, R in bits 0..7
uint32_t texel_word(const float c[4], const uint8_t* swz) {
    uint32_t w = 0;
    for (uint32_t i = 0; i < 4; ++i) {
        const uint8_t s = swz[i];
        const float v = s <= abi::kPipeSwzA ? c[s - abi::kPipeSwzR] : s == abi::kPipeSwz1 ? 1.0f : 0.0f;
        w |= fixed::unorm8(v) << (8 * i);
    }
    return w;
}
// The texel back from a word stored through the swizzle; channels the swizzle dropped read 0, alpha 1
void word_texel(uint32_t w, const uint8_t* swz, float c[4]) {
    c[0] = c[1] = c[2] = 0, c[3] = 1;
    for (int i = 3; i >= 0; --i)
        if (swz[i] >= abi::kPipeSwzR && swz[i] <= abi::kPipeSwzA) c[swz[i] - abi::kPipeSwzR] = gpu::sw::un8(w >> (8 * i));
}

TexRec* tex_rec(Dev& d, uint64_t off) {
    for (TexRec& r : d.texs)
        if (r.off == off) return &r;
    return nullptr;
}

// Records of textures in [off, off + bytes) dropped: their memory is new
void tex_forget(Dev& d, uint64_t off, uint64_t bytes) {
    for (size_t i = 0; i < d.texs.size();) {
        if (d.texs[i].off < off + bytes && off < d.texs[i].off + d.texs[i].bytes) d.texs[i] = d.texs[d.texs.size() - 1], d.texs.pop();
        else ++i;
    }
}

// Depth window words: Z in bits 8..31, stencil in bits 0..7; kZ24UnormS8Uint has them the other way round
uint32_t zs_from_card(uint32_t v) { return v >> 8 | v << 24; }
uint32_t zs_to_card(uint32_t v) { return v << 8 | v >> 24; }

// Rows of the depth buffer through the aperture
bool zs_rows(Dev& d, const pipe::Texture& t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    if (t.fmt != PipeFmt::kZ24UnormS8Uint || t.mem.vram != 2 * uint64_t{d.window} || x + w > d.layout.width || y + h > d.layout.height)
        return false;
    if (d.ucode && !wait_idle(d)) return false;
    cpu_refresh(d);
    const uint64_t pitch = uint64_t{d.layout.pitch} * 4;
    for (uint32_t j = 0; j < h; ++j) {
        auto* row = reinterpret_cast<volatile uint32_t*>(d.vram + t.mem.vram + (y + j) * pitch) + x;
        for (uint32_t i = 0; i < w; ++i) {
            uint8_t* p = data + (size_t{j} * w + i) * 4;
            if (write) row[i] = zs_to_card(abi::rd_le32(p));
            else abi::wr_le32(p, zs_from_card(row[i]));
        }
    }
    return true;
}

} // namespace

// After 3D, before other FIFO work: the end words of the ICD's command buffer
bool end_3d(Dev& d) {
    if (!d.open3d) return true;
    d.open3d = false;
    const uint32_t w[] = {kBlock | 6, kBlockOpen[0], kBlockOpen[1], 0x63800000, 0, kBlockClose[0], kBlockClose[1]};
    return fifo_write(d, w, 7);
}

namespace {

// --- State ---

// Screen of a colour surface, false when it is not a screen window of the layout
bool target_screen(const Dev& d, const pipe::Surface& s, uint32_t& screen) {
    if (!d.window || s.pitch != d.layout.pitch * 4 || s.mem.vram % d.window || s.mem.vram / d.window > 1 || s.tiling || s.samples > 1)
        return false;
    screen = static_cast<uint32_t>(s.mem.vram / d.window);
    return s.width <= d.layout.width && s.height <= d.layout.height;
}

bool depth_ok(const Dev& d, const pipe::Surface& s) {
    return d.window && s.fmt == PipeFmt::kZ24UnormS8Uint && s.mem.vram == 2 * uint64_t{d.window} && s.width <= d.layout.width &&
           s.height <= d.layout.height && s.samples == 1;
}

// g4[9] for drawing into screen t: the ICD writes "back" with the other screen displayed; drawing into the displayed
// screen writes "front" as the 2D context does
uint32_t target_select(const Dev& d, uint32_t t) {
    const uint32_t shown = d.displayed == 1 ? 1u : 0u;
    return 0x02000000u | shown << 24 | (t == shown ? 0x104u : 0x208u) | (d.hw.fb96 ? kG4_9NoAlpha : 0u);
}

// Target, viewport and scissor of a w x h target in screen t: the drawable is the screen from its top left corner
void target_regs(const Dev& d, uint32_t t, uint32_t w, uint32_t h, const pipe::Rect& clip, State3d& s) {
    s.g4[0] = (h - 1) << 16, s.g4[1] = 1, s.g4[2] = 0, s.g4[3] = (h - 1) << 16 | (w - 1), s.g4[8] = 0x00030000;
    s.g4[9] = target_select(d, t);
    s.g1[1] = static_cast<uint32_t>(static_cast<int32_t>(-130.5f * 2048.0f));
    s.g1[2] = s.g1[1];
    // the scissor in GL window coordinates from the bottom, maximum inclusive; always on for the clip rectangle
    s.g1[0] |= kG1Scissor;
    s.g3[3] = (h - clip.y - clip.h) << 16 | clip.x;
    s.g3[4] = (h - clip.y - 1) << 16 | (clip.x + clip.w - 1);
    s.vp[0] = fu(static_cast<float>(w) * 0.5f), s.vp[1] = fu(static_cast<float>(w) * 0.5f + 4226.0f);
    s.vp[2] = fu(static_cast<float>(h) * 0.5f), s.vp[3] = fu(static_cast<float>(h) * 0.5f + 4226.0f);
    s.vp[4] = fu(0.5f * kDepthScale), s.vp[5] = fu(0.5f * kDepthScale);
}

uint32_t bit_reverse(uint32_t v) {
    v = (v >> 1 & 0x55555555u) | (v & 0x55555555u) << 1, v = (v >> 2 & 0x33333333u) | (v & 0x33333333u) << 2;
    v = (v >> 4 & 0x0f0f0f0fu) | (v & 0x0f0f0f0fu) << 4;
    return __builtin_bswap32(v);
}

// Pattern rows by GL row k from the bottom of the screen (H rows), bit x = pixel x, for a target of th rows
void stipple(const pipe::State& st, uint32_t H, uint32_t th, uint32_t* rows) {
    const pipe::CoordRows cr = pipe::coord_rows(st.rs.flags, st.rs.coord_row, th);
    for (uint32_t k = 0; k < 32; ++k) {
        const float y = static_cast<float>(H) - static_cast<float>(k) - 0.5f; // centre of the screen row of GL row k
        rows[k] = bit_reverse(st.rs.poly_stipple[static_cast<uint32_t>(fm::ifloor(cr.scale * y + cr.offset)) & 31u]);
    }
}

// The texture of unit 0 in texture memory, its bind words, false: not drawable
bool tex_state(Dev& d, const pipe::State& st, State3d& s, uint32_t& f) {
    const pipe::TexBinding& b = st.tex[1][0];
    const pipe::Texture& t = b.tex;
    const pipe::Sampler& sp = b.samp;
    uint32_t addr = 0;
    TexRec* r = tex_rec(d, t.mem.vram);
    if (!t.driver_layout || (t.target != abi::PipeTexTarget::k2D && t.target != abi::PipeTexTarget::k1D) || !r ||
        !tex_addr(d, t.mem.vram, addr) || t.base_level >= t.levels || t.base_level >= kTexLevels)
        return note(&d.base, "texture of this kind"), false;
    if (__builtin_memcmp(r->swz, t.swizzle, 4) && !tex_reswizzle(d, t, *r)) return note(&d.base, "texture swizzle change"), false;
    const uint32_t env = env_word(st.ff->unit[0].env, f);
    if (!env) return note(&d.base, "texture environment"), false;
    const bool mipf = sp.mip != abi::PipeMipFilter::kNone;
    const uint32_t base = t.base_level;
    uint32_t last = base;
    if (mipf) last = t.max_level < t.levels - 1 ? t.max_level : t.levels - 1;
    if (last >= kTexLevels) last = kTexLevels - 1;
    if (last < base) last = base;
    uint32_t minf = sp.min == abi::PipeFilter::kLinear ? 0x100u : 0u;
    if (mipf) minf = 0x400u | (sp.min == abi::PipeFilter::kLinear ? 0x100u : 0u) | (sp.mip == abi::PipeMipFilter::kLinear ? 0x200u : 0u);
    const bool one_d = t.target == abi::PipeTexTarget::k1D;
    const uint32_t dims = one_d ? 0u : 0x1000u;
    s.g2[0] = fixed::log2_floor(t.width) | (one_d ? 0u : fixed::log2_floor(t.height) << 4) | wrap_code(d, sp.wrap[0]) << 16 |
              wrap_code(d, sp.wrap[1]) << 19;
    // the border as a texel of the format, through the swizzle of the stored texels
    float bc[4];
    pipe::fmt_border(t.fmt, sp.border, bc);
    s.g2[1] = texel_word(bc, t.swizzle);
    // absolute levels: the sampler's range from the base level
    const float fb = static_cast<float>(base);
    s.g2[2] = sp.min_lod > sp.max_lod ? 0x7c008400u : lod_word(fb + sp.max_lod) << 16 | lod_word(fb + sp.min_lod);
    const float bias = fm::clamp(sp.lod_bias, -127.0f / 16, 127.0f / 16);
    s.g2[3] = base | last << 4 | minf | (sp.mag == abi::PipeFilter::kLinear ? 0x800u : 0u) | dims |
              (static_cast<uint32_t>(fm::iround(bias * 16.0f)) & 0xffu) << 16 | 0x20000000u;
    s.tex_levels = 0;
    for (uint32_t k = base; k <= last; ++k) s.tex_levels |= 1u << k, s.tex_addr[k] = addr + static_cast<uint32_t>(level_offset(t, k) / 4);
    s.g1[0] |= kG1Texture;
    s.g3[0] = env, s.g3[1] = abgr(st.ff->unit[0].env.constant);
    s.tex = true;
    f |= 0x100;
    // 0x0d8 bits 4..6: wrap S, T, R REPEAT
    s.sel0d8 = (sp.wrap[0] == abi::PipeWrap::kRepeat ? 0x10u : 0u) | (sp.wrap[1] == abi::PipeWrap::kRepeat ? 0x20u : 0u) |
               (sp.wrap[2] == abi::PipeWrap::kRepeat ? 0x40u : 0u);
    return true;
}

// The ICD's state for the draw (wc2_compute without what the T&L layer does: culling, offset, flat shading, lighting)
bool compute(Dev& d, const pipe::State& st, const pipe::Rect& clip, uint32_t t, uint32_t th, const tnl::Batch& bt, State3d& s,
             bool& textured) {
    const uint32_t w = d.layout.width, h = d.layout.height;
    const pipe::Blend& b = st.blend[0];
    const pipe::Fixed& ff = *st.ff;
    const bool zs = st.zs.valid(), alpha_buf = !d.hw.fb96;
    const bool depth = zs && st.ds.depth_test, stencil = zs && st.ds.stencil;
    const bool alpha = ff.alpha_func != abi::PipeCompare::kAlways, logic = b.logic;
    s = State3d{};
    s.g1[0] = kG1Always;
    target_regs(d, t, w, h, clip, s);
    if (alpha) s.g1[0] |= kG1AlphaTest;
    if (stencil) s.g1[0] |= kG1Stencil;
    if (depth) s.g1[0] |= kG1Depth;
    if (b.enable && !logic) s.g1[0] |= kG1Blend;
    s.g1[3] = 0, s.g1[4] = 0, s.g1[5] = 0x0000ffff;
    if (bt.fill && (st.rs.flags & abi::kPipeRsPolyStipple)) {
        stipple(st, h, th, s.stipple);
        bool ones = true;
        for (uint32_t r : s.stipple) ones &= r == ~0u;
        if (!ones) s.g1[7] |= 0x400ffc00u;
    }
    s.g1[18] = 0x00800000;
    if (alpha) s.g3[7] |= (static_cast<uint32_t>(fm::clamp(ff.alpha_ref, 0.0f, 1.0f) * 255.0f) & 0xffu) | cmp(ff.alpha_func) << 8;
    if (depth && st.ds.depth_func != abi::PipeCompare::kNever) s.g3[7] |= cmp(st.ds.depth_func) << 16;
    // the ICD sets the write with the test off too: g1[0] enables depth
    if (zs && st.ds.depth_write) s.g3[7] |= kG3DepthWrite;
    if (zs) s.g3[9] = uint32_t{st.ds.front.writemask} << 8;
    if (stencil) {
        const pipe::Stencil &fr = st.ds.front, &bk = st.ds.back;
        if (fr.func != bk.func || fr.fail != bk.fail || fr.zfail != bk.zfail || fr.zpass != bk.zpass || fr.ref != bk.ref ||
            fr.mask != bk.mask || fr.writemask != bk.writemask)
            note(&d.base, "two-sided stencil");
        s.g3[8] = fr.ref | uint32_t{fr.mask} << 8 | stencil_op(d, fr.fail) << 16 | stencil_op(d, fr.zfail) << 19 |
                  stencil_op(d, fr.zpass) << 22 | cmp(fr.func) << 25;
    }
    if (b.enable && !logic) s.g3[10] = blend_word(d, b);
    s.g3[11] = abgr(st.blend_color);
    s.g3[14] = logic ? static_cast<uint32_t>(b.logic_op) * 0x11u << 16 : 0x00330000u;
    for (uint32_t i = 0; i < 4; ++i)
        if (b.color_mask >> i & 1u) s.g3[15] |= 0xffu << (8 * i);
    if (!alpha_buf) s.g3[15] |= 0xff000000u;
    s.g3[16] = 0x00ff0000;
    if (ff.fog != abi::PipeFog::kOff) note(&d.base, "fog");
    uint32_t f = 0;
    uint32_t units = 0;
    for (uint32_t u = 0; u < abi::kPipeFixedUnits; ++u)
        if ((ff.unit[u].flags & abi::kPipeEnvEnable) && st.tex[1][u].bound()) units |= 1u << u;
    textured = bt.units && (units & 1u);
    if (units >> 1) note(&d.base, "another texture unit");
    if (textured && !tex_state(d, st, s, f)) textured = false;

    // routine selectors (gastate.py, wc2_compute) of filled, unlit, unculled, unfogged polygons
    if (alpha || (b.color_mask & 8u && alpha_buf) || (b.enable && !logic)) f |= 1;
    if (depth && st.ds.depth_func != abi::PipeCompare::kNever && (st.ds.depth_write || st.ds.depth_func != abi::PipeCompare::kAlways))
        f |= 2;
    uint32_t route = (f & 2) << 10 | 0x20000300;
    const bool vcolor = !(f & 0x20000) && (!(f & 0x10000) || f & 1);
    if (vcolor) route |= f & 1 ? 0xc000 : 0x4000;
    if (f & 0x100) route |= s.g2[3] & 0x1000u ? 0x60000u : 0x50000u;
    for (uint32_t i = 0; i < 4; ++i) s.route[i] = route | 2;
    s.route[4] = route;
    s.sel0e0[0] = s.sel0e0[1] = 0xb0;
    static constexpr uint8_t kSel0f0[8] = {0x90, 0x91, 0x96, 0x96, 0x92, 0x93, 0x96, 0x96};
    s.sel0f0[0] = s.sel0f0[1] = kSel0f0[(vcolor ? 1u : 0u) | (f & 0x100 ? 4u : 0u)];
    // counter-clockwise fronts, no culling
    s.sel128 = 0;
    s.sel110[0] = 0xb8, s.sel110[1] = 0xb9, s.sel110[2] = 0xb9;
    s.sel168 = f & 0x100 ? 0xae : 0xac;
    s.sel130[0] = s.sel130[1] = s.sel168 == 0xae ? 0x89 : 0x88;
    s.sel198 = f & 0x100 ? 0xa0 : 0;
    s.sel100 = 0xc0;
    s.offset = 0, s.point = fu(0.5f);
    for (uint32_t i = 0; i < 3; ++i) s.amb150[i] = s.amb170[i] = fu(0.2f);
    return true;
}

// The rasteriser state image (the ICD's 0040002c block), the stipple pattern
void emit_image(Out& o, const State3d& s) {
    static constexpr uint8_t g1i[] = {0, 1, 2, 3, 4, 5, 6, 7, 13, 14, 18};
    static constexpr uint8_t g3i[] = {0, 1, 2, 3, 4, 7, 8, 9, 10, 11, 14, 15, 16};
    static constexpr uint8_t g4i[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 19};
    o.put(kBlock | 0x2c), o.put(kBlockOpen), o.put(0x54ff00ff), o.put(0x610460ff);
    for (uint8_t i : g1i) o.put(s.g1[i]);
    o.put(0x6301cf9f);
    // the ICD's images carry g3[7] bits 20..23 unless an alpha or depth function is set
    for (uint8_t i : g3i) o.put(s.g3[i] | (i == 7 && !(s.g3[7] & 0x000fffffu) ? kG3_7Image : 0u));
    o.put(0x64080bff);
    for (uint8_t i : g4i) o.put(s.g4[i]);
    o.put(kBlockClose);
    if (s.g1[7] & 0x40000000u) {
        o.put(kBlock | 0x25), o.put(kBlockOpen), o.put(0x67000000);
        for (uint32_t r : s.stipple) o.put(r);
        o.put(kBlockClose);
    }
}

// The bind stream of the W2K ICD (TEXTURE-NOTES 9): level addresses into g2[3 + k], then g2[0], g2[1], g2[2], g2[23]
void emit_tex(Out& o, const State3d& s) {
    if (!s.tex) return;
    const uint32_t n = static_cast<uint32_t>(__builtin_popcount(s.tex_levels));
    o.put(kBlock | (1 + 1 + n + 1 + 5)), o.put(0x54010001), o.put(0x62000000 | s.tex_levels << 3);
    for (uint32_t k = 0; k < kTexLevels; ++k)
        if (s.tex_levels >> k & 1u) o.put(s.tex_addr[k]);
    o.put(0x54ff00ff), o.put(0x62800007);
    for (uint32_t k = 0; k < 4; ++k) o.put(s.g2[k]);
}

// The GA parameter set of the ICD's first buffer and the identity matrices of clip-space vertices
void emit_ga(Out& o, const State3d& s) {
    auto put_n = [&](uint32_t h, const uint32_t* v, uint32_t n) {
        o.put(h);
        for (uint32_t i = 0; i < n; ++i) o.put(v[i]);
    };
    put_n(0x10808006, s.vp, 6);
    o.put(0x1c010001), o.put(s.sel100), o.put(0x1c012801), o.put(s.sel128);
    put_n(0x1c811003, s.sel110, 3);
    put_n(0x1c815003, s.amb150, 3);
    put_n(0x1c817003, s.amb170, 3);
    o.put(0x1c01d001), o.put(s.offset);
    o.put(0x1c41c002), o.put(0), o.put(s.g1[7]);
    o.put(0x1c421002), o.put(s.point), o.put(0x0000000c);
    const uint32_t sel370[4] = {};
    put_n(0x10837004, sel370, 4);
    o.put(0x1c019801), o.put(s.sel198);
    put_n(0x1080b005, s.route, 5);
    o.put(0x1c016801), o.put(s.sel168);
    put_n(0x1c40e002, s.sel0e0, 2);
    put_n(0x1c40f002, s.sel0f0, 2);
    o.put(0x1c019001), o.put(0);
    put_n(0x1c413002, s.sel130, 2);
    o.put(0x1c00d801), o.put(s.sel0d8);
    static constexpr uint32_t kIdentity[16] = {0x3f800000, 0, 0, 0, 0, 0x3f800000, 0, 0, 0, 0, 0x3f800000, 0, 0, 0, 0, 0x3f800000};
    put_n(0x1d000010, kIdentity, 16);
    put_n(0x1d02f010, kIdentity, 16);
}

// The state for the next primitives: a whole prologue after other work, the changed part otherwise
void emit_state(Dev& d, Out& o, const State3d& s) {
    if (!d.open3d) {
        o.put(kGaCtxLoad);
        for (uint32_t i = 0; i < kGaCtxWords; ++i) {
            bool one = false;
            for (uint32_t k : kGaCtxW2kOne) one |= d.ucode_words == kUcodeW2k0505 && k == i;
            o.put(one ? 0x3f800000u : kGaCtxXp[i]);
        }
        emit_image(o, s);
        o.put(0x51000000), o.put(0);
        emit_tex(o, s);
        emit_ga(o, s);
        d.open3d = true;
    } else if (__builtin_memcmp(&s, &d.last3d, sizeof(s))) {
        emit_image(o, s);
        emit_tex(o, s);
        emit_ga(o, s);
    } else {
        return;
    }
    d.last3d = s;
}

bool open_3d(Dev& d) {
    if (!d.ucode || !d.ga || d.displayed < 0) return false;
    // the 2D bracket is closed by the image's own brackets; the 2D context is reloaded after 3D
    d.open2d = false;
    return true;
}

// --- Draws ---

bool draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    Dev& d = dev_of(self);
    const pipe::Surface none{}, &color = st.ncolor ? st.color[0] : none;
    uint32_t t = 0;
    if (!color.valid() || !target_screen(d, color, t)) return pipe_decline(*self, "draw: colour buffer not a screen");
    if (color.fmt != PipeFmt::kB8G8R8A8Unorm) return pipe_decline(*self, "draw: colour format", static_cast<uint32_t>(color.fmt));
    if (st.zs.valid() && !depth_ok(d, st.zs)) return pipe_decline(*self, "draw: depth buffer not the layout's");
    if (!open_3d(d)) return pipe_decline(*self, "draw: no GA microcode");
    const uint32_t w = d.layout.width, h = d.layout.height;
    pipe::Rect clip;
    if (!fixed::clip_rect(st, color.width, color.height, clip) || !b.verts) return true;
    State3d s;
    bool textured = false;
    if (!compute(d, st, clip, t, color.height, b, s, textured)) return false;
    Out o(d);
    emit_state(d, o, s);
    o.put(kBeginTriangles);
    const float sx = 2.0f / static_cast<float>(w), sy = 2.0f / static_cast<float>(h);
    const bool spec = pipe::color_sum(*st.ff);
    if (spec) note(self, "secondary colour after texturing");
    // colour and texture coordinates are current attributes; vertices without a change share one packet
    uint32_t color_w = 0, tc[4] = {};
    bool color_valid = false, tc_valid = false;
    auto attrs = [&](uint32_t i, uint32_t& c, uint32_t* q) {
        const tnl::Vertex& v = b.vertex(i);
        const uint32_t argb = spec ? tnl::color_with_spec(v) : v.argb;
        c = (argb & 0xff00ff00u) | (argb >> 16 & 0xffu) | (argb & 0xffu) << 16; // ABGR
        if (!textured) return;
        const float* tx = b.tex(i, 0);
        for (uint32_t k = 0; k < 4; ++k) q[k] = fu(tx[k]);
    };
    for (uint32_t i = 0; i < b.verts && o.ok;) {
        uint32_t c, q[4] = {};
        attrs(i, c, q);
        if (textured && (!tc_valid || __builtin_memcmp(q, tc, sizeof(tc)))) {
            const bool proj = q[3] != fu(1.0f);
            o.put(proj ? kAttrTex4 : kAttrTex2), o.put(q[0]), o.put(q[1]);
            if (proj) o.put(q[2]), o.put(q[3]);
            __builtin_memcpy(tc, q, sizeof(tc)), tc_valid = true;
        }
        if (!color_valid || c != color_w) o.put(kAttrColor), o.put(c), color_w = c, color_valid = true;
        uint32_t n = 1;
        for (uint32_t c2, q2[4] = {}; i + n < b.verts && n < kVtxMax; ++n) {
            attrs(i + n, c2, q2);
            if (c2 != c || (textured && __builtin_memcmp(q2, q, sizeof(q)))) break;
        }
        o.put(kVtxXyzw | n);
        for (uint32_t k = 0; k < n; ++k) {
            const tnl::Vertex& v = b.vertex(i + k);
            const float wc = v.rhw > 0.0f ? 1.0f / v.rhw : 1.0f;
            o.put(fu((v.x * sx - 1.0f) * wc)), o.put(fu((1.0f - v.y * sy) * wc)), o.put(fu((2.0f * v.z - 1.0f) * wc)), o.put(fu(wc));
        }
        i += n;
    }
    o.put(kGaEnd);
    d.tris += b.verts / 3;
    return o.flush();
}

// The display driver's clear (GL3D-NOTES 2): one fill writes colour, depth and stencil under their write enables
bool pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& c) {
    Dev& d = dev_of(self);
    const bool all = c.mask & abi::kPipeClearNoMasks;
    const pipe::Surface none{}, &color = st.ncolor ? st.color[0] : none;
    uint32_t t = 0;
    const bool want_c = (c.mask & abi::kPipeClearColor) && color.valid();
    const bool want_z = (c.mask & abi::kPipeClearDepth) && st.zs.valid() && (all || st.ds.depth_write);
    const bool want_s = (c.mask & abi::kPipeClearStencil) && st.zs.valid();
    if (!want_c && !want_z && !want_s) return true;
    if (want_c && !target_screen(d, color, t)) return pipe_decline(*self, "clear: colour buffer not a screen");
    if ((want_z || want_s) && !depth_ok(d, st.zs)) return pipe_decline(*self, "clear: depth buffer not the layout's");
    if (!want_c) t = d.displayed == 1 ? 0u : 1u; // only depth: the colour planes stay masked
    if (!open_3d(d)) return pipe_decline(*self, "clear: no GA microcode");
    const uint32_t w = want_c ? color.width : st.zs.width, h = want_c ? color.height : st.zs.height;
    pipe::Rect r;
    if (!fixed::clip_rect(st, w, h, r)) return true;
    // both values always, as wcgdd sends them; the masks select what is written
    uint32_t g3_15 = 0, colour = 0, g3_7 = 0, g3_9 = 0;
    const uint32_t depth = static_cast<uint32_t>(static_cast<double>(fm::clamp(c.depth, 0.0f, 1.0f)) * kDepthScale) & 0xffffff00u;
    for (uint32_t i = 0; i < 4; ++i) colour |= fixed::unorm8(c.color[i]) << (8 * i);
    if (want_c) {
        const uint32_t m = all ? 15u : st.blend[0].color_mask;
        for (uint32_t i = 0; i < 4; ++i)
            if (m >> i & 1u) g3_15 |= 0xffu << (8 * i);
        if (d.hw.fb96) g3_15 |= 0xff000000u;
    }
    if (want_z) g3_7 = kG3DepthWrite;
    if (want_s) g3_9 = c.stencil | (all ? 0xffu : st.ds.front.writemask) << 8;
    // after the end words of a buffer, as wcgdd's clear escape sends it
    if (!end_3d(d)) return false;
    const uint32_t p[] = {kBlock | 0x16, kBlockOpen[0], kBlockOpen[1], 0x54ff01ff, 0x61081001, 0, depth, colour,
                          0x6300c280, g3_7, g3_9, 0x00330000, g3_15, 0x64000303, 0, 0, 0x00030000, target_select(d, t) & ~0x300u,
                          kFill, r.y << 16 | r.x, r.h << 16 | r.w, kBlockClose[0], kBlockClose[1]};
    // the fill leaves g1[0], g3 and g4 changed for 2D
    d.open2d = false;
    ++d.clears;
    return fifo_write(d, p, sizeof(p) / 4);
}

// --- Textures ---

uint64_t pipe_tex_size(FbDev* self, const pipe::Texture& t) {
    const Dev& d = dev_of(self);
    if ((t.target != abi::PipeTexTarget::k2D && t.target != abi::PipeTexTarget::k1D) || t.depth != 1 || t.samples > 1 ||
        !tex_fmt_ok(t.fmt) || !fixed::pow2(t.width) || !fixed::pow2(t.height) || t.width > d.max_tex || t.height > d.max_tex ||
        t.levels > kTexLevels)
        return 0;
    const uint64_t bytes = level_offset(t, t.levels);
    return bytes <= bank_half(d) ? bytes : 0;
}

// g2[0] of one level and the upload words of the display driver (W2K 0x9116e)
uint32_t level_layout(uint32_t w, uint32_t h, bool one_d) { return fixed::log2_floor(w) | (one_d ? 0u : fixed::log2_floor(h) << 4); }

bool upload_level(Dev& d, uint32_t addr, uint32_t w, uint32_t h, bool one_d, const uint32_t* words) {
    const uint64_t texels = uint64_t{w} * h;
    if (texels + 15 > 0x3fffff) return false;
    const uint32_t head[] = {kBlock | static_cast<uint32_t>(15 + texels), 0x54ff00ff, 0x61080001, 0, 0xff000000, 0x62800001,
                             level_layout(w, h, one_d), one_d ? 0u : 0x1000u, 0x54ff00ff, 0x62000008, addr, 0x54ff00ff, 0x36f08000,
                             w << 16, h << 16, 1u << 16};
    return fifo_write(d, head, sizeof(head) / 4) && fifo_write(d, words, static_cast<uint32_t>(texels));
}

// TEXTURE-NOTES 3.3: the level as RGBA8 words, under the read select
bool read_level(Dev& d, uint32_t addr, uint32_t w, uint32_t h, bool one_d, uint32_t* words) {
    const uint32_t p[] = {kBlock | 0xf, 0x54ff01ff, 0x61000001, 0, 0x62800009, level_layout(w, h, one_d), addr, one_d ? 0u : 0x1000u,
                          0x42f08000, w << 16, h << 16, 1u << 16, kSkip4, kSkip4, kSkip4, kSkip4};
    return fifo_write(d, p, sizeof(p) / 4) && fifo_read(d, words, w * h);
}

// Level words, the region rows of the texture's format in or out of them
bool level_rows(Dev& d, const pipe::Texture& t, const TexRec& r, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                uint8_t* data, bool write) {
    uint32_t addr = 0;
    const uint32_t lw = mip(t.width, level), lh = mip(t.height, level);
    const bool one_d = t.target == abi::PipeTexTarget::k1D;
    if (level >= t.levels || !tex_addr(d, t.mem.vram, addr) || x + w > lw || y + h > lh) return false;
    addr += static_cast<uint32_t>(level_offset(t, level) / 4);
    gpu::Vec<uint32_t> words;
    if (!words.resize(size_t{lw} * lh) || !end_3d(d)) return false;
    d.open2d = false;
    const bool whole = x == 0 && y == 0 && w == lw && h == lh;
    if (!write || (!whole && (r.written >> level & 1u))) {
        if (!read_level(d, addr, lw, lh, one_d, words.data())) return false;
    } else {
        for (uint32_t& v : words) v = 0;
    }
    const uint32_t cpp = pipe::fmt_info(t.fmt).bytes;
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t i = 0; i < w; ++i) {
            uint32_t& v = words[size_t{y + j} * lw + x + i];
            uint8_t* p = data + (size_t{j} * w + i) * cpp;
            float c[4];
            if (write) unpack(t.fmt, p, c), v = texel_word(c, r.swz);
            else word_texel(v, r.swz, c), pack(t.fmt, c, p);
        }
    return !write || upload_level(d, addr, lw, lh, one_d, words.data());
}

bool pipe_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
                    uint32_t h, const void* data) {
    Dev& d = dev_of(self);
    if (t.driver_zs) return !layer && !level && zs_rows(d, t, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true);
    TexRec* r = tex_rec(d, t.mem.vram);
    // a texture gpu-srv placed without telling: nothing of it is written
    if (!r && d.texs.push(TexRec{t.mem.vram, pipe_tex_size(self, t), 0, {}})) r = &d.texs[d.texs.size() - 1];
    if (!r || layer || !d.ucode) return false;
    if (!r->written) __builtin_memcpy(r->swz, t.swizzle, 4);
    if (__builtin_memcmp(r->swz, t.swizzle, 4) && !tex_reswizzle(d, t, *r)) return false;
    if (!level_rows(d, t, *r, level, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true)) return false;
    r->written |= 1u << level;
    return true;
}

bool pipe_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
                   uint32_t h, void* data) {
    Dev& d = dev_of(self);
    if (t.driver_zs) return !layer && !level && zs_rows(d, t, x, y, w, h, static_cast<uint8_t*>(data), false);
    TexRec* r = tex_rec(d, t.mem.vram);
    if (!r || layer || !d.ucode) return false;
    if (!(r->written >> level & 1u)) {
        const uint32_t cpp = pipe::fmt_info(t.fmt).bytes;
        const float zero[4] = {};
        for (size_t i = 0; i < size_t{w} * h; ++i) pack(t.fmt, zero, static_cast<uint8_t*>(data) + i * cpp);
        return true;
    }
    return level_rows(d, t, *r, level, x, y, w, h, static_cast<uint8_t*>(data), false);
}

// A new allocation in texture memory: no level holds data yet. No CPU view of texture memory exists.
bool high_write(FbDev* self, uint64_t off, const void* src, uint32_t bytes) {
    Dev& d = dev_of(self);
    if (src) return false;
    tex_forget(d, off, bytes);
    return d.texs.push(TexRec{off, bytes, 0, {}});
}

bool high_read(FbDev*, uint64_t, void*, uint32_t) { return false; }

// --- Depth buffer: Z in bits 8..31, stencil in 0..7 (inf, MESA-NOTES) ---

// The depth window: the screen's pitch, at most its size
uint64_t pipe_zs_size(FbDev* self, PipeFmt fmt, uint32_t width, uint32_t height, uint32_t pitch) {
    const Dev& d = dev_of(self);
    return fmt == PipeFmt::kZ24UnormS8Uint && width <= d.layout.width && height <= d.layout.height && pitch == d.layout.pitch * 4
               ? uint64_t{pitch} * height
               : 0;
}

void pipe_caps(FbDev* self, abi::PipeCaps& c) {
    const Dev& d = dev_of(self);
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed);
    c.features = abi::kPipeFeatHw;
    c.max_tex_size = d.max_tex, c.max_fs_units = 1, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = fu(255.0f), c.max_line_width = fu(64.0f), c.max_aniso = 1;
    auto bit = [](auto e) { return 1u << static_cast<uint32_t>(e); };
    c.env_ops = bit(abi::PipeEnvOp::kReplace) | bit(abi::PipeEnvOp::kModulate) | bit(abi::PipeEnvOp::kInterpolate);
    c.blend_src = 0x7fff, c.blend_dst = 0x3fff;
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd) | bit(abi::PipeBlendEq::kSubtract) | bit(abi::PipeBlendEq::kReverseSubtract) |
                  bit(abi::PipeBlendEq::kMin) | bit(abi::PipeBlendEq::kMax);
    c.stencil_ops = 0x3f;
    c.tex_wraps = bit(abi::PipeWrap::kRepeat) | bit(abi::PipeWrap::kClampToEdge) | bit(abi::PipeWrap::kClampToBorder) | bit(abi::PipeWrap::kClamp);
    c.fixed_flags = abi::kPipeFixedLogicOp | abi::kPipeFixedPolyStipple | abi::kPipeFixedColorMask | abi::kPipeFixedSepAlpha;
}

uint32_t pipe_fmt_caps(FbDev*, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u;
    // all formats are stored as RGBA8 words, the screen formats B8G8R8 and B2G3R3 too
    if (tex_fmt_ok(f)) c |= abi::kFmtCapFilter | (pipe::fmt_texture_by_caps(f) ? abi::kFmtCapTexture : 0u);
    if (f == PipeFmt::kB8G8R8A8Unorm) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    return f == PipeFmt::kZ24UnormS8Uint ? c | abi::kFmtCapRender : c;
}

} // namespace

// Writes the levels again through another swizzle
bool tex_reswizzle(Dev& d, const pipe::Texture& t, TexRec& r) {
    gpu::Vec<uint32_t> words;
    uint32_t addr = 0;
    if (!tex_addr(d, t.mem.vram, addr) || !end_3d(d)) return false;
    d.open2d = false;
    const bool one_d = t.target == abi::PipeTexTarget::k1D;
    for (uint32_t l = 0; l < t.levels && l < kTexLevels; ++l) {
        if (!(r.written >> l & 1u)) continue;
        const uint32_t lw = mip(t.width, l), lh = mip(t.height, l), a = addr + static_cast<uint32_t>(level_offset(t, l) / 4);
        if (!words.resize(size_t{lw} * lh) || !read_level(d, a, lw, lh, one_d, words.data())) return false;
        for (uint32_t& v : words) {
            float c[4];
            word_texel(v, r.swz, c), v = texel_word(c, t.swizzle);
        }
        if (!upload_level(d, a, lw, lh, one_d, words.data())) return false;
    }
    __builtin_memcpy(r.swz, t.swizzle, 4);
    return true;
}

// 3D with a GA table of the loaded microcode build; texture memory as the GPU-only heap
void init_3d(Dev& d) {
    FbDev& b = d.base;
    d.ga = d.ucode && (d.ucode_words == kUcodeXp0604 || d.ucode_words == kUcodeW2k0505);
    if (!d.ga) {
        if (d.ucode) note(d, "no GA context of this microcode build, 3D off; main segment words", d.ucode_words);
        b.pipe_caps = nullptr, b.pipe_fmt_caps = nullptr, b.pipe_clear = nullptr, b.draw_tris = nullptr;
        b.pipe_tex_size = nullptr, b.pipe_tex_write = nullptr, b.pipe_tex_read = nullptr, b.pipe_zs_size = nullptr;
        return;
    }
    const uint64_t half = d.hw.cfg.memsize / 2;
    d.max_tex = kMaxTex;
    // the largest square level with its mipmaps in one bank
    while (d.max_tex > 64 && uint64_t{d.max_tex} * d.max_tex * 4 * 4 / 3 > half) d.max_tex >>= 1;
    b.pipe_caps = pipe_caps, b.pipe_fmt_caps = pipe_fmt_caps, b.pipe_clear = pipe_clear, b.draw_tris = draw_tris;
    b.pipe_tex_size = pipe_tex_size, b.pipe_tex_write = pipe_tex_write, b.pipe_tex_read = pipe_tex_read, b.pipe_zs_size = pipe_zs_size;
    b.tnl_coord_min = -2048.0f, b.tnl_coord_max = 4096.0f;
    if (half) {
        b.high_start = kFourGiB - half, b.high_end = kFourGiB + half;
        b.high_write = high_write, b.high_read = high_read;
    }
}

} // namespace fb::wildcat
