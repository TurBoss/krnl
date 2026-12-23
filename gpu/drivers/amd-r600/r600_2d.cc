// AMD R600/R700: 2D fills, copies and colour expansion through the 3D engine
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "r600_internal.h"

// Pixels are raw 8, 16 or 32 bit unsigned integers (COLOR_8/16/32 UINT), so every format copies and fills exactly.
namespace fb::r600 {

using namespace reg;

namespace {

float bits_float(uint32_t v) {
    float f;
    __builtin_memcpy(&f, &v, 4);
    return f;
}

// Linear image of whole rows whose pixel (x, y) is pixel (a.x, a.y) of the area, its base at the 256 bytes below;
// rectangles that run past the pitch continue at the start of the next row (wrap_rects)
bool area_image(const R600Dev* d, const Area& a, uint32_t bytes, uint32_t w, uint32_t h, Image& img, uint32_t& x,
                uint32_t& y) {
    if (bytes != 1 && bytes != 2 && bytes != 4) return false;
    if (!w || !h || a.pitch % bytes || a.off % bytes || a.pitch / bytes % 8 || w > a.pitch / bytes) return false;
    const uint64_t first = a.off + uint64_t{a.y} * a.pitch + uint64_t{a.x} * bytes;
    const uint64_t last = first + uint64_t{h - 1} * a.pitch + uint64_t{w} * bytes;
    if (last > d->base.vram_bytes) return false;
    img.off = first & ~uint64_t{255};
    img.pitch = a.pitch / bytes, img.bpe = bytes;
    const uint32_t lead = static_cast<uint32_t>(first - img.off) / bytes;
    x = lead % img.pitch, y = lead / img.pitch;
    img.width = img.pitch, img.height = y + h + 1, img.rows = (img.height + 7) & ~7u;
    if (img.height > 8192 || img.pitch > 8192) return false;
    // CB_COLOR*_SIZE: LINEAR_ALIGNED takes pitches of 64 pixels and the group size, others LINEAR_GENERAL
    const bool aligned = img.pitch % 64 == 0 && a.pitch % d->tiling.group_bytes == 0;
    img.mode = aligned ? kLinearAligned : kLinearGeneral;
    img.format = bytes == 1 ? kFmt8 : bytes == 2 ? kFmt16 : kFmt32, img.number = kNumUint, img.swap = 0;
    const uint8_t sel[4] = {kSelX, kSel0, kSel0, kSel1};
    __builtin_memcpy(img.sel, sel, 4);
    return true;
}

// Pieces x, y, w, h, sx, sy of a w x h rectangle at (dx, dy) and source (sx, sy) whose rows may run past the pitches
// dp and sp: cut where either does, the part beyond continues one row down at column 0
uint32_t wrap_rects(uint32_t dx, uint32_t dy, uint32_t dp, uint32_t sx, uint32_t sy, uint32_t sp, uint32_t w,
                    uint32_t h, uint32_t* out) {
    uint32_t cut[4] = {0, w, w, w}, n = 1;
    if (dx + w > dp) cut[n++] = dp - dx;
    if (sx + w > sp) cut[n++] = sp - sx;
    if (n == 3 && cut[2] < cut[1]) cut[1] ^= cut[2], cut[2] ^= cut[1], cut[1] ^= cut[2];
    cut[n] = w;
    uint32_t k = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (cut[i + 1] == cut[i]) continue;
        const uint32_t x = dx + cut[i], u = sx + cut[i];
        uint32_t* r = out + 6 * k++;
        r[0] = x >= dp ? x - dp : x, r[1] = x >= dp ? dy + 1 : dy, r[2] = cut[i + 1] - cut[i], r[3] = h;
        r[4] = u >= sp ? u - sp : u, r[5] = u >= sp ? sy + 1 : sy;
    }
    return k;
}

bool fill(R600Dev* d, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    Image dst;
    uint32_t x, y, rects[18];
    if (!area_image(d, a, bytes, w, h, dst, x, y)) return false;
    const float c[4] = {bits_float(pixel), 0, 0, 0};
    RectShader ps;
    ps.off = d->ps_fill, ps.gprs = d->ps_fill_gprs, ps.consts = c, ps.nconst = 1;
    return draw_rects(d, dst, ps, rects, wrap_rects(x, y, dst.pitch, 0, 0, ~0u, w, h, rects));
}

bool copy(R600Dev* d, const Area& da, const Area& sa, uint32_t w, uint32_t h, uint32_t bytes) {
    Image dst, src;
    uint32_t dx, dy, sx, sy, rects[18];
    if (!area_image(d, da, bytes, w, h, dst, dx, dy) || !area_image(d, sa, bytes, w, h, src, sx, sy)) return false;
    RectShader ps;
    ps.off = d->ps_copy_int, ps.gprs = d->ps_copy_int_gprs, ps.tex = &src;
    return draw_rects(d, dst, ps, rects, wrap_rects(dx, dy, dst.pitch, sx, sy, src.pitch, w, h, rects));
}

bool overlap(const Area& a, const Area& b, uint32_t w, uint32_t h, uint32_t bytes) {
    const uint64_t a0 = a.off + uint64_t{a.y} * a.pitch + a.x * bytes, a1 = a0 + uint64_t{h - 1} * a.pitch + w * bytes;
    const uint64_t b0 = b.off + uint64_t{b.y} * b.pitch + b.x * bytes, b1 = b0 + uint64_t{h - 1} * b.pitch + w * bytes;
    return a0 < b1 && b0 < a1;
}

} // namespace

bool hw_fill_area(FbDev* self, const Area& dst, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    return fill(reinterpret_cast<R600Dev*>(self), dst, w, h, bytes, pixel);
}

// Overlapping areas of one surface: through a copy in VRAM, else in bands that do not overlap, in memmove order
bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    auto* d = reinterpret_cast<R600Dev*>(self);
    if (!w || !h) return true;
    if (!overlap(dst, src, w, h, bytes)) return copy(d, dst, src, w, h, bytes);
    if (dst.off == src.off && dst.pitch == src.pitch && dst.x == src.x && dst.y == src.y) return true;
    const uint32_t pitch = (w + 63) & ~63u;
    const uint64_t size = (uint64_t{pitch} * bytes * h + 4095) & ~uint64_t{4095};
    uint64_t tmp;
    if (d->base.vram_take && d->base.vram_take(self, size, 4096, tmp)) {
        const Area t{tmp, pitch * bytes, 0, 0};
        const bool ok = copy(d, t, src, w, h, bytes) && copy(d, dst, t, w, h, bytes);
        retire_later(d, tmp, size);
        return ok;
    }
    if (dst.off != src.off || dst.pitch != src.pitch) return false;
    if (dst.y != src.y) {
        const uint32_t band = dst.y > src.y ? dst.y - src.y : src.y - dst.y;
        for (uint32_t done = 0; done < h;) {
            const uint32_t n = h - done < band ? h - done : band;
            const uint32_t at = dst.y > src.y ? h - done - n : done; // moving down: the bottom first
            if (!copy(d, {dst.off, dst.pitch, dst.x, dst.y + at}, {src.off, src.pitch, src.x, src.y + at}, w, n, bytes))
                return false;
            done += n;
        }
        return true;
    }
    const uint32_t band = dst.x > src.x ? dst.x - src.x : src.x - dst.x;
    for (uint32_t done = 0; done < w;) {
        const uint32_t n = w - done < band ? w - done : band;
        const uint32_t at = dst.x > src.x ? w - done - n : done;
        if (!copy(d, {dst.off, dst.pitch, dst.x + at, dst.y}, {src.off, src.pitch, src.x + at, src.y}, n, h, bytes))
            return false;
        done += n;
    }
    return true;
}

bool hw_fill_rect(FbDev* self, uint32_t dst, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                  uint32_t rgb) {
    const uint32_t bytes = self->bpp / 8;
    return hw_fill_area(self, {dst, pitch_px * bytes, x, y}, w, h, bytes, rgb);
}

bool hw_blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx,
                uint32_t sy, uint32_t w, uint32_t h) {
    const uint32_t bytes = self->bpp / 8;
    return hw_copy_area(self, {dst, pitch_px * bytes, dx, dy}, {src, pitch_px * bytes, sx, sy}, w, h, bytes);
}

// Rows of w / 8 bytes, leftmost pixel in bit 7, staged in the vertex area in bands of rows
bool hw_blit_mono1bpp(FbDev* self, uint32_t dst, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                      uint32_t fg, uint32_t bg, const uint8_t* bits, size_t bits_len) {
    auto* d = reinterpret_cast<R600Dev*>(self);
    const uint32_t bytes = self->bpp / 8, row = w / 8;
    if (!w || !h || (w & 7) || !bits || uint64_t{row} * h > bits_len) return false;
    const uint32_t pitch = (row + 255) & ~255u; // COLOR_8 LINEAR_ALIGNED
    const uint32_t band = kVertexBytes / 2 / pitch;
    const float c[8] = {bits_float(fg), 0, 0, 0, bits_float(bg), 0, 0, 0};
    for (uint32_t done = 0; done < h;) {
        const uint32_t n = h - done < band ? h - done : band;
        Image img;
        uint32_t dx, dy, rects[18];
        if (!area_image(d, {dst, pitch_px * bytes, x, y + done}, bytes, w, n, img, dx, dy)) return false;
        volatile uint8_t* cpu;
        const uint64_t at = vertices(d, pitch * n, cpu);
        if (!at) return false;
        for (uint32_t j = 0; j < n; ++j) {
            const uint8_t* in = bits + size_t{done + j} * row;
            volatile uint8_t* out = cpu + size_t{j} * pitch;
            for (uint32_t i = 0; i < row; ++i) out[i] = in[i];
        }
        Image tex;
        tex.off = at - d->vram_mc_base, tex.width = row, tex.height = n, tex.pitch = pitch, tex.rows = n, tex.bpe = 1;
        tex.mode = kLinearAligned, tex.format = kFmt8, tex.number = kNumUint;
        const uint8_t sel[4] = {kSelX, kSel0, kSel0, kSel1};
        __builtin_memcpy(tex.sel, sel, 4);
        RectShader ps;
        ps.off = d->ps_mono, ps.gprs = d->ps_mono_gprs, ps.consts = c, ps.nconst = 2, ps.tex = &tex;
        if (!draw_rects(d, img, ps, rects, wrap_rects(dx, dy, img.pitch, 0, 0, ~0u, w, n, rects))) return false;
        done += n;
    }
    return true;
}

} // namespace fb::r600
