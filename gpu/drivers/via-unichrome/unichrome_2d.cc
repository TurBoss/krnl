// via-unichrome: 2D fills, copies and colour expansion (mesa-remeber DRM via_submit.c, viafb accel.c hw_bitblt_1)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/via-unichrome/unichrome_internal.h"

namespace fb::unichrome {

namespace {

// The engine addresses in units of 8 bytes below 512 MB; the rest of the 32-byte unit moves x, like the DRM does
struct Place {
    uint32_t base, x;
};

Place place(uint64_t off, uint32_t pitch, uint32_t bytes, uint32_t x, uint32_t y) {
    const uint64_t a = off + uint64_t{y} * pitch + uint64_t{x} * bytes;
    return {static_cast<uint32_t>((a & ~uint64_t{31}) >> 3), static_cast<uint32_t>(a & 31u) / bytes};
}

uint32_t pitch_reg(uint32_t spitch, uint32_t dpitch) { return kPitchEnable | spitch >> 3 | (dpitch >> 3) << 16; }

uint32_t screen_bytes(const FbDev* b) { return b->bpp / 8u; }

} // namespace

uint32_t gemode(uint32_t bytes) { return bytes == 1u ? kGem8bpp : bytes == 2u ? kGem16bpp : kGem32bpp; }

bool rect_ok(const UniDev* d, uint64_t off, uint32_t pitch, uint32_t bytes, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (bytes != 1u && bytes != 2u && bytes != 4u) return false;
    if (!w || !h || w > kMax2dW || h > kMax2dH || (pitch & 7u) || !pitch || pitch > kMaxPitch || (off % bytes)) return false;
    if (uint64_t{x + w} * bytes > pitch) return false;
    const uint64_t end = off + uint64_t{y + h - 1u} * pitch + uint64_t{x + w} * bytes;
    return end <= d->base.vram_bytes && end < (512u << 20);
}

void fill(UniDev* d, uint64_t off, uint32_t pitch, uint32_t bytes, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t value, uint32_t byte_mask) {
    const Place p = place(off, pitch, bytes, x, y);
    const uint32_t key = bytes == 4u ? (~byte_mask & 0xfu) << kKeyByteDisableShift : 0u;
    begin_2d(d);
    reg_2d(d, kRegGeMode, gemode(bytes));
    reg_2d(d, kRegFgColor, value);
    reg_2d(d, kRegKeyControl, key);
    reg_2d(d, kRegDstBase, p.base);
    reg_2d(d, kRegPitch, pitch_reg(pitch, pitch));
    reg_2d(d, kRegDstPos, p.x);
    reg_2d(d, kRegDimension, (h - 1u) << 16 | (w - 1u));
    reg_2d(d, kRegGeCmd, kGecBlt | kGecFixColorPat | kRopPatCopy << 24);
    reg_2d(d, kRegKeyControl, 0);
    end_2d(d);
    mark_written(d, off + uint64_t{y} * pitch, off + uint64_t{y + h} * pitch);
}

// Overlapping copies inside one surface run against the move
void copy(UniDev* d, uint64_t dst, uint32_t dpitch, uint32_t dx, uint32_t dy, uint64_t src, uint32_t spitch, uint32_t sx, uint32_t sy, uint32_t w,
          uint32_t h, uint32_t bytes) {
    uint32_t cmd = kGecBlt | kRopSrcCopy << 24, ry = 0;
    const Place s = place(src, spitch, bytes, sx, sy), t = place(dst, dpitch, bytes, dx, dy);
    uint32_t psx = s.x, pdx = t.x;
    if (src == dst && spitch == dpitch) {
        if (dy > sy) cmd |= kGecDecY, ry = h - 1u;
        else if (dy == sy && dx > sx) cmd |= kGecDecX, psx += w - 1u, pdx += w - 1u;
    }
    begin_2d(d);
    reg_2d(d, kRegGeMode, gemode(bytes));
    reg_2d(d, kRegKeyControl, 0);
    reg_2d(d, kRegSrcBase, s.base);
    reg_2d(d, kRegDstBase, t.base);
    reg_2d(d, kRegPitch, pitch_reg(spitch, dpitch));
    reg_2d(d, kRegSrcPos, ry << 16 | psx);
    reg_2d(d, kRegDstPos, ry << 16 | pdx);
    reg_2d(d, kRegDimension, (h - 1u) << 16 | (w - 1u));
    reg_2d(d, kRegGeCmd, cmd);
    end_2d(d);
    mark_written(d, dst + uint64_t{dy} * dpitch, dst + uint64_t{dy + h} * dpitch);
}

bool hw_fill_rect(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    UniDev* d = dev_of(self);
    const uint32_t bytes = screen_bytes(self), pitch = pitch_px * bytes;
    if (d->base.hw_lost || !rect_ok(d, dst_vram_off, pitch, bytes, x, y, w, h)) return false;
    fill(d, dst_vram_off, pitch, bytes, x, y, w, h, rgb, 0xfu);
    return true;
}

bool hw_blit_2d(FbDev* self, uint32_t dst_vram_off, uint32_t src_vram_off, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy,
                uint32_t w, uint32_t h) {
    UniDev* d = dev_of(self);
    const uint32_t bytes = screen_bytes(self), pitch = pitch_px * bytes;
    if (d->base.hw_lost || !rect_ok(d, dst_vram_off, pitch, bytes, dx, dy, w, h) || !rect_ok(d, src_vram_off, pitch, bytes, sx, sy, w, h)) return false;
    if (dst_vram_off != src_vram_off) {
        const uint64_t d0 = dst_vram_off + uint64_t{dy} * pitch, d1 = dst_vram_off + uint64_t{dy + h} * pitch;
        const uint64_t s0 = src_vram_off + uint64_t{sy} * pitch, s1 = src_vram_off + uint64_t{sy + h} * pitch;
        if (d0 < s1 && s0 < d1) return false;
    }
    copy(d, dst_vram_off, pitch, dx, dy, src_vram_off, pitch, sx, sy, w, h, bytes);
    return true;
}

// Rows of w/8 bytes, MSB first, sent as packed host data to the 2D window (viafb hw_bitblt_1, VIA_BITBLT_MONO);
// with whole bytes per row packed and padded rows are the same
bool hw_blit_mono1bpp(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg_rgb,
                      uint32_t bg_rgb, const uint8_t* bits, size_t bits_len) {
    UniDev* d = dev_of(self);
    const uint32_t bytes = screen_bytes(self), pitch = pitch_px * bytes;
    if (d->base.hw_lost || !bits || (w & 7u) || !rect_ok(d, dst_vram_off, pitch, bytes, x, y, w, h)) return false;
    const size_t n = size_t{w / 8u} * h;
    if (bits_len < n) return false;
    const Place p = place(dst_vram_off, pitch, bytes, x, y);
    begin_2d(d);
    reg_2d(d, kRegGeMode, gemode(bytes));
    reg_2d(d, kRegKeyControl, 0);
    reg_2d(d, kRegSrcPos, 0);
    reg_2d(d, kRegDstPos, p.x);
    reg_2d(d, kRegDimension, (h - 1u) << 16 | (w - 1u));
    reg_2d(d, kRegFgColor, fg_rgb);
    reg_2d(d, kRegBgColor, bg_rgb);
    reg_2d(d, kRegSrcBase, 0);
    reg_2d(d, kRegDstBase, p.base);
    reg_2d(d, kRegPitch, pitch_reg(0, pitch));
    reg_2d(d, kRegGeCmd, kRopSrcCopy << 24 | kGecSrcSys | kGecMonoTex | kGecSrcMono | kGecMonoPack);
    for (size_t at = 0; at < n; at += 4u) {
        uint32_t v = 0;
        for (uint32_t k = 0; k < 4u && at + k < n; ++k) v |= uint32_t{bits[at + k]} << (8u * k);
        reg_2d(d, kBltBase, v);
    }
    end_2d(d);
    mark_written(d, dst_vram_off + uint64_t{y} * pitch, dst_vram_off + uint64_t{y + h} * pitch);
    return true;
}

bool hw_fill_area(FbDev* self, const Area& dst, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    UniDev* d = dev_of(self);
    if (d->base.hw_lost || !rect_ok(d, dst.off, dst.pitch, bytes, dst.x, dst.y, w, h)) return false;
    fill(d, dst.off, dst.pitch, bytes, dst.x, dst.y, w, h, pixel, 0xfu);
    return true;
}

bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    UniDev* d = dev_of(self);
    if (d->base.hw_lost || !rect_ok(d, dst.off, dst.pitch, bytes, dst.x, dst.y, w, h) || !rect_ok(d, src.off, src.pitch, bytes, src.x, src.y, w, h))
        return false;
    // overlap is only ordered within one surface
    if (src.off != dst.off || src.pitch != dst.pitch) {
        const uint64_t d0 = dst.off + uint64_t{dst.y} * dst.pitch, d1 = dst.off + uint64_t{dst.y + h} * dst.pitch;
        const uint64_t s0 = src.off + uint64_t{src.y} * src.pitch, s1 = src.off + uint64_t{src.y + h} * src.pitch;
        if (d0 < s1 && s0 < d1) return false;
    }
    copy(d, dst.off, dst.pitch, dst.x, dst.y, src.off, src.pitch, src.x, src.y, w, h, bytes);
    return true;
}

bool hw_clear_z16(FbDev* self, uint32_t z_vram_off, uint32_t pitch_px, uint32_t w, uint32_t h, uint16_t z16) {
    UniDev* d = dev_of(self);
    if (d->base.hw_lost || !rect_ok(d, z_vram_off, pitch_px * 2u, 2, 0, 0, w, h)) return false;
    fill(d, z_vram_off, pitch_px * 2u, 2, 0, 0, w, h, z16, 0xfu);
    return true;
}

} // namespace fb::unichrome
