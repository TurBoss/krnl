// PowerVR SGX535 / SGX540 ISP, MTE, Blend, Sampler, and PDS State Builders
// Ported 1:1 from sgx_state.c, xpsb_pds.c, and xpsb_frame.c of the open-source SGX535 driver.
// Completely bus-, display-, and OS-agnostic (freestanding C++20).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/pvr-sgx/core.h"
#include <stddef.h>
#include <stdint.h>

namespace pvr::sgx {

// --- Hardware Surface Formats (EURASIA_PDS_DOUTT1_TEXFORMAT_*) ---
constexpr uint32_t kFmtA8         = 0x00u;
constexpr uint32_t kFmt4444       = 0x02u;
constexpr uint32_t kFmt1555       = 0x04u;
constexpr uint32_t kFmt565        = 0x05u;
constexpr uint32_t kFmtAl88       = 0x07u;
constexpr uint32_t kFmtU16        = 0x09u;
constexpr uint32_t kFmtS16        = 0x0Au;
constexpr uint32_t kFmtF16        = 0x0Bu;
constexpr uint32_t kFmt8888       = 0x0Cu; // BGRA8888 in memory (A8R8G8B8 LE)
constexpr uint32_t kFmtBgr8888    = 0x0Du; // RGBA8888 in memory (A8B8G8R8 LE)
constexpr uint32_t kFmtU1616      = 0x0Fu;
constexpr uint32_t kFmtS1616      = 0x10u;
constexpr uint32_t kFmtF1616      = 0x11u;
constexpr uint32_t kFmtF32        = 0x12u;
constexpr uint32_t kFmtEtc1       = 0x1Bu;

constexpr uint32_t kTexType2d     = 0u;
constexpr uint32_t kTexType3d     = 1u;
constexpr uint32_t kTexTypeCem    = 2u;
constexpr uint32_t kTexTypeStride = 3u;

constexpr uint32_t kWrapRepeat    = 0u;
constexpr uint32_t kWrapClamp     = 1u;
constexpr uint32_t kWrapClampGl   = 2u;
constexpr uint32_t kWrapMirror    = 3u;

constexpr uint32_t kFilterNearest = 0u;
constexpr uint32_t kFilterLinear  = 1u;

constexpr uint32_t kTexCtlCapture = 0u;
constexpr uint32_t kTexCtlXpsb    = 1u;

constexpr uint32_t surf_fmt_word(uint32_t fmt) {
    return 0x60000000u | ((fmt & 0x1Fu) << 24);
}

inline uint32_t format_bpp(uint32_t fmt) {
    switch (fmt) {
        case kFmtA8:      return 1u;
        case kFmt4444:
        case kFmt1555:
        case kFmt565:
        case kFmtAl88:
        case kFmtU16:
        case kFmtS16:
        case kFmtF16:     return 2u;
        case kFmt8888:
        case kFmtBgr8888:
        case kFmtU1616:
        case kFmtS1616:
        case kFmtF1616:
        case kFmtF32:     return 4u;
        default:          return 0u;
    }
}

inline uint32_t linear_stride(const CoreDesc& c, uint32_t fmt, uint32_t width) {
    const uint32_t bpp = format_bpp(fmt);
    if (!bpp || !width) return 0u;
    const uint32_t a = c.tex_align;
    return bpp * ((width + a - 1u) & ~(a - 1u));
}

inline int exact_log2_u32(uint32_t v) {
    if (!v || (v & (v - 1u)) != 0u) return -1;
    int n = 0;
    while (v > 1u) { v >>= 1; ++n; }
    return n;
}

inline uint32_t twiddle_index(uint32_t x, uint32_t y, uint32_t log2w, uint32_t log2h) {
    const uint32_t n = (log2w < log2h) ? log2w : log2h;
    uint32_t idx = 0u;
    for (uint32_t c = 0u; c < n; ++c) {
        idx |= ((y >> c) & 1u) << (2u * c);
        idx |= ((x >> c) & 1u) << (2u * c + 1u);
    }
    if (log2w > n) idx |= (x >> n) << (2u * n);
    else if (log2h > n) idx |= (y >> n) << (2u * n);
    return idx;
}

inline uint32_t twiddle_level_offset(uint32_t w, uint32_t h, uint32_t level) {
    uint32_t off = 0u;
    for (uint32_t i = 0u; i < level; ++i) {
        off += w * h;
        w = (w > 1u) ? (w >> 1) : 1u;
        h = (h > 1u) ? (h >> 1) : 1u;
    }
    return off;
}

inline uint32_t pbe_packmode(uint32_t fmt) {
    return (fmt == kFmtA8) ? 8u : 0u;
}

struct SurfaceDesc {
    uint32_t w = 0;
    uint32_t h = 0;
    uint32_t stride = 0; // bytes
    uint32_t format = kFmt8888;
    uint32_t umode = kWrapClamp;
    uint32_t vmode = kWrapClamp;
    uint32_t minfilter = kFilterNearest;
    uint32_t magfilter = kFilterNearest;
    uint32_t nlevels = 1u;
    uint32_t mipfilter = 0u;
    uint32_t twiddled = 0u;
    uint32_t textype = kTexType2d; // kTexType2d or kTexTypeCem (when twiddled)
    uint32_t max_level = 0u;
    bool     max_level_set = false;
    uint32_t aniso = 0u; // 0=1x, 1=2x, 2=4x, 3=8x, 4=16x
    uint32_t gamma = 0u; // DOUTT0 bit 27: hardware sRGB-to-linear on texture reads
    uint32_t chanrep = 0u;
    uint32_t lod_bias = 31u; // EURASIA_PDS_DOUTT0_DADJUST: 3.3 signed fixed + 31 (31 = 0.0)
};

inline uint32_t aniso_code(uint32_t max_aniso) {
    if (max_aniso < 2u) return 0u;
    if (max_aniso >= 16u) return 4u;
    if (max_aniso >= 8u) return 3u;
    if (max_aniso >= 4u) return 2u;
    return 1u;
}

inline uint32_t lod_bias_code(float bias) {
    if (bias <= -3.875f) return 0u;
    if (bias >= 4.0f) return 63u;
    const float scaled = bias * 8.0f + 31.0f;
    const int32_t v = static_cast<int32_t>(scaled + (scaled >= 0.0f ? 0.5f : -0.5f));
    if (v <= 0) return 0u;
    if (v >= 63) return 63u;
    return static_cast<uint32_t>(v);
}

inline bool tex_state_mode(const CoreDesc& c, uint32_t& w0, uint32_t& w1, const SurfaceDesc& s, uint32_t mode = kTexCtlCapture) {
    static constexpr uint32_t kAddrCode[4] = { 0u, 2u, 7u, 1u };
    const uint32_t bpp = format_bpp(s.format);
    if (!bpp || !s.w || !s.h || s.w > 4096u || s.h > 4096u) return false;
    if (s.umode > 3u || s.vmode > 3u || s.minfilter > 1u || s.magfilter > 1u) return false;
    if (s.twiddled) {
        if (exact_log2_u32(s.w) < 0 || exact_log2_u32(s.h) < 0) return false;
    } else if (s.stride != linear_stride(c, s.format, s.w)) {
        return false;
    }

    const uint32_t base = (mode == kTexCtlXpsb) ? 0x001E0002u : 0x03FE0000u;
    w0 = (base & ~0x07E00000u)
       | ((s.lod_bias & 0x3Fu) << 21)
       | ((kAddrCode[s.umode] << 6) & 0x000001C0u)
       | ((kAddrCode[s.vmode] << 3) & 0x00000038u)
       | ((s.minfilter << 10) & 0x00000C00u)
       | ((s.magfilter << 12) & 0x00003000u)
       | ((bpp == 1u || s.chanrep) ? 0x40000000u : 0u)
       | (s.gamma ? 0x08000000u : 0u);
    if (s.nlevels > 1u) {
        w0 = (w0 & ~0x001E0000u) | (((s.nlevels - 1u) & 0xFu) << 17);
        if (s.mipfilter) w0 |= 0x00000200u;
    }
    if (s.nlevels > 1u && s.max_level_set && s.max_level < s.nlevels - 1u) {
        w0 = (w0 & ~0x001E0000u) | ((s.max_level & 0xFu) << 17);
    }
    if (s.aniso) {
        w0 = (w0 & ~0x0001C000u) | ((s.aniso & 7u) << 14);
        if (s.minfilter == kFilterLinear) w0 = (w0 & ~0x00000C00u) | (2u << 10);
        if (s.magfilter == kFilterLinear) w0 = (w0 & ~0x00003000u) | (2u << 12);
    }
    if (s.twiddled) {
        const uint32_t type = (s.textype != 0u) ? (s.textype & 7u) : kTexType2d;
        w1 = (type << 29)
           | ((s.format & 0x1Fu) << 24)
           | (static_cast<uint32_t>(exact_log2_u32(s.w)) << 16)
           | static_cast<uint32_t>(exact_log2_u32(s.h));
    } else {
        w1 = surf_fmt_word(s.format)
           | (((s.w - 1u) << 12) & 0x00FFF000u)
           | ((s.h - 1u) & 0x00000FFFu);
    }
    return true;
}

// --- ISP & Rasterizer State Encoding (sgx_state.h / sgx_state.c) ---
constexpr uint32_t kIspBlend         = 1u << 25;
constexpr uint32_t kIsp2Sided        = 1u << 11;
constexpr uint32_t kIspBpres         = 1u << 9;
constexpr uint32_t kIspCpres         = 1u << 8;
constexpr uint32_t kIspBVistest      = 1u << 3;
constexpr uint32_t kIspBVisRegMask   = 7u;
constexpr uint32_t kIspBDefault      = 0xFu << 4;
constexpr uint32_t kIspCDefault      = 7u << 25;
constexpr uint32_t kIspObjTypeShift  = 15u;
constexpr uint32_t kIspObjTypeMask   = 0xFu << kIspObjTypeShift;
constexpr uint32_t kIspObjTri        = 0u;
constexpr uint32_t kIspObjLine       = 1u;
constexpr uint32_t kIspObjSpriteUv   = 3u;

// --- Hardware 4x MSAA (2x2 rotated grid, sgxrender_targets.c:1015-1030) ---
constexpr uint32_t kMsaa1x           = 1u;
constexpr uint32_t kMsaa4x           = 4u;
constexpr uint32_t kMsaaPos1x        = 0x00000088u; // (8,8)
constexpr uint32_t kMsaaPos4x        = 0xEAA26E26u; // (6,2), (14,6), (2,10), (10,14)

struct StencilFace {
    bool     enabled = false;
    uint32_t func = 7u;      // GL order: NEVER=0..ALWAYS=7
    uint32_t fail_op = 0u;   // Gallium order: KEEP=0..INVERT=7
    uint32_t zfail_op = 0u;
    uint32_t zpass_op = 0u;
    uint32_t valuemask = 0xFFu;
    uint32_t writemask = 0xFFu;
};

struct DsaState {
    bool        depth_enabled = false;
    bool        depth_writemask = false;
    uint32_t    depth_func = 1u; // LESS
    uint32_t    stencil_ref = 0u;
    uint32_t    stencil_ref_back = 0u;
    StencilFace stencil[2]{};
};

struct RasterState {
    uint32_t cull_face = 0u;     // 0 none, 1 front, 2 back
    bool     front_ccw = true;
    bool     flatshade = false;
    bool     flatshade_first = false;
    bool     target_y_flipped = false;
    bool     hw_transform = false;
};

struct IspSet {
    uint32_t a = 0x01D00000u;
    uint32_t b = kIspBDefault;
    uint32_t c = kIspCDefault;
};

inline uint32_t isp_stencil_hw_op(uint32_t gallium_op) {
    static constexpr uint8_t kMap[8] = { 0u, 1u, 2u, 3u, 4u, 6u, 7u, 5u };
    return kMap[gallium_op & 7u];
}

inline uint32_t isp_word2(const StencilFace& f) {
    return ((f.func & 7u) << 25)
         | (isp_stencil_hw_op(f.fail_op) << 22)
         | (isp_stencil_hw_op(f.zfail_op) << 19)
         | (isp_stencil_hw_op(f.zpass_op) << 16)
         | ((f.valuemask & 0xFFu) << 8)
         | (f.writemask & 0xFFu);
}

inline uint32_t isp_word1(uint32_t colormask) {
    const uint32_t key = ((colormask & 1u) ? 8u : 0u)
                       | ((colormask & 2u) ? 4u : 0u)
                       | ((colormask & 4u) ? 2u : 0u)
                       | ((colormask & 8u) ? 1u : 0u);
    return key << 4;
}

inline void build_isp_sets(const DsaState& dsa, const RasterState& r,
                           uint32_t colormask, IspSet& ff, IspSet& bf) {
    const uint32_t depth = ((dsa.depth_enabled ? (dsa.depth_func & 7u) : 7u) << 22)
                         | ((!dsa.depth_writemask || !dsa.depth_enabled) ? (1u << 20) : 0u);
    ff.a = depth;
    ff.b = isp_word1(colormask);
    ff.c = kIspCDefault;
    bf.a = 0u;
    bf.b = ff.b;
    bf.c = kIspCDefault;
    if (ff.b != kIspBDefault) ff.a |= kIspBpres;

    const bool has_stencil = dsa.stencil[0].enabled || dsa.stencil[1].enabled;
    if (!has_stencil) return;

    const uint32_t c0 = isp_word2(dsa.stencil[0]);
    const uint32_t c1 = isp_word2(dsa.stencil[1]);
    bool two = dsa.stencil[1].enabled && (c1 != c0 || dsa.stencil_ref_back != dsa.stencil_ref);
    uint32_t face = 0u;
    if (two && r.cull_face) {
        face = (r.cull_face == 1u) ? 1u : 0u;
        two = false;
    }
    if (!two) {
        ff.c = face ? c1 : c0;
        ff.a |= (face ? dsa.stencil_ref_back : dsa.stencil_ref) & 0xFFu;
        if (ff.c != kIspCDefault) ff.a |= kIspCpres;
        return;
    }
    const bool front_is_gl_front = (((r.front_ccw ? 1u : 0u) ^ (r.target_y_flipped ? 1u : 0u)) & 1u) == 0u;
    const uint32_t f_idx = front_is_gl_front ? 0u : 1u;
    const uint32_t b_idx = f_idx ^ 1u;
    ff.a |= kIsp2Sided | kIspBpres;
    bf.a = ff.a;
    ff.c = f_idx ? c1 : c0;
    ff.a |= (f_idx ? dsa.stencil_ref_back : dsa.stencil_ref) & 0xFFu;
    if (ff.c != kIspCDefault) ff.a |= kIspCpres;
    bf.c = b_idx ? c1 : c0;
    bf.a |= (b_idx ? dsa.stencil_ref_back : dsa.stencil_ref) & 0xFFu;
    if (bf.c != kIspCDefault) bf.a |= kIspCpres;
}

inline uint32_t build_raster_word(const RasterState& r) {
    uint32_t w = 0u;
    if (r.cull_face) {
        const uint32_t back = (r.cull_face == 2u) ? 1u : 0u;
        const uint32_t v = 1u + (((r.front_ccw ? 1u : 0u) ^ back ^ (r.target_y_flipped ? 1u : 0u)) & 1u);
        w |= v & 3u;
    }
    if (r.flatshade) {
        w |= (r.flatshade_first ? 1u : 3u) << 17;
    }
    if (w && !r.hw_transform) {
        w |= 1u << 16; // Pre-transformed vertices
    }
    return w;
}

// --- Hardware Blend Instruction Generator (SOP2 / SOPWM / SOP3 / LIMM) ---
// Gallium PIPE_BLENDFACTOR_* codes (1:1 with sgx_state.c).
constexpr uint8_t kBfOne              = 0x01u;
constexpr uint8_t kBfSrcColor         = 0x02u;
constexpr uint8_t kBfSrcAlpha         = 0x03u;
constexpr uint8_t kBfDstAlpha         = 0x04u;
constexpr uint8_t kBfDstColor         = 0x05u;
constexpr uint8_t kBfSrcAlphaSat      = 0x06u;
constexpr uint8_t kBfConstColor       = 0x07u;
constexpr uint8_t kBfConstAlpha       = 0x08u;
constexpr uint8_t kBfZero             = 0x11u;
constexpr uint8_t kBfInvSrcColor      = 0x12u;
constexpr uint8_t kBfInvSrcAlpha      = 0x13u;
constexpr uint8_t kBfInvDstAlpha      = 0x14u;
constexpr uint8_t kBfInvDstColor      = 0x15u;
constexpr uint8_t kBfInvConstColor    = 0x17u;
constexpr uint8_t kBfInvConstAlpha    = 0x18u;

// Gallium PIPE_BLEND_* equations.
constexpr uint8_t kBeAdd              = 0u;
constexpr uint8_t kBeSub              = 1u;
constexpr uint8_t kBeRevSub           = 2u;
constexpr uint8_t kBeMin              = 3u;
constexpr uint8_t kBeMax              = 4u;

constexpr uint32_t kBlendMaxInsns     = 16u;

struct BlendDesc {
    uint8_t rgb_src = kBfOne;
    uint8_t rgb_dst = kBfZero;
    uint8_t alpha_src = kBfOne;
    uint8_t alpha_dst = kBfZero;
    uint8_t rgb_func = kBeAdd;
    uint8_t alpha_func = kBeAdd;
    uint8_t mask = 0xFu;
    bool    enable = false;
};

namespace detail {

constexpr uint32_t kUse1SkipInv = 1u << 23;
constexpr uint32_t kUse1End     = 1u << 18;
constexpr uint32_t kBankTemp    = 0u;
constexpr uint32_t kBankOutput  = 1u;

enum BfKind : uint8_t { kBkZero, kBkSrc, kBkDst, kBkConst, kBkAsat };

struct Bf {
    BfKind  kind = kBkZero;
    uint8_t alpha = 0u;
    uint8_t inv = 0u;
};

inline bool bf_decode(uint8_t f, Bf& b) {
    b.inv = (f & 0x10u) ? 1u : 0u;
    b.alpha = 0u;
    switch (f & 0xFu) {
        case 0x1u: b.kind = kBkZero;  b.inv = static_cast<uint8_t>(!b.inv); return true;
        case 0x2u: b.kind = kBkSrc;   return true;
        case 0x3u: b.kind = kBkSrc;   b.alpha = 1u; return true;
        case 0x4u: b.kind = kBkDst;   b.alpha = 1u; return true;
        case 0x5u: b.kind = kBkDst;   return true;
        case 0x6u: b.kind = kBkAsat;  return b.inv == 0u;
        case 0x7u: b.kind = kBkConst; return true;
        case 0x8u: b.kind = kBkConst; b.alpha = 1u; return true;
        default:   return false;
    }
}

inline Bf bf_lane(Bf b) {
    if (b.kind == kBkAsat) return Bf{kBkZero, 0u, 1u};
    if (b.kind != kBkZero) b.alpha = 1u;
    return b;
}

inline bool bf_same(Bf a, Bf b) {
    return a.kind == b.kind && a.alpha == b.alpha && a.inv == b.inv;
}

inline bool bf_is_one(Bf b) {
    return b.kind == kBkZero && b.inv != 0u;
}

inline uint32_t bf_slot(Bf b, uint32_t src_slot) {
    switch (b.kind) {
        case kBkSrc:
        case kBkAsat: return src_slot;
        case kBkDst:  return 3u - src_slot;
        default:      return 0u;
    }
}

inline bool sel_sop2(Bf b, uint32_t slot, uint32_t& sel) {
    switch (b.kind) {
        case kBkZero: sel = 0u; return true;
        case kBkAsat: sel = 5u; return slot == 1u;
        case kBkSrc:
        case kBkDst:  sel = (b.alpha ? 2u : 0u) + slot; return slot == 1u || slot == 2u;
        default:      return false;
    }
}

inline bool asel_sop2(Bf b, uint32_t slot, uint32_t& sel) {
    b = bf_lane(b);
    if (b.kind == kBkZero) { sel = 0u; return true; }
    if ((b.kind != kBkSrc && b.kind != kBkDst) || (slot != 1u && slot != 2u)) return false;
    sel = slot;
    return true;
}

inline bool sel_sop3(Bf b, uint32_t slot, uint32_t& sel) {
    static constexpr uint8_t kBase[3] = { 4u, 2u, 6u };
    switch (b.kind) {
        case kBkZero: sel = 0u; return true;
        case kBkAsat: sel = 1u; return slot == 1u;
        default:
            if (slot > 2u) return false;
            sel = kBase[slot] + (b.alpha ? 1u : 0u);
            return true;
    }
}

inline bool asel_sop3(Bf b, uint32_t slot, uint32_t& sel) {
    b = bf_lane(b);
    if (b.kind == kBkZero) { sel = 0u; return true; }
    if (slot > 2u) return false;
    sel = slot + 1u;
    return true;
}

struct Sop {
    uint32_t dbank = 0, dst = 0;
    uint32_t s1bank = 0, s1 = 0, s2bank = 0, s2 = 0, s0 = 0;
    uint32_t csel1 = 0, cmod1 = 0, csel2 = 0, cmod2 = 0;
    uint32_t asel1 = 0, amod1 = 0, asel2 = 0, amod2 = 0;
    uint32_t cop = 0, aop = 0, aneg = 0, mask = 0;
};

inline uint32_t sop_lo(const Sop& s) {
    return ((s.s1bank & 3u) << 30) | ((s.s2bank & 3u) << 28)
         | ((s.dst & 0x7Fu) << 21) | ((s.s1 & 0x7Fu) << 7) | (s.s2 & 0x7Fu);
}

inline uint64_t enc_sop2(const Sop& s) {
    const uint32_t hi = (0x10u << 27) | kUse1SkipInv | (s.dbank & 3u)
                      | ((s.csel1 & 7u) << 6) | (s.cmod1 ? (1u << 24) : 0u)
                      | ((s.csel2 & 7u) << 3) | (s.cmod2 ? (1u << 15) : 0u)
                      | ((s.asel1 & 3u) << 20) | (s.amod1 ? (1u << 11) : 0u)
                      | ((s.asel2 & 3u) << 9) | (s.amod2 ? (1u << 2) : 0u);
    const uint32_t lo = sop_lo(s) | ((s.cop & 3u) << 18) | ((s.aop & 3u) << 16)
                      | (s.aneg ? (1u << 14) : 0u);
    return (static_cast<uint64_t>(hi) << 32) | lo;
}

inline uint64_t enc_sopwm(const Sop& s) {
    const uint32_t hi = (0x12u << 27) | kUse1SkipInv | (s.dbank & 3u)
                      | ((s.cop & 3u) << 20) | ((s.aop & 3u) << 9)
                      | ((s.mask & 0xFu) << 11)
                      | ((s.csel1 & 7u) << 6) | (s.cmod1 ? (1u << 24) : 0u)
                      | ((s.csel2 & 7u) << 3) | (s.cmod2 ? (1u << 15) : 0u);
    return (static_cast<uint64_t>(hi) << 32) | sop_lo(s);
}

inline uint64_t enc_sop3(const Sop& s) {
    const uint32_t hi = (0x11u << 27) | kUse1SkipInv | (s.dbank & 3u)
                      | ((s.cop & 3u) << 20) | ((s.aop & 3u) << 9)
                      | ((s.csel1 & 7u) << 6) | (s.cmod1 ? (1u << 24) : 0u)
                      | ((s.csel2 & 7u) << 3) | (s.cmod2 ? (1u << 15) : 0u)
                      | ((s.asel1 & 3u) << 12) | (s.amod1 ? (1u << 14) : 0u);
    return (static_cast<uint64_t>(hi) << 32) | (sop_lo(s) | ((s.s0 & 0x7Fu) << 14));
}

inline uint64_t enc_limm(uint32_t reg, uint32_t imm) {
    const uint32_t hi = (0x1Fu << 27) | (4u << 24) | (2u << 20) | kUse1SkipInv
                      | (((imm >> 21) & 0x1Fu) << 4)
                      | (((imm >> 26) & 0x3Fu) << 12);
    return (static_cast<uint64_t>(hi) << 32) | ((reg & 0x7Fu) << 21) | (imm & 0x1FFFFFu);
}

inline uint32_t wm_nibble(uint32_t mask) {
    return ((mask & 1u) ? 8u : 0u) | ((mask & 2u) ? 4u : 0u)
         | ((mask & 4u) ? 2u : 0u) | ((mask & 8u) ? 1u : 0u);
}

inline bool blend_op_decode(uint8_t func, uint32_t& op, uint32_t& rev) {
    rev = 0u;
    switch (func) {
        case kBeAdd:    op = 0u; return true;
        case kBeSub:    op = 1u; return true;
        case kBeRevSub: op = 1u; rev = 1u; return true;
        case kBeMin:    op = 2u; return true;
        case kBeMax:    op = 3u; return true;
        default:        return false;
    }
}

} // namespace detail

inline bool blend_translucent(const BlendDesc& d) {
    if (!d.enable) return false;
    if (d.rgb_dst != kBfZero || d.alpha_dst != kBfZero) return true;
    detail::Bf s{}, a{};
    return (detail::bf_decode(d.rgb_src, s) && (s.kind == detail::kBkDst || s.kind == detail::kBkAsat)) ||
           (detail::bf_decode(d.alpha_src, a) && (a.kind == detail::kBkDst || a.kind == detail::kBkAsat));
}

inline uint32_t blend_const_pack(const float rgba[4]) {
    static constexpr uint8_t kShift[4] = { 16u, 8u, 0u, 24u };
    uint32_t w = 0u;
    for (uint32_t i = 0; i < 4u; ++i) {
        const float c = rgba[i];
        const uint32_t b = (c <= 0.0f) ? 0u : (c >= 1.0f) ? 255u : static_cast<uint32_t>(c * 255.0f + 0.5f);
        w |= b << kShift[i];
    }
    return w;
}

inline bool blend_build(const BlendDesc& d, uint32_t constant, uint32_t src_reg, uint32_t tmp_base,
                        uint32_t ntmp, uint64_t* out, uint32_t cap, uint32_t& out_n, uint32_t& out_used) {
    using namespace detail;
    out_n = 0u;
    out_used = 0u;
    if (!out || src_reg > 0x7Fu || cap == 0u) return false;

    auto emit = [&](uint64_t insn) -> bool {
        if (out_n >= cap) return false;
        out[out_n++] = insn;
        return true;
    };

    if (!d.enable) {
        if (d.mask == 0xFu) return false;
        Sop s{};
        s.dbank = kBankOutput;
        s.s1bank = s.s2bank = kBankTemp;
        s.s1 = s.s2 = src_reg;
        s.mask = wm_nibble(d.mask);
        s.cmod1 = 1u;
        return emit(enc_sopwm(s) | (static_cast<uint64_t>(kUse1End) << 32));
    }

    Bf fs{}, fd{}, as{}, ad{};
    uint32_t cop = 0, crev = 0, aop = 0, arev = 0;
    if (!bf_decode(d.rgb_src, fs) || !bf_decode(d.rgb_dst, fd) ||
        !bf_decode(d.alpha_src, as) || !bf_decode(d.alpha_dst, ad) ||
        !blend_op_decode(d.rgb_func, cop, crev) ||
        !blend_op_decode(d.alpha_func, aop, arev)) {
        return false;
    }

    const Bf bf_one{kBkZero, 0u, 1u};
    if (cop >= 2u) fs = fd = bf_one;
    if (aop >= 2u) as = ad = bf_one;

    const bool has_const = fs.kind == kBkConst || fd.kind == kBkConst ||
                           as.kind == kBkConst || ad.kind == kBkConst;
    uint32_t next = tmp_base;
    uint32_t rc = 0u, rt = 0u;
    if (has_const) {
        if (next - tmp_base >= ntmp) return false;
        rc = next++;
        if (!emit(enc_limm(rc, constant))) return false;
    }
    uint32_t dbank = kBankOutput, dst = 0u;
    if (d.mask != 0xFu) {
        if (next - tmp_base >= ntmp) return false;
        rt = next++;
        dbank = kBankTemp;
        dst = rt;
    }

    if (!has_const) {
        Sop s{};
        s.dbank = dbank;
        s.dst = dst;
        const uint32_t swap = crev;
        s.aneg = (aop == 1u && arev != swap) ? 1u : 0u;
        const uint32_t src_slot = swap ? 2u : 1u;
        s.s1bank = swap ? kBankOutput : kBankTemp;
        s.s1     = swap ? 0u : src_reg;
        s.s2bank = swap ? kBankTemp : kBankOutput;
        s.s2     = swap ? src_reg : 0u;
        s.cop    = cop;
        s.aop    = aop;
        const Bf f1 = swap ? fd : fs, f2 = swap ? fs : fd;
        const Bf a1 = swap ? ad : as, a2 = swap ? as : ad;
        if (!sel_sop2(f1, bf_slot(f1, src_slot), s.csel1) ||
            !sel_sop2(f2, bf_slot(f2, src_slot), s.csel2) ||
            !asel_sop2(a1, bf_slot(a1, src_slot), s.asel1) ||
            !asel_sop2(a2, bf_slot(a2, src_slot), s.asel2)) {
            return false;
        }
        s.cmod1 = f1.inv;
        s.cmod2 = f2.inv;
        s.amod1 = bf_lane(a1).inv;
        s.amod2 = bf_lane(a2).inv;
        if (!emit(enc_sop2(s))) return false;
    } else {
        // Constant blend via SOP3 when compatible
        const uint32_t swap = crev;
        const uint32_t src_slot = swap ? 2u : 1u;
        const Bf f1 = swap ? fd : fs, f2 = swap ? fs : fd;
        const Bf a1 = swap ? ad : as, a2 = swap ? as : ad;
        if (cop >= 2u || aop >= 2u || (aop == 1u && arev != swap) ||
            f2.kind == kBkAsat || !bf_same(bf_lane(f2), bf_lane(a2))) {
            return false;
        }
        Sop s{};
        s.dbank = dbank;
        s.dst = dst;
        s.s0 = rc;
        s.s1bank = swap ? kBankOutput : kBankTemp;
        s.s1     = swap ? 0u : src_reg;
        s.s2bank = swap ? kBankTemp : kBankOutput;
        s.s2     = swap ? src_reg : 0u;
        s.cop    = cop;
        s.aop    = aop;
        if (!sel_sop3(f1, bf_slot(f1, src_slot), s.csel1) ||
            !sel_sop3(f2, bf_slot(f2, src_slot), s.csel2) ||
            !asel_sop3(a1, bf_slot(a1, src_slot), s.asel1)) {
            return false;
        }
        s.cmod1 = f1.inv;
        s.cmod2 = f2.inv;
        s.amod1 = bf_lane(a1).inv;
        if (!emit(enc_sop3(s))) return false;
    }

    if (d.mask != 0xFu) {
        Sop s{};
        s.dbank = kBankOutput;
        s.s1bank = s.s2bank = kBankTemp;
        s.s1 = s.s2 = rt;
        s.mask = wm_nibble(d.mask);
        s.cmod1 = 1u;
        if (!emit(enc_sopwm(s))) return false;
    }

    out[out_n - 1u] |= static_cast<uint64_t>(kUse1End) << 32;
    out_used = next - tmp_base;
    return true;
}

// --- Primary & Secondary PDS Program Builders (xpsb_pds.h / xpsb_pds.c) ---
constexpr uint32_t kPdsMaxIssue   = 10u;
constexpr uint32_t kPdsMaxData    = 48u;
constexpr uint32_t kPdsMaxCode    = 24u;
constexpr uint32_t kPdsCapData    = 16u;

constexpr uint32_t kPdsCcAlways   = 7u;
constexpr uint32_t kPdsCcIf0      = 3u;
constexpr uint32_t kPdsTypeMovs   = 0u;
constexpr uint32_t kPdsTypeMovsa  = 5u;

constexpr uint32_t kPdsS1L        = 0u;
constexpr uint32_t kPdsS1H        = 1u;
constexpr uint32_t kPdsS2L        = 2u;
constexpr uint32_t kPdsS2H        = 3u;

constexpr uint32_t kPdsPortDouti  = 2u;
constexpr uint32_t kPdsPortDoutd  = 3u;
constexpr uint32_t kPdsPortDoutt  = 4u;
constexpr uint32_t kPdsPortDoutu  = 5u;
constexpr uint32_t kPdsHalt       = 0xAF000000u;

constexpr uint32_t pds_enc(uint32_t group, uint32_t type, uint32_t cc,
                           uint32_t src1, uint32_t src2,
                           uint32_t s0, uint32_t s1, uint32_t s2, uint32_t s3,
                           uint32_t dest) {
    return (group << 30) | (type << 27) | (cc << 24)
         | (src1 << 18) | (src2 << 13)
         | (s0 << 11) | (s1 << 9) | (s2 << 7) | (s3 << 5) | dest;
}

constexpr uint32_t pds_movs(uint32_t src1, uint32_t src2,
                            uint32_t s0, uint32_t s1, uint32_t s2, uint32_t s3,
                            uint32_t dest) {
    return pds_enc(0u, kPdsTypeMovs, kPdsCcAlways, src1, src2, s0, s1, s2, s3, dest);
}

constexpr uint32_t pds_fmt_dw(const CoreDesc& c, uint32_t issue)   { return pds_ds_dword(c, 0u, 3u + 2u * issue); }
constexpr uint32_t pds_addr_dw(const CoreDesc& c, uint32_t issue)  { return pds_ds_dword(c, 1u, 2u + 2u * issue); }
constexpr uint32_t pds_douti_dw(const CoreDesc& c, uint32_t issue) { return pds_ds_dword(c, 1u, 1u + 2u * issue); }

constexpr uint32_t kDoutiNone       = 15u;
constexpr uint32_t kDoutiColour0    = 10u;
constexpr uint32_t kDoutiColour1    = 11u;
constexpr uint32_t kDoutiTexLast    = 1u << 11;
constexpr uint32_t kDoutiUseEn      = 1u << 24;
constexpr uint32_t kDoutiUseLast    = 1u << 25;
constexpr uint32_t kDoutiUnpacked   = 1u << 20;
constexpr uint32_t kDoutiFmtDefault = 3u << 26; // FLATSHADE_GOURAUD
constexpr uint32_t kDoutiFlatShift  = 26u;
constexpr uint32_t kDoutiFlatMask   = 3u << kDoutiFlatShift;
constexpr uint32_t kDoutuIterDep    = 1u << 19;
constexpr uint32_t kDoutuTexDep     = 1u << 20;

inline uint32_t pds_douti_word(uint32_t texissue, uint32_t texdim,
                               uint32_t useissue, uint32_t usedim, uint32_t flags) {
    uint32_t w = (texissue & 0xFu) | ((useissue & 0xFu) << 12) | kDoutiFmtDefault | flags;
    if (texissue != kDoutiNone && texdim) {
        w |= ((texdim - 1u) & 3u) << 8;
    }
    if (useissue != kDoutiNone) {
        w |= (((usedim ? usedim : 1u) - 1u) & 3u) << 22 | kDoutiUseEn;
    }
    return w;
}

inline uint32_t pds_desc_word(const CoreDesc& c, uint32_t gpu_addr, uint32_t data_dwords) {
    return (data_dwords << 24) | (((gpu_addr - c.layout->pds_exec) >> 4) & 0x00FFFFFFu);
}

// 0 if the pixel's registers do not fit the size field.
inline uint32_t pds_dms_word(const CoreDesc& c, uint32_t cur, uint32_t pixel_regs, uint32_t temps, uint32_t sa_dwords) {
    // Ported 1:1 from xpsb_pds_dms_word() (CalculatePixelDMSInfo).
    // EURASIA_PDS_PIXELSIZE [6:0], USETASKSIZE [17:16], SECATTRSIZE [24:18], PDSTASKSIZE [29:25]
    constexpr uint32_t kDmsChunk       = 32u;
    constexpr uint32_t kDmsBlockPixels = 4u;
    constexpr uint32_t kDmsSecSubdiv   = 3u;
    constexpr uint32_t kDmsDmSubdiv    = 4u;
    constexpr uint32_t kDmsMaxVsSec    = 300u;
    constexpr uint32_t kDmsUseTaskMax  = 4u;
    constexpr uint32_t kDmsUnifiedRegs = 2048u;
    constexpr uint32_t kDmsTempTotal   = 384u;
    constexpr uint32_t kDmsTempRegs    = kDmsTempTotal / 2u; // 192
    constexpr uint32_t kDmsAttrRegs    = kDmsUnifiedRegs - kDmsTempTotal - (64u * 6u) - kDmsChunk; // 1248

    auto align_up = [](uint32_t v, uint32_t a) -> uint32_t {
        return a ? ((v + a - 1u) / a) * a : v;
    };

    if (c.unified_temps) { // a task's temporaries follow its attributes in one allocation
        pixel_regs += temps;
        temps = 0u;
        if (pixel_regs > 0x7Fu) return 0u;
    }
    const uint32_t pa_px = align_up(pixel_regs, 4u);
    if (!pa_px) return cur;

    uint32_t sa_chunks = (sa_dwords + kDmsChunk - 1u) / kDmsChunk;
    sa_chunks += (kDmsMaxVsSec + kDmsChunk - 1u) / kDmsChunk;
    const uint32_t attr_chunks = kDmsAttrRegs / kDmsChunk;
    if (attr_chunks <= sa_chunks) return cur;
    const uint32_t pa_chunks = attr_chunks - sa_chunks;

    uint32_t use_task = kDmsUseTaskMax;
    if (temps) {
        const uint32_t tchunk = align_up(temps * kDmsBlockPixels, kDmsChunk);
        use_task = (tchunk && kDmsTempRegs >= tchunk) ? (kDmsTempRegs / tchunk) : 1u;
        if (use_task > kDmsUseTaskMax) use_task = kDmsUseTaskMax;
    }
    uint32_t use_chunks = (pa_chunks + kDmsSecSubdiv - 1u) / kDmsSecSubdiv;
    if (use_task * kDmsBlockPixels * pa_px > use_chunks * kDmsChunk) {
        use_task = (use_chunks * kDmsChunk) / (kDmsBlockPixels * pa_px);
    }
    if (!use_task) use_task = 1u;

    use_chunks = align_up(use_task * kDmsBlockPixels * pa_px, kDmsChunk) / kDmsChunk;
    if (!use_chunks) use_chunks = 1u;
    uint32_t pds_chunks = (kDmsSecSubdiv - 1u) * (use_chunks - 1u);
    pds_chunks = (pa_chunks > pds_chunks) ? (pa_chunks - pds_chunks) : 1u;
    uint32_t pds_blocks = (pds_chunks / use_chunks) * use_task +
                          ((pds_chunks % use_chunks) * kDmsChunk) / (kDmsBlockPixels * pa_px);

    const uint32_t quarter = (pa_chunks * kDmsChunk) / kDmsDmSubdiv;
    if (pds_blocks * kDmsBlockPixels * pa_px > quarter) {
        pds_blocks = (quarter > kDmsBlockPixels * pa_px) ? (quarter / (kDmsBlockPixels * pa_px)) : 1u;
    }
    if (pds_blocks > c.pds_task_max) pds_blocks = c.pds_task_max;
    if (pds_blocks > c.use_pds_ratio * use_task) pds_blocks = c.use_pds_ratio * use_task;
    if (pds_blocks > use_task) pds_blocks = use_task; // 1 USE task per PDS task (xpsb_frame.c:1647)
    if (!pds_blocks) pds_blocks = 1u;

    uint32_t w = cur;
    w &= ~(0x7Fu | (3u << 16) | (0x7Fu << 18) | (0x1Fu << 25));
    w |= (pixel_regs & 0x7Fu);
    w |= ((use_task - 1u) & 3u) << 16;
    const uint32_t sa_blocks = (sa_dwords * 4u + 0x7Fu) >> 7;
    w |= (sa_blocks & 0x7Fu) << 18;
    w |= (pds_blocks & 0x1Fu) << 25;
    return w;
}

inline uint32_t dma_ctl(uint32_t dwords, uint32_t ao = 0u) {
    if (!dwords) return 0u;
    uint32_t bs = dwords;
    if (dwords > 16u) {
        uint32_t i = 15u;
        for (; i > 1u; --i) {
            if ((dwords % i) == 0u && (dwords / i) <= 16u) break;
        }
        if (i <= 1u) return 0u;
        bs = i;
    }
    return 0x80000000u | ((bs - 1u) << 21) | (((dwords / bs) - 1u) << 4)
         | (bs - 1u) | (ao << 8);
}

inline uint32_t record_floats(uint32_t n) {
    for (uint32_t m = n ? n : 1u; m <= 256u; ++m) {
        if (dma_ctl(m, 0u)) return m;
    }
    return 0u;
}

struct PdsIssue {
    uint8_t  texissue = static_cast<uint8_t>(kDoutiNone);
    uint8_t  texdim = 2u;
    uint8_t  useissue = static_cast<uint8_t>(kDoutiNone);
    uint8_t  usedim = 1u;
    uint8_t  unpacked = 0u;
    uint8_t  flatshade = 0u; // 0 = gouraud, 1..3 = vertex 0..2
    uint32_t word = 0u;
    uint32_t ctl = 0u;
    uint32_t fmt = 0u;
    uint32_t addr = 0u;
};

inline uint32_t pds_issue_regs(uint32_t nissue, const PdsIssue* issue) {
    uint32_t n = 0u;
    for (uint32_t i = 0; i < nissue; ++i) {
        if (issue[i].useissue != kDoutiNone) {
            n += issue[i].unpacked ? (issue[i].usedim ? issue[i].usedim : 1u) : 1u;
        }
        if (issue[i].texissue != kDoutiNone) ++n;
    }
    return n;
}

inline bool pds_gen_primary_issues(const CoreDesc& core, uint32_t nissue, const PdsIssue* issue,
                                   const uint32_t use[3],
                                   uint32_t* data, uint32_t& ndata,
                                   uint32_t* code, uint32_t& ncode,
                                   uint32_t& code_off, uint32_t max_data = kPdsMaxData) {
    if (!nissue || nissue > kPdsMaxIssue || !issue || !use) return false;
    int lastuse = -1, lasttex = -1;
    uint32_t ntex = 0u;
    for (uint32_t i = 0; i < nissue; ++i) {
        if (issue[i].useissue != kDoutiNone) lastuse = static_cast<int>(i);
        if (issue[i].texissue != kDoutiNone) {
            lasttex = static_cast<int>(i);
            ++ntex;
        }
    }
    uint32_t hi = pds_douti_dw(core, nissue - 1u);
    if (lasttex >= 0) {
        const uint32_t ta = pds_addr_dw(core, static_cast<uint32_t>(lasttex));
        const uint32_t tf = pds_fmt_dw(core, static_cast<uint32_t>(lasttex));
        if (ta > hi) hi = ta;
        if (tf > hi) hi = tf;
    }
    if (hi >= max_data || hi >= kPdsMaxData || 2u + nissue + ntex > kPdsMaxCode) return false;

    for (uint32_t i = 0; i < max_data; ++i) data[i] = 0u;
    uint32_t n = 0u;
    auto put = [&](uint32_t bank, uint32_t idx, uint32_t v) {
        const uint32_t d = pds_ds_dword(core, bank, idx);
        data[d] = v;
        if (d + 1u > n) n = d + 1u;
    };

    put(0u, 0u, use[0]);
    put(0u, 1u, use[1]);
    put(1u, 0u, use[2]);
    uint32_t c = 0u;
    code[c++] = pds_movs(0u, 0u, kPdsS1L, kPdsS1H, kPdsS2L, kPdsS2L, kPdsPortDoutu);

    for (uint32_t i = 0; i < nissue; ++i) {
        uint32_t w = issue[i].word ? issue[i].word
            : pds_douti_word(issue[i].texissue, issue[i].texdim,
                             issue[i].useissue, issue[i].usedim,
                             (issue[i].unpacked ? kDoutiUnpacked : 0u) |
                             (static_cast<int>(i) == lasttex ? kDoutiTexLast : 0u) |
                             (static_cast<int>(i) == lastuse ? kDoutiUseLast : 0u));
        if (issue[i].flatshade && !issue[i].word) {
            w = (w & ~kDoutiFlatMask) | ((static_cast<uint32_t>(issue[i].flatshade - 1u) << kDoutiFlatShift) & kDoutiFlatMask);
        }
        put(1u, 1u + 2u * i, w);
        if (issue[i].texissue != kDoutiNone) {
            put(0u, 2u + 2u * i, issue[i].ctl);
            put(0u, 3u + 2u * i, issue[i].fmt);
            put(1u, 2u + 2u * i, issue[i].addr);
        }
        code[c++] = pds_movs(1u, i, kPdsS2H, kPdsS1L, kPdsS1H, kPdsS1H, kPdsPortDouti);
        if (issue[i].texissue != kDoutiNone) {
            code[c++] = pds_movs(1u + i, 1u + i, kPdsS1L, kPdsS1H, kPdsS2L, kPdsS2H, kPdsPortDoutt);
        }
    }
    code[c++] = kPdsHalt;
    n = (n + 3u) & ~3u;
    ndata = n;
    ncode = c;
    code_off = n * 4u;
    return true;
}

constexpr uint32_t kSecKickData    = 4u;          // data dwords of a secondary that starts a USE task
constexpr uint32_t kPdsMovsDoutuA  = pds_movs(0u, 0u, kPdsS1L, kPdsS1H, kPdsS2L, kPdsS1L, kPdsPortDoutu); // from ds0[0]
constexpr uint32_t kPdsMovsDoutuB  = pds_movs(0u, 0u, kPdsS2L, kPdsS2H, kPdsS2H, kPdsS2H, kPdsPortDoutu); // from ds1[0]
static_assert(kPdsMovsDoutuA == 0x07000305u && kPdsMovsDoutuB == 0x070017E5u);

// The secondary of a shader without constants, for a core that needs the USE task: doutu names a nop.end
inline void pds_gen_sec_kick(uint32_t* out, uint32_t doutu) {
    out[0] = doutu;
    out[1] = out[2] = out[3] = 0u;
    out[kSecKickData] = kPdsMovsDoutuA;
    out[kSecKickData + 1u] = kPdsHalt;
}

// Secondary PDS program that DMAs `count` dwords from `const_gpu_va` into `sa0..sa[count-1]`; doutu as above.
inline uint32_t pds_gen_sec_const(const CoreDesc& c, uint32_t* out, uint32_t const_gpu_va, uint32_t count,
                                  uint32_t doutu, uint32_t& out_data_dwords) {
    const uint32_t ctl = dma_ctl(count, 0u);
    if (!out || !ctl) return 0u;
    // Data segment: 4 dwords aligned (ds0[0]=addr, ds0[1]=ctl)
    out[0] = const_gpu_va;
    out[1] = ctl;
    out[2] = 0u;
    out[3] = 0u;
    // Code segment at +16 bytes: movs doutd, ds0[0], ds0[1], ds0[0], ds0[1]; halt
    uint32_t n = 4u;
    out[n++] = pds_movs(0u, 24u, kPdsS1L, kPdsS1H, kPdsS1L, kPdsS1H, kPdsPortDoutd);
    if (c.sec_kick) {
        out[pds_ds_dword(c, 1u, 0u)] = doutu;
        out[n++] = kPdsMovsDoutuB;
    }
    out[n++] = kPdsHalt;
    out_data_dwords = 4u;
    return n;
}

} // namespace pvr::sgx
