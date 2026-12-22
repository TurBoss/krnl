// Rendition Verite V2x00: fills as pixel engine triangles and copies by Next_Bitblt of the GL microcode
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/rendition-verite/verite_internal.h"

#include "core/shader/fmath.h"
#include "drivers/common/fixed_util.h"

namespace fb::verite {

namespace fm = gpu::fmath;

namespace {

constexpr uint32_t kBand = kMaxCoord - 8; // rows and columns per pass: the pixel engine draws below 2048
constexpr uint32_t kRowPitch = 4096;        // of single rows: any pitch the stride codes address

} // namespace

uint32_t fmt_of_cpp(uint32_t cpp) { return cpp == 1 ? kFmt332 : cpp == 2 ? kFmt565 : kFmt8888; }

namespace {

uint32_t screen_fmt(const FbDev* b) {
    switch (b->depth()) {
    case 8: return kFmt332;
    case 15: return kFmt1555;
    case 16: return kFmt565;
    default: return kFmt8888;
    }
}

uint32_t rep5(uint32_t v) { return v << 3 | v >> 2; }

void band_state(VeriteDev* d, uint32_t base, uint32_t fmt) {
    spr(d, kDstBase, base), spr(d, kDstFmt, fmt);
    spr(d, kDstMode, kAluCopy | kZAlways << kZModeShift);
}

} // namespace

// ARGB of a pixel, the low bits repeating the high ones: the engine's conversion back gives the same bits whether it
// truncates or rounds
uint32_t expand_pixel(uint32_t fmt, uint32_t p) {
    uint32_t a = 255, r, g, b;
    switch (fmt) {
    case kFmt332: {
        const uint32_t r3 = p >> 5 & 7u, g3 = p >> 2 & 7u;
        r = r3 << 5 | r3 << 2 | r3 >> 1, g = g3 << 5 | g3 << 2 | g3 >> 1, b = (p & 3u) * 0x55u;
        break;
    }
    case kFmt565: r = rep5(p >> 11 & 31u), g = (p >> 5 & 63u) << 2 | (p >> 9 & 3u), b = rep5(p & 31u); break;
    case kFmt1555: a = p & 0x8000u ? 255u : 0u, r = rep5(p >> 10 & 31u), g = rep5(p >> 5 & 31u), b = rep5(p & 31u); break;
    case kFmt4444: a = (p >> 12 & 15u) * 17u, r = (p >> 8 & 15u) * 17u, g = (p >> 4 & 15u) * 17u, b = (p & 15u) * 17u; break;
    default: return p;
    }
    return a << 24 | r << 16 | g << 8 | b;
}

// A rectangle of pixel value px (in s.fmt) through the plane mask pmask (replicated to 32 bits)
bool fill_rect(VeriteDev* d, const Surf& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t px, uint32_t pmask) {
    if (d->dead || !d->uc_running || !w || !h || s.pitch % s.cpp) return false;
    const int code = stride_code(s.pitch);
    if (code < 0) { // a pitch the stride codes do not address: rows one at a time
        for (uint32_t j = 0; j < h; ++j) {
            const uint32_t row = s.off + (y + j) * s.pitch;
            if ((row & 3u) % s.cpp || !fill_rect(d, {row & ~3u, kRowPitch, s.fmt, s.cpp}, x + (row & 3u) / s.cpp, 0, w, 1, px, pmask)) return false;
        }
        return true;
    }
    if (s.off & 3u) return false;
    const uint32_t c = expand_pixel(s.fmt, px);
    const float col[4] = {static_cast<float>(c >> 16 & 255u), static_cast<float>(c >> 24), static_cast<float>(c >> 8 & 255u),
                          static_cast<float>(c & 255u)}; // R A G B
    constexpr uint32_t fmt = vertex_format(kXy, kKa);
    for (uint32_t by = 0; by < h; by += kBand)
        for (uint32_t bx = 0; bx < w; bx += kBand) {
            const uint32_t ox = (x + bx) & ~3u, oy = y + by; // DstBase stays word aligned
            const uint32_t x0 = x + bx - ox, bw = w - bx < kBand ? w - bx : kBand, bh = h - by < kBand ? h - by : kBand;
            band_state(d, s.off + oy * s.pitch + ox * s.cpp, s.fmt);
            spr(d, kStride, static_cast<uint32_t>(code) << 8);
            spr(d, kPMask, pmask);
            spr(d, kSrcBase, s.off), spr(d, kSrcMask, 0), spr(d, kSrcMode, 0);
            spr(d, kScissorX, x0 << 16 | (x0 + bw)), spr(d, kScissorY, bh);
            // two triangles a pixel beyond the scissor on every side
            const float l = static_cast<float>(x0) - 1.0f, r = static_cast<float>(x0 + bw) + 1.0f, t = -1.0f, b = static_cast<float>(bh) + 1.0f;
            const float quad[2][3][2] = {{{l, t}, {r, t}, {r, b}}, {{l, t}, {r, b}, {l, b}}};
            for (const auto& tri : quad) {
                cmd(d, fmt << 16 | kCmdTriangle);
                for (const auto& v : tri) {
                    for (float f : col) cmd(d, fm::bits(f));
                    cmd(d, fm::bits(v[0])), cmd(d, fm::bits(v[1]));
                }
            }
        }
    ++d->fills;
    return true;
}

// Copy of pixels of one size; Next_Bitblt orders the rows and columns of overlapping copies within one base and stride,
// passes of up to 2048 rows go in the order that keeps sources unread until they are copied
bool copy_rect(VeriteDev* d, const Surf& dst, uint32_t dx, uint32_t dy, const Surf& src, uint32_t sx, uint32_t sy, uint32_t w,
               uint32_t h) {
    const int dc = stride_code(dst.pitch), sc = stride_code(src.pitch);
    if (d->dead || !d->uc_running || dst.cpp != src.cpp || !w || !h || dst.pitch % dst.cpp || src.pitch % src.cpp) return false;
    const bool same = dst.off == src.off && dst.pitch == src.pitch;
    if (dc < 0 || sc < 0) { // rows one at a time, in the order of an overlapping copy
        for (uint32_t i = 0; i < h; ++i) {
            const uint32_t j = same && dy > sy ? h - 1 - i : i, dr = dst.off + (dy + j) * dst.pitch, sr = src.off + (sy + j) * src.pitch;
            if ((dr & 3u) % dst.cpp || (sr & 3u) % src.cpp ||
                !copy_rect(d, {dr & ~3u, kRowPitch, dst.fmt, dst.cpp}, dx + (dr & 3u) / dst.cpp, 0, {sr & ~3u, kRowPitch, src.fmt, src.cpp},
                           sx + (sr & 3u) / src.cpp, 0, w, 1))
                return false;
        }
        return true;
    }
    if (dst.off & 3u) return false;
    const uint32_t dist = dy > sy ? dy - sy : sy - dy;
    const uint32_t band = same && dist < kBand ? kBand - dist : kBand;
    const uint32_t ox = (dx < sx ? dx : sx) & ~3u; // one column origin for both
    const uint32_t right = (dx > sx ? dx : sx) + w - ox;
    if (right > kMaxCoord) return false;
    const bool up = same && dy > sy; // bottom band first
    for (uint32_t done = 0; done < h;) {
        const uint32_t bh = h - done < band ? h - done : band;
        const uint32_t k = up ? h - done - bh : done;
        const uint32_t oy_d = same && dist < kBand ? (dy < sy ? dy : sy) + k : dy + k, oy_s = same && dist < kBand ? oy_d : sy + k;
        const uint32_t ddy = dy + k - oy_d, sdy = sy + k - oy_s;
        band_state(d, dst.off + oy_d * dst.pitch + ox * dst.cpp, fmt_of_cpp(dst.cpp));
        spr(d, kStride, static_cast<uint32_t>(sc) | static_cast<uint32_t>(dc) << 8);
        spr(d, kPMask, ~0u);
        spr(d, kSrcBase, src.off + oy_s * src.pitch + ox * src.cpp);
        spr(d, kSrcMask, 0x07ff07ffu), spr(d, kSrcMode, kFuncReplace << kSrcFuncShift); // SrcFmt 0: the destination's
        spr(d, kScissorX, (dx - ox) << 16 | (dx - ox + w)), spr(d, kScissorY, ddy << 16 | (ddy + bh));
        cmd(d, kCmdBlit), cmd(d, (dx - ox) << 16 | ddy), cmd(d, w << 16 | bh), cmd(d, (sx - ox) << 16 | sdy);
        done += bh;
    }
    ++d->blits;
    return true;
}

namespace {

// Byte k of the engine word (0: the high, left one) that CPU byte b of a word is under MemEndian mode m
uint32_t engine_byte(uint32_t m, uint32_t b) { return (24 - static_cast<uint32_t>(__builtin_ctz(aperture_word(m, 0xffu << 8 * b)))) / 8; }

// The engine word whose CPU bytes repeat the host value v of cpp bytes
uint32_t pattern(uint32_t m, uint32_t v, uint32_t cpp, uint8_t* bytes) {
    const uint8_t v1 = static_cast<uint8_t>(v);
    const uint16_t v2 = static_cast<uint16_t>(v);
    for (uint32_t i = 0; i < 4; i += cpp) __builtin_memcpy(bytes + i, cpp == 1 ? static_cast<const void*>(&v1) : cpp == 2 ? static_cast<const void*>(&v2) : &v, cpp);
    return aperture_word(m, bytes[0] | bytes[1] << 8 | bytes[2] << 16 | static_cast<uint32_t>(bytes[3]) << 24);
}

// Byte columns [b0, b1) of the CPU's rows as engine bytes: whole words in one pass of 32 bit pixels, the others one
// column each at their engine position
template <typename Fn> void split(VeriteDev* d, uint32_t b0, uint32_t b1, bool backwards, Fn&& fn) {
    const uint32_t w0 = fm::min(fixed::align_to(b0, 4), b1), w1 = fm::max(b1 & ~3u, w0);
    auto bytes = [&](uint32_t from, uint32_t to) {
        for (uint32_t i = 0; i < to - from; ++i) {
            const uint32_t b = backwards ? to - 1 - i : from + i;
            fn((b & ~3u) + engine_byte(d->aperture, b & 3u), b, 1u);
        }
    };
    if (backwards) bytes(w1, b1);
    else bytes(b0, w0);
    if (w1 > w0) fn(w0, w0, (w1 - w0) / 4 * 4);
    if (backwards) bytes(b0, w0);
    else bytes(w1, b1);
}

} // namespace

// Pixels of cpp bytes as the CPU sees them (linear surfaces); the plane mask pmask is a pixel value of cpp bytes
bool fill_cpu(VeriteDev* d, uint32_t addr, uint32_t pitch, uint32_t cpp, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t px, uint32_t pmask) {
    uint8_t pb[4], mb[4];
    const uint32_t e = pattern(d->aperture, px, cpp, pb), em = pattern(d->aperture, pmask, cpp, mb);
    if (native(d, cpp)) return fill_rect(d, {addr, pitch, fmt_of_cpp(cpp), cpp}, x, y, w, h, px, em);
    if ((addr & 3u) || (pitch & 3u)) return false;
    bool ok = true;
    split(d, x * cpp, (x + w) * cpp, false, [&](uint32_t col, uint32_t b, uint32_t n) {
        if (n == 1) ok &= fill_rect(d, {addr, pitch, kFmt332, 1}, col, y, 1, h, pb[b & 3u], mb[b & 3u] * 0x01010101u);
        else ok &= fill_rect(d, {addr, pitch, kFmt8888, 4}, col / 4, y, n / 4, h, e, em);
    });
    return ok;
}

// A copy of such pixels; other than in the host's order only between columns of one place in the word
bool copy_cpu(VeriteDev* d, uint32_t daddr, uint32_t dpitch, uint32_t dx, uint32_t dy, uint32_t saddr, uint32_t spitch, uint32_t sx,
              uint32_t sy, uint32_t w, uint32_t h, uint32_t cpp) {
    if (native(d, cpp)) return copy_rect(d, {daddr, dpitch, fmt_of_cpp(cpp), cpp}, dx, dy, {saddr, spitch, fmt_of_cpp(cpp), cpp}, sx, sy, w, h);
    const uint32_t db = dx * cpp, sb = sx * cpp;
    if ((daddr & 3u) || (saddr & 3u) || (dpitch & 3u) || (spitch & 3u) || (db & 3u) != (sb & 3u)) return false;
    bool ok = true;
    const bool right = daddr == saddr && dpitch == spitch && db > sb; // pieces from the right: none overwrites a later source
    split(d, sb, sb + w * cpp, right, [&](uint32_t col, uint32_t, uint32_t n) {
        const uint32_t dcol = col + db - sb;
        if (n == 1) ok &= copy_rect(d, {daddr, dpitch, kFmt332, 1}, dcol, dy, {saddr, spitch, kFmt332, 1}, col, sy, 1, h);
        else ok &= copy_rect(d, {daddr, dpitch, kFmt8888, 4}, dcol / 4, dy, {saddr, spitch, kFmt8888, 4}, col / 4, sy, n / 4, h);
    });
    return ok;
}

namespace {

bool hw_fill_rect(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    const uint32_t cpp = self->bpp / 8;
    return fill_rect(dev_of(self), {local(off), pitch_px * cpp, screen_fmt(self), cpp}, x, y, w, h, rgb, ~0u);
}

bool hw_blit_2d(FbDev* self, uint32_t doff, uint32_t soff, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w,
                uint32_t h) {
    const uint32_t cpp = self->bpp / 8, f = screen_fmt(self);
    return copy_rect(dev_of(self), {local(doff), pitch_px * cpp, f, cpp}, dx, dy, {local(soff), pitch_px * cpp, f, cpp}, sx, sy, w, h);
}

bool hw_fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t px) {
    if ((bytes != 1 && bytes != 2 && bytes != 4) || a.off + kUcReserve > UINT32_MAX) return false;
    return fill_cpu(dev_of(self), local(a.off), a.pitch, bytes, a.x, a.y, w, h, px, ~0u);
}

bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    if ((bytes != 1 && bytes != 2 && bytes != 4) || dst.off + kUcReserve > UINT32_MAX || src.off + kUcReserve > UINT32_MAX) return false;
    return copy_cpu(dev_of(self), local(dst.off), dst.pitch, dst.x, dst.y, local(src.off), src.pitch, src.x, src.y, w, h, bytes);
}

// Depth words as 16 bit pixels (565 keeps every bit)
bool hw_clear_z16(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t w, uint32_t h, uint16_t z) {
    return fill_cpu(dev_of(self), local(off), pitch_px * 2, 2, 0, 0, w, h, z, ~0u);
}

} // namespace

void init_2d(FbDev& b) {
    b.hw_fill_rect = hw_fill_rect, b.hw_blit_2d = hw_blit_2d;
    b.hw_fill_area = hw_fill_area, b.hw_copy_area = hw_copy_area;
    b.hw_clear_z16 = hw_clear_z16;
}

} // namespace fb::verite
