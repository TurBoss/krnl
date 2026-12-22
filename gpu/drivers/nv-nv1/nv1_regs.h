// NVIDIA NV1 / SGS-Thomson STG2000 registers, engine classes and methods (nvidia-nv1 NV1-HARDWARE-REFERENCE.md)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::nv1 {

// PCI function 1, BAR0: 16 MiB of registers, then local memory
constexpr uint32_t kMmioSize = 0x01000000, kFbOffset = 0x01000000, kFbMax = 0x00400000;

// PMC
constexpr uint32_t kPmcBoot0 = 0x000000, kPmcIntr0 = 0x000100, kPmcIntrEn0 = 0x000140, kPmcEnable = 0x000200;
constexpr uint32_t kPmcEnableKeep = 0x000000ff; // PAUDIO (nibble 0) and PDMA (nibble 1) are never switched off
constexpr uint32_t kPdisplay1200 = 0x001200, kPdisplay1400 = 0x001400;

// PFIFO
constexpr uint32_t kPfifoDelay0 = 0x002040, kPfifoIntr0 = 0x002100, kPfifoIntrEn0 = 0x002140, kPfifoConfig0 = 0x002200;
constexpr uint32_t kPfifoRunoutPut = 0x002410, kPfifoRunoutGet = 0x002420, kPfifoCaches = 0x002500;
constexpr uint32_t kPfifoCache0Push0 = 0x003000, kPfifoCache0Pull0 = 0x003040;
constexpr uint32_t kPfifoCache1Push0 = 0x003200, kPfifoCache1Push1 = 0x003210, kPfifoCache1Status = 0x003220;
constexpr uint32_t kPfifoCache1Put = 0x003230, kPfifoCache1Pull0 = 0x003240, kPfifoCache1Get = 0x003270;
constexpr uint32_t kCache1Empty = 0x00000010, kPull0HashFailed = 0x00000010;
constexpr uint32_t kPfifoIntrCacheError = 0x00000001, kPfifoIntrRunout = 0x00000010, kPfifoIntrRunoutOverflow = 0x00000100;
inline constexpr uint32_t cache1_ctx(uint32_t s) { return 0x003280 + s * 0x10; }

// Instance memory windows
constexpr uint32_t kPramht = 0x640000, kPramfc = 0x648000, kPramro = 0x650000, kPramin = 0x700000;
constexpr uint32_t kRamhtBuckets = 256, kRamhtWays = 16; // RAMIN_CONFIG 3
constexpr uint32_t kChannels = 32, kSubchannels = 8;
constexpr uint32_t kNameLimit = 0x0fff; // reserved object names
constexpr uint32_t kInstWindow = 0x10000; // of PRAMIN that the driver probes
constexpr uint32_t kDmaFlags = 0x00010000;
inline constexpr uint32_t ramht_name(uint32_t slot) { return kPramht + slot * 8; }
inline constexpr uint32_t ramht_ctx(uint32_t slot) { return kPramht + slot * 8 + 4; }
inline constexpr uint32_t ramfc_ctx(uint32_t ch, uint32_t s) { return kPramfc + ch * 0x20 + s * 4; }

// PDMA, PTIMER, PAUDIO, PRM
constexpr uint32_t kPdmaIntr108 = 0x100108, kPdmaIntr110 = 0x100110, kPdmaIntrEn148 = 0x100148, kPdmaIntrEn150 = 0x100150;
constexpr uint32_t kPdmaGrGate = 0x100810, kPdmaGrUnit = 0x100880;
constexpr uint32_t kPtimerIntr0 = 0x101100, kPtimerIntrEn0 = 0x101140, kPtimerNumerator = 0x101200, kPtimerDenominator = 0x101210;
constexpr uint32_t kPtimerTime0 = 0x101400, kPtimerAlarm0 = 0x101410;
constexpr uint32_t kPaudioIntrEn0 = 0x300104, kPaudioIntr1 = 0x300140, kPaudioIntrEn1 = 0x300144;
constexpr uint32_t kPrmIntrEn0 = 0x6c0140, kPrm200 = 0x6c0200, kPrm1f00 = 0x6c1f00, kPrm1f20 = 0x6c1f20, kPrm1f24 = 0x6c1f24;

// PGRAPH
constexpr uint32_t kPgraph = 0x400000;
constexpr uint32_t kGrDebug0 = 0x400080, kGrDebug1 = 0x400084, kGrDebug2 = 0x400088;
constexpr uint32_t kGrIntr0 = 0x400100, kGrIntr1 = 0x400104, kGrIntrEn0 = 0x400140, kGrIntrEn1 = 0x400144;
constexpr uint32_t kGrIntrInvalid = 0x00000001, kGrIntrCtxSwitch = 0x00000010, kGrIntrVblank = 0x00000100;
constexpr uint32_t kGrIntrXyRange = 0x00001000, kGrIntrMissing = 0x00010000, kGrIntrCanvasSw = 0x00100000;
constexpr uint32_t kGrIntrClipSw = 0x01000000, kGrIntrNotify = 0x10000000;
constexpr uint32_t kGrCtxSwitch = 0x400180, kGrCtxControl = 0x400190;
constexpr uint32_t kCtxControlIdle = 0x10000000, kCtxControlLoaded = 0x10010102;
inline constexpr uint32_t gr_vtx_x(uint32_t i) { return 0x400400 + i * 4; }
inline constexpr uint32_t gr_vtx_y(uint32_t i) { return 0x400480 + i * 4; }
inline constexpr uint32_t gr_vtx_beta(uint32_t i) { return 0x400700 + i * 4; }
constexpr uint32_t kGrIclipX = 0x400450, kGrIclipY = 0x400454;
constexpr uint32_t kGrUclipXmin = 0x400460, kGrUclipXmax = 0x400464, kGrUclipYmin = 0x400468, kGrUclipYmax = 0x40046c;
constexpr uint32_t kGrPatColorFormat = 0x400600, kGrPatMonoFormat = 0x400604, kGrPatShape = 0x400608;
constexpr uint32_t kGrPatColor0 = 0x40060c, kGrPatColor1 = 0x400610, kGrPatBitmap0 = 0x400614, kGrPatBitmap1 = 0x400618;
constexpr uint32_t kGrBitmapColor0 = 0x40061c, kGrBitmapColor1 = 0x400620;
constexpr uint32_t kGrRop3 = 0x400624, kGrPlaneMask = 0x400628, kGrColorKey = 0x40062c, kGrBeta = 0x400630;
constexpr uint32_t kGrPipeConfig = 0x400634;
constexpr uint32_t kPipePipeline = 0x00001000, kPipe16bpp = 0x00010000, kPipeAlways = 0x00100000;
constexpr uint32_t kGrXyA = 0x400640, kGrXyB = 0x400644, kGrXyDX = 0x400648, kGrXyDY = 0x40064c, kGrValid = 0x400650;
constexpr uint32_t kGrSrcColor = 0x400654, kGrSubdivide = 0x400658, kGrXyE = 0x40065c;
constexpr uint32_t kGrImageDma = 0x400680, kGrNotify = 0x400684;
constexpr uint32_t kGrCanvasOffset = 0x400688, kGrCanvasMax = 0x40068c;
constexpr uint32_t kGrClip0Offset = 0x400690, kGrClip0Size = 0x400694, kGrClip1Offset = 0x400698, kGrClip1Size = 0x40069c;
constexpr uint32_t kGrCliprectCtrl = 0x4006a0, kGrFifo = 0x4006a4, kGrTrapAddr = 0x4006a8, kGrTrapData = 0x4006ac;
constexpr uint32_t kGrBusy = 0x4006b0;
constexpr uint32_t kGrFifoDisable = 0x01000000, kGrFifoRmAccess = 0x04000100, kGrFifoEnableAll = 0x07000111;

// PDAC: display timing, RAMDAC behind an index, palette, ROM
constexpr uint32_t kPdacBoot0 = 0x600000, kPdacDispctl0 = 0x600040, kPdacIntrEn0 = 0x600044, kPdacDispctl1 = 0x600080;
constexpr uint32_t kDispctl1Commit = 0x00010000;
constexpr uint32_t kPdacConfig = 0x6000c0, kPdacPixelFormat = 0x600200, kPdacStart = 0x600400;
constexpr uint32_t kPdacHfp = 0x600500, kPdacHsw = 0x600510, kPdacHbp = 0x600520, kPdacHdisp = 0x600530;
constexpr uint32_t kPdacVfp = 0x600540, kPdacVsw = 0x600550, kPdacVbp = 0x600560, kPdacVdisp = 0x600570;
constexpr uint32_t kPdacRaminConfig = 0x602200, kPdacRomConfig = 0x608000;
constexpr uint32_t kPdacPalIndex = 0x609000, kPdacPalData = 0x609004, kPdacPalMask = 0x609008;
constexpr uint32_t kPdacIndexLo = 0x609010, kPdacIndexHi = 0x609014, kPdacIndexData = 0x609018;
constexpr uint32_t kPdacProbeA400 = 0x60a400;
constexpr uint32_t kProm = 0x610000, kPromSize = 0x10000;
constexpr uint32_t kStartLimit = 0x200000; // START reaches the first 2 MiB

// RAMDAC indices
constexpr uint16_t kDacPixelFormat = 0x04, kDacClockRatio = 0x05, kDacPalState = 0x09;
constexpr uint16_t kDacDpms0c = 0x0c, kDacDpms0d = 0x0d, kDacDpms0e = 0x0e, kDacMpll = 0x10, kDacVpll = 0x18, kDacDpms1c = 0x1c;
constexpr uint16_t kDacCursorCtrl = 0x20, kDacCursorX = 0x22;
constexpr uint16_t kDacCursorColor0 = 0x50, kDacCursorColor1 = 0x54, kDacCursorColor2 = 0x57;
constexpr uint16_t kDacCursorShape = 0x100, kDacCursorMask = 0x180;
constexpr uint8_t kDacCursorOn = 0x02;
constexpr uint32_t kCursorSize = 32;

// Channel 0: subchannel s at +s * 0x2000; offset 0 binds an object, 0x10 the free count in bytes, 0x20..0x2f the password
// that is never written, methods from 0x100 on
constexpr uint32_t kUser = 0x800000, kSubchannelSize = 0x2000;
constexpr uint32_t kUserObject = 0x0000, kUserFree = 0x0010, kUserMethods = 0x0100;
constexpr uint32_t kFifoGuaranteed = 0x7c;
inline constexpr uint32_t channel(uint32_t c) { return kUser + c * 0x10000; }

// Context word of a RAMHT entry: [7:0] operation, [12:9] image (colour) format, [13] alpha, [15] render, [22:16] class
constexpr uint32_t kCtxImageShift = 9, kCtxAlpha = 0x00002000, kCtxRender = 0x00008000, kCtxClassShift = 16;
constexpr uint32_t kFmtX1R5G5B5 = 0, kFmtX8R8G8B8 = 1, kFmtY8 = 3;
// Operations: plain copy, source ROP3 with the destination, beta blend; flags colour key, plane mask, user clip
constexpr uint32_t kOpPlain = 0x17, kOpRopSrcDst = 0x06, kOpBeta = 0x19;
constexpr uint32_t kOpColorKey = 0x20, kOpPlaneMask = 0x40, kOpUserClip = 0x80;

// Hardware classes
constexpr uint32_t kHwTriangle = 0x4b, kHwRect = 0x4c, kHwTexBilinear = 0x4d, kHwTexQuadratic = 0x4e;
constexpr uint32_t kHwBlit = 0x50, kHwIfc = 0x51, kHwBitmap = 0x52;
constexpr uint32_t kHwTexBilinearBeta = 0x5d, kHwTexQuadraticBeta = 0x5e;

// Methods
constexpr uint32_t kMthdSetNotify = 0x104;
constexpr uint32_t kMthdColor = 0x304;              // solid classes
constexpr uint32_t kMthdTriangle = 0x310;           // TRIANGLE: three y_x
constexpr uint32_t kMthdColorTriangle = 0x500;      // TRIANGLE: colour and three y_x, 8 of them
constexpr uint32_t kMthdRectangle = 0x400;          // RECTANGLE: y_x, h_w, 16 of them
constexpr uint32_t kMthdBlitIn = 0x300, kMthdBlitOut = 0x304, kMthdBlitSize = 0x308;
constexpr uint32_t kMthdIfcPoint = 0x304, kMthdIfcSize = 0x308, kMthdIfcSizeIn = 0x30c, kMthdIfcColor = 0x400;
constexpr uint32_t kMthdMonoColor0 = 0x308, kMthdMonoColor1 = 0x30c, kMthdMonoPoint = 0x310, kMthdMonoSize = 0x314;
constexpr uint32_t kMthdMonoSizeIn = 0x318, kMthdMonoData = 0x400;
constexpr uint32_t kMthdSubdivide = 0x304, kMthdControlPoint12d4 = 0x350, kMthdControlBeta = 0x380, kMthdTexel = 0x400;
constexpr uint32_t kStreamWords = 32; // Color[] and Monochrome[] windows

// SubdivideIn: log2 4..256 texels per strip and strips, and the codes of the four neighbour edges
constexpr uint32_t kSubdivMinLog = 2, kSubdivMaxLog = 8;
inline constexpr uint32_t subdivide(uint32_t hlog, uint32_t wlog, uint32_t edge) {
    return hlog | wlog << 4 | edge << 16 | edge << 20 | edge << 24 | edge << 28;
}

inline constexpr uint32_t yx(int32_t x, int32_t y) { return static_cast<uint32_t>(y) << 16 | (static_cast<uint32_t>(x) & 0xffffu); }

} // namespace fb::nv1
