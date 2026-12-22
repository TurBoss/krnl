// 3Dlabs Wildcat II command FIFO, GA microcode, screen select planes and the 2D hooks
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The FIFO is written through the 1 KiB window at BAR1+0x1000 with the free count from 0x3014 (wcgdd 0x38404). The
// microcode comes from the vendor image wcgga2.img (TCAT) and is loaded with the 0xa0 packet of wcgdd 0x5e6a2.

#include "wildcat.h"
#include "drivers/3dlabs-wildcat/mmio.h"
#include "abi/endian.h"

namespace fb::wildcat {

namespace {

// 2D context of wcgdd (0x3bc74): the 2D bracket opened, COPY, all planes, 2D defaults
constexpr uint32_t k2dClose[] = {0x00400002, 0x5a000001, 0x5b000001};
constexpr uint32_t k2dOpen[] = {0x00400002, 0x5b000002, 0x5a000000};
constexpr uint32_t kCtx2d[] = {
    0x0040000e, 0x54ff01ff, 0x61000001, 0x00000000, 0x6301c280, 0x00000000, 0x00000000, 0x00330000,
    0xffffffff, 0x00000000, 0x64000303, 0x00000000, 0x00000000, 0x00030000, 0x02000104,
};
constexpr uint32_t kCtx2dG4_9 = 0x02000104;

// pipeline sync (0x383b8): a 1x1 read at (0, 0) collected, then fg = 0
constexpr uint32_t kSyncRead[] = {0x00400007, 0x41001000, 0x00000000, 0x00010001, kSkip4, kSkip4, kSkip4, kSkip4};
constexpr uint32_t kSyncFg[] = {0x00400002, kFg, 0x00000000};

// GA init blocks of wcgdd 0x5e5e8 for Wildcat II (0x6ebb0, 0x6ec88)
constexpr uint32_t kGaInit[] = {
    0x1140001a, 0x00000000, 0x00000000, 0x00000027, 0x00000000, 0x00000088, 0x00000000, 0x42000000, 0xf0000000,
    0x42000000, 0x60000000, 0x40000000, 0x60000000, 0x00000016, 0x00000000, 0x80009800, 0x7f000000, 0x00000013,
    0x00000000, 0x00003f00, 0x00000000, 0x000000d9, 0x00000000, 0x00000f80, 0x00000000, 0xffc00000, 0xc4000000,
};

// sin/cos of k * 7.5 degrees for the GA (address 0x1e80)
constexpr uint32_t kGaSinCos[] = {
    0x109e8018, 0x00000000, 0x3f800000, 0x3e05a8a8, 0x3f7dcf55, 0x3e8483ee, 0x3f7746ea, 0x3ec3ef15, 0x3f6c835e,
    0x3f000000, 0x3f5db3d7, 0x3f1bd7ca, 0x3f4b1934, 0x3f3504f3, 0x3f3504f3, 0x3f4b1934, 0x3f1bd7ca, 0x3f5db3d7,
    0x3f000000, 0x3f6c835e, 0x3ec3ef15, 0x3f7746ea, 0x3e8483ee, 0x3f7dcf55, 0x3e05a8a8,
};

template <size_t N> bool emit(Dev& d, const uint32_t (&w)[N]) { return fifo_write(d, w, N); }

// Polls until ok() or the timeout, without a delay between the first reads
template <typename F> bool poll(Dev& d, uint32_t timeout_us, F ok) {
    for (uint32_t i = 0; i < 64; ++i)
        if (ok()) return true;
    for (uint32_t waited = 0; waited < timeout_us; waited += 10) {
        udelay(d, 10);
        if (ok()) return true;
    }
    return ok();
}

bool fifo_room(Dev& d, uint32_t want) {
    if (d.fifo_free >= want) return true;
    uint32_t v = 0;
    if (!poll(d, kTimeoutUs, [&] { return ((v = r32(d.regs, kFifoStatus)) & 0x3ff) >= want; })) {
        ++d.timeouts;
        return false;
    }
    d.fifo_free = v & 0x3ff;
    return true;
}

constexpr uint32_t bgr(uint32_t rgb) { return (rgb & 0xff) << 16 | (rgb & 0xff00) | (rgb >> 16 & 0xff); }
constexpr uint32_t yx(uint32_t x, uint32_t y) { return y << 16 | x; }

// g4[9] for drawing into screen w and reading screen r: front and back are relative to the displayed screen (bit 24)
uint32_t buffers(const Dev& d, uint32_t w, uint32_t r) {
    const uint32_t shown = d.displayed == 1 ? 1u : 0u;
    return 0x02000000u | shown << 24 | (w == shown ? 0x04u : 0x08u) | (r == shown ? 0x100u : 0x200u);
}

// The 2D context with the buffer select of g4_9
bool begin_2d(Dev& d, uint32_t g4_9) {
    if (!d.ucode || d.displayed < 0 || !end_3d(d)) return false;
    if (!d.open2d) {
        if (!context_2d(d, true)) return false;
        d.open2d = true, d.g4_9 = kCtx2dG4_9;
    }
    if (d.g4_9 == g4_9) return true;
    const uint32_t w[] = {kBlock | 2, kG4_9, g4_9};
    if (!emit(d, w)) return false;
    d.g4_9 = g4_9;
    return true;
}

// A rectangle of a surface at off with pitch_px, inside one screen
bool rect_at(const Dev& d, uint64_t off, uint32_t pitch_px, uint32_t& x, uint32_t& y, uint32_t w, uint32_t h, uint32_t& screen) {
    uint32_t x0 = 0, y0 = 0;
    if (!w || !h || !screen_at(d, off, pitch_px, screen, x0, y0)) return false;
    x += x0, y += y0;
    return x < d.layout.width && y < d.layout.height && w <= d.layout.width - x && h <= d.layout.height - y;
}

bool fill_rect(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    Dev& d = dev_of(self);
    uint32_t s = 0;
    if (!rect_at(d, off, pitch_px, x, y, w, h, s) || !begin_2d(d, buffers(d, s, s))) return false;
    const uint32_t p[] = {kBlock | 5, kFg, bgr(rgb), kFill, yx(x, y), yx(w, h)};
    ++d.fills;
    return emit(d, p);
}

bool blit_2d(FbDev* self, uint32_t dst_off, uint32_t src_off, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx,
             uint32_t sy, uint32_t w, uint32_t h) {
    Dev& d = dev_of(self);
    uint32_t ds = 0, ss = 0;
    if (!rect_at(d, dst_off, pitch_px, dx, dy, w, h, ds) || !rect_at(d, src_off, pitch_px, sx, sy, w, h, ss) ||
        !begin_2d(d, buffers(d, ds, ss)))
        return false;
    // reversed directions name the exclusive end of the destination and the last pixel of the source (wcgdd trace)
    uint32_t dir = 0, dst = yx(dx, dy), src = yx(sx, sy);
    if (ds == ss && dy > sy && dy < sy + h) dir = 0x0a, dst = yx(dx, dy + h), src = yx(sx, sy + h - 1);
    else if (ds == ss && dy == sy && dx > sx && dx < sx + w) dir = 0x05, dst = yx(dx + w, dy), src = yx(sx + w - 1, sy);
    const uint32_t p[] = {kBlock | 4, kCopy | dir, dst, yx(w, h), src};
    ++d.copies;
    return emit(d, p);
}

bool blit_mono(FbDev* self, uint32_t off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
               uint32_t fg, uint32_t bg, const uint8_t* bits, size_t len) {
    Dev& d = dev_of(self);
    uint32_t s = 0;
    const size_t row = (w + 7) / 8, bytes = row * h, words = (bytes + 3) / 4;
    if (len < bytes || words > 0xfffff || !rect_at(d, off, pitch_px, x, y, w, h, s) || !begin_2d(d, buffers(d, s, s)))
        return false;
    // glyph rows byte aligned, packed, the stream in little-endian words (wcgdd TextOut)
    const uint32_t p[] = {kBlock | 6, kFgBg, bgr(fg), bgr(bg), kMonoOpaque, yx(x, y), yx(w, h), kBlock | static_cast<uint32_t>(words)};
    if (!emit(d, p)) return false;
    uint32_t chunk[64];
    for (size_t i = 0; i < words;) {
        const size_t n = words - i < 64 ? words - i : 64;
        for (size_t k = 0; k < n; ++k) {
            uint8_t b[4] = {};
            for (size_t j = 0; j < 4 && (i + k) * 4 + j < bytes; ++j) b[j] = bits[(i + k) * 4 + j];
            chunk[k] = abi::rd_le32(b);
        }
        if (!fifo_write(d, chunk, static_cast<uint32_t>(n))) return false;
        i += n;
    }
    ++d.monos;
    return true;
}

bool set_scanout(FbDev* self, uint32_t off, bool) {
    Dev& d = dev_of(self);
    if (off % d.window || off / d.window > 1) return false;
    return select_screen(d, static_cast<int32_t>(off / d.window));
}

void wait_idle_hook(FbDev* self) {
    Dev& d = dev_of(self);
    if (!d.ucode || !wait_idle(d)) return;
    cpu_refresh(d);
}

void flush(FbDev*) {}

bool sync_read_hook(FbDev* self, uint64_t, uint32_t, uint32_t, uint32_t, uint32_t) {
    wait_idle_hook(self);
    return true;
}

} // namespace

// Words into the FIFO window in runs of at most the free count
bool fifo_write(Dev& d, const uint32_t* w, uint32_t n) {
    while (n) {
        const uint32_t k = n < 0x40 ? n : 0x40;
        if (!fifo_room(d, k)) return false;
        if ((d.fifo_pos & (kFifoWindow - 1)) + 4 * k >= kFifoWindow) d.fifo_pos &= ~(kFifoWindow - 1);
        for (uint32_t i = 0; i < k; ++i) w32_fast(d.regs, kFifo + (d.fifo_pos + 4 * i) % kFifoWindow, w[i]);
        wc_mb();
        d.fifo_pos = (d.fifo_pos + 4 * k) % kFifoWindow;
        d.fifo_free -= k;
        w += k;
        n -= k;
    }
    return true;
}

// FIFO drained (0x100 free), idle (bit 15) and the unit ready (0x4010 bit 2, read as a byte)
bool wait_idle(Dev& d, uint32_t timeout_us) {
    const bool ok = end_3d(d) && poll(d, timeout_us, [&] { return (r32(d.regs, kFifoStatus) & 0x3ff) == 0x100; }) &&
                    poll(d, timeout_us, [&] { return (r32(d.regs, kFifoStatus) & 0x8000) != 0; }) &&
                    poll(d, timeout_us, [&] { return (r8(d.regs, kStatus4010) & 4) != 0; });
    if (!ok) {
        ++d.timeouts;
        return false;
    }
    d.fifo_free = 0x100;
    return true;
}

// wcgdd 0x391a2: byte count to 0x3018, then 0x3014 >> 16 words at a time
bool fifo_read(Dev& d, uint32_t* dst, uint32_t n) {
    if (!wait_idle(d)) return false;
    w32(d.regs, kFifoReadback, n * 4);
    while (n) {
        uint32_t v = 0;
        if (!poll(d, kTimeoutUs, [&] { return ((v = r32(d.regs, kFifoStatus)) >> 16) != 0; })) {
            ++d.timeouts;
            return false;
        }
        for (uint32_t avail = (v >> 16) < n ? v >> 16 : n; avail; --avail, --n) *dst++ = r32(d.regs, kFifo);
    }
    return true;
}

// After rendering, the CPU reads of the aperture address read last return the old value: one read elsewhere refreshes
// it (XVR-500). The last page holds no window the CPU uses.
void cpu_refresh(Dev& d) {
    if (d.vram_size >= 4096) (void)*reinterpret_cast<volatile uint32_t*>(d.vram + d.vram_size - 4096);
}

// TCAT: 16 byte header {"TCAT", u32, u32, version << 8 | segments}, then segments {id, class, load address, n} with
// n 256 bit words each. The main segment (id 0) is resident; overlays are loaded per context.
bool ucode_load(Dev& d, const uint8_t* img, size_t len) {
    if (len < 32 || img[0] != 'T' || img[1] != 'C' || img[2] != 'A' || img[3] != 'T' || (abi::rd_le32(img + 12) >> 8) > 3)
        return false;
    if (!wait_idle(d)) return false;
    bool main = false;
    for (size_t p = 16; p + 16 <= len;) {
        const uint32_t id = abi::rd_le32(img + p), addr = abi::rd_le32(img + p + 8), n = abi::rd_le32(img + p + 12);
        if (n > (len - p - 16) / 32) return false;
        if (!id) {
            if (addr > 0xffff || n > 0xfff) return false;
            const uint32_t head = 0xa0000000u | addr << 12 | n;
            if (!fifo_write(d, &head, 1)) return false;
            uint32_t chunk[64];
            for (uint32_t i = 0; i < 8 * n; i += 64) {
                const uint32_t k = 8 * n - i < 64 ? 8 * n - i : 64;
                for (uint32_t j = 0; j < k; ++j) chunk[j] = abi::rd_le32(img + p + 16 + 4 * (i + j));
                if (!fifo_write(d, chunk, k)) return false;
            }
            d.ucode_words = n, main = true;
        }
        p += 16 + size_t{n} * 32;
    }
    return main && wait_idle(d) && emit(d, kGaInit) && emit(d, kGaSinCos) && wait_idle(d);
}

bool context_2d(Dev& d, bool reenter) {
    return (!reenter || emit(d, k2dClose)) && emit(d, k2dOpen) && emit(d, kCtx2d);
}

bool sync_read(Dev& d) {
    uint32_t v = 0;
    return emit(d, kSyncRead) && fifo_read(d, &v, 1) && emit(d, kSyncFg);
}

// wcgdd 0x5ffd8 after the microcode: the 2D context and a sync (0x3bc74)
bool engine_init(Dev& d) {
    // the Bobcat's W2K driver (0x94966) clears 0x31a0 and stalls 10 ms first
    if (d.hw.cls == Class::kBobcat) {
        w32(d.regs, kCtl31a0, 0);
        udelay(d, 10000);
    }
    unit_select(d.hw, unit(0));
    w32(d.regs, 0x8134, 0x80000000);
    unit_select(d.hw, 0x010f01fe);
    w32(d.regs, 0x8134, 0);
    unit_select(d.hw, kUnitAll);
    w32(d.regs, kCtl3188, 0x10);
    w32(d.regs, 0x8138, 0);
    w32(d.regs, 0x813c, 0);
    d.open2d = context_2d(d, false) && sync_read(d);
    d.g4_9 = kCtx2dG4_9;
    if (!d.open2d || !wait_idle(d)) return false;
    // before CPU access to the aperture wcgdd sets 0x3010 bit 0 once, after a read in the 2D context (SYNC-NOTES);
    // without it the XVR-500 returned stale pixels to repeated CPU reads of one address
    w32(d.regs, kCtl3010, 0x41);
    return true;
}

// The tail of the wcgdd mode set (0x3949a..0x395e7): unit 0 window opened, the FIFO clear block (all frame buffer
// memory filled with 0), the 2D context re-entered, a pipeline sync and the window of the w x h mode
bool engine_surface(Dev& d, uint32_t w, uint32_t h) {
    const uint32_t units = d.hw.cfg.units;
    // only the clear of one unit is traced
    if (units != 1) return false;
    const uint32_t clear[] = {
        0x0040000d, 0x61081000, 0x00000000, 0x00000000, 0x64000600, 0x00000018, (0x2000 / (units * 64)) << 16,
        0x54ff0101, kFill, 0x00000000, d.hw.cfg.memfill | 0x2000, 0x54ff01ff, 0x64000200, 0x02000104,
    };
    if (!d.open2d && !context_2d(d, true)) return false;
    unit_select(d.hw, unit(0));
    w32(d.regs, 0x8068, 0);
    w32(d.regs, 0x806c, 0xffffffff);
    bool ok = emit(d, clear);
    unit_select(d.hw, kUnitAll);
    ok = ok && context_2d(d, true) && sync_read(d);
    unit_select(d.hw, unit(0));
    w32(d.regs, 0x8068, 0);
    w32(d.regs, 0x806c, h << 16 | (w - 1));
    w32(d.regs, kDispWh, (h - 1) << 16 | (w - 1));
    unit_select(d.hw, kUnitAll);
    d.open2d = ok, d.g4_9 = kCtx2dG4_9;
    return ok;
}

// wcgdd 0x3608c flip packet: a control plane fill with mask 1 over the screen selects screen A (0) or B (1) per pixel.
// It takes effect in FIFO order with the drawing. The header words behind the 51000008 skip are sent as 0.
bool select_screen(Dev& d, int32_t screen) {
    if (d.displayed == screen) return true;
    if (!d.ucode) return screen == 0;
    if (!end_3d(d)) return false;
    const uint32_t w[] = {
        0x00400011, 0x51000008, 0, 0, 0, 0, 0, 0, 0, 0, 0x54ff00ff, 0x64000200, 0, 0x54ff0101,
        0x13010000u | static_cast<uint32_t>(screen) << 8, 0, d.layout.height << 16 | d.layout.width, 0x5b000003,
    };
    // the packet leaves the units and g4[9] of the 2D context changed
    const bool ok = emit(d, w);
    d.open2d = false;
    d.displayed = ok ? screen : -1;
    d.flips += ok;
    return ok;
}

bool screen_at(const Dev& d, uint64_t off, uint32_t pitch_px, uint32_t& screen, uint32_t& x, uint32_t& y) {
    if (!d.window || pitch_px != d.layout.pitch || off % 4) return false;
    const uint64_t s = off / d.window, rem = off % d.window, row = uint64_t{d.layout.pitch} * 4;
    if (s > 1 || rem >= row * d.layout.height) return false;
    screen = static_cast<uint32_t>(s), y = static_cast<uint32_t>(rem / row), x = static_cast<uint32_t>(rem % row / 4);
    return x < d.layout.width;
}

void init_2d(Dev& d) {
    FbDev& b = d.base;
    b.hw_wait_idle = wait_idle_hook;
    b.hw_flush = flush;
    b.hw_sync_read = sync_read_hook;
    b.hw_set_scanout = set_scanout;
    if (!d.ucode) return;
    b.hw_2d_accel = true;
    b.hw_fill_rect = fill_rect;
    b.hw_blit_2d = blit_2d;
    b.hw_blit_mono1bpp = blit_mono;
}

} // namespace fb::wildcat
