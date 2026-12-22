// NVIDIA NV1: rectangles, blits and 1 bpp images on the canvas, colour buffers in lines of the screen pitch
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nv-nv1/nv1_internal.h"

namespace fb::nv1 {

namespace {

// Lines of the screen pitch the engine reaches: 13 bit coordinates, memory below the instance area
uint32_t max_lines(const Nv1Dev* d) {
    const uint32_t lines = d->base.pitch ? d->inst_lo / d->base.pitch : 0;
    return lines < 0x1fffu ? lines : 0x1fffu;
}

// The colour of a pixel value of the screen's format as the object's colour format takes it: X8R8G8B8 is logical, the
// memory word of a 32 bpp screen is 0xRRGGBBXX
uint32_t logical(const Nv1Dev* d, uint32_t pixel) { return d->cpp == 4 ? pixel >> 8 : d->cpp == 2 ? pixel & 0xffffu : pixel & 0xffu; }

uint32_t pixel_mask(const Nv1Dev* d) { return d->cpp == 4 ? ~0u : (1u << 8 * d->cpp) - 1u; }

struct Span {
    uint32_t x, y; // canvas position of the first pixel
};
bool span_of(const Nv1Dev* d, uint64_t off, uint32_t x, uint32_t y, Span& s) {
    const uint64_t a = off + uint64_t{y} * d->base.pitch + uint64_t{x} * d->cpp;
    if (a % d->cpp) return false;
    s.y = static_cast<uint32_t>(a / d->base.pitch), s.x = static_cast<uint32_t>(a % d->base.pitch) / d->cpp;
    return true;
}

// Pieces of a w x h rectangle of a surface at the screen pitch: a rectangle past the end of a line goes on at the start
// of the next one
template <typename F> bool pieces(const Nv1Dev* d, const Span& s, uint32_t w, uint32_t h, F&& f) {
    const uint32_t width = d->base.width;
    if (!w || !h || w > width || s.y + h + 1 > max_lines(d)) return false;
    if (s.x + w <= width) return f(s.x, s.y, 0u, w);
    return f(s.x, s.y, 0u, width - s.x) && f(0u, s.y + 1, width - s.x, s.x + w - width);
}

bool rect(Nv1Dev* d, uint32_t ctx, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color) {
    for (uint32_t row = 0; row < h; row += kMaxCoord) // RECTANGLE takes 16 bit sizes, targets reach 2047
        for (uint32_t col = 0; col < w; col += kMaxCoord) {
            const uint32_t sw = w - col < kMaxCoord ? w - col : kMaxCoord, sh = h - row < kMaxCoord ? h - row : kMaxCoord;
            const uint32_t v[3] = {color, yx(static_cast<int32_t>(x + col), static_cast<int32_t>(y + row)), sh << 16 | sw};
            if (!chan_write(d, ctx, kMthdColor, v, 1) || !chan_write(d, ctx, kMthdRectangle, v + 1, 2)) return false;
            ++d->fills;
        }
    return true;
}

// The whole canvas: clips by the CPU
void whole(Nv1Dev* d) { target(d, {0, 0, d->base.width, max_lines(d)}); }

} // namespace

uint64_t canvas_start(const Nv1Dev* d, uint64_t bo_off) {
    const uint64_t p = d->base.pitch;
    return p ? (bo_off + p - 1) / p * p : bo_off;
}

// A surface of pixels of the screen's size at its pitch
bool canvas_of(const Nv1Dev* d, uint64_t off, uint32_t pitch, uint32_t bytes, uint32_t w, uint32_t h, Canvas& c) {
    if (bytes != d->cpp || pitch != d->base.pitch || !w || !h || off % d->cpp) return false;
    c.y0 = static_cast<uint32_t>(off / pitch), c.x0 = static_cast<uint32_t>(off % pitch) / d->cpp, c.w = w, c.h = h;
    return c.x0 + w <= d->base.width && w <= kMaxCoord && h <= kMaxCoord && c.y0 + h + 1 <= max_lines(d);
}

// Drawing into c: the canvas origin stays 0, its lower right corner and the user clip bound the target
void target(Nv1Dev* d, const Canvas& c) {
    gr_set(d, kGrCanvasOff, 0);
    gr_set(d, kGrCanvasEnd, (c.y0 + c.h) << 16 | (c.x0 + c.w));
    gr_set(d, kGrClipOff, c.y0 << 16 | c.x0);
    gr_set(d, kGrClipSize, c.h << 16 | c.w);
    gr_set(d, kGrUxmin, c.x0), gr_set(d, kGrUxmax, c.x0 + c.w);
    gr_set(d, kGrUymin, c.y0), gr_set(d, kGrUymax, c.y0 + c.h);
}

// A fill of a part of c, bits outside mask kept by the plane mask
bool fill_canvas(Nv1Dev* d, const Canvas& c, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel, uint32_t mask) {
    const uint32_t all = pixel_mask(d);
    mask &= all;
    if (!w || !h || !mask) return true;
    if (x + w > c.w || y + h > c.h) return false;
    target(d, c);
    uint32_t op = kOpPlain;
    if (mask != all) op |= kOpPlaneMask, gr_set(d, kGrPlane, d->cpp == 4 ? mask >> 8 : mask);
    return rect(d, ctx_word(kHwRect, fmt_index(d->cpp), op), c.x0 + x, c.y0 + y, w, h, logical(d, pixel));
}

namespace {

// A copy of the BLIT class, overlap safe for scrolling (§14, its stated use)
bool blit(Nv1Dev* d, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    const uint32_t ctx = ctx_word(kHwBlit, fmt_index(d->cpp), kOpPlain);
    const uint32_t v[3] = {yx(static_cast<int32_t>(sx), static_cast<int32_t>(sy)), yx(static_cast<int32_t>(dx), static_cast<int32_t>(dy)), h << 16 | w};
    ++d->blits;
    return chan_write(d, ctx, kMthdBlitIn, v, 3);
}

} // namespace

bool fill_at(Nv1Dev* d, uint64_t off, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel) {
    Span s;
    if (d->dead || !span_of(d, off, x, y, s)) return false;
    whole(d);
    const uint32_t ctx = ctx_word(kHwRect, fmt_index(d->cpp), kOpPlain);
    return pieces(d, s, w, h, [&](uint32_t px, uint32_t py, uint32_t, uint32_t pw) { return rect(d, ctx, px, py, pw, h, logical(d, pixel)); });
}

bool copy_at(Nv1Dev* d, uint64_t doff, uint32_t dx, uint32_t dy, uint64_t soff, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    Span ds, ss;
    const uint32_t width = d->base.width;
    if (d->dead || !span_of(d, doff, dx, dy, ds) || !span_of(d, soff, sx, sy, ss) || !w || !h || w > width || w > kMaxCoord || h > kMaxCoord ||
        ds.y + h + 1 > max_lines(d) || ss.y + h + 1 > max_lines(d))
        return false;
    // column bands at the line ends of destination and source: none of them wraps
    uint32_t cut[4] = {0, w, w, w}, n = 1;
    const uint32_t starts[2] = {ds.x, ss.x};
    for (const uint32_t x : starts)
        if (x + w > width && width - x != cut[n - 1]) cut[n++] = width - x;
    if (n == 3 && cut[1] > cut[2]) cut[1] ^= cut[2], cut[2] ^= cut[1], cut[1] ^= cut[2];
    cut[n] = w;
    struct Band {
        uint32_t dx, dy, sx, sy, w;
    } band[3];
    for (uint32_t k = 0; k < n; ++k) {
        Band& b = band[k];
        const uint32_t c = cut[k], x = ds.x + c, y = ss.x + c;
        b.w = cut[k + 1] - c;
        b.dx = x < width ? x : x - width, b.dy = x < width ? ds.y : ds.y + 1;
        b.sx = y < width ? y : y - width, b.sy = y < width ? ss.y : ss.y + 1;
    }
    // an order in which no band overwrites the source of a later one, else the CPU copies
    auto clobbers = [&](const Band& a, const Band& b) {
        return a.dx < b.sx + b.w && b.sx < a.dx + a.w && a.dy < b.sy + h && b.sy < a.dy + h;
    };
    uint32_t order[3] = {0, 1, 2};
    bool found = false;
    for (uint32_t p = 0; p < 6 && !found; ++p) {
        static constexpr uint8_t kPerm[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
        uint32_t o[3], m = 0;
        for (const uint8_t k : kPerm[p])
            if (k < n) o[m++] = k;
        bool ok = true;
        for (uint32_t a = 0; a < n && ok; ++a)
            for (uint32_t b = a + 1; b < n && ok; ++b) ok = !clobbers(band[o[a]], band[o[b]]);
        if (ok) found = true, order[0] = o[0], order[1] = o[1], order[2] = o[2];
    }
    if (!found) { // line by line, in the order of memmove: each line has a band order then
        if (h == 1) return false;
        const bool up = doff + uint64_t{dy} * d->base.pitch + uint64_t{dx} * d->cpp > soff + uint64_t{sy} * d->base.pitch + uint64_t{sx} * d->cpp;
        for (uint32_t k = 0; k < h; ++k) {
            const uint32_t r = up ? h - 1 - k : k;
            if (!copy_at(d, 0, ds.x, ds.y + r, 0, ss.x, ss.y + r, w, 1)) return false;
        }
        return true;
    }
    whole(d);
    for (uint32_t k = 0; k < n; ++k) {
        const Band& b = band[order[k]];
        if (!blit(d, b.dx, b.dy, b.sx, b.sy, b.w, h)) return false;
    }
    return true;
}

namespace {

// Rows of w / 8 bytes, the leftmost pixel in bit 7, as IMAGE_MONOCHROME_FROM_CPU takes them: LE_M1_P32, rows of whole words
// with the leftmost pixel in bit 0
bool mono_at(Nv1Dev* d, uint64_t off, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg, uint32_t bg, const uint8_t* bits, size_t len) {
    Span s;
    const uint32_t row = (w + 7) / 8, width = d->base.width;
    if (d->dead || !span_of(d, off, x, y, s) || len < size_t{row} * h || !w || !h || w > width || h > kMaxCoord || s.y + h + 1 > max_lines(d))
        return false;
    whole(d);
    const uint32_t ctx = ctx_word(kHwBitmap, fmt_index(d->cpp), kOpPlain);
    // columns [c0, c0 + pw) of the rows at (px, py); past the line end the rest goes on at the start of the next line
    auto piece = [&](uint32_t px, uint32_t py, uint32_t c0, uint32_t pw) {
        const uint32_t words = (pw + 31) / 32;
        const uint32_t head[5] = {logical(d, bg), logical(d, fg), yx(static_cast<int32_t>(px), static_cast<int32_t>(py)), h << 16 | pw, h << 16 | words * 32};
        if (!chan_write(d, ctx, kMthdMonoColor0, head, 5)) return false;
        uint32_t buf[kStreamWords], n = 0;
        for (uint32_t j = 0; j < h; ++j)
            for (uint32_t k = 0; k < words; ++k) {
                uint32_t v = 0;
                for (uint32_t b = 0; b < 32; ++b) {
                    const uint32_t i = c0 + k * 32 + b;
                    if (i < c0 + pw && bits[size_t{j} * row + i / 8] >> (7 - i % 8) & 1u) v |= 1u << b; // LE_M1_P32: the first pixel in bit 0
                }
                buf[n++] = v;
                if (n == kStreamWords) {
                    if (!chan_write(d, ctx, kMthdMonoData, buf, n)) return false;
                    n = 0;
                }
            }
        ++d->monos;
        return !n || chan_write(d, ctx, kMthdMonoData, buf, n);
    };
    if (s.x + w <= width) return piece(s.x, s.y, 0, w);
    return piece(s.x, s.y, 0, width - s.x) && piece(0, s.y + 1, width - s.x, s.x + w - width);
}

// The 2D hooks take surfaces of the screen's pixel size at its pitch
bool hw_fill_rect(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel) {
    Nv1Dev* d = dev_of(self);
    return pitch_px * d->cpp == self->pitch && fill_at(d, off, x, y, w, h, pixel);
}
bool hw_blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    Nv1Dev* d = dev_of(self);
    return pitch_px * d->cpp == self->pitch && copy_at(d, dst, dx, dy, src, sx, sy, w, h);
}
bool hw_blit_mono1bpp(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg, uint32_t bg,
                      const uint8_t* bits, size_t len) {
    Nv1Dev* d = dev_of(self);
    return pitch_px * d->cpp == self->pitch && !(w & 7u) && mono_at(d, off, x, y, w, h, fg, bg, bits, len);
}
bool hw_fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    Nv1Dev* d = dev_of(self);
    return bytes == d->cpp && a.pitch == self->pitch && fill_at(d, a.off, a.x, a.y, w, h, pixel);
}
bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    Nv1Dev* d = dev_of(self);
    return bytes == d->cpp && dst.pitch == self->pitch && src.pitch == self->pitch && copy_at(d, dst.off, dst.x, dst.y, src.off, src.x, src.y, w, h);
}

// --- colour buffers in canvas lines ---

bool color_layout(FbDev* self, ColorSurf& s) {
    const Nv1Dev* d = dev_of(self);
    if (!(s.use & abi::kTexUseTarget) || pipe::fmt_info(s.fmt).bytes != d->cpp || !s.width || s.width > self->width || !s.height ||
        s.height > kMaxCoord)
        return false;
    s.tiling = kTilingCanvas, s.pitch = self->pitch, s.align = 4096;
    s.bytes = uint64_t{s.pitch} * (s.height + 1); // from the first whole line on
    s.shows = s.width == self->width && s.height == self->height;
    return true;
}

// Start and pitch of a colour buffer at the screen pitch, in canvas lines or linear
bool surf_start(const Nv1Dev* d, const ColorSurf& s, uint64_t& start) {
    if (pipe::fmt_info(s.fmt).bytes != d->cpp || s.pitch != d->base.pitch) return false;
    start = s.tiling == kTilingCanvas ? canvas_start(d, s.vram_off) : s.tiling ? ~0ull : s.vram_off;
    return start != ~0ull && start + uint64_t{s.pitch} * s.height <= d->inst_lo;
}

bool color_cpu_begin(FbDev* self, const ColorSurf& s, const pipe::Rect& r, bool, CpuRows& out) {
    Nv1Dev* d = dev_of(self);
    uint64_t start;
    if (s.tiling != kTilingCanvas || !surf_start(d, s, start)) return false;
    if (!d->dead) (void)drain(d);
    out.at = reinterpret_cast<uint8_t*>(const_cast<uint32_t*>(self->pixels)) + start + uint64_t{r.y} * s.pitch + uint64_t{r.x} * d->cpp;
    out.pitch = s.pitch;
    return true;
}
void color_cpu_end(FbDev*, const ColorSurf&, const pipe::Rect&, bool) {}

bool color_2d(FbDev* self, const ColorOp& op) {
    Nv1Dev* d = dev_of(self);
    uint64_t dst, src = 0;
    if (!op.dst || op.bytes != d->cpp || !surf_start(d, *op.dst, dst) || op.x + op.w > op.dst->width || op.y + op.h > op.dst->height) return false;
    switch (op.kind) {
    case ColorOpKind::kFill: return fill_at(d, dst, op.x, op.y, op.w, op.h, op.pixel);
    case ColorOpKind::kCopy:
        if (!op.src || !surf_start(d, *op.src, src) || op.sx + op.w > op.src->width || op.sy + op.h > op.src->height) return false;
        return copy_at(d, dst, op.x, op.y, src, op.sx, op.sy, op.w, op.h);
    case ColorOpKind::kMono: return !(op.w & 7u) && mono_at(d, dst, op.x, op.y, op.w, op.h, op.pixel, op.back, op.bits, op.bits_len);
    }
    return false;
}

} // namespace

void init_2d(FbDev& b) {
    b.hw_fill_rect = hw_fill_rect, b.hw_blit_2d = hw_blit_2d, b.hw_blit_mono1bpp = hw_blit_mono1bpp;
    b.hw_fill_area = hw_fill_area, b.hw_copy_area = hw_copy_area;
    b.color_layout = color_layout, b.color_cpu_begin = color_cpu_begin, b.color_cpu_end = color_cpu_end, b.color_2d = color_2d;
}

} // namespace fb::nv1
