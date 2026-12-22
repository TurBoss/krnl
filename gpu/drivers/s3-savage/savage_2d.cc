// S3 Savage family: 2D engine fills, copies and colour expansion through the BCI
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/s3-savage/savage.h"

namespace fb::savage {

// High dword of a bitmap descriptor: stride in pixels, bits per pixel, tile format, no block writes
uint32_t savage_bd(const SavageDev* s, uint32_t pitch, uint32_t cpp, bool tiled) {
    const uint32_t tile = !tiled ? kBdTileLinear : s->pro_tiles() ? kBdTileDest : cpp == 2 ? kBdTile16 : kBdTile32;
    return pitch / cpp | cpp * 8u << 16 | tile << 24 | kBdBwDisable;
}

namespace {

// A surface for the engine: linear ones start on 16 bytes, pitches of 32; tiled ones on tiles. x moves the start
struct Surf {
    uint32_t addr = 0, bd = 0;
};
bool surface(const SavageDev* s, uint64_t off, uint32_t pitch, uint32_t cpp, bool tiled, uint32_t& x, uint32_t y, uint32_t w, uint32_t h,
             Surf& out) {
    if (!w || !h || (cpp != 1 && cpp != 2 && cpp != 4) || pitch % cpp || (tiled && cpp == 1)) return false;
    if (tiled) {
        if (off % kTileBytes || pitch % kTilePitch) return false;
    } else {
        const uint32_t k = static_cast<uint32_t>(off & 15u);
        if (k % cpp || pitch % 32u) return false;
        off -= k, x += k / cpp;
    }
    const uint64_t rows = tiled ? fixed::align_to(y + h, kTileRows) : y + h;
    if (x + w > kMax2d || y + h > kMax2d || pitch / cpp > kMax2d * 4u || off + rows * pitch > s->base.vram_bytes) return false;
    out.addr = static_cast<uint32_t>(off), out.bd = savage_bd(s, pitch, cpp, tiled);
    return true;
}

uint32_t replicate(uint32_t pixel, uint32_t cpp) {
    return cpp == 1 ? (pixel & 0xffu) * 0x01010101u : cpp == 2 ? (pixel & 0xffffu) * 0x00010001u : pixel;
}

void begin_2d(SavageDev* s, uint32_t mask) {
    savage_engine(s, Engine::k2d);
    if (mask == s->plane_mask) return;
    const uint32_t cmd[2] = {set_regs(kRegPlaneMask, 1), mask};
    savage_bci(s, cmd, 2);
    s->plane_mask = mask;
}

} // namespace

bool savage_fill(SavageDev* s, uint32_t off, uint32_t pitch, uint32_t cpp, bool tiled, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                 uint32_t pixel, uint32_t mask) {
    Surf d;
    if (!surface(s, off, pitch, cpp, tiled, x, y, w, h, d)) return false;
    begin_2d(s, replicate(mask, cpp));
    const uint32_t cmd[6] = {kCmdRect | kRectXp | kRectYp | kSendColor | kDestPbdNew | kSrcSolid | kRopCopy << 16, d.addr, d.bd,
                             replicate(pixel, cpp), xy(x, y), xy(w, h)};
    savage_bci(s, cmd, 6);
    ++s->fills;
    return true;
}

// Copies inside one surface run against the move; between surfaces they must not overlap
bool savage_copy(SavageDev* s, uint32_t dst, uint32_t dpitch, bool dtiled, uint32_t dx, uint32_t dy, uint32_t src, uint32_t spitch,
                 bool stiled, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h, uint32_t cpp) {
    Surf d, r;
    if (!surface(s, dst, dpitch, cpp, dtiled, dx, dy, w, h, d) || !surface(s, src, spitch, cpp, stiled, sx, sy, w, h, r)) return false;
    uint32_t cmd = kCmdRect | kDestPbd | kSrcSbdColor | kRopCopy << 16;
    if (d.addr == r.addr && d.bd == r.bd) {
        if (sy >= dy) cmd |= kRectYp;
        if (sy != dy || sx >= dx) cmd |= kRectXp;
    } else {
        const uint64_t d0 = d.addr + uint64_t{dy} * dpitch, d1 = d.addr + uint64_t{dy + h} * dpitch;
        const uint64_t s0 = r.addr + uint64_t{sy} * spitch, s1 = r.addr + uint64_t{sy + h} * spitch;
        if (d0 < s1 && s0 < d1 && !dtiled && !stiled) return false;
        cmd |= kRectXp | kRectYp;
    }
    // negative directions start at the far end
    if (!(cmd & kRectXp)) sx += w - 1u, dx += w - 1u;
    if (!(cmd & kRectYp)) sy += h - 1u, dy += h - 1u;
    begin_2d(s, ~0u);
    const uint32_t v[10] = {set_regs(kRegSbd, 2), r.addr, r.bd, set_regs(kRegPbd, 2), d.addr, d.bd, cmd, xy(sx, sy), xy(dx, dy), xy(w, h)};
    savage_bci(s, v, 10);
    ++s->copies;
    return true;
}

namespace {

uint32_t screen_cpp(const FbDev* self) { return self->bpp / 8u; }

bool hw_fill_rect(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    const uint32_t cpp = screen_cpp(self);
    return savage_fill(dev_of(self), off, pitch_px * cpp, cpp, false, x, y, w, h, rgb, ~0u);
}

bool hw_blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w,
                uint32_t h) {
    const uint32_t cpp = screen_cpp(self);
    return savage_copy(dev_of(self), dst, pitch_px * cpp, false, dx, dy, src, pitch_px * cpp, false, sx, sy, w, h, cpp);
}

// Rows of MSB-first bytes; the engine takes each row as dwords whose first byte is the leftmost
bool mono(SavageDev* s, uint32_t off, uint32_t pitch, uint32_t cpp, bool tiled, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg,
          uint32_t bg, bool opaque, const uint8_t* bits, size_t bits_len) {
    const uint32_t row = (w + 7u) / 8u, dwords = (w + 31u) / 32u;
    Surf d;
    if (bits_len < size_t{row} * h || !surface(s, off, pitch, cpp, tiled, x, y, w, h, d)) return false;
    begin_2d(s, ~0u);
    uint32_t cmd = kCmdRect | kRectXp | kRectYp | kClipLr | kDestPbdNew | kSrcMono | kRopCopy << 16 | kSendColor;
    if (!opaque) cmd |= kSrcTransparent;
    const uint32_t head[6] = {cmd, d.addr, d.bd, xy(x, x + w - 1u), replicate(fg, cpp), replicate(bg, cpp)};
    savage_bci(s, head, opaque ? 6 : 5);
    gpu::Vec<uint32_t> line;
    line.resize(2u + dwords);
    for (uint32_t j = 0; j < h; ++j) {
        line[0] = xy(x, y + j), line[1] = xy(w, 1);
        for (uint32_t k = 0; k < dwords; ++k) {
            uint8_t b[4] = {};
            for (uint32_t i = 0; i < 4; ++i)
                if (4u * k + i < row) b[i] = bits[size_t{j} * row + 4u * k + i];
            line[2u + k] = abi::rd_le32(b);
        }
        savage_bci(s, line.data(), 2u + dwords);
    }
    ++s->fills;
    return true;
}

bool hw_blit_mono1bpp(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg, uint32_t bg,
                      const uint8_t* bits, size_t bits_len) {
    const uint32_t cpp = screen_cpp(self);
    return mono(dev_of(self), off, pitch_px * cpp, cpp, false, x, y, w, h, fg, bg, true, bits, bits_len);
}

bool hw_fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    return savage_fill(dev_of(self), static_cast<uint32_t>(a.off), a.pitch, bytes, false, a.x, a.y, w, h, pixel, ~0u);
}

bool hw_copy_area(FbDev* self, const Area& d, const Area& r, uint32_t w, uint32_t h, uint32_t bytes) {
    if ((d.off == r.off) != (d.pitch == r.pitch)) return false;
    return savage_copy(dev_of(self), static_cast<uint32_t>(d.off), d.pitch, false, d.x, d.y, static_cast<uint32_t>(r.off), r.pitch, false, r.x,
                       r.y, w, h, bytes);
}

// Rows of 4096 bytes, the rest as a last row
bool hw_vram_clear(FbDev* self, uint64_t off, uint64_t bytes) {
    SavageDev* s = dev_of(self);
    constexpr uint32_t kRow = 4096;
    if (off % 16u || bytes % 4u || off + bytes > self->vram_bytes) return false;
    for (uint64_t at = off, left = bytes; left;) {
        const uint32_t rows = left / kRow > kMax2d ? kMax2d : static_cast<uint32_t>(left / kRow);
        if (rows) {
            if (!savage_fill(s, static_cast<uint32_t>(at), kRow, 4, false, 0, 0, kRow / 4u, rows, 0, ~0u)) return false;
            at += uint64_t{rows} * kRow, left -= uint64_t{rows} * kRow;
            continue;
        }
        if (!savage_fill(s, static_cast<uint32_t>(at), kRow, 4, false, 0, 0, static_cast<uint32_t>(left / 4u), 1, 0, ~0u)) return false;
        left = 0;
    }
    return true;
}

// Operations of gpu-srv on colour buffers, one of them may be in the tiled layout
bool color_2d(FbDev* self, const ColorOp& op) {
    SavageDev* s = dev_of(self);
    const ColorSurf& d = *op.dst;
    const bool dt = d.tiling == kTilingDest;
    if (d.tiling && !dt) return false;
    switch (op.kind) {
    case ColorOpKind::kFill: return savage_fill(s, static_cast<uint32_t>(d.vram_off), d.pitch, op.bytes, dt, op.x, op.y, op.w, op.h, op.pixel, ~0u);
    case ColorOpKind::kMono: return mono(s, static_cast<uint32_t>(d.vram_off), d.pitch, op.bytes, dt, op.x, op.y, op.w, op.h, op.pixel, op.back, true, op.bits, op.bits_len);
    case ColorOpKind::kCopy: {
        const ColorSurf& r = *op.src;
        if (r.tiling && r.tiling != kTilingDest) return false;
        return savage_copy(s, static_cast<uint32_t>(d.vram_off), d.pitch, dt, op.x, op.y, static_cast<uint32_t>(r.vram_off), r.pitch,
                           r.tiling == kTilingDest, op.sx, op.sy, op.w, op.h, op.bytes);
    }
    }
    return false;
}

} // namespace

void savage_init_2d(SavageDev* s) {
    FbDev& b = s->base;
    b.hw_fill_rect = hw_fill_rect, b.hw_blit_2d = hw_blit_2d, b.hw_blit_mono1bpp = hw_blit_mono1bpp;
    b.hw_fill_area = hw_fill_area, b.hw_copy_area = hw_copy_area, b.hw_vram_clear = hw_vram_clear;
    b.color_2d = color_2d;
}

} // namespace fb::savage
