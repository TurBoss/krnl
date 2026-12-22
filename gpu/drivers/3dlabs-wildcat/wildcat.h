// 3Dlabs Wildcat II driver: device state shared by the driver files
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/fb_drv.h"
#include "drivers/common/mode.h"
#include "wildcat_hw.h"

namespace fb::wildcat {

// Rasteriser packets
inline constexpr uint32_t kBlock = 0x00400000; // | n: n words follow
inline constexpr uint32_t kG4_9 = 0x64000200;  // g4[9]: buffer select
inline constexpr uint32_t kFg = 0x61080000;    // g1[19] foreground 0x00BBGGRR
inline constexpr uint32_t kFgBg = 0x61180000;  // g1[19], g1[20]
inline constexpr uint32_t kRop = 0x63004000;   // g3[14] logic op
inline constexpr uint32_t kRopCopy = 0x00330000;
inline constexpr uint32_t kFill = 0x11000000;  // yx wh
inline constexpr uint32_t kCopy = 0x33f01000;  // | direction: dst wh src
inline constexpr uint32_t kMonoOpaque = 0x32000c00, kMonoTransparent = 0x32000400; // yx wh, bits
inline constexpr uint32_t kSkip4 = 0x51000000;
inline constexpr uint32_t kTimeoutUs = 1000000;

// Rasteriser and GA state of a 3D draw as the ICD sends it (wildcat_3d.cc); g2 holds g2[0..2] and g2[23]
struct State3d {
    uint32_t g1[19], g2[4], g3[17], g4[20];
    uint32_t vp[6], route[5], sel0e0[2], sel0f0[2], sel110[3], amb150[3], amb170[3], sel130[2];
    uint32_t sel100, sel128, sel168, sel198, sel0d8, offset, point;
    uint32_t stipple[32];
    uint32_t tex, tex_levels, tex_addr[16];
};

// A texture in texture memory: levels holding data, the swizzle its words were stored through
struct TexRec {
    uint64_t off = 0, bytes = 0;
    uint32_t written = 0;
    uint8_t swz[4] = {};
};

struct Dev {
    FbDev base;
    abi::IoRing* ring = nullptr;
    uintptr_t regs = 0;
    volatile uint8_t* vram = nullptr; // BAR0: the windows of the frame buffer layout
    uint64_t vram_size = 0, vram_bus = 0;
    uint32_t bdf = 0;
    Hw hw;
    Layout layout;
    uint32_t window = 0; // bytes from one screen window to the next
    uint32_t fifo_pos = 0, fifo_free = 0;
    bool ucode = false;  // the GA microcode runs: 2D and 3D
    bool open2d = false; // the 2D bracket is open with the 2D context loaded
    bool fw_running = false;
    int32_t displayed = -1; // screen the select planes show, -1: unknown
    uint32_t g4_9 = 0;      // last buffer select of the 2D context, 0: unknown
    uint32_t ucode_words = 0;
    bool placed_b = false, placed_z = false; // BOs in screen B and the depth window
    bool ga = false;     // a GA context table of the loaded microcode build is known: 3D
    bool open3d = false; // a 3D command buffer is open: the end words are still to be sent
    State3d last3d{};
    uint32_t max_tex = 0;
    gpu::Vec<TexRec> texs;
    bool cursor_shown = false;
    int32_t cursor_x = 0, cursor_y = 0;
    uint32_t fills = 0, copies = 0, monos = 0, flips = 0, timeouts = 0, tris = 0, clears = 0;
    modes::EdidInfo edid;
};

inline Dev& dev_of(FbDev* d) { return *reinterpret_cast<Dev*>(d); }

// What depends on the system (wildcat_os.cc): HwOps on the registers of d, delays, the log
void hw_bind(Dev& d);
void udelay(Dev& d, uint32_t us);
void note(Dev& d, const char* msg, uint32_t v = ~0u);

// Engine (wildcat_engine.cc)
bool fifo_write(Dev& d, const uint32_t* w, uint32_t n);
bool wait_idle(Dev& d, uint32_t timeout_us = kTimeoutUs);
bool fifo_read(Dev& d, uint32_t* dst, uint32_t n);
bool ucode_load(Dev& d, const uint8_t* img, size_t len);
bool engine_init(Dev& d);
bool engine_surface(Dev& d, uint32_t w, uint32_t h);
bool select_screen(Dev& d, int32_t screen);
bool context_2d(Dev& d, bool reenter);
bool sync_read(Dev& d);
void cpu_refresh(Dev& d);
// The screen (0 A, 1 B) and the pixel at off of a surface with pitch_px, false outside both screens
bool screen_at(const Dev& d, uint64_t off, uint32_t pitch_px, uint32_t& screen, uint32_t& x, uint32_t& y);
void init_2d(Dev& d);

// 3D (wildcat_3d.cc)
bool end_3d(Dev& d);
bool tex_reswizzle(Dev& d, const gpu::pipe::Texture& t, TexRec& r);
void init_3d(Dev& d);

// Display (driver.cc)
bool mode_ok(Dev& d, const modes::ModeTiming& m);
void init_display(Dev& d);
bool start_display(Dev& d);

} // namespace fb::wildcat
