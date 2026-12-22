// Sun Creator/Creator3D/Elite3D driver internals
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/drm.h"
#include "abi/platform.h"
#include "drivers/common/tnl.h"
#include "drivers/fb_drv.h"
#include "drivers/sun-ffb/mmio.h"
#include "drivers/sun-ffb/regs.h"

namespace fb::ffb {

constexpr uint32_t kSpin = 1u << 24; // register polls before the engine counts as hung

enum class Board : uint8_t { kFfb1, kFfb2, kFfb2Plus, kAfb };

constexpr uint32_t kCapDouble = 1u << 0;   // plane B
constexpr uint32_t kCapZ = 1u << 1;        // plane C
constexpr uint32_t kCapStencil = 1u << 2;  // 4-bit stencil in Y of plane C (Elite3D)
constexpr uint32_t kCapFloats = 1u << 3;   // Elite3D float processors running Sun's microcode
constexpr uint32_t kCapPick = 1u << 4;     // pick hit detection (Elite3D)
constexpr uint32_t kCapFastFill = 1u << 5; // 3D-RAM block and page fills (standard resolution)
constexpr uint32_t kCapAccel = 1u << 6;    // the FBC may draw (not an Elite3D on its boot microcode)

// VRAM offsets of gpu-srv: plane A of the screen from 0 (DFB24), plane B from kVramB (DFB24B)
constexpr uint64_t kVramB = kOffDfb24B - kOffDfb24;
// GPU-only offsets of plane C (Z and Y): rows of kPitch as in A and B, no CPU view
constexpr uint64_t kVramC = 2 * kVramB;

// Pixel values of the screen format kRgbx8888 (little-endian word 0xRRGGBBXX) as the engine's word 0xXXBBGGRR
inline uint32_t engine_px(uint32_t v) { return __builtin_bswap32(v) & 0x00ffffffu; }

struct FfbDev {
    FbDev base{};
    abi::IoRing* ring = nullptr;
    uintptr_t board = 0; // the mapped aperture
    Board kind = Board::kFfb2;
    uint32_t caps = 0, strap = 0, board_type = 0, fbcfg0 = 0;
    bool pac2 = false, inv_cursor = false;
    uint32_t dac_pnum = 0, dac_rev = 0, dac_mrev = 0, num_wids = 32;
    uint32_t wid = 0, wlut = 0; // the screen's window ID and its lookup entry
    bool shows_b = false;
    bool placed_b = false; // a BO of gpu-srv is in plane B
    uint32_t fifo = 0; // FIFO entries known to be free
    uint32_t shadow[kRegs / 4]{};
    uint8_t known[kRegs / 4]{}; // shadow holds the register's value
    uint32_t afb_floats = 0;
    bool afb_clut_ok = false;
    // DAC cursor: planes of 64 rows x 2 words, P0 the colour, P1 the mask
    uint32_t cur_bits[2][128]{};
    int32_t cur_hot_x = 0, cur_hot_y = 0;
    uint32_t cur_shift_x = ~0u, cur_shift_y = ~0u;
    bool cur_ready = false;
    uint64_t n_tris = 0, n_fills = 0, n_fast = 0, n_copies = 0, n_cpu_copies = 0, n_flips = 0, n_clears = 0;
    uint32_t lost = 0; // timeouts of the engine
};

inline FfbDev& dev_of(FbDev* self) { return *reinterpret_cast<FfbDev*>(self); }
inline const FfbDev& dev_of(const FbDev* self) { return *reinterpret_cast<const FfbDev*>(self); }

inline uintptr_t fbc(const FfbDev& d) { return d.board + kOffFbc; }
inline uintptr_t kregs(const FfbDev& d) { return d.board + kOffKregs; }
inline uintptr_t dac(const FfbDev& d) { return d.board + kOffDac; }
inline uintptr_t sfb32(const FfbDev& d, uint32_t x, uint32_t y) {
    return d.board + kOffSfb32 + (uintptr_t{y} << kSfbShift) + uintptr_t{x} * 4u;
}
inline uint32_t fbc_rd(const FfbDev& d, uint32_t off) { return rd(fbc(d) + off); }
inline bool accel(const FfbDev& d) { return d.caps & kCapAccel; }
inline bool afb(const FfbDev& d) { return d.kind == Board::kAfb; }

// A surface of gpu-srv as a rectangle in a plane: 0 A, 1 B
struct Spot {
    uint32_t plane = 0, x = 0, y = 0;
};
bool spot_of(const FfbDev& d, uint64_t off, uint32_t pitch, uint32_t w, uint32_t h, Spot& s);
inline uint32_t fbc_wb(uint32_t plane) { return kFbcWbA << plane; }
inline uint32_t fbc_rb(uint32_t plane) { return (plane + 1u) << 14; }

// driver.cc: the board at its mapped aperture, with the properties of its OF node
FbDev* attach(abi::IoRing& ring, uintptr_t board, bool afb_node, uint32_t width, uint32_t height, uint32_t board_type);

// ffb_2d.cc: the FIFO, register state and 2D
bool fifo_reserve(FfbDev& d, uint32_t n);
bool wait_idle(FfbDev& d);
void put(FfbDev& d, uint32_t off, uint32_t v);         // queued in order, after fifo_reserve
void set(FfbDev& d, uint32_t off, uint32_t v);         // put unless the register has the value
void forget_regs(FfbDev& d);
bool raw_setup(FfbDev& d, uint32_t fbc, uint32_t ppc, uint32_t pmask);
bool fill(FfbDev& d, uint32_t plane, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t pixel, bool fast_ok);
bool fill_area(FfbDev& d, uint32_t fbcv, uint32_t x, uint32_t y, uint32_t w, uint32_t h, bool fast_ok);
bool copy(FfbDev& d, const Spot& dst, const Spot& src, uint32_t w, uint32_t h);
void init_2d(FbDev& b);
uint32_t fast_fill_mode(const FfbDev& d, uint32_t x, uint32_t y, uint32_t w, uint32_t h);

// ffb_display.cc
bool dac_init(FfbDev& d);
uint32_t dac_rd(const FfbDev& d, uint32_t reg);
void dac_wr(const FfbDev& d, uint32_t reg, uint32_t v);
bool show_plane(FfbDev& d, uint32_t plane);
void init_display(FbDev& b);

// ffb_3d.cc
void init_pipe(FbDev& b);
uint32_t zs_value(float depth); // 28-bit window Z

// afb.cc
bool afb_ucode_missing(const FfbDev& d);
bool afb_load_ucode(FfbDev& d);
bool afb_upload_ucode(FfbDev& d, const uint32_t* words, uint32_t n);
bool afb_restore(FfbDev& d);
bool afb_drain(FfbDev& d);
bool afb_float_cmd(FfbDev& d, uint32_t op, const uint32_t* w, uint32_t n);

} // namespace fb::ffb

