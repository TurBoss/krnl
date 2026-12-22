// NVIDIA RIVA 128 / 128ZX (NV03) driver internals: PIO submission, surface slots, 2D and 3D entry points
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nv-riva/riva_internal.h"
#include "drivers/nv-riva/riva_nv3_regs.h"

namespace fb::riva::nv3 {

// What a surface slot of PGRAPH holds
enum class Nv3Surf : uint32_t { kNone, k16, k32, kY16 };
struct Nv3Slot {
    uint32_t off = ~0u, pitch = ~0u;
    Nv3Surf fmt = Nv3Surf::kNone;
};

struct Nv3 {
    uintptr_t pramin = 0;              // instance memory in BAR1
    uint32_t tex_bus = 0;              // textures through the bus window of the aperture (DMA target 2); 0: video memory offsets
    uint32_t free = 0;                 // bytes the FIFO takes before FREE is read again
    uint32_t bound[8] = {};            // object bound per subchannel
    uint32_t unit[kObjCount] = {};     // instance units of the objects
    uint32_t obj_end = 0;              // first free byte of instance memory
    uint32_t cpp2d = 0;                // pixel size the 2D objects are set up for
    Nv3Slot slot[4];
    uint32_t clip_pt = ~0u, clip_sz = ~0u;
    uint32_t d3d[6] = {};              // 0x304 to 0x318 as last sent
    bool d3d_valid = false;
};
extern Nv3 g_nv3;

FbDev* probe_nv3(abi::IoRing& ring, const abi::PciDevInfo& p, uintptr_t regs, uintptr_t fb_va, uint32_t boot0);
uint32_t nv3_vram_bytes(uint32_t pfb_boot0, uint32_t pmc_boot0);
void nv3_init_card(RivaDev* d);

// Submission
void nv3_mthd(RivaDev* d, uint32_t subc, uint32_t mthd, uint32_t v);
void nv3_bind(RivaDev* d, uint32_t subc, uint32_t obj);
bool nv3_idle(RivaDev* d);
void nv3_wait_idle(FbDev* self);
void nv3_inst_w(RivaDev* d, uint32_t at, uint32_t v);
void nv3_slot(RivaDev* d, uint32_t slot, uint32_t off, uint32_t pitch, Nv3Surf fmt);
void nv3_set_clip(RivaDev* d, uint32_t x, uint32_t y, uint32_t w, uint32_t h);

// 2D; pitch in bytes
bool nv3_fill(RivaDev* d, const Target2d& t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t value);
bool nv3_copy(RivaDev* d, const Target2d& dst, uint32_t dx, uint32_t dy, const Target2d& src, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h);
bool nv3_clear_y16(RivaDev* d, uint32_t off, uint32_t pitch, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint16_t value);

// Display
uint32_t nv3_vpll(uint32_t khz, uint32_t crystal, uint32_t& pll);
bool nv3_arbitration(uint32_t pclk, uint32_t mclk, uint32_t bpp, uint32_t& burst, uint32_t& lwm);
bool nv3_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth);
bool nv3_set_scanout(FbDev* self, uint32_t vram_off, bool vsync);
bool nv3_display_init(RivaDev* d);

// 3D (riva_nv3_3d.cc)
void nv3_init_pipe(FbDev& b);

} // namespace fb::riva::nv3
