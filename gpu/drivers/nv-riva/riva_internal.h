// NVIDIA RIVA TNT to GeForce4 (NV04-NV2x) driver internals
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/vec.h"
#include "drivers/common/mode.h"
#include "drivers/common/tnl.h"
#include "drivers/fb_drv.h"
#include "drivers/nv-riva/mmio.h"
#include "drivers/nv-riva/riva_regs.h"

namespace fb::vga { struct Io; }
namespace fb::modes { struct EdidInfo; }

namespace fb::riva {

namespace pipe = gpu::pipe;
using abi::PipeFmt;

// A buffer that may get a tile region on its first use, or has one (region >= 0)
struct TiledRange {
    uint32_t off, bytes;
    int region;
    uint32_t tag = 0, tags = 0; // NV2x depth buffers: the tags of Z compression
};

struct RivaDev {
    FbDev base;
    abi::IoRing* ring = nullptr;
    uintptr_t regs = 0;    // BAR0
    uint32_t chipset = 0;  // 0x03, 0x04, 0x05, 0x10 .. 0x2f
    uint32_t vram = 0;     // bytes
    uint32_t crystal = 0;  // kHz
    uint32_t push_off = 0; // push buffer in video memory, below the instance memory
    uint32_t scratch_off = 0; // texture levels the 3D engine finds 128 byte aligned there
    uint32_t cursor_off = 0;  // 64x64 ARGB, unused; the usable memory ends here
    uint32_t bar1 = 0;     // bytes of the framebuffer aperture
    uint32_t hierz_off = 0; // NV25 and later: the hierarchical depth buffer of the driver
    bool has_3d = false;   // the DX6 triangle classes (NV04 to NV1x) or kelvin (NV2x)
    // Push buffer state as the X driver keeps it, in words
    uint32_t put = 0, cur = 0, free = 0;
    bool dead = false;     // the engine locked up and did not recover
    uint32_t scan_off = 0;
    uint32_t clip = ~0u;   // clip rectangle last sent: x | y << 16, w | h << 16 in clip_size
    uint32_t clip_size = 0;
    uint32_t surf2d[4] = {}; // format, pitch, source, destination as last sent
    uint32_t pat_fmt = 0, gdi_fmt = 0, pat_color1 = 0;
    bool surf2d_valid = false;
    gpu::Vec<uint8_t> edid;
    gpu::Vec<TiledRange> tiled; // buffers used since they were allocated
    uint32_t tile_used = 0;     // regions, a bit each
    uint64_t tile_regions = 0;
    uint64_t kicks = 0, words = 0, triangles = 0, fills = 0, blits = 0, lockups = 0, clears_3d = 0;
};

extern RivaDev g_riva;

inline RivaDev* dev_of(FbDev* self) { return reinterpret_cast<RivaDev*>(self); }
inline uint32_t rd(const RivaDev* d, uint32_t off) { return r32(d->regs, off); }
inline void wr(RivaDev* d, uint32_t off, uint32_t v) { w32(d->regs, off, v); }
inline bool is_nv10(const RivaDev* d) { return d->chipset >= 0x10; }
inline bool is_kelvin(const RivaDev* d) { return d->chipset >= 0x20; }
inline uint32_t cls_surf2d(const RivaDev* d) { return is_nv10(d) ? kClsSurf2d10 : kClsSurf2d04; }
void sleep_ms(RivaDev* d, uint32_t ms);
uint64_t now_us(RivaDev* d);
void lockup(RivaDev* d, const char* where);

constexpr uint64_t kLockupUs = 2000000;
constexpr uint32_t kSpinPolls = 2000;

// Waits until cond(d) holds; false after a lockup
template <typename F> bool wait_for(RivaDev* d, F cond, const char* where) {
    const uint64_t start = now_us(d);
    for (uint32_t polls = 0; !cond(d); ++polls) {
        if (d->dead) return false;
        if (polls < kSpinPolls) continue;
        if (!d->ring || now_us(d) - start > kLockupUs) return lockup(d, where), false;
        sleep_ms(d, 1);
    }
    return true;
}

// Push buffer (driver.cc)
void push_wait(RivaDev* d, uint32_t words);
void push(RivaDev* d, uint32_t subc, uint32_t mthd, const uint32_t* data, uint32_t n);
inline void push1(RivaDev* d, uint32_t subc, uint32_t mthd, uint32_t v) { push(d, subc, mthd, &v, 1); }
void push_kick(RivaDev* d);
void init_channel(RivaDev* d);
void init_card(RivaDev* d, uint32_t tnt1_bus);
bool engine_idle(RivaDev* d);
void riva_flush(FbDev* self);
void riva_wait_idle(FbDev* self);
void riva_hw_status(FbDev* self, gpu::Vec<char>& out);
void vram_bytes(RivaDev* d, uint32_t at, uint8_t* data, uint32_t n, bool write);
uint32_t vram_usable(const RivaDev* d);

// Display (riva_display.cc)
bool riva_hw_set_mode(FbDev* self, uint32_t width, uint32_t height, uint32_t depth);
bool riva_hw_set_scanout(FbDev* self, uint32_t vram_off, bool vsync);
uint32_t vpll_calc(uint32_t khz, uint32_t crystal, uint32_t& pll);
bool riva_display_init(RivaDev* d);
vga::Io vga_of(RivaDev* d);
void unlock(const RivaDev* d, const vga::Io& io, bool on);
void read_edid(RivaDev* d);
void load_palette(const vga::Io& io, uint32_t depth);
const modes::EdidInfo& riva_edid();

// 2D (riva_2d.cc); pitch in bytes
struct Target2d {
    uint32_t off, pitch, cpp;
};
void set_clip(RivaDev* d, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
bool fill_2d(RivaDev* d, const Target2d& t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t value, uint32_t mask);
bool copy_2d(RivaDev* d, const Target2d& dst, uint32_t dx, uint32_t dy, const Target2d& src, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h);
void init_2d(FbDev& b);

// Tile regions (riva_tile.cc): row bytes of colour and depth buffers, their size, and the region on first use
uint32_t tile_pitch(const RivaDev* d, uint32_t row_bytes);
uint64_t tile_bytes(const RivaDev* d, uint32_t pitch, uint32_t height);
void tile_touch(RivaDev* d, uint64_t off, uint64_t bytes, uint32_t pitch, uint32_t zeta = 0); // zeta: kZetaZ16 or kZetaZ24s8
void tile_free(FbDev* self, uint64_t off, uint64_t bytes);
void init_tiles(RivaDev* d);

// 3D (riva_3d.cc)
void init_pipe(FbDev& b);

// Kelvin 3D of NV2x (riva_kelvin.cc): PGRAPH with the context of channel 0, the 3D state of the channel, the hooks
void kelvin_pgraph(RivaDev* d);
void kelvin_channel(RivaDev* d);
void kelvin_pipe(FbDev& b);
uint32_t kelvin_hierz_bytes(const RivaDev* d);

} // namespace fb::riva
