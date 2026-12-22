// 3Dlabs Wildcat II (Intergraph "Wildcat Pro" architecture): board configuration, clocks, memory controller and
// display timing. Free of the krnl driver interface so that the host test drives it against the register model.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::wildcat {

// BAR1 registers
inline constexpr uint32_t kFifo = 0x1000;          // 1 KiB command FIFO window
inline constexpr uint32_t kFifoWindow = 0x400;
inline constexpr uint32_t kIntr = 0x3000;
inline constexpr uint32_t kBusCtl = 0x3004;
inline constexpr uint32_t kSdramMode = 0x3008;     // bit 24 go, bit 25 done
inline constexpr uint32_t kCtl300c = 0x300c;
inline constexpr uint32_t kCtl3010 = 0x3010;
inline constexpr uint32_t kFifoStatus = 0x3014;    // 9:0 free (0x100 empty), 15 idle, 31:16 read-back words
inline constexpr uint32_t kFifoReadback = 0x3018;  // byte count of a read-back
inline constexpr uint32_t kCtl301c = 0x301c;
inline constexpr uint32_t kClkCtl = 0x3020;
inline constexpr uint32_t kCtl302c = 0x302c;
inline constexpr uint32_t kCtl3068 = 0x3068;
inline constexpr uint32_t kCtl306c = 0x306c;
inline constexpr uint32_t kReset = 0x3184;
inline constexpr uint32_t kCtl3188 = 0x3188;
inline constexpr uint32_t kSerGo = 0x3190;         // I2C synthesizer: bit 0 busy, bit 1 error
inline constexpr uint32_t kSerClk = 0x3194;        // serial clock chip strobes
inline constexpr uint32_t kCtl3198 = 0x3198;
inline constexpr uint32_t kCtl31a0 = 0x31a0;
inline constexpr uint32_t kSerB0 = 0x31a4, kSerB1 = 0x31a8, kSerB2 = 0x31ac;
inline constexpr uint32_t kDdc0 = 0x31b0;
inline constexpr uint32_t kCtl31bc = 0x31bc;
inline constexpr uint32_t kSense = 0x31c0;
inline constexpr uint32_t kCtl31c8 = 0x31c8;
inline constexpr uint32_t kCtl31d0 = 0x31d0;
inline constexpr uint32_t kCtl31d8 = 0x31d8;
inline constexpr uint32_t kCfgBlk = 0x32a0;        // 80 byte board configuration block
inline constexpr uint32_t kCfgBlkSize = 0x50;
inline constexpr uint32_t kPllFb = 0x40a0;
inline constexpr uint32_t kPllCore = 0x40b0;
inline constexpr uint32_t kStatus4010 = 0x4010;    // bit 2 ready; read as a byte only
inline constexpr uint32_t kCtl4040 = 0x4040;
inline constexpr uint32_t kCtl40c0 = 0x40c0;
inline constexpr uint32_t kPllTex = 0x44a0;
inline constexpr uint32_t kPllCore1 = 0x44b0;
inline constexpr uint32_t kCtl6010 = 0x6010;
inline constexpr uint32_t kCtl6040 = 0x6040;
inline constexpr uint32_t kCtl6050 = 0x6050, kCtl6060 = 0x6060, kCtl6070 = 0x6070, kCtl6080 = 0x6080, kCtl6090 = 0x6090;
inline constexpr uint32_t kPllBus = 0x60a0;
inline constexpr uint32_t kCtl60c0 = 0x60c0;
inline constexpr uint32_t kUnitSel = 0x8040;       // 0x010f0000 | 0x101 << unit, 0x010f01ff all
inline constexpr uint32_t kUnitStatus = 0x8044;    // bit 2 ready
inline constexpr uint32_t kUnitCfg = 0x8058;
inline constexpr uint32_t kDispWh = 0x8070;
inline constexpr uint32_t kDispCfg = 0x8074;
inline constexpr uint32_t kDispFront = 0x8078;
inline constexpr uint32_t kCtl8098 = 0x8098;
inline constexpr uint32_t kCursorMode = 0x80ac;
inline constexpr uint32_t kCursorPos = 0x80b0;
inline constexpr uint32_t kCursorData = 0x80b4;
inline constexpr uint32_t kLutIndex = 0x80bc;
inline constexpr uint32_t kLutData = 0x80c0;
inline constexpr uint32_t kSettle = 0x80cc;        // read once, written ten times after a unit change
inline constexpr uint32_t kCtl80d8 = 0x80d8;
inline constexpr uint32_t kCtl80e8 = 0x80e8;
inline constexpr uint32_t kDispSync = 0x80ec;
inline constexpr uint32_t kCtl80f4 = 0x80f4;
inline constexpr uint32_t kCtl8140 = 0x8140;
inline constexpr uint32_t kOcclusion = 0x82dc;     // bits 20..23 per unit, after the barrier
inline constexpr uint32_t kUnitAll = 0x010f01ff;
constexpr uint32_t unit(uint32_t n) { return 0x010f0000u | 0x101u << n; }

// FIFO opcodes of the bring-up
inline constexpr uint32_t kOpMemSeq = 0x5a000000;  // | 1: end
inline constexpr uint32_t kOpUnits = 0x54ff0000;   // | 0x101 << unit, 0x1ff all
inline constexpr uint32_t kOpMemWr = 0x55000000;
inline constexpr uint32_t kOpMemRd = 0x56000000;
inline constexpr uint32_t kOpMemFill = 0x58000000;
inline constexpr uint32_t kOpMemChk = 0x59000000;

// Board classes of the W2K 05.05 miniport
enum class Class : uint8_t {
    kPro = 1,    // 1091:07a0 Wildcat II PCI Lite
    kII = 2,     // 3d3d:07a1 Wildcat II 5000/5110
    kBobcat = 3, // 3d3d:07a2, Sun XVR-500
};

// Board configuration from the BAR1+0x32a0 block (miniport 0x18198)
struct Cfg {
    uint8_t blk[kCfgBlkSize];
    uint32_t units_x, units_y, units;
    uint32_t heads;    // 1, 2, 4 or 8
    uint32_t family;   // byte 0x21 >> 3
    uint32_t features;
    uint32_t memfill;  // frame buffer bytes: byte 0x30 << 24
    uint32_t memsize;  // texture memory bytes
    bool i2c_synth, tex_clock, ser_synth_off, ctl3198, core1_alt, cfg_28a;
    uint32_t tclk_tune, tclk_range, tclk_mult, busctl;
    uint32_t tbus_pll, tbus_delay, cbus_delay, xclk_pll, xclk_delay;
    uint32_t cbus_pll, cbus_tdelay, tex_pll, tex_delay, fb_pll, fb_delay;
    uint32_t f_ser, f_bus, f_core, f_fb, f_tex, f_cougar, f_cougar1; // MHz 16.16
    uint32_t pll_fb, pll_tex, pll_bus, pll_core, pll_core1;
    uint32_t r8098, r80e8, r80d8;
};

struct Hw;

struct HwOps {
    uint32_t (*rd)(Hw&, uint32_t off);
    void (*wr)(Hw&, uint32_t off, uint32_t val);
    uint8_t (*rd8)(Hw&, uint32_t off);
    void (*udelay)(Hw&, uint32_t us);
    void (*cfg_wr)(Hw&, uint32_t where, uint32_t val); // PCI config dword
    void (*log)(Hw&, const char* msg, uint32_t a, uint32_t b);
};

struct Hw {
    const HwOps* ops = nullptr;
    void* priv = nullptr;
    Class cls = Class::kII;
    bool is_5110 = false;  // serial clock chip
    bool pci_lite = false;
    bool fb96 = false;     // 96 planes per pixel, else 128 (destination alpha)
    Cfg cfg{};
};

// A progressive display mode
struct Mode {
    uint32_t hdisplay, hsync_start, hsync_end, htotal;
    uint32_t vdisplay, vsync_start, vsync_end, vtotal;
    uint32_t clock; // kHz
    bool hsync_pos, vsync_pos;
};

// Frame buffer layout: screens A and B, depth/stencil and an auxiliary buffer, each in its own aperture window
struct Layout {
    uint32_t base = 0; // bus address of screen A
    uint32_t width = 0, height = 0, cpp = 4;
    uint32_t pitch = 0; // pixels, a power of two
    uint32_t back = 0, depth = 0, aux = 0;
    uint32_t size = 0;
    uint32_t accum = 0; // tile heap location word of the accumulation buffer, 0: none
};

constexpr uint32_t khz_to_mhz16(uint32_t khz) { return static_cast<uint32_t>((uint64_t{khz} << 16) / 1000u); }
inline uint32_t tile_px(const Hw& hw) { return hw.fb96 ? 40u : 32u; }
// pitch in pixels of a layout: a power of two from 1024
inline uint32_t layout_pitch(uint32_t width) {
    uint32_t p = 1024;
    while (p < width) p <<= 1;
    return p;
}
// bytes from one screen window to the next
inline uint32_t layout_window(uint32_t width, uint32_t height, uint32_t cpp = 4) {
    return height * layout_pitch(width) * cpp + 0x1000u;
}

bool cfg_decode(Hw& hw);
uint32_t units_per_head(const Hw& hw);
bool display_mode(Hw& hw, const Mode& m);
void display_layout(Hw& hw, Layout& l);
uint32_t heap_accum(const Hw& hw, uint32_t w, uint32_t h);
void display_lut(Hw& hw, const uint16_t* r, const uint16_t* g, const uint16_t* b);
bool hw_running(Hw& hw);
uint32_t pll_word(uint32_t freq);
uint32_t pclk_word(uint32_t freq);
bool pclk_ok(Hw& hw, uint32_t freq);
bool hw_init(Hw& hw);
bool fifo_wait_empty(Hw& hw);
void unit_select(Hw& hw, uint32_t sel);

} // namespace fb::wildcat
