// Silicon Motion Lynx3D / Lynx3DM / Lynx3DM+ driver internals
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/vec.h"
#include "drivers/common/fixed_util.h"
#include "drivers/common/mode.h"
#include "drivers/common/tnl.h"
#include "drivers/common/vga_io.h"
#include "drivers/fb_drv.h"
#include "drivers/smi-lynx3d/lynx3d_regs.h"
#include "drivers/smi-lynx3d/mmio.h"

namespace fb::lynx3d {

namespace pipe = gpu::pipe;
using abi::PipeFmt;

// What differs between the chips (the mesa-remeber kernel driver's lynx3d_chip.c table)
struct Chip {
    uint16_t device;
    uint8_t rev_min, rev_max;
    const char* name;
    bool c0720;                     // CMD2, DPRC8 and DPR9C: alpha test, level of detail clamp, texture blend unit
    uintptr_t reg_off, vga_off;     // from BAR 0, VGA from the registers
    uintptr_t fb_off, fb_max;       // video memory in BAR 0, the most it holds
    uint8_t vram_mb[4];             // by SR71 bits 7:6
    uint32_t vram_extra;
    uint32_t tex_shift;             // of DPRCC
    uint8_t idle_mask, idle_val, idle_reads, idle2d_mask, idle2d_val, idle2d_reads;
    uint8_t mclk[4][2], mclk_b0[2]; // 3D memory clock SR6A, SR6B by SR83 bits 1:0; revisions up to b0 at 0
    bool burst_3d_off;              // SR17 burst off while 3D runs
    uint32_t flip_pending, flip_mask;
    uint32_t max_clock;             // kHz of the VCO
};
const Chip* chip_lookup(uint16_t device, uint8_t rev);
uint32_t default_caps3d(const Chip& c, uint8_t rev, uint8_t sr71);

struct LxDev {
    FbDev base;
    abi::IoRing* ring = nullptr;
    uintptr_t regs = 0;
    vga::Io vga;
    const Chip* chip = nullptr;
    uint8_t rev = 0;
    uint32_t vram = 0, caps3d = 0;
    bool dead = false, engine3d = false, state_ok = false, busy_2d = false, busy_3d = false;
    uint8_t sr17 = 0;
    uint32_t state[(kFogColor - kZInit) / 4 + 1] = {}; // 3D registers as last written
    uint32_t scan_off = 0, cpp = 0;
    modes::EdidInfo edid;
    gpu::Vec<uint8_t> edid_raw;
    uint64_t triangles = 0, prims = 0, fills = 0, copies = 0, lockups = 0, flips = 0;
    bool c0720() const { return chip->c0720; }
};

extern LxDev g_lx;
inline LxDev* dev_of(FbDev* self) { return reinterpret_cast<LxDev*>(self); }

void sleep_ms(LxDev* d, uint32_t ms);
uint64_t now_us(LxDev* d);

// Engine (driver.cc)
uint8_t status(LxDev* d);
bool wait_fifo(LxDev* d);
bool wait_2d(LxDev* d);
bool wait_3d(LxDev* d);
bool engine_3d_on(LxDev* d);
bool state_begin(LxDev* d);
void state_reg(LxDev* d, uintptr_t reg, uint32_t v);
void lx_wait_idle(FbDev* self);

// Display (lynx3d_display.cc)
bool pll_values(uint32_t khz, uint32_t max_vco, uint32_t& m, uint32_t& n1, uint32_t& n2, uint32_t& out_khz);
bool lx_hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth);
bool lx_hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync);
bool lx_display_init(LxDev* d);

// Drawing engine (lynx3d_2d.cc): cpp 1, 2, 3 or 4; mask a plane mask at 2 bytes per pixel
struct Surf2d {
    uint64_t off;
    uint32_t pitch, cpp;
};
bool fill_2d(LxDev* d, const Surf2d& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t value, uint32_t mask = 0xffff);
bool fill_3d(LxDev* d, const Surf2d& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t argb);
bool copy_2d(LxDev* d, const Surf2d& dst, uint32_t dx, uint32_t dy, const Surf2d& src, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h);
void init_2d(FbDev& b);

// 3D (lynx3d_3d.cc)
void init_pipe(FbDev& b);

} // namespace fb::lynx3d
