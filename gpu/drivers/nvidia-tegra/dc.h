// NVIDIA Tegra20/30 display: DC head with window A scanout and the HDMI output, independent of the FbDev glue
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Use: map DC A/B, HDMI, the DDC I2C controller and the GPIO block, call display_probe() before SMMU translation is
// enabled for SWGROUP DC/DCB (a bootloader picture scans out physical addresses, probe switches its windows off), then
// display_modes(), display_set_mode() and display_scanout() with IOVAs. All waits poll, no interrupt is used.

#pragma once

#include "drivers/nvidia-tegra/ddc.h"
#include "drivers/nvidia-tegra/hdmi.h"
#include "drivers/nvidia-tegra/layout.h"

namespace fb::tegra {

// Window formats, defined per byte in memory: kB8G8R8A8 = bytes B, G, R, A (DRM ARGB8888), kR8G8B8A8 = R, G, B, A
// (DRM ABGR8888), kB5G6R5 = little-endian 16-bit words with blue in bits 4:0 (DRM RGB565). Alpha is ignored.
enum class Format : uint8_t { kB8G8R8A8, kR8G8B8A8, kB5G6R5 };

constexpr uint32_t kMaxPixelClockKhz = 148500; // Linux tegra20/30-peripherals-opp.dtsi opp-table-hdmi

struct DisplayBlocks {
    uintptr_t dc[2] = {};   // VA of DC A (nvidia,head 0) and DC B (head 1), 0 if not mapped
    uintptr_t hdmi = 0;
    uintptr_t i2c = 0;      // DDC controller (HDMI node nvidia,ddc-i2c-bus), 0 without DDC
    uint32_t i2c_phys = 0, ddc_hz = 0; // ddc_hz 0: 100 kHz
    HpdGpio hpd;
};

struct Scanout {
    uint32_t iova = 0, pitch = 0, w = 0, h = 0;
    Format fmt = Format::kB8G8R8A8;
    bool tiled = false, on = false;
};

struct Display {
    const Soc* soc = nullptr;
    DisplayBlocks blk;
    uint32_t head = 0;
    uintptr_t dc = 0;
    I2cBus ddc;
    bool ddc_ok = false;
    modes::EdidInfo edid;     // last read in display_modes()
    modes::ModeTiming mode;   // running timing, valid if active
    bool active = false;
    bool took_over = false;   // timing inherited from the bootloader
    bool hdmi_sink = false;   // HDMI (infoframes) instead of DVI
    Scanout scan;
};

// Finds the head: the one the bootloader runs HDMI from (taken over without a modeset, windows off), else a stopped one
bool display_probe(const Soc& s, Display& d, const DisplayBlocks& blk);
// Hotplug line of the HDMI connector
bool display_connected(Display& d);
// Reads the EDID: modes the hardware can drive, preferred first; without EDID DMT modes; false without a sink
bool display_modes(Display& d, gpu::Vec<modes::ModeTiming>& out);
bool display_mode_ok(const Display& d, const modes::ModeTiming& m);
// Full modeset of DC, PLL and HDMI; the scanout is kept if it fits the new mode
bool display_set_mode(Display& d, const modes::ModeTiming& m);
// Window A from an IOVA (no scaling, at 0,0). Takes effect at the next frame start; wait: until latched (vblank).
// Linear: pitch multiple of 8 (Linux pitch_align), tiled: pitch multiple of 256 and iova 256-byte aligned (the DC
// tiled base alignment is UNVERIFIED; 256 = one tile).
bool display_scanout(Display& d, uint32_t iova, uint32_t pitch, uint32_t w, uint32_t h, Format fmt, bool tiled, bool wait);
// A queued scanout change that the DC has not latched yet
bool display_flip_pending(Display& d);
// Waits for the next vertical blank (DC VBLANK status), false after 100 ms
bool display_wait_vblank(Display& d);
// Output off: HDMI detached, DC stopped and held in reset
void display_off(Display& d);

} // namespace fb::tegra
