// 3Dlabs GLINT MX, 500TX and 300SX: block fills and copies through trapezoids (X driver tx_accel.c and sx_accel.c, Linux
// glint_pkt_blit)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/3dlabs-glint/gl_internal.h"

namespace fb::gl {

namespace {

using namespace glint;

// rows of one fill; taller ones move the window base
uint32_t fill_rows(const GlDev* d) { return max_coord(d) + 1 - 16; }
constexpr uint32_t kLogicCopy = kLogicOpEnable | 3u << 1;

uint32_t replicate(uint32_t v, uint32_t cpp) { return cpp == 1 ? (v & 0xff) * 0x01010101u : cpp == 2 ? (v & 0xffff) * 0x10001u : v; }
uint32_t pixel_size(uint32_t cpp) { return cpp == 4 ? 0 : cpp == 2 ? 1 : 2; }
// The 300SX has no PixelSize: it draws the pixels of its FBModeSel (fb_target)
void set_pixel_size(GlDev* d, uint32_t cpp) {
    if (!is_300sx(d)) reg(d, kPixelSize, pixel_size(cpp));
}

// 2D after 3D starts from the reset state, the next draw sets its state again
bool begin(GlDev* d, uint32_t words) {
    if (d->engine_3d) emit_reset(d);
    d->engine_dirty = true;
    return room(d, words);
}

// Window base of the rows from y on: with two MX each takes half of an even number of rows
uint32_t rows_base(const GlDev* d, const Target& t, uint32_t y) { return t.base + (dual(d) ? y / 2 : y) * t.pitch; }

void span(GlDev* d, uint32_t x, uint32_t w, uint32_t y, uint32_t h, bool up, uint32_t render) {
    reg(d, kStartXDom, x << 16), reg(d, kStartXSub, (x + w) << 16), reg(d, kStartY, y << 16), reg(d, kCount, h);
    reg(d, kdXDom, 0), reg(d, kdXSub, 0), reg(d, kdY, (up ? 0xffffu : 1u) << 16), reg(d, kRender, render);
}

// One trapezoid over the destination's window coordinates, the source at a constant offset (Linux glint_pkt_blit)
bool copy_targets(GlDev* d, const Target& dst, const Target& src, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w,
                  uint32_t h) {
    uint32_t pp;
    if (dst.pitch != src.pitch || dst.cpp != src.cpp || (dual(d) && (sy ^ dy) & 1) || dy + h > max_coord(d) + 1 ||
        !mx_pp(dst.pitch, pp))
        return false;
    const int64_t rows = dual(d) ? (int64_t{sy} - dy) / 2 : int64_t{sy} - dy;
    const int64_t delta = int64_t{src.base} - dst.base + int64_t{sx} - dx + rows * dst.pitch;
    if (delta < INT32_MIN || delta > INT32_MAX) return false;
    // the copy runs against the move: bottom up when the source lies before the destination, a move to the right
    // within a row in strips no wider than the move
    const bool up = delta < 0, left = up && -delta < w;
    if (!begin(d, 2 * 10)) return false;
    set_pixel_size(d, dst.cpp), reg(d, kFbWindowBase, dst.base), reg(d, kScissorMode, 0);
    if (is_300sx(d)) reg(d, kColorDdaMode, 0); // after a constant colour fill
    reg(d, kFbReadMode, pp | kFbReadSrc | (dual(d) ? kFbScanline2 : 0u)), reg(d, kFbWriteMode, 1);
    reg(d, kLogicalOpMode, kLogicCopy), reg(d, kFbHardwareWriteMask, ~0u);
    reg(d, kFbSourceOffset, static_cast<uint32_t>(static_cast<int32_t>(delta))), reg(d, kWaitForCompletion, 0);
    // the 300SX copies with a plain trapezoid (sx_accel.c:417-430)
    const uint32_t render = is_300sx(d) ? kRenderTrapezoid : kRenderTrapezoid | kRenderFastFill | kRenderSpan, y0 = up ? dy + h - 1 : dy;
    const uint32_t strip = left ? static_cast<uint32_t>(-delta) : w;
    for (uint32_t x = w; x;) {
        const uint32_t sw = x < strip ? x : strip;
        if (!room(d, 2 * 9)) return false;
        span(d, dx + x - sw, sw, y0, h, up, render);
        reg(d, kWaitForCompletion, 0);
        x -= sw;
    }
    return room(d, 2) && (reg(d, kLogicalOpMode, 0), true);
}

bool fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    GlDev* d = dev_of(self);
    Target t;
    if (!w || !h) return true;
    if ((bytes != 1 && bytes != 2 && bytes != 4) || !fb_target(d, a.off, a.pitch, bytes, a.x + w, a.y + h, t)) return false;
    if (!fill(d, t, pipe::Rect{a.x, a.y, w, h}, pixel, ~0u)) return false;
    (void)ring_kick(d->ring);
    return true;
}

bool copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    GlDev* d = dev_of(self);
    Target td, ts;
    if (!w || !h) return true;
    if ((bytes != 1 && bytes != 2 && bytes != 4) || !fb_target(d, dst.off, dst.pitch, bytes, dst.x + w, dst.y + h, td) ||
        !fb_target(d, src.off, src.pitch, bytes, src.x + w, src.y + h, ts) || !copy_targets(d, td, ts, dst.x, dst.y, src.x, src.y, w, h))
        return false;
    (void)ring_kick(d->ring);
    return true;
}

bool fill_rect(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t px) {
    const uint32_t cpp = self->bpp / 8;
    return fill_area(self, Area{off, pitch_px * cpp, x, y}, w, h, cpp, px);
}

bool blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy,
             uint32_t w, uint32_t h) {
    const uint32_t cpp = self->bpp / 8;
    return copy_area(self, Area{dst, pitch_px * cpp, dx, dy}, Area{src, pitch_px * cpp, sx, sy}, w, h, cpp);
}

} // namespace

bool fill(GlDev* d, const Target& t, const pipe::Rect& r, uint32_t pixel, uint32_t mask) {
    uint32_t pp;
    if (!mx_pp(t.pitch, pp) || r.x + r.w > t.pitch) return false;
    // the 300SX block fills below 24 bits per pixel only, else a trapezoid of the constant colour (sx_accel.c:317-359)
    const bool block = !is_300sx(d) || t.cpp < 3;
    const uint32_t max_rows = fill_rows(d);
    for (uint32_t done = 0; done < r.h;) {
        uint32_t rows = r.h - done < max_rows ? r.h - done : max_rows;
        if (dual(d) && rows < r.h - done) rows &= ~1u;
        const uint32_t y = r.y + done, y0 = dual(d) ? y & 1u : 0u;
        if (!begin(d, 2 * 17)) return false;
        set_pixel_size(d, t.cpp), reg(d, kFbWindowBase, rows_base(d, t, y & ~1u) + (dual(d) ? 0 : (y & 1u) * t.pitch));
        reg(d, kScissorMode, 0), reg(d, kFbReadMode, pp | (dual(d) ? kFbScanline2 : 0u) | (block ? 0u : kFbReadDst));
        reg(d, kFbWriteMode, 1), reg(d, kLogicalOpMode, 0), reg(d, kFbHardwareWriteMask, replicate(mask, t.cpp));
        if (block) reg(d, kColorDdaMode, 0), reg(d, kFbBlockColor, replicate(pixel, t.cpp));
        else reg(d, kColorDdaMode, kCddaEnable), reg(d, kConstantColor, pixel);
        span(d, r.x, r.w, y0, rows, false, block ? kRenderTrapezoid | kRenderFastFill : kRenderTrapezoid);
        done += rows;
    }
    return true;
}

void gl_init_2d(FbDev& b) {
    b.hw_fill_rect = fill_rect, b.hw_blit_2d = blit_2d, b.hw_fill_area = fill_area, b.hw_copy_area = copy_area;
}

} // namespace fb::gl
