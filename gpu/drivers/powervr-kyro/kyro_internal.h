// STMicro KYRO / KYRO II driver internals: the device, its reserved video memory, display and render state
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/algo_bit.h"
#include "core/vec.h"
#include "drivers/common/mode.h"
#include "drivers/fb_drv.h"
#include "drivers/powervr-kyro/kyro_regs.h"
#include "drivers/powervr-kyro/mmio.h"

namespace fb::kyro {

// The DAC as one of its outputs drives it
enum class Output : uint8_t { kCrt, kDvi };

struct DisplayState {
    modes::ModeTiming mode;
    uint32_t depth = 0, pll = 0, pll_khz = 0;
    uint32_t sync = 0;  // 0x147C of the mode: polarity and VTG enable
    uint32_t dpms = 0;  // 0 on, 1 standby, 2 suspend, 3 off
    uint32_t scan_off = 0;
    Output out = Output::kCrt;
    bool lcd = false; // the encoder drives the panel
};

struct I2cBus {
    struct KyroDev* d = nullptr;
    uint32_t port = 0;
    i2c::BitBang bb;
};

struct CursorState {
    uint8_t image[kCursorSize * kCursorSize]{}; // the shape as the DAC takes it, before a shift off the top or left
    uint32_t hot_x = 0, hot_y = 0;
    uint32_t slot = 0;           // slot the DAC fetches
    int32_t shift_x = -1, shift_y = -1; // shift of the shape in that slot
    bool loaded = false, on = false;
};

struct KyroDev {
    FbDev base;
    abi::IoRing* ring = nullptr;
    uint32_t bdf = 0;
    uintptr_t regs = 0;
    uint8_t rev = 0;
    uint16_t subsys = 0, subsys_vendor = 0; // the device id selects the SDRAM configuration
    uint32_t vram = 0;      // detected bytes
    uint32_t reserved = 0;  // driver memory at the top: cursor slots, scene, firmware
    uint32_t cursor_off = 0;
    bool core_175 = false;  // core and memory at 175 MHz
    // Display
    DisplayState disp;
    I2cBus ddc, enc;
    bool ch7009 = false; // the encoder answered on the 0x064 bus
    gpu::Vec<uint8_t> edid;
    modes::EdidInfo edid_info;
    CursorState cursor;
    // Counters
    uint64_t modesets = 0, flips = 0;
};

extern KyroDev g_kyro;
inline KyroDev* dev_of(FbDev* self) { return reinterpret_cast<KyroDev*>(self); }

inline uint32_t rd(const KyroDev* d, uint32_t off) { return r32(d->regs, off); }
inline void wr(KyroDev* d, uint32_t off, uint32_t v) { w32(d->regs, off, v); }

// driver.cc
bool core_init(KyroDev* d);
uint32_t vram_detect(KyroDev* d, uint32_t mapped);
bool attach(KyroDev* d);

// kyro_display.cc
struct PllWord {
    uint32_t word = 0, hz = 0;
};
bool pll_search(uint32_t hz, PllWord& out);
uint32_t vtg_h0(const modes::ModeTiming& m), vtg_h1(const modes::ModeTiming& m), vtg_h2(const modes::ModeTiming& m);
uint32_t vtg_v0(const modes::ModeTiming& m), vtg_v1(const modes::ModeTiming& m), vtg_v2(const modes::ModeTiming& m);
bool mode_fits(const KyroDev* d, const modes::ModeTiming& m, uint32_t depth);
bool kyro_hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth);
bool kyro_hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync);
bool kyro_cursor_set(FbDev* self, const uint32_t* argb, uint32_t hot_x, uint32_t hot_y);
bool kyro_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible);
void set_dpms(KyroDev* d, uint32_t state);
bool display_init(KyroDev* d);
bool ch7009_write(KyroDev* d, uint8_t reg, uint8_t v);
bool ch7009_read(KyroDev* d, uint8_t reg, uint8_t& v);

} // namespace fb::kyro
