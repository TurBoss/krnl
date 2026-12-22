// Number Nine Revolution IV (T2R4) driver internals
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/vec.h"
#include "drivers/common/mode.h"
#include "drivers/common/tnl.h"
#include "drivers/fb_drv.h"
#include "drivers/number9-i128/i128_regs.h"
#include "drivers/number9-i128/mmio.h"

namespace fb::i128 {

namespace pipe = gpu::pipe;
using abi::PipeFmt;

constexpr uint32_t kListBytes = 256u * 1024u; // display list area at the end of local memory
constexpr uint32_t kTexGuard = 128;           // the texture cache fetches lines past the end of a level
constexpr uint32_t kMaxClock = 270000;        // kHz of the SilverHammer DAC

struct I128Dev {
    FbDev base;
    abi::IoRing* ring = nullptr;
    uintptr_t regs = 0;   // the register blocks
    uint16_t io_port = 0; // configuration block in I/O space, 0: its memory mirror
    uint32_t vram = 0;    // bytes of local memory
    uint32_t list_off = 0;
    // The display list being built in system memory, copied to the list area while the engine is idle
    gpu::Vec<uint32_t> words;
    uint32_t pend_reg[3] = {}, pend_val[3] = {}, pend_n = 0;
    uint32_t shadow[kEngineRegs / 4] = {};
    bool shadow_valid[kEngineRegs / 4] = {};
    uint32_t last_cmd = 0;
    bool trig_3d = false; // the list ends with a 3D trigger: FLOW PRV stays set until the next command
    bool running = false; // a list was started and not seen finished
    bool dead = false;    // the engine stayed busy after a lockup
    bool ctx_2d = false;  // registers the 2D commands changed, the 3D context goes again
    // Scanout
    uint32_t scan_off = 0;
    gpu::Vec<uint8_t> edid;
    // Counters
    uint64_t lists = 0, list_words = 0, reg_skips = 0, triangles = 0, lockups = 0, fills = 0, blits = 0;
};

extern I128Dev g_i128;

inline I128Dev* dev_of(FbDev* self) { return reinterpret_cast<I128Dev*>(self); }

// Configuration block, through the I/O BAR on x86 or its memory mirror
uint32_t io_r32(const I128Dev* d, uint32_t off);
void io_w32(I128Dev* d, uint32_t off, uint32_t v);
inline uint32_t greg(const I128Dev* d, uint32_t off) { return r32(d->regs, kRbaseG + off); }
inline void greg_w(I128Dev* d, uint32_t off, uint32_t v) { w32(d->regs, kRbaseG + off, v); }
void sleep_ms(I128Dev* d, uint32_t ms);
uint64_t now_us(I128Dev* d);

// Display lists (driver.cc)
void dl_reg(I128Dev* d, uint32_t reg, uint32_t v);
void dl_trigger(I128Dev* d, uint32_t reg, uint32_t v);
void dl_reserve(I128Dev* d, uint32_t writes);
void dl_kick(I128Dev* d);
void dl_shadow_reset(I128Dev* d);
bool engine_idle(I128Dev* d);
void i128_wait_idle(FbDev* self);
void i128_flush(FbDev* self);
void vram_bytes(I128Dev* d, uint32_t at, uint8_t* data, uint32_t n, bool write);

// Display (i128_display.cc)
bool i128_hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t bpp);
bool i128_hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync);
bool pll_values(uint32_t khz, uint32_t& m, uint32_t& n, uint32_t& df, uint32_t& out_khz);
bool i128_display_init(I128Dev* d);

// 2D (i128_2d.cc); pitch in bytes, origin any byte offset of a pixel
struct Target2d {
    uint32_t off, pitch, cpp;
};
bool fill_2d(I128Dev* d, const Target2d& t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t value, uint32_t mask);
bool copy_2d(I128Dev* d, const Target2d& dst, uint32_t dx, uint32_t dy, const Target2d& src, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h);
void init_2d(FbDev& b);

// 3D (i128_3d.cc)
void init_pipe(FbDev& b);
bool i128_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b);

} // namespace fb::i128
