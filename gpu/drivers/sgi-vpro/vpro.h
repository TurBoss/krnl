// SGI VPro (Odyssey, Octane V6/V8/V10/V12) driver internals
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/vec.h"
#include "drivers/common/tnl.h"
#include "drivers/fb_drv.h"
#include "drivers/sgi-vpro/mmio.h"
#include "drivers/sgi-vpro/regs.h"
#include "drivers/sgi-vpro/vpro_vtg.h"

namespace fb::vpro {

namespace pipe = gpu::pipe;
using abi::PipeFmt;

// Host memory the board reaches by DMA, contiguous
struct DmaBuf {
    uint8_t* va = nullptr;
    uint64_t bus = 0;
    uint32_t bytes = 0;
};

// A host surface a board object holds: colour rows top-down, or depth and stencil in the driver's layout
struct Cache {
    bool used = false;
    uint64_t off = 0; // in host memory
    uint32_t pitch = 0, w = 0, h = 0;
    PipeFmt fmt = PipeFmt::kNone;
    uint32_t dx0 = 0, dy0 = 0, dx1 = 0, dy1 = 0; // rectangle the board holds newer than the host
    uint32_t vy0 = 0, vy1 = 0;                   // rows current on the board
    uint64_t end() const { return off + uint64_t{pitch} * h; }
    bool dirty() const { return dx0 < dx1 && dy0 < dy1; }
    void clean() { dx0 = dy0 = dx1 = dy1 = 0; }
    void touch(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
        if (!dirty()) dx0 = x0, dy0 = y0, dx1 = x1, dy1 = y1;
        else dx0 = x0 < dx0 ? x0 : dx0, dy0 = y0 < dy0 ? y0 : dy0, dx1 = x1 > dx1 ? x1 : dx1, dy1 = y1 > dy1 ? y1 : dy1;
    }
};

// Board memory of 8-byte pixels, RGBA8 colour and Z24S8: the display set's main layer or a pool object of the same
// layout (the X server's pixmaps and GL's pbuffers)
struct Obj {
    bool live = false, main = false;
    uint32_t base = 0, units = 0;           // board units
    uint32_t pitch16 = 0, w = 0, h = 0;     // tile columns, pixels it holds
    Cache color, zs;
    bool z_ok = false, s_ok = false; // the board holds the depth, the stencil of zs
    uint64_t used_at = 0;
};

// A texture on the board: the levels from the base level on as RGBA8 texels in 16x16 tiles
struct TexObj {
    bool live = false, loaded = false;
    uint64_t off = 0, bytes = 0; // host backing of the gpu-srv texture
    PipeFmt fmt = PipeFmt::kNone;
    uint32_t w = 0, h = 0, levels = 0, first = 0, count = 0; // the texture, its levels on the board
    uint32_t base = 0, units = 0;
    uint32_t level_at[kTexLevels] = {}; // board units of each level from base, one level table entry each
    uint64_t used_at = 0;
};

// The 3D words the board holds (valid: all of them)
struct Hw3d {
    bool valid = false, tables = false;
    int32_t ge = -1; // GE program: 0 untextured, 1 textured
    uint32_t enables = 0, enables2 = 0, depthfunc = 0, stencil = 0, alpha = 0, logicop = 0, blend[3] = {}, masks = 0;
    uint32_t scissor[2] = {}, height = 0, stipple[32] = {}, texenv[5] = {}, texsetup[7] = {}, tex13[4] = {};
    uint32_t level[kTexLevels][3] = {};
};

// A free run of board units
struct Extent {
    uint32_t base = 0, units = 0;
};

// Host pixels of a transfer: offset in the host memory behind FbDev::pixels, or in the staging buffer
struct HostRows {
    bool stage = false;
    uint64_t off = 0;
    uint32_t pitch = 0;
};

// One pixel transfer between a board object and host rows (descriptor words of Linux odsy_xfer_desc)
struct Xfer {
    uint32_t board = 0;          // board base units, or a GL buffer code
    uint32_t pitch16 = 0, x = 0, y = 0, w = 0, h = 0;
    uint32_t fmt = 0, dir = 0;
    bool bottom_up = false;      // GL buffer codes: bands named from the bottom
};

struct VproDev {
    FbDev base;
    abi::IoRing* ring = nullptr;
    uintptr_t mmio = 0;
    // Board
    uint32_t widget_id = 0, strap = 0, rev = 0, buzz_major = 0, buzz_minor = 0;
    uint64_t mem_bytes = 0;
    const char* model = "VPro";
    bool dead = false;
    // Host memory behind FbDev::pixels, the board's addresses of its pages
    uint32_t host_shm = 0, page = 4096;
    gpu::Vec<uint64_t> host_bus;
    // DMA buffers: host write region (fences), descriptors, staging
    DmaBuf hwr_mem, desc, stage;
    volatile uint16_t* hwr = nullptr;
    uint64_t hwr_bus = 0;
    uint64_t emitted = 0, retired = 0;
    bool direct_dma = false; // host orders of RGBA and BGRA bytes without staging (untraced words)
    // Command words not yet on the kernel port
    gpu::Vec<uint32_t> cmd;
    // Display set
    uint32_t scan_base = kFbBase, scan_pitch16 = 0, scan_depth = 2, ovl_base = 0, prom_w = 0, prom_h = 0;
    uint32_t cur_w = 0, cur_h = 0;
    uint32_t pool_base = 0, pool_end = 0;
    gpu::Vec<Extent> free;
    gpu::Vec<Obj> objs; // [0] the main layer
    gpu::Vec<TexObj> texs;
    uint64_t clock = 0;
    uint64_t shown_off = 0;
    bool shown = false;
    // Board state the driver set last
    uint32_t sel_d = ~0u, sel_m = 0;
    bool sel_clip = false;
    uint32_t cur_buf[4] = {~0u, 0, 0, 0};
    bool state_3d = false;
    Hw3d hw;
    uint32_t max_tex = 512;
    // Display
    Vtg vtg;
    bool vtg_valid = false, keep_prom = true, blanked = false, dac_valid = false;
    uint32_t dac = 0;
    uint32_t i2c_shadow[2] = {};
    gpu::Vec<uint8_t> edid;
    uint32_t cur_image[128] = {}, cur_mask[64] = {}, cur_color[kCursorColors] = {};
    bool cur_loaded = false, cur_on = false, cur_once = false;
    int32_t cur_hot_x = 0, cur_hot_y = 0;
    // Counters
    uint64_t fills = 0, copies = 0, monos = 0, uploads = 0, readbacks = 0, up_bytes = 0, rb_bytes = 0, triangles = 0, clears = 0;
};

extern VproDev g_vpro;
inline VproDev* dev_of(FbDev* self) { return reinterpret_cast<VproDev*>(self); }

// driver.cc: registers, ports, fences, board memory
inline uint32_t rd(const VproDev* d, uint32_t off) { return r32(d->mmio, off); }
inline void wr(VproDev* d, uint32_t off, uint32_t v) { w32(d->mmio, off, v); }
uint64_t now_us(VproDev* d);
void sleep_us(VproDev* d, uint32_t us);
void fault(VproDev* d, const char* what);
bool poll_level(VproDev* d);
bool kport_write(VproDev* d, const uint32_t* w, uint32_t n);
bool dbe_write(VproDev* d, uint32_t reg, uint32_t v);
bool dbe_op7(VproDev* d, uint32_t reg, uint32_t v);
bool dbe_stream(VproDev* d, const uint32_t* w, uint32_t n);
uint32_t dbe_read(VproDev* d, uint32_t reg);
template <typename... A> void put(VproDev* d, A... w) { (d->cmd.push(static_cast<uint32_t>(w)), ...); }
template <uint32_t N> void put_n(VproDev* d, const uint32_t (&w)[N]) { d->cmd.append(w, N); }
bool submit(VproDev* d);                   // the command words to the kernel port
uint64_t fence(VproDev* d);                // submits, then the token
bool fence_wait(VproDev* d, uint64_t seq); // false: board hung
bool idle(VproDev* d);
bool board_alloc(VproDev* d, uint32_t units, uint32_t align, uint32_t& base);
void board_free(VproDev* d, uint32_t base, uint32_t units);
uint8_t* host(VproDev* d, uint64_t off);
bool setup(VproDev* d); // board state after probe; the test calls it with a model
void hw_wait_idle_hook(FbDev* self);
void hw_flush_hook(FbDev* self);

// vpro_dma.cc: pixel DMA
bool dma(VproDev* d, const Xfer& x, const HostRows& h); // waits for completion; rmw directions in column strips
// Colour rows of an object to and from a host surface, converted through the staging buffer where needed
bool put_color(VproDev* d, const Obj& o, const uint8_t* src, uint32_t pitch, PipeFmt fmt, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
bool get_color(VproDev* d, const Obj& o, uint8_t* dst, uint32_t pitch, PipeFmt fmt, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
bool color_fmt_ok(PipeFmt f);
uint32_t board_word(PipeFmt fmt, const uint8_t* px); // 0xAABBGGRR
void from_board(PipeFmt fmt, uint32_t word, uint8_t* px);

// vpro_display.cc: DBE, timing, PLL, DDC, cursor
bool display_init(VproDev* d);
bool hw_set_mode_hook(FbDev* self, uint32_t width, uint32_t height, uint32_t depth);
void hw_get_modes_hook(FbDev* self, gpu::Vec<abi::DrmModeInfo>& out);
bool hw_cursor_set_hook(FbDev* self, const uint32_t* argb, uint32_t hot_x, uint32_t hot_y);
bool hw_cursor_move_hook(FbDev* self, int32_t x, int32_t y, bool visible);
bool i2c_xfer(VproDev* d, uint32_t port, uint8_t addr, const uint8_t* wr, uint32_t nw, uint8_t* rd, uint32_t nr);
bool ddc_read_edid(VproDev* d, gpu::Vec<uint8_t>& out);
void load_gamma(VproDev* d);
void set_blank(VproDev* d, bool blank);

// vpro_2d.cc: board objects over host surfaces, 2D engine
void default_state(VproDev* d);
bool select(VproDev* d, const Obj* draw, uint32_t m);
void set_drawable(VproDev* d, const Obj& o, bool no_dst_read);
// The object that holds the colour of the host surface at off, loaded for rows [y0, y1) (covered: the caller
// overwrites them whole); claim: take one for it. -1: none
int32_t color_obj(VproDev* d, uint64_t off, uint32_t pitch, PipeFmt fmt, uint32_t w, uint32_t h, bool claim);
bool color_rows(VproDev* d, uint32_t i, uint32_t y0, uint32_t y1, bool covered);
bool flush_obj(VproDev* d, uint32_t i);
void flush_all(VproDev* d);
void forget(VproDev* d, uint64_t off, uint64_t bytes, bool flush);
void cpu_wrote(VproDev* d, uint64_t off, uint64_t bytes);
void x_restore(VproDev* d);
bool evict_one(VproDev* d, uint64_t keep_from);
bool fill(VproDev* d, uint32_t i, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t word);
bool copy(VproDev* d, uint32_t si, uint32_t sx, uint32_t sy, uint32_t di, uint32_t dx, uint32_t dy, uint32_t w, uint32_t h);
bool mono(VproDev* d, uint32_t i, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg, uint32_t bg, const uint8_t* bits, uint32_t stride);
bool obj_new(VproDev* d, uint32_t w, uint32_t h, uint32_t& index);
void obj_free(VproDev* d, uint32_t i);
void init_2d(FbDev& b);

// vpro_3d.cc: the fixed-function pipe
void init_pipe(FbDev& b);
bool flush_zs(VproDev* d, uint32_t i);
void leave_3d(VproDev* d);
void tex_free(VproDev* d, uint32_t i);

} // namespace fb::vpro
