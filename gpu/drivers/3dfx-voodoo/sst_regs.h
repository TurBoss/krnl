// Registers of 3dfx Voodoo Graphics (SST-1) and Voodoo2 (CVG)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Byte offsets of BAR0 as the mesa-remeber tdfx kernel driver (tdfx_drv.h, tdfx_cvg.c) has them, from the Voodoo2
// specification r1.16 and Glide 2 sst1/cvg init; the DAC registers as linux sstfb uses them. The 3D register file is
// that of Banshee (regs.h) by dword index, at BAR0 + 0 instead of 0x200000.

#pragma once

#include <stdint.h>

namespace fb::voodoo {

// --- address map of BAR0 (16 MiB) ---
inline constexpr uint32_t kSstFifoWindow = 0x200000; // CVG: command FIFO writes, byte offset = write pointer * 4
inline constexpr uint32_t kSstLfb = 0x400000, kSstLfbStride = 2048; // 1024 pixels of 16 bits a line
inline constexpr uint32_t kSstTex = 0x800000;
inline constexpr uint32_t kSstChipTmu0 = 0x800; // chip field of a register address: TMU t at 0x800 << t
inline constexpr uint32_t kSstAltMap = 0x200000; // triangle parameters grouped by parameter (fbiInit3 bit 0)

// --- PCI configuration ---
inline constexpr uint16_t kSstCfgInitEnable = 0x40, kSstCfgBusSnoop0 = 0x44, kSstCfgBusSnoop1 = 0x48;
inline constexpr uint16_t kSstCfgVclkEnable = 0xc0, kSstCfgVclkDisable = 0xe0;
inline constexpr uint32_t kSstInitWrEn = 1u << 0, kSstInitFifoWrEn = 1u << 1, kSstInitRemap = 1u << 2; // remap: fbiInit2/3 read the DAC

// --- FBI ---
inline constexpr uint32_t kSstStatus = 0x000;
inline constexpr uint32_t kSstStFifoFree = 0x3f; // free entries of the PCI FIFO, 0x3f: 63 or more
inline constexpr uint32_t kSstStFbiBusy = 1u << 7, kSstStTmuBusy = 1u << 8, kSstStBusy = 1u << 9, kSstStSwapsPending = 7u << 28;
// standard map: vertices, then start, d/dx and d/dy of r, g, b, z, a, s, t, w
inline constexpr uint32_t kSstVertexAx = 0x008, kSstStartR = 0x020, kSstDrDx = 0x040, kSstDrDy = 0x060, kSstTriangleCmd = 0x080;
inline constexpr uint32_t kSstFvertexAx = 0x088, kSstFstartR = 0x0a0, kSstFdrDx = 0x0c0, kSstFdrDy = 0x0e0, kSstFtriangleCmd = 0x100;
inline constexpr uint32_t kSstParR = 0, kSstParG = 1, kSstParB = 2, kSstParZ = 3, kSstParA = 4, kSstParS = 5, kSstParT = 6, kSstParW = 7;
inline constexpr uint32_t kSstFbzColorPath = 0x104, kSstFogMode = 0x108, kSstAlphaMode = 0x10c, kSstFbzMode = 0x110;
inline constexpr uint32_t kSstLfbMode = 0x114, kSstClipLeftRight = 0x118, kSstClipLowYHighY = 0x11c, kSstNopCmd = 0x120;
inline constexpr uint32_t kSstFastfillCmd = 0x124, kSstSwapbufferCmd = 0x128, kSstFogColor = 0x12c, kSstZaColor = 0x130;
inline constexpr uint32_t kSstChromaKey = 0x134, kSstStipple = 0x140, kSstColor0 = 0x144, kSstColor1 = 0x148;
inline constexpr uint32_t kSstFifoBaseAddr = 0x1e0, kSstFifoBump = 0x1e4, kSstFifoRdPtr = 0x1e8, kSstFifoAMin = 0x1ec;
inline constexpr uint32_t kSstFifoAMax = 0x1f0, kSstFifoDepth = 0x1f4, kSstFifoHoles = 0x1f8; // CVG
inline constexpr uint32_t kSstFbiInit4 = 0x200, kSstVRetrace = 0x204, kSstBackPorch = 0x208, kSstVideoDimensions = 0x20c;
inline constexpr uint32_t kSstFbiInit0 = 0x210, kSstFbiInit1 = 0x214, kSstFbiInit2 = 0x218, kSstFbiInit3 = 0x21c;
inline constexpr uint32_t kSstHSync = 0x220, kSstVSync = 0x224, kSstClutData = 0x228, kSstDacData = 0x22c;
inline constexpr uint32_t kSstFbiInit5 = 0x244, kSstFbiInit6 = 0x248, kSstFbiInit7 = 0x24c; // CVG
inline constexpr uint32_t kSstDacRead = kSstFbiInit2; // with the remap

// lfbMode
inline constexpr uint32_t kSstLfb565 = 0, kSstLfbZZ = 15, kSstLfbWrBufShift = 4, kSstLfbRdBufShift = 6, kSstLfbPipeline = 1u << 8;
inline constexpr uint32_t kSstBufFront = 0, kSstBufBack = 1, kSstBufAux = 2;
// fbzMode draw buffer
inline constexpr uint32_t kSstFbzDrawShift = 14, kSstFbzDrawMask = 3u << 14;
inline constexpr uint32_t kSstClutIndexShift = 24;
inline constexpr uint32_t kSstDacRd = 1u << 11;

// fbiInit0
inline constexpr uint32_t kSstI0VgaPass = 1u << 0, kSstI0GrxReset = 1u << 1, kSstI0FifoReset = 1u << 2, kSstI0EndianSwap = 1u << 3;
inline constexpr uint32_t kSstI0PciLwmShift = 6, kSstI0PciLwm = 0x1fu << 6, kSstI0LfbMemFifo = 1u << 11, kSstI0TexMemFifo = 1u << 12;
inline constexpr uint32_t kSstI0MemFifo = 1u << 13;
// fbiInit1
inline constexpr uint32_t kSstI1PciWrWs = 1u << 1, kSstI1LfbRead = 1u << 3, kSstI1TilesShift = 4, kSstI1TilesMask = 0x010000f0u;
inline constexpr uint32_t kSstI1VideoReset = 1u << 8, kSstI1Blank = 1u << 12, kSstI1VideoMask = 0x7e7ffe00u, kSstI1DataOe = 1u << 13;
inline constexpr uint32_t kSstI1BlankOe = 1u << 14, kSstI1HvSyncOe = 1u << 15, kSstI1DclkOe = 1u << 16, kSstI1VclkSel = 3u << 20;
inline constexpr uint32_t kSstI1TilesMsbShift = 24, kSstI1VclkOutDelShift = 27, kSstI1VclkInDelShift = 29;
// fbiInit2
inline constexpr uint32_t kSstI2BankingCfg = 1u << 1, kSstI2FastRas = 1u << 5, kSstI2FastRdAheadWr = 1u << 7, kSstI2SwapAlg = 3u << 9;
inline constexpr uint32_t kSstI2BufOffsetShift = 11, kSstI2BufOffset = 0x1ffu << 11, kSstI2DramBanked = 1u << 20;
inline constexpr uint32_t kSstI2RdAheadFifo = 1u << 21, kSstI2Refresh = 1u << 22, kSstI2RefreshCntr = 0x1ffu << 23;
inline constexpr uint32_t kSstI2Refresh16ms = 0x30u << 23;
// fbiInit3
inline constexpr uint32_t kSstI3AltRegmap = 1u << 0, kSstI3VfifoShift = 1, kSstI3Vfifo = 0x1fu << 1, kSstI3TexmapDisable = 1u << 6;
inline constexpr uint32_t kSstI3FtClkDelShift = 13, kSstI3FtClkDel = 0xfu << 13, kSstI3TfFifoShift = 17, kSstI3TfFifo = 0x1fu << 17;
inline constexpr uint32_t kSstI3YOriginShift = 22, kSstI3YOrigin = 0x3ffu << 22;
// fbiInit4
inline constexpr uint32_t kSstI4LfbRdAhead = 1u << 1, kSstI4MemFifoLwmShift = 2, kSstI4MemFifoRowBaseShift = 8;
inline constexpr uint32_t kSstI4MemFifoRowRollShift = 18;
// fbiInit5 (CVG)
inline constexpr uint32_t kSstI5BufAlloc = 3u << 9, kSstI5HvRetraceSync = 1u << 15, kSstI5Gamma16bpp = 1u << 22;
inline constexpr uint32_t kSstI5HSyncHigh = 1u << 23, kSstI5VSyncHigh = 1u << 24, kSstI5Gpio1Sel = 1u << 27;
inline constexpr uint32_t kSstI6TilesLsbShift = 30;
// fbiInit7 (CVG)
inline constexpr uint32_t kSstI7CmdFifo = 1u << 8, kSstI7CmdFifoOffscreen = 1u << 9, kSstI7DisableHoles = 1u << 10;
inline constexpr uint32_t kSstI7RdFetchShift = 11, kSstI7RdFetch = 0x1fu << 11, kSstI7SyncWrites = 1u << 16, kSstI7SyncReads = 1u << 17;
inline constexpr uint32_t kSstI7TmuChroma = 1u << 19, kSstI7PciTimeoutShift = 20, kSstI7PciTimeout = 0x7fu << 20, kSstI7TexBurst = 1u << 27;

// Glide sst1init.h defaults
inline constexpr uint32_t kSstFbiInit0Default = 0x410, kSstFbiInit1Default = 0x00201102, kSstFbiInit2Default = 0x80000040;
inline constexpr uint32_t kSstFbiInit3Default = 0x001e4000, kSstFbiInit4Default = 0x00000001;
inline constexpr uint32_t kCvgFbiInit0Default = kSstFbiInit0Default | kSstI0TexMemFifo | kSstI0LfbMemFifo;
inline constexpr uint32_t kCvgFbiInit3Default = kSstFbiInit3Default | kSstI3TexmapDisable;
inline constexpr uint32_t kCvgFbiInit5Default = kSstI5HvRetraceSync | kSstI5Gamma16bpp | kSstI5Gpio1Sel;
inline constexpr uint32_t kCvgFbiInit7Default = kSstI7TexBurst | kSstI7TmuChroma;
inline constexpr uint32_t kSstTrexInit0Default = (1u << 0) | (0x020u << 1) | (1u << 10) | (1u << 12) | (1u << 14);
inline constexpr uint32_t kSstTrexInit1Default = (0x8u << 2) | (0x8u << 7) | (0xfu << 12);
inline constexpr uint32_t kSstT0MemMask = 0x7000; // trexInit0: memory configuration of the sensing
inline constexpr uint32_t kSstT1SendConfig = 1u << 18, kSstT1ResetFifo = 1u << 19, kSstT1ResetGrx = 1u << 20;
inline constexpr uint32_t kSstT1TfClkDelShift = 12, kSstT1TfClkDel = 0xfu << 12, kSstT1ConfigSelShift = 23;

// --- TMU, per chip field ---
inline constexpr uint32_t kSstTextureMode = 0x300, kSstTLod = 0x304, kSstTDetail = 0x308, kSstTexBaseAddr = 0x30c;
inline constexpr uint32_t kSstTexBaseAddr1 = 0x310, kSstTexBaseAddr2 = 0x314, kSstTexBaseAddr38 = 0x318; // levels 1, 2, 3 to 8
inline constexpr uint32_t kSstTrexInit0 = 0x31c, kSstTrexInit1 = 0x320;
inline constexpr uint32_t kSstTexBaseMask = 0x7ffff; // 8 byte units
inline constexpr uint32_t kSstTmSeq8 = 1u << 31; // textureMode: 8-bit texels download to sequential addresses
// texture port address (spec 10): TMU, LOD, T, then S in 32-bit words
inline constexpr uint32_t kSstTexTmuShift = 21, kSstTexLodShift = 17, kSstTexTShift = 9;

// --- blitter (CVG) ---
inline constexpr uint32_t kCvgBltSrcBase = 0x2c0, kCvgBltDstBase = 0x2c4, kCvgBltXYStrides = 0x2c8, kCvgBltClipX = 0x2d4;
inline constexpr uint32_t kCvgBltClipY = 0x2d8, kCvgBltSrcXY = 0x2e0, kCvgBltDstXY = 0x2e4, kCvgBltSize = 0x2e8, kCvgBltRop = 0x2ec;
inline constexpr uint32_t kCvgBltColor = 0x2f0, kCvgBltCommand = 0x2f8;
inline constexpr uint32_t kCvgBltRopCopy = 0xcccc, kCvgBltScr2Scr = 0, kCvgBltFill = 2, kCvgBltSgramFill = 3;
inline constexpr uint32_t kCvgBltSrcTiled = 1u << 14, kCvgBltDstTiled = 1u << 15, kCvgBltClip = 1u << 16, kCvgBltGo = 1u << 31;

// --- DAC registers through dacData (sstfb) ---
inline constexpr uint8_t kDacWma = 0x0, kDacRmr = 0x2, kDacAddrI = kDacWma, kDacDataI = kDacRmr;
inline constexpr uint8_t kDacCr0 = 0x01, kDacCr0Indexed = 1u << 0, kDacCr0Bits8 = 1u << 1, kDacCr0PowerDown = 1u << 3, kDacCr016bpp = 0x30;
inline constexpr uint8_t kDacCc = 0x06, kDacCcClkA = 1u << 7, kDacCcClkAC = 2u << 4, kDacCcClkB = 1u << 3, kDacCcClkBD = 3;
inline constexpr uint8_t kDacAc0 = 0x48, kDacAc1 = 0x49, kDacBd0 = 0x6c, kDacBd1 = 0x6d;
inline constexpr uint8_t kDacMirTi = 0x97, kDacDirTi = 0x09, kDacMirAtt = 0x84, kDacDirAtt = 0x09;
inline constexpr uint8_t kIcsPllWma = 0x04, kIcsPllData = 0x05, kIcsCmd = 0x06, kIcsCmd16bpp = 0x50, kIcsPllRma = 0x07;
inline constexpr uint8_t kIcsClk0f1Init = 0x55, kIcsClk0f7Init = 0x71, kIcsClk1fBInit = 0x79, kIcsPllCtrl = 0x0e, kIcsClk0 = 1u << 5;
inline constexpr uint32_t kDacRefKhz = 14318, kDacVcoMax = 260000;

// --- command FIFO packets (CVG) ---
inline constexpr uint32_t kCvgPktFbi = 1u << 11; // packet 1 chip field of the FBI alone
inline constexpr uint32_t kCvgPkt5 = 5, kCvgPkt5WordsShift = 3, kCvgPkt5Lfb = 2u << 30, kCvgPkt5Tex = 3u << 30;
inline constexpr uint32_t kCvgPkt5FirstOffShift = 26, kCvgPkt5LastOffShift = 22; // byte disables of the first and last data word
inline constexpr uint32_t kCvgFifoMax = 256u << 10;
inline constexpr uint32_t kCvgBank = 2u << 20; // a texture level stays inside one 2 MiB bank

} // namespace fb::voodoo
