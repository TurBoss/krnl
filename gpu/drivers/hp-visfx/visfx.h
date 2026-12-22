// HP VISUALIZE-FX5/FX10 driver internals
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/vec.h"
#include "drivers/common/mode.h"
#include "drivers/common/tnl.h"
#include "drivers/fb_drv.h"
#include "drivers/hp-visfx/mmio.h"
#include "drivers/hp-visfx/regs.h"
#include "usr/usr.h"

namespace fb::visfx {

namespace pipe = gpu::pipe;
using abi::PipeFmt;

// A surface in card memory as the engine addresses it
struct Surface {
    uint64_t off = 0;
    uint32_t bmap = 0, fmt = kFmtImage, w = 0, h = 0, cpp = 4;
    uint64_t size = 0;
    bool valid() const { return bmap != 0; }
};

// A linear surface of the host (FbDev::pixels) with a copy on the card. Bands of 32 rows are stale (the card copy is out
// of date), the same (as of the hash, checked again after each wait for the card) or newer on the card.
constexpr uint32_t kBandRows = 32;
enum class Band : uint8_t { kStale, kSame, kCard };
struct BandState {
    Band state = Band::kStale;
    uint32_t seen = 0;          // epoch of the last hash check
    uint16_t x0 = 0, x1 = 0;    // columns the card drew, kCard
    uint64_t hash = 0;
};
constexpr int kNoSlot = -1;
struct Mirror {
    uint64_t off = 0;           // host bytes [off, off + pitch * h)
    uint32_t pitch = 0, w = 0, h = 0;
    Surface card;
    int slot = kNoSlot;         // image A (0) or B (1) of the display, else memory of vram_take
    bool own_card = false;      // card memory of vram_take
    BandState* bands = nullptr; // h / kBandRows rounded up
    uint32_t nbands = 0;
};

// A timing block as the card takes it (hp-visualize timing-encoding.md)
enum class TimingSource : uint8_t { kFlash, kRom, kSetmon, kGenerated };
struct Timing {
    uint32_t w = 0, h = 0, pll0 = 0, pll1 = 0, htim = 0, vtim = 0, output = 0, r58 = 0, r48 = 0;
    TimingSource source = TimingSource::kSetmon;
};

// Memory the card writes by DMA (read back blocks)
struct DmaBuf {
    uint8_t* va = nullptr;
    uint64_t pa = 0;
    uint32_t bytes = 0;
};

struct VisfxDev {
    FbDev base;
    abi::IoRing* ring = nullptr;
    uintptr_t regs = 0;
    uint64_t card_mem = 0;       // bytes of card memory
    uint32_t max_w = 0, max_h = 0; // the largest timing: static buffers are sized for it
    Surface statics[kStatics];
    bool dead = false, stream_pending = false;
    uint32_t fifo_free = 0, fifo_ptr = 0;
    gpu::Vec<uint32_t> cmd;      // packets for the FIFO window
    uint32_t half = 0;           // first word of a doubleword not yet stored
    bool half_valid = false;
    // Mirrors of linear surfaces
    gpu::Vec<Mirror> mirrors;
    uint32_t epoch = 1;          // bands seen in this epoch are not hashed again
    uint64_t rehash_us = 0;
    uint64_t clock = 0;
    uint32_t shown = 0;          // image buffer the display shows (attribute entry 0)
    gpu::Vec<uint64_t> zs_painted; // depth BOs whose gate planes are set
    // Display
    gpu::Vec<Timing> timings;
    int cur_timing = -1;
    uint32_t width = 0, height = 0, cfg_outputs = 0;
    modes::EdidInfo edid;
    bool have_edid = false, cursor_on = false;
    int32_t cur_hot_x = 0, cur_hot_y = 0;
    DmaBuf dma;
    bool dma_on = false, dma_failed = false;
    // 3D: what the card holds of the last draw
    bool gl_ready = false, in_3d = false, tex_used = false, zbind_moved = false;
    uint32_t tex_env = 0;
    // Counters
    uint64_t fills = 0, copies = 0, uploads = 0, downloads = 0, up_bytes = 0, down_bytes = 0, triangles = 0, draws = 0;
    uint64_t flips = 0, lockups = 0, packets = 0, commits = 0, hashes = 0, dma_blocks = 0;
};

extern VisfxDev g_visfx;
inline VisfxDev* dev_of(FbDev* self) { return reinterpret_cast<VisfxDev*>(self); }
inline const VisfxDev* dev_of(const FbDev* self) { return reinterpret_cast<const VisfxDev*>(self); }

// driver.cc: registers, the command stream and the engine
inline uint32_t rd(const VisfxDev* d, uint32_t reg) { return r32(d->regs, reg); }
uint64_t now_us(VisfxDev* d);
void sleep_ms(VisfxDev* d, uint32_t ms);
bool reserve(VisfxDev* d, uint32_t words);
void wr(VisfxDev* d, uint32_t reg, uint32_t v); // a direct store, counted in the FIFO
void wr_sys(VisfxDev* d, uint32_t reg, uint32_t v);
void put(VisfxDev* d, uint32_t reg, uint32_t v); // packets of the stream
void put_n(VisfxDev* d, uint32_t reg, const uint32_t* v, uint32_t n);
void put_rep(VisfxDev* d, uint32_t reg, const uint32_t* v, uint32_t n);
void commit(VisfxDev* d);
bool wait_idle(VisfxDev* d);
bool drain(VisfxDev* d); // the stream done: direct stores and loads may follow
void lost(VisfxDev* d, const char* what);
uint32_t flash_rd(const VisfxDev* d, uint32_t off);
bool hw_init(VisfxDev* d);
bool sti_reg_write(VisfxDev* d, uint32_t reg, uint32_t v); // STI op 3: bracketed unless the video state is latched
void visfx_hooks(VisfxDev* d);
void visfx_reset(VisfxDev* d);
bool card_setup(VisfxDev* d); // memory size, static buffers, engine and display layout

// visfx_mem.cc: card surfaces, transfers and the mirrors
bool make_surface(SurfType type, uint32_t cpp, uint32_t w, uint32_t h, uint64_t off, Surface& s);
void fill(VisfxDev* d, const Surface& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel, uint32_t pmask);
void copy(VisfxDev* d, const Surface& dst, uint32_t dx, uint32_t dy, const Surface& src, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h);
void upload(VisfxDev* d, const Surface& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t* src, uint32_t pitch);
bool download(VisfxDev* d, const Surface& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* dst, uint32_t pitch);
uint8_t* host(VisfxDev* d, uint64_t off);
int holder(const VisfxDev* d, uint32_t slot); // mirror index, kNoSlot: none
uint32_t pitch_w(const VisfxDev* d, uint32_t w); // card width of a surface: screen-wide ones as the image buffers
Mirror* mirror_find(VisfxDev* d, uint64_t off, uint32_t pitch);
bool mirror_card(VisfxDev* d, Mirror& m);
void mirror_sync_rows(VisfxDev* d, Mirror& m, uint32_t y0, uint32_t y1);
Mirror* mirror_get(VisfxDev* d, uint64_t off, uint32_t pitch, uint32_t w, uint32_t h);
bool mirror_prepare(VisfxDev* d, Mirror& m, uint32_t y0, uint32_t y1);
void mirror_drawn(VisfxDev* d, Mirror& m, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1);
void mirror_sync(VisfxDev* d, Mirror& m); // card bands to the host
void mirror_drop(VisfxDev* d, uint32_t i);
void mirrors_free(VisfxDev* d, uint64_t off, uint64_t bytes);
bool slot_take(VisfxDev* d, Mirror* m, uint32_t slot);
void sync_all(VisfxDev* d);
bool dma_init(VisfxDev* d);
bool dma_enable(VisfxDev* d, bool on);
bool dma_download(VisfxDev* d, const Surface& s, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* dst, uint32_t pitch);
void end_3d(VisfxDev* d);
uint64_t band_hash(const uint8_t* p, uint32_t pitch, uint32_t rows, uint32_t bytes);

// visfx_2d.cc
void init_2d(FbDev& b);

// visfx_display.cc
bool display_init(VisfxDev* d);
bool visfx_hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth);
bool visfx_hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync);
void show(VisfxDev* d, uint32_t slot);
void timings_init(VisfxDev* d);
bool gen_timing(uint32_t w, uint32_t h, uint32_t rate, Timing& t);
uint32_t timing_clock(const Timing& t); // kHz
bool timing_mode(const Timing& t, modes::ModeTiming& m);
bool pll_program(VisfxDev* d, uint32_t p0, uint32_t p1);
bool ddc_read_edid(VisfxDev* d, gpu::Vec<uint8_t>& out);

// visfx_3d.cc
void init_pipe(FbDev& b);

} // namespace fb::visfx
