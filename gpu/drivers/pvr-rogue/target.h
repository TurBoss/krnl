// PowerVR Rogue BXE-4-32 render target geometry and PBE state encodings
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace pvr::rogue {

constexpr uint32_t kTileSizePx = 16u;

constexpr uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1u) & ~(a - 1u); }
constexpr uint32_t ceil_div(uint32_t v, uint32_t d) { return v ? (v - 1u) / d + 1u : 0u; }

constexpr uint32_t next_pow2(uint32_t v) {
    if (v <= 1u) return 1u;
    --v;
    v |= v >> 1u;
    v |= v >> 2u;
    v |= v >> 4u;
    v |= v >> 8u;
    v |= v >> 16u;
    return v + 1u;
}

// Macro-tile / TPC geometry programmed into HWRTDATA_COMMON for one linear
// single-sampled colour target.
struct MtileInfo {
    uint32_t num_tiles_x = 0, num_tiles_y = 0;
    uint32_t mtile_x1 = 0, mtile_y1 = 0;
    uint32_t mtile_stride = 0;
    uint32_t te_screen = 0;
    uint32_t te_mtile1 = 0, te_mtile2 = 0;
    uint32_t tpc_size = 0;
    uint32_t rgn_header_size = 0;
    uint32_t isp_mtile_size = 0;
};

constexpr MtileInfo mtile_info(uint32_t width, uint32_t height) {
    MtileInfo m{};
    if (width == 0u || height == 0u) return m;
    m.num_tiles_x = ceil_div(width, kTileSizePx);
    m.num_tiles_y = ceil_div(height, kTileSizePx);
    m.mtile_x1 = 2u * ceil_div(m.num_tiles_x, 8u);
    m.mtile_y1 = 2u * ceil_div(m.num_tiles_y, 8u);
    const uint32_t x_tile_max = align_up(m.num_tiles_x, 2u) - 1u;
    const uint32_t y_tile_max = align_up(m.num_tiles_y, 2u) - 1u;
    m.mtile_stride = m.mtile_x1 * m.mtile_y1;
    m.te_screen = (y_tile_max << 12u) | x_tile_max;
    m.te_mtile1 = m.mtile_x1 << 18u;
    m.te_mtile2 = m.mtile_y1 << 18u;
    m.rgn_header_size = 4u * m.mtile_stride;
    m.isp_mtile_size = (m.mtile_x1 << 16u) | m.mtile_y1;
    const uint32_t nmx = 4u * m.mtile_x1, nmy = 4u * m.mtile_y1;
    const uint32_t mx = next_pow2(nmx), my = next_pow2(nmy);
    const uint32_t p2 = mx > my ? mx : my;
    m.tpc_size = align_up((p2 * p2) * 8u / 4u, 64u);
    return m;
}

// HWRTDATA_COMMON.ui32ScreenPixelMax (CR_PPP_SCREEN): x bits 0..14, y bits 16..30.
constexpr uint32_t screen_pixel_max(uint32_t width, uint32_t height) {
    return width && height ? (((height - 1u) << 16u) | (width - 1u)) : 0u;
}

// PBE channel source selectors for output memory byte N (PBE_WORD0_MRT0
// swiz_chan0..3).
enum : uint32_t {
    kPbeChan0 = 0u,
    kPbeChan1 = 1u,
    kPbeChan2 = 2u,
    kPbeChan3 = 3u,
    kPbeOne = 4u,
    kPbeZero = 5u,
};

enum : uint32_t {
    kPbePackU8U8U8U8 = 0x00u, // PBESTATE_PACKMODE (Mesa csbgen/rogue/pbestate.xml:68-119)
    kPbePackA1R5G5B5 = 0x04u,
    kPbePackA4R4G4B4 = 0x06u,
    kPbePackF16F16F16F16 = 0x0au,
    kPbePackA2R10B10G10 = 0x0eu,
    kPbePackR5G6B5 = 0x14u,
    kPbePackU8U8 = 0x23u,
    kPbePackF16F16 = 0x27u,
    kPbePackU8 = 0x2fu,
    kPbePackF16 = 0x33u,
    kPbePackF32 = 0x36u,
    kPbePackS8S8S8S8 = 0x01u,
    kPbePackU16U16U16U16 = 0x08u,
    kPbePackS16S16S16S16 = 0x09u,
    kPbePackU32U32U32U32 = 0x0bu,
    kPbePackS32S32S32S32 = 0x0cu,
    kPbePackS8S8 = 0x24u,
    kPbePackU16U16 = 0x25u,
    kPbePackS16S16 = 0x26u,
    kPbePackU32U32 = 0x28u,
    kPbePackS32S32 = 0x29u,
    kPbePackS8 = 0x30u,
    kPbePackU16 = 0x31u,
    kPbePackS16 = 0x32u,
    kPbePackU32 = 0x34u,
    kPbePackS32 = 0x35u,
};

// PBE_WORD0 gamma (bit 4): the PBE encodes the colour channels to sRGB (pbestate.xml:430-432)
constexpr uint64_t kPbeWord0Gamma = 1u << 4u;

// CR_USC_PIXEL_OUTPUT_CTRL: partition mask 0x3ff, 4th partition, width of the pixel output buffer (cr.xml:151-156,
// 1364-1372); the vendor driver uses four registers for one target. No width for more than four (no
// eight_output_registers on BXE-4-32)
constexpr uint32_t kUscPixelOutputRegs = 4u;
constexpr uint32_t usc_pixel_output_ctrl() { return 0x00001ff8u | 1u; }

// PBE_WORD0_MRT0: linear single-sampled or MSAA-downsampled colour target.
// swiz bytes are the source channels for destination memory bytes 0..3.
constexpr uint64_t pbe_word0(uint32_t stride_pixels, uint32_t swiz0, uint32_t swiz1,
                             uint32_t swiz2, uint32_t swiz3, uint32_t min_clip_x = 0u,
                             bool downsample = false) {
    const uint32_t lo = (swiz0 << 20u) | (swiz1 << 23u) | (swiz2 << 26u) |
                        (swiz3 << 29u) | ((min_clip_x & 0x3fffu) << 6u);
    const uint32_t hi = 0x02000000u | (downsample ? (1u << 19u) : 0u) |
                        (((stride_pixels ? stride_pixels - 1u : 0u) >> 1u) << 2u);
    return (uint64_t{hi} << 32u) | lo;
}

// ISP_AA register mode for MSAA sample count (1->0, 2->1, 4->2, 8->3).
constexpr uint32_t isp_aa_mode(uint32_t samples) {
    if (samples >= 8u) return 3u;
    if (samples >= 4u) return 2u;
    if (samples >= 2u) return 1u;
    return 0u;
}

// PowerVR Rogue rectangular Morton (Z-order) twiddle index for 2D textures:
// interleaves bits up to min(w, h) (x in bit 1, y in bit 0 for PowerVR TPU),
// then places remaining high bits of the larger dimension above.
constexpr uint32_t morton_2d(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    uint32_t idx = 0u;
    uint32_t bit = 0u;
    uint32_t shift = 0u;
    uint32_t mw = w > 1u ? next_pow2(w) : 1u;
    uint32_t mh = h > 1u ? next_pow2(h) : 1u;
    while (mw > 1u || mh > 1u) {
        if (mh > 1u) {
            idx |= ((y >> bit) & 1u) << shift++;
            mh >>= 1u;
        }
        if (mw > 1u) {
            idx |= ((x >> bit) & 1u) << shift++;
            mw >>= 1u;
        }
        ++bit;
    }
    return idx;
}

constexpr uint64_t twiddled_2d_size(uint32_t w, uint32_t h, uint32_t bpp) {
    return uint64_t{next_pow2(w)} * next_pow2(h) * bpp;
}

// 3D twiddle index in a w x h x d level (powers of two, each at least 4): 4x4x4 cubes in y, x, z bit order, in a cube
// the four z slices one after another, each 2D twiddled (Mesa pco/usclib/tex.cl:153-212)
constexpr uint32_t morton_3d(uint32_t x, uint32_t y, uint32_t z, uint32_t w, uint32_t h, uint32_t d) {
    uint32_t cube = 0u, shift = 0u;
    for (uint32_t bit = 0u, mw = w / 4u, mh = h / 4u, md = d / 4u; mw > 1u || mh > 1u || md > 1u; ++bit) {
        if (mh > 1u) cube |= ((y >> (bit + 2u)) & 1u) << shift++, mh >>= 1u;
        if (mw > 1u) cube |= ((x >> (bit + 2u)) & 1u) << shift++, mw >>= 1u;
        if (md > 1u) cube |= ((z >> (bit + 2u)) & 1u) << shift++, md >>= 1u;
    }
    return cube * 64u + (z & 3u) * 16u + morton_2d(x & 3u, y & 3u, 4u, 4u);
}

inline void twiddle_2d_copy(uint8_t* dst, const uint8_t* src, uint32_t w, uint32_t h,
                            uint32_t src_pitch, uint32_t bpp) {
    const uint32_t pw = next_pow2(w), ph = next_pow2(h);
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* row = src + uint64_t{y} * src_pitch;
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t idx = morton_2d(x, y, pw, ph);
            __builtin_memcpy(dst + uint64_t{idx} * bpp, row + uint64_t{x} * bpp, bpp);
        }
    }
}

inline void detwiddle_2d_copy(uint8_t* dst, const uint8_t* src, uint32_t w, uint32_t h,
                              uint32_t dst_pitch, uint32_t bpp) {
    const uint32_t pw = next_pow2(w), ph = next_pow2(h);
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t* row = dst + uint64_t{y} * dst_pitch;
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t idx = morton_2d(x, y, pw, ph);
            __builtin_memcpy(row + uint64_t{x} * bpp, src + uint64_t{idx} * bpp, bpp);
        }
    }
}

// PBE_WORD0_MRT0 swizzles for the gpu-srv linear formats (memory byte order).
constexpr uint64_t pbe_word0_rgba8(uint32_t stride_pixels, uint32_t min_clip_x = 0u) {
    return pbe_word0(stride_pixels, kPbeChan0, kPbeChan1, kPbeChan2, kPbeChan3, min_clip_x);
}
constexpr uint64_t pbe_word0_bgra8(uint32_t stride_pixels, uint32_t min_clip_x = 0u) {
    return pbe_word0(stride_pixels, kPbeChan2, kPbeChan1, kPbeChan0, kPbeChan3, min_clip_x);
}

// PBE_WORD1_MRT0: crop extents of a linear 2D target (inclusive).
constexpr uint64_t pbe_word1(uint32_t width, uint32_t height, uint32_t min_y = 0u) {
    if (!width || !height) return 0u;
    const uint32_t max_x = width - 1u, max_y = height - 1u;
    const uint32_t lo = (max_y & 0x3fffu) | ((min_y & 0x3fffu) << 14u);
    const uint32_t hi = (max_x & 0x3fffu);
    return (uint64_t{hi} << 32u) | lo;
}

// PBESTATE_STATE_WORD0/1 embedded in the pixel-event PDS data and EOT USC
// code: linear U8U8U8U8 UNORM target address (4-byte aligned, 40-bit).
constexpr uint32_t pbe_state_word0(uint64_t va) {
    return static_cast<uint32_t>(va >> 2u);
}
// Source format bit 19 (1: 8 bits per channel, 0: F16; F32 packmodes imply F32, Mesa sets 1), norm bit 13, packmode
// bits 7..12 (pbestate.xml:354-372, Mesa pvr_arch_job_common.c:38-79)
constexpr uint32_t pbe_state_word1(uint64_t va, uint32_t packmode = kPbePackU8U8U8U8, bool src8 = true, bool norm = true) {
    return (src8 ? 1u << 19u : 0u) | (norm ? 1u << 13u : 0u) | ((packmode & 0x3fu) << 7u) |
           static_cast<uint32_t>((va >> 34u) & 0x3fu);
}
constexpr uint32_t pbe_state_word1_mrt(uint64_t va, uint32_t mrt_index,
                                       uint32_t source_pos, bool wide_src = false) {
    return (wide_src ? (1u << 19u) : 0u) |
           ((mrt_index & 7u) << 16u) |
           ((source_pos & 3u) << 14u) |
           0x00002000u |
           static_cast<uint32_t>((va >> 34u) & 0x3fu);
}

// ISP depth-bias table entry (three IEEE-754 float32 words: units, factor, clamp).
struct DepthBiasEntry {
    uint32_t units = 0u, factor = 0u, clamp = 0u;
};
inline DepthBiasEntry depth_bias_entry(float units, float factor, float clamp) {
    DepthBiasEntry e{};
    __builtin_memcpy(&e.units, &units, 4u);
    __builtin_memcpy(&e.factor, &factor, 4u);
    __builtin_memcpy(&e.clamp, &clamp, 4u);
    return e;
}

// TA_STATE_ISPDBSC: scissor index in bits 0..15, depth-bias index in bits 16..31.
constexpr uint32_t isp_dbsc_word(uint32_t scindex, uint32_t dbindex = 0u) {
    return (scindex & 0xffffu) | ((dbindex & 0xffffu) << 16u);
}

// TA_STATE_ISPCTL bitfields for scissor, depth-bias, two-sided stencil, and
// occlusion queries (visreg bits 0..13, visbool bit 14, vistest bit 15,
// scenable bit 16, dbenable bit 17, bpres bit 18, two_sided bit 19).
constexpr uint32_t kIspCtlVisBool   = 1u << 14u;
constexpr uint32_t kIspCtlVisTest   = 1u << 15u;
constexpr uint32_t kIspCtlScEnable  = 1u << 16u;
constexpr uint32_t kIspCtlDbEnable  = 1u << 17u;
constexpr uint32_t kIspCtlBPres     = 1u << 18u;
constexpr uint32_t kIspCtlTwoSided  = 1u << 19u;

constexpr uint32_t isp_ocquery_bits(uint32_t visreg, bool boolean = false) {
    return kIspCtlVisTest | (boolean ? kIspCtlVisBool : 0u) | (visreg & 0x3fffu);
}

// TA_STATE_STREAM_OUT0/1/2 (VCE transform feedback / stream-out descriptors).
constexpr uint32_t stream_out_size_word(uint32_t s0_dwords, uint32_t s1_dwords = 0u,
                                        uint32_t s2_dwords = 0u, uint32_t s3_dwords = 0u) {
    return (s0_dwords & 0xffu) | ((s1_dwords & 0xffu) << 8u) |
           ((s2_dwords & 0xffu) << 16u) | ((s3_dwords & 0xffu) << 24u);
}
constexpr uint32_t stream_out_prog_word1(uint32_t pds_data_16b, uint32_t pds_temp_16b,
                                         bool sync = false) {
    return (sync ? (1u << 10u) : 0u) | ((pds_data_16b & 0x3fu) << 4u) | (pds_temp_16b & 0xfu);
}
constexpr uint32_t stream_out_prog_word2(uint32_t pds_data_addr) {
    return pds_data_addr & 0xFFFFFFF0u;
}

// IPF scissor table entry (two 32-bit words): x/y min/max are inclusive min
// and exclusive max in pixels.
constexpr uint32_t scissor_word0(uint32_t x0, uint32_t x1) {
    return ((x0 & 0xffffu) << 16u) | (x1 & 0xffffu);
}
constexpr uint32_t scissor_word1(uint32_t y0, uint32_t y1) {
    return ((y0 & 0xffffu) << 16u) | (y1 & 0xffffu);
}

// TA_REGION_CLIP0/1: block-aligned region clip (mode=OUTSIDE, 16-pixel blocks
// for the BXE 16x16 tile geometry), as programmed by the vendor driver.
constexpr uint32_t region_clip_align = 16u;
constexpr uint32_t region_clip0(uint32_t x, uint32_t w) {
    const uint32_t left = x / region_clip_align;
    const uint32_t right = w ? ceil_div(x + w, region_clip_align) - 1u : 0u;
    return 0x80000000u | ((left & 0x1ffu) << 16u) | (right & 0x1ffu);
}
constexpr uint32_t region_clip1(uint32_t y, uint32_t h) {
    const uint32_t top = y / region_clip_align;
    const uint32_t bottom = h ? ceil_div(y + h, region_clip_align) - 1u : 0u;
    return ((top & 0x1ffu) << 16u) | (bottom & 0x1ffu);
}

// ISP front/back ISPA word: depth comparison at bits 17..19, depth write
// disable at bit 21, stencil reference in bits 0..7.  With depth test off the
// baseline is ALWAYS with depth writes disabled.
constexpr uint32_t ispa_word(uint8_t depth_func, bool depth_test, bool depth_write,
                             uint8_t stencil_ref) {
    uint32_t v = 0x002e0000u; // ALWAYS, depth write disabled
    if (depth_test) {
        v = (uint32_t{depth_func & 7u} << 17u) |
            (depth_write ? 0u : (1u << 21u));
    }
    return v | (uint32_t{stencil_ref} & 0xffu);
}

// ISP ISPB word with stencil testing disabled: compare ALWAYS, all ops KEEP,
// both masks zero.
constexpr uint32_t kIspbStencilOff = 0x0e000000u;

// ISP front/back ISPB word: compare func bits 25..27, fail/zfail/zpass
// ops at 22..24/19..21/16..18, value mask bits 8..15, write mask bits 0..7.
constexpr uint32_t ispb_word(uint8_t func, uint8_t fail, uint8_t zfail,
                             uint8_t zpass, uint8_t mask, uint8_t writemask) {
    return ((uint32_t{func} & 7u) << 25u) |
           ((uint32_t{fail} & 7u) << 22u) |
           ((uint32_t{zfail} & 7u) << 19u) |
           ((uint32_t{zpass} & 7u) << 16u) |
           (uint32_t{mask} << 8u) |
           uint32_t{writemask};
}

// ISP_ZLSCTL: tile counts, depth format (0 F32Z, 1 24BITINT, 2 16BITINT),
// depth and force load/store bits, and packed D24S8 stencil load/store.
constexpr uint64_t zls_word(uint32_t tiles_x, uint32_t tiles_y, uint32_t zfmt,
                            bool stencil) {
    uint64_t v = (uint64_t{tiles_x ? tiles_x - 1u : 0u} << 3u) |
                 (uint64_t{tiles_y ? tiles_y - 1u : 0u} << 27u);
    v |= (uint64_t{zfmt & 3u} << 23u) | (uint64_t{zfmt & 3u} << 25u);
    v |= (uint64_t{1} << 15u) | (uint64_t{1} << 19u); // zloaden/zstoreen
    v |= (uint64_t{1} << 1u) | (uint64_t{1} << 2u);   // forcezload/forcezstore
    if (stencil) v |= (uint64_t{1} << 14u) | (uint64_t{1} << 18u); // sloaden/sstoreen
    return v;
}

// Packed Z24S8 clear: clear the low 24 depth bits when clear_depth is set,
// merge the high 8 stencil bits with smask when nonzero, preserving the
// opposite aspect.
constexpr uint32_t z24s8_clear_word(uint32_t old, bool clear_depth,
                                    uint32_t depth24, uint8_t stencil,
                                    uint8_t smask) {
    uint32_t w = old;
    if (clear_depth) w = (w & 0xff000000u) | (depth24 & 0xffffffu);
    if (smask) {
        const uint32_t hi = (((old >> 24u) & 0xffu) & ~uint32_t{smask}) |
                            (uint32_t{stencil} & smask);
        w = (w & 0x00ffffffu) | (hi << 24u);
    }
    return w;
}

// Hardware texture descriptor constants (TEXSTATE_IMAGE_WORD0/1 and
// TEXSTATE_SAMPLER_WORD0; Mesa csbgen rogue/texstate.xml).
enum : uint32_t {
    kTexFmtU8 = 0u,
    kTexFmtS8 = 1u,
    kTexFmtS8S8 = 8u,
    kTexFmtS16 = 10u,
    kTexFmtS8S8S8S8 = 13u,
    kTexFmtS16S16 = 16u,
    kTexFmtU32 = 24u,
    kTexFmtS32 = 25u,
    kTexFmtS16S16S16S16 = 30u,
    kTexFmtU32U32 = 35u,
    kTexFmtS32S32 = 36u,
    kTexFmtU32U32U32U32 = 62u,
    kTexFmtS32S32S32S32 = 63u,
    kTexFmtA4R4G4B4 = 2u,
    kTexFmtA1R5G5B5 = 4u,
    kTexFmtR5G6B5 = 5u,
    kTexFmtU8U8 = 7u,
    kTexFmtU16 = 9u,
    kTexFmtF16 = 11u,
    kTexFmtU8U8U8U8 = 12u,
    kTexFmtA2R10G10B10 = 14u,
    kTexFmtU16U16 = 15u,
    kTexFmtF16F16 = 17u,
    kTexFmtF32 = 18u,
    kTexFmtSE9995 = 26u,
    kTexFmtF11F11F10 = 27u,
    kTexFmtF16F16F16F16 = 28u,
    kTexFmtU16U16U16U16 = 29u,
    kTexFmtF32F32 = 34u,
    kTexFmtF32F32F32F32 = 61u,
    // Compressed formats (TEXSTATE_FORMAT_COMPRESSED).
    kTexFmtAstc4x4 = 0u,
    kTexFmtAstc8x8 = 7u,
    kTexFmtBc1 = 44u,
    kTexFmtBc2 = 45u,
    kTexFmtBc3 = 46u,
    kTexFmtBc4U = 47u,
    kTexFmtBc4S = 48u,
    kTexFmtBc5U = 49u,
    kTexFmtBc5S = 50u,
    kTexFmtBc6hU = 51u,
    kTexFmtBc6hS = 52u,
    kTexFmtBc7 = 53u,
    kTexFmtEtc2Rgb = 68u,
    kTexFmtEtc2Rgba = 69u,
    kTexFmtEtc2PunchthroughA = 70u,
    kTexFmtEacR11U = 71u,
    kTexFmtEacR11S = 72u,
    kTexFmtEacRg11U = 73u,
    kTexFmtEacRg11S = 74u,
    kTexGammaNone = 0u,
    kTexGammaSrgb = 1u,
    kTexSwizSrc0 = 0u,
    kTexSwizSrc1 = 1u,
    kTexSwizSrc2 = 2u,
    kTexSwizSrc3 = 3u,
    kTexSwizOne = 4u,
    kTexSwizZero = 5u,
    kTexWrapRepeat = 0u,
    kTexWrapFlip = 1u,
    kTexWrapClampToEdge = 2u,
    kTexWrapFlipOnceThenClamp = 3u,
    kTexWrapClampToBorder = 4u,
    kTexWrapOglClamp = 5u,
    kTexFilterPoint = 0u,
    kTexFilterLinear = 1u,
    kTexSamplerZeroBias = 4095u, // 5.8 signed fixed point encodes 0.0
    kTexType1D = 0u,
    kTexType2D = 1u,
    kTexType3D = 2u,
    kTexTypeCube = 3u,
    kTexTypeStride = 4u,
    kTexTypePageTile = 5u,
    kTexTypeBuffer = 6u,
    kTexAnisoDisabled = 0u,
    kTexAniso2x = 1u,
    kTexAniso4x = 2u,
    kTexAniso8x = 3u,
    kTexAniso16x = 4u,
};

// Colour target formats and the USC output the PBE packs them from (Mesa pvr_arch_formats.c:197-262
// pvr_pbe_format_table, accumulation formats; source format pvr_arch_job_common.c:38-79): U8 per channel in one
// register, F16 per channel (sRGB, 10-bit and half float targets) in one or two registers, raw F32
enum class RtFmt : uint8_t { kRgba8, kBgra8, kB5G6R5, kB4G4R4A4, kB5G5R5A1, kR8, kR8G8, kRgb10A2, kR16F, kRg16F, kRgba16F,
                             kSrgba8, kSbgra8, kR32F, kR8UI, kR8I, kRg8UI, kRg8I, kRgba8UI, kRgba8I,
                             kR16UI, kR16I, kRg16UI, kRg16I, kRgba16UI, kRgba16I, kR32UI,
                             kR32I, kRg32UI, kRg32I, kRgba32UI, kRgba32I, kRgb10A2UI };
// kInt: integer fields packed by the program, stored raw from the 8 bits per channel source (Mesa
// pvr_arch_job_common.c:50, pco_nir_pvfio.c pack_to_format)
enum class RtSrc : uint8_t { kU8, kF16, kF32, kInt };
struct RtFormat {
    uint32_t packmode, bpp;
    uint8_t pbe_swiz[4]; // memory field k, counted from the low bits, takes this source channel (kPbeChan0.., one, zero)
    uint32_t tex_fmt;    // the target sampled by the background load-op
    uint8_t tex_swiz[4]; // logical R, G, B, A from these texture channels
    bool alpha_msb;
    bool logic_ok;       // 8-bit unorm channels or integer: logic ops on the packed output are exact
    RtSrc src = RtSrc::kU8;
    uint8_t chans = 4u;  // channels in the output registers
    bool norm = true;    // fixed point: the colour and blend constants are clamped to [0, 1]
    bool gamma = false;  // sRGB: encoded by the PBE, decoded by the load-op's texture state
    bool is_float = false;
    uint8_t bits = 0;    // kInt: bits per field (10: 10, 10, 10, 2)
};
constexpr RtFormat rt_format(RtFmt f) {
    constexpr uint8_t O = kPbeOne, Z = kPbeZero;
    using S = RtSrc;
    switch (f) {
    case RtFmt::kBgra8: return {kPbePackU8U8U8U8, 4u, {2, 1, 0, 3}, kTexFmtU8U8U8U8, {2, 1, 0, 3}, true, true};
    case RtFmt::kB5G6R5: return {kPbePackR5G6B5, 2u, {2, 1, 0, O}, kTexFmtR5G6B5, {2, 1, 0, O}, false, false};
    case RtFmt::kB4G4R4A4: return {kPbePackA4R4G4B4, 2u, {2, 1, 0, 3}, kTexFmtA4R4G4B4, {2, 1, 0, 3}, true, false};
    case RtFmt::kB5G5R5A1: return {kPbePackA1R5G5B5, 2u, {2, 1, 0, 3}, kTexFmtA1R5G5B5, {2, 1, 0, 3}, true, false};
    case RtFmt::kR8: return {kPbePackU8, 1u, {0, Z, Z, Z}, kTexFmtU8, {0, Z, Z, O}, false, true};
    case RtFmt::kR8G8: return {kPbePackU8U8, 2u, {0, 1, Z, Z}, kTexFmtU8U8, {0, 1, Z, O}, false, true};
    case RtFmt::kRgb10A2:
        return {kPbePackA2R10B10G10, 4u, {0, 1, 2, 3}, kTexFmtA2R10G10B10, {0, 1, 2, 3}, true, false, S::kF16, 4u};
    case RtFmt::kR16F: return {kPbePackF16, 2u, {0, Z, Z, Z}, kTexFmtF16, {0, Z, Z, O}, false, false, S::kF16, 1u, false, false, true};
    case RtFmt::kRg16F:
        return {kPbePackF16F16, 4u, {0, 1, Z, Z}, kTexFmtF16F16, {0, 1, Z, O}, false, false, S::kF16, 2u, false, false, true};
    case RtFmt::kRgba16F:
        return {kPbePackF16F16F16F16, 8u, {0, 1, 2, 3}, kTexFmtF16F16F16F16, {0, 1, 2, 3}, true, false, S::kF16, 4u, false, false, true};
    case RtFmt::kSrgba8:
        return {kPbePackU8U8U8U8, 4u, {0, 1, 2, 3}, kTexFmtU8U8U8U8, {0, 1, 2, 3}, true, false, S::kF16, 4u, true, true};
    case RtFmt::kSbgra8:
        return {kPbePackU8U8U8U8, 4u, {2, 1, 0, 3}, kTexFmtU8U8U8U8, {2, 1, 0, 3}, true, false, S::kF16, 4u, true, true};
    case RtFmt::kR32F: return {kPbePackF32, 4u, {0, Z, Z, Z}, kTexFmtF32, {0, Z, Z, O}, false, false, S::kF32, 1u, false, false, true};
    // integer: the load-op reads the packed words raw (U8, U16, U32.. with fcnorm clear)
    case RtFmt::kR8UI:
        return {kPbePackU8, 1u, {0, Z, Z, Z}, kTexFmtU8, {0, Z, Z, O}, false, true, S::kInt, 1u, false, false, false, 8u};
    case RtFmt::kR8I:
        return {kPbePackS8, 1u, {0, Z, Z, Z}, kTexFmtU8, {0, Z, Z, O}, false, true, S::kInt, 1u, false, false, false, 8u};
    case RtFmt::kRg8UI:
        return {kPbePackU8U8, 2u, {0, 1, Z, Z}, kTexFmtU16, {0, Z, Z, O}, false, true, S::kInt, 2u, false, false, false, 8u};
    case RtFmt::kRg8I:
        return {kPbePackS8S8, 2u, {0, 1, Z, Z}, kTexFmtU16, {0, Z, Z, O}, false, true, S::kInt, 2u, false, false, false, 8u};
    case RtFmt::kRgba8UI:
        return {kPbePackU8U8U8U8, 4u, {0, 1, 2, 3}, kTexFmtU32, {0, Z, Z, O}, false, true, S::kInt, 4u, false, false, false, 8u};
    case RtFmt::kRgba8I:
        return {kPbePackS8S8S8S8, 4u, {0, 1, 2, 3}, kTexFmtU32, {0, Z, Z, O}, false, true, S::kInt, 4u, false, false, false, 8u};
    case RtFmt::kR16UI:
        return {kPbePackU16, 2u, {0, Z, Z, Z}, kTexFmtU16, {0, Z, Z, O}, false, true, S::kInt, 1u, false, false, false, 16u};
    case RtFmt::kR16I:
        return {kPbePackS16, 2u, {0, Z, Z, Z}, kTexFmtU16, {0, Z, Z, O}, false, true, S::kInt, 1u, false, false, false, 16u};
    case RtFmt::kRg16UI:
        return {kPbePackU16U16, 4u, {0, 1, Z, Z}, kTexFmtU32, {0, Z, Z, O}, false, true, S::kInt, 2u, false, false, false, 16u};
    case RtFmt::kRg16I:
        return {kPbePackS16S16, 4u, {0, 1, Z, Z}, kTexFmtU32, {0, Z, Z, O}, false, true, S::kInt, 2u, false, false, false, 16u};
    case RtFmt::kRgba16UI:
        return {kPbePackU16U16U16U16, 8u, {0, 1, 2, 3}, kTexFmtU32U32, {0, 1, Z, O}, false, true, S::kInt, 4u, false, false, false, 16u};
    case RtFmt::kRgba16I:
        return {kPbePackS16S16S16S16, 8u, {0, 1, 2, 3}, kTexFmtU32U32, {0, 1, Z, O}, false, true, S::kInt, 4u, false, false, false, 16u};
    case RtFmt::kR32UI:
        return {kPbePackU32, 4u, {0, Z, Z, Z}, kTexFmtU32, {0, Z, Z, O}, false, true, S::kInt, 1u, false, false, false, 32u};
    case RtFmt::kR32I:
        return {kPbePackS32, 4u, {0, Z, Z, Z}, kTexFmtU32, {0, Z, Z, O}, false, true, S::kInt, 1u, false, false, false, 32u};
    case RtFmt::kRg32UI:
        return {kPbePackU32U32, 8u, {0, 1, Z, Z}, kTexFmtU32U32, {0, 1, Z, O}, false, true, S::kInt, 2u, false, false, false, 32u};
    case RtFmt::kRg32I:
        return {kPbePackS32S32, 8u, {0, 1, Z, Z}, kTexFmtU32U32, {0, 1, Z, O}, false, true, S::kInt, 2u, false, false, false, 32u};
    case RtFmt::kRgba32UI:
        return {kPbePackU32U32U32U32, 16u, {0, 1, 2, 3}, kTexFmtU32U32U32U32, {0, 1, 2, 3}, true, true, S::kInt, 4u, false, false, false, 32u};
    case RtFmt::kRgba32I:
        return {kPbePackS32S32S32S32, 16u, {0, 1, 2, 3}, kTexFmtU32U32U32U32, {0, 1, 2, 3}, true, true, S::kInt, 4u, false, false, false, 32u};
    case RtFmt::kRgb10A2UI:
        return {kPbePackA2R10B10G10, 4u, {0, 1, 2, 3}, kTexFmtU32, {0, Z, Z, O}, false, true, S::kInt, 4u, false, false, false, 10u};
    default: return {kPbePackU8U8U8U8, 4u, {0, 1, 2, 3}, kTexFmtU8U8U8U8, {0, 1, 2, 3}, true, true};
    }
}
// Output registers of a target: F16 holds two channels per register
constexpr uint32_t rt_out_dwords(const RtFormat& f) {
    return f.src == RtSrc::kF16 ? (f.chans + 1u) / 2u : f.src == RtSrc::kInt && f.bpp > 4u ? f.bpp / 4u : 1u;
}

// Output registers of n targets in order, first fit, two-register targets at even registers (Mesa pvr_arch_mrt.c:56-80);
// false when they do not fit the pixel output buffer
constexpr bool rt_out_regs(const RtFmt* fmts, uint32_t n, uint8_t* regs) {
    uint32_t used = 0;
    for (uint32_t t = 0; t < n; ++t) {
        const uint32_t size = rt_out_dwords(rt_format(fmts[t])), step = size == 2u ? 2u : 1u, mask = (1u << size) - 1u;
        uint32_t r = 0;
        while (r + size <= kUscPixelOutputRegs && (used >> r & mask)) r += step;
        if (r + size > kUscPixelOutputRegs) return false;
        used |= mask << r, regs[t] = static_cast<uint8_t>(r);
    }
    return true;
}

// Linear target rows: whole pixels, the PBE line stride counts pairs of pixels, the texture stride of the load-op 15
// bits; addresses in 32-bit units
constexpr bool target_layout_ok(RtFmt f, uint32_t width, uint32_t pitch, uint64_t va) {
    const uint32_t bpp = rt_format(f).bpp, px = pitch / bpp;
    return pitch % bpp == 0u && px >= width && px % 2u == 0u && px && px <= 0x8000u && (va & 3u) == 0u && (va >> 40) == 0u;
}

// Typed texture IMAGE_WORD0 (64-bit): supports 1D, 2D, 3D, Cube, and Stride
// layouts, channel swizzles, width/height minus one, samples, and gamma.
constexpr uint64_t tex_image_word0_typed(uint32_t textype, uint32_t width, uint32_t height,
                                         uint32_t texformat, uint32_t swiz0, uint32_t swiz1,
                                         uint32_t swiz2, uint32_t swiz3, uint32_t minlod = 0u,
                                         uint32_t samples = 0u, uint32_t gamma = 0u) {
    return uint64_t{textype & 7u} | (uint64_t{gamma & 3u} << 3u) | (uint64_t{swiz3 & 7u} << 5u) |
           (uint64_t{swiz2 & 7u} << 8u) | (uint64_t{swiz1 & 7u} << 11u) |
           (uint64_t{swiz0 & 7u} << 14u) | (uint64_t{minlod & 0x3ffu} << 17u) |
           (uint64_t{texformat & 0x7fu} << 27u) |
           (uint64_t{(width ? width - 1u : 0u) & 0x3fffu} << 34u) |
           (uint64_t{(height ? height - 1u : 0u) & 0x3fffu} << 48u) |
           (uint64_t{samples & 3u} << 62u);
}

// Linear texture IMAGE_WORD0 (64-bit): STRIDE layout (textype=4), linear
// U8U8U8U8/etc format, channel swizzles, width/height minus one, samples.
// swiz0..3 select the source channel for output components 0..3
// (R,G,B,A); 4 = one, 5 = zero.
constexpr uint64_t tex_image_word0(uint32_t width, uint32_t height, uint32_t texformat,
                                   uint32_t swiz0, uint32_t swiz1, uint32_t swiz2,
                                   uint32_t swiz3, uint32_t minlod = 0u,
                                   uint32_t samples = 0u, uint32_t gamma = 0u) {
    return tex_image_word0_typed(kTexTypeStride, width, height, texformat,
                                 swiz0, swiz1, swiz2, swiz3, minlod, samples, gamma);
}

// Non-stride IMAGE_WORD1 (64-bit) for 1D, 2D, 3D, and Cube textures:
// num_mip_levels in bits 0..3, 3D depth-1 in bits 4..14, mipmaps_present bit 15,
// 4-byte aligned texaddr in bits 16..53, border bit 58, alpha_msb bit 59,
// baselevel in bits 60..63.
constexpr uint64_t tex_image_word1_layered(uint64_t gpu_va, uint32_t depth = 1u,
                                           uint32_t num_mip_levels = 1u,
                                           uint32_t base_level = 0u,
                                           bool alpha_msb = true,
                                           bool mipmaps_present = false,
                                           bool border = false) {
    const uint64_t texaddr = (gpu_va >> 2u) & ((uint64_t{1} << 38u) - 1u);
    return uint64_t{num_mip_levels & 0xfu} |
           (uint64_t{(depth ? depth - 1u : 0u) & 0x7ffu} << 4u) |
           (mipmaps_present ? (uint64_t{1} << 15u) : 0ull) |
           (texaddr << 16u) |
           (border ? (uint64_t{1} << 58u) : 0ull) |
           (alpha_msb ? (uint64_t{1} << 59u) : 0ull) |
           (uint64_t{base_level & 0xfu} << 60u);
}

// Linear STRIDE_IMAGE_WORD1 (64-bit): row stride in pixels minus one (15
// bits, so stride_px <= 32768), mipmaps_present bit 15, 4-byte aligned texture
// address in 32-bit units, alpha MSB flag for RGBA8/BGRA8 byte order, and the
// number of mip levels accessible from the base level (4 bits).
constexpr uint64_t tex_image_word1(uint32_t stride_px, uint64_t gpu_va,
                                   bool alpha_msb, uint32_t num_mip_levels = 1u,
                                   bool mipmaps_present = false) {
    const uint64_t texaddr = (gpu_va >> 2u) & ((uint64_t{1} << 38u) - 1u);
    return (uint64_t{(stride_px ? stride_px - 1u : 0u) & 0x7fffu}) |
           (mipmaps_present ? (uint64_t{1} << 15u) : 0ull) |
           (texaddr << 16u) | (alpha_msb ? (uint64_t{1} << 59u) : 0ull) |
           (uint64_t{num_mip_levels & 0xfu} << 60u);
}

// TEXSTATE_SAMPLER_WORD0 (64-bit, normalized coordinates, first milestone).
constexpr uint64_t tex_sampler_word0(uint32_t dadjust, uint32_t minlod, uint32_t maxlod,
                                     uint32_t magfilter, uint32_t minfilter,
                                     uint32_t mipfilter, uint32_t addrmode_u,
                                     uint32_t addrmode_v, uint32_t addrmode_w = 0u,
                                     uint32_t bordercolor = 0u, uint32_t compare = 0u,
                                     bool lumakey = false, bool lumakey_alphamult = false,
                                     bool non_normalized = false, uint32_t anisoctl = 0u) {
    return (uint64_t{dadjust & 0x1fffu}) |
           (uint64_t{minlod & 0x3ffu} << 13u) |
           (uint64_t{maxlod & 0x3ffu} << 23u) |
           (uint64_t{anisoctl & 7u} << 33u) |
           (uint64_t{magfilter & 3u} << 36u) |
           (uint64_t{minfilter & 3u} << 38u) |
           (uint64_t{mipfilter & 1u} << 40u) |
           (uint64_t{addrmode_u & 7u} << 41u) |
           (uint64_t{addrmode_v & 7u} << 44u) |
           (lumakey ? (uint64_t{1} << 47u) : 0ull) |
           (lumakey_alphamult ? (uint64_t{1} << 48u) : 0ull) |
           (non_normalized ? (uint64_t{1} << 49u) : 0ull) |
           (uint64_t{bordercolor & 0x3fu} << 50u) |
           (uint64_t{addrmode_w & 7u} << 56u) |
           (uint64_t{compare & 7u} << 59u);
}

// TA_STATE PPP data word layout after inserting TA_STATE_ISPDBSC and
// TA_STATE_PDS_TEXTUREDATABASE into the captured baseline (data starts at
// PPP+0x04; main VDM update covers 21 words at +0x04..+0x54).
constexpr uint32_t kPppHeaderOff = 0x04u;
constexpr uint32_t kPppIspCtlOff = 0x08u;
constexpr uint32_t kPppFrontIspaOff = 0x0cu;
constexpr uint32_t kPppFrontIspbOff = 0x10u;
constexpr uint32_t kPppBackIspaOff = 0x14u;
constexpr uint32_t kPppBackIspbOff = 0x18u;
constexpr uint32_t kPppIspDbscOff = 0x1cu;
constexpr uint32_t kPppPdsShaderBaseOff = 0x20u;
constexpr uint32_t kPppPdsTexUnicodeBaseOff = 0x24u;
constexpr uint32_t kPppPdsSizeInfo1Off = 0x28u;
constexpr uint32_t kPppPdsSizeInfo2Off = 0x2cu;
constexpr uint32_t kPppPdsVaryingBaseOff = 0x30u;
constexpr uint32_t kPppPdsTextureDataBaseOff = 0x34u;
constexpr uint32_t kPppRegionClip0Off = 0x38u;
constexpr uint32_t kPppRegionClip1Off = 0x3cu;
constexpr uint32_t kPppOutputSelOff = 0x40u;
constexpr uint32_t kPppVarying0Off = 0x44u;
constexpr uint32_t kPppVarying1Off = 0x48u;
constexpr uint32_t kPppVarying2Off = 0x4cu;
constexpr uint32_t kPppPppCtrlOff = 0x50u;
constexpr uint32_t kPppStreamOut0Off = 0x54u;
constexpr uint32_t kPppTerminateHeaderOff = 0x58u;
constexpr uint32_t kPppTerminate0Off = 0x5cu;
constexpr uint32_t kPppTerminate1Off = 0x60u;
constexpr uint32_t kPppBytes = 0x64u;
constexpr uint32_t kPppMainUpdateWords = 21u; // +0x04..+0x54 inclusive
constexpr uint32_t kPppHeaderPresIspDbsc = 1u << 5u;
constexpr uint32_t kPppHeaderPresPdsStatePtr2 = 1u << 8u;
constexpr uint32_t kPppSizeInfoTextureStateShift = 16u;
constexpr uint32_t kPppSizeInfo2UscSharedShift = 23u;

// TA_STATE_TERMINATE0/1: 32x32-pixel block render range for the PPP
// termination update (full target, render_target 0).
struct PppTerminate {
    uint32_t word0 = 0, word1 = 0;
};
constexpr PppTerminate ppp_terminate(uint32_t width, uint32_t height, uint32_t clip_left = 0u,
                                     uint32_t clip_top = 0u, uint32_t rta_layer = 0u) {
    PppTerminate t{};
    if (!width || !height) return t;
    const uint32_t right = ceil_div(width, 32u) - 1u;
    const uint32_t bottom = ceil_div(height, 32u) - 1u;
    t.word0 = ((right & 0x1ffu) << 18u) | ((clip_top & 0x1ffu) << 9u) | (bottom & 0x1ffu);
    t.word1 = ((clip_left & 0x1ffu) << 23u) | (rta_layer & 0x7ffu);
    return t;
}

} // namespace pvr::rogue
