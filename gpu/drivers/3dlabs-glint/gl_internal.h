// 3Dlabs GLINT driver (Gamma or Delta with MX, 500TX or 300SX, the 500TX and 300SX alone): device state of its parts
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/klog.h"
#include "drivers/3dlabs-common/glint.h"
#include "drivers/3dlabs-glint/gl_regs.h"
#include "drivers/common/fixed_util.h"
#include "drivers/common/mode.h"
#include "drivers/fb_drv.h"

namespace fb::gl {

namespace pipe = gpu::pipe;
using abi::PipeFmt;

// Video timing and RAMDAC values of a mode, computed without the hardware (gl_display.cc)
struct VideoRegs {
    uint32_t h_limit = 0, hs_start = 0, hs_end = 0, hb_end = 0, hg_start = 0, hg_end = 0;
    uint32_t v_limit = 0, vs_start = 0, vs_end = 0, vb_end = 0, vg_start = 0, vg_end = 0;
    uint8_t pll_m = 0, pll_n = 0, pll_p = 0, pll_c = 0; // pixel PLL (C: the IBM DACs)
    uint8_t ser[4] = {}, ser_mode = 0, wat = 0;          // RGB640
    uint8_t sys_m = 0, sys_n = 0, sys_p = 0, sys_c = 0;  // RGB526 system PLL
    uint8_t fmt = 0, fmt_reg = 0, fmt_val = 0;           // RGB526 pixel format
    uint8_t loop_n = 0, loop_m = 0, loop_p = 0, loop_q = 0; // TVP3026/3030 loop PLL and its divider
    uint8_t tvp[7] = {}; // TVP3026/3030 latch, true colour, multiplex, clock select, palette page, general, misc control
    uint32_t polarity = 0, serial_clk = 0, fb_mode_sel = 0, mode_ctl = 0;
    uint32_t clock = 0; // kHz the PLL makes
    uint32_t multi_ap = 0, stride = 0; // two MX: GMultGLINTAperture, CPU bytes of an aperture row
};

// A surface the engine addresses: frame buffer pixels or local buffer pixels
struct Target {
    uint32_t base = 0;  // FBWindowBase / LBWindowBase in pixels
    uint32_t pitch = 0; // engine pixels of a row (of one MX)
    uint32_t cpp = 0, w = 0, h = 0;
};

// A texture in the local buffer (gl_3d.cc)
constexpr uint32_t kMaxLevels = 12; // 2048 texels
struct TexUnit {
    uint32_t unit = 0, wl = 0, hl = 0, levels = 1;
    uint32_t addr[kMaxLevels] = {}; // LB pixels
    uint32_t tam = 0, trm = 0, tcm = 0, env_color = 0, border = 0;
    bool one_d = false; // T stays 0: the level of detail of S alone
};

// Register values of a draw derived from the state, cached per state generation (gl_3d.cc)
struct Draw {
    Target fb, lb;
    bool color = false, depth = false, fog = false, tex = false;
    double zmax = 65535; // depth buffer units of 1.0
    pipe::Rect clip;
    uint32_t delta = 0, render = 0, fog_color = 0, fb_read = 0, fb_write = 0, fb_mask = ~0u, dither = 0, blend = 0,
             logic = 0, lb_read = 0, lb_write = 0, lb_format = 0, window = 0, depth_mode = 0, stencil_mode = 0,
             stencil_data = 0, alpha_test = 0, pixel_size = 0;
    TexUnit t;
};

// The chip in front of the rasterizers and the rasterizer (xf86-video-glint glint_driver.c:613-643 MultiChip)
enum class Front : uint8_t { kNone, kDelta, kGamma };
enum class Raster : uint8_t { kMx, k500tx, k300sx };
enum class Dac : uint8_t { kNone, kRgb640, kRgb526, kRgb526db, kTvp3026, kTvp3030 };

struct GlDev {
    FbDev base;
    abi::IoRing* io = nullptr;
    Front front = Front::kGamma;
    Raster raster = Raster::kMx;
    Dac dac = Dac::kNone;
    uint32_t dac_mx = 0; // the MX whose register file reaches the RAMDAC
    uint32_t sx_cpp = 0; // 300SX: bytes of the pixels FBModeSel sets, the only ones it draws (no PixelSize)
    uintptr_t mmio = 0; // Gamma or Delta BAR0 with the rasterizer register files, else the rasterizer's
    volatile uint8_t* vram = nullptr;
    uint32_t bdf = 0, irq = 0, nmx = 0;
    uint32_t mx_bar2[kMaxMx] = {}; // bus addresses of the MX frame buffer apertures
    uint64_t fb_bytes = 0, lb_bytes = 0; // all frame buffer memory, local buffer of one MX
    bool lb_z24 = true;                  // the local buffer holds 24-bit depth with 8-bit stencil
    glint::Ring ring;
    uintptr_t dma_va = 0;
    uint32_t* page_table = nullptr;
    uint32_t page_table_pa = 0;
    uint64_t sync[kMaxMx] = {}; // batches each MX reported with its Sync
    // two MX: CPU bytes of an aperture row and engine pixels of a row, from the mode
    uint32_t stride = 0, eng_pitch = 0;
    modes::ModeTiming mode;
    // 3D
    bool engine_dirty = true, engine_3d = false;
    const pipe::State* prep_st = nullptr;
    uint32_t prep_gen = 0, prep_fill = 0;
    bool prep_ok = false, prep_failed = false;
    Draw prep;
    glint::DeltaStores stores;
    uint64_t draws = 0, tris = 0, tex_uploads = 0, resets = 0;
};

extern GlDev g_gl;
inline GlDev* dev_of(FbDev* f) { return reinterpret_cast<GlDev*>(f); }
inline const GlDev* dev_of(const FbDev* f) { return reinterpret_cast<const GlDev*>(f); }
inline bool dual(const GlDev* d) { return d->nmx == 2; }
inline bool gamma(const GlDev* d) { return d->front == Front::kGamma; }
inline bool is_300sx(const GlDev* d) { return d->raster == Raster::k300sx; }
// Textures of the MX (TxBaseAddr); the 500TX's TextureBaseAddress is not implemented, the 300SX has no texture
// addressing (500TX PRM appendix E)
inline bool tex_hw(const GlDev* d) { return d->raster == Raster::kMx; }
inline bool host_setup(const GlDev* d) { return d->front == Front::kNone; }
// Largest rasterizer coordinate: the X driver keeps the 300SX within 2047 rows (sx_accel.c:252)
inline uint32_t max_coord(const GlDev* d) { return is_300sx(d) ? 2047u : kMxMaxCoord; }
inline bool ibm526(const GlDev* d) { return d->dac == Dac::kRgb526 || d->dac == Dac::kRgb526db; }
inline bool tvp(const GlDev* d) { return d->dac == Dac::kTvp3026 || d->dac == Dac::kTvp3030; }
// log2 of the bytes per RAMDAC access, the unit of the horizontal timing (Shiftbpp)
inline uint32_t dac_access(const GlDev* d) { return d->dac == Dac::kRgb640 || d->dac == Dac::kTvp3030 ? kDacAccessWide : kDacAccess; }
inline uint32_t mx_rd(const GlDev* d, uint32_t n, uint32_t reg) { return glint::r32(d->mmio, n * kMxStride + reg); }
inline void mx_wr(GlDev* d, uint32_t n, uint32_t reg, uint32_t v) { glint::w32(d->mmio, n * kMxStride + reg, v); }

inline bool room(GlDev* d, uint32_t n) { return glint::ring_room(d->ring, n); }
inline void reg(GlDev* d, uint32_t tag, uint32_t v) { glint::ring_reg(d->ring, tag, v); }

// Frame buffer surface at byte offset off with rows of pitch bytes; false if the engine cannot address it
bool fb_target(const GlDev* d, uint64_t off, uint32_t pitch, uint32_t cpp, uint32_t w, uint32_t h, Target& t);
// Local buffer pixel of a GPU-only offset
inline bool lb_addr(const GlDev* d, uint64_t off, uint32_t& addr) {
    const FbDev& b = d->base;
    if (off < b.high_start || off >= b.high_end || (off - b.high_start) % kLbPixelBytes) return false;
    return addr = static_cast<uint32_t>((off - b.high_start) / kLbPixelBytes), true;
}
// Engine pixels of a row of a surface of width w: the partial product width, the aperture's with two MX
inline uint32_t eng_pitch(const GlDev* d, uint32_t w) { return dual(d) ? (w <= d->eng_pitch ? d->eng_pitch : 0) : mx_pp_width(w); }

// driver.cc
void emit_reset(GlDev* d);
void gl_wait_idle(FbDev* self);

// gl_display.cc
bool video_regs(const GlDev* d, const modes::ModeTiming& m, uint32_t depth, uint32_t width_bytes, VideoRegs& out);
uint32_t rgb640_ref(const GlDev* d);
uint32_t dac_ref(const GlDev* d);
uint32_t rgb640_pll(uint32_t ref_khz, uint32_t khz, uint8_t& m, uint8_t& n, uint8_t& p, uint8_t& c);
uint32_t screen_pitch(uint32_t nmx, uint32_t w, uint32_t bpp, uint32_t* engine_px = nullptr);
bool gl_hw_set_mode(FbDev* self, uint32_t w, uint32_t h, uint32_t depth);
Dac dac_probe(GlDev* d);
const char* dac_name(Dac dac);

// gl_2d.cc
void gl_init_2d(FbDev& b);
bool fill(GlDev* d, const Target& t, const pipe::Rect& r, uint32_t pixel, uint32_t mask);

// gl_3d.cc
void gl_init_pipe(FbDev& b);

} // namespace fb::gl
