// DEC TGA / TGA2 driver internals
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/vec.h"
#include "usr/usr.h"
#include "drivers/common/mode.h"
#include "drivers/common/tnl.h"
#include "drivers/dec-tga/mmio.h"
#include "drivers/dec-tga/tga_regs.h"
#include "drivers/fb_drv.h"

namespace fb::tga {

namespace pipe = gpu::pipe;
using abi::PipeFmt;

enum class Board : uint8_t { k8Plane = 0, k24Plane = 1, k24PlusZ = 3 }; // the TGA ROM's board type
enum class Dac : uint8_t { kBt485, kBt463, kIbm561 };

// Depth buffer of a board without Z planes: system memory words (Z 23:0, stencil 31:24) for the CPU's depth test,
// keyed by the VRAM offset of its BO
struct ZStore {
    uint64_t off = 0;
    uint32_t pitch_px = 0, height = 0;
    uint32_t* words = nullptr;
};

struct TgaDev {
    FbDev base;
    abi::IoRing* ring = nullptr;
    uintptr_t card = 0; // BAR0: ROM, clock, RAMDAC, registers, video memory
    uintptr_t regs = 0;
    bool tga2 = false;
    uint32_t revision = 0; // TGA2 REVISION bits 7:0, PCI revision on TGA
    Board board = Board::k8Plane;
    Dac dac = Dac::kBt485;
    uint32_t vram = 0;    // bytes, also the offset of video memory in the card space
    uint32_t cpp = 1;     // 1 on 8-plane boards, else 4
    uint32_t max_clock = 0;
    uint32_t scan_off = 0;
    bool dead = false;
    gpu::Vec<ZStore> zs;
    // Counters
    uint64_t triangles = 0, spans = 0, masked = 0, fills = 0, copies = 0, lockups = 0, flips = 0;
};

extern TgaDev g_tga;

inline TgaDev* dev_of(FbDev* self) { return reinterpret_cast<TgaDev*>(self); }
inline uint32_t reg(const TgaDev* d, uint32_t r) { return r32(d->regs, r); }
inline void reg_w(TgaDev* d, uint32_t r, uint32_t v) { w32(d->regs, r, v); }
inline uintptr_t fb_base(const TgaDev* d) { return d->card + d->vram; }
inline bool hw_z(const TgaDev* d) { return d->board == Board::k24PlusZ; }
inline uint32_t bpp_bits(const TgaDev* d) { return d->cpp == 4 ? kModeBpp24 : 0u; }

bool tga_detect(TgaDev* d, bool tga2, uint32_t pci_rev);
void tga_hooks(TgaDev* d);
void tga_reset(TgaDev* d);
void sleep_ms(TgaDev* d, uint32_t ms);
uint64_t now_us(TgaDev* d);
bool wait_idle(TgaDev* d);
void tga_wait_idle(FbDev* self);
void simple_mode(TgaDev* d);

// Display (tga_display.cc)
bool av9110_word(uint32_t khz, uint32_t& word, uint32_t& out_khz);
bool ibm561_pll(uint32_t khz, uint32_t& vco_div, uint32_t& ref, uint32_t& out_khz);
uint32_t ics1562_bits(uint32_t khz, uint8_t* bits); // 56 serial bits, returns the kHz they give
bool tga_hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth);
bool tga_hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync);
bool tga_display_init(TgaDev* d);

// 2D (tga_2d.cc); pitch in bytes, cpp the board's
bool fill_2d(TgaDev* d, uint32_t off, uint32_t pitch, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t value, uint32_t mask);
bool copy_2d(TgaDev* d, uint32_t doff, uint32_t dpitch, uint32_t dx, uint32_t dy, uint32_t soff, uint32_t spitch, uint32_t sx, uint32_t sy,
             uint32_t w, uint32_t h);
void init_2d(FbDev& b);

// 3D (tga_3d.cc)
ZStore* zstore(TgaDev* d, uint64_t off, uint32_t pitch_px, uint32_t height, bool create);
void zstore_free(TgaDev* d, uint64_t off, uint64_t bytes);
void init_pipe(FbDev& b);
bool tga_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b);

} // namespace fb::tga
