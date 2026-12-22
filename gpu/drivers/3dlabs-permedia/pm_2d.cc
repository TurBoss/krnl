// 3Dlabs Permedia 2 / 2v / 3: fills, copies and 1 bpp expansion
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/3dlabs-permedia/pm_internal.h"

namespace fb::pm {

namespace {

using namespace glint;

constexpr uint32_t kPm2Rows = 2048; // rows of one rectangle; taller ones go in parts, the window base moved
constexpr uint32_t kPm3Rows = 4080; // trapezoid and 2D unit coordinates stop at 4095, bases move by 16 rows

uint32_t replicate(uint32_t v, uint32_t cpp) { return cpp == 1 ? (v & 0xff) * 0x01010101u : cpp == 2 ? (v & 0xffff) * 0x10001u : v; }
uint32_t read_pixel(uint32_t cpp) { return cpp == 1 ? 0 : cpp == 2 ? 1 : 2; }
uint32_t pm3_pixel(uint32_t cpp) { return cpp == 1 ? 2 : cpp == 2 ? 1 : 0; }

// 2D after 3D starts from the reset state, the next draw sets its state again
bool begin(PmDev* d, uint32_t words) {
    if (d->engine_3d) emit_reset(d);
    d->engine_dirty = true;
    return room(d, words);
}

bool pm2_fill(PmDev* d, uint32_t base, uint32_t pitch, uint32_t cpp, pipe::Rect r, uint32_t pixel, uint32_t mask) {
    uint32_t pp;
    if (!pp_code(pitch, pp) || r.x + r.w > pitch) return false;
    for (uint32_t done = 0; done < r.h; done += kPm2Rows) {
        const uint32_t rows = r.h - done < kPm2Rows ? r.h - done : kPm2Rows;
        if (!begin(d, 2 * 12)) return false;
        reg(d, kFbReadPixel, read_pixel(cpp));
        reg(d, kFbWindowBase, base + (r.y + done) * pitch);
        reg(d, kFbReadMode, pp);
        reg(d, kFbWriteMode, 1);
        reg(d, kLogicalOpMode, 0);
        reg(d, kColorDdaMode, 0);
        reg(d, kScissorMode, 0);
        reg(d, kFbHardwareWriteMask, replicate(mask, cpp));
        reg(d, kFbBlockColor, replicate(pixel, cpp));
        reg(d, kRectangleOrigin, r.x);
        reg(d, kRectangleSize, rows << 16 | r.w);
        reg(d, kRender, kRenderRectangle | kRenderFastFill | kRenderIncreaseX | kRenderIncreaseY);
    }
    return true;
}

// Byte address aligned to 16 for the Permedia 3 buffer registers, the rest in whole pixels of x
bool pm3_base(uint64_t off, uint32_t cpp, uint32_t& addr, uint32_t& x) {
    if ((off & 15) % cpp || off >> 32) return false;
    addr = static_cast<uint32_t>(off & ~15ull), x += static_cast<uint32_t>(off & 15) / cpp;
    return true;
}

bool pm3_fill(PmDev* d, uint64_t off, uint32_t pitch, uint32_t cpp, pipe::Rect r, uint32_t pixel, uint32_t mask) {
    const uint32_t bytes = pitch * cpp;
    // block fills of 32 bit pixels cover only part of a span (measured): 16 bit pixels of twice the width
    const uint32_t value = cpp == 4 ? pixel : replicate(pixel, cpp), wmask = cpp == 4 ? mask : replicate(mask, cpp);
    if (cpp == 4) pitch *= 2, r.x *= 2, r.w *= 2, cpp = 2;
    if (pitch > kPm3MaxCoord) return false;
    for (uint32_t done = 0; done < r.h;) {
        const uint32_t y = r.y + done, skip = y & ~15u, rows = r.h - done < kPm3Rows ? r.h - done : kPm3Rows;
        uint32_t addr, x = r.x;
        if (!pm3_base(off + uint64_t{skip} * bytes, cpp, addr, x) || x + r.w > kPm3MaxCoord) return false;
        if (!begin(d, 2 * 16)) return false;
        reg(d, kPixelSize, pm3_pixel(cpp));
        reg(d, kFbWriteBufferAddr0, addr);
        reg(d, kFbWriteBufferOffset0, 0);
        reg(d, kFbWriteBufferWidth0, pitch);
        reg(d, kScissorMode, 0);
        reg(d, kFbWriteMode, 1);
        reg(d, kFbHardwareWriteMask, wmask);
        reg(d, kFbBlockColor, value);
        reg(d, kStartXDom, x << 16);
        reg(d, kStartXSub, (x + r.w) << 16);
        reg(d, kStartY, (y - skip) << 16);
        reg(d, kCount, rows);
        reg(d, kdXDom, 0);
        reg(d, kdXSub, 0);
        reg(d, kdY, 1u << 16);
        reg(d, kRender, kRenderTrapezoid | kRenderFastFill);
        done += rows;
    }
    return true;
}

// Rectangle copy through FBSourceOffset, a signed 24 bit pixel delta (PRM p.98-99, p.210); one pitch for both
bool pm2_copy(PmDev* d, uint32_t dst, uint32_t src, uint32_t pitch, uint32_t cpp, uint32_t dx, uint32_t dy, uint32_t sx,
              uint32_t sy, uint32_t w, uint32_t h) {
    uint32_t pp;
    if (!pp_code(pitch, pp) || dx + w > pitch || sx + w > pitch) return false;
    const int64_t rows_delta = (int64_t{src} + int64_t{sy} * pitch) - (int64_t{dst} + int64_t{dy} * pitch);
    // overlapping copies run against the move, as those of the X driver
    const bool back = rows_delta + int64_t{sx} - dx < 0;
    for (uint32_t part = 0; part < h; part += kPm2Rows) {
        const uint32_t rows = h - part < kPm2Rows ? h - part : kPm2Rows, first = back ? h - part - rows : part;
        const uint32_t dbase = dst + (dy + first) * pitch, sbase = src + (sy + first) * pitch;
        uint32_t x = dx, width = w, mode = pp | kFbReadSource, limits = 0;
        int64_t delta = rows_delta + int64_t{sx} - dx;
        // 16 bit pixels go packed, two a word (PRM p.92, p.144); a source shifted left takes one more word
        const uint32_t words = ((x + w + 1) >> 1) - (x >> 1) + ((sx & 1) > (x & 1));
        if (cpp == 2 && !((dbase | sbase) & 1) && (sx & ~1u) + 2 * words <= pitch) {
            mode |= kFbReadPacked;
            limits = (((x & 1) - (sx & 1)) & 7) << 29 | x << 16 | (x + w);
            width = words, x >>= 1;
            delta = rows_delta + int64_t{sx & ~1u} - (dx & ~1u);
        }
        if (delta < -(1 << 23) || delta >= (1 << 23)) return false;
        if (!begin(d, 2 * 13)) return false;
        reg(d, kFbReadPixel, read_pixel(cpp));
        reg(d, kFbWindowBase, dbase);
        reg(d, kScissorMode, 0);
        reg(d, kFbReadMode, mode);
        reg(d, kPackedDataLimits, limits);
        reg(d, kFbWriteMode, 1);
        reg(d, kFbHardwareWriteMask, ~0u);
        reg(d, kLogicalOpMode, kLogicOpEnable | 3u << 1);
        reg(d, kFbSourceOffset, static_cast<uint32_t>(delta) & 0xffffff);
        // reads after writes of the same memory: the earlier work is done first (PRM p.211)
        reg(d, kWaitForCompletion, 0);
        reg(d, kRectangleOrigin, x);
        reg(d, kRectangleSize, rows << 16 | width);
        reg(d, kRender, kRenderRectangle | (back ? 0u : kRenderIncreaseX | kRenderIncreaseY));
        d->engine_3d = true; // FBReadMode and LogicalOpMode stay set
    }
    return true;
}

// The 2D unit copies spans; its source reads start 32 pixel aligned, the user scissor cuts them to the rectangle
bool pm3_copy(PmDev* d, uint64_t dst, uint32_t dpitch, uint64_t src, uint32_t spitch, uint32_t cpp, uint32_t dx, uint32_t dy,
              uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    const uint64_t da = dst + (uint64_t{dy} * dpitch + dx) * cpp, sa = src + (uint64_t{sy} * spitch + sx) * cpp;
    const uint64_t dend = dst + uint64_t{dy + h} * dpitch * cpp, send = src + uint64_t{sy + h} * spitch * cpp;
    const bool overlap = da < send && sa < dend;
    uint32_t daddr, saddr, x = dx, sxx = sx;
    if (!pm3_base(dst + uint64_t{dy & ~15u} * dpitch * cpp, cpp, daddr, x) ||
        !pm3_base(src + uint64_t{sy & ~15u} * spitch * cpp, cpp, saddr, sxx))
        return false;
    dy &= 15, sy &= 15;
    // 16 bit pixel pairs copy as 32 bit pixels: 110 instead of 77 Mpixel/s (measured)
    if (cpp == 2 && !((dpitch | spitch | x | sxx | w) & 1)) cpp = 4, dpitch /= 2, spitch /= 2, x /= 2, sxx /= 2, w /= 2;
    if (dpitch > kPm3MaxCoord || spitch > kPm3MaxCoord || x + w > kPm3MaxCoord || sxx + w > kPm3MaxCoord ||
        dy + h > kPm3MaxCoord || sy + h > kPm3MaxCoord)
        return false;
    const uint32_t dir = overlap && sa < da ? 0u : kPm3Render2DXPositive | kPm3Render2DYPositive, align = sxx & 31;
    if (!begin(d, 2 * 19)) return false;
    reg(d, kPixelSize, pm3_pixel(cpp));
    reg(d, kFbWriteBufferAddr0, daddr);
    reg(d, kFbWriteBufferOffset0, 0);
    reg(d, kFbWriteBufferWidth0, dpitch);
    reg(d, kFbSourceReadBufferAddr, saddr);
    reg(d, kFbSourceReadBufferOffset, ((sy - dy) & 0xffff) << 16 | ((sxx - x) & 0xffff));
    reg(d, kFbSourceReadBufferWidth, spitch);
    reg(d, kFbSourceReadMode, kPm3FbsrmReadEnable | kPm3FbsrmBlocking);
    reg(d, kFbWriteMode, kPm3FbwmWriteEnable | kPm3FbwmOpaqueSpan | kPm3FbwmEnable0);
    reg(d, kFbHardwareWriteMask, ~0u);
    reg(d, kScissorMode, kScissorUser);
    reg(d, kScissorMinXY, dy << 16 | x);
    reg(d, kScissorMaxXY, (dy + h) << 16 | (x + w));
    // reads finish before writes where they may overlap: 45 instead of 66 Mpixel/s
    reg(d, kConfig2D, pm3_config2d_rop(3) | kPm3Config2DFbWriteEnable | kPm3Config2DUserScissor | (overlap ? kPm3Config2DBlocking : 0u));
    reg(d, kWaitForCompletion, 0);
    reg(d, kRectanglePosition, dy << 16 | ((x - align) & 0xffff));
    reg(d, kRender2D, kPm3Render2DSpan | kPm3Render2DFbSourceRead | dir | h << 16 | (w + align));
    reg(d, kWaitForCompletion, 0);
    reg(d, kConfig2D, 0);
    d->engine_3d = true;
    return true;
}

bool copy(PmDev* d, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t cpp) {
    if (!w || !h) return true;
    if (dst.pitch % cpp || src.pitch % cpp || dst.off + uint64_t{dst.y + h} * dst.pitch > d->base.vram_bytes ||
        src.off + uint64_t{src.y + h} * src.pitch > d->base.vram_bytes)
        return false;
    if (is_pm3(d))
        return pm3_copy(d, dst.off, dst.pitch / cpp, src.off, src.pitch / cpp, cpp, dst.x, dst.y, src.x, src.y, w, h);
    if (dst.pitch != src.pitch || dst.off % cpp || src.off % cpp) return false;
    return pm2_copy(d, static_cast<uint32_t>(dst.off / cpp), static_cast<uint32_t>(src.off / cpp), dst.pitch / cpp, cpp, dst.x,
                    dst.y, src.x, src.y, w, h);
}

bool pm_fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    PmDev* d = dev_of(self);
    if (!w || !h) return true;
    if ((bytes != 1 && bytes != 2 && bytes != 4) || a.pitch % bytes || a.off + uint64_t{a.y + h} * a.pitch > self->vram_bytes)
        return false;
    if (!fill(d, a.off, a.pitch / bytes, bytes, pipe::Rect{a.x, a.y, w, h}, pixel, ~0u)) return false;
    (void)ring_kick(d->ring);
    return true;
}

bool pm_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    PmDev* d = dev_of(self);
    if ((bytes != 1 && bytes != 2 && bytes != 4) || !copy(d, dst, src, w, h, bytes)) return false;
    (void)ring_kick(d->ring);
    return true;
}

bool pm_fill_rect(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t px) {
    const uint32_t cpp = self->bpp / 8;
    return cpp != 3 && pm_fill_area(self, Area{off, pitch_px * cpp, x, y}, w, h, cpp, px);
}

bool pm_blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy,
                uint32_t w, uint32_t h) {
    const uint32_t cpp = self->bpp / 8;
    return cpp != 3 && pm_copy_area(self, Area{dst, pitch_px * cpp, dx, dy}, Area{src, pitch_px * cpp, sx, sy}, w, h, cpp);
}

// Permedia 2: background block fill, then the foreground block fill through the bit mask (X driver WriteBitmap)
bool pm_blit_mono(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg,
                  uint32_t bg, const uint8_t* bits, size_t len) {
    PmDev* d = dev_of(self);
    const uint32_t cpp = self->bpp / 8, row = w / 8, dwords = (w + 31) / 32;
    uint32_t pp;
    if (!bits || !w || !h || (w & 7) || size_t{row} * h > len || cpp == 3 || off % cpp || !pp_code(pitch_px, pp) ||
        x + w > pitch_px || off + uint64_t{y + h} * pitch_px * cpp > self->vram_bytes)
        return false;
    const uint32_t base = off / cpp;
    if (!pm2_fill(d, base, pitch_px, cpp, pipe::Rect{x, y, w, h}, bg, ~0u)) return false;
    for (uint32_t done = 0; done < h;) {
        // one rectangle takes its bit mask words without a trailer in between
        const uint32_t most = (ring_max_words(d->ring) - 2 * 13) / (dwords + 1), rows = h - done < most ? h - done : most;
        if (!begin(d, 2 * 12 + rows * (dwords + 1))) return false;
        reg(d, kFbReadPixel, read_pixel(cpp));
        reg(d, kFbWindowBase, base + (y + done) * pitch_px);
        reg(d, kFbReadMode, pp);
        reg(d, kFbWriteMode, 1);
        reg(d, kColorDdaMode, 0);
        reg(d, kScissorMode, 0);
        reg(d, kFbHardwareWriteMask, ~0u);
        reg(d, kFbBlockColor, replicate(fg, cpp));
        // the leftmost pixel is bit 7 of the first byte: words assembled big-endian, the mask used from bit 31
        reg(d, kRasterizerMode, 1);
        reg(d, kRectangleOrigin, x);
        reg(d, kRectangleSize, rows << 16 | w);
        reg(d, kRender, kRenderRectangle | kRenderFastFill | kRenderIncreaseX | kRenderIncreaseY | kRenderSyncOnBitMask);
        for (uint32_t r = 0; r < rows; ++r) {
            const uint8_t* src = bits + size_t{done + r} * row;
            ring_put(d->ring, hold(kBitMaskPattern, dwords));
            for (uint32_t i = 0; i < dwords; ++i) {
                uint32_t v = 0;
                for (uint32_t b = 0; b < 4; ++b) v |= uint32_t{i * 4 + b < row ? src[i * 4 + b] : uint8_t{0}} << (24 - 8 * b);
                ring_put(d->ring, v);
            }
        }
        done += rows;
    }
    if (room(d, 2)) reg(d, kRasterizerMode, 0);
    (void)ring_kick(d->ring);
    return true;
}

// New buffers zeroed by block fills of 1024 pixel rows of 32 bits
bool pm_vram_clear(FbDev* self, uint64_t off, uint64_t bytes) {
    PmDev* d = dev_of(self);
    if (!bytes || off % 16 || bytes % 4 || off + bytes > self->vram_bytes) return false;
    const uint64_t rows = bytes / 4096, rest = bytes % 4096 / 4;
    if (rows && !fill(d, off, 1024, 4, pipe::Rect{0, 0, 1024, static_cast<uint32_t>(rows)}, 0, ~0u)) return false;
    if (rest && !fill(d, off + rows * 4096, 1024, 4, pipe::Rect{0, 0, static_cast<uint32_t>(rest), 1}, 0, ~0u)) return false;
    (void)ring_kick(d->ring);
    return true;
}

} // namespace

bool fill(PmDev* d, uint64_t off, uint32_t pitch_px, uint32_t cpp, const pipe::Rect& r, uint32_t pixel, uint32_t mask) {
    if (!r.w || !r.h) return true;
    if (is_pm3(d)) return pm3_fill(d, off, pitch_px, cpp, r, pixel, mask);
    if (off % cpp || off / cpp > 0xffffffffull) return false;
    return pm2_fill(d, static_cast<uint32_t>(off / cpp), pitch_px, cpp, r, pixel, mask);
}

void pm_init_2d(FbDev& b) {
    b.hw_fill_rect = pm_fill_rect, b.hw_blit_2d = pm_blit_2d, b.hw_fill_area = pm_fill_area, b.hw_copy_area = pm_copy_area;
    b.hw_vram_clear = pm_vram_clear;
    // the 1 bpp expansion of the Permedia 3 2D unit is not known well enough to use it untested
    if (!is_pm3(dev_of(&b))) b.hw_blit_mono1bpp = pm_blit_mono;
}

} // namespace fb::pm
