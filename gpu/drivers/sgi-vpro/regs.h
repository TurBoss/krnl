// SGI VPro (Odyssey) registers, command words and DMA words
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Values of the Linux drm/odyssey driver, the Mesa odyssey driver and xf86-video-vpro of mesa-remeber, which took them
// from IRIX 6.5.22 traces (docs/VPRO.md has the sources and grades).

#pragma once

#include <stdint.h>

namespace fb::vpro {

// Widget registers (32-bit, big-endian) of the small window
constexpr uint32_t kMapSize = 0x401000;
constexpr uint32_t kWidId = 0x000004, kWidControl = 0x000024;
constexpr uint32_t kFlagsEn = 0x001004, kFlags = 0x001014, kFlagsClr = 0x00101c, kFlagsMask = 0x001034;
constexpr uint32_t kStatus0 = 0x001064, kStatus0CfifoLw = 0x00020000;
constexpr uint32_t kStrap = 0x00106c;
constexpr uint32_t strap_mem(uint32_t v) { return v >> 30 & 3; } // 0 32, 1 64, 2 128, 3 32 MiB
constexpr uint32_t kStrapBanks4 = 1u << 29, kStrapCas2 = 1u << 28;
constexpr uint32_t strap_rev(uint32_t v) { return v >> 24 & 0xf; } // > 0: AMI PLL, else ICS
constexpr uint32_t strap_level(uint32_t v) { return v & 0x7f; }
constexpr uint32_t kSwapToggle = 0x0010b4, kSwapState = 0x0010d4;
constexpr uint32_t kHwrHi = 0x004034, kHwrLo = 0x00403c;
constexpr uint32_t kUserPort = 0x100000, kKernelPort = 0x110000;
constexpr uint32_t kCfifoId = 0x201594, kCfifoIdValue = 0x003d0046;
constexpr uint32_t kDbePort = 0x400000;
constexpr uint32_t dbe_rd(uint32_t reg) { return 0x220000 + reg * 8 + 4; }
constexpr uint32_t dbe_rdhi(uint32_t reg) { return 0x220000 + reg * 8; }
constexpr uint32_t kPartOdyssey = 0xc013;

// Display back end registers (DBE port: 64-bit stores, header word then data)
constexpr uint32_t kDbeGamma = 0x1a00, kDbeGammaSize = 0x600;
constexpr uint32_t kDbeLineSeq = 0x2000, kDbeFrameTab = 0x2400;
constexpr uint32_t kDbeVtgControl = 0x2481, kDbeVtgInit = 0x2482, kDbeVtgChanEn = 0x2483;
constexpr uint32_t kDbeCursorImage = 0x2500, kDbeCursorPos = 0x2580, kDbeCursorEnable = 0x2581;
constexpr uint32_t kDbeCursorColor = 0x2590, kDbeCursorMask = 0x25c0, kCursorColors = 15, kCursorPx = 32;
constexpr uint32_t kDbeDpCntrl = 0x2600, kDbeSmCntrl = 0x2680, kDbeDacCntrl = 0x26c0, kDbeControl = 0x2700;
constexpr uint32_t kDbeI2c1 = 0x2740, kDbeI2c0 = 0x2780, kDbeGenlock = 0x27c0, kDbe27cc = 0x27cc;
constexpr uint32_t kDbeOvlBase = 0x2800, kDbeMainBase = 0x2801, kDbeWidth = 0x2802, kDbeHeight = 0x2803;
constexpr uint32_t kDbeInterlace = 0x2804, kDbe2805 = 0x2805, kDbe2806 = 0x2806, kDbePitch = 0x2807, kDbeDepth = 0x2809;
constexpr uint32_t kDbe2929 = 0x2929, kDbeDcbClock = 0x2b00;
constexpr uint32_t dbe_dpy_mode(uint32_t did) { return 0x2900 + did; }
constexpr uint32_t dbe_hdr(uint32_t op, uint32_t reg, uint32_t n) { return op << 28 | reg << 14 | n; }
constexpr uint32_t kDbeWrite = 3, kDbeOp7 = 7;

// DBE I2C controller status
constexpr uint32_t kI2cByte = 0xff, kI2cNack = 0x100, kI2cDone = 0x200, kI2cIdle = 0x00400000;
constexpr uint32_t kPllAmi = 0x58, kPllIcs = 0x26, kDdcAddr = 0x50;

// Display IDs and their modes (variants reference 5f)
constexpr uint32_t kRootDid = 0x0a, kDpyModeTc = 0x5215a6;

// Command words: register index 9..0, payload count 13..10 (15: 16 words)
constexpr uint32_t cmd_count(uint32_t h) { return (h >> 10 & 0xf) == 15 ? 16 : h >> 10 & 0xf; }
constexpr uint32_t kCmdSyncA = 0x00010443, kCmdSep = 0x00010046, kCmdSyncB = 0x00010019;
constexpr uint32_t kCmdUnitSel = 0x00010658, kCmdToken = 0x00010a5a, kCmdDmaAddr = 0x00000e01;
constexpr uint32_t kCmdSelect = 0x00010424, kCmdDrawBase = 0x00000608, kCmdReadBase = 0x00000609;
constexpr uint32_t kCmdBegin = 0x00014400, kCmdEnd = 0x00014001;
constexpr uint32_t kCmdVertex2i = 0x8080c800, kCmdVertex4f = 0x8080d005;
constexpr uint32_t kCmdColor3ub = 0xc580cc08, kCmdColor4ub = 0xc580d00f, kCmdColor4f = 0xc580d015;
constexpr uint32_t kCmdTexCoord4f = 0xc380d025;
constexpr uint32_t kCmdPixelRect = 0xcf80a92f, kCmdClearRect = 0x8f80a944;
constexpr uint32_t kCmdEnables = 0x00010404, kCmdEnables2 = 0x00010405, kCmdAlu = 0x00010422;
constexpr uint32_t kCmdBuffer = 0x00011017, kCmdPreBuffer = 0x90008116, kCmdPlaneMask = 0x00011023;
constexpr uint32_t kCmdBlend = 0x00010c21, kCmdBounds = 0x0001204b, kCmdCopy = 0x00002031;
constexpr uint32_t kCmdStippleCtl = 0x0001043f, kCmdStipple0 = 0x00013c4e, kCmdStipple1 = 0x00013c4f;
constexpr uint32_t kCmdHeight = 0x00010456, kCmdScissor = 0x0001081d, kCmdOrigin = 0x00010841, kCmdDidCmp = 0x00010840;
constexpr uint32_t kCmdMasks = 0x00010452, kCmdStencil = 0x0001041f, kCmdAlpha = 0x0001041e, kCmdDepthFunc = 0x00010420;
constexpr uint32_t kCmdPolyMode = 0x00010415, kCmdPolyOfs = 0x00010458, kCmdWidths = 0x0001084a;
constexpr uint32_t kCmdTexEnv = 0x0001141b, kCmdFog = 0x0001181a, kCmdTexSetup = 0x00011c16, kCmdTexLod = 0x00011013;
constexpr uint32_t kCmdTexLevel = 0x00010e80; // + level, 3 words
constexpr uint32_t kPrimQuads = 7, kPrimTris = 4, kPrimRect = 0xa;

// The flush and preamble sequences (traced, meaning not known)
constexpr uint32_t kFlush[] = {0x00010443, 0xfa, 0x00010046, 0x00010046, 0x00010019, 0x00010443, 0x96, 0x00010046,
                               0x00010046, 0x00010046, 0x00010046, 0x00010443, 0xfa, 0x00010046, 0x00010046};
constexpr uint32_t kPre[] = {0x00010443, 0x96, 0x00010046, 0x00010046, 0x00010046, 0x00010046, 0x00010443, 0xfa,
                             0x00010046, 0x00010046};
constexpr uint32_t kSync[] = {0x00010443, 0xfa, 0x00010046, 0x00010046};

// 0x11017 drawable w2 of the 8-byte pixel set: RGBA8 with Z24S8; bit 29 when the destination is not read
constexpr uint32_t kBufFmt8 = 0x00004950, kBufNoDstRead = 0x20000000;

// 0x2031 copies within the 8-byte set: w2 | dst pitch16 << 16 | src pitch16, w4, w7 (+ direction bits)
constexpr uint32_t kCopyW2 = 0x80002000, kCopyFmt8 = 0x82223042, kCopyDir8 = 0x3222204b;
constexpr uint32_t kCopyRightLeft = 0x80000000, kCopyBottomUp = 0x40000000;

// Board memory: 16-byte units, 16x16 pixel tiles with an even column count, the display set from unit 0x2000
constexpr uint32_t kUnit = 16, kTilePx = 16, kFbBase = 0x2000;
constexpr uint32_t tile_cols(uint32_t w) {
    const uint32_t c = (w + kTilePx - 1) / kTilePx;
    return c < 2 ? 2 : (c + 1) & ~1u;
}
constexpr uint32_t depth_bytes(uint32_t code) { return code == 2 ? 8 : code == 3 ? 16 : code == 4 ? 32 : 0; }

// Pixel DMA: 0x80-byte descriptors, page entries in 16 KiB blocks
constexpr uint32_t kDescBytes = 0x80, kDescPages = 10, kSpanMax = 0x4000, kBandBytes = 9 * 16384;
constexpr uint32_t dma_pack(uint64_t x) { return static_cast<uint32_t>((x & 0x1ffff) | (x & 0xfe0000) << 6); }
// Host bytes per pixel of a direction word (class in bits 23..16)
constexpr uint32_t dir_cpp(uint32_t dir) {
    switch (dir >> 16 & 0xff) {
    case 1: return 4;
    case 7: return 3;
    case 5: return 1;
    case 0: return 2;
    case 2: return 8;
    case 3: return 16;
    case 4: return 12;
    case 6: return 6;
    default: return 0;
    }
}
constexpr uint32_t kDirRmw = 1u << 27;
// X TrueColor image words of the 8-byte set: host bytes X, B, G, R
constexpr uint32_t kXimgFmt8 = 0x8222305a, kXimgToBoard = 0x3201004c, kXimgToHost = 0x3301004c;
// GL words of a pbuffer of the 8-byte set: draws 0x02223000, reads 0x12223000 | host order
constexpr uint32_t kPbufDrawFmt = 0x02223000, kPbufReadFmt = 0x12220000;
constexpr uint32_t kRdRgba = 0x3042, kRdBgra = 0x3022, kRdAbgr = 0x305a;
constexpr uint32_t kDrRgba = 0x7201004b, kDrBgra = 0x72010051, kDrAbgr = 0x7201004c, kRdDir = 0x73010000;
// EyeZ24 depth and STENCIL8 of the single-buffered 8-byte element (3D reference 12n, T): reads to host words 00EEEEEE
// and bytes, rmw draws of 00EEEEEE and index << 16 words
constexpr uint32_t kDepthReadFmt = 0x90023012, kDepthReadDir = 0x73010000, kStencilReadFmt = 0x90021000, kStencilReadDir = 0x73050000;
constexpr uint32_t kDepthDrawFmt = 0x80023000, kStencilDrawFmt = 0x80021000, kZsDrawDir = 0x7a010080;
// GL buffer codes of the descriptor word 0
constexpr uint32_t kGlDrawBuf = 0x30000010, kGlReadBuf = 0x30000019;
// Texture DMA: RGBA8 storage from host RGBA, BGRA, ABGR bytes; readback
constexpr uint32_t kTexFmt = 0x80013000, kTexReadFmt = 0x80013042, kTexReadDir = 0x33010000;
constexpr uint32_t kTexDirRgba = 0x3201004b, kTexDirBgra = 0x32010051, kTexDirAbgr = 0x3201004c;
// Texture memory: RGBA8 texels in 16x16 tiles, at least two tile columns; the level table format and upload drawable
constexpr uint32_t kTexLevelFmt = 0x4110, kTexBufFmt = 0x080024d0, kTexLevels = 64;
constexpr uint32_t tex_cols(uint32_t w) { return w / kTilePx < 2 ? 2 : w / kTilePx; }

// Pixel path (Mesa ody_emit_pixel_state, T): image mode, format of the data words, its GE section
constexpr uint32_t kCmdPixMode = 0x00011453, kCmdPixFmt = 0x000004b0, kCmdR51 = 0x00010451, kCmdR18 = 0x00010018;
constexpr uint32_t kCmdR3e = 0x00010c3e, kCmdR3b = 0x0001203b, kCmdR38 = 0x00013c38, kCmdR06 = 0x00010406, kCmdTex1c = 0x00010c1c;
constexpr uint32_t kCmdTexLut = 0x00013e40; // + i, 16 words
constexpr uint32_t kPixFmtWords = 0x00013c10, kPixFmtTex = 0x00013c11, kSectionPixel = 0x2900812f;
// Geometry engine: matrix selects, the matrix and 1DF vector packets
constexpr uint32_t kGeSelComb = 0x34008000, kGeSel1df = 0x34008010, kGeSelTexMat = 0x34008014;
constexpr uint32_t kGeMatrix = 0x9080bdc8, kGeVec1df = 0x908091df;

// Host write region slots of the fences
constexpr uint32_t kHwrBytes = 0x10000, kSlotKernel = 2;

} // namespace fb::vpro
