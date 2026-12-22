// HP VISUALIZE-FX5/FX10 registers, from hp-visualize docs and the mesa-remeber Linux and Mesa drivers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::visfx {

// BAR0: 16 MB registers, then the frame buffer window (no linear CPU view, fb-direct.md)
constexpr uint32_t kRegsSize = 0x1000000;

// FIFO window of the command stream (32 KB, write only) and its commit
constexpr uint32_t kFifoWindow = 0x380000, kFifoWindowSize = 0x8000;
constexpr uint32_t kFifoCommit = 0xe43038, kFifoCommitAll = 0x04000000;
constexpr uint32_t kStatus = 0x641400, kStatusBusy = 0x01000000, kStatusFault = 0x08000000;
constexpr uint32_t kFifoFree = 0x641440;
// flow_ctrl: 2 entries per word, 32-bit stores; 4 per doubleword and the cycle stretch margin with 64-bit stores
constexpr uint32_t kFifoSlack = 10, kFifoStretch = 0x300, kFifoLowWater = 0x3e8;

// Packets: count << 27 | flags << 24 | register; flag 2 repeats the register
constexpr uint32_t kPktMax = 31, kPktRepeat = 2u << 24;
constexpr uint32_t pkt(uint32_t n, uint32_t reg) { return n << 27 | (reg & 0xffffffu); }
constexpr uint32_t xy(uint32_t x, uint32_t y) { return x << 16 | (y & 0xffffu); }
constexpr uint32_t yx(uint32_t x, uint32_t y) { return y << 16 | (x & 0xffffu); }

// Cursor: 64 x 64, mask and source planes
constexpr uint32_t kCursorPos = 0x400000, kCursorAddr = 0x400004, kCursorData = 0x400008, kCursorFg = 0x40000c, kCursorBg = 0x400010;
constexpr uint32_t kCursorEnable = 0x80000000, kCursorXNeg = 0x10000000, kCursorYNeg = 0x00001000;

// Video
constexpr uint32_t kPlaneMask = 0x800018, kLutCtrl = 0x800020, kLutData = 0x800024, kLutWrite = 0x40000000;
constexpr uint32_t kVideoState = 0x800040, kVideoLatch = 0x02000000;
constexpr uint32_t kOutputCtrl = 0x800044, kCfgFpEn = 1u << 16, kCfgDualMon = 1u << 17, kCfgVms = 1u << 9;
constexpr uint32_t kTiming48 = 0x800048, kVideoCtrl = 0x80004c, kVideoOn = 0x0c, kVideoOff = 0x0f;
constexpr uint32_t kTiming58 = 0x800058, kTimingSize = 0x80005c, kTimingH = 0x800060, kTimingV = 0x800068;
constexpr uint32_t kPixelPll = 0x8000a0, kPllStrobe = 0x00010000, kPllLock = 0x01000000;
constexpr uint32_t kDdc = 0x8000d4, kDdcSclPin = 1u << 3, kDdcSdaPin = 1u << 2, kDdcScl = 1u << 1, kDdcSda = 1u << 0;
constexpr uint32_t kVideoAttr = 0x800244, kVideoScreen = 0x800320, kVideoOverlay = 0x800270, kVideoScreenB = 0x800324;
constexpr uint32_t kAttrTable = 0x800300, kAttrDbuf = 0x800340, kAttrExtra = 0x800360, kAttrEntries = 8;
constexpr uint32_t kAttrImage24Lut0 = 0x08000000;
constexpr uint32_t kVideoWriteEn = 0x24b00c, kAttrUpdate = 0xac1020;
constexpr uint32_t kMemConfig = 0x2491a0, kHwConfig = 0x2491c0;
constexpr uint32_t kIntCtrl = 0x249000, kIntReset = 0x100, kIntBeActive = 0x2000, kIntPending = 0x003fc000, kIntEoi = 0x00400000;

// 2D engine (x-2d.md, the Linux driver's verified sequences)
constexpr uint32_t kRop = 0x921110, kRopEnable = 0x02000000;
constexpr uint32_t kOpMark = 0x921114, kOpBegin = 0x80000001;
constexpr uint32_t kClipBmap = 0x92113c, kClipBit = 0x80;
constexpr uint32_t kBufDist1 = 0x921194, kZbuf0 = 0x9211c4, kFcMode = 0x9211d8, kFcTags = 0xff0a0000;
constexpr uint32_t kZclear = 0x921108, kReg9211e8 = 0x9211e8;
constexpr uint32_t kCmd = 0xa00808, kCmdSolid = 0x05000880, kCmdClipPaint = 0x05020880, kCmd3d = 0x80070000;
constexpr uint32_t cmd_fmt(uint32_t f) { return (f & 7u) << 24; }
constexpr uint32_t kFmtImage = 0, kFmtZ = 1, kFmtOverlay = 2;
constexpr uint32_t kSrcFmt = 0xa0080c, kPixOffset = 0xa00818, kCopyMask = 0xa0082c, kFg = 0xa0083c, kPmask = 0xa0084c;
constexpr uint32_t kClipRec = 0xa0086c, kDstDesc = 0xa008a0, kDstBmap = 0xa008a4, kSrcBmap = 0xa008a8;
constexpr uint32_t kFragSrc = 0xa00858, kFragSrcDefault = 0x94, kTexCtrl2d = 0x8e5800, kRastEnable2d = 0xa00404, kOrigin3d = 0x920818;
constexpr uint32_t kHostRead2 = 0xa0085c;
constexpr uint32_t kByteLaneW = 0xa4303c, kByteLaneR = 0xaa0408, kLaneDefault = 0x1b1b1b1b, kLaneTexRgba = 0xc6c6c6c6;
constexpr uint32_t kHostData = 0xa60000, kHostDataSize = 0x8000, kHostWrite = 0xac1000, kHostRead = 0xac1004;
constexpr uint32_t kClipMin = 0xac1050, kClipMax = 0xac1054, kClipOpen = 0x7fff7fff, kClipTexel = 0x7ffe7ffe;
constexpr uint32_t kEngineCtrl = 0xb08000;
constexpr uint32_t kRectDst = 0xb3c000, kRectSize = 0xb3c008, kRectSrc = 0xb3c010, kStartAlias = 0xc00;
constexpr uint32_t kRectFill = 0xb24800, kRectBox = 0xb2c800, kRectBoxRows = 0x5f;
constexpr uint32_t kDma600 = 0xaa0600, kDmaKick = 0xaa007c, kDmaData = 0xaa0080;
constexpr uint32_t kDmaWindows[2] = {0x2d4070, 0x254870};

// Fragment operations (gl-3d-state.md)
constexpr uint32_t kGlBlend = 0xd21110, kBlendStencil = 1u << 28, kBlendDepth = 1u << 27, kBlendEnable = 1u << 25, kBlendModeBlend = 2u << 8;
constexpr uint32_t kGlDepth = 0xd21120, kDepthWrite = 1u << 20, kDepthBit9 = 1u << 9, kDepthBit8 = 1u << 8;
constexpr uint32_t kGlStencil = 0xd21124, kGlAlpha = 0xd21128, kGlFogColor = 0xd21134, kGlCmask = 0xe0084c;
constexpr uint32_t kStencilBits = 4;

// Rasterisation and the geometry accelerator
constexpr uint32_t kGaPolymode = 0xcb0008, kPolyCw = 1u << 27, kPolyBase = 1u << 11, kPolyTexState = 1u << 1, kPolyDstRead = 1u << 8;
constexpr uint32_t poly_tex_coords(uint32_t n) { return n << 20; }
constexpr uint32_t kPolyTexMinMag = 1u << 22 | 1u << 13;
constexpr uint32_t kGaLightFog = 0xcb0010, kLfBase = 1u << 4, kFogLinear = 1u << 28;
constexpr uint32_t kGaRast = 0xcb0018, kRastBase = 1u << 19, kRastFlat = 1u << 20;
constexpr uint32_t kGaFogParams = 0xc80e18;
constexpr uint32_t kScissorMin = 0xe00900, kScissorMax = 0xe00904;
constexpr uint32_t kGlRastEnable = 0xe00404, kRenaPstipple = 1u << 10, kRenaTex = 1u << 28, kRenaFog = 1u << 22, kRenaAlpha = 1u << 16;
constexpr uint32_t gl_pstipple(uint32_t k) { return 0xd20480 + 0x20 * k; }
constexpr uint32_t kRastCtrl = 0xe0040c, kRctlTex = 1u << 23, kRctlBase = 0x00300006, kRastCtrlLatch = 0xe00120;
constexpr uint32_t kRastCullPre = 0xee2338, kRastCull = 0xee231c, kRcullNotPolygon = 1u << 2;
constexpr uint32_t kInitCc1000 = 0xcc1000, kInitD0013c = 0xd0013c, kInitD01208 = 0xd01208, kZmaxReg = 0xd0120c;
constexpr uint32_t kInitE00408 = 0xe00408, kInit8e5290 = 0x8e5290, kInit8e52e0 = 0x8e52e0, kInit8e5070 = 0x8e5070;
constexpr uint32_t kRastParams = 0xee23c0, kInitCb4000 = 0xcb4000, kGaSnapNeg = 0xc80e30, kGaSnapPos = 0xc80e2c;
constexpr uint32_t kGaSubpix = 0xc80e34, kGaSubpixInv = 0xc80f0c, kInitC80774 = 0xc80774, kInitC80778 = 0xc80778;
constexpr uint32_t kInitC80e7c = 0xc80e7c, kInitOnes = 0xc901e0, kGaEdgeFlag = 0xca0400;
constexpr uint32_t kGaMatrixA = 0xc80340, kGaMatrixB = 0xc802c0, kGaDepthRange = 0xc803c0, kGaViewport = 0xc803c8;
constexpr uint32_t kGaPrim = 0xcb0020, kGaEnd = 0xca0800, kGaEndWord = 0xdeadbeef, kPrimTriangles = 4;
constexpr uint32_t kGaPos3 = 0xca2200, kGaPos4 = 0xca3200, kGaTex4 = 0xca3040, kGaRgba = 0xca3100, kGaPackedRgba = 0xee2360;
constexpr float kZmax = 16777215.0f;

// Texturing (gl-texture.md)
constexpr uint32_t kTexCtrl = 0xce5800, kTexcEnable = 1u << 0;
constexpr uint32_t texc_fog(uint32_t c) { return c << 24; }
constexpr uint32_t kTexFrag = 0xce5850, kTexfWide = 1u << 30;
constexpr uint32_t texf(uint32_t cpp_code, uint32_t lw, uint32_t lh, uint32_t ld) { return cpp_code << 28 | lw << 8 | lh << 4 | ld; }
constexpr uint32_t texf_log2max(uint32_t k) { return k << 24; }
constexpr uint32_t kTexCommit0 = 0xce5860, kTexCommit1 = 0xe00850;
constexpr uint32_t kGaTexScale = 0xc803b4, kGaTexOffset = 0xc803a8, kGaTexMatrix = 0xc80300;
constexpr uint32_t kTexParam = 0xce5810, kTexpBit22 = 1u << 22, kTexpMagLinear = 1u << 18;
constexpr uint32_t texp_target(uint32_t t) { return t << 23; }
constexpr uint32_t texp_min(uint32_t f) { return f << 19; }
constexpr uint32_t texp_fmt(uint32_t hi, uint32_t lo) { return hi << 15 | lo << 12; }
constexpr uint32_t texp_wrap(uint32_t s, uint32_t t, uint32_t r) { return s << 8 | t << 5 | r << 2; }
constexpr uint32_t kTexLevels = 0xce5060;
constexpr uint32_t tex_level(uint32_t k) { return 0xce5300 + 4 * k; }
constexpr uint32_t kTexEnv = 0xd20420, kTexBorder = 0xce5650, kTexEnvColor = 0xd21140;
constexpr uint32_t kCmdTexRgba = 0x40000000;
constexpr uint32_t kWrapRepeat = 2, kWrapBorder = 4, kWrapClamp = 5, kWrapEdge = 6;
constexpr uint32_t kTexBurst = 30;

// Surface descriptors: base / 4 KB << 17 | tiles per row << 5 | format << 2 | kind; tiles of 64 bytes x 32 rows
constexpr uint32_t kTileBytes = 0x800, kTileW = 64, kTileH = 32;
constexpr uint64_t kCardMemMax = 128ull << 20;
enum class SurfType : uint8_t { kImage = 0, kAttr = 1, kDepth = 2, kTexture = 4 };
struct Layout {
    uint32_t n = 0, fmt = 0, kind = 0, align = 0x1000;
    uint64_t size = 0;
};
bool surface_layout(SurfType type, uint32_t cpp, uint32_t w, uint32_t h, Layout& l);
constexpr uint32_t bmap(uint64_t off, const Layout& l) {
    return static_cast<uint32_t>(off >> 12) << 17 | (l.n & 0xfffu) << 5 | (l.fmt & 7u) << 2 | (l.kind & 3u);
}

// Static buffers of the X server's layout, stacked down from the top of card memory
enum Static : uint32_t { kStaticAttr, kStaticImage, kStaticClip, kStaticOverlay, kStaticImageB, kStatics };

} // namespace fb::visfx
