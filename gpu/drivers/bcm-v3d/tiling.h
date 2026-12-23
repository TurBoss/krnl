// Broadcom V3D 4.2/7.1 image memory layouts and texture mip/slice placement
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace fb::v3d {

// Values equal the TLB/TMU "Memory Format" field (Mesa v3d_tiling.h).
enum class Tiling : uint8_t {
    Raster = 0,     // rows of pixels
    LinearTile = 1, // one row or one column of utiles
    UBLinear1 = 2,  // UIF blocks in raster order, 1 block wide
    UBLinear2 = 3,  // UIF blocks in raster order, 2 blocks wide
    UifNoXor = 4,   // columns of 4 UIF blocks, column height = padded height
    UifXor = 5,     // as UifNoXor, odd columns flip a UIF block row bit
};

inline constexpr uint32_t kUtileBytes = 64;
inline constexpr uint32_t kUifBlockBytes = 256;  // 2x2 utiles
inline constexpr uint32_t kUifColumnBlocks = 4;  // UIF column width in blocks
inline constexpr uint32_t kUifRowBytes = kUifBlockBytes * kUifColumnBlocks;
inline constexpr uint32_t kTexelAlign = 64;      // texture base, array stride (v3d_limits.h)
inline constexpr uint32_t kTfuReadahead = 64;    // TFU reads past the end (v3d_device_info.h)
// Image width/height are 14 bit, the TMU addresses up to 16384 = 15 levels (v3d_limits.h).
inline constexpr uint32_t kMaxDim = 16384;
inline constexpr uint32_t kMaxLevels = 15;

// Per-version memory system and packet limits; layouts take them from here.
struct HwInfo {
    uint32_t ver;
    uint32_t page_size;         // UIF page (Mesa V3D_UIFCFG_PAGE_SIZE)
    uint32_t banks;             // pages in the page cache (V3D_UIFCFG_BANKS)
    uint32_t xor_ub_rows;       // UIF block row bit flipped by XOR (V3D_UIFCFG_XOR_VALUE)
    uint32_t max_rt_dim;        // V3D_MAX_FRAMEBUFFER_SIZE
    uint32_t array_stride_bits; // TEXTURE_SHADER_STATE array stride field, 64 byte units
    bool tfu_raster_out;        // TFU can write raster (v3dv_meta_copy.c)
    bool rcl_clear_uif_pad;     // Clear Colors Part3 carries the UIF pad (v3d_packet.xml max_ver 42)
};

inline constexpr HwInfo kHwInfo[] = {
    {42, 4096, 8, 16, 4096, 26, false, true},
    {71, 4096, 8, 16, 7680, 24, true, false},
};

constexpr const HwInfo* hw_info(uint32_t ver)
{
    for (const auto& h : kHwInfo)
        if (h.ver == ver)
            return &h;
    return nullptr;
}

constexpr bool valid_cpp(uint32_t cpp)
{
    return cpp && cpp <= 16 && !(cpp & (cpp - 1));
}

// A utile is 64 bytes: log2(w) + log2(h) = 6 - log2(cpp), w = h or w = 2h.
constexpr uint32_t utile_w_log2(uint32_t cpp)
{
    return (7 - __builtin_ctz(cpp)) / 2;
}

constexpr uint32_t utile_h_log2(uint32_t cpp)
{
    return (6 - __builtin_ctz(cpp)) / 2;
}

constexpr uint32_t utile_w(uint32_t cpp) { return 1u << utile_w_log2(cpp); }
constexpr uint32_t utile_h(uint32_t cpp) { return 1u << utile_h_log2(cpp); }
constexpr uint32_t ub_w(uint32_t cpp) { return 2 * utile_w(cpp); }
constexpr uint32_t ub_h(uint32_t cpp) { return 2 * utile_h(cpp); }

constexpr bool is_uif(Tiling t) { return t == Tiling::UifNoXor || t == Tiling::UifXor; }

// Byte offset inside a utile, x < utile_w, y < utile_h.
constexpr uint32_t utile_offset(uint32_t cpp, uint32_t x, uint32_t y)
{
    return ((y << utile_w_log2(cpp)) + x) * cpp;
}

// Byte offset inside a UIF block: utiles left-right, then top-bottom.
constexpr uint32_t ub_offset(uint32_t cpp, uint32_t x, uint32_t y)
{
    const uint32_t lw = utile_w_log2(cpp), lh = utile_h_log2(cpp);
    return ((y >> lh) & 1) * 128 + ((x >> lw) & 1) * 64 +
           utile_offset(cpp, x & ((1u << lw) - 1), y & ((1u << lh) - 1));
}

constexpr uint32_t raster_offset(uint32_t cpp, uint32_t stride, uint32_t x, uint32_t y)
{
    return y * stride + x * cpp;
}

// Only defined for a single utile row or column (width <= utile_w or height <= utile_h).
constexpr uint32_t lt_offset(uint32_t cpp, uint32_t x, uint32_t y)
{
    const uint32_t lw = utile_w_log2(cpp), lh = utile_h_log2(cpp);
    return ((x >> lw) + (y >> lh)) * kUtileBytes +
           utile_offset(cpp, x & ((1u << lw) - 1), y & ((1u << lh) - 1));
}

constexpr uint32_t ublinear_offset(uint32_t cpp, uint32_t cols, uint32_t x, uint32_t y)
{
    const uint32_t bx = x >> (utile_w_log2(cpp) + 1), by = y >> (utile_h_log2(cpp) + 1);
    return (by * cols + bx) * kUifBlockBytes + ub_offset(cpp, x, y);
}

// height_ub: column height in UIF blocks; xor_rows: 0 or the row bit flipped in odd columns.
constexpr uint32_t uif_offset(uint32_t cpp, uint32_t height_ub, uint32_t xor_rows, uint32_t x,
                              uint32_t y)
{
    const uint32_t bx = x >> (utile_w_log2(cpp) + 1);
    uint32_t by = y >> (utile_h_log2(cpp) + 1);
    const uint32_t col = bx / kUifColumnBlocks;
    if (col & 1)
        by ^= xor_rows;
    const uint32_t block = col * height_ub * kUifColumnBlocks + by * kUifColumnBlocks +
                           bx % kUifColumnBlocks;
    return block * kUifBlockBytes + ub_offset(cpp, x, y);
}

// Addressing parameters of one 2D image (one level of one layer).
struct Surface {
    Tiling tiling = Tiling::Raster;
    uint32_t cpp = 4;      // bytes per pixel or compressed block
    uint32_t stride = 0;   // bytes per row (raster), padded width * cpp otherwise
    uint32_t width = 0;    // padded width in pixels/blocks
    uint32_t height = 0;   // padded height in pixels/blocks
    uint32_t xor_rows = 16;
};

constexpr uint32_t offset_of(const Surface& s, uint32_t x, uint32_t y)
{
    switch (s.tiling) {
    case Tiling::Raster:
        return raster_offset(s.cpp, s.stride, x, y);
    case Tiling::LinearTile:
        return lt_offset(s.cpp, x, y);
    case Tiling::UBLinear1:
        return ublinear_offset(s.cpp, 1, x, y);
    case Tiling::UBLinear2:
        return ublinear_offset(s.cpp, 2, x, y);
    case Tiling::UifNoXor:
        return uif_offset(s.cpp, s.height / ub_h(s.cpp), 0, x, y);
    case Tiling::UifXor:
        return uif_offset(s.cpp, s.height / ub_h(s.cpp), s.xor_rows, x, y);
    }
    return 0;
}

constexpr uint32_t surface_size(const Surface& s)
{
    return s.tiling == Tiling::Raster ? s.stride * s.height : s.width * s.height * s.cpp;
}

enum class ImageType : uint8_t { T1D, T2D, T3D }; // cube maps: T2D with 6 layers per cube

inline constexpr uint32_t kLayoutLinear = 1u << 0;    // raster levels (linear/scanout buffers)
inline constexpr uint32_t kLayoutUifLevel0 = 1u << 1; // level 0 always UIF (shared tiled buffers)
inline constexpr uint32_t kLayoutMsaa4x = 1u << 2;    // 4x MSAA: 2x2 samples, single UIF level

struct ImageDesc {
    ImageType type = ImageType::T2D;
    uint32_t width = 1, height = 1, depth = 1; // pixels
    uint32_t layers = 1, levels = 1;
    uint32_t cpp = 4;                          // bytes per pixel or compressed block
    uint32_t block_w = 1, block_h = 1;         // compressed block size in pixels
    uint32_t flags = 0;
    uint32_t row_pitch = 0;                    // single level only: imported pitch, 0 = natural
};

struct Level {
    Tiling tiling;
    uint8_t ub_pad;           // UIF block rows added for the page cache (UIF only)
    uint32_t width, height;   // stored size in pixels/blocks (MSAA: samples)
    uint32_t padded_w, padded_h;
    uint32_t depth;           // 2D slices of this level (3D)
    uint32_t offset;          // from the image base, layer 0
    uint32_t stride;          // bytes per row of pixels/blocks
    uint32_t size;            // bytes of one 2D slice
};

struct Layout {
    uint32_t ver;
    ImageType type;
    uint32_t cpp, block_w, block_h;
    uint32_t levels, layers;
    uint32_t layer_stride;    // array/cube: mip tree distance; 3D: level 0 slice size
    uint32_t size;            // bytes of all layers and levels
    uint32_t alloc_size;      // size plus TFU readahead
    uint32_t align;           // required base alignment
    Level level[kMaxLevels];
};

// Pure function of the inputs; false for invalid or unsupported descriptions.
bool setup_layout(uint32_t ver, const ImageDesc& d, Layout& out);

constexpr uint32_t layer_offset(const Layout& l, uint32_t level, uint32_t layer)
{
    const Level& lv = l.level[level];
    return lv.offset + layer * (l.type == ImageType::T3D ? lv.size : l.layer_stride);
}

constexpr Surface level_surface(const Layout& l, uint32_t level)
{
    const Level& lv = l.level[level];
    const HwInfo* hw = hw_info(l.ver);
    return {lv.tiling, l.cpp, lv.stride, lv.padded_w, lv.padded_h, hw ? hw->xor_ub_rows : 16};
}

// UIF padded height in UIF blocks: TLB "Height in UB", TFU IIS/IOC stride.
constexpr uint32_t uif_height_ub(const Layout& l, uint32_t level)
{
    const Level& lv = l.level[level];
    return is_uif(lv.tiling) ? lv.padded_h / ub_h(l.cpp) : 0;
}

// TLB load/store "Height in UB or Stride" (v3dx_rcl.c).
constexpr uint32_t height_in_ub_or_stride(const Layout& l, uint32_t level)
{
    const Level& lv = l.level[level];
    return lv.tiling == Tiling::Raster ? lv.stride : uif_height_ub(l, level);
}

// UIF block rows beyond those covering `height` rows: TFU OPAD on 4.2 (v3dx_tfu.c).
constexpr uint32_t uif_extra_rows(const Layout& l, uint32_t level, uint32_t height)
{
    const uint32_t bh = ub_h(l.cpp);
    const uint32_t ub = uif_height_ub(l, level), used = (height + bh - 1) / bh;
    return ub > used ? ub - used : 0;
}

// 4.2 Clear Colors Part3 UIF padded height, 0 when not needed or absent (v3dx_rcl.c).
constexpr uint32_t rcl_clear_uif_pad(const Layout& l, uint32_t level, uint32_t draw_height)
{
    const HwInfo* hw = hw_info(l.ver);
    if (!hw || !hw->rcl_clear_uif_pad || !is_uif(l.level[level].tiling))
        return 0;
    return uif_extra_rows(l, level, draw_height) >= 15 ? uif_height_ub(l, level) : 0;
}

// TEXTURE_SHADER_STATE level 0 fields (v3dx_state.c).
struct TexLevel0 {
    bool strictly_uif;
    bool xor_enable;
    uint8_t ub_pad;
};

constexpr TexLevel0 tex_level0(const Layout& l)
{
    const Level& lv = l.level[0];
    const bool uif = is_uif(lv.tiling);
    return {uif, lv.tiling == Tiling::UifXor, uif ? lv.ub_pad : uint8_t(0)};
}

struct Rect {
    uint32_t x, y, w, h; // pixels/blocks
};

// CPU copies between linear rows and a tiled surface; false if the rect is outside it.
bool load_rect(const Surface& s, const void* tiled, void* dst, uint32_t dst_pitch, const Rect& r);
bool store_rect(const Surface& s, void* tiled, const void* src, uint32_t src_pitch, const Rect& r);

} // namespace fb::v3d
