// Internal state of the 3dfx Voodoo driver: Voodoo Graphics, Voodoo2, Banshee, Voodoo3 and VSA-100
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/cursor.h"
#include "abi/drm.h"
#include "common/klog.h"
#include "drivers/common/edid.h"
#include "drivers/common/mode.h"
#include "drivers/common/vga_io.h"
#include "drivers/fb_drv.h"
#include "drivers/3dfx-voodoo/mmio.h"
#include "drivers/3dfx-voodoo/regs.h"
#include "drivers/3dfx-voodoo/sst_regs.h"
#include "drivers/3dfx-voodoo/state.h"

namespace fb::voodoo {

enum class Chip : uint8_t { kBanshee, kVoodoo3, kVsa100, kSst1, kCvg };

enum class SstDac : uint8_t { kNone, kIcs5342, kAtt20c409, kTvp3409 };
inline constexpr uint32_t kSstGammaSize = 33; // entry 32 ends the interpolation of the top values

// Voodoo Graphics and Voodoo2 in gpu-srv's offsets: the LFB view of colour buffer 0 from 0 (the screen), buffer b of
// the mode as a BO at sst_slot(b) (2: aux), TMU memory as the GPU-only heap from kSstTexBase (TMU address 0)
inline constexpr uint64_t kSstSlotBase = 2u << 20, kSstSlotSpan = 2u << 20, kSstTexBase = 8u << 20;
inline constexpr uint32_t kSstTexReserve = 4096; // the texture idle TMUs sample, at TMU address 0
inline constexpr uint32_t kSstTiling = 2;        // ColorSurf::tiling of a colour buffer of the mode
inline constexpr uint64_t sst_slot(uint32_t b) { return kSstSlotBase + uint64_t{b} * kSstSlotSpan; }

// Voodoo Graphics: the packet the shared code writes, executed as register and texture port writes
struct SstDirect {
    uint32_t left = 0, kind = 0, reg = 0, chip = 0, mask = 0, addr = 0;
    uint32_t free = 0; // PCI FIFO entries known free
    bool inc = false, base = false;
};

// Voodoo Graphics and Voodoo2: the chip set up by the driver, three fixed buffers of the mode in frame buffer memory
struct SstState {
    uint32_t bdf = 0;
    SstDac dac = SstDac::kNone;
    uint32_t grxclk = 0;   // MHz
    uint32_t fbiinit6 = 0; // write only, shadowed
    uint32_t tmuinit0[2] = {}, tmuinit1[2] = {};
    uint32_t tmu_config = 0;
    uint32_t tmu_size[2] = {}; // bytes of texture memory per TMU
    uint32_t fb_size = 0;      // bytes of frame buffer memory
    modes::ModeTiming mode;    // hdisplay 0: none
    uint32_t mem_offset = 0;   // 4 KiB pages per buffer (fbiInit2 video buffer offset)
    uint32_t tiles = 0;        // 32x32 tiles in x, even
    uint32_t front = 0;        // physical colour buffer in the front role
    uint32_t lfbmode = ~0u;    // last lfbMode written, ~0 unknown
    uint32_t gamma[kSstGammaSize] = {};
    bool relay = false;     // the Voodoo drives the monitor, not the VGA card passed through
    bool console = false;   // voodoo=1: the monitor from the first mode set on, else from a client's first show or draw
    uint32_t placed = 0;    // bit b: buffer b is a BO of gpu-srv
    SstDirect direct;
};

// A run of the ring the engine executes after one bump
struct Batch {
    uint32_t start = 0, end = 0, ndw = 0; // dword indices into the ring, ndw with a jump at the end of the ring
};

// A range of video memory the 3D engine wrote since the last texel cache flush
struct Written {
    uint64_t off = 0, end = 0;
};

enum class Engine : uint8_t { kNone, k2d, k3d };

struct VoodooDev {
    FbDev base; // first: the hooks get it
    abi::IoRing* ring = nullptr;
    uintptr_t mmio = 0;
    vga::Io vga;
    Chip chip = Chip::kBanshee;
    uint16_t device = 0;
    uint8_t rev = 0;
    uint32_t tmus = 1;
    uint32_t max_clock = 270000; // kHz of the pixel clock
    uint64_t vram_size = 0;      // of the board, the end of it holds the ring

    // Command FIFO 0 in video memory, written through the aperture
    uint32_t ring_off = 0, ring_dw = 0;
    uint32_t wptr = 0;                      // next dword to write
    uint32_t batch_start = 0, batch_ndw = 0; // of the batch being built
    Engine engine = Engine::kNone;           // of the batch being built: 2D and 3D batches run one after the other
    gpu::Vec<Batch> queue;                   // batches not started yet after head
    uint32_t queue_head = 0;
    uint64_t seq_queued = 0, seq_emitted = 0, seq_retired = 0;
    Batch running;
    uint32_t last_rdptr = 0;
    uint64_t progress_us = 0;
    bool fifo_installed = false;
    bool swizzle = false; // BE: the aperture byte swaps (miscInit0), so ring words are written in CPU order
    uint32_t null_tex = 0; // VRAM of an A8 texture of zeros idle units sample

    // Register values of the 3D engine as last sent (per chip: FBI, TMU0, TMU1)
    uint32_t shadow[3][kRegs3d] = {};
    uint64_t shadow_valid[3][kRegs3d / 64] = {};
    bool tex_dirty = true; // the CPU or the 2D engine wrote video memory since the last texel cache flush
    gpu::Vec<Written> written;
    uint32_t texbase[2] = {};
    const pipe::State* prep_st = nullptr; // draw_tris: the state prepared last
    uint64_t prep_gen = 0;
    bool prep_fill = false, prep_ok = false, prep_failed = false;
    Draw3d prep;
    gpu::Vec<uint32_t> vtx_buf; // packet 3 of up to 15 vertices
    bool tile_zs = true;        // new depth buffers of windows in tiles (`set tile_zs`)
    gpu::Vec<uint8_t> view;     // linear rows of a colour buffer in tiles for the CPU

    // Display
    modes::EdidInfo edid;
    uint32_t scanout_off = 0, queued_off = 0;
    bool flip_queued = false;
    uint32_t cur_off = 0; // hardware cursor pattern
    bool cursor_ready = false;
    uint32_t cursor_hot_x = 0, cursor_hot_y = 0;
    uint32_t vidproc = 0;
    bool doubled = false; // 2X mode: horizontal timings halved
    bool shown_tiled = false;

    SstState sst;
};

inline VoodooDev* dev_of(FbDev* b) { return reinterpret_cast<VoodooDev*>(b); }
inline const VoodooDev* dev_of(const FbDev* b) { return reinterpret_cast<const VoodooDev*>(b); }
inline bool is_vsa(const VoodooDev* d) { return d->chip == Chip::kVsa100; }
inline bool is_sst(const VoodooDev* d) { return d->chip == Chip::kSst1 || d->chip == Chip::kCvg; }
inline bool is_cvg(const VoodooDev* d) { return d->chip == Chip::kCvg; }

// A pixel through the aperture, in accesses of its size
inline void px_io(volatile uint8_t* px, uint8_t* mem, uint32_t cpp, bool write) {
    if (cpp == 2) {
        uint16_t v;
        if (write) {
            __builtin_memcpy(&v, mem, 2);
            *reinterpret_cast<volatile uint16_t*>(px) = v;
        } else {
            v = *reinterpret_cast<volatile uint16_t*>(px);
            __builtin_memcpy(mem, &v, 2);
        }
    } else if (cpp == 4) {
        uint32_t v;
        if (write) {
            __builtin_memcpy(&v, mem, 4);
            *reinterpret_cast<volatile uint32_t*>(px) = v;
        } else {
            v = *reinterpret_cast<volatile uint32_t*>(px);
            __builtin_memcpy(mem, &v, 4);
        }
    } else if (write) {
        *px = *mem;
    } else {
        *mem = *px;
    }
}

// Video memory of the 2D engine: linear rows of pitch bytes or tiles of a page aligned buffer, pitch / 128 tiles apart
struct Plane {
    uint64_t off = 0;
    uint32_t pitch = 0;
    bool tiled = false;
};

extern VoodooDev g_voodoo;

bool ring_begin(VoodooDev* d, Engine e, uint32_t ndw);
void ring_write(VoodooDev* d, const uint32_t* v, uint32_t n);

// --- 3D register writes through the shadow of the last values sent ---
inline constexpr uint32_t kFbi = 0, kTmu0 = 1; // shadow index, TMU1 follows TMU0
inline constexpr uint32_t kChipOf[3] = {kChipFbi, kChipTmu0, kChipTmu1};
// Room for every register of a draw: two dwords each, the fog table and the texel cache flush
inline constexpr uint32_t kStateDw = 2 * (25 + 2 * 6 + kFogTableRegs) + 2 * 6 * 2 + 2;

struct Regs {
    VoodooDev* d;
    uint32_t buf[kStateDw] = {};
    uint32_t n = 0;
    void put(uint32_t unit, uint32_t reg, uint32_t v, bool force = false) {
        uint64_t& valid = d->shadow_valid[unit][reg >> 6];
        const uint64_t bit = uint64_t{1} << (reg & 63u);
        if (!force && (valid & bit) && d->shadow[unit][reg] == v) return;
        valid |= bit, d->shadow[unit][reg] = v;
        buf[n++] = pkt1(reg, 1, kChipOf[unit]), buf[n++] = v;
    }
    void raw(uint32_t a, uint32_t b) { buf[n++] = a, buf[n++] = b; }
    bool send() {
        if (!n) return true;
        if (!ring_begin(d, Engine::k3d, n)) return false;
        ring_write(d, buf, n);
        return true;
    }
};

// driver.cc: the command FIFO
void ring_put(VoodooDev* d, uint32_t v);
bool ring_kick(VoodooDev* d);
bool ring_poll(VoodooDev* d);
bool ring_wait(VoodooDev* d, uint64_t seq);
void engine_reset(VoodooDev* d);
void fifo_install(VoodooDev* d, uint32_t start);
bool hw_idle(VoodooDev* d);
void vd_wait_idle(FbDev* self);
void vd_vram_free(FbDev* self, uint64_t off, uint64_t bytes);
uint64_t vd_fence(FbDev* self);
bool vd_fence_passed(FbDev* self, uint64_t token);
void vd_flush(FbDev* self);
bool vd_work(FbDev* self, uint32_t n, GpuWork& w);
void vd_status(FbDev* self, gpu::Vec<char>& out);
uint64_t probe_vram(VoodooDev* d, uint64_t bar);
uint32_t chip_max_clock(Chip c, uint16_t device, uint8_t rev);

// voodoo_display.cc
uint32_t pll_value(uint32_t khz, uint32_t* got = nullptr);
bool vd_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth);
bool vd_set_scanout(FbDev* self, uint32_t vram_off, bool vsync);
bool show_tiled(VoodooDev* d, uint32_t off, uint32_t tiles, bool vsync);
bool vd_cursor_set(FbDev* self, const uint32_t* argb64x64, uint32_t hot_x, uint32_t hot_y);
bool vd_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible);
void read_edid(VoodooDev* d);
extern const i2c::BitBangOps kDdcOps;

// sst_init.cc: Voodoo Graphics and Voodoo2 chip setup
bool sst_init(VoodooDev* d);
bool sst_idle(VoodooDev* d);
bool sst_mode_fits(const VoodooDev* d, const modes::ModeTiming& m);
bool sst_apply_mode(VoodooDev* d, const modes::ModeTiming* m);
void sst_relay(VoodooDev* d, bool voodoo);
void sst_shutdown(VoodooDev* d);
uint32_t sst_tiles(uint32_t width);
uint32_t sst_mem_offset(uint32_t width, uint32_t height);
int32_t sst_calc_pll(uint32_t khz, uint32_t& m, uint32_t& n, uint32_t& p);
void sst_lfb_mode(VoodooDev* d, uint32_t mode, bool wait = true);

void sst_lfb_view(VoodooDev* d, uint32_t buf, bool wait);
void sst_relay_take(VoodooDev* d);
void sst_direct_put(VoodooDev* d, uint32_t v);
void sst_relay_release(VoodooDev* d);
uint32_t sst_role(const VoodooDev* d, uint32_t buf);

// sst_display.cc
FbDev* sst_probe(abi::IoRing& ring, const abi::PciDevInfo& pinfo);
FbDev* sst_open(VoodooDev& d);
void sst_fifo_install(VoodooDev* d, uint32_t start);
void sst_fifo_off(VoodooDev* d);
bool sst_reset(VoodooDev* d);
bool sst_fill(FbDev* self, uint32_t dst, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t px);
bool sst_blit(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h);
bool sst_fill_area(FbDev* self, const Area& a, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel);
bool sst_copy_area(FbDev* self, const Area& a, const Area& b, uint32_t w, uint32_t h, uint32_t bytes);
bool sst_blt_fill(VoodooDev* d, uint32_t buf, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel);
bool sst_blt_copy(VoodooDev* d, uint32_t dbuf, uint32_t dx, uint32_t dy, uint32_t sbuf, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h);

// sst_3d.cc: the fixed buffers of Voodoo Graphics and Voodoo2 as BOs, their 3D engine through the shared state
bool sst_targets(VoodooDev* d, const pipe::State& st, Draw3d& p, DrawTargets& t, bool& failed);
bool sst_sampled(const VoodooDev* d, const pipe::Texture& t);
bool sst_tex_regs(VoodooDev* d, const pipe::TexBinding& b, uint32_t tc, uint32_t tca, TmuRegs& r);
TmuRegs sst_idle_tmu(const VoodooDev* d);
bool sst_show(VoodooDev* d, uint32_t buf, bool vsync);
void sst_init_pipe(VoodooDev* d);

// voodoo_2d.cc
bool vd_fill_area(FbDev* self, const Area& dst, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel);
bool vd_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes);
bool vd_fill_rect(FbDev* self, uint32_t dst, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb);
bool vd_blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w,
                uint32_t h);
bool fill_2d(VoodooDev* d, const Plane& p, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t cpp, uint32_t pixel);
bool copy_2d(VoodooDev* d, const Plane& dst, uint32_t dx, uint32_t dy, const Plane& src, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h,
             uint32_t cpp, bool flip_y);
bool vd_color_2d(FbDev* self, const ColorOp& op);

// voodoo_3d.cc
void init_pipe(VoodooDev* d);
bool vd_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b);
bool vd_pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& c);
void invalidate_3d(VoodooDev* d);
void note_written(VoodooDev* d, uint64_t off, uint64_t bytes);

// voodoo_tiles.cc: buffers in tiles
bool tiled_rows(VoodooDev* d, uint64_t base, uint32_t stride, uint32_t cpp, const pipe::Rect& r, uint8_t* out, uint32_t pitch, bool write);
void init_tiles(VoodooDev* d);

} // namespace fb::voodoo
