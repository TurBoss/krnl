// sis-300: 2D fills and copies, the 300 engine through the sis-common register lists, the 6326 engine of its own
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/sis-300/sis300.h"

namespace fb::sis300 {

// The 6326 2D engine works in the pixel size of the display mode (SR06)
uint32_t sis_2d_cpp_6326(SisDev* d) {
    const uint8_t sr06 = d->io.sr(0x06);
    return sr06 & 0x10 ? 3 : sr06 & 0x0c ? 2 : 1;
}

namespace {

void emit(SisDev* d, const sis::Op2d& o) {
    if (!sis_queue_wait(d, static_cast<int32_t>(o.n))) return;
    for (uint32_t i = 0; i < o.n; ++i) w32(d->mmio, o.reg[i], o.val[i]);
    d->work = true;
}

// A start below the 16 byte alignment moves into x
bool split(uint32_t off, uint32_t cpp, uint32_t& base, uint32_t& x) {
    const uint32_t extra = off & 15u;
    if (extra % cpp) return false;
    base = off - extra, x += extra / cpp;
    return true;
}

// Fills replicate the colour at the screen's pixel size; copies move bytes and take any (unverified on hardware)
bool rect_6326(SisDev* d, uint32_t off, uint32_t pitch, uint32_t cpp, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t& addr,
               bool fill) {
    if (!pitch || pitch % cpp || pitch > k62dMaxPitch || !w || !h || uint64_t{w} * cpp > k62dMaxDim || h > k62dMaxDim ||
        (uint64_t{x} + w) * cpp > pitch || (fill && cpp != sis_2d_cpp_6326(d)))
        return false;
    const uint64_t a = uint64_t{off} + uint64_t{y} * pitch + uint64_t{x} * cpp;
    if (a + uint64_t{h - 1} * pitch + uint64_t{w} * cpp > d->engine_end) return false;
    addr = static_cast<uint32_t>(a);
    return true;
}

// The 300 fills with the colour as pattern: the same operation with the pattern in place of the source
uint8_t pattern_rop(uint8_t rop) {
    uint8_t p = 0;
    for (uint32_t i = 0; i < 8; ++i) p |= static_cast<uint8_t>((rop >> ((i >> 2 & 1) << 1 | (i & 1)) & 1) << i);
    return p;
}

bool in_reach(SisDev* d, uint32_t off, uint32_t pitch, uint32_t cpp, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    return uint64_t{off} + (uint64_t{y} + h - 1) * pitch + (uint64_t{x} + w) * cpp <= d->engine_end;
}

} // namespace

bool sis_fill(SisDev* d, uint32_t off, uint32_t pitch, uint32_t cpp, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel,
              uint8_t rop) {
    if (d->hung) return false;
    if (is6326(d)) {
        uint32_t dst;
        if (!rect_6326(d, off, pitch, cpp, x, y, w, h, dst, true) || !sis_wait_engine(d)) return false;
        sis_out(d, k6Fg, uint32_t{rop} << 24 | (pixel & 0xffffff));
        sis_out(d, k6Bg, uint32_t{rop} << 24 | (pixel & 0xffffff));
        sis_out(d, k6Pitch, pitch << 16 | pitch);
        sis_out(d, k6HeightWidth, (h - 1) << 16 | (w * cpp - 1));
        sis_out(d, k6Dst, dst);
        sis_out16(d, k6Cmd, static_cast<uint16_t>(k6CmdSrcBg | k6CmdXInc | k6CmdYInc));
        ++d->fills;
        return !d->hung;
    }
    uint32_t base;
    sis::Op2d o;
    if (!in_reach(d, off, pitch, cpp, x, y, w, h) || !split(off, cpp, base, x) || !sis::op2d_fill(d->gen, {base, pitch, cpp}, x, y, w, h, pixel, o, pattern_rop(rop)))
        return false;
    emit(d, o);
    ++d->fills;
    return !d->hung;
}

// Bits outside planes keep their value: an AND fill, then an OR fill
bool sis_fill_masked(SisDev* d, uint32_t off, uint32_t pitch, uint32_t cpp, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel,
                     uint32_t planes) {
    return sis_fill(d, off, pitch, cpp, x, y, w, h, ~planes, k6RopAnd) && sis_fill(d, off, pitch, cpp, x, y, w, h, pixel & planes, k6RopOr);
}

bool sis_copy(SisDev* d, uint32_t dst, uint32_t dpitch, uint32_t dx, uint32_t dy, uint32_t src, uint32_t spitch, uint32_t sx, uint32_t sy,
              uint32_t w, uint32_t h, uint32_t cpp) {
    if (d->hung) return false;
    if (is6326(d)) {
        uint32_t s, t;
        if (!rect_6326(d, src, spitch, cpp, sx, sy, w, h, s, false) || !rect_6326(d, dst, dpitch, cpp, dx, dy, w, h, t, false)) return false;
        uint32_t cmd = k6CmdSrcVideo | k6CmdXInc | k6CmdYInc;
        if (src == dst && spitch == dpitch) {
            if (sy < dy) {
                cmd &= ~k6CmdYInc;
                s += (h - 1) * spitch, t += (h - 1) * spitch;
            } else if (sy == dy && sx < dx) {
                cmd &= ~k6CmdXInc;
                s += w * cpp - 1, t += w * cpp - 1;
            }
        } else if (uint64_t{s} < uint64_t{t} + uint64_t{h - 1} * dpitch + w * cpp && uint64_t{t} < uint64_t{s} + uint64_t{h - 1} * spitch + w * cpp) {
            return false; // overlap of two different surfaces
        }
        if (!sis_wait_engine(d)) return false;
        sis_out(d, k6Fg, k6RopSrc << 24);
        sis_out(d, k6Bg, k6RopSrc << 24);
        sis_out(d, k6Pitch, dpitch << 16 | spitch);
        sis_out(d, k6HeightWidth, (h - 1) << 16 | (w * cpp - 1));
        sis_out(d, k6Src, s);
        sis_out(d, k6Dst, t);
        sis_out16(d, k6Cmd, static_cast<uint16_t>(cmd));
        ++d->blits;
        return !d->hung;
    }
    uint32_t sb, db;
    if (!in_reach(d, src, spitch, cpp, sx, sy, w, h) || !in_reach(d, dst, dpitch, cpp, dx, dy, w, h) || !split(src, cpp, sb, sx) ||
        !split(dst, cpp, db, dx))
        return false;
    // Overlap is handled inside one surface only
    const bool same = sb == db && spitch == dpitch;
    if (!same) {
        const uint64_t s0 = uint64_t{sb} + uint64_t{sy} * spitch, s1 = uint64_t{sb} + (uint64_t{sy} + h) * spitch;
        const uint64_t d0 = uint64_t{db} + uint64_t{dy} * dpitch, d1 = uint64_t{db} + (uint64_t{dy} + h) * dpitch;
        if (s0 < d1 && d0 < s1) return false;
    }
    sis::Op2d o;
    if (!sis::op2d_copy(d->gen, {sb, spitch, cpp}, sx, sy, {db, dpitch, cpp}, dx, dy, w, h, o)) return false;
    emit(d, o);
    ++d->blits;
    return !d->hung;
}

namespace {

uint32_t screen_cpp(const FbDev* self) { return depth_bpp(self->depth()) / 8; }

bool fill_rect(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel) {
    const uint32_t cpp = screen_cpp(self);
    return sis_fill(sis(self), off, pitch_px * cpp, cpp, x, y, w, h, pixel);
}
bool blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w,
             uint32_t h) {
    const uint32_t cpp = screen_cpp(self);
    return sis_copy(sis(self), dst, pitch_px * cpp, dx, dy, src, pitch_px * cpp, sx, sy, w, h, cpp);
}
bool fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    if (a.off > UINT32_MAX) return false;
    return sis_fill(sis(self), static_cast<uint32_t>(a.off), a.pitch, bytes, a.x, a.y, w, h, pixel);
}
bool copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    if (dst.off > UINT32_MAX || src.off > UINT32_MAX) return false;
    return sis_copy(sis(self), static_cast<uint32_t>(dst.off), dst.pitch, dst.x, dst.y, static_cast<uint32_t>(src.off), src.pitch, src.x,
                    src.y, w, h, bytes);
}
bool clear_z16(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t w, uint32_t h, uint16_t z) {
    return sis_fill(sis(self), off, pitch_px * 2, 2, 0, 0, w, h, z);
}
// mask: bit 0 depth, bit 1 stencil. The 2D engine writes whole values, a part goes through one 3D quad.
bool clear_z24s8(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t w, uint32_t h, uint32_t v, uint32_t mask) {
    SisDev* d = sis(self);
    if ((mask & 3) == 3) return sis_fill(d, off, pitch_px * 4, 4, 0, 0, w, h, v);
    if (!(mask & 3)) return true;
    return sis_fill_masked(d, off, pitch_px * 4, 4, 0, 0, w, h, v, (mask & 1 ? 0x00ffffffu : 0u) | (mask & 2 ? 0xff000000u : 0u));
}

} // namespace

void sis_init_2d(SisDev* d) {
    FbDev& b = d->base;
    b.hw_fill_rect = fill_rect, b.hw_blit_2d = blit_2d;
    b.hw_fill_area = fill_area, b.hw_copy_area = copy_area;
    b.hw_clear_z16 = clear_z16;
    if (!is6326(d)) b.hw_clear_z24s8 = clear_z24s8;
}

} // namespace fb::sis300
