// NVIDIA Tegra20/30 GR3D texture and render target layouts, sampler formats and texture descriptors
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nvidia-tegra/gr3d_tex.h"
#include "drivers/nvidia-tegra/gr3d_regs.h"
#include "drivers/nvidia-tegra/layout.h"

namespace fb::tegra::gr3d {

namespace P = gpu::pipe;
using abi::PipeFmt;
using abi::PipeTexTarget;

namespace {

constexpr bool pot(uint32_t v) { return v && !(v & (v - 1u)); }
constexpr uint32_t minify(uint32_t v, uint32_t l) { return v >> l ? v >> l : 1u; }
constexpr uint32_t log2(uint32_t v) {
    uint32_t r = 0;
    while (v >>= 1) ++r;
    return r;
}
constexpr uint32_t log2_ceil(uint32_t v) { return v <= 1 ? 0 : log2(v - 1u) + 1u; }
constexpr uint32_t next_pot(uint32_t v) { return 1u << log2_ceil(v); }

// Sampled texel of each channel of the pipe format: the stored hardware channel (0..3) or kPipeSwz0 / kPipeSwz1
void base_swizzle(PipeFmt f, uint8_t out[4]) {
    static constexpr uint8_t kId[4] = {0, 1, 2, 3}, kR8[4] = {0, abi::kPipeSwz0, abi::kPipeSwz0, 3},
                             kRg8[4] = {0, 3, abi::kPipeSwz0, abi::kPipeSwz1}, k4444[4] = {1, 2, 3, 0};
    const uint8_t* s = f == PipeFmt::kR8Unorm ? kR8 : f == PipeFmt::kR8G8Unorm ? kRg8 : f == PipeFmt::kB4G4R4A4Unorm ? k4444 : kId;
    for (uint32_t c = 0; c < 4; ++c) out[c] = s[c];
}

} // namespace

bool tex_format(PipeFmt f, TexFmt& o) {
    o = {};
    switch (f) {
    case PipeFmt::kB8G8R8A8Unorm: o.hw = kFmtBGRA8888, o.cpp = 4; return true;
    case PipeFmt::kR8G8B8A8Unorm: o.hw = kFmtRGBA8888, o.cpp = 4; return true;
    case PipeFmt::kB5G6R5Unorm: o.hw = kFmtRGB565, o.cpp = 2; return true;
    case PipeFmt::kB4G4R4A4Unorm: o.hw = kFmtRGBA4444, o.cpp = 2; return true; // equal fields, channels swizzled
    case PipeFmt::kB5G5R5A1Unorm: o.hw = kFmtRGBA5551, o.cpp = 2, o.convert5551 = true; return true;
    case PipeFmt::kR8Unorm: o.hw = kFmtL8, o.cpp = 1; return true;
    case PipeFmt::kR8G8Unorm: o.hw = kFmtLA88, o.cpp = 2; return true; // (L, L, L, A): G in A
    case PipeFmt::kBc1Unorm: o.hw = kFmtDXT1, o.cpp = 8, o.compressed = true; return true;
    case PipeFmt::kBc2Unorm: o.hw = kFmtDXT3, o.cpp = 16, o.compressed = true; return true;
    case PipeFmt::kBc3Unorm: o.hw = kFmtDXT5, o.cpp = 16, o.compressed = true; return true;
    // D16 sampled as LA88 bytes, the program rebuilds the depth (fp Key::tex_depth)
    case PipeFmt::kZ16Unorm: case PipeFmt::kZ24UnormS8Uint: o.hw = kFmtLA88, o.cpp = 2, o.depth = true; return true;
    default: return false;
    }
}

bool rt_format(PipeFmt f, bool driver, uint32_t& hw, uint8_t swz[4]) {
    static constexpr uint8_t kId[4] = {0, 1, 2, 3}, kBgra[4] = {2, 1, 0, 3}, k4444[4] = {1, 2, 3, 0},
                             kLa88[4] = {0, 3, 1, 2};
    const uint8_t* s = kId;
    switch (f) {
    case PipeFmt::kR8G8B8A8Unorm: hw = kFmtRGBA8888; break;
    case PipeFmt::kB8G8R8A8Unorm: hw = kFmtRGBA8888, s = kBgra; break;
    case PipeFmt::kB5G6R5Unorm: hw = kFmtRGB565; break;
    case PipeFmt::kB4G4R4A4Unorm: hw = kFmtRGBA4444, s = k4444; break;
    case PipeFmt::kB5G5R5A1Unorm:
        if (!driver) return false;
        hw = kFmtRGBA5551;
        break;
    case PipeFmt::kR8Unorm: hw = kFmtL8; break;
    case PipeFmt::kR8G8Unorm: hw = kFmtLA88, s = kLa88; break;
    case PipeFmt::kR32G32B32A32Float: hw = kFmtRGBAFp32; break;
    default: return false;
    }
    for (uint32_t c = 0; c < 4; ++c) swz[c] = s[c];
    return true;
}

void tex_key_swizzle(const P::Texture& t, uint8_t out[4]) {
    uint8_t base[4];
    base_swizzle(t.fmt, base);
    for (uint32_t c = 0; c < 4; ++c) {
        const uint8_t sel = t.swizzle[c], v = sel < 4 ? base[sel] : sel;
        out[c] = v == c ? 0 : static_cast<uint8_t>(v + 1u);
    }
}

bool TexLayout::tiles(uint32_t level) const {
    if (layout != Layout::kBlocked) return false;
    if (!(pot(width) && pot(height)) && (!level || !npot_chain)) return true;
    // the halved size picks the layout, the stored size of an NPOT chain is a power of two
    return minify(height, level) >= 16 && minify(width, level) * cpp >= 64;
}

uint64_t TexLayout::offset(uint32_t level, uint32_t layer) const {
    if (layers == 1) return chain_off[level];
    if (levels > 1 && pot(width) && pot(height)) return chain_off[level] + uint64_t{layer} * align_up(chain, kFaceAlign);
    const uint64_t face0 = align_up(space[0], kFaceAlign);
    if (!level) return layer * face0;
    return layers * face0 + chain_off[level] - chain_off[1] + uint64_t{layer} * (chain - chain_off[1]);
}

bool tex_layout(const P::Texture& t, TexLayout& l) {
    l = {};
    TexFmt f;
    if (!tex_format(t.fmt, f) || t.samples > 1 || t.stencil || t.first_layer) return false;
    const bool cube = t.target == PipeTexTarget::kCube;
    if (t.target != PipeTexTarget::k2D && t.target != PipeTexTarget::kRect && t.target != PipeTexTarget::k1D && !cube)
        return false;
    if (cube ? t.depth != 6 || t.width != t.height : t.depth != 1) return false;
    if (!t.width || !t.height || t.width > kMaxTexSize || t.height > kMaxTexSize || !t.levels || t.levels > kMaxLevels)
        return false;
    const uint32_t use = t.use ? t.use : abi::kTexUseSampled;
    const bool stencil = t.fmt == PipeFmt::kZ24UnormS8Uint;
    if (f.depth && (t.levels > 1 || cube)) return false;
    l.fmt = t.fmt, l.cube = cube, l.compressed = f.compressed, l.depth = f.depth, l.stencil = stencil;
    l.width = t.width, l.height = t.height, l.levels = t.levels, l.layers = cube ? 6 : 1, l.cpp = f.cpp, l.hw = f.hw;
    const bool pot0 = pot(t.width) && pot(t.height), plain = f.cpp == 1 || f.cpp == 2 || f.cpp == 4;
    const bool sampled = use & (abi::kTexUseSampled | abi::kTexUseStorage);
    l.npot_chain = !pot0 && t.levels > 1 && !cube;
    if (!sampled && !(use & abi::kTexUseScanout) && (use & (abi::kTexUseTarget | abi::kTexUseDepth)) &&
        t.levels == 1 && !cube && plain && !f.compressed)
        l.layout = Layout::kTiled;
    else if (sampled && !(use & abi::kTexUseScanout) && !cube && !f.compressed && !f.depth && plain &&
             (!pot0 || (t.width * f.cpp >= 64 && t.height >= 16)))
        l.layout = Layout::kBlocked;

    const uint32_t level_align = pot0 ? 16u : 64u;
    const uint32_t bw = f.compressed ? 4u : 1u;
    auto pitch_of = [&](uint32_t level, uint32_t texels) {
        const uint32_t bytes = (texels + bw - 1u) / bw * f.cpp;
        if (l.layout == Layout::kTiled) return align_up(bytes, kTiledPitchAlign);
        if (l.layout == Layout::kBlocked) return align_up(bytes, l.tiles(level) ? 64u : f.cpp == 1 ? 4u : 8u);
        if (!level) return align_up((t.width + bw - 1u) / bw * f.cpp, level_align);
        return align_up(bytes, l.npot_chain ? 16u : level_align);
    };
    for (uint32_t i = 0; i < t.levels; ++i) {
        const uint32_t sw = i && l.npot_chain ? minify(next_pot(t.width), i) : minify(t.width, i);
        const uint32_t sh = i && l.npot_chain ? minify(next_pot(t.height), i) : minify(t.height, i);
        uint32_t rows = (sh + bw - 1u) / bw;
        if (l.layout == Layout::kBlocked) rows = align_up(rows, l.tiles(i) ? 16u : f.cpp == 1 ? 4u : 2u);
        else if (l.layout == Layout::kTiled) rows = align_up(rows, kTileRows);
        l.pitch[i] = pitch_of(i, minify(t.width, i));
        l.rows[i] = rows;
        l.space[i] = pitch_of(i, sw) * rows;
        l.chain_off[i] = l.chain;
        l.chain += l.space[i];
    }
    if (!cube) l.color_bytes = l.chain;
    else if (t.levels > 1 && pot0) l.color_bytes = 6ull * align_up(l.chain, kFaceAlign);
    else l.color_bytes = 6ull * align_up(l.space[0], kFaceAlign) + 6ull * (l.chain - l.space[0]);
    l.bytes = l.color_bytes;
    if (stencil) {
        // the S8 companion takes the depth part's layout: linear D16 with tiled S8 locks the unit up (handover)
        l.s_pitch = l.layout == Layout::kTiled ? align_up(t.width, kTiledPitchAlign) : align_up(t.width, level_align);
        l.s_rows = l.layout == Layout::kTiled ? align_up(t.height, kTileRows) : t.height;
        l.bytes = align_up(static_cast<uint32_t>(l.color_bytes), kTiledPitchAlign) + uint64_t{l.s_pitch} * l.s_rows;
    }
    return true;
}

P::Texture surface_texture(const P::Surface& s) {
    P::Texture t;
    t.mem = s.mem, t.fmt = s.fmt, t.target = s.target, t.width = s.tex_width, t.height = s.tex_height;
    t.depth = s.depth, t.levels = s.levels, t.use = s.use, t.driver_layout = true;
    return t;
}

bool zs_layout(PipeFmt fmt, uint32_t width, uint32_t height, TexLayout& l) {
    P::Texture t;
    t.fmt = fmt, t.width = width, t.height = height, t.use = abi::kTexUseDepth;
    return (fmt == PipeFmt::kZ16Unorm || fmt == PipeFmt::kZ24UnormS8Uint) && tex_layout(t, l);
}

uint32_t texel_offset(const TexLayout& l, uint32_t level, uint32_t xb, uint32_t y) {
    const uint32_t pitch = l.pitch[level];
    if (l.layout == Layout::kTiled) return tiled_offset(pitch, xb, y);
    if (l.layout == Layout::kLinear) return y * pitch + xb;
    const bool one = l.cpp == 1;
    if (l.tiles(level))
        return (y / 16u) * 16u * pitch + ((y >> 2) & 3u) * 64u + (one ? (y & 3u) * 4u : ((y >> 1) & 1u) * 32u + (y & 1u) * 8u) +
               (xb / 16u) * 256u + (one ? ((xb >> 2) & 3u) * 16u + (xb & 3u) : ((xb >> 3) & 1u) * 16u + (xb & 7u));
    if (one) return (y / 4u) * 4u * pitch + (y & 3u) * 4u + (xb / 4u) * 16u + (xb & 3u);
    return (y / 2u) * 2u * pitch + (y & 1u) * 8u + (xb / 8u) * 16u + (xb & 7u);
}

void tex_rows(const TexLayout& l, uint8_t* base, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w,
              uint32_t h, uint8_t* data, uint32_t data_pitch, bool to_data, uint32_t plane) {
    if (plane) {
        // S8: one plane in the D16 part's tiling
        uint8_t* s = base + align_up(static_cast<uint32_t>(l.color_bytes), kTiledPitchAlign);
        for (uint32_t r = 0; r < h; ++r)
            for (uint32_t i = 0; i < w; ++i) {
                const uint32_t xb = x + i, yy = y + r;
                uint8_t* p = s + (l.layout == Layout::kTiled ? tiled_offset(l.s_pitch, xb, yy) : yy * l.s_pitch + xb);
                uint8_t* d = data + size_t{r} * data_pitch + i;
                if (to_data) *d = *p;
                else *p = *d;
            }
        return;
    }
    uint8_t* lv = base + l.offset(level, layer);
    const uint32_t run = l.layout == Layout::kLinear ? ~0u : l.layout == Layout::kTiled ? kTileBytes : l.cpp == 1 ? 4u : 8u;
    const uint32_t x0 = x * l.cpp, x1 = (x + w) * l.cpp;
    for (uint32_t r = 0; r < h; ++r) {
        uint8_t* d = data + size_t{r} * data_pitch;
        for (uint32_t xb = x0; xb < x1;) {
            const uint32_t n = run == ~0u ? x1 - xb : (run - xb % run < x1 - xb ? run - xb % run : x1 - xb);
            uint8_t* p = lv + texel_offset(l, level, xb, y + r);
            if (to_data) __builtin_memcpy(d + (xb - x0), p, n);
            else __builtin_memcpy(p, d + (xb - x0), n);
            xb += n;
        }
        // B5G5R5A1 is stored as the sampler's A1B5G5R5: the 16 bit word rotated by one bit
        if (l.fmt == PipeFmt::kB5G5R5A1Unorm)
            for (uint32_t i = 0; i < w; ++i) {
                uint8_t* q = to_data ? d + i * 2u : lv + texel_offset(l, level, x0 + i * 2u, y + r);
                const uint32_t v = q[0] | q[1] << 8;
                const uint32_t o = to_data ? (v >> 1 | v << 15) & 0xffffu : (v << 1 | v >> 15) & 0xffffu;
                q[0] = static_cast<uint8_t>(o), q[1] = static_cast<uint8_t>(o >> 8);
            }
    }
}

bool tex_npot(const P::TexBinding& b, const TexLayout& l) {
    const P::Texture& t = b.tex;
    if ((l.layout == Layout::kBlocked || l.npot_chain) && !(pot(l.width) && pot(l.height))) return true;
    const uint32_t first = t.base_level < l.levels ? t.base_level : l.levels - 1u;
    return !(pot(minify(l.width, first)) && pot(minify(l.height, first)));
}

fp::Wrap tex_wrap(const P::TexBinding& b, uint32_t axis) {
    const P::Texture& t = b.tex;
    const abi::PipeWrap w = b.samp.wrap[axis];
    if (t.target == PipeTexTarget::kCube || (axis && t.target == PipeTexTarget::k1D)) return fp::Wrap::kHw;
    if (w == abi::PipeWrap::kClampToBorder) return fp::Wrap::kBorder;
    if (w == abi::PipeWrap::kClamp && (b.samp.mag == abi::PipeFilter::kLinear || b.samp.min == abi::PipeFilter::kLinear))
        return fp::Wrap::kClamp;
    const uint32_t top = t.levels ? t.levels - 1u : 0u, first = t.base_level < top ? t.base_level : top;
    if (pot(minify(t.width, first)) && pot(minify(t.height, first))) return fp::Wrap::kHw;
    if (w == abi::PipeWrap::kRepeat) return fp::Wrap::kRepeat;
    if (w == abi::PipeWrap::kMirroredRepeat) return fp::Wrap::kMirror;
    return fp::Wrap::kHw;
}

bool tex_desc(const P::TexBinding& b, const TexLayout& l, bool npot_draw, TexDesc& d) {
    d = {};
    const P::Texture& t = b.tex;
    const P::Sampler& s = b.samp;
    const uint32_t top = l.levels - 1u;
    const uint32_t first = t.base_level < top ? t.base_level : top;
    const uint32_t last = t.max_level < top ? (t.max_level > first ? t.max_level : first) : top;
    uint32_t w = minify(l.width, first), h = minify(l.height, first);
    const bool view_npot = tex_npot(b, l), blocked = l.layout == Layout::kBlocked;
    if (l.layout == Layout::kTiled) return false;
    bool is_pot = pot(w) && pot(h) && !(blocked && view_npot);
    bool mipmap = (pot(w) && pot(h)) || l.npot_chain;
    mipmap = mipmap && last > first && s.mip != abi::PipeMipFilter::kNone;
    if (is_pot && npot_draw && !l.cube) is_pot = mipmap = false;
    // NPOT fields read blocked levels as tiles (grate converts such textures to linear)
    if (!is_pot && blocked && !l.npot_chain && !l.tiles(first)) return false;

    // the sampler drops the low 5 address bits: such a base level starts the descriptor at level 0
    uint32_t base = first;
    uint64_t offset = l.offset(base, 0);
    const bool pot0 = pot(l.width) && pot(l.height);
    // mipmapped cubes are face major: the sampler steps their faces by the chain only from level 0
    const bool face_chain = l.cube && l.levels > 1 && pot0;
    if (face_chain || (is_pot && first && (offset & 31u) && pot0 && !l.cube)) {
        base = 0, offset = l.offset(0, 0), w = l.width, h = l.height;
    }
    if (l.npot_chain) base = 0, offset = l.offset(0, 0), w = l.width, h = l.height, is_pot = false;
    d.offset = offset, d.desc_level = base;
    const bool chain = mipmap || base != first || face_chain;
    const uint32_t lod0 = (first - base) * 16u;
    const bool lin = !l.depth;

    uint32_t desc1 = desc1_format(l.hw);
    if (l.compressed) desc1 |= kDesc1Compressed;
    if (lin && s.min == abi::PipeFilter::kLinear) desc1 |= kDesc1MinLinearWithin;
    if (lin && mipmap && s.mip == abi::PipeMipFilter::kLinear) desc1 |= kDesc1MinLinearBetween;
    if (lin && s.mag == abi::PipeFilter::kLinear) desc1 |= kDesc1MagLinear;
    for (uint32_t axis = 0; axis < 2; ++axis) {
        d.wrap[axis] = tex_wrap(b, axis);
        const abi::PipeWrap wr = s.wrap[axis];
        const uint32_t clamp = axis ? kDesc1ClampT : kDesc1ClampS, mirror = axis ? kDesc1MirrorT : kDesc1MirrorS;
        if (d.wrap[axis] != fp::Wrap::kHw || (axis && t.target == PipeTexTarget::k1D)) desc1 |= clamp;
        else if (wr == abi::PipeWrap::kMirroredRepeat) desc1 |= mirror;
        else if (wr != abi::PipeWrap::kRepeat) desc1 |= clamp;
    }
    if (blocked) desc1 |= kDesc1Blocked;

    // 4.4 fixed point LOD clamps (libGLESv2_tegra)
    uint32_t max16 = lod0, min16 = lod0;
    if (mipmap) {
        auto lod = [](float v) { return v <= 0.0f ? 0u : v >= 255.0f / 16.0f ? 255u : static_cast<uint32_t>(v * 16.0f); };
        max16 = lod0 + (last - first) * 16u;
        if (lod0 + lod(s.max_lod) < max16) max16 = lod0 + lod(s.max_lod);
        if (max16 > 255u) max16 = 255u;
        min16 = lod0 + lod(s.min_lod) < max16 ? lod0 + lod(s.min_lod) : max16;
    }
    uint32_t desc2 = chain ? 0u : kDesc2MipmapDisable, desc3 = 0;
    if (is_pot) {
        if (chain) desc2 |= max16 << 8 | min16 << 16;
        desc2 |= log2(w) << 28 | log2(h) << 24;
    } else {
        desc2 |= kDesc2Npot | (w & 0xfffu) << 20 | (h & 0xfffu) << 8;
    }
    // NPOT chains: DESC2 0xc0, the ceil log2 sizes and LOD clamps in DESC3 (libGLESv2_tegra)
    if (l.npot_chain && chain) {
        desc2 |= kDesc2MipmapDisable;
        desc3 = log2_ceil(w) << 20 | log2_ceil(h) << 16 | min16 << 8 | max16;
    }
    // cube maps: bit 7 with edge clamps, faces - 1 in DESC2, NPOT ones with ceil log2 sizes in DESC3
    if (l.cube) {
        desc1 &= ~(kDesc1MirrorS | kDesc1MirrorT);
        desc1 |= kDesc1Cube | kDesc1ClampS | kDesc1ClampT;
        desc2 |= 6u - 1u;
        if (!is_pot) desc3 = log2_ceil(w) << 20 | log2_ceil(h) << 16 | 0x1000000u | 1u;
    }
    d.desc1 = desc1, d.desc2 = desc2, d.desc3 = desc3;
    return true;
}

uint8_t logic_op(abi::PipeLogicOp op, uint8_t s, uint8_t d) {
    using L = abi::PipeLogicOp;
    uint32_t r = s;
    switch (op) {
    case L::kClear: r = 0; break;
    case L::kAnd: r = s & d; break;
    case L::kAndReverse: r = s & ~d; break;
    case L::kCopy: r = s; break;
    case L::kAndInverted: r = ~s & d; break;
    case L::kNoop: r = d; break;
    case L::kXor: r = s ^ d; break;
    case L::kOr: r = s | d; break;
    case L::kNor: r = ~(s | d); break;
    case L::kEquiv: r = ~(s ^ d); break;
    case L::kInvert: r = ~d; break;
    case L::kOrReverse: r = s | ~d; break;
    case L::kCopyInverted: r = ~s; break;
    case L::kOrInverted: r = ~s | d; break;
    case L::kNand: r = ~(s & d); break;
    case L::kSet: r = 0xff; break;
    }
    return static_cast<uint8_t>(r);
}

P::TexBinding logic_table_binding() {
    P::TexBinding b;
    b.tex.fmt = PipeFmt::kR8Unorm, b.tex.target = PipeTexTarget::k2D;
    b.tex.width = b.tex.height = kLogicTableSize, b.tex.levels = 1;
    b.tex.use = abi::kTexUseSampled, b.tex.driver_layout = true;
    b.samp.min = b.samp.mag = abi::PipeFilter::kNearest, b.samp.mip = abi::PipeMipFilter::kNone;
    b.samp.wrap[0] = b.samp.wrap[1] = abi::PipeWrap::kClampToEdge;
    return b;
}

} // namespace fb::tegra::gr3d
