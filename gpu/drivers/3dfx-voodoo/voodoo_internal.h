// Internal state of the 3dfx Voodoo Banshee, Voodoo3 and VSA-100 driver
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
#include "drivers/3dfx-voodoo/state.h"

namespace fb::voodoo {

enum class Chip : uint8_t { kBanshee, kVoodoo3, kVsa100 };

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

    // Display
    modes::EdidInfo edid;
    uint32_t scanout_off = 0, queued_off = 0;
    bool flip_queued = false;
    uint32_t cur_off = 0; // hardware cursor pattern
    bool cursor_ready = false;
    uint32_t cursor_hot_x = 0, cursor_hot_y = 0;
    uint32_t vidproc = 0;
    bool doubled = false; // 2X mode: horizontal timings halved
};

inline VoodooDev* dev_of(FbDev* b) { return reinterpret_cast<VoodooDev*>(b); }
inline const VoodooDev* dev_of(const FbDev* b) { return reinterpret_cast<const VoodooDev*>(b); }
inline bool is_vsa(const VoodooDev* d) { return d->chip == Chip::kVsa100; }

extern VoodooDev g_voodoo;

// driver.cc: the command FIFO
bool ring_begin(VoodooDev* d, Engine e, uint32_t ndw);
void ring_put(VoodooDev* d, uint32_t v);
void ring_write(VoodooDev* d, const uint32_t* v, uint32_t n);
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
bool vd_cursor_set(FbDev* self, const uint32_t* argb64x64, uint32_t hot_x, uint32_t hot_y);
bool vd_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible);
void read_edid(VoodooDev* d);
extern const i2c::BitBangOps kDdcOps;

// voodoo_2d.cc
bool vd_fill_area(FbDev* self, const Area& dst, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel);
bool vd_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes);
bool vd_fill_rect(FbDev* self, uint32_t dst, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb);
bool vd_blit_2d(FbDev* self, uint32_t dst, uint32_t src, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w,
                uint32_t h);
bool copy_2d(VoodooDev* d, uint64_t dst, uint32_t dpitch, uint32_t dx, uint32_t dy, uint64_t src, uint32_t spitch, uint32_t sx, uint32_t sy,
             uint32_t w, uint32_t h, uint32_t cpp, bool flip_y);

// voodoo_3d.cc
void init_pipe(VoodooDev* d);
bool vd_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b);
bool vd_pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& c);
void invalidate_3d(VoodooDev* d);
void note_written(VoodooDev* d, uint64_t off, uint64_t bytes);

} // namespace fb::voodoo
