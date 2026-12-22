// VIA UniChrome (CLE266, KM400, K8M800, PM800, CN700/P4M800 Pro, CX700, P4M890): shared declarations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/cursor.h"
#include "abi/endian.h"
#include "core/vec.h"
#include "drivers/common/edid.h"
#include "drivers/common/mode.h"
#include "drivers/common/tnl.h"
#include "drivers/common/vga_io.h"
#include "drivers/fb_drv.h"
#include "drivers/via-common/via_crtc.h"
#include "drivers/via-common/via_ddc.h"
#include "drivers/via-common/via_pll.h"
#include "drivers/via-unichrome/mmio.h"
#include "drivers/via-unichrome/regs.h"

namespace fb::unichrome {

enum class Chip : uint8_t { kCle266, kKm400, kK8m800, kPm800, kCn700, kCx700, kP4m890 };

struct ChipInfo {
    uint16_t id;
    Chip chip;
    via::PllFamily pll;
    bool vram_4m;      // frame buffer size in 4 MB units
    bool vq_status;    // STATUS reports the virtual queue
    const char* name;
};

const ChipInfo* chip_info(uint16_t device);

constexpr uint64_t kStallUs = 2000000, kSpinUs = 2000;
// openchrome clock range of IGA1 for all UniChrome chips
constexpr uint32_t kMinDotClockKhz = 20000, kMaxDotClockKhz = 230000;
constexpr uint32_t kBlindPolls = 4000000;
// Video memory the driver keeps at the end: the hardware icon, then 256 bytes of a dummy texture (via_fence.c)
constexpr uint32_t kReservedBytes = 32768, kDummyTexOff = kCursorBytes;
constexpr uint32_t kCtxWords = 160; // 3D state the engine holds

struct Display {
    modes::ModeTiming mode;
    via::Iga1Timing timing;
    via::Pll pll;
    uint32_t scanout = 0;
    bool valid = false;
};

struct UniDev {
    FbDev base{};
    abi::IoRing* ring = nullptr;
    uintptr_t mmio = 0;
    vga::Io vga;
    uint16_t device_id = 0;
    uint8_t rev = 0;       // of the north bridge, 0:0.0 config 0xf6 (openchrome)
    uint8_t mem_clk = 0;   // CR3D[7:4]: VIA_MEM_SDR66 .. VIA_MEM_DDR400
    const ChipInfo* info = nullptr;
    Display disp;
    uint32_t reserved = 0; // offset of the driver's video memory
    bool cursor_ready = false;
    uint32_t cursor_hot_x = 0, cursor_hot_y = 0;
    via::DdcPort ddc_port;
    gpu::Vec<uint8_t> edid;
    modes::EdidInfo edid_info;

    // Commands go by MMIO: 2D registers once the engine is idle, 3D attributes through the transmission window
    bool last_2d = false;
    uint32_t burst = 0;           // byte in the 64-byte transmission space
    uint32_t paratype = ~0u;      // of the open TRANSET section
    uint64_t seq = 0, done = 0;   // operations issued and known complete
    uint64_t ops2d = 0, sections = 0, resets = 0;

    // 3D state as last sent, and the memory written since the texture cache was cleared
    bool ctx_valid = false;
    uint32_t ctx[kCtxWords] = {};
    uint64_t dirty_lo = ~uint64_t{0}, dirty_hi = 0;
};

extern UniDev g_uc;

inline UniDev* dev_of(FbDev* self) { return reinterpret_cast<UniDev*>(self); }

// driver.cc: engine and commands
bool engine_idle(const UniDev* d);
bool wait_idle(UniDev* d);
void engine_init(UniDev* d);
void engine_reset(UniDev* d);
void begin_2d(UniDev* d);
void reg_2d(UniDev* d, uint32_t reg, uint32_t v);
void end_2d(UniDev* d);
void h2(UniDev* d, uint32_t paratype);
void data(UniDev* d, uint32_t v);
inline void attr(UniDev* d, uint32_t sub, uint32_t v) { data(d, sub << 24 | (v & 0xffffffu)); }
void hw_wait_idle(FbDev* self);
void hw_flush(FbDev* self);
uint64_t hw_fence(FbDev* self);
bool hw_fence_passed(FbDev* self, uint64_t token);
void hw_stop(FbDev* self);
void hw_status(FbDev* self, gpu::Vec<char>& out);
void init_hooks(UniDev& d);
size_t vram_size_of(uint8_t reg, bool units_4m);

// unichrome_display.cc
bool hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth);
bool hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync);
bool hw_cursor_set(FbDev* self, const uint32_t* argb64x64, uint32_t hot_x, uint32_t hot_y);
bool hw_cursor_move(FbDev* self, int32_t x, int32_t y, bool visible);
bool read_edid(UniDev* d);
bool adopt_boot_mode(UniDev* d);
bool mode_regs(const UniDev* d, const modes::ModeTiming& t, uint32_t pitch, uint32_t bytes_pp, Display& out);
void fifo_regs(const UniDev* d, uint32_t hdisplay, uint32_t vdisplay, uint32_t bpp, uint8_t sr[4], uint8_t mask[4]);
uint32_t expand(uint32_t v, uint32_t bits);

// unichrome_2d.cc
uint32_t gemode(uint32_t bytes);
bool rect_ok(const UniDev* d, uint64_t off, uint32_t pitch, uint32_t bytes, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
void fill(UniDev* d, uint64_t off, uint32_t pitch, uint32_t bytes, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t value, uint32_t byte_mask);
void copy(UniDev* d, uint64_t dst, uint32_t dpitch, uint32_t dx, uint32_t dy, uint64_t src, uint32_t spitch, uint32_t sx, uint32_t sy, uint32_t w,
          uint32_t h, uint32_t bytes);
bool hw_fill_rect(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb);
bool hw_blit_2d(FbDev* self, uint32_t dst_vram_off, uint32_t src_vram_off, uint32_t pitch_px, uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy,
                uint32_t w, uint32_t h);
bool hw_blit_mono1bpp(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fg_rgb,
                      uint32_t bg_rgb, const uint8_t* bits, size_t bits_len);
bool hw_fill_area(FbDev* self, const Area& dst, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel);
bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes);
bool hw_clear_z16(FbDev* self, uint32_t z_vram_off, uint32_t pitch_px, uint32_t w, uint32_t h, uint16_t z16);

// unichrome_3d.cc
void init_pipe(FbDev& b);
void mark_written(UniDev* d, uint64_t lo, uint64_t hi);
bool draw_tris(FbDev* self, const gpu::pipe::State& st, const tnl::Batch& b);
bool pipe_clear(FbDev* self, gpu::pipe::State& st, const gpu::pipe::Clear& c);

} // namespace fb::unichrome
