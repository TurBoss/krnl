// Ingenic JZ4780 LCD controller: timings, frame and cursor descriptors, flips, stall detection
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/ingenic-lcdc/lcdc.h"

#include "abi/endian.h"
#include "common/hwio.h"
#include "core/i2c.h"

namespace fb::ingenic {

IoHooks g_io;

namespace {

constexpr uint32_t kCfg = 0x00, kVsync = 0x04, kHsync = 0x08, kVat = 0x0c, kDah = 0x10, kDav = 0x14;
constexpr uint32_t kCtrl = 0x30, kState = 0x34, kDa0 = 0x40, kDa1 = 0x50, kRgbc = 0x90;
constexpr uint32_t kOsdc = 0x100, kOsdCtrl = 0x104, kIpur = 0x11c, kXyp0 = 0x120, kSize0 = 0x128;

// Manual 5.6.1. The vendor kernel of the CI20 sets kCfgRecover for this SoC as well (jz4780_fb.c:1060), Linux does not
constexpr uint32_t kCfgNewDescriptor = 1u << 28, kCfgRecover = 1u << 25;
constexpr uint32_t kCfgNoSpecial = 0xfu << 20; // PS, CLS, SPL and REV signals off
constexpr uint32_t kCfgHsyncLow = 1u << 11, kCfgVsyncLow = 1u << 8, kCfg24Bit = 1u << 6;
// 5.6.2, 5.6.3
constexpr uint32_t kCtrlBurst64 = 4u << 28, kCtrlUnderrunProtect = 1u << 26, kCtrlDisable = 1u << 4, kCtrlEnable = 1u << 3;
constexpr uint32_t kBpp24 = 5;
constexpr uint32_t kStateQuickDisabled = 1u << 7, kStateEof = 1u << 5, kStateDisabled = 1u << 0;
// 5.6.4
constexpr uint32_t kOsdEnable = 1u << 0, kOsdAlpha = 1u << 2, kOsdF0 = 1u << 3, kOsdF1 = 1u << 4;
constexpr uint32_t kIpuRestart = 1u << 31;

// Descriptor words, 5.6.29-5.6.36
constexpr uint32_t kNext = 0, kAddr = 1, kId = 2, kCmd = 3, kOffSize = 4, kPageWidth = 5, kPos = 6, kSize = 7, kDescWords = 8;
constexpr uint32_t kCmdEof = 1u << 30, kCmdFrame = 1u << 26, kCmdMaxWords = 0xffffff;
constexpr uint32_t kPosPixelAlpha = 1u << 31, kPosBpp24 = kBpp24 << 27;
constexpr uint32_t kPosWeight1 = 1u << 24, kPosWeightRest = 3u << 24; // 1, or 1 - alpha of foreground 1
constexpr uint32_t kSizeAlphaFull = 0xffu << 24;

constexpr uint32_t kMaxField = 0xfff;     // timings and positions have 12 bits
constexpr uint32_t kMaxW = 4096, kMaxH = 2048;
constexpr uint32_t kPollUs = 50, kStopUs = 100000, kQuickStopUs = 50000, kFlipUs = 200000;
constexpr uint32_t kSilentPeriods = 2;

} // namespace

bool Lcdc::init(uintptr_t regs, const DmaBuffer& dma) {
    _regs = regs;
    _dma = dma;
    return regs && dma.cpu && _image.resize(kCursorSize * kCursorSize);
}

void Lcdc::desc_w(uint32_t fg, uint32_t word, uint32_t v) const { _dma.cpu[fg * kDescWords + word] = abi::cpu_to_le32(v); }

bool Lcdc::mode_ok(const modes::ModeTiming& m) {
    return m.hdisplay >= kCursorSize && m.vdisplay >= kCursorSize && m.hdisplay <= kMaxW && m.vdisplay <= kMaxH &&
           m.hsync_start >= m.hdisplay && m.hsync_end > m.hsync_start && m.htotal >= m.hsync_end && m.htotal <= kMaxField &&
           m.vsync_start >= m.vdisplay && m.vsync_end > m.vsync_start && m.vtotal >= m.vsync_end && m.vtotal <= kMaxField &&
           !(m.flags & modes::kModeInterlace);
}

bool Lcdc::wait_state(uint32_t mask, uint32_t us) const {
    for (uint32_t t = 0; !(r(kState) & mask); t += kPollUs) {
        if (t >= us) return false;
        i2c::udelay(kPollUs);
    }
    return true;
}

// 5.11.3: a controller that was switched off this way may start again only after it reported it
bool Lcdc::quick_stop() {
    w(kCtrl, r(kCtrl) & ~(kCtrlEnable | kCtrlDisable));
    return wait_state(kStateQuickDisabled | kStateDisabled, kQuickStopUs);
}

bool Lcdc::stop() {
    bool ok = true;
    if (r(kCtrl) & kCtrlEnable) {
        w(kState, 0);
        w(kCtrl, r(kCtrl) | kCtrlDisable);
        ok = wait_state(kStateDisabled, kStopUs) || quick_stop();
        w(kCtrl, r(kCtrl) & ~(kCtrlEnable | kCtrlDisable));
    }
    _running = _flip = _cursor_on = false;
    return ok;
}

void Lcdc::go() {
    usr::io_mb();
    w(kDa0, _dma.bus);
    w(kDa1, _dma.bus + kDescWords * 4);
    w(kState, 0);
    w(kCtrl, (r(kCtrl) & ~kCtrlDisable) | kCtrlEnable);
    _silent = 0;
    _flip = false;
}

void Lcdc::start(const modes::ModeTiming& m, uint32_t frame, uint32_t pitch) {
    _width = m.hdisplay, _height = m.vdisplay;
    // The counters start with the sync pulse
    const uint32_t hs = m.hsync_end - m.hsync_start, vs = m.vsync_end - m.vsync_start;
    const uint32_t hde = uint32_t{m.htotal} - m.hsync_start, vde = uint32_t{m.vtotal} - m.vsync_start;
    w(kCfg, kCfgNewDescriptor | kCfgRecover | kCfgNoSpecial | kCfg24Bit | (m.flags & modes::kModePHSync ? 0 : kCfgHsyncLow) |
                (m.flags & modes::kModePVSync ? 0 : kCfgVsyncLow));
    w(kVsync, vs);
    w(kHsync, hs);
    w(kVat, uint32_t{m.htotal} << 16 | m.vtotal);
    w(kDah, hde << 16 | (hde + _width));
    w(kDav, vde << 16 | (vde + _height));
    w(kIpur, kIpuRestart | uint32_t{m.htotal} * vs / 3); // as Linux ingenic-drm-drv.c
    w(kRgbc, 0);
    w(kCtrl, kCtrlBurst64 | kCtrlUnderrunProtect | kBpp24);
    // The cursor stays off until it is shown; its format is lost when it is written without a pixel clock
    w(kOsdc, kOsdEnable | kOsdAlpha | kOsdF0);
    w(kOsdCtrl, kBpp24);
    w(kXyp0, 0);
    w(kSize0, _height << 16 | _width);

    // Foreground 0 covers the screen always: a smaller one under the cursor never ends its frame
    const uint32_t gap = pitch / 4 - _width; // words between two lines, jz4780_fb.c:263,285
    desc_w(0, kNext, _dma.bus);
    desc_w(0, kAddr, frame);
    desc_w(0, kId, 0xf0);
    desc_w(0, kCmd, kCmdEof | kCmdFrame | (_width * _height & kCmdMaxWords));
    desc_w(0, kOffSize, gap);
    desc_w(0, kPageWidth, gap ? _width : 0);
    desc_w(0, kPos, kPosBpp24 | kPosWeight1);
    desc_w(0, kSize, kSizeAlphaFull | (_height - 1) << 12 | (_width - 1));
    for (uint32_t i = 0; i < kDescWords; ++i) desc_w(1, i, 0);
    desc_w(1, kNext, _dma.bus + kDescWords * 4);
    desc_w(1, kId, 0xf1);
    go();
    _running = true;
    _cursor_on = false;
    cursor_update(true);
}

// The flag comes with every frame, its interrupt stays masked. A descriptor written before it is in use after it.
bool Lcdc::take_frame_end() {
    const uint32_t st = r(kState);
    if (!(st & kStateEof)) return false;
    w(kState, st & ~kStateEof);
    ++_frames;
    _frame_seen = true;
    _flip = false;
    return true;
}

void Lcdc::flip(uint32_t frame) {
    if (!_running) return;
    desc_w(0, kAddr, frame);
    usr::io_mb();
    (void)take_frame_end(); // of a frame that may have begun before the write
    _flip = true;
}

bool Lcdc::flip_pending() {
    if (_flip) (void)take_frame_end();
    return _flip;
}

bool Lcdc::flip_wait() {
    for (uint32_t t = 0; flip_pending(); t += kPollUs) {
        if (t >= kFlipUs) return false;
        i2c::udelay(kPollUs);
    }
    return true;
}

// Under memory load the controller can stop for good after an underrun of its FIFO, enabled as before
bool Lcdc::watchdog() {
    if (!_running) return false;
    (void)take_frame_end();
    _silent = _frame_seen ? 0 : _silent + 1;
    _frame_seen = false;
    if (_silent < kSilentPeriods) return false;
    (void)quick_stop();
    go();
    ++_restarts;
    return true;
}

bool Lcdc::cursor_image(const uint32_t* argb, uint32_t hot_x, uint32_t hot_y) {
    if (!argb || hot_x >= kCursorSize || hot_y >= kCursorSize) return false;
    for (uint32_t i = 0; i < kCursorSize * kCursorSize; ++i) {
        const uint32_t a = argb[i] >> 24;
        uint32_t v = a << 24;
        for (uint32_t s = 0; s < 24; s += 8) v |= ((argb[i] >> s & 0xffu) * a + 127) / 255 << s;
        _image[i] = v;
    }
    _hot_x = static_cast<int32_t>(hot_x), _hot_y = static_cast<int32_t>(hot_y);
    cursor_update(true);
    return true;
}

void Lcdc::cursor_move(int32_t x, int32_t y, bool visible) {
    _x = x, _y = y, _cursor_wanted = visible;
    cursor_update(false);
}

void Lcdc::cursor_draw(const Place& p) const {
    volatile uint32_t* to = _dma.cpu + 4096 / 4;
    constexpr int32_t n = kCursorSize;
    for (int32_t y = 0; y < n; ++y)
        for (int32_t x = 0; x < n; ++x) {
            const int32_t sx = x - p.dx, sy = y - p.dy;
            const bool in = p.visible && sx >= 0 && sy >= 0 && sx < n && sy < n;
            to[y * n + x] = in ? abi::cpu_to_le32(_image[static_cast<uint32_t>(sy * n + sx)]) : 0;
        }
}

// The window stays 64x64 and whole on the screen, the image moves inside it at the edges and is empty when hidden
void Lcdc::cursor_update(bool redraw) {
    if (!_running || (!_cursor_wanted && !_cursor_on)) return;
    auto clamp = [](int32_t v, int32_t hi) { return v < 0 ? 0 : v > hi ? hi : v; };
    const int32_t x = _x - _hot_x, y = _y - _hot_y;
    Place p;
    p.x = clamp(x, static_cast<int32_t>(_width - kCursorSize)), p.y = clamp(y, static_cast<int32_t>(_height - kCursorSize));
    p.dx = x - p.x, p.dy = y - p.y;
    p.visible = _cursor_wanted;
    if (redraw || !_cursor_on || !p.same_image(_shown)) cursor_draw(p);
    usr::io_mb();
    desc_w(1, kPos, kPosPixelAlpha | kPosBpp24 | kPosWeight1 | static_cast<uint32_t>(p.y) << 12 | static_cast<uint32_t>(p.x));
    if (!_cursor_on) {
        // Alpha 0 for the plane: outside of its window it counts as transparent, with 0xff the rest is black
        desc_w(1, kAddr, _dma.bus + 4096);
        desc_w(1, kSize, (kCursorSize - 1) << 12 | (kCursorSize - 1));
        usr::io_mb();
        desc_w(1, kCmd, kCmdFrame | kCursorSize * kCursorSize);
        desc_w(0, kPos, kPosBpp24 | kPosWeightRest);
        usr::io_mb();
        w(kOsdc, r(kOsdc) | kOsdF1);
        _cursor_on = true;
    }
    usr::io_mb();
    _shown = p;
}

} // namespace fb::ingenic
