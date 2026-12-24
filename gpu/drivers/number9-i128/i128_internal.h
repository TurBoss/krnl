// Number Nine Imagine 128 driver internals: Revolution IV (T2R4), Revolution 3D (T2R), Imagine 128 and Series 2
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
constexpr uint32_t kMaxClockIbm526 = 220000;  // the IBM RGB526 of the T2R (xf86-video-i128 i128_driver.c:831)
constexpr uint32_t kMaxClockI128 = 175000;    // Imagine 128, 220 MHz with 8 MB (i128_driver.c:813, 844-845)

// Pixel PLL of the IBM RGB52x layout: reference and the VREF and VCO ranges in kHz
struct Pll {
    uint32_t ref, min_vref, max_vref, min_vco, max_vco;
};
constexpr Pll kPllSilverHammer = {37500, 1500, 9000, 65000, 270000}; // i128IBMDAC.c:468-474
constexpr Pll kPllIbm526 = {25175, 1500, 3380, 65000, 220000};       // IBM RGB526 and 528, i128IBMDAC.c:257-263

enum class Dac : uint8_t { kSilverHammer, kIbm526, kIbm528, kTi3025 };
// VRAM is the X driver's "unknown" type of the Imagine 128 boards that are neither DRAM nor SGRAM
enum class Mem : uint8_t { kSgram, kWram, kVram, kDram };

struct Chip {
    uint16_t device;
    const char* name;
    uint8_t series;     // Imagine 128 series: 1, 2, 3 (T2R), 4 (T2R4)
    uint32_t max_clock; // kHz; series 1 with 8 MB: kMaxClockIbm526
    bool lists; // display list processor and the 3D engine of the TRM; else 2D through the registers, as the X driver
    bool blit_rl; // BITBLT right to left (not on the T2R: i128accel.c:443)
};
const Chip* chip_for(uint16_t device);
inline const Pll& pll_of(Dac dac) { return dac == Dac::kSilverHammer ? kPllSilverHammer : kPllIbm526; }

struct I128Dev {
    FbDev base;
    abi::IoRing* ring = nullptr;
    const Chip* chip = nullptr;
    Dac dac = Dac::kSilverHammer;
    Mem mem = Mem::kSgram;
    uintptr_t regs = 0;   // the register blocks
    uint16_t io_port = 0; // configuration block in I/O space, 0: its memory mirror
    uint32_t vram = 0;    // bytes of local memory
    uint32_t list_off = 0;
    bool direct = false;    // engine registers written by the CPU, no display lists
    bool pipe_full = false; // a command was triggered, BUSY is polled before the next one's registers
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
bool pll_values(const Pll& pll, uint32_t khz, uint32_t& m, uint32_t& n, uint32_t& df, uint32_t& out_khz);
bool dac_detect(I128Dev* d);
uint32_t max_clock(const I128Dev* d);
bool i128_display_init(I128Dev* d);

// 2D (i128_2d.cc); pitch in bytes, origin any byte offset of a pixel
struct Target2d {
    uint32_t off, pitch, cpp;
};
bool size_memory(I128Dev* d, uint32_t subsys_dev, uint64_t bar, uint32_t pci_cmd = 0);
const char* mem_name(Mem m);
void engine_init_2d(I128Dev* d);
bool fill_2d(I128Dev* d, const Target2d& t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t value, uint32_t mask);
bool copy_2d(I128Dev* d, const Target2d& dst, uint32_t dx, uint32_t dy, const Target2d& src, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h);
void init_2d(FbDev& b);

// 3D (i128_3d.cc)
void init_pipe(FbDev& b);
bool i128_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b);

} // namespace fb::i128
