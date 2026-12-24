// Number Nine Imagine 128 boards: 2D fills and copies of the drawing engine
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/number9-i128/i128_internal.h"

namespace fb::i128 {

namespace {

constexpr uint32_t kStripRows = kMax2dY, kStripCols = kMax2dX - 16; // a strip leaves room for the column of its origin

uint32_t dsize(uint32_t cpp) { return cpp == 4 ? kDsize8888 : cpp == 2 ? kDsize565 : kDsize332; }

// Series 1-3 as the X driver sets them: 16 bit pixels are size 1 (3 is "no bits"), the T2R with memory mode bits
// (i128exa.c:70-86, i128accel.c:488-500)
uint32_t buf_ctrl(const I128Dev* d, uint32_t cpp) {
    if (d->chip->series == 4) return dsize(cpp) << kDsizeShift;
    const uint32_t size = (cpp == 4 ? kDsize8888 : cpp == 2 ? kDsize1555 : kDsize332) << kDsizeShift;
    if (d->chip->series != 3) return size;
    return size | (d->mem == Mem::kSgram ? kBcMdmPln : kBcBlkEna);
}

// The Imagine 128 BITBLT fails at these widths ("dest exactly 8 pages wide"); the X driver splits off the first columns
// (i128accel.c:96-99, 134-176)
uint32_t blit_split(const I128Dev* d, uint32_t cpp, uint32_t w) {
    static constexpr uint32_t kMin[] = {0x62, 0x32, 0x1a}, kMax[] = {0x80, 0x40, 0x20}, kSplit[] = {0x20, 0x10, 0x08};
    if (d->chip->series != 1) return 0;
    const uint32_t i = cpp == 4 ? 2 : cpp == 2 ? 1 : 0;
    return w >= kMin[i] && w <= kMax[i] ? kSplit[i] : 0;
}

// The origin register takes 16 byte units: the rest of the address goes into x, rows into the origin
void origin(const Target2d& t, uint32_t x, uint32_t y, uint32_t& org, uint32_t& ox) {
    const uint32_t at = t.off + y * t.pitch + x * t.cpp;
    org = at & ~15u, ox = (at & 15u) / t.cpp;
}

bool usable(I128Dev* d, const Target2d& t, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    return !d->dead && w && h && (t.cpp == 1 || t.cpp == 2 || t.cpp == 4) && !(t.off % t.cpp) && t.pitch && !(t.pitch & 15u) &&
           t.pitch <= kMax2dX * t.cpp && x * t.cpp + w * t.cpp <= t.pitch && uint64_t{t.off} + uint64_t{y + h - 1} * t.pitch + (x + w) * t.cpp <= d->list_off;
}

// The registers every 2D command takes; 2D commands blend with ACNTRL too, its BE is sticky. Series 1 and 2: no ACNTRL
// (the X driver writes it on the T2R and T2R4 only, i128accel.c:518-520)
void setup(I128Dev* d, uint32_t cpp, uint32_t org, uint32_t pitch, uint32_t x, uint32_t w, uint32_t h, uint32_t cmd) {
    if (!d->ctx_2d) dl_shadow_reset(d);
    d->ctx_2d = true;
    dl_reg(d, kBufCtrl, buf_ctrl(d, cpp));
    dl_reg(d, kDeDorg, org);
    dl_reg(d, kDeDptch, pitch);
    dl_reg(d, kMask, ~0u);
    if (d->chip->series >= 3) dl_reg(d, kAcntrl, 0);
    dl_reg(d, kClptl, x << 16);
    dl_reg(d, kClpbr, (x + w - 1) << 16 | (h - 1));
    dl_reg(d, kCmd, cmd);
}

void solid_one(I128Dev* d, const Target2d& t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t value, uint32_t rop) {
    uint32_t org, ox;
    origin(t, x, y, org, ox);
    dl_reserve(d, 13);
    setup(d, t.cpp, org, t.pitch, ox, w, h, kOpcBitblt | rop << kRopShift | kStyleSolid | kClipIn);
    dl_reg(d, kFore, value);
    dl_reg(d, kXy3, 0);
    dl_reg(d, kXy2, w << 16 | h);
    dl_reg(d, kXy0, 0);
    dl_trigger(d, kXy1, ox << 16);
    ++d->fills;
}

void solid(I128Dev* d, const Target2d& t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t value, uint32_t rop) {
    for (uint32_t row = 0; row < h; row += kStripRows)
        for (uint32_t col = 0; col < w; col += kStripCols) {
            const uint32_t sw = w - col < kStripCols ? w - col : kStripCols, sh = h - row < kStripRows ? h - row : kStripRows;
            const uint32_t split = blit_split(d, t.cpp, sw);
            if (split) solid_one(d, t, x + col, y + row, split, sh, value, rop);
            solid_one(d, t, x + col + split, y + row, sw - split, sh, value, rop);
        }
}

} // namespace

// The plane mask register masks nothing on this chip: other masks are two logic operations
bool fill_2d(I128Dev* d, const Target2d& t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t value, uint32_t mask) {
    if (!usable(d, t, x, y, w, h)) return false;
    const uint32_t all = t.cpp == 4 ? ~0u : (1u << (8 * t.cpp)) - 1u;
    mask &= all, value &= all;
    if (!mask) return true;
    if (mask == all) return solid(d, t, x, y, w, h, value, kRopCopy), true;
    solid(d, t, x, y, w, h, ~mask & all, kRopAnd);
    if (value & mask) solid(d, t, x, y, w, h, value & mask, kRopOr);
    return true;
}

// Overlapping copies in one surface run backwards from the last column or row: the engine starts at the corner it is given
bool copy_2d(I128Dev* d, const Target2d& dst, uint32_t dx, uint32_t dy, const Target2d& src, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    if (!usable(d, dst, dx, dy, w, h) || !usable(d, src, sx, sy, w, h) || dst.cpp != src.cpp) return false;
    const bool same = dst.off == src.off && dst.pitch == src.pitch && dy < sy + h && sy < dy + h; // rows overlap
    bool back = same && (dy > sy || (dy == sy && dx > sx));
    if (h > kStripRows || w > kStripCols) { // in strips, ordered as the overlap needs
        for (uint32_t i = 0; i < h; i += kStripRows) {
            const uint32_t row = back && dy > sy ? h - (i + kStripRows < h ? i + kStripRows : h) : i, sh = h - i < kStripRows ? h - i : kStripRows;
            for (uint32_t j = 0; j < w; j += kStripCols) {
                const uint32_t col = back && dy == sy ? w - (j + kStripCols < w ? j + kStripCols : w) : j, sw = w - j < kStripCols ? w - j : kStripCols;
                if (!copy_2d(d, dst, dx + col, dy + row, src, sx + col, sy + row, sw, sh)) return false;
            }
        }
        return true;
    }
    if (const uint32_t split = blit_split(d, dst.cpp, w)) { // the part towards which the copy moves first
        if (dx > sx) return copy_2d(d, dst, dx + split, dy, src, sx + split, sy, w - split, h) && copy_2d(d, dst, dx, dy, src, sx, sy, split, h);
        return copy_2d(d, dst, dx, dy, src, sx, sy, split, h) && copy_2d(d, dst, dx + split, dy, src, sx + split, sy, w - split, h);
    }
    if (back && dy == sy && !d->chip->blit_rl) { // columns of the shift each, from the right
        const uint32_t shift = dx - sx;
        if (shift < w) {
            for (uint32_t end = w; end;) {
                const uint32_t n = end < shift ? end : shift;
                end -= n;
                if (!copy_2d(d, dst, dx + end, dy, src, sx + end, sy, n, h)) return false;
            }
            return true;
        }
        back = false;
    }
    uint32_t dorg, dox, sorg, sox;
    // within one surface both rows count from the origin of the upper one, which keeps the direction of the copy
    const uint32_t dtop = same ? (dy < sy ? dy : sy) : dy, stop = same ? dtop : sy;
    origin(dst, dx, dtop, dorg, dox), origin(src, sx, stop, sorg, sox);
    uint32_t ady = dy - dtop, asy = sy - stop, adx = dox, asx = sox, dir = 0;
    if (back && dy == sy) dir = kDirRl, adx += w - 1, asx += w - 1;
    else if (back) dir = kDirBt, ady += h - 1, asy += h - 1;
    if ((dy - dtop) + h > kMax2dY || (sy - stop) + h > kMax2dY) return false;
    dl_reserve(d, 15);
    setup(d, dst.cpp, dorg, dst.pitch, dox, w, (dy - dtop) + h, kOpcBitblt | kRopCopy << kRopShift | kClipIn);
    dl_reg(d, kClptl, dox << 16 | (dy - dtop));
    dl_reg(d, kDeSorg, sorg);
    dl_reg(d, kDeSptch, src.pitch);
    dl_reg(d, kXy3, dir);
    dl_reg(d, kXy2, w << 16 | h);
    dl_reg(d, kXy0, asx << 16 | asy);
    dl_trigger(d, kXy1, adx << 16 | ady);
    ++d->blits;
    return true;
}

// What the X driver sets once before its first command (i128accel.c:503-521); RMSK, XY4 (Y zoom) and the rest 0
void engine_init_2d(I128Dev* d) {
    static constexpr uint32_t kZero[] = {kDePge, kDeMsrc, kDeWkey, kRmsk, kXy4};
    for (const uint32_t reg : kZero) w32(d->regs + kRbaseD, reg, 0);
    dl_shadow_reset(d);
}

namespace {

// Surfaces of the screen's pixel size, colours in its format
bool hw_fill_rect(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    const uint32_t cpp = self->bpp / 8;
    return fill_2d(dev_of(self), {off, pitch_px * cpp, cpp}, x, y, w, h, rgb, ~0u);
}
bool hw_blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    const uint32_t cpp = self->bpp / 8;
    return copy_2d(dev_of(self), {dst, pitch_px * cpp, cpp}, dx, dy, {src, pitch_px * cpp, cpp}, sx, sy, w, h);
}
bool hw_fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    if (a.off > UINT32_MAX) return false;
    return fill_2d(dev_of(self), {static_cast<uint32_t>(a.off), a.pitch, bytes}, a.x, a.y, w, h, pixel, ~0u);
}
bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    if (dst.off > UINT32_MAX || src.off > UINT32_MAX) return false;
    const Target2d td{static_cast<uint32_t>(dst.off), dst.pitch, bytes}, ts{static_cast<uint32_t>(src.off), src.pitch, bytes};
    // memmove semantics across surfaces that share memory: only one surface handles the overlap
    const uint64_t d0 = dst.off + uint64_t{dst.y} * dst.pitch, d1 = dst.off + uint64_t{dst.y + h} * dst.pitch;
    const uint64_t s0 = src.off + uint64_t{src.y} * src.pitch, s1 = src.off + uint64_t{src.y + h} * src.pitch;
    if ((td.off != ts.off || td.pitch != ts.pitch) && d0 < s1 && s0 < d1) return false;
    return copy_2d(dev_of(self), td, dst.x, dst.y, ts, src.x, src.y, w, h);
}

} // namespace

void init_2d(FbDev& b) {
    b.hw_fill_rect = hw_fill_rect, b.hw_blit_2d = hw_blit_2d;
    b.hw_fill_area = hw_fill_area, b.hw_copy_area = hw_copy_area;
}

} // namespace fb::i128
