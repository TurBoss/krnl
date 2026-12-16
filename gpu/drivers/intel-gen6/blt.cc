// Intel Gen6 to Gen7.5 blitter: fills, copies, text and pixel reads
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "gen6.h"
#include "regs.h"
#include "core/mem.h"

namespace fb::gen6 {

namespace {

constexpr uint32_t kMaxPos = 0x7fff, kMaxPitch = 0x7fff;

uint32_t depth(uint32_t bytes) { return (bytes == 4 ? 3u : bytes == 2 ? 1u : 0u) << 24; }
uint32_t rgba(uint32_t bytes) { return bytes == 4 ? reg::kBltRgba : 0u; }

struct Surf {
    uint64_t off; // in the pool
    uint32_t pitch, x, y;
};

uint64_t first_byte(const Surf& s, uint32_t bytes) { return s.off + uint64_t{s.y} * s.pitch + uint64_t{s.x} * bytes; }
uint64_t end_byte(const Surf& s, uint32_t w, uint32_t h, uint32_t bytes) {
    return first_byte(s, bytes) + uint64_t{h - 1} * s.pitch + uint64_t{w} * bytes;
}

bool rect_ok(const Device& d, const Surf& s, uint32_t w, uint32_t h, uint32_t bytes) {
    return w && h && (bytes == 1 || bytes == 2 || bytes == 4) && !(s.off % bytes) && !(s.pitch & 3) && s.pitch <= kMaxPitch &&
           uint64_t{s.x} + w <= kMaxPos && uint64_t{s.y} + h <= kMaxPos && (uint64_t{s.x} + w) * bytes <= s.pitch &&
           end_byte(s, w, h, bytes) <= d.vram_bytes;
}

void emit_rect(Engine& e, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    ring_emit(e, y << 16 | x);
    ring_emit(e, (y + h) << 16 | (x + w));
}

bool fill(Device& d, const Surf& s, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    if (!rect_ok(d, s, w, h, bytes) || !ring_begin(*d.bcs, 6)) return false;
    ring_emit(*d.bcs, reg::kXyColorBlt | rgba(bytes));
    ring_emit(*d.bcs, depth(bytes) | reg::kRopColorCopy | s.pitch);
    emit_rect(*d.bcs, s.x, s.y, w, h);
    ring_emit(*d.bcs, d.pool + static_cast<uint32_t>(s.off));
    ring_emit(*d.bcs, pixel);
    ring_submit(*d.bcs);
    return true;
}

bool emit_copy(Device& d, uint32_t dst, const Surf& to, const Surf& from, uint32_t w, uint32_t h, uint32_t bytes) {
    if (!ring_begin(*d.bcs, 8)) return false;
    ring_emit(*d.bcs, reg::kXySrcCopyBlt | rgba(bytes));
    ring_emit(*d.bcs, depth(bytes) | reg::kRopSrcCopy | to.pitch);
    emit_rect(*d.bcs, to.x, to.y, w, h);
    ring_emit(*d.bcs, dst);
    ring_emit(*d.bcs, from.y << 16 | from.x);
    ring_emit(*d.bcs, from.pitch);
    ring_emit(*d.bcs, d.pool + static_cast<uint32_t>(from.off));
    ring_submit(*d.bcs);
    return true;
}

bool copy(Device& d, const Surf& to, const Surf& from, uint32_t w, uint32_t h, uint32_t bytes) {
    if (!rect_ok(d, to, w, h, bytes) || !rect_ok(d, from, w, h, bytes)) return false;
    const bool overlap = first_byte(to, bytes) < end_byte(from, w, h, bytes) && first_byte(from, bytes) < end_byte(to, w, h, bytes);
    // The engine picks the direction from the coordinates, which only tell within one surface.
    // SNB PRM vol. 1 part 5, 1.7.1: overlapping rows must not share a cache line.
    if (overlap && d.snb() && (to.pitch & 63)) return false;
    if (overlap && !(d.overlap && to.off == from.off && to.pitch == from.pitch)) return false;
    return emit_copy(d, d.pool + static_cast<uint32_t>(to.off), to, from, w, h, bytes);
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

// The bitmap travels in the command, its rows padded to 16 bits. The length field has 8 bits: tall ones take several.
bool mono_hook(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg, uint32_t bg,
               const uint8_t* bits, size_t len) {
    Device& d = dev(self);
    // Longer immediate payloads corrupt terminal glyphs on Sandy Bridge GT2.
    // Split at whole rows and fall back if a single row exceeds the limit.
    const uint32_t maxDwords = d.snb() ? 16 : 248;
    const Surf s{off, pitch_px * 4, x, y};
    const uint32_t row = (w + 7) / 8, padded = (row + 1) & ~1u;
    if (!bits || !rect_ok(d, s, w, h, 4) || uint64_t{row} * h > len || padded > maxDwords * 4) return false;
    const uint32_t rows = maxDwords * 4 / padded;
    for (uint32_t at = 0, n; at < h; at += n, bits += size_t{n} * row) {
        n = h - at < rows ? h - at : rows;
        const uint32_t bytes = n * padded, dwords = (bytes + 7) / 8 * 2;
        if (!ring_begin(*d.bcs, 7 + dwords)) return false;
        ring_emit(*d.bcs, (reg::kXyMonoSrcCopyImm + dwords) | reg::kBltRgba);
        ring_emit(*d.bcs, depth(4) | reg::kRopSrcCopy | s.pitch);
        emit_rect(*d.bcs, x, y + at, w, n);
        ring_emit(*d.bcs, d.pool + off);
        ring_emit(*d.bcs, bg);
        ring_emit(*d.bcs, fg);
        for (uint32_t i = 0; i < dwords; ++i) {
            uint32_t v = 0;
            for (uint32_t b = 0; b < 4; ++b) {
                const uint32_t y0 = (i * 4 + b) / padded, x0 = (i * 4 + b) % padded;
                if (y0 < n && x0 < row) v |= uint32_t{bits[y0 * row + x0]} << 8 * b;
            }
            ring_emit(*d.bcs, v);
        }
        ring_submit(*d.bcs);
    }
    return true;
}

// Reads through the aperture are uncached, so the blitter copies to cached memory first.
bool read_rect_hook(FbDev* self, uint32_t vram_off, uint32_t level_off, uint32_t pitch, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                    uint32_t* dst) {
    constexpr uint32_t kReadbackBytes = 1u << 20, kMinTexels = 64;
    Device& d = dev(self);
    const Surf s{uint64_t{vram_off} + level_off, pitch, x, y};
    const uint32_t row = (w * 4 + 63) & ~63u;
    if (!rect_ok(d, s, w, h, 4) || row > kMaxPitch || uint64_t{w} * h < kMinTexels) return false;
    if (!d.readback && !sysmem_alloc(d, d.readback, kReadbackBytes)) return false;
    const auto rows = static_cast<uint32_t>(d.readback.size) / row;
    for (uint32_t at = 0, n; at < h; at += n) {
        n = h - at < rows ? h - at : rows;
        Surf from = s;
        from.y += at;
        if (!emit_copy(d, static_cast<uint32_t>(d.readback.gtt), {0, row, 0, 0}, from, w, n, 4) || !engine_idle(*d.bcs)) return false;
        for (uint32_t i = 0; i < n; ++i, dst += w) __builtin_memcpy(dst, d.readback.cpu + size_t{i} * row, size_t{w} * 4);
    }
    return true;
}

void wait_idle_hook(FbDev* self) { (void)engine_idle(*dev(self).bcs); }

// --- Self-test in the last pages of the pool; the CPU checks every byte ---

constexpr uint32_t kTestPitch = 256, kTestRows = 24, kTestBytes = kTestPitch * kTestRows;

void pattern(volatile uint8_t* p) {
    for (uint32_t i = 0; i < kTestBytes; ++i) p[i] = static_cast<uint8_t>(i * 7 + i / kTestPitch * 13);
    wmb();
}

// Copies at odd positions, within one surface from (ax, ay) to (bx, by), or from one to the next.
bool copy_test(Device& d, uint64_t off, uint32_t bytes, bool same, uint32_t ax, uint32_t ay, uint32_t bx, uint32_t by) {
    constexpr uint32_t kW = 21, kH = 13;
    volatile uint8_t* p = d.aperture + off;
    const uint64_t to = same ? off : off + kTestBytes;
    uint8_t before[kTestBytes];
    pattern(p);
    if (!same) pattern(p + kTestBytes);
    for (uint32_t i = 0; i < kTestBytes; ++i) before[i] = p[i];
    if (!copy(d, {to, kTestPitch, bx, by}, {off, kTestPitch, ax, ay}, kW, kH, bytes) || !engine_idle(*d.bcs)) return false;
    p = d.aperture + to;
    for (uint32_t y = 0; y < kTestRows; ++y)
        for (uint32_t i = 0; i < kTestPitch; ++i) {
            const uint32_t x = i / bytes;
            const bool in = x >= bx && x < bx + kW && y >= by && y < by + kH;
            const uint32_t from = in ? (y - by + ay) * kTestPitch + (x - bx + ax) * bytes + i % bytes : y * kTestPitch + i;
            if (p[y * kTestPitch + i] != before[from]) return false;
        }
    return true;
}

bool fill_test(Device& d, uint64_t off, uint32_t bytes) {
    constexpr uint32_t kPixel = 0x5aa5c3e1;
    volatile uint8_t* p = d.aperture + off;
    for (uint32_t i = 0; i < kTestBytes; ++i) p[i] = 0x11;
    if (!fill(d, {off, kTestPitch, 3, 2}, 37, 7, bytes, kPixel) || !engine_idle(*d.bcs)) return false;
    for (uint32_t y = 0; y < kTestRows; ++y)
        for (uint32_t i = 0; i < kTestPitch; ++i) {
            const uint32_t x = i / bytes;
            const bool in = x >= 3 && x < 40 && y >= 2 && y < 9;
            if (p[y * kTestPitch + i] != (in ? static_cast<uint8_t>(kPixel >> 8 * (i % bytes)) : 0x11)) return false;
        }
    return true;
}

bool mono_test(Device& d, uint32_t off) {
    constexpr uint32_t kH = 16, kFg = 0x123456, kBg = 0xabcdef;
    static constexpr uint8_t kWidths[] = {5, 13, 24, 56};
    for (const uint32_t w : kWidths) {
        uint8_t bits[7 * kH];
        const uint32_t row = (w + 7) / 8;
        for (uint32_t i = 0; i < sizeof(bits); ++i) bits[i] = static_cast<uint8_t>(i * 37 + 0x81);
        if (!mono_hook(&d, off, kTestPitch / 4, 5, 3, w, kH, kFg, kBg, bits, row * kH) || !engine_idle(*d.bcs)) return false;
        auto* p = reinterpret_cast<volatile uint32_t*>(d.aperture + off);
        for (uint32_t y = 0; y < kH; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                const bool set = bits[y * row + x / 8] >> (7 - x % 8) & 1;
                if ((abi::le32_to_cpu(p[(y + 3) * kTestPitch / 4 + x + 5]) & 0xffffff) != (set ? kFg : kBg)) return false;
            }
    }
    return true;
}

bool overlap_test(Device& d, uint64_t off) {
    static constexpr struct { uint8_t ax, ay, bx, by; } kMoves[] = {
        {4, 4, 9, 4}, {9, 4, 4, 4}, {4, 2, 4, 7}, {4, 7, 4, 2}, {4, 2, 9, 7}, {9, 7, 4, 2}, {9, 2, 4, 7}, {4, 7, 9, 2}};
    d.overlap = true;
    for (const auto& m : kMoves)
        for (uint32_t bytes = 1; bytes <= 4; bytes *= 2) {
            if (copy_test(d, off, bytes, true, m.ax, m.ay, m.bx, m.by)) continue;
            d.log("blt: overlapping copies need the CPU, bytes per pixel ", bytes);
            return false;
        }
    return true;
}

} // namespace

bool blt_init(Device& d) {
    if (d.vram_bytes < d.fb_bytes + 4 * kTestBytes + kPage) return d.fail("blt: no self-test space");
    auto* e = gpu::make<Engine>();
    if (!e) return d.fail("blt: out of memory");
    d.bcs = e;
    e->name = "bcs", e->base = reg::kBcsBase, e->reset = 1u << 3;
    e->hws_pga = d.gen7() ? reg::kBcsHwsPgaGen7 : reg::kBcsBase + reg::kHwsPgaGen6;
    if (!engine_start(d, *e)) return false;
    const uint64_t off = (d.vram_bytes - 4 * kTestBytes) & ~uint64_t{kPage - 1};
    for (uint32_t bytes = 1; bytes <= 4; bytes *= 2) {
        if (fill_test(d, off, bytes) && copy_test(d, off, bytes, false, 1, 2, 5, 3)) continue;
        d.log("blt: wrong pixels, bytes per pixel ", bytes);
        d.bcs->ok = false;
        return d.fail("blt: self-test failed");
    }
    d.overlap = overlap_test(d, off);
    if (!d.bcs->ok) return d.fail("blt: engine lost in the self-test");

    d.hw_2d_accel = true;
    d.hw_fill_rect = fill_rect_hook;
    d.hw_blit_2d = blit_2d_hook;
    d.hw_fill_area = fill_area_hook;
    d.hw_copy_area = copy_area_hook;
    d.hw_read_rect = read_rect_hook;
    d.hw_wait_idle = wait_idle_hook;
    if (mono_test(d, static_cast<uint32_t>(off))) d.hw_blit_mono1bpp = mono_hook;
    else d.log("blt: text needs the CPU");
    return d.bcs->ok;
}

} // namespace fb::gen6
