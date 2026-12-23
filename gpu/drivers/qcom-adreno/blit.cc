// Adreno 7xx 2D engine: surface clears and buffer copies
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// A2D registers from a6xx.xml; usage as freedreno's fd6_blitter.cc (clears) and turnip's copy_buffer

#include "drivers/qcom-adreno/blit.h"

#include "core/pipe.h"
#include "core/shader/fmath.h"
#include "drivers/qcom-adreno/border.h"
#include "drivers/qcom-adreno/fmt.h"
#include "drivers/qcom-adreno/regs.h"

namespace fb::adreno::blit {

namespace {

using namespace reg;

constexpr uint32_t kFmt8Unorm = 0x03, kFmt8888Unorm = 0x30, kFmtA8Unorm = 0x02, kFmt32Uint = 0x4b, kFmt32x4Uint = 0x83, kFmtZ24S8 = 0xa0,
                   kFmtZ24S8AsRgba8 = 0x91, kFmt10102UnormDest = 0x37, kFmt16x4Float = 0x62, kFmt8Uint = 0x05,
                   kFmt16Unorm = 0x15, kFmt32Float = 0x4a;
constexpr uint32_t kFactorOne = 1;

constexpr uint32_t xy(uint32_t x, uint32_t y) { return x | y << 16; }
uint32_t f32(float v) { return __builtin_bit_cast(uint32_t, v); }
float fl(uint32_t v) { return __builtin_bit_cast(float, v); }
float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
uint32_t round_u(float v) { return uint32_t(v + 0.5f); }
int32_t round_s(float v) { return v < 0 ? -int32_t(-v + 0.5f) : int32_t(v + 0.5f); }
float srgb_encode(float c) {
    if (!(c > 0.0031308f)) return c > 0 ? c * 12.92f : 0.0f;
    return 1.055f * gpu::fmath::pow(c < 1.0f ? c : 1.0f, 1.0f / 2.4f) - 0.055f;
}

// adreno_2d_ifmt of a render target format: the precision the 2D engine works in
uint32_t ifmt(uint32_t rt) {
    switch (rt) {
        case 0x02: case 0x03: case 0x04: case 0x08: case 0x0a: case 0x0e: case 0x0f: case 0x10: case 0x30: case 0x31:
        case 0x32: return kR2dUnorm8;
        case 0x4b: case 0x4c: case 0x68: case 0x69: case 0x83: case 0x84: return kR2dInt32;
        case 0x18: case 0x19: case 0x46: case 0x47: case 0x63: case 0x64: case 0x3a: return kR2dInt16;
        case 0x05: case 0x06: case 0x11: case 0x12: case 0x33: case 0x34: case kFmtZ24S8: case kFmtZ24S8AsRgba8:
            return kR2dInt8;
        case 0x15: case 0x16: case 0x43: case 0x44: case 0x60: case 0x61: case 0x4a: case 0x67: case 0x82: return kR2dFloat32;
        case 0x17: case 0x45: case 0x62: case 0x42: case kFmt10102UnormDest: return kR2dFloat16;
        default: return 0xff;
    }
}

struct Target {
    uint32_t fmt = 0, dst_fmt = 0, out_fmt = 0, ifmt = 0, out_type = kA2dOutFloat;
    bool srgb = false;
};

bool target(abi::PipeFmt f, Target& t) {
    const fmt::Info fi = fmt::info(f);
    switch (f) {
        case abi::PipeFmt::kZ24UnormS8Uint: t.fmt = kFmtZ24S8, t.dst_fmt = kFmtZ24S8AsRgba8; break;
        case abi::PipeFmt::kZ16Unorm: t.fmt = t.dst_fmt = kFmt16Unorm; break;
        case abi::PipeFmt::kZ32Float: t.fmt = t.dst_fmt = kFmt32Float; break;
        case abi::PipeFmt::kS8Uint: t.fmt = t.dst_fmt = kFmt8Uint; break; // stencil-only surfaces
        default:
            if (fi.rt == fmt::kFmtNone) return false;
            t.fmt = t.dst_fmt = fi.rt;
    }
    t.ifmt = ifmt(t.fmt);
    if (t.ifmt == 0xff) return false;
    t.srgb = fi.flags & fmt::kSrgb;
    if (t.srgb) t.ifmt = kR2dUnorm8Srgb;
    t.out_fmt = t.fmt == kFmt10102UnormDest ? kFmt16x4Float : t.fmt;
    const fmt::IntInfo ii = fmt::int_info(f);
    if (ii.bits && f != abi::PipeFmt::kS8Uint) t.out_type = ii.sint ? kA2dOutSint : kA2dOutUint;
    if (f == abi::PipeFmt::kS8Uint) t.out_type = kA2dOutUint;
    return true;
}

void setup(pm4::Writer& o, const Target& t, bool solid, uint32_t pixel, uint32_t extra = 0xfu << kA2dMaskShift,
           bool half = false) {
    const uint32_t cntl = (solid ? kA2dSolidColor : 0) | t.fmt << kA2dFormatShift | extra | t.ifmt << kA2dIfmtShift;
    o.reg(kRbA2dBltCntl, cntl), o.reg(kGrasA2dBltCntl, cntl);
    o.reg(kTpl1A2dBltCntl, kA2dTex2d);
    o.reg(kSpA2dOutputInfo, (half ? kA2dOutHalf : 0) | t.out_type << kA2dOutIfmtTypeShift |
                                t.out_fmt << kA2dOutFormatShift | (t.srgb ? kA2dOutSrgb : 0) | 0xfu << kA2dOutMaskShift);
    o.reg(kRbA2dPixelCntl, pixel);
}

void run(pm4::Writer& o) {
    o.event(pm4::kDebugLabel);
    o.pkt(pm4::kBlit, 1), o.put(pm4::kBlitOpScale);
}

// The clear colour in the 2D engine's precision, clamped to the format as the API requires
void clear_color(abi::PipeFmt f, const Target& t, const uint32_t v[4], uint32_t out[4]) {
    const uint8_t kind = gpu::pipe::fmt_info(f).kind;
    if (t.fmt == kFmtZ24S8) {
        const uint32_t d = uint32_t(double(clampf(fl(v[0]), 0, 1)) * 0xffffff + 0.5);
        out[0] = d & 0xff, out[1] = d >> 8 & 0xff, out[2] = d >> 16 & 0xff, out[3] = v[1] & 0xff;
        return;
    }
    if (f == abi::PipeFmt::kS8Uint) {
        out[0] = v[1] & 0xff, out[1] = out[2] = out[3] = 0;
        return;
    }
    if (kind == gpu::pipe::kDepth) {
        out[0] = f32(clampf(fl(v[0]), 0, 1)), out[1] = out[2] = out[3] = 0;
        return;
    }
    const fmt::IntInfo ii = fmt::int_info(f);
    for (uint32_t c = 0; c < 4; ++c) {
        float x = fl(v[c]);
        if (t.srgb && c < 3) x = srgb_encode(clampf(x, 0, 1));
        switch (t.ifmt) {
            case kR2dUnorm8:
            case kR2dUnorm8Srgb:
                out[c] = kind == gpu::pipe::kSnorm ? uint32_t(round_s(clampf(x, -1, 1) * 0x7f)) & 0xff
                                                   : round_u(clampf(x, 0, 1) * 0xff);
                break;
            case kR2dFloat16: out[c] = border::float_to_half(x); break;
            case kR2dFloat32:
                out[c] = kind == gpu::pipe::kUnorm ? f32(clampf(x, 0, 1)) : kind == gpu::pipe::kSnorm ? f32(clampf(x, -1, 1)) : v[c];
                break;
            default: {
                const uint8_t bits = c == 3 ? ii.alpha_bits : ii.bits;
                if (!bits || bits >= 32) {
                    out[c] = v[c];
                } else if (ii.sint) {
                    const int64_t lo = -(int64_t(1) << (bits - 1)), hi = (int64_t(1) << (bits - 1)) - 1, s = int32_t(v[c]);
                    out[c] = uint32_t(s < lo ? lo : s > hi ? hi : s);
                } else {
                    const uint32_t hi = (1u << bits) - 1;
                    out[c] = v[c] > hi ? hi : v[c];
                }
            }
        }
    }
}

bool dest(pm4::Writer& o, const rt::Surface& s, const Target& t, uint32_t layer) {
    const layout::Layout& l = *s.layout;
    const layout::Level& lv = l.levels[s.level];
    const bool tiled = lv.tile == layout::Tile::kTiled;
    const uint32_t swap = uint32_t(tiled ? fmt::Swap::kWzyx : fmt::info(s.format).swap);
    const uint64_t base = s.iova + l.surface_offset(s.level, layer);
    if (base % 64) return false;
    o.put(pm4::type4(kRbA2dDestBufferInfo, 4));
    o.put(t.dst_fmt | uint32_t(lv.tile) << kA2dBufTileShift | swap << kA2dBufSwapShift | (lv.ubwc ? kA2dBufFlags : 0) |
          (t.srgb ? kA2dBufSrgb : 0));
    o.put(static_cast<uint32_t>(base)), o.put(static_cast<uint32_t>(base >> 32));
    o.put(lv.pitch >> 6);
    if (lv.ubwc) {
        const uint64_t flags = s.iova + l.meta_offset(s.level, layer);
        o.put(pm4::type4(kRbA2dDestFlagBufferBase, 3));
        o.put(static_cast<uint32_t>(flags)), o.put(static_cast<uint32_t>(flags >> 32));
        o.put(lv.meta_pitch >> 6 | uint32_t(l.meta_layer_stride >> 9) << kFlagArrayPitchShift);
    }
    return true;
}

// Level, layer range and pitch checks of a blit surface
bool surface_ok(const rt::Surface& s, uint32_t cpp) {
    if (!s.layout || s.level >= s.layout->levels.size() || !s.layers) return false;
    const layout::Layout& l = *s.layout;
    const layout::Level& lv = l.levels[s.level];
    if (l.cpp != cpp * l.samples || lv.pitch % 64 || lv.pitch >> 6 > 0xffff) return false;
    const uint64_t last = s.layer + uint64_t(s.layers) - 1;
    return l.surface_offset(s.level, uint32_t(last)) + lv.size0 <= l.size;
}

// Z24S8 blits as R8G8B8A8: the UBWC compatible variant on compressed levels (freedreno fd6_blitter)
uint32_t z24s8_fmt(const rt::Surface& s) { return s.layout->levels[s.level].ubwc ? kFmtZ24S8AsRgba8 : kFmt8888Unorm; }

uint32_t level_w(const rt::Surface& s) { return s.layout->width >> s.level ? s.layout->width >> s.level : 1; }
uint32_t level_h(const rt::Surface& s) { return s.layout->height >> s.level ? s.layout->height >> s.level : 1; }

} // namespace

void begin(pm4::Writer& o, const ChipInfo& chip) {
    o.event(pm4::kCcuCleanColor), o.event(pm4::kCcuInvalidateColor);
    o.event(pm4::kCcuCleanDepth), o.event(pm4::kCcuInvalidateDepth);
    o.pkt(pm4::kSetMarker, 1), o.put(pm4::kRmBlit2dScale);
    rt::emit_ccu(o, chip);
}

void end(pm4::Writer& o) {
    o.event(pm4::kCcuCleanColor), o.event(pm4::kCcuCleanDepth);
    o.event(pm4::kCacheClean);
    o.pkt(pm4::kWaitForIdle, 0);
}

bool clear_channels(abi::PipeFmt f, uint32_t channels, uint32_t& written) {
    const gpu::pipe::FmtInfo& fi = gpu::pipe::fmt_info(f);
    const uint32_t all = fi.kind == gpu::pipe::kDepth ? 0xfu : (1u << fi.comps) - 1;
    written = channels & all;
    if (!written || written == all) return true;
    if (fi.kind == gpu::pipe::kUint || fi.kind == gpu::pipe::kSint || all != 0xf) return false;
    return written == 0x7 || written == 0x8;
}

bool clear(pm4::Writer& o, const rt::Surface& s, const Rect& r, const uint32_t value[4], uint32_t aspects,
           uint32_t channels) {
    Target t;
    if (!r.w || !r.h || !target(s.format, t)) return false;
    uint32_t written = 0;
    if (t.fmt != kFmtZ24S8 && !clear_channels(s.format, channels, written)) return false;
    if (t.fmt != kFmtZ24S8 && !written) return true;
    if (!surface_ok(s, fmt::info(s.format).cpp)) return false;
    const layout::Layout& l = *s.layout;
    if (uint64_t(r.x) + r.w > level_w(s) || uint64_t(r.y) + r.h > level_h(s)) return false;
    if ((uint64_t(r.x) + r.w) * l.samples > kMaxWidth || uint64_t(r.y) + r.h > kMaxWidth) return false;
    uint32_t pixel = 0;
    if (t.fmt == kFmtZ24S8) {
        aspects &= kAspectDepth | kAspectStencil;
        if (!aspects) return false;
        // Blending keeps the other plane: depth in RGB, stencil in A
        if (aspects == kAspectDepth) pixel = kA2dPixelBlend | kFactorOne << kA2dColorSrcShift | kFactorOne << kA2dAlphaDstShift;
        if (aspects == kAspectStencil) pixel = kA2dPixelBlend | kFactorOne << kA2dColorDstShift | kFactorOne << kA2dAlphaSrcShift;
    } else if (written == 0x7) {
        pixel = kA2dPixelBlend | kFactorOne << kA2dColorSrcShift | kFactorOne << kA2dAlphaDstShift;
    } else if (written == 0x8) {
        pixel = kA2dPixelBlend | kFactorOne << kA2dColorDstShift | kFactorOne << kA2dAlphaSrcShift;
    }
    uint32_t color[4];
    clear_color(s.format, t, value, color);
    // Multisampled surfaces are cleared as rows of samples
    o.reg(kGrasA2dDestTl, xy(r.x * l.samples, r.y));
    o.reg(kGrasA2dDestBr, xy((r.x + r.w) * l.samples - 1, r.y + r.h - 1));
    o.put(pm4::type4(kRbA2dClearColor, 4));
    for (uint32_t c = 0; c < 4; ++c) o.put(color[c]);
    setup(o, t, true, pixel);
    for (uint32_t i = 0; i < s.layers; ++i) {
        if (!dest(o, s, t, s.layer + i)) return false;
        run(o);
    }
    return o.ok;
}

bool blit(pm4::Writer& o, const rt::Surface& dst, const rt::Surface& src, const Blit& b) {
    const bool depth = gpu::pipe::fmt_info(dst.format).kind == gpu::pipe::kDepth;
    const bool z24 = dst.format == abi::PipeFmt::kZ24UnormS8Uint, sz24 = src.format == abi::PipeFmt::kZ24UnormS8Uint;
    // Stencil between Z24S8 and S8 rows: S8 as A8_UNORM, in the A channel (turnip fixup_src/dst_format)
    const bool s8 = (z24 && src.format == abi::PipeFmt::kS8Uint) || (sz24 && dst.format == abi::PipeFmt::kS8Uint);
    if (s8 && b.linear) return false;
    if (depth && !s8 && (dst.format != src.format || b.linear)) return false;
    Target t;
    if (!target(dst.format, t) || dst.layers != src.layers) return false;
    const fmt::Info si = fmt::info(src.format);
    uint32_t sfmt = si.tex;
    if (src.format == abi::PipeFmt::kZ16Unorm || src.format == abi::PipeFmt::kZ32Float) sfmt = t.fmt;
    if (!si.cpp || sfmt == fmt::kFmtNone || si.block_w != 1) return false;
    if (!surface_ok(dst, fmt::info(dst.format).cpp) || !surface_ok(src, si.cpp)) return false;
    // Depth in RGB and stencil in A, selected by the mask
    if (z24) t.fmt = t.dst_fmt = t.out_fmt = z24s8_fmt(dst), t.ifmt = ifmt(t.fmt);
    if (s8 && !z24) t.fmt = t.dst_fmt = t.out_fmt = kFmtA8Unorm, t.ifmt = kR2dUnorm8, t.out_type = kA2dOutFloat;
    if (sz24) sfmt = z24s8_fmt(src);
    if (s8 && z24) sfmt = kFmtA8Unorm;
    const layout::Layout& dl = *dst.layout;
    const layout::Layout& sl = *src.layout;
    const layout::Level& sv = sl.levels[src.level];
    if (dl.samples > 1 && dl.samples != sl.samples) return false;
    if (sv.pitch % kA2dSrcPitchAlign || sv.pitch >= 1u << 21) return false;
    const uint8_t skind = gpu::pipe::fmt_info(src.format).kind, dkind = gpu::pipe::fmt_info(dst.format).kind;
    const bool sint = skind == gpu::pipe::kUint || skind == gpu::pipe::kSint, dint = dkind == gpu::pipe::kUint || dkind == gpu::pipe::kSint;
    if (!s8 && (sint != dint || (sint && b.linear))) return false;

    // Edges in samples of the destination's sample count, as freedreno scales them
    const int64_t n = dl.samples;
    const int64_t sx0 = b.src[0] * n, sx1 = b.src[2] * n, sy0 = b.src[1], sy1 = b.src[3];
    const int64_t dx0 = b.dst[0] * n, dx1 = b.dst[2] * n, dy0 = b.dst[1], dy1 = b.dst[3];
    if (sx0 == sx1 || sy0 == sy1 || dx0 == dx1 || dy0 == dy1) return true;
    auto lo = [](int64_t a, int64_t c) { return a < c ? a : c; };
    auto hi = [](int64_t a, int64_t c) { return a > c ? a : c; };
    if (lo(dx0, dx1) < 0 || lo(dy0, dy1) < 0 || hi(dx0, dx1) > int64_t(level_w(dst)) * n || hi(dy0, dy1) > level_h(dst))
        return false;
    if (lo(sx0, sx1) < 0 || lo(sy0, sy1) < 0 || hi(sx0, sx1) > int64_t(level_w(src)) * n || hi(sy0, sy1) > level_h(src))
        return false;
    if (hi(dx0, dx1) > kMaxWidth || hi(dy0, dy1) > kMaxWidth || hi(sx0, sx1) > kMaxWidth || hi(sy0, sy1) > kMaxWidth)
        return false;
    const bool mx = (sx1 < sx0) != (dx1 < dx0), my = (sy1 < sy0) != (dy1 < dy0);
    const uint32_t rotate = mx && my ? kA2dRotate180 : mx ? kA2dHflip : my ? kA2dVflip : kA2dRotate0;

    o.put(pm4::type4(kGrasA2dSrcXmin, 4));
    o.put(uint32_t(lo(sx0, sx1)) << 8), o.put(uint32_t(hi(sx0, sx1) - 1) << 8);
    o.put(uint32_t(lo(sy0, sy1)) << 8), o.put(uint32_t(hi(sy0, sy1) - 1) << 8);
    o.reg(kGrasA2dDestTl, xy(uint32_t(lo(dx0, dx1)), uint32_t(lo(dy0, dy1))));
    o.reg(kGrasA2dDestBr, xy(uint32_t(hi(dx0, dx1) - 1), uint32_t(hi(dy0, dy1) - 1)));
    if (b.scissor) {
        if (!b.scissor->w || !b.scissor->h) return true;
        o.reg(kGrasA2dScissorTl, xy(b.scissor->x * uint32_t(n), b.scissor->y));
        o.reg(kGrasA2dScissorBr, xy((b.scissor->x + b.scissor->w) * uint32_t(n) - 1, b.scissor->y + b.scissor->h - 1));
    }
    const bool half = src.format == abi::PipeFmt::kR16Float || src.format == abi::PipeFmt::kR16G16Float ||
                      src.format == abi::PipeFmt::kR16G16B16A16Float || src.format == abi::PipeFmt::kR11G11B10Float;
    setup(o, t, false, 0,
          rotate | (b.scissor ? kA2dScissor : 0) | (b.mask & 0xfu) << kA2dMaskShift |
              (t.fmt == kFmtZ24S8AsRgba8 ? kA2dSrcYuv : 0),
          half);

    const bool stiled = sv.tile == layout::Tile::kTiled;
    const uint32_t sswap = uint32_t(stiled ? fmt::Swap::kWzyx : si.swap);
    const uint32_t ssamples = 31 - __builtin_clz(sl.samples);
    const bool average = sl.samples > 1 && dl.samples == 1 && !sint && !depth;
    const uint32_t sinfo = sfmt | uint32_t(sv.tile) << kA2dBufTileShift | sswap << kA2dBufSwapShift |
                           (sv.ubwc ? kA2dBufFlags : 0) | (si.flags & fmt::kSrgb ? kA2dBufSrgb : 0) |
                           ssamples << kA2dSrcSamplesShift | (b.linear ? kA2dSrcFilter : 0) |
                           (average ? kA2dSrcSamplesAverage : 0) | kA2dSrcUnk20 | kA2dSrcUnk22;
    for (uint32_t i = 0; i < dst.layers; ++i) {
        const uint64_t sb = src.iova + sl.surface_offset(src.level, src.layer + i);
        if (sb % 64) return false;
        o.reg(kTpl1A2dSrcTextureInfo, sinfo);
        o.reg(kTpl1A2dSrcTextureSize, level_w(src) * uint32_t(n) | level_h(src) << 15);
        o.reg64(kTpl1A2dSrcTextureBase, sb);
        o.reg(kTpl1A2dSrcTexturePitch, sv.pitch << kA2dSrcPitchShift);
        const uint64_t sf = sv.ubwc ? src.iova + sl.meta_offset(src.level, src.layer + i) : 0;
        o.reg64(kTpl1A2dSrcTextureFlagBase, sf);
        o.reg(kTpl1A2dSrcTextureFlagPitch, sv.ubwc ? sv.meta_pitch >> 6 : 0);
        if (!dest(o, dst, t, dst.layer + i)) return false;
        run(o);
    }
    return o.ok;
}

bool copy(pm4::Writer& o, uint64_t dst, uint64_t src, uint64_t bytes) {
    if (!bytes) return true;
    // The widest block all three are aligned to
    const uint64_t a = dst | src | bytes;
    const uint32_t block = a % 16 == 0 ? 16 : a % 4 == 0 ? 4 : 1;
    const uint32_t f = block == 16 ? kFmt32x4Uint : block == 4 ? kFmt32Uint : kFmt8Unorm;
    Target t;
    t.fmt = t.dst_fmt = t.out_fmt = f;
    t.ifmt = block == 1 ? kR2dUnorm8 : kR2dInt32;
    t.out_type = block == 1 ? kA2dOutFloat : kA2dOutUint;
    setup(o, t, false, 0);
    for (uint64_t blocks = bytes / block; blocks;) {
        const uint32_t sx = uint32_t(src & 63) / block, dx = uint32_t(dst & 63) / block;
        uint64_t w = blocks;
        if (w > kMaxWidth - sx) w = kMaxWidth - sx;
        if (w > kMaxWidth - dx) w = kMaxWidth - dx;
        const uint64_t sb = src & ~uint64_t(63), db = dst & ~uint64_t(63);
        o.reg(kTpl1A2dSrcTextureInfo, f | uint32_t(fmt::Swap::kWzyx) << kA2dBufSwapShift | kA2dSrcUnk20 | kA2dSrcUnk22);
        o.reg(kTpl1A2dSrcTextureSize, uint32_t(sx + w) | 1u << 15);
        o.reg64(kTpl1A2dSrcTextureBase, sb);
        o.reg(kTpl1A2dSrcTexturePitch, 0); // one row
        o.put(pm4::type4(kRbA2dDestBufferInfo, 4));
        o.put(f | uint32_t(fmt::Swap::kWzyx) << kA2dBufSwapShift);
        o.put(static_cast<uint32_t>(db)), o.put(static_cast<uint32_t>(db >> 32));
        o.put(0);
        o.put(pm4::type4(kGrasA2dSrcXmin, 4));
        o.put(sx << 8), o.put(uint32_t(sx + w - 1) << 8), o.put(0), o.put(0);
        o.reg(kGrasA2dDestTl, xy(dx, 0)), o.reg(kGrasA2dDestBr, xy(uint32_t(dx + w - 1), 0));
        run(o);
        src += w * block, dst += w * block, blocks -= w;
    }
    return o.ok;
}

} // namespace fb::adreno::blit
