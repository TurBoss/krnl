// SGI O2 CRIME graphics driver internals: rendering engine (RE) and GBE display on unified memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/ring.h"
#include "core/vec.h"
#include "drivers/common/mode.h"
#include "drivers/fb_drv.h"
#include "drivers/sgi-crime/mmio.h"
#include "drivers/sgi-crime/regs.h"

namespace fb::crime {

// GBE timing of a mode (gbefb struct gbe_timing_info): blank and sync edges as programmed, PLL factors
struct Timing {
    uint32_t width = 0, height = 0, htotal = 0, vtotal = 0;
    uint32_t hblank_start = 0, hblank_end = 0, hsync_start = 0, hsync_end = 0;
    uint32_t vblank_start = 0, vblank_end = 0, vsync_start = 0, vsync_end = 0;
    uint32_t pll_m = 0, pll_n = 0, pll_p = 0;
    uint32_t clock_khz = 0; // what the PLL makes
    uint16_t flags = 0;     // modes::kMode* sync polarities
};

// A frame the GBE scans: its tile list and geometry
struct Frame {
    uint32_t size_tile = 0, size_pixel = 0, wid = 0;
    uint32_t list_slot = 0;
};

// A framebuffer TLB's map: the tile grid of a colour buffer
struct Bound {
    uint64_t off = ~0ull;
    uint32_t cols = 0, rows = 0;
};

struct CrimeDev {
    FbDev base;
    abi::IoRing* ring = nullptr;
    uintptr_t mmio = 0; // RE, GBE at kGbe above
    uint32_t revision = 0;
    bool flat_panel = false;

    // Pool: 64 KiB tiles of main memory, one uncached mapping behind base.pixels; tile_dev the device address of each
    uint32_t pool_shm = 0;
    uint64_t pool_bytes = 0;
    gpu::Vec<uint32_t> tile_dev;
    uint64_t scratch_off = 0; // a tile for everything the TLBs do not map
    uint64_t list_off = 0;    // a tile of GBE tile lists, kListSlots of 512 bytes
    uint32_t list_next = 0;

    // Display
    bool on = false;
    Timing timing;
    modes::ModeTiming mode;
    Frame frame;
    uint32_t frm_control = 0;
    uint64_t shown_off = 0;
    bool shown_tiled = false;
    gpu::Vec<uint8_t> edid;
    modes::EdidInfo edid_info;

    // Cursor: 32 x 32 2-bit glyph and three colours
    uint32_t crs_glyph[64] = {}, crs_cmap[3] = {};
    int32_t crs_hot_x = 0, crs_hot_y = 0;
    bool crs_loaded = false, crs_on = false;

    // Rendering engine: polled, completion is the idle engine
    uint32_t intf_ctl = kIntfCtl, fifo_full = 20, room = 0;
    uint64_t seq = 0, done = 0;
    uint32_t resets = 0, lockups = 0;
    bool re_ok = false;
    Bound bound[3]; // TLB A (destination), B (source), C (depth and stencil)
    uint32_t drawmode = ~0u; // of the pixel pipe, ~0: not known
    uint64_t tex_bound = ~0ull; // texture the texture TLB maps
    uint32_t tex_tiles = 0;
    gpu::Vec<uint32_t> zs_rows; // depth words of a read or write
    gpu::Vec<void*> views;      // TexelView records of crime_3d.cc
    uint32_t views_used = 0;
    gpu::Vec<uint8_t> stencil_saved; // the stencil bytes under a draw stippled through the stencil
    uint64_t tris = 0, draws = 0;
    uint64_t stencil_stipples = 0, stencil_stipple_px = 0, stencil_stipples_shared = 0, stencil_stipples_noted = 0; // with a bit beside GL's stencil test, without // such draws, the pixels of their boxes
    uint64_t sum_passes = 0, sum_groups = 0; // triangles drawn with a secondary colour pass, groups of their pass pairs
    gpu::Vec<int32_t> sum_boxes;              // pixel boxes of a group, x0 y0 x1 y1 each
};

constexpr uint32_t kTiling = 1; // ColorSurf::tiling of buffers in CRIME tiles
constexpr uint32_t kListSlots = kTileBytes / kGbeListAlign;
constexpr uint64_t kPoolDefault = 32ull << 20, kPoolMin = 8ull << 20;
constexpr uint64_t kDevLimit = uint64_t{kTileIdMask + 1} << kTileShift; // 512 MiB that 13-bit tile IDs reach
constexpr uint32_t kMaxClockKhz = 220000; // the PLL's VCO limit, gbefb compute_gbe_timing

extern CrimeDev g_crime;
inline CrimeDev* dev_of(FbDev* b) { return reinterpret_cast<CrimeDev*>(b); }
inline const CrimeDev* dev_of(const FbDev* b) { return reinterpret_cast<const CrimeDev*>(b); }

inline uint32_t re_r32(const CrimeDev* d, uint32_t off) { return r32(d->mmio, off); }
inline void re_w32(const CrimeDev* d, uint32_t off, uint32_t v) { w32(d->mmio, off, v); }
inline void re_w64(const CrimeDev* d, uint32_t off, uint64_t v) { w64(d->mmio, off, v); }
inline uint32_t gbe_r32(const CrimeDev* d, uint32_t off) { return r32(d->mmio, kGbe + off); }
inline void gbe_w32(const CrimeDev* d, uint32_t off, uint32_t v) { w32(d->mmio, kGbe + off, v); }

inline uint8_t* pool(const CrimeDev* d, uint64_t off) {
    return reinterpret_cast<uint8_t*>(const_cast<uint32_t*>(d->base.pixels)) + off;
}
// The tile ID of the tile at a pool offset, as the TLBs (with kTlbIdValid) and GBE lists take it
inline uint16_t tile_id(const CrimeDev* d, uint64_t off) { return static_cast<uint16_t>(d->tile_dev[off >> kTileShift] >> kTileShift); }

uint64_t now_us(CrimeDev* d);
void sleep_us(CrimeDev* d, uint32_t us);
void delay_us(CrimeDev* d, uint32_t us);

// Rendering engine (driver.cc)
bool re_reset(CrimeDev* d);
bool re_wait_idle(CrimeDev* d);
bool re_fifo(CrimeDev* d, uint32_t n);
void re_load_scratch_tlbs(CrimeDev* d);
void hw_wait_idle_hook(FbDev* self);

// Tiled colour buffers and 2D (crime_2d.cc)
bool tlb_bind(CrimeDev* d, uint32_t tlb, const ColorSurf& c);
void init_2d(CrimeDev* d);
void init_3d(CrimeDev* d); // crime_3d.cc

// Display (crime_display.cc)
int32_t gbe_pll(uint32_t revision, int32_t pixclock_ps, Timing& t);
bool timing_of(const CrimeDev* d, const modes::ModeTiming& m, Timing& t);
bool usable(const CrimeDev* d, const modes::ModeTiming& m);
void gbe_turn_off(CrimeDev* d);
void gbe_turn_on(CrimeDev* d);
void gbe_set_timing(CrimeDev* d, const Timing& t);
bool linear_frame(CrimeDev* d, uint64_t off, uint32_t width, uint32_t height, uint32_t bpp, Frame& f);
bool tiled_frame(CrimeDev* d, uint64_t off, uint32_t cols, uint32_t width, uint32_t height, uint32_t bpp, Frame& f);
bool frame_show(CrimeDev* d, const Frame& f, bool vsync);
bool display_init(CrimeDev* d);
modes::ModeTiming flat_panel_mode();

} // namespace fb::crime
