// SiS 6326, 300 and 315 series shared pieces: unlock, DDC, VCLK, CRT1 overflow and mode set, 2D engine
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Register facts from xf86-video-sis 0.12.1 (init.c, sis_vga.c, sis_dac.c, init301.c) and the mesa-remeber
// sis/sis315 DRM drivers; used by gpu/drivers/sis-300 and gpu/drivers/sis-315.

#pragma once

#include "core/algo_bit.h"
#include "core/fmt2d.h"
#include "drivers/common/mode.h"
#include "drivers/common/vga_io.h"
#include <stdint.h>

namespace fb::sis {

enum class Gen : uint8_t {
    k6326, // SiS 6326 (old VGA engine)
    k300,  // SiS 300/305 discrete
    k630,  // SiS 540/630/730 integrated, 300 engine
    k315,  // SiS 315/315H/315PRO
};

inline bool is_300(Gen g) { return g == Gen::k300 || g == Gen::k630; }

// The relocated VGA ports in PCI BAR 2 put 0x3c0 at offset 0x40 (sis_regs.h AROFFSET)
inline constexpr uint16_t kRelIo3c0 = 0x40;
inline vga::Io relocated_io(uint16_t bar2) { return vga::port_io(static_cast<uint16_t>(bar2 + kRelIo3c0)); }

// SR05 password; true once the extended registers read back unlocked
inline constexpr uint8_t kSrPassword = 0x05, kUnlockKey = 0x86, kUnlocked = 0xa1;
bool unlock(const vga::Io& v);

// DDC on SR11: bit 0 clock, bit 1 data for CRT1 of all three generations (init301.c SiS_InitDDCRegs)
extern const i2c::BitBangOps kDdcOps; // ctx = const vga::Io*

// VCLK = 14.318 MHz * n / dn * div / (scale * (sbit ? 2 : 1)), 18.75..250 MHz (sis_dac.c SiS_compute_vclk)
struct Vclk {
    uint8_t n = 0, dn = 0, div = 1, scale = 1;
    bool sbit = false;
    uint32_t khz = 0; // what the registers produce
};
inline constexpr uint32_t kVclkMin = 18750, kVclkMax = 250000;
bool vclk_compute(uint32_t khz, Vclk& out);
// 300/315: SR2B numerator, SR2C denominator with the post scaler bit 7; 6326: SR2A/SR2B, post scaler bit in SR13 D6
inline uint8_t vclk_num(const Vclk& v) { return static_cast<uint8_t>((v.div == 2 ? 0x80u : 0u) | ((v.n - 1u) & 0x7fu)); }
inline uint8_t vclk_den(const Vclk& v, bool sbit_in_bit7) {
    return static_cast<uint8_t>(((v.dn - 1u) & 0x1fu) | (((v.scale - 1u) & 3u) << 5) | (sbit_in_bit7 && v.sbit ? 0x80u : 0u));
}

// CRT1: standard VGA CRTC (common/vga_crtc.h) of the sync convention of each generation plus the SiS overflow
struct Crt1 {
    uint8_t cr[25]{};
    uint8_t misc = 0, sr06 = 0;
    uint8_t sr0a = 0, sr0b = 0, sr0c = 0, sr0e = 0, sr10 = 0, sr12 = 0;
    uint16_t offset = 0; // 8 byte units
};
// Screen depths 8, 15, 16, 24, 32 (fb_drv.h kDepth*). SR06 colour mode per depth, 0 if the generation cannot scan
// it out (the 6326 has no 32 bpp, the others no 24)
uint8_t sr06_depth(Gen g, uint32_t depth);
bool crt1_compute(Gen g, const modes::ModeTiming& m, uint32_t depth, uint32_t pitch, Crt1& out);
// Full CRT1 mode set of the 300 and 315 engines (init.c SiS_SetCRT1Group with a custom mode); the caller has
// unlocked and idled the engines. The 540/630/730 FIFO lives in the host bridge and is not programmed here.
bool crt1_set_mode(const vga::Io& v, Gen g, const modes::ModeTiming& m, uint32_t depth, uint32_t pitch);
// Scanout start in bytes, 4 byte units (sis_driver.c SISSetStartAddressCRT1, SISAdjustFrame)
void crt1_set_start(const vga::Io& v, Gen g, uint32_t offset);
// DAC for the screen depth: the RGB332 TrueColor palette at 8 bpp (6 bit data), the LUT bypassed (300/315, SR07 D2
// clear after crt1_set_mode) or an 8 bit identity LUT (6326, SR07 D2 clear) for direct colour
void dac_load(const vga::Io& v, Gen g, uint32_t depth);

// Encodings shared by the 6326, 300 and 315 3D engines
inline constexpr uint8_t kRopCopy = 0x0c;
inline constexpr uint8_t kDstRgb565 = 0x11, kDstArgb8888 = 0x33;
inline uint8_t compare_code(uint32_t gl_func) { return static_cast<uint8_t>(gl_func & 7u); } // GL_NEVER + n order

// 300/315 2D engine at 0x8200 (sis300_accel.h, sis310_accel.h): a fill or copy as an ordered register list,
// emitted by MMIO through the turbo queue (300) or by queue packets (315)
inline constexpr uint32_t k2dSrcAddr = 0x8200, k2dSrcPitch = 0x8204, k2dSrcXY = 0x8208, k2dDstXY = 0x820c,
                          k2dDstAddr = 0x8210, k2dDstPitch = 0x8214, k2dRect = 0x8218, k2dPatFg = 0x821c,
                          k2dCommand = 0x823c, k2dFire300 = 0x8240;
inline constexpr uint32_t k2dRopPat = 0xf000, k2dRopSrc = 0xcc00, k2dXInc = 0x10000, k2dYInc = 0x20000;
inline constexpr uint32_t k2dMaxX = 4096, k2dMaxRows = 2048, k2dMaxPitch = 0xfffc;

struct Op2d {
    uint32_t reg[10]{}, val[10]{};
    uint32_t n = 0;
    void put(uint32_t r, uint32_t v) { reg[n] = r, val[n] = v, ++n; }
};
struct Surf2d {
    uint32_t addr, pitch, cpp; // VRAM offset 16 byte aligned, pitch 4 byte aligned, 1, 2 or 4 bytes per pixel
};
// False for what the engine cannot do (sis_check_rect, sis315_check_2d); rows past the limits are rebased.
// rop: raster operation of the colour as pattern and the destination
bool op2d_fill(Gen g, const Surf2d& d, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color, Op2d& out,
               uint8_t rop = 0xf0);
bool op2d_copy(Gen g, const Surf2d& s, uint32_t sx, uint32_t sy, const Surf2d& d, uint32_t dx, uint32_t dy,
               uint32_t w, uint32_t h, Op2d& out);

} // namespace fb::sis
