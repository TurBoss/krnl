// SGI IMPACT (MGRAS) registers and FIFO command encodings
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// From the mesa-remeber drm/impact driver (impact_regs.h, proven on an Octane MXI), its X driver (impact_cmd.h,
// impact_hwfmt.h) and Mesa driver (impact_cmd.h). Grades of the sources: [T] traced from IRIX, [S] IRIX code read
// statically, [I] inferred, [M] model only; offsets are of the HQ4 (Octane) unless the Chip table says otherwise.

#pragma once

#include <stdint.h>

namespace fb::impact {

constexpr uint32_t kMmioSize = 0x200000;

// HQ4 widget offsets (HQ3 in Chip)
constexpr uint32_t kHq4Status = 0x020000;     // bit 0 RE sync, bit 1 RSS idle, bit 4 FIFO low water
constexpr uint32_t kHq4FifoStatus = 0x020008; // CFIFO level in the low bits
constexpr uint32_t kHq4Flags = 0x020010;      // bit 16 host->board DMA done, bit 17 GE answer ready [T]
constexpr uint32_t kHq4FlagsClr = 0x020018;
constexpr uint32_t kHq4GioStatus = 0x020100;  // DCB FIFO level
constexpr uint32_t kHq4DmaBusy = 0x020200;
constexpr uint32_t kHq4Cfifo = 0x020400;       // fbdev user port
constexpr uint32_t kHq4CfifoVendor = 0x120400; // IRIX user port [T]
constexpr uint32_t kHq4CfifoKernel = 0x130400; // kernel port: DMA translation tables
constexpr uint32_t kHq4CtxswPort = 0x130500;   // MgrasCtxsw save request [T]
constexpr uint32_t kHq4Ctl0 = 0x011000;
constexpr uint32_t kHq4Ctl1 = 0x011008;
constexpr uint32_t kHq4IntrStatus = 0x011020;
constexpr uint32_t kHq4IntrAck = 0x011028;
constexpr uint32_t kHq4IntrMask = 0x011040;
constexpr uint32_t kHq4IntrDisable = 0x011048;
constexpr uint32_t kHq4FcEnable = 0x011050;
constexpr uint32_t kHq4FcDisable = 0x011058;
constexpr uint32_t kHq4Ucode = 0x050000;       // hq3*.bin, 5120 words [T]
constexpr uint32_t kHq4GeUcodeData = 0x058040; // ge11*.bin words [T]
constexpr uint32_t kHq4GeUcodeAddr = 0x058044;
constexpr uint32_t kHq4GeDiag0 = 0x028000;     // GE answers
constexpr uint32_t kHq4GeDiag1 = 0x028004;
constexpr uint32_t kHq4FifoLowater = 0x040008;
constexpr uint32_t kHq4Flow40068 = 0x040068;
constexpr uint32_t kHq4Flow40070 = 0x040070; // (v & ~0xf8) | HEART credit token << 3
constexpr uint32_t kHq4Flow40080 = 0x040080;
constexpr uint32_t kHq4Heart40918 = 0x040918;
constexpr uint32_t kHq4Heart40920 = 0x040920;
constexpr uint32_t kHq4Heart40928 = 0x040928;
constexpr uint32_t kHq4Pcd = 0x070400;
constexpr uint32_t kHq4MonitorId = 0x071308; // (v >> 4) & 0xf [T]
constexpr uint32_t kHq4GammaAddr = 0x071810;
constexpr uint32_t kHq4DacIndex = 0x071811;
constexpr uint32_t kHq4GammaData = 0x071890;
constexpr uint32_t kHq4DacData = 0x071910;
constexpr uint32_t kHq4CmapAddr = 0x070c30;   // 16-bit, bank << 8 | index [T]
constexpr uint32_t kHq4CmapData = 0x070d18;   // R 31:24, G 23:16, B 15:8 [T]
constexpr uint32_t kHq4CmapStatus = 0x071208; // bit 3 polled until set [S]
constexpr uint32_t kHq4Xmap = 0x071c00;
constexpr uint32_t kHq4Vc3 = 0x072000;
constexpr uint32_t kHq4ClockCfg = 0x072408;
constexpr uint32_t kHq4DdcS0 = 0x073c08;
constexpr uint32_t kHq4DdcS1 = 0x073c88;
constexpr uint32_t kHq4Rss = 0x02c000; // RSS status block (RE status at +0x578: never read beside GE work)

// XMAP, relative to its block
constexpr uint32_t kXmapPp1Select = 0x008;
constexpr uint32_t kXmapIndex = 0x088;
constexpr uint32_t kXmapConfig = 0x100;
constexpr uint32_t kXmapConfigB = 0x108;
constexpr uint32_t kXmapBufSelect = 0x180; // 32-bit DID mask of buffer 1, index 0: DIDs 0..31 [S]
constexpr uint32_t kXmapMainMode = 0x200;  // DID 0..31 mode, index did << 2 [T]
constexpr uint32_t kXmapOvlMode = 0x280;
constexpr uint32_t kXmapDib = 0x300;

// VC3, relative to its block: indirect registers through kVc3IndexData (reg << 24 | data << 8)
constexpr uint32_t kVc3IndexData = 0x038;
constexpr uint32_t kVc3Ram = 0x190;
constexpr uint32_t kVc3ConfigByte = 0x488; // board config byte: GEs 1:0, product ID 6:5 [S]
constexpr uint32_t kVc3ClockByte = 0x408;  // RSS/TRAM codes [S]
constexpr uint8_t kVc3FrameTab = 0x00, kVc3CursorX = 0x02, kVc3CursorY = 0x03, kVc3DidFrame0 = 0x04, kVc3DidFrame1 = 0x05;
constexpr uint8_t kVc3ScanLen = 0x06, kVc3SramAddr = 0x07, kVc3CursorCtl = 0x1d, kVc3DisplayCtl = 0x1e, kVc3Config = 0x1f;
constexpr uint16_t kVc3CursorSram = 0x400, kVc3FrameTabSram = 0x380;
constexpr uint32_t kVc3DctlNormal = 0x1e, kVc3DctlRetraceIrq = 0x01;

// RSS registers written through the FIFO (unit 0x0c, execute 0x0e)
constexpr uint32_t kRssXStartF = 0x00c;
constexpr uint32_t kRssLineStart = 0x040, kRssLineEnd = 0x041;
constexpr uint32_t kRssPrimitive = 0x045; // the IR alias of the fbdev driver
constexpr uint32_t kRssBlockXyStart = 0x046, kRssBlockXyEnd = 0x047;
constexpr uint32_t kRssPackedColor = 0x05b, kRssColorIndex = 0x05c, kRssRed = 0x05c, kRssAlpha = 0x05f;
constexpr uint32_t kRssCharH = 0x070, kRssCharL = 0x071;
constexpr uint32_t kRssXfrControl = 0x102;
constexpr uint32_t kRssFillMode = 0x110, kRssTexMode1 = 0x111, kRssConfig = 0x112;
constexpr uint32_t kRssWinSizeX = 0x113, kRssWinSizeY = 0x114, kRssXyWin = 0x115;
constexpr uint32_t kRssBkgrdRg = 0x140, kRssBkgrdBa = 0x141;
constexpr uint32_t kRssClipX = 0x147, kRssClipY = 0x148, kRssWinMode = 0x14f;
constexpr uint32_t kRssXfrSize = 0x153, kRssXfrMaskLo = 0x156, kRssXfrMaskHi = 0x157, kRssXfrCounters = 0x158, kRssXfrMode = 0x159;
constexpr uint32_t kRssLinePattern = 0x15a, kRssLinePatLen = 0x15b, kRssToggleCntx = 0x15f;
constexpr uint32_t kRssPixCmd = 0x160, kRssPp1FillMode = 0x161;
constexpr uint32_t kRssColorMaskMsbs = 0x162, kRssColorMaskLsbsA = 0x163, kRssColorMaskLsbsB = 0x164;
constexpr uint32_t kRssDrbPointers = 0x16d, kRssDrbSize = 0x16e;
constexpr uint32_t kRssFgR = 0x176, kRssFgG = 0x177, kRssFgB = 0x178, kRssCidCtrl = 0x17b;
constexpr uint32_t kRssRegs = 0x180;

constexpr uint32_t kLoCopy = 0x03; // raster op GXcopy in PP1FILLMODE bits 31:26
constexpr uint32_t kFillRect = 0x00100000, kFillMono = 0x10400008, kFillMonoOpaque = 0x10400018;
constexpr uint32_t kPrimRect = 0x18;
constexpr uint32_t kPp1BufFirst = 0x4000;

// FIFO header: [31:24] prefix, [23:17] unit, [16:8] opcode or register, [7:0] payload bytes
constexpr uint32_t hdr_unit(uint32_t h) { return h >> 17 & 0x7f; }
constexpr uint32_t hdr_op(uint32_t h) { return h >> 8 & 0x1ff; }
constexpr uint32_t hdr_bytes(uint32_t h) { return h & 0xff; }
constexpr uint32_t kRawBlock = 0x80000000u; // raw block of (h & 0x3fffff) bytes, zero padded to an even word count
constexpr uint32_t raw_bytes(uint32_t h) { return h & 0x3fffff; }
constexpr uint32_t kUnitGe = 0x00, kUnitDma = 0x04, kUnitPix = 0x05, kUnitHqFmt = 0x06, kUnitDmaCtl = 0x07;
constexpr uint32_t kUnitRss = 0x0c, kUnitRssExec = 0x0e, kUnitKtbl = 0x24;
constexpr uint32_t hdr_rss(uint32_t reg) { return 0x00180004u | reg << 8; }
constexpr uint32_t hdr_rss_exec(uint32_t reg) { return 0x001c0004u | reg << 8; }

// HQ DMA unit words (header, one payload word)
constexpr uint32_t kHqPixelFormat = 0x000c0004u;
constexpr uint32_t kHqScanWidth = 0x000a0204u;
constexpr uint32_t kHqDmaType = 0x000a0604u;
constexpr uint32_t kHqPgList0 = 0x00080004u;
constexpr uint32_t kHqPgWidth = 0x00080404u;  // host pitch
constexpr uint32_t kHqPgOffset = 0x00080504u; // start & 7
constexpr uint32_t kHqPgStartAddr = 0x00080604u;
constexpr uint32_t kHqPgLineCnt = 0x00080704u;
constexpr uint32_t kHqPgWidthA = 0x00080804u; // bytes of a row
constexpr uint32_t kHqDmaCtrl = 0x00080b04u;
constexpr uint32_t kHqDlistExec = 0x00080c08u; // {byte offset, words} of the selector-4 pool [T]
constexpr uint32_t kHqDlLast = 0x00083904u;    // final segment header of a pool block
constexpr uint32_t kHqDmaReady = 0x000e0100u;
constexpr uint32_t kHqDmaStart = 0x000e0400u;
constexpr uint32_t dmactrl_to_rss(uint32_t s) { return 0xb1u | s << 1; }
constexpr uint32_t dmactrl_to_ge(uint32_t s) { return 0xa1u | s << 1; }
constexpr uint32_t dmactrl_from_rss(uint32_t s) { return 0xb9u | s << 1; }

// Kernel port (+0x130400): DMA translation tables per selector s
constexpr uint32_t kHqCfg1Run = 0x765b900fu; // HQ second config, write only, never read-modify-write [T]
constexpr uint32_t kp_txbase(uint32_t s) { return 0x00482008u | s << 9; }
constexpr uint32_t kp_txmax(uint32_t s) { return 0x00483004u + (s << 8); }
constexpr uint32_t kp_pgbits(uint32_t s) { return 0x00482b04u + (s << 8); }
constexpr uint32_t kp_484b(uint32_t s) { return 0x00484b04u + (s << 8); }
constexpr uint32_t kKp484A = 0x00484a04u, kKpPgSize = 0x00482a04u, kKpStackPtr = 0x00483a04u;
constexpr uint32_t kDmaPageShift = 12, kDmaPageSize = 1u << kDmaPageShift;
constexpr uint32_t kPools = 5;
constexpr uint32_t kReadDmaBusy = 0x162f; // 0x20200 bits of a board->host DMA in flight [S]

// One 64-bit FIFO store: header in the high word
constexpr uint64_t cmd(uint32_t hdr, uint32_t val) { return uint64_t{hdr} << 32 | val; }
constexpr uint64_t wr_rss(uint32_t reg, uint32_t v) { return cmd(hdr_rss(reg), v); }
constexpr uint64_t ex_rss(uint32_t reg, uint32_t v) { return cmd(hdr_rss_exec(reg), v); }
constexpr uint32_t xy(uint32_t x, uint32_t y) { return x << 16 | (y & 0xffff); }

// GE opcodes (bits 15:8 of a unit 0 header), named after the GL call [T]
enum GeOp : uint32_t {
    kOpTexEnable = 0x0b, kOpTexDisable = 0x0c, kOpLightingOn = 0x0d, kOpLightingOff = 0x0e,
    kOpClearColorBuf = 0x15, kOpBegin = 0x16, kOpEnd = 0x20,
    kOpMatrixMode = 0x2a, kOpLoadMatrix = 0x2b, kOpLoadIdentity = 0x2c, kOpViewport = 0x33, kOpFlush = 0x36,
    kOpScissor = 0x39, kOpStencilMask = 0x3a, kOpColorMask = 0x3b, kOpDepthMask = 0x3c, kOpAlphaFunc = 0x3e,
    kOpBlendFunc = 0x3f, kOpLogicOp = 0x40, kOpStencilFunc = 0x41, kOpStencilOp = 0x42, kOpDepthFunc = 0x43,
    kOpReadBuffer = 0x44, kOpLineWidth = 0x45, kOpLineStipple = 0x46, kOpShadeModel = 0x47, kOpDepthRange = 0x48,
    kOpDrawBuffer = 0x49, kOpClearDepthBuf = 0x4a, kOpClearStencilBuf = 0x4c, kOpPointSize = 0x4d,
    kOpPolyStipple = 0x4e, kOpFrontFace = 0x56, kOpTexgenOff = 0x76, kOpBlendEquation = 0x60,
    kOpAlphaEnable = 0x64, kOpBlendEnable = 0x65, kOpDepthEnable = 0x66, kOpDitherEnable = 0x67, kOpFogEnable = 0x68,
    kOpLineSmooth = 0x69, kOpLineStippleEnable = 0x6a, kOpLogicOpEnable = 0x6b, kOpPointSmooth = 0x6c,
    kOpPolyStippleEnable = 0x6d, kOpScissorEnable = 0x6e, kOpStencilEnable = 0x6f, kOpCullOn = 0x72, kOpCullOff = 0x73,
    kOpCullFace = 0x74, kOpRegList = 0x7c, kOpRegListB = 0x7f, kOpCram = 0x80, kOpPixelXfer = 0x8d,
    kOpTexLoadBegin = 0x9b, kOpTexLoadEnd = 0x9c, kOpTexDraw5f = 0x5f, kOpRssSave = 0xd2, kOpRssRestore = 0xd3,
    kOpTexmodeSave = 0xe9,
    kOpLightDisable = 0xa0, kOpGeFence = 0xa2, kOpClipDisable = 0xa7, kOpPolygonMode = 0xa8,
    kOpFogColor = 0xb4, kOpFogStart = 0xb5, kOpFogEnd = 0xb6, kOpFogDensity = 0xb7, kOpFogMode = 0xb9,
    kOpClearColor = 0xba, kOpClearDepth = 0xbc, kOpClearStencil = 0xbe, kOpColorMaterialOff = 0xc3,
    kOpEram = 0xcd, kOpBlendColor = 0xd9, kOpPolyOffset = 0xe7, kOpPolyOffsetEnable = 0xe8, kOpTexSlot = 0xec,
    kOpBufferSel = 0xed,
};
// Vertex attribute headers: prefix (4 - n) << 29, opcode 0 vertex, 2 colour, 8 texcoord [T]
constexpr uint32_t kVertex3f = 0x2000000cu, kVertex4f = 0x00000010u, kColor4f = 0x00000210u, kTexCoord4f = 0x00000810u;
constexpr uint32_t kColor4ub = 0x14800204u, kTexCoord2f = 0x40000808u; // [T]; kVertex4f, kTexCoord4f [S] by the prefix rule
constexpr uint32_t ge_hdr(uint32_t op, uint32_t bytes) { return op << 8 | bytes; }

// Display and HQ token words of the kernel streams
constexpr uint32_t kTokSwap = 0x3700;   // MgrasSchedSwapBuf, done at HQ status bit 10 [T]
constexpr uint32_t kTokSync = 0xf200;
constexpr uint32_t kTokIdle = 0xf400;

} // namespace fb::impact
