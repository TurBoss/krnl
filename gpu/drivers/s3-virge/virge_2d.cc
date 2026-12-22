// S3 ViRGE family: BitBLT engine fills, copies and colour expansion through the image transfer port
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/s3-virge/virge.h"

namespace fb::virge {

namespace {

// A rectangle for the engine: the base register takes 8-byte aligned addresses, x and y 11 bits from it. The base
// moves to the first row; a start between 8 bytes moves x
struct Rect {
    uint32_t base = 0, x = 0;
};
bool rect(const VirgeDev* s, uint64_t off, uint32_t pitch, uint32_t cpp, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rows, Rect& out) {
    if (!w || !h || cpp < 1 || cpp > 3 || !pitch || pitch % 8u || pitch > kMaxStride) return false;
    off += uint64_t{y} * pitch;
    const uint32_t k = static_cast<uint32_t>(off & 7u);
    if (k % cpp) return false;
    off -= k, x += k / cpp;
    if (x + w > kMaxCoord || rows > kMaxCoord || off + uint64_t{rows - 1u} * pitch + uint64_t{x + w} * cpp > s->base.vram_bytes) return false;
    out.base = static_cast<uint32_t>(off), out.x = x;
    return true;
}

uint32_t common(uint32_t cpp) { return kCmdAutoexec | kCmdDraw | dest_fmt(cpp) | kCmdBitblt; }

// The GX2 series takes a command once the one before has left the FIFO (X driver S3VWaitCmdGX2)
void wait_cmd(VirgeDev* s) {
    if (!s->gx2_series()) return;
    for (uint32_t spins = 0; (r32(s->mmio, kAdvFunc) >> 6 & 0x1fu) != 16u;)
        if (++spins >= 2000000u) return virge_reset(s);
}

constexpr uint32_t kNoClip = kMaxCoord - 1u; // CLIP_L_R and CLIP_T_B: 0 to 2047, for commands without HC

} // namespace

// SRC_BASE to RWIDTH_HEIGHT, then RSRC_XY and RDEST_XY, which starts it
void virge_blt(VirgeDev* s, const uint32_t (&b)[13], uint32_t src_xy, uint32_t dst_xy) {
    virge_flush_3d(s);
    virge_regs(s, kBltSrcBase, b, 13);
    virge_reg(s, kBltSrcXy, src_xy);
    wait_cmd(s);
    virge_reg(s, kBltDstXy, dst_xy);
}

namespace {

uint32_t xy(uint32_t x, uint32_t y) { return x << 16 | y; }

} // namespace

bool virge_fill(VirgeDev* s, uint32_t off, uint32_t pitch, uint32_t cpp, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel) {
    Rect d;
    if (!rect(s, off, pitch, cpp, x, y, w, h, h, d)) return false;
    const uint32_t b[13] = {d.base, d.base, kNoClip, kNoClip, pitch << 16 | pitch, ~0u, ~0u, 0, pixel, 0, 0,
                            common(cpp) | kCmdMonoPat | rop(kRopPat) | kCmdXp | kCmdYp, (w - 1u) << 16 | h};
    virge_blt(s, b, 0, xy(d.x, 0));
    ++s->fills;
    return true;
}

// Copies inside one surface run against the move; between surfaces they must not overlap
bool virge_copy(VirgeDev* s, uint32_t dst, uint32_t dpitch, uint32_t dx, uint32_t dy, uint32_t src, uint32_t spitch, uint32_t sx, uint32_t sy,
                uint32_t w, uint32_t h, uint32_t cpp) {
    Rect d, r;
    uint32_t dyr = 0, syr = 0, cmd = common(cpp) | rop(kRopSrc);
    if (dst == src && dpitch == spitch) {
        const uint32_t top = sy < dy ? sy : dy, rows = (sy > dy ? sy : dy) + h - top;
        if (!rect(s, dst, dpitch, cpp, dx, top, w, h, rows, d) || !rect(s, src, spitch, cpp, sx, top, w, h, rows, r)) return false;
        dyr = dy - top, syr = sy - top;
        if (sy >= dy) cmd |= kCmdYp;
        if (sy != dy || sx >= dx) cmd |= kCmdXp;
    } else {
        const uint64_t d0 = dst + uint64_t{dy} * dpitch, d1 = dst + uint64_t{dy + h} * dpitch;
        const uint64_t s0 = src + uint64_t{sy} * spitch, s1 = src + uint64_t{sy + h} * spitch;
        if (d0 < s1 && s0 < d1) return false;
        if (!rect(s, dst, dpitch, cpp, dx, dy, w, h, h, d) || !rect(s, src, spitch, cpp, sx, sy, w, h, h, r)) return false;
        cmd |= kCmdXp | kCmdYp;
    }
    uint32_t x0 = r.x, y0 = syr, x1 = d.x, y1 = dyr;
    // negative directions start at the far end
    if (!(cmd & kCmdXp)) x0 += w - 1u, x1 += w - 1u;
    if (!(cmd & kCmdYp)) y0 += h - 1u, y1 += h - 1u;
    const uint32_t b[13] = {r.base, d.base, kNoClip, kNoClip, dpitch << 16 | spitch, 0, 0, 0, 0, 0, 0, cmd, (w - 1u) << 16 | h};
    virge_blt(s, b, xy(x0, y0), xy(x1, y1));
    ++s->copies;
    return true;
}

namespace {

uint32_t screen_cpp(const FbDev* self) { return self->bpp / 8u; }

bool hw_fill_rect(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    const uint32_t cpp = screen_cpp(self);
    return virge_fill(dev_of(self), off, pitch_px * cpp, cpp, x, y, w, h, rgb);
}

bool hw_blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w,
                uint32_t h) {
    const uint32_t cpp = screen_cpp(self);
    return virge_copy(dev_of(self), dst, pitch_px * cpp, dx, dy, src, pitch_px * cpp, sx, sy, w, h, cpp);
}

// Rows of MSB-first bytes, each row in whole dwords whose first byte is the leftmost, through the image port
bool hw_blit_mono1bpp(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg, uint32_t bg,
                      const uint8_t* bits, size_t bits_len) {
    VirgeDev* s = dev_of(self);
    const uint32_t cpp = screen_cpp(self), pitch = pitch_px * cpp, row = (w + 7u) / 8u, dwords = (w + 31u) / 32u;
    Rect d;
    if (bits_len < size_t{row} * h || !rect(s, off, pitch, cpp, x, y, w, h, h, d)) return false;
    const uint32_t b[13] = {d.base, d.base, kNoClip, kNoClip, pitch << 16 | pitch, 0, 0, 0, 0, bg, fg,
                            common(cpp) | kCmdImageSrc | kCmdMonoSrc | kCmdItaDword | rop(kRopSrc) | kCmdXp | kCmdYp, (w - 1u) << 16 | h};
    virge_blt(s, b, 0, xy(d.x, 0));
    uint32_t at = 0;
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t k = 0; k < dwords; ++k) {
            uint8_t q[4] = {};
            for (uint32_t i = 0; i < 4; ++i)
                if (4u * k + i < row) q[i] = bits[size_t{j} * row + 4u * k + i];
            w32(s->mmio, kImagePort + at, abi::rd_le32(q));
            at = (at + 4u) % kImagePortBytes;
        }
    ++s->fills;
    return true;
}

bool hw_fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    return bytes < 4 && virge_fill(dev_of(self), static_cast<uint32_t>(a.off), a.pitch, bytes, a.x, a.y, w, h, pixel);
}

bool hw_copy_area(FbDev* self, const Area& d, const Area& r, uint32_t w, uint32_t h, uint32_t bytes) {
    if (bytes > 3 || (d.off == r.off && d.pitch != r.pitch)) return false;
    return virge_copy(dev_of(self), static_cast<uint32_t>(d.off), d.pitch, d.x, d.y, static_cast<uint32_t>(r.off), r.pitch, r.x, r.y, w, h, bytes);
}

// Rows of 2048 bytes at 8 bpp, the rest as a last row
bool hw_vram_clear(FbDev* self, uint64_t off, uint64_t bytes) {
    VirgeDev* s = dev_of(self);
    constexpr uint32_t kRow = kMaxCoord;
    if (off % 8u || off + bytes > self->vram_bytes) return false;
    for (uint64_t at = off, left = bytes; left;) {
        const uint32_t rows = left / kRow > kMaxCoord ? kMaxCoord : static_cast<uint32_t>(left / kRow);
        if (rows) {
            if (!virge_fill(s, static_cast<uint32_t>(at), kRow, 1, 0, 0, kRow, rows, 0)) return false;
            at += uint64_t{rows} * kRow, left -= uint64_t{rows} * kRow;
            continue;
        }
        if (!virge_fill(s, static_cast<uint32_t>(at), kRow, 1, 0, 0, static_cast<uint32_t>(left), 1, 0)) return false;
        left = 0;
    }
    return true;
}

} // namespace

void virge_init_2d(VirgeDev* s) {
    FbDev& b = s->base;
    b.hw_fill_rect = hw_fill_rect, b.hw_blit_2d = hw_blit_2d, b.hw_blit_mono1bpp = hw_blit_mono1bpp;
    b.hw_fill_area = hw_fill_area, b.hw_copy_area = hw_copy_area, b.hw_vram_clear = hw_vram_clear;
}

} // namespace fb::virge
