// Registers of the Number Nine Revolution IV (T2R4, Imagine 128 Series 4, "SilverHammer") and Revolution 3D (T2R, Series 3)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::i128 {

// Configuration block: offsets of the I/O BAR, mirrored in memory at kRbaseI + kIoMirror (TRM 2.3.4)
constexpr uint32_t kIoId = 0x18, kIoConfig1 = 0x1c, kIoConfig2 = 0x20, kIoSgram = 0x24, kIoSoftSw = 0x28, kIoDdc = 0x2c,
                   kIoVgaCtl = 0x30, kIoMirror = 0x80;
constexpr uint32_t kC1SoftReset = 1u << 1; // loses the SGRAM setup only the BIOS redoes: never used
constexpr uint32_t kC1Eg = 1u << 8, kC1Ew = 1u << 9, kC1Ed = 1u << 10, kC1Ei = 1u << 12, kC1Ew0 = 1u << 16;
constexpr uint32_t kVgaMux = 1u << 0; // the VGA core owns the memory
// DDC: inputs read back the lines, outputs drive them low when clear
constexpr uint32_t kC1Bus128 = 1u << 2;             // T2R: 128 bit memory bus (xf86-video-i128 i128_driver.c:1241)
constexpr uint32_t kC2MemMask = 6u, kC2Sgram = 2u;  // T2R: CONFIG2 memory type (i128_driver.c:688)
constexpr uint32_t kC2NotSgram = 1u << 22;          // set for WRAM boards (i128_driver.c:714)
constexpr uint32_t kIdBanks2 = 1u << 10;            // ID: two memory banks (i128_driver.c:1243)
constexpr uint32_t kDdcSclOut = 1u << 0, kDdcSdaIn = 1u << 1, kDdcSdaOut = 1u << 2, kDdcSclIn = 1u << 3, kDdcMode = 3u << 8,
                   kDdcMode2 = 2u << 8;

// Blocks of the register BAR
constexpr uint32_t kRbaseG = 0x0000, kRbaseW = 0x2000, kRbaseD = 0x4000, kRbaseI = 0x8000, kRegsSize = 0x10000;

// CRT controller and DAC (kRbaseG)
constexpr uint32_t kWrAdr = 0x00, kPalDat = 0x04, kPelMask = 0x08, kIdxL = 0x10, kIdxH = 0x14, kDataI = 0x18, kIdxCtl = 0x1c;
constexpr uint32_t kIntVcnt = 0x20, kIntHcnt = 0x24, kDbAdr = 0x28, kDbPtch = 0x2c, kCrtHac = 0x30, kCrtHbl = 0x34,
                   kCrtHfp = 0x38, kCrtHs = 0x3c, kCrtVac = 0x40, kCrtVbl = 0x44, kCrtVfp = 0x48, kCrtVs = 0x4c,
                   kCrtLcnt = 0x50, kCrtZoom = 0x54, kCrt1Con = 0x58, kCrt2Con = 0x5c;
constexpr uint32_t kTiIndex = 0x18, kTiData = 0x1c; // TI DACs of the Imagine 128 (xf86-video-i128 i128reg.h:151)
constexpr uint8_t kTiId = 0x3f, kTiTvp3025 = 0x25;
constexpr uint32_t kDbAs = 1u << 31;      // DB_ADR not taken yet, until the next retrace
constexpr uint32_t kCrt1Blank = 1u << 6;  // DPMS off
constexpr uint32_t kCrt1T2r = 1u << 8;    // always set on the T2R (i128init.c:422), the flat panel output on the T2R4
// Indexed registers of the SilverHammer DAC (IBM RGB52x layout)
constexpr uint8_t kDacId = 0x01, kDacIdIbm52x = 0x02; // IBM RGB526/528 (xf86-video-i128 i128_driver.c:897-916)
constexpr uint8_t kDacMiscClock = 0x02, kDacSync = 0x03, kDacHsyncPos = 0x04, kDacPwrMgmt = 0x05, kDacOp = 0x06,
                  kDacPalCtrl = 0x07, kDacSysclk = 0x08, kDacPixFmt = 0x0a, kDac8bpp = 0x0b, kDac16bpp = 0x0c,
                  kDac32bpp = 0x0e, kDacPllCtrl1 = 0x10, kDacPllCtrl2 = 0x11, kDacSysRefDiv = 0x15, kDacSysVcoDiv = 0x16,
                  kDacM0 = 0x20, kDacN0 = 0x21, kDacMisc1 = 0x70, kDacMisc2 = 0x71, kDacMisc3 = 0x72, kDacMisc4 = 0x73;

// Memory window 0 (kRbaseW): local memory from offset 0 for the CPU
constexpr uint32_t kMw0Ctrl = 0x00, kMw0Ad = 0x04, kMw0Sz = 0x08, kMw0Pge = 0x0c, kMw0Org = 0x10, kMw0Msrc = 0x18,
                   kMw0Wkey = 0x1c, kMw0Kdat = 0x20, kMw0Mask = 0x24, kMwcFlush = 0x54;
constexpr uint32_t kMwIdle = 1u << 8, kMwSwapMask = 7u << 16; // HDF byte swap: kept off, the CPU swaps

// Global interrupts (kRbaseI)
constexpr uint32_t kGintp = 0x00, kGintm = 0x04;
constexpr uint32_t kGintVb = 1u << 0, kGintmGm = 1u << 16;

// Drawing engine (kRbaseD); display lists address these offsets
constexpr uint32_t kIntp = 0x000, kIntm = 0x004, kFlow = 0x008, kBusy = 0x00c, kBufCtrl = 0x020, kDePge = 0x024,
                   kDeSorg = 0x028, kDeDorg = 0x02c, kDeMsrc = 0x030, kDeTptch = 0x038, kDeWkey = 0x038, kDeZptch = 0x03c, kDeSptch = 0x040, kDeDptch = 0x044, kCmd = 0x048,
                   kFore = 0x068, kBack = 0x06c, kMask = 0x070, kRmsk = 0x074, kClptl = 0x080, kClpbr = 0x084, kXy0 = 0x088,
                   kXy1 = 0x08c, kXy2 = 0x090, kXy3 = 0x094, kXy4 = 0x098, kDlAdr = 0x0f8, kDlCntrl = 0x0fc, kDeZorg = 0x100,
                   kHith = 0x11c, kYon = 0x120, kFogCol = 0x124, kAlpha = 0x128, kTexBorder = 0x12c, kKey3dLow = 0x160,
                   kKey3dHi = 0x164, kAcntrl = 0x16c, k3dCtrl = 0x170, kTexCntrl = 0x174, k3dTrig = 0x1dc, kEngineRegs = 0x200;
constexpr uint32_t lod_org(uint32_t n) { return 0x0d0 + 4 * n; }
constexpr uint32_t cp(uint32_t n) { return 0x178 + 4 * n; } // CP0 .. CP24
constexpr uint32_t kFlowDeb = 1u << 0, kFlowMcb = 1u << 1, kFlowPrv = 1u << 3, kFlowRpb = 1u << 4,
                   kFlowBusy = kFlowDeb | kFlowMcb | kFlowPrv | kFlowRpb;
constexpr uint32_t kFlowBusyX = kFlowDeb | kFlowMcb | kFlowPrv; // what the X driver waits for (i128exa.c:52)
// BUF_CTRL DSIZE: destination (and source) pixels
constexpr uint32_t kDsize332 = 0, kDsize1555 = 1, kDsize8888 = 2, kDsize565 = 3, kDsizeShift = 24;
// BUF_CTRL memory modes the X driver sets on the T2R: plane mode with SGRAM, block writes with WRAM (i128exa.c:82-86)
constexpr uint32_t kBcMdmPln = 1u << 22, kBcBlkEna = 1u << 23;
// CMD
constexpr uint32_t kOpcBitblt = 0x01, kOpcTrian3d = 0x09, kOpcTexInv = 0x0a, kRopShift = 8, kRopCopy = 0x0c, kRopAnd = 0x08,
                   kRopOr = 0x0e, kRopNoop = 0x0a, kStyleSolid = 1u << 16, kClipIn = 2u << 21;
constexpr uint32_t kDirBt = 1u << 0, kDirRl = 1u << 1; // XY3
// DL_ADR, DL_CNTRL
constexpr uint32_t kDlAddrMask = 0x01fffff0u, kDlStop = 1u << 31, kDlWord = 16;
// Vertex components of CP: vertex v at 1 + 8v
constexpr uint32_t kVcX = 0, kVcY = 1, kVcZ = 2, kVcW = 3, kVcC = 4, kVcS = 5, kVcU = 6, kVcV = 7;
constexpr uint32_t vertex_reg(uint32_t v, uint32_t c) { return cp(1 + 8 * v + c); }
// Compare codes of 3D_CTRL and ACNTRL
constexpr uint32_t kCmpNever = 0, kCmpAlways = 1, kCmpLess = 2, kCmpLequal = 3, kCmpEqual = 4, kCmpGequal = 5,
                   kCmpGreater = 6, kCmpNotequal = 7;
// 3D_CTRL
constexpr uint32_t kTcZe = 1u << 0, kTcZro = 1u << 1, kTcFis = 1u << 3, kTcFsl = 1u << 4, kTcZopShift = 5, kTcYopShift = 8,
                   kTcHopShift = 11, kTcKyp = 1u << 14, kTcKye = 1u << 15, kTcDop = 1u << 16, kTcRsl = 1u << 19,
                   kTcCw = 1u << 22, kTcBce = 1u << 23, kTcSh = 1u << 24, kTcSpe = 1u << 25, kTcFen = 1u << 27, kTcZs = 1u << 30;
// ACNTRL; blend factors 2 and 3 are the other colour: destination for the source, source for the destination
constexpr uint32_t kAcSrcShift = 0, kAcDstShift = 4, kAcDre = 1u << 9, kAcBe = 1u << 10, kAcAopShift = 16, kAcAen = 1u << 19,
                   kAcAsl = 1u << 24, kAcAmd = 1u << 25, kAcDab = 1u << 26;
constexpr uint32_t kBlendZero = 0, kBlendOne = 1, kBlendOther = 2, kBlendOmOther = 3, kBlendSrcAlpha = 4,
                   kBlendOmSrcAlpha = 5, kBlendDstAlpha = 6, kBlendOmDstAlpha = 7;
// TEX_CNTRL
constexpr uint32_t kTxTm = 1u << 0, kTxMm = 1u << 1, kTxNmg = 1u << 2, kTxMlm = 1u << 3, kTxNmn = 1u << 4, kTxRm = 1u << 5,
                   kTxPm = 1u << 6, kTxCcs = 1u << 7, kTxTcu = 1u << 8, kTxTcv = 1u << 9, kTxMlp2 = 1u << 10,
                   kTxMmnShift = 12, kTxSizeXShift = 16, kTxSizeYShift = 20, kTxFmtShift = 24, kTxTct = 1u << 30,
                   kTxUvs = 1u << 31; // TCT: tiled cache lines (+7% q3a), UVS: U, V in [0, 1]
// Texel formats of TEX_CNTRL FMT
constexpr uint32_t kTf332 = 0x0d, kTf4444 = 0x10, kTf1555 = 0x11, kTf565 = 0x12, kTf8888 = 0x14, kTfA8 = 0x21, kTfL8 = 0x25,
                   kTfA8L8 = 0x2a, kTfI8 = 0x2d;

constexpr uint32_t kMaxTexLog2 = 9, kMaxLevels = 10, kMaxTarget = 2048, kMax2dX = 4096, kMax2dY = 2048;
constexpr float kMaxVertexXY = 4096.0f, kMaxVertexUV = 32768.0f;

} // namespace fb::i128
