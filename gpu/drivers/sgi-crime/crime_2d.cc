// SGI O2 CRIME: colour buffers in 64 KiB tiles, their framebuffer TLB binds, X mode fills, copies and colour
// expansion of the pixel pipe, tiled scanout and CPU views
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Register sequences of xf86-video-crime crime_accel.c (CrimeFillRect, CrimeCopyRect) and crime_xaa.c (scanline
// colour expansion), hardware-verified in its docs/crime-hardware.md. The RE draws only into tiled buffers: tiles of
// 512 bytes by 128 rows in a row-major grid of at most 16 x 16 per TLB, each tile 64 KiB of contiguous memory.

#include "drivers/sgi-crime/crime.h"

namespace fb::crime {

namespace {

using gpu::pipe::PipeFmt;

uint32_t surf_cols(uint32_t width, uint32_t cpp) { return (width * cpp + kTileW - 1) / kTileW; }
uint32_t surf_rows(uint32_t height) { return (height + kTileH - 1) / kTileH; }

// Pixel bytes the X mode handles as raw words: four, R, G, B, A for the pipe
uint32_t fmt_bytes(PipeFmt f) { return f == PipeFmt::kR8G8B8A8Unorm || f == PipeFmt::kB8G8R8A8Unorm ? 4u : 0u; }

bool tiled_ok(const CrimeDev* d, const ColorSurf& c) {
    const uint32_t cpp = fmt_bytes(c.fmt);
    if (c.tiling != kTiling || !cpp || !c.width || !c.height) return false;
    const uint32_t cols = surf_cols(c.width, cpp), rows = surf_rows(c.height);
    return cols <= kTlbCols && rows <= kTlbRows && c.pitch == cols * kTileW && c.bytes == uint64_t{cols} * rows * kTileBytes &&
           !(c.vram_off & (kTileBytes - 1)) && c.vram_off + c.bytes <= d->base.vram_bytes;
}

uint8_t* texel(const CrimeDev* d, const ColorSurf& c, uint32_t x, uint32_t y, uint32_t cpp) {
    const uint32_t xb = x * cpp, cols = c.pitch / kTileW;
    return pool(d, c.vram_off + ((uint64_t{y / kTileH} * cols + xb / kTileW) << kTileShift) + (y % kTileH) * kTileW + xb % kTileW);
}

// Rows of r between the tiles and linear memory, a run of a tile row at a time
void cpu_copy(const CrimeDev* d, const ColorSurf& c, const gpu::pipe::Rect& r, uint8_t* lin, uint32_t pitch, bool to_tiles) {
    const uint32_t cpp = fmt_bytes(c.fmt);
    for (uint32_t j = 0; j < r.h; ++j) {
        uint8_t* row = lin + size_t{j} * pitch;
        for (uint32_t xb = r.x * cpp, end = (r.x + r.w) * cpp; xb < end;) {
            const uint32_t n = (kTileW - xb % kTileW) < end - xb ? kTileW - xb % kTileW : end - xb;
            uint8_t* t = texel(d, c, xb / cpp, r.y + j, cpp) + xb % cpp;
            if (to_tiles) __builtin_memcpy(t, row + (xb - r.x * cpp), n);
            else __builtin_memcpy(row + (xb - r.x * cpp), t, n);
            xb += n;
        }
    }
}

// Pixels of four bytes as the pipe takes colours: the bytes in memory order, R G B A
uint32_t pipe_color(uint32_t pixel) { return __builtin_bswap32(pixel); }

void pp32(CrimeDev* d, uint32_t off, uint32_t v) { re_w32(d, off, v); }
void pp64(CrimeDev* d, uint32_t off, uint64_t v) { re_w64(d, off, v); }

// The state every X mode operation relies on (CrimeAccelInitState): no clip, no window offsets, open masks
void x_state(CrimeDev* d) {
    pp32(d, kPpClipMode, 0);
    pp32(d, kPpWinOffsetSrc, 0);
    pp32(d, kPpWinOffsetDst, 0);
    pp32(d, kPpColorMask, 0xffffffffu);
    pp32(d, kPpLogicOp, 3);
}

bool fill(CrimeDev* d, const ColorSurf& c, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel) {
    if (!tlb_bind(d, 0, c) || !re_fifo(d, 10)) return false;
    x_state(d);
    pp32(d, kPpBufModeDst, kBufTlbA | kBufMode32);
    pp32(d, kPpFgColor, pipe_color(pixel));
    pp32(d, kPpDrawMode, kDmColorMask | kDmByteMask | kDmLogicOp);
    pp32(d, kPpPrimitive, kPrimRect | kPrimTb);
    pp64(d, kPpVertexX0 | kReStart, uint64_t{x << 16 | y} << 32 | ((x + w - 1) << 16 | (y + h - 1)));
    ++d->seq;
    return true;
}

// Pixel pipe copy (CrimeCopyRect): the traversal starts at the corner that keeps overlapping source pixels unread
bool copy(CrimeDev* d, const ColorSurf& dst, const ColorSurf& src, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    const bool same = dst.vram_off == src.vram_off;
    if (!tlb_bind(d, 0, dst) || (!same && !tlb_bind(d, 1, src)) || !re_fifo(d, 12)) return false;
    const bool rl = same && dx > sx, bt = same && dy > sy;
    x_state(d);
    pp32(d, kPpBufModeSrc, (same ? kBufTlbA : kBufTlbB) | kBufMode32);
    pp32(d, kPpBufModeDst, kBufTlbA | kBufMode32);
    pp64(d, kPpXferStepX, 0x0000000100000001ull);
    pp32(d, kPpDrawMode, kDmColorMask | kDmByteMask | kDmLogicOp | kDmXfer);
    pp32(d, kPpPrimitive, kPrimRect | (rl ? kPrimRl : 0) | (bt ? 0 : kPrimTb));
    const uint32_t x0 = rl ? w - 1 : 0, y0 = bt ? h - 1 : 0, x1 = rl ? 0 : w - 1, y1 = bt ? 0 : h - 1;
    pp64(d, kPpVertexX0, uint64_t{(dx + x0) << 16 | (dy + y0)} << 32 | ((dx + x1) << 16 | (dy + y1)));
    pp32(d, kPpXferAddrSrc | kReStart, (sx + x0) << 16 | (sy + y0));
    ++d->seq;
    return true;
}

// Colour expansion (CrimeSubsequentColorExpandScanline): one-row stippled rectangles of 32 pixels, MSB first
bool mono(CrimeDev* d, const ColorSurf& c, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg, uint32_t bg, const uint8_t* bits,
          size_t bits_len) {
    const uint32_t stride = w / 8;
    if (w % 8 || bits_len < size_t{stride} * h || !tlb_bind(d, 0, c) || !re_fifo(d, 11)) return false;
    x_state(d);
    pp32(d, kPpBufModeDst, kBufTlbA | kBufMode32);
    pp32(d, kPpFgColor, pipe_color(fg));
    pp32(d, kPpBgColor, pipe_color(bg));
    pp32(d, kPpDrawMode, kDmColorMask | kDmByteMask | kDmLogicOp | kDmPolyStipple | kDmOpaqueStipple);
    pp32(d, kPpPrimitive, kPrimRect | kPrimTb);
    pp32(d, kPpStippleMode, 0x001f0000u);
    for (uint32_t j = 0; j < h; ++j) {
        const uint8_t* row = bits + size_t{j} * stride;
        for (uint32_t i = 0; i < w; i += 32) {
            const uint32_t n = w - i < 32 ? w - i : 32;
            uint32_t pat = 0;
            for (uint32_t k = 0; k < (n + 7) / 8; ++k) pat |= uint32_t{row[i / 8 + k]} << (24 - 8 * k);
            if (!re_fifo(d, 2)) return false;
            pp32(d, kPpStipplePat, pat);
            pp64(d, kPpVertexX0 | kReStart, uint64_t{(x + i) << 16 | (y + j)} << 32 | ((x + i + n - 1) << 16 | (y + j)));
        }
    }
    ++d->seq;
    return true;
}

bool in(const ColorSurf& c, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    return w && h && x < c.width && y < c.height && w <= c.width - x && h <= c.height - y;
}

// --- FbDev hooks ---

// Every four-byte colour buffer of up to 16 x 16 tiles; RGBA ones the display shows at 32 bpp
bool color_layout_hook(FbDev* self, ColorSurf& c) {
    const uint32_t cpp = fmt_bytes(c.fmt);
    if (!cpp || !c.width || !c.height) return false;
    const uint32_t cols = surf_cols(c.width, cpp), rows = surf_rows(c.height);
    if (cols > kTlbCols || rows > kTlbRows || uint64_t{cols} * rows * kTileBytes > self->vram_bytes) return false;
    c.tiling = kTiling, c.pitch = cols * kTileW, c.bytes = uint64_t{cols} * rows * kTileBytes, c.align = kTileBytes;
    c.shows = c.fmt == PipeFmt::kR8G8B8A8Unorm && c.width <= kGbeMaxDim && c.height <= kGbeMaxDim;
    return true;
}

bool color_show_hook(FbDev* self, const ColorSurf& c, bool vsync) {
    CrimeDev* d = dev_of(self);
    if (!d->on || c.width < self->width || c.height < self->height) return false;
    Frame f;
    if (!c.tiling) {
        if (c.pitch != self->pitch || self->bpp != 32 || !fmt_bytes(c.fmt)) return false;
        if (!linear_frame(d, c.vram_off, self->width, self->height, self->bpp, f)) return false;
    } else if (!tiled_ok(d, c) || c.fmt != PipeFmt::kR8G8B8A8Unorm || self->bpp != 32 ||
               !tiled_frame(d, c.vram_off, c.pitch / kTileW, self->width, self->height, 32, f)) {
        return false;
    }
    // what the engine queued for the frame is drawn before the GBE scans it
    hw_wait_idle_hook(self);
    if (!frame_show(d, f, vsync)) return false;
    d->shown_off = c.vram_off, d->shown_tiled = c.tiling != 0;
    return true;
}

// Rows of 512 bytes in place: within one tile, or down a buffer of one tile column, whose tiles follow each other
bool in_place(const ColorSurf& c, const gpu::pipe::Rect& r, uint32_t cpp) {
    const uint32_t x0 = r.x * cpp, x1 = (r.x + r.w) * cpp - 1;
    return x0 / kTileW == x1 / kTileW && (c.pitch == kTileW || r.y / kTileH == (r.y + r.h - 1) / kTileH);
}

bool color_cpu_begin_hook(FbDev* self, const ColorSurf& c, const gpu::pipe::Rect& r, bool keep, CpuRows& out) {
    CrimeDev* d = dev_of(self);
    if (!tiled_ok(d, c) || !in(c, r.x, r.y, r.w, r.h)) return false;
    const uint32_t cpp = fmt_bytes(c.fmt), pitch = r.w * cpp;
    hw_wait_idle_hook(self);
    d->staged = !in_place(c, r, cpp);
    if (!d->staged) {
        out.at = texel(d, c, r.x, r.y, cpp), out.pitch = kTileW;
        return true;
    }
    if (!d->stage.resize(size_t{pitch} * r.h)) return false;
    if (keep) cpu_copy(d, c, r, d->stage.data(), pitch, false);
    out.at = d->stage.data(), out.pitch = pitch;
    return true;
}

void color_cpu_end_hook(FbDev* self, const ColorSurf& c, const gpu::pipe::Rect& r, bool written) {
    CrimeDev* d = dev_of(self);
    if (written && d->staged && tiled_ok(d, c) && in(c, r.x, r.y, r.w, r.h)) cpu_copy(d, c, r, d->stage.data(), r.w * fmt_bytes(c.fmt), true);
}

bool color_read_hook(FbDev* self, const ColorSurf& c, const gpu::pipe::Rect& r, uint8_t* out, uint32_t pitch) {
    CrimeDev* d = dev_of(self);
    if (!tiled_ok(d, c) || !in(c, r.x, r.y, r.w, r.h)) return false;
    hw_wait_idle_hook(self);
    cpu_copy(d, c, r, out, pitch, false);
    return true;
}

// Fills, copies and colour expansion between tiled buffers; linear ones stay with the CPU
bool color_2d_hook(FbDev* self, const ColorOp& op) {
    CrimeDev* d = dev_of(self);
    const ColorSurf* dst = op.dst;
    if (!d->re_ok || self->hw_lost || !dst || op.bytes != 4 || !tiled_ok(d, *dst) || !in(*dst, op.x, op.y, op.w, op.h)) return false;
    switch (op.kind) {
    case ColorOpKind::kFill: return fill(d, *dst, op.x, op.y, op.w, op.h, op.pixel);
    case ColorOpKind::kMono: return mono(d, *dst, op.x, op.y, op.w, op.h, op.pixel, op.back, op.bits, op.bits_len);
    case ColorOpKind::kCopy: {
        const ColorSurf* src = op.src;
        if (!src || !tiled_ok(d, *src) || !in(*src, op.sx, op.sy, op.w, op.h)) return false;
        // one buffer in both roles shares its TLB; other buffers that overlap it cannot be told apart
        if (src->vram_off != dst->vram_off && src->vram_off < dst->vram_off + dst->bytes && dst->vram_off < src->vram_off + src->bytes) return false;
        return copy(d, *dst, *src, op.x, op.y, op.sx, op.sy, op.w, op.h);
    }
    }
    return false;
}

} // namespace

// Framebuffer TLB tlb onto the tiles of c, the rest of the grid on the scratch tile; the engine is idle first, since
// the TLBs are not in the command stream
bool tlb_bind(CrimeDev* d, uint32_t tlb, const ColorSurf& c) {
    const uint32_t cols = c.pitch / kTileW, rows = static_cast<uint32_t>(c.bytes / c.pitch / kTileH);
    Bound& b = d->bound[tlb];
    if (b.off == c.vram_off && b.cols == cols && b.rows == rows) return true;
    if (d->done < d->seq && !re_wait_idle(d)) return false;
    const uint16_t scratch = static_cast<uint16_t>(kTlbIdValid | tile_id(d, d->scratch_off));
    for (uint32_t r = 0; r < kReTlbFbRegs; ++r) {
        uint64_t e = 0;
        for (uint32_t lane = 0; lane < 4; ++lane) {
            const uint32_t ty = r / 4, tx = (r % 4) * 4 + lane;
            const uint16_t id = tx < cols && ty < rows ? static_cast<uint16_t>(kTlbIdValid | tile_id(d, c.vram_off + ((uint64_t{ty} * cols + tx) << kTileShift))) : scratch;
            e |= uint64_t{id} << (48 - 16 * lane);
        }
        re_w64(d, kReTlbFb + tlb * kReTlbFbStep + 8 * r, e);
    }
    re_w32(d, kReTlbSync, 0);
    b.off = c.vram_off, b.cols = cols, b.rows = rows;
    return true;
}

void init_2d(CrimeDev* d) {
    FbDev& b = d->base;
    b.hw_2d_accel = d->re_ok;
    b.tile_scanout = true;
    b.color_layout = color_layout_hook, b.color_show = color_show_hook;
    b.color_cpu_begin = color_cpu_begin_hook, b.color_cpu_end = color_cpu_end_hook;
    b.color_read = color_read_hook;
    if (d->re_ok) b.color_2d = color_2d_hook;
}

} // namespace fb::crime
