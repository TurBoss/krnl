// NVIDIA NV1 / SGS-Thomson STG2000 driver internals
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/vec.h"
#include "drivers/common/tnl.h"
#include "drivers/fb_drv.h"
#include "drivers/nv-nv1/mmio.h"
#include "drivers/nv-nv1/nv1_regs.h"

namespace fb::nv1 {

namespace pipe = gpu::pipe;
using abi::PipeFmt;

constexpr uint32_t kTilingCanvas = 1; // colour buffers in lines of the screen pitch, from the first whole line of the BO
constexpr int32_t kMaxCoord = 2047;   // targets, images and blits

// A display mode of the VBIOS replay: porches, sync and active, the canvas code of the pitch, PLL and DAC values
struct Timing {
    uint16_t hdisp, hfp, hsw, hbp, vdisp, vfp, vsw, vbp;
    uint32_t clock; // kHz
    uint8_t refresh, canvas, m, n, p, dac5;
    uint32_t config;
    bool proven; // run on the card
};

// The VBIOS mode table of a memory width
struct Variant {
    uint32_t vram_config, dispctl0, dac_intr_en;
    uint8_t dac_width;
};

// PGRAPH context registers, loaded with the FIFO stopped (§11.7)
enum GrReg : uint32_t {
    kGrCanvasOff, kGrCanvasEnd, kGrClipOff, kGrClipSize, kGrUxmin, kGrUxmax, kGrUymin, kGrUymax,
    kGrRop, kGrBetaReg, kGrPlane, kGrKey, kGrRegs
};

struct Obj {
    uint32_t ctx, name;
};

struct Nv1Dev {
    FbDev base;
    abi::IoRing* ring = nullptr;
    uintptr_t regs = 0;
    uint32_t boot0 = 0, vram = 0, variant = 0;
    uint32_t inst_lo = 0; // instance memory from here to the end of local memory
    bool bus_master_bug = false;
    // Channel 0
    uint32_t free = 0; // bytes of the last free count not used yet
    uint32_t sub_ctx[kSubchannels] = {};
    uint64_t sub_used[kSubchannels] = {}, tick = 0;
    gpu::Vec<Obj> objs;         // one RAMHT entry per context word
    gpu::Vec<uint32_t> ramht;   // names of the slots, 0: free
    uint32_t next_name = 0x10000;
    uint32_t gr_want[kGrRegs] = {}, gr_val[kGrRegs] = {}, gr_valid = 0, gr_dirty = 0;
    bool dead = false;
    // Display
    const Timing* mode = nullptr;
    uint32_t cpp = 2, scan_off = 0;
    bool cursor_on = false;
    // 3D scratch: texels of a patch, draw order of the triangles of a batch
    gpu::Vec<uint32_t> texel_buf;
    gpu::Vec<float> grid; // cell corners of a patch
    gpu::Vec<uint64_t> order;
    // Counters
    uint64_t words = 0, binds = 0, traps = 0, sw_methods = 0, ctx_loads = 0, lockups = 0;
    uint64_t fills = 0, blits = 0, monos = 0, triangles = 0, patches = 0, texels = 0, solids = 0;
};

extern Nv1Dev g_nv1;

inline Nv1Dev* dev_of(FbDev* self) { return reinterpret_cast<Nv1Dev*>(self); }
inline const Nv1Dev* dev_of(const FbDev* self) { return reinterpret_cast<const Nv1Dev*>(self); }
inline uint32_t rd(const Nv1Dev* d, uint32_t off) { return r32(d->regs, off); }
inline void wr(Nv1Dev* d, uint32_t off, uint32_t v) { w32(d->regs, off, v); }
void sleep_ms(Nv1Dev* d, uint32_t ms);
uint64_t now_us(Nv1Dev* d);

// Engines and channel 0 (driver.cc)
void pmc_write(Nv1Dev* d, uint32_t v);
uint32_t pmc_merge(uint32_t cur, uint32_t v);
uint32_t ctx_word(uint32_t hwclass, uint32_t fmt, uint32_t op);
uint32_t ramht_hash(uint32_t name, uint32_t chid);
void engines_up(Nv1Dev* d);
void gr_set(Nv1Dev* d, GrReg r, uint32_t v);
bool chan_write(Nv1Dev* d, uint32_t ctx, uint32_t mthd, const uint32_t* data, uint32_t n);
inline bool chan_write1(Nv1Dev* d, uint32_t ctx, uint32_t mthd, uint32_t v) { return chan_write(d, ctx, mthd, &v, 1); }
bool hw_idle(Nv1Dev* d);
bool drain(Nv1Dev* d);
void nv1_wait_idle(FbDev* self);
void nv1_flush(FbDev* self);
int vbios_run(Nv1Dev* d, const uint8_t* rom, size_t len);
bool hw_init(Nv1Dev* d);

// Display (nv1_display.cc)
const Timing* timing_find(uint32_t width, uint32_t height);
bool calc_pll(uint32_t khz, uint8_t& m, uint8_t& n, uint8_t& p);
uint32_t pll_khz(uint32_t m, uint32_t n, uint32_t p);
const Variant& variant_get(uint32_t v);
bool nv1_hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth);
bool nv1_hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync);
uint32_t fmt_index(uint32_t cpp);
void cursor_encode(const uint32_t* argb64, uint8_t* shape, uint8_t* mask, uint8_t* fg, uint8_t* bg);
bool display_init(Nv1Dev* d);
void init_display(FbDev& b);

// 2D (nv1_2d.cc). A surface in lines of the screen pitch: its first pixel at line y0, column x0
struct Canvas {
    uint32_t x0, y0, w, h;
};
bool canvas_of(const Nv1Dev* d, uint64_t off, uint32_t pitch, uint32_t bytes, uint32_t w, uint32_t h, Canvas& c);
uint64_t canvas_start(const Nv1Dev* d, uint64_t bo_off);
void target(Nv1Dev* d, const Canvas& c);
bool fill_canvas(Nv1Dev* d, const Canvas& c, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel, uint32_t mask);
// Rectangles of surfaces at the screen pitch: offset of the surface, pixel position in it
bool fill_at(Nv1Dev* d, uint64_t off, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel);
bool copy_at(Nv1Dev* d, uint64_t doff, uint32_t dx, uint32_t dy, uint64_t soff, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h);
void init_2d(FbDev& b);

// 3D (nv1_3d.cc)
void init_pipe(FbDev& b);
bool nv1_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b);

} // namespace fb::nv1
