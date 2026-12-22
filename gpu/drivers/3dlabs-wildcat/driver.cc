// 3Dlabs Wildcat II display: DDC, mode setting, LUT, cursor and the placement of the second screen
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "wildcat.h"
#include "drivers/3dlabs-wildcat/mmio.h"
#include "drivers/common/edid.h"

namespace fb::wildcat {

namespace {

constexpr uint32_t kCursorSize = 32;
constexpr uint32_t kCursorShape = 0xff050000; // 2 planes (AND, XOR), 32x32
constexpr uint32_t kCursorHide = 0x80000000;

// DDC of head 0 on BAR1+0x31b0, line set 0: SDA out bit 0, SCL out bit 1, SDA in bit 2; 1 releases a line. SCL is
// not readable. 0x33 releases all four lines (miniport 0x106a7).
void ddc_set(void* ctx, bool sda, bool scl) {
    const auto regs = reinterpret_cast<uintptr_t>(ctx);
    const uint32_t v = r32(regs, kDdc0) & ~3u;
    w32(regs, kDdc0, v | (sda ? 1u : 0u) | (scl ? 2u : 0u));
}
bool ddc_get_sda(void* ctx) { return r32(reinterpret_cast<uintptr_t>(ctx), kDdc0) & 4u; }
constexpr i2c::BitBangOps kDdcOps = {ddc_set, ddc_get_sda, nullptr};

void read_edid(Dev& d) {
    i2c::BitBang ddc;
    edid_ddc_init(ddc, &kDdcOps, reinterpret_cast<void*>(d.regs), "wildcat DDC");
    gpu::Vec<uint8_t> raw;
    if (edid_read_all(ddc.ad, raw) && modes::edid_parse(raw.data(), raw.size(), d.edid)) {
        d.base.edid_data = d.edid.raw.data();
        d.base.edid_len = d.edid.raw.size();
    }
    w32(d.regs, kDdc0, (r32(d.regs, kDdc0) & ~0x33u) | 0x33u);
}

// wcgdd mode filter 0x61dde (pixel clock range, line time), and the frame buffer: screens A, B and depth/stencil in
// the aperture, at most 64 screen tiles (32 px per unit with 128 planes, 40 with 96; 16 lines; 8 KiB) per row
bool layout_fits(const Dev& d, uint32_t w, uint32_t h) {
    const uint64_t fb = d.hw.cfg.memfill ? d.hw.cfg.memfill : d.vram_size;
    const uint64_t b = layout_window(w, h);
    const uint32_t uh = d.hw.cfg.heads > 1 ? d.hw.cfg.heads : 1;
    const uint32_t row = ((w + uh - 1) / uh + tile_px(d.hw) - 1) / tile_px(d.hw);
    const uint64_t tiles = uint64_t{(h + 15) / 16} * row * uh;
    return row <= 64 && 3 * b <= (fb < d.vram_size ? fb : d.vram_size) && tiles * 0x2000 <= fb;
}

Mode to_mode(const modes::ModeTiming& t) {
    return {t.hdisplay, t.hsync_start, t.hsync_end, t.htotal, t.vdisplay, t.vsync_start, t.vsync_end, t.vtotal, t.clock,
            (t.flags & modes::kModePHSync) != 0, (t.flags & modes::kModePVSync) != 0};
}

uint32_t max_clock(const Dev& d) {
    const uint8_t b2f = d.hw.cfg.blk[0x2f];
    return b2f ? (b2f + 100u) * 1000u : 400000u;
}

void set_lut(Dev& d) {
    uint16_t ramp[256];
    for (uint32_t i = 0; i < 256; ++i) ramp[i] = static_cast<uint16_t>(i << 8 | i);
    display_lut(d.hw, ramp, ramp, ramp);
}

bool set_mode(FbDev* self, uint32_t w, uint32_t h, uint32_t depth) {
    Dev& d = dev_of(self);
    modes::ModeTiming t;
    // placed buffers live in the windows of this layout
    if ((d.placed_b || d.placed_z) && (w != d.layout.width || h != d.layout.height)) return false;
    if (depth != 32 || !modes::mode_pick(d.edid.valid ? &d.edid : nullptr, w, h, max_clock(d), t) || !mode_ok(d, t))
        return false;
    if (d.ucode && !wait_idle(d)) return false;
    if (!display_mode(d.hw, to_mode(t))) {
        note(d, "no pixel clock for the mode, kHz", t.clock);
        return false;
    }
    d.layout = Layout{};
    d.layout.base = static_cast<uint32_t>(d.vram_bus), d.layout.width = w, d.layout.height = h, d.layout.cpp = 4;
    display_layout(d.hw, d.layout);
    d.layout.accum = heap_accum(d.hw, w, h);
    d.window = layout_window(w, h);
    // the engine's window and the clear of the frame buffer memory follow the layout (wcgdd 0x3949a)
    if (d.ucode && !engine_surface(d, w, h)) {
        note(d, "2D surface setup failed, acceleration off");
        d.ucode = false;
    }
    set_lut(d);
    d.fw_running = false;
    // the select planes after a mode set are unknown
    d.displayed = d.ucode ? -1 : 0;
    if (d.ucode && (!select_screen(d, 0) || !wait_idle(d))) d.ucode = false;
    FbDev& b = d.base;
    b.width = w, b.height = h, b.pitch = d.layout.pitch * 4;
    // the display reads the bytes B, G, R, X on every host; 2D colours come as 0x00RRGGBB
    (void)b.set_depth(32);
    (void)b.set_format(abi::Fmt2d::kXrgb8888);
    b.fb_bytes = size_t{b.pitch} * h;
    // the aperture: BOs are placed by bo_place only
    b.vram_bytes = d.vram_size;
    for (uint32_t y = 0; !d.ucode && y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) reinterpret_cast<volatile uint32_t*>(d.vram + size_t{y} * b.pitch)[x] = 0;
    if (d.ucode) cpu_refresh(d);
    if (d.cursor_shown) {
        unit_select(d.hw, unit(0));
        w32(d.regs, kCursorPos, kCursorHide);
        unit_select(d.hw, kUnitAll);
        d.cursor_shown = false;
    }
    init_2d(d);
    init_3d(d);
    return true;
}

// ARGB to the AND and XOR planes: transparent below half alpha, else black or white by luminance. The 32x32 window
// holds the hot spot.
bool cursor_set(FbDev* self, const uint32_t* argb, uint32_t hot_x, uint32_t hot_y) {
    Dev& d = dev_of(self);
    if (!argb || hot_x >= 64 || hot_y >= 64) return false;
    const uint32_t ox = hot_x < kCursorSize ? 0 : hot_x - kCursorSize + 1, oy = hot_y < kCursorSize ? 0 : hot_y - kCursorSize + 1;
    uint32_t andp[kCursorSize], xorp[kCursorSize];
    for (uint32_t y = 0; y < kCursorSize; ++y) {
        andp[y] = ~0u, xorp[y] = 0;
        for (uint32_t x = 0; x < kCursorSize; ++x) {
            const uint32_t p = argb[(oy + y) * 64 + ox + x], bit = 0x80000000u >> x;
            if ((p >> 24) < 0x80) continue;
            andp[y] &= ~bit;
            if (((p >> 16) & 0xff) * 77 + ((p >> 8) & 0xff) * 150 + (p & 0xff) * 29 >= 0x8000) xorp[y] |= bit;
        }
    }
    // the image under the broadcast select; the XVR-500 shows byte k of a row word at pixels 8k..8k+7, MSB first
    w32(d.regs, kCursorMode, kCursorShape | (hot_y - oy) << 8 | (hot_x - ox));
    for (uint32_t y = 0; y < kCursorSize; ++y) w32(d.regs, kCursorData, __builtin_bswap32(andp[y]));
    for (uint32_t y = 0; y < kCursorSize; ++y) w32(d.regs, kCursorData, __builtin_bswap32(xorp[y]));
    w32(d.regs, kCursorMode, kCursorShape | (hot_y - oy) << 8 | (hot_x - ox));
    return true;
}

// 0x80b0 is the position of the hot spot, under the select of head 0
bool cursor_move(FbDev* self, int32_t x, int32_t y, bool visible) {
    Dev& d = dev_of(self);
    const bool on = visible && x >= 0 && y >= 0 && x < 0x8000 && y < 0x8000;
    unit_select(d.hw, unit(0));
    w32(d.regs, kCursorPos, on ? static_cast<uint32_t>(y) << 16 | static_cast<uint32_t>(x) : kCursorHide);
    unit_select(d.hw, kUnitAll);
    d.cursor_shown = on, d.cursor_x = x, d.cursor_y = y;
    return true;
}

// Screen B for a colour buffer of the screen's size and pitch, the depth window for such a depth buffer when 3D draws
// to it; one of each at a time. Everything else goes to system memory.
bool bo_place(FbDev* self, const BoPlace& q, uint64_t& off) {
    Dev& d = dev_of(self);
    const bool screen = d.window && !q.color && q.width == d.layout.width && q.height == d.layout.height &&
                        q.pitch == d.layout.pitch * 4 && q.bytes <= d.window && 3 * uint64_t{d.window} <= d.vram_size;
    if (screen && q.kind == BoKind::kColor && d.ucode && !d.placed_b) return off = d.window, d.placed_b = true;
    if (screen && q.kind == BoKind::kDepth && d.base.draw_tris && !d.placed_z) return off = 2 * uint64_t{d.window}, d.placed_z = true;
    return false;
}

void bo_unplace(FbDev* self, uint64_t off, uint64_t) {
    Dev& d = dev_of(self);
    if (off == d.window) d.placed_b = false;
    if (off == 2 * uint64_t{d.window}) d.placed_z = false;
}

void status(FbDev* self, gpu::Vec<char>& out) {
    const Dev& d = dev_of(self);
    auto s = [&](const char* t) {
        while (*t) (void)out.push(*t++);
    };
    auto u = [&](uint32_t v) {
        char b[12];
        uint32_t n = 0;
        do b[n++] = static_cast<char>('0' + v % 10);
        while (v /= 10);
        while (n) (void)out.push(b[--n]);
    };
    s(" units="), u(d.hw.cfg.units), s(" fb_mib="), u(d.hw.cfg.memfill >> 20), s(" tex_mib="), u(d.hw.cfg.memsize >> 20);
    s(" planes="), u(d.hw.fb96 ? 96 : 128), s(" ucode="), u(d.ucode ? d.ucode_words : 0), s(" shown="), u(d.displayed < 0 ? 9 : static_cast<uint32_t>(d.displayed));
    s(" fills="), u(d.fills), s(" copies="), u(d.copies), s(" monos="), u(d.monos), s(" flips="), u(d.flips), s(" tris="), u(d.tris), s(" clears="), u(d.clears);
    s(" timeouts="), u(d.timeouts);
}

} // namespace

bool mode_ok(Dev& d, const modes::ModeTiming& t) {
    const uint8_t* b = d.hw.cfg.blk;
    const uint32_t pclk = khz_to_mhz16(t.clock), units = units_per_head(d.hw);
    if ((t.flags & modes::kModeInterlace) || (t.hdisplay & 1) || !t.hdisplay || !t.vdisplay) return false;
    if (b[0x2f] && (pclk < uint32_t{b[0x2e]} << 16 || pclk > (uint32_t{b[0x2f]} + 100) << 16)) return false;
    if (b[0x12] && t.htotal / 2u <= static_cast<uint32_t>((uint64_t{pclk} * 0x4c) >> 16) / b[0x12] + units * 160) return false;
    return pclk_ok(d.hw, pclk) && layout_pitch(t.hdisplay) <= 4096 && layout_fits(d, t.hdisplay, t.vdisplay);
}

void init_display(Dev& d) {
    FbDev& b = d.base;
    b.hw_present = true;
    b.hw_cursor = true;
    b.pixels = reinterpret_cast<volatile uint32_t*>(d.vram);
    b.depths = kDepth32;
    b.hw_set_mode = set_mode;
    b.hw_cursor_set = cursor_set;
    b.hw_cursor_move = cursor_move;
    b.hw_status = status;
    b.hw_bo_place = bo_place;
    b.hw_bo_unplace = bo_unplace;
    init_2d(d);
    init_3d(d);
}

// EDID's preferred mode, else the firmware's, else 1280x1024 (the Linux driver's default without DDC)
bool start_display(Dev& d) {
    read_edid(d);
    uint32_t w = 1280, h = 1024;
    modes::ModeTiming t;
    if (d.edid.valid && modes::mode_preferred(d.edid, max_clock(d), t) && mode_ok(d, t)) {
        w = t.hdisplay, h = t.vdisplay;
    } else if (d.fw_running) {
        unit_select(d.hw, unit(0));
        const uint32_t fw_w = (r32(d.regs, 0x80f8) & 0xffff) * 2, fw_h = (r32(d.regs, 0x8118) & 0xffff) / 2;
        unit_select(d.hw, kUnitAll);
        if (fw_w && fw_h) w = fw_w, h = fw_h;
    }
    return set_mode(&d.base, w, h, 32) || set_mode(&d.base, 1024, 768, 32) || set_mode(&d.base, 640, 480, 32);
}

} // namespace fb::wildcat
