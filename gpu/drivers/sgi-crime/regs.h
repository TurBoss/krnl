// SGI O2 CRIME rendering engine (RE) and GBE display registers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// RE: xf86-video-crime docs/crime-hardware.md and ddx/src/crmfbreg.h, o2-crm crime-drm crime_re.c, the crimesim model
// (tests/crimesim/re_sim.c). GBE: the register layout of Linux include/video/gbe.h (struct sgi_gbe, field bits at
// lines 96-275), offsets from base 0x16000000.

#pragma once

#include <stdint.h>

namespace fb::crime {

// The platform window: RE at 0x15000000, GBE 16 MiB above it
constexpr uint32_t kGbe = 0x01000000u;
constexpr uint32_t kWindowBytes = 0x01100000u;

// --- Rendering engine: interface, TLBs, status ---
constexpr uint32_t kReIntfCtl = 0x0400u;
constexpr uint32_t kReIntfReset = 0x0408u;
constexpr uint32_t kReTlbFb = 0x1000u; // TLB A, B, C at 0x200 apart, 64 registers of four tile IDs
constexpr uint32_t kReTlbFbStep = 0x0200u;
constexpr uint32_t kReTlbFbRegs = 64u;
constexpr uint32_t kReTlbTex = 0x1600u; // 28 registers, slot n is register n / 4, lane n % 4
constexpr uint32_t kReTlbTexRegs = 28u;
constexpr uint32_t kReTlbCid = 0x16e0u; // clip ID TLB, 4 registers (format assumed as the colour TLBs)
constexpr uint32_t kReTlbCidRegs = 4u;
constexpr uint32_t kReTlbLinA = 0x1700u; // 16 registers of two 4 KiB page entries 0x80000000 | PFN
constexpr uint32_t kReTlbLinB = 0x1780u;
constexpr uint32_t kReTlbLinRegs = 16u;
constexpr uint32_t kReStatus = 0x4000u;
constexpr uint32_t kReTlbSync = 0x4008u; // a zero store after TLB loads (IRIX)
constexpr uint32_t kReStart = 0x0800u;   // ORed to a register address: the store starts the command

constexpr uint32_t kStatusIdle = 1u << 28;
constexpr uint32_t kStatusSetupIdle = 1u << 27;
constexpr uint32_t kStatusPipeIdle = 1u << 26;
constexpr uint32_t kStatusMteIdle = 1u << 25;
constexpr uint32_t status_level(uint32_t s) { return s >> 18 & 0x7fu; }

// IntfBuf.ctl count | stall << 7 | empty << 14 | full << 21: IRIX crimeInitHW for R10000/R12000/RM7000 (full 20),
// the lower admission of the two IRIX values
constexpr uint32_t kIntfCtl = 0x0280098au;
constexpr uint32_t intf_full(uint32_t ctl) { return ctl >> 21 & 0x7fu; }
constexpr uint32_t kTlbIdValid = 0x8000u;
constexpr uint32_t kTileIdMask = 0x1fffu; // 13 bits: device addresses below 512 MiB
constexpr uint32_t kLinValid = 0x80000000u;

// --- Pixel pipe (RE + 0x2000), 64-bit registers have the high word first ---
constexpr uint32_t kPpBufModeSrc = 0x2000u;
constexpr uint32_t kPpBufModeDst = 0x2008u;
constexpr uint32_t kPpClipMode = 0x2010u;
constexpr uint32_t kPpDrawMode = 0x2018u;
constexpr uint32_t kPpScrMask0 = 0x2020u;
constexpr uint32_t kPpScissor = 0x2048u;
constexpr uint32_t kPpWinOffsetSrc = 0x2050u;
constexpr uint32_t kPpWinOffsetDst = 0x2058u;
constexpr uint32_t kPpPrimitive = 0x2060u;
constexpr uint32_t kPpVertexX0 = 0x2070u; // 64 bit: x0 << 16 | y0 high, inclusive x1 << 16 | y1 low
constexpr uint32_t kPpVertexX1 = 0x2074u;
constexpr uint32_t kPpVertexGl0 = 0x2080u; // three 64-bit 13.6 x high, y low
constexpr uint32_t kPpVertexGl1 = 0x2088u;
constexpr uint32_t kPpVertexGl2 = 0x2090u;
constexpr uint32_t kPpXferAddrSrc = 0x20a0u;
constexpr uint32_t kPpXferStrdSrc = 0x20a4u;
constexpr uint32_t kPpXferStepX = 0x20a8u;
constexpr uint32_t kPpXferStepY = 0x20acu;
constexpr uint32_t kPpXferAddrDst = 0x20b0u;
constexpr uint32_t kPpXferStrdDst = 0x20b4u;
constexpr uint32_t kPpStippleMode = 0x20c0u;
constexpr uint32_t kPpStipplePat = 0x20c4u;
constexpr uint32_t kPpFgColor = 0x20d0u;
constexpr uint32_t kPpBgColor = 0x20d8u;
constexpr uint32_t kPpShade = 0x20e0u; // R, G, B, A origins; +0x10.. d/dx, +0x18.. d/dy pairs (crimesim)
constexpr uint32_t kPpTexMode = 0x2110u;
constexpr uint32_t kPpTexFormat = 0x2118u;
constexpr uint32_t kPpTexSqs = 0x2120u;
constexpr uint32_t kPpTexTqs = 0x2128u;
constexpr uint32_t kPpTexQs = 0x2130u;
constexpr uint32_t kPpTexFlags = 0x2134u;
constexpr uint32_t kPpTexDsqdx = 0x2138u;
constexpr uint32_t kPpTexDqdx = 0x2158u;
constexpr uint32_t kPpTexEnv = 0x2168u;
constexpr uint32_t kPpFogColor = 0x2170u;
constexpr uint32_t kPpFogFs = 0x2178u;
constexpr uint32_t kPpAntialiasCov = 0x2194u;
constexpr uint32_t kPpAlphaTest = 0x2198u;
constexpr uint32_t kPpBlendConst = 0x21a0u;
constexpr uint32_t kPpBlendFunc = 0x21a8u;
constexpr uint32_t kPpLogicOp = 0x21b0u;
constexpr uint32_t kPpColorMask = 0x21b8u;
constexpr uint32_t kPpDepthFunc = 0x21c0u;
constexpr uint32_t kPpDepthZs = 0x21c8u; // 64-bit 25.12 origin, d/dx, d/dy
constexpr uint32_t kPpStencilMode = 0x21e0u;
constexpr uint32_t kPpStencilMask = 0x21e8u;
constexpr uint32_t kPpNull = 0x21f0u;
constexpr uint32_t kPpFlush = 0x21f8u;

// BufMode: buffer (TLB) type 12:10, bufDepth 9:8, pixel type 7:4, pixDepth 3:2, doublePix 1, select 0
constexpr uint32_t kBufTlbA = 0u << 10, kBufTlbB = 1u << 10, kBufTlbC = 2u << 10, kBufLinA = 4u << 10, kBufLinB = 5u << 10;
constexpr uint32_t kBufMode8 = 0x010u;  // RG3_B2 8-bit words
constexpr uint32_t kBufMode16 = 0x124u; // A1_RGB5 16-bit words
constexpr uint32_t kBufMode32 = 0x228u; // RGBA bytes R, G, B, A
constexpr uint32_t kBufModeCi8 = 0x000u;

// DrawMode
constexpr uint32_t kDmGl = 1u << 22;
constexpr uint32_t kDmXfer = 1u << 21;
constexpr uint32_t kDmScissor = 1u << 20;
constexpr uint32_t kDmLineStipple = 1u << 19;
constexpr uint32_t kDmPolyStipple = 1u << 18;
constexpr uint32_t kDmOpaqueStipple = 1u << 17;
constexpr uint32_t kDmShade = 1u << 16;
constexpr uint32_t kDmTexture = 1u << 15;
constexpr uint32_t kDmFog = 1u << 14;
constexpr uint32_t kDmAaLine = 1u << 12;
constexpr uint32_t kDmAlphaTest = 1u << 11;
constexpr uint32_t kDmBlend = 1u << 10;
constexpr uint32_t kDmLogicOp = 1u << 9;
constexpr uint32_t kDmDither = 1u << 8;
constexpr uint32_t kDmColorMask = 1u << 7;
constexpr uint32_t kDmByteMask = 0xfu << 3;
constexpr uint32_t kDmDepthTest = 1u << 2;
constexpr uint32_t kDmDepthMask = 1u << 1;
constexpr uint32_t kDmStencil = 1u << 0;

// Primitive: type 31:24, bit 17 top start, bit 16 right to left
constexpr uint32_t kPrimPoint = 0x00000000u, kPrimLine = 0x01000000u, kPrimTriangle = 0x02000000u, kPrimRect = 0x03000000u;
constexpr uint32_t kPrimRl = 1u << 16, kPrimTb = 1u << 17;
constexpr uint32_t kPrimLineSkipEnd = 1u << 18;

// --- Memory transfer engine (RE + 0x3000) ---
constexpr uint32_t kMteMode = 0x3000u;
constexpr uint32_t kMteByteMask = 0x3008u;
constexpr uint32_t kMteStippleMask = 0x3010u;
constexpr uint32_t kMteFgValue = 0x3018u;
constexpr uint32_t kMteSrc0 = 0x3020u;
constexpr uint32_t kMteSrc1 = 0x3028u;
constexpr uint32_t kMteDst0 = 0x3030u;
constexpr uint32_t kMteDst1 = 0x3038u;
constexpr uint32_t kMteSrcYStep = 0x3040u;
constexpr uint32_t kMteDstYStep = 0x3048u;
constexpr uint32_t kMteNull = 0x3070u;
constexpr uint32_t kMteFlush = 0x3078u;
constexpr uint32_t kMteDstEcc = 1u << 0;
constexpr uint32_t kMteCopy = 1u << 11;
constexpr uint32_t mte_dst(uint32_t tlb) { return tlb << 2; }
constexpr uint32_t mte_src(uint32_t tlb) { return tlb << 5; }
constexpr uint32_t mte_depth(uint32_t code) { return code << 8; } // 0: 8, 1: 16, 2: 32 bit

// --- Tiles: 64 KiB of 512 bytes x 128 rows, a 16 x 16 grid per framebuffer TLB ---
constexpr uint32_t kTileShift = 16u;
constexpr uint32_t kTileBytes = 1u << kTileShift;
constexpr uint32_t kTileW = 512u;
constexpr uint32_t kTileH = 128u;
constexpr uint32_t kTlbCols = 16u, kTlbRows = 16u;

// --- GBE ---
constexpr uint32_t kGbeCtrlStat = 0x00000u;
constexpr uint32_t kGbeDotClock = 0x00004u;
constexpr uint32_t kGbeI2c = 0x00008u;
constexpr uint32_t kGbeSysClk = 0x0000cu;
constexpr uint32_t kGbeI2cFp = 0x00010u;
constexpr uint32_t kGbeId = 0x00014u;
constexpr uint32_t kGbeVtXy = 0x10000u;
constexpr uint32_t kGbeVtXyMax = 0x10004u;
constexpr uint32_t kGbeVtVsync = 0x10008u;
constexpr uint32_t kGbeVtHsync = 0x1000cu;
constexpr uint32_t kGbeVtVblank = 0x10010u;
constexpr uint32_t kGbeVtHblank = 0x10014u;
constexpr uint32_t kGbeVtFlags = 0x10018u;
constexpr uint32_t kGbeVtF2rfLock = 0x1001cu;
constexpr uint32_t kGbeVtIntr01 = 0x10020u;
constexpr uint32_t kGbeVtIntr23 = 0x10024u;
constexpr uint32_t kGbeFpHdrv = 0x10028u;
constexpr uint32_t kGbeFpVdrv = 0x1002cu;
constexpr uint32_t kGbeFpDe = 0x10030u;
constexpr uint32_t kGbeVtHpixen = 0x10034u;
constexpr uint32_t kGbeVtVpixen = 0x10038u;
constexpr uint32_t kGbeVtHcmap = 0x1003cu;
constexpr uint32_t kGbeVtVcmap = 0x10040u;
constexpr uint32_t kGbeDidStartXy = 0x10044u;
constexpr uint32_t kGbeCrsStartXy = 0x10048u;
constexpr uint32_t kGbeVcStartXy = 0x1004cu;
constexpr uint32_t kGbeOvrWidthTile = 0x20000u;
constexpr uint32_t kGbeOvrInhwctrl = 0x20004u;
constexpr uint32_t kGbeOvrControl = 0x20008u;
constexpr uint32_t kGbeFrmSizeTile = 0x30000u;
constexpr uint32_t kGbeFrmSizePixel = 0x30004u;
constexpr uint32_t kGbeFrmInhwctrl = 0x30008u;
constexpr uint32_t kGbeFrmControl = 0x3000cu;
constexpr uint32_t kGbeDidInhwctrl = 0x40000u;
constexpr uint32_t kGbeDidControl = 0x40004u;
constexpr uint32_t kGbeModeRegs = 0x48000u; // 32 WIDs
constexpr uint32_t kGbeCmap = 0x50000u;
constexpr uint32_t kGbeCmFifo = 0x58000u;
constexpr uint32_t kGbeGmap = 0x60000u;
constexpr uint32_t kGbeCrsPos = 0x70000u;
constexpr uint32_t kGbeCrsCtl = 0x70004u;
constexpr uint32_t kGbeCrsCmap = 0x70008u; // 3 colours 0xRRGGBB00
constexpr uint32_t kGbeCrsGlyph = 0x78000u; // 64 words: 32 x 32 pixels of 2 bits, most significant first

constexpr uint32_t kGbeCtrlStatReset = 0x300aa000u; // gbefb gbe_reset: dot clock PLL on (gbefb.c:187)
constexpr uint32_t kDotClkRun = 1u << 20;
constexpr uint32_t dotclk(uint32_t m, uint32_t n, uint32_t p) { return (m & 0xffu) | (n & 0x3fu) << 8 | (p & 3u) << 14; }
constexpr uint32_t kVtXyFreeze = 1u << 31;
constexpr uint32_t vt_y(uint32_t xy) { return xy >> 12 & 0xfffu; }
constexpr uint32_t on_off(uint32_t on, uint32_t off) { return (on & 0xfffu) << 12 | (off & 0xfffu); }
constexpr uint32_t kVtFlagsSyncLow = 1u << 5;
constexpr uint32_t kVtFlagsHdrvInvert = 1u << 2;
constexpr uint32_t kVtFlagsVdrvInvert = 1u << 0;
constexpr uint32_t frm_size_tile(uint32_t width_tiles, uint32_t rhs, uint32_t depth) {
    return (width_tiles & 0xffu) << 5 | (rhs & 0x1fu) | (depth & 3u) << 13;
}
constexpr uint32_t kFrmFifoReset = 1u << 15;
constexpr uint32_t frm_size_pixel(uint32_t height) { return (height & 0xffffu) << 16; }
constexpr uint32_t kFrmDmaEnable = 1u << 0;
constexpr uint32_t kFrmTilePtrMask = 0xfffffe00u;
constexpr uint32_t kFrmDepth8 = 0u, kFrmDepth16 = 1u, kFrmDepth32 = 2u;
constexpr uint32_t kCmodeI8 = 0u, kCmodeArgb5 = 4u, kCmodeRgb8 = 5u;
constexpr uint32_t wid(uint32_t type) { return (type & 7u) << 2 | 3u; } // BUF both
constexpr uint32_t kCrsMagic = 54u, kPixenMagicOn = 19u, kPixenMagicOff = 2u;
constexpr uint32_t kCrsCtlOn = 1u << 0;
constexpr uint32_t kGbeListAlign = 512u;
constexpr uint32_t kGbeMaxDim = 2048u;

// GBE I2C (CRT at kGbeI2c, flat panel at kGbeI2cFp), IRIX crime_i2c: stores drive SDA low with bit 0 and SCL low with
// bit 1; loads read bit 0 low while SDA is low, bit 1 while SCL is low
constexpr uint32_t kI2cSdaLow = 1u << 0, kI2cSclLow = 1u << 1;

} // namespace fb::crime
