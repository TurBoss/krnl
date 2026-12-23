// Intel Gen8 to Gen11 blitter: fills, copies and text with 48-bit PPGTT addresses
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gen8.h"
#include "regs.h"

namespace fb::gen8 {

namespace {

constexpr uint32_t kMaxPos = 0x7fff, kMaxPitch = 0x7fff; // BR13 and BR22: signed 16 bits; aligned() adds up to 63 to x
constexpr uint32_t kMonoDwords = 248;                    // of immediate data, the length field has 8 bits

uint32_t depth(uint32_t bytes) { return (bytes == 4 ? 3u : bytes == 2 ? 1u : 0u) << 24; }
uint32_t rgba(uint32_t bytes) { return bytes == 4 ? reg::kBltWriteRgba : 0u; }

struct Surf {
    uint64_t off; // in the pool
    uint32_t pitch, x, y;
};

uint64_t extent(const Surf& s, uint32_t w, uint32_t h, uint32_t bytes, uint64_t& at) {
    at = s.off + uint64_t{s.y} * s.pitch + uint64_t{s.x} * bytes;
    return uint64_t{h - 1} * s.pitch + uint64_t{w} * bytes;
}

bool rect_ok(const Device& d, const Surf& s, uint32_t w, uint32_t h, uint32_t bytes) {
    if (!w || !h || (bytes != 1 && bytes != 2 && bytes != 4) || s.off % bytes || s.pitch % 4 || s.pitch > kMaxPitch) return false;
    uint64_t at = 0;
    const uint64_t size = extent(s, w, h, bytes, at);
    return uint64_t{s.x} + w + 64 <= kMaxPos && uint64_t{s.y} + h <= kMaxPos && (uint64_t{s.x} + w) * bytes <= s.pitch &&
           pool_has(d, at, size);
}

void emit_addr(Engine& e, uint64_t va) {
    ring_emit(e, static_cast<uint32_t>(va));
    ring_emit(e, static_cast<uint32_t>(va >> 32) & 0xffff);
}

void emit_rect(Engine& e, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    ring_emit(e, y << 16 | x);
    ring_emit(e, (y + h) << 16 | (x + w));
}

uint64_t va(const Device& d, const Surf& s) { return d.pool + s.off; }

// Linear bases are 64-byte aligned (vol 2b XY_COLOR_BLT), the rest of the offset moves to x
Surf aligned(const Surf& s, uint32_t bytes) { return {s.off & ~uint64_t{63}, s.pitch, s.x + static_cast<uint32_t>(s.off & 63) / bytes, s.y}; }

bool fill(Device& d, const Surf& area, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    Engine& e = *d.bcs;
    if (!rect_ok(d, area, w, h, bytes) || !ring_begin(e, 7)) return false;
    const Surf s = aligned(area, bytes);
    ring_emit(e, reg::kXyColorBlt | rgba(bytes));
    ring_emit(e, depth(bytes) | reg::kRopPatCopy | s.pitch);
    emit_rect(e, s.x, s.y, w, h);
    emit_addr(e, va(d, s));
    ring_emit(e, pixel);
    return request_end(e);
}

// The engine picks the direction itself when both have the same base (vol 2b XY_SRC_COPY_BLT).
bool copy(Device& d, const Surf& dst, const Surf& src, uint32_t w, uint32_t h, uint32_t bytes) {
    Engine& e = *d.bcs;
    if (!rect_ok(d, dst, w, h, bytes) || !rect_ok(d, src, w, h, bytes)) return false;
    uint64_t a = 0, b = 0;
    const uint64_t na = extent(dst, w, h, bytes, a), nb = extent(src, w, h, bytes, b);
    const Surf to = aligned(dst, bytes), from = aligned(src, bytes);
    if (a < b + nb && b < a + na && (to.off != from.off || to.pitch != from.pitch)) return false;
    if (!ring_begin(e, 10)) return false;
    ring_emit(e, reg::kXySrcCopyBlt | rgba(bytes));
    ring_emit(e, depth(bytes) | reg::kRopSrcCopy | to.pitch);
    emit_rect(e, to.x, to.y, w, h);
    emit_addr(e, va(d, to));
    ring_emit(e, from.y << 16 | from.x);
    ring_emit(e, from.pitch);
    emit_addr(e, va(d, from));
    return request_end(e);
}

// The bitmap travels in the command, its rows padded to 16 bits; tall ones take several commands.
bool mono(Device& d, const Surf& area, uint32_t w, uint32_t h, uint32_t fg, uint32_t bg, const uint8_t* bits, size_t len) {
    Engine& e = *d.bcs;
    const uint32_t row = (w + 7) / 8, padded = (row + 1) & ~1u;
    if (!bits || !rect_ok(d, area, w, h, 4) || uint64_t{row} * h > len || padded > kMonoDwords * 4) return false;
    const Surf s = aligned(area, 4);
    const uint32_t most = kMonoDwords * 4 / padded;
    for (uint32_t at = 0, n; at < h; at += n, bits += size_t{n} * row) {
        n = h - at < most ? h - at : most;
        const uint32_t dwords = (n * padded + 7) / 8 * 2; // an even number of them
        if (!ring_begin(e, 8 + dwords)) return false;
        ring_emit(e, (reg::kXyMonoSrcCopyImm + dwords) | reg::kBltWriteRgba);
        ring_emit(e, depth(4) | reg::kRopSrcCopy | s.pitch);
        emit_rect(e, s.x, s.y + at, w, n);
        emit_addr(e, va(d, s));
        ring_emit(e, bg);
        ring_emit(e, fg);
        for (uint32_t i = 0; i < dwords; ++i) {
            uint32_t v = 0;
            for (uint32_t k = 0; k < 4; ++k) {
                const uint32_t y0 = (i * 4 + k) / padded, x0 = (i * 4 + k) % padded;
                if (y0 < n && x0 < row) v |= uint32_t{bits[y0 * row + x0]} << 8 * k;
            }
            ring_emit(e, v);
        }
        if (!request_end(e)) return false;
    }
    return true;
}

bool fill_rect_hook(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    return fill(dev(self), {off, pitch_px * 4, x, y}, w, h, 4, rgb & 0xffffffu);
}

bool blit_2d_hook(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy,
                  uint32_t w, uint32_t h) {
    Device& d = dev(self);
    if (copy(d, {dst, pitch_px * 4, dx, dy}, {src, pitch_px * 4, sx, sy}, w, h, 4)) return true;
    (void)engine_idle(*d.bcs); // the CPU does it instead
    return false;
}

bool fill_area_hook(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    return fill(dev(self), {a.off, a.pitch, a.x, a.y}, w, h, bytes, pixel);
}

bool copy_area_hook(FbDev* self, const Area& to, const Area& from, uint32_t w, uint32_t h, uint32_t bytes) {
    return copy(dev(self), {to.off, to.pitch, to.x, to.y}, {from.off, from.pitch, from.x, from.y}, w, h, bytes);
}

bool mono_hook(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg, uint32_t bg,
               const uint8_t* bits, size_t len) {
    return mono(dev(self), {off, pitch_px * 4, x, y}, w, h, fg, bg, bits, len);
}

} // namespace

bool blt_init(Device& d) {
    auto* e = gpu::make<Engine>();
    if (!e) return d.fail("blt: out of memory");
    e->name = "bcs", e->cls = EngineClass::kCopy, e->base = reg::kBcsBase;
    e->reset = d.icl() ? reg::kGdrstBltIcl : reg::kGdrstBlt;
    d.bcs = e;
    if (!engine_start(d, *e)) return false;
    d.hw_fill_rect = fill_rect_hook;
    d.hw_blit_2d = blit_2d_hook;
    d.hw_blit_mono1bpp = mono_hook;
    d.hw_fill_area = fill_area_hook;
    d.hw_copy_area = copy_area_hook;
    return true;
}

} // namespace fb::gen8
