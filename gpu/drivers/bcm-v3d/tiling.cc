// Broadcom V3D 4.2/7.1 mip/slice placement and CPU tiled image copies
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "tiling.h"

namespace fb::v3d {

namespace {

constexpr uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }
constexpr uint64_t align_up64(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }
constexpr uint32_t div_up(uint32_t v, uint32_t d) { return (v + d - 1) / d; }
constexpr uint32_t minify(uint32_t v, uint32_t l) { return v >> l ? v >> l : 1; }

constexpr uint32_t pow2_ceil(uint32_t v)
{
    uint32_t p = 1;
    while (p < v)
        p <<= 1;
    return p;
}

// Levels >= 2 (depth: >= 1) derive from level 1 rounded up to a power of two of blocks
// (Mesa v3d_get_dimension_mpad: block size, not utile size, found by testing).
constexpr uint32_t level1_pot(uint32_t dim, uint32_t block)
{
    return block * pow2_ceil(div_up(minify(dim, 1), block));
}

// Extra UIF block rows so that same-bank pages of adjacent columns stay half a page
// apart; a multiple of the page cache height is left to the XOR (v3d_get_ub_pad).
uint32_t ub_pad(const HwInfo& hw, uint32_t height_ub)
{
    const uint32_t page_rows = hw.page_size / kUifRowBytes;
    const uint32_t cache_rows = page_rows * hw.banks;
    const uint32_t margin = page_rows * 3 / 2;
    const uint32_t r = height_ub % cache_rows;
    if (r == 0)
        return 0;
    if (r < margin)
        return height_ub < cache_rows ? 0 : margin - r;
    if (r > cache_rows - margin)
        return cache_rows - r;
    return 0;
}

bool valid_desc(const ImageDesc& d)
{
    if (!valid_cpp(d.cpp) || !d.block_w || !d.block_h || !d.width || !d.height || !d.depth ||
        !d.layers || !d.levels || d.levels > kMaxLevels)
        return false;
    if (d.width > kMaxDim || d.height > kMaxDim || d.depth > kMaxDim)
        return false;
    uint32_t big = d.width > d.height ? d.width : d.height;
    if (d.type == ImageType::T3D && d.depth > big)
        big = d.depth;
    if (d.levels > 32u - __builtin_clz(big))
        return false;
    if (d.type == ImageType::T1D && (d.height != 1 || d.depth != 1))
        return false;
    if (d.type != ImageType::T3D && d.depth != 1)
        return false;
    if (d.type == ImageType::T3D && d.layers != 1)
        return false;
    if (d.row_pitch && d.levels != 1)
        return false;
    // MSAA surfaces are a single UIF level of 2x2 samples per pixel (Mesa v3d_setup_slices).
    if ((d.flags & kLayoutMsaa4x) &&
        (d.levels != 1 || d.type != ImageType::T2D || d.block_w != 1 || d.block_h != 1 ||
         (d.flags & kLayoutLinear)))
        return false;
    return true;
}

} // namespace

bool setup_layout(uint32_t ver, const ImageDesc& d, Layout& out)
{
    const HwInfo* hw = hw_info(ver);
    if (!hw || !valid_desc(d))
        return false;

    out = {};
    out.ver = ver;
    out.type = d.type;
    out.cpp = d.cpp;
    out.block_w = d.block_w;
    out.block_h = d.block_h;
    out.levels = d.levels;
    out.layers = d.layers;

    const uint32_t cpp = d.cpp;
    const uint32_t uw = utile_w(cpp), uh = utile_h(cpp), bw = ub_w(cpp), bh = ub_h(cpp);
    const uint32_t cache_rows = hw->page_size / kUifRowBytes * hw->banks;
    const uint32_t margin = hw->page_size / kUifRowBytes * 3 / 2;
    const bool tiled = !(d.flags & kLayoutLinear) && d.type != ImageType::T1D;
    const bool msaa = d.flags & kLayoutMsaa4x;
    const bool uif0 = (d.flags & kLayoutUifLevel0) || msaa;
    const uint32_t pot_w = level1_pot(d.width, d.block_w);
    const uint32_t pot_h = level1_pot(d.height, d.block_h);
    const uint32_t pot_d = level1_pot(d.depth, 1);

    // Smallest level first; the TMU finds level n below level 0 by the sizes of levels 1..n.
    uint64_t off = 0;
    for (uint32_t i = d.levels; i-- > 0;) {
        Level& lv = out.level[i];
        uint32_t w = i < 2 ? minify(d.width, i) : minify(pot_w, i - 1);
        uint32_t h = i < 2 ? minify(d.height, i) : minify(pot_h, i - 1);
        lv.depth = i ? minify(pot_d, i - 1) : d.depth;
        if (msaa)
            w *= 2, h *= 2;
        w = div_up(w, d.block_w);
        h = div_up(h, d.block_h);
        lv.width = w;
        lv.height = h;

        const bool may_shrink = i != 0 || !uif0;
        uint32_t pw, ph;
        if (!tiled) {
            lv.tiling = Tiling::Raster;
            // 1D rows are padded to 64 bytes (Mesa v3d_setup_slices, v3dv_image.c).
            pw = d.type == ImageType::T1D ? align_up(w, kTexelAlign / cpp) : w;
            ph = h;
        } else if (may_shrink && (w <= uw || h <= uh)) {
            lv.tiling = Tiling::LinearTile;
            pw = align_up(w, uw);
            ph = align_up(h, uh);
        } else if (may_shrink && w <= bw) {
            lv.tiling = Tiling::UBLinear1;
            pw = align_up(w, bw);
            ph = align_up(h, bh);
        } else if (may_shrink && w <= 2 * bw) {
            lv.tiling = Tiling::UBLinear2;
            pw = align_up(w, 2 * bw);
            ph = align_up(h, bh);
        } else {
            pw = align_up(w, kUifColumnBlocks * bw);
            ph = align_up(h, bh);
            lv.ub_pad = uint8_t(ub_pad(*hw, ph / bh));
            ph += lv.ub_pad * bh;
            // A page cache aligned column height makes the hardware use XOR (v3d_setup_slices).
            lv.tiling = (ph / bh) % cache_rows == 0 ? Tiling::UifXor : Tiling::UifNoXor;
        }

        uint32_t stride = pw * cpp;
        if (d.row_pitch) {
            const uint32_t col_bytes = kUifColumnBlocks * bw * cpp;
            if (d.row_pitch < stride)
                return false;
            if (lv.tiling == Tiling::Raster) {
                if (d.row_pitch % cpp)
                    return false;
            } else if (is_uif(lv.tiling)) {
                if (d.row_pitch % col_bytes)
                    return false;
                pw = d.row_pitch / cpp;
            } else if (d.row_pitch != stride) {
                return false;
            }
            stride = d.row_pitch;
        }

        lv.padded_w = pw;
        lv.padded_h = ph;
        lv.stride = stride;
        const uint64_t size = uint64_t(ph) * stride;
        if (size > 0xffffffffu)
            return false;
        lv.size = uint32_t(size);
        lv.offset = uint32_t(off);

        uint64_t total = size * lv.depth;
        // Level 1 starts on a page when it or a smaller level may be UIF XOR; smaller
        // levels keep that alignment by their power-of-two sizes (v3d_setup_slices).
        if (i == 1 && pw > kUifColumnBlocks * bw && ph > (cache_rows - margin) * bh)
            total = align_up64(total, hw->page_size);
        off += total;
        if (off > 0xffffffffu)
            return false;
    }

    // Level 0 on a page boundary for tiled images, texel alignment for raster ones.
    out.align = tiled ? hw->page_size : kTexelAlign;
    const uint32_t l0 = out.level[0].offset;
    const uint32_t shift = align_up(l0, out.align) - l0;
    for (uint32_t i = 0; i < d.levels; ++i)
        out.level[i].offset += shift;
    uint64_t size = off + shift;

    // Arrays and cubes repeat the mip tree; 3D steps through level 0 slices (v3d_setup_slices).
    const Level& top = out.level[0];
    if (d.type == ImageType::T3D) {
        out.layer_stride = top.size;
    } else {
        const uint64_t stride = align_up64(uint64_t(top.offset) + top.size, kTexelAlign);
        if (stride > 0xffffffffu)
            return false;
        out.layer_stride = uint32_t(stride);
        size += stride * (d.layers - 1);
    }
    if ((d.layers > 1 || d.type == ImageType::T3D) &&
        uint64_t(out.layer_stride) / kTexelAlign >= (uint64_t(1) << hw->array_stride_bits))
        return false;
    if (size + kTfuReadahead > 0xffffffffu)
        return false;
    out.size = uint32_t(size);
    out.alloc_size = uint32_t(size + kTfuReadahead);
    return true;
}

namespace {

template <bool kStore>
bool move_rect(const Surface& s, uint8_t* tiled, uint8_t* lin, uint32_t pitch, const Rect& r)
{
    if (!valid_cpp(s.cpp) || r.x > s.width || r.w > s.width - r.x || r.y > s.height ||
        r.h > s.height - r.y)
        return false;
    if (s.tiling == Tiling::LinearTile && s.width > utile_w(s.cpp) && s.height > utile_h(s.cpp))
        return false;
    if (s.tiling == Tiling::Raster && s.stride < s.width * s.cpp)
        return false;

    const uint32_t cpp = s.cpp;
    // Contiguous runs: whole raster rows, otherwise up to the end of a utile row.
    const uint32_t run = s.tiling == Tiling::Raster ? 0 : utile_w(cpp);
    for (uint32_t y = 0; y < r.h; ++y) {
        uint8_t* row = lin + size_t(y) * pitch;
        for (uint32_t x = r.x, e = r.x + r.w; x < e;) {
            uint32_t n = e - x;
            if (run && n > run - (x & (run - 1)))
                n = run - (x & (run - 1));
            uint8_t* t = tiled + offset_of(s, x, r.y + y);
            uint8_t* l = row + size_t(x - r.x) * cpp;
            if constexpr (kStore)
                __builtin_memcpy(t, l, size_t(n) * cpp);
            else
                __builtin_memcpy(l, t, size_t(n) * cpp);
            x += n;
        }
    }
    return true;
}

} // namespace

bool load_rect(const Surface& s, const void* tiled, void* dst, uint32_t dst_pitch, const Rect& r)
{
    return move_rect<false>(s, const_cast<uint8_t*>(static_cast<const uint8_t*>(tiled)),
                            static_cast<uint8_t*>(dst), dst_pitch, r);
}

bool store_rect(const Surface& s, void* tiled, const void* src, uint32_t src_pitch, const Rect& r)
{
    return move_rect<true>(s, static_cast<uint8_t*>(tiled),
                           const_cast<uint8_t*>(static_cast<const uint8_t*>(src)), src_pitch, r);
}

} // namespace fb::v3d
