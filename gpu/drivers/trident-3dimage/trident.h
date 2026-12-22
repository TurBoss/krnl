// Trident 3DImage 9750 / 9850: display, 2D and fixed-function 3D
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Ported from the mesa-remeber trident DRM and DRI drivers and the X driver's mode setting (xf86-video-trident 1.4.0).
// The engine has no command DMA on the 9750: register writes through the MMIO FIFO, a room check every 8 writes.

#pragma once

#include "abi/drm.h"
#include "core/vec.h"
#include "drivers/common/fixed_util.h"
#include "drivers/common/mode.h"
#include "drivers/common/tnl.h"
#include "drivers/common/vga_io.h"
#include "drivers/fb_drv.h"
#include "drivers/trident-3dimage/mmio.h"
#include "drivers/trident-3dimage/trident_regs.h"

namespace fb::trident {

namespace pipe = gpu::pipe;
using abi::PipeFmt;

// A texture as the engine samples it: texels of the target format, at least 16 on the larger side, the colour key
struct TexCopy {
    uint64_t src = 0, src_bytes = 0; // the texture
    PipeFmt fmt = PipeFmt::kNone;
    uint32_t w = 0, h = 0, levels = 0, swizzle = 0;
    uint32_t cpp = 0, shift = 0;     // texels of the copy, enlarged 2^shift
    uint32_t cut = 0;                // alpha test or threshold the key follows, 0: none
    uint64_t off = 0, bytes = 0;     // the copy
    uint32_t key = 0;                // texel value of the key
    bool keyed = false, stale = false;
};

struct TrDev {
    FbDev base;
    abi::IoRing* ring = nullptr;
    uintptr_t mmio = 0;
    vga::Io io;          // VGA and extension registers through the register BAR
    uint16_t device = 0; // 0x9750 or 0x9850
    uint32_t vram = 0;   // installed video memory
    // Engine
    uint32_t fifo_n = 0;    // writes since the last room check
    bool work = false;      // writes since the engine was last seen idle
    bool state_3d = false;  // the texture key or a pixel word other than the plain one may be on
    bool dead = false;      // locked up, no reset brought it back
    uint64_t seq = 0, done = 0;
    // Display
    modes::EdidInfo edid_info;
    gpu::Vec<uint8_t> edid;
    uint32_t mode_clock = 0, scan_off = 0;
    bool flip_pending = false;
    // 3D
    gpu::Vec<TexCopy> copies_;
    bool exact = false;    // option exact_setup: GL's edges and precision cuts instead of the vendor's whole pixel setup
    bool vtx_open = false; // a vertex setup batch since the fire word vtx_fire
    uint32_t vtx_fire = 0;
    // Counters
    uint64_t writes = 0, fifo_waits = 0, fills = 0, copies = 0, triangles = 0, lockups = 0, resets = 0;
    uint64_t edge_setups = 0, vtx_setups = 0;
};

extern TrDev g_tr;

inline TrDev* dev_of(FbDev* self) { return reinterpret_cast<TrDev*>(self); }
inline const TrDev* dev_of(const FbDev* self) { return reinterpret_cast<const TrDev*>(self); }

// driver.cc: engine writes, idle, fences
void out(TrDev* d, uint32_t reg, uint32_t v);
uint32_t status(TrDev* d);
bool wait_idle(TrDev* d);
void tr_wait_idle(FbDev* self);
void sleep_ms(TrDev* d, uint32_t ms);
uint64_t now_us(TrDev* d);
bool enable_mmio(TrDev* d);
uint32_t vram_size(const vga::Io& io);

// trident_display.cc
bool pll_values(uint32_t khz, uint32_t& n, uint32_t& m, uint32_t& k, uint32_t& out_khz);
uint32_t max_clock(uint32_t depth);
bool tr_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth);
bool tr_set_scanout(FbDev* self, uint32_t vram_off, bool vsync);
bool display_init(TrDev* d);
void init_display(FbDev& b);

// trident_2d.cc: surfaces with any byte base, pitch in bytes
struct Surf2d {
    uint32_t off, pitch, cpp;
};
uint32_t bpp_sel(uint32_t cpp);
void engine_2d(TrDev* d); // the texture key and pixel word of the 3D state off
bool fill_2d(TrDev* d, const Surf2d& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t value, uint32_t mask);
bool copy_2d(TrDev* d, const Surf2d& dst, uint32_t dx, uint32_t dy, const Surf2d& src, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h);
void init_2d(FbDev& b);

// trident_3d.cc
void init_pipe(FbDev& b);
void drop_copies(TrDev* d, uint64_t off, uint64_t bytes, bool give); // copies of a range: stale, or gone with their memory

} // namespace fb::trident
