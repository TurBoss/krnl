// Sun Creator/Creator3D (FFB) and Elite3D (AFB): board apertures, FBC and DAC registers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::ffb {

// Offsets from OF reg[0]
constexpr uint32_t kOffExp = 0x00200000u;     // board strapping byte
constexpr uint32_t kOffDac = 0x00400000u;
constexpr uint32_t kOffFbc = 0x00600000u;     // user registers, 8 KiB
constexpr uint32_t kOffKregs = 0x00610000u;   // kernel registers, 8 KiB
constexpr uint32_t kOffDfb8x = 0x01c00000u;   // X (WID) bytes of buffer A
constexpr uint32_t kOffDfb24 = 0x02000000u;   // buffer A, writes keep the X (WID) byte
constexpr uint32_t kOffSfb32 = 0x05000000u;   // through the pixel processor, planes by FBC RB/WB
constexpr uint32_t kOffDfb24B = 0x0a000000u;  // buffer B
constexpr uint32_t kApertureBytes = 0x0b000000u;
constexpr uint32_t kSfbShift = 13, kPitch = 1u << kSfbShift; // 2048 pixels of 4 bytes
constexpr uint32_t kMaxDim = 2048;
constexpr uint32_t kAfbTexOff = 0x2000u;      // Elite3D texture memory after the FBC page

// FBC user registers
constexpr uint32_t kRegAlpha = 0x00c, kRegRed = 0x010, kRegGreen = 0x014, kRegBlue = 0x018, kRegZ = 0x01c;
constexpr uint32_t kRegY = 0x020, kRegX = 0x024, kRegRyf = 0x030, kRegRxf = 0x034;
constexpr uint32_t kRegBy = 0x060, kRegBx = 0x064, kRegDy = 0x068, kRegDx = 0x06c, kRegBh = 0x070, kRegBw = 0x074;
constexpr uint32_t kRegSuvtx = 0x100;
constexpr uint32_t kRegPpc = 0x200, kRegWid = 0x204, kRegFg = 0x208, kRegBg = 0x20c, kRegConstY = 0x210, kRegConstZ = 0x214;
constexpr uint32_t kRegXclip = 0x218, kRegDcss = 0x21c, kRegVclipMin = 0x220, kRegVclipMax = 0x224;
constexpr uint32_t kRegVclipZMin = 0x228, kRegVclipZMax = 0x22c, kRegDcsf = 0x230, kRegDcsb = 0x234;
constexpr uint32_t kRegDczf = 0x238, kRegDczb = 0x23c, kRegBlendc = 0x244, kRegBlendc1 = 0x248, kRegBlendc2 = 0x24c;
constexpr uint32_t kRegFbc = 0x254, kRegRop = 0x258, kRegCmp = 0x25c, kRegMatchAb = 0x260, kRegMatchC = 0x264;
constexpr uint32_t kRegMagnAb = 0x268, kRegMagnC = 0x26c, kRegFbcfg0 = 0x270;
constexpr uint32_t kRegPmask = 0x290, kRegXpmask = 0x294, kRegYpmask = 0x298, kRegZpmask = 0x29c;
constexpr uint32_t kRegAuxClip0 = 0x2a0; // min, max pairs of 4
constexpr uint32_t kRegRawStencilCtl = 0x2cc;
constexpr uint32_t kRegDrawOp = 0x300, kRegLpat = 0x30c, kRegDither = 0x310, kRegFontXy = 0x314, kRegFontW = 0x318;
constexpr uint32_t kRegFontInc = 0x31c, kRegFont = 0x320, kRegStencil = 0x338, kRegStencilCtl = 0x33c;
constexpr uint32_t kRegDcss1 = 0x350, kRegDcss2 = 0x354, kRegDcss3 = 0x358, kRegDcs2 = 0x360, kRegDcs3 = 0x364;
constexpr uint32_t kRegDcs4 = 0x368, kRegDcd2 = 0x370, kRegDcd3 = 0x374, kRegDcd4 = 0x378;
constexpr uint32_t kRegPattern0 = 0x380; // 32 words
constexpr uint32_t kRegUcsr = 0x900, kRegMer = 0x980;
constexpr uint32_t kRegs = 0x2000;
// Elite3D
constexpr uint32_t kRegAfbStatus = 0x940, kRegAfbFloatCmd = 0x1180, kRegAfbFloatLast = 0x11c8, kRegAfbTexEnd = 0x11c0;
constexpr uint32_t kRegAfbStream = 0x1400, kRegAfbPrim = 0x1530, kRegAfbRaster = 0x1538, kRegAfbFem = 0x1540;
constexpr uint32_t kRegAfbSramAr = 0x1550, kRegAfbInMode = 0x1554;
constexpr uint32_t kRegAfbTexFmt = 0x348, kRegAfbDlAddr = 0x1558, kRegAfbDlCtl = 0x155c;
// Kernel registers
constexpr uint32_t kKregKcsr = 0x900, kKregAscr = 0x800, kKregSram = 0x14c0; // SRAM port: 64 byte block stores

constexpr uint32_t kDrawDot = 0x00, kDrawBrLineOpen = 0x03, kDrawTriangle = 0x06, kDrawPolygon = 0x07;
constexpr uint32_t kDrawRectangle = 0x08, kDrawFastFill = 0x09, kDrawVscroll = 0x0b;

constexpr uint32_t kPpcFwDisable = 0x800000, kPpcAceDisable = 0x040000, kPpcAceMask = 0x0c0000;
constexpr uint32_t kPpcDceDisable = 0x020000, kPpcDceEnable = 0x030000, kPpcDceMask = 0x030000;
constexpr uint32_t kPpcAbeDisable = 0x008000, kPpcAbeEnable = 0x00c000, kPpcAbeMask = 0x00c000;
constexpr uint32_t kPpcVceDisable = 0x001000, kPpcVce2d = 0x002000, kPpcVce3d = 0x003000, kPpcVceMask = 0x003000;
constexpr uint32_t kPpcApeDisable = 0x000800, kPpcApeEnable = 0x000c00, kPpcApeMask = 0x000c00;
constexpr uint32_t kPpcTbeOpaque = 0x000200, kPpcTbeTransparent = 0x000300;
constexpr uint32_t kPpcZsVar = 0x000080, kPpcZsConst = 0x0000c0, kPpcZsMask = 0x0000c0;
constexpr uint32_t kPpcYsVar = 0x000020, kPpcYsConst = 0x000030, kPpcYsMask = 0x000030;
constexpr uint32_t kPpcXsWid = 0x000004, kPpcXsVar = 0x000008, kPpcXsConst = 0x00000c, kPpcCsVar = 0x000002, kPpcCsConst = 0x000003, kPpcCsMask = 0x000003;
// Raw CPU access and 2D: every unit off, X from the WID register
constexpr uint32_t kPpcRaw = kPpcFwDisable | kPpcAceDisable | kPpcDceDisable | kPpcAbeDisable | kPpcVceDisable |
                             kPpcApeDisable | kPpcTbeOpaque | kPpcYsConst | kPpcXsWid;
constexpr uint32_t kPpcFill = 0x699f7; // Sun's clear PPC with X from the WID register

constexpr uint32_t kFbcWbA = 0x20000000u, kFbcWbB = 0x40000000u, kFbcWbC = 0x80000000u, kFbcWbMask = 0xe0000000u;
constexpr uint32_t kFbcWeForceOn = 0x00200000u, kFbcWeMask = 0x00300000u, kFbcWmCombined = 0x00080000u;
constexpr uint32_t kFbcRbA = 0x00004000u, kFbcRbB = 0x00008000u, kFbcRbC = 0x0000c000u, kFbcRbMask = 0x0000c000u;
constexpr uint32_t kFbcSbBoth = 0x00003000u;
constexpr uint32_t kFbcZeOff = 0x400u, kFbcZeOn = 0x800u, kFbcZeMask = 0xc00u;
constexpr uint32_t kFbcYeOff = 0x100u, kFbcYeOn = 0x200u, kFbcYeMask = 0x300u;
constexpr uint32_t kFbcXeOff = 0x040u, kFbcXeOn = 0x080u, kFbcXeMask = 0x0c0u;
constexpr uint32_t kFbcRgbeOff = 0x15u, kFbcRgbeOn = 0x2au, kFbcRgbeMask = 0x3fu;
constexpr uint32_t kFbcRaw = kFbcWeForceOn | kFbcWmCombined | kFbcSbBoth | kFbcZeOff | kFbcYeOff | kFbcXeOff;
constexpr uint32_t kFbcDisabled = 0x00100000u | kFbcZeOff | kFbcYeOff | kFbcXeOff | kFbcRgbeOff; // WE_FORCEOFF

constexpr uint32_t kRopNew = 0x83, kRopAllNew = 0x838383;
constexpr uint32_t kCmpAllAlways = 0x80808080u;
constexpr uint32_t kCmpMagnAlways = 0x80;
constexpr uint32_t kStencilCtlOff = 0x11100000u, kStencilCtlReplace = 0x33300000u, kStencilDefault = 0xf0000000u;
constexpr uint32_t kZMax = 0x0fffffffu;

constexpr uint32_t kUcsrFifoMask = 0xfff, kUcsrPickClear = 0x20000, kUcsrPickDisable = 0x80000, kUcsrPickEnable = 0xc0000;
constexpr uint32_t kUcsrPickHit = 0x30000, kUcsrFbBusy = 0x01000000, kUcsrRpBusy = 0x02000000;
constexpr uint32_t kUcsrAllBusy = kUcsrFbBusy | kUcsrRpBusy, kUcsrReadErr = 0x40000000, kUcsrFifoOvfl = 0x80000000;
constexpr uint32_t kUcsrAllErrors = kUcsrReadErr | kUcsrFifoOvfl;
constexpr uint32_t kFifoReserve = 8; // entries the free count overstates

constexpr uint32_t kMerEira = 0x80, kMerDra = 0x40;
constexpr uint32_t kFbcfg0ResMask = 0x30, kFbcfg0ResHigh = 0x30, kFbcfg0ResStd = 0x20;

// Fast fills (Sun's page_fill_std, standard resolution)
constexpr uint32_t kByPage = 1, kByBlock = 2, kByColorBlk = 3, kByColorPage = 4;
constexpr uint32_t kFillSmall = 0xc0, kPageSmall = 0x1400, kPageW = 80, kPageH = 16;

// Elite3D
constexpr uint32_t kFemBootOnly = 0x01, kFemMask = 0x7f, kAscrStop = 0x20000, kAscrRestart = 0x40000;
constexpr uint32_t kAfbStatusIdle = 0x200000;
constexpr uint32_t kAfbTexLoadEnd = 0x0c000021u;

// DAC: indirect address/data pairs, the second for the cursor
constexpr uint32_t kDacType = 0x0, kDacValue = 0x4, kDacType2 = 0x8, kDacValue2 = 0xc;
constexpr uint32_t kDacCurBitmap0 = 0x000, kDacCurBitmap1 = 0x080, kDacCurCtrl = 0x100, kDacCurColor1 = 0x102;
constexpr uint32_t kDacCurColor2 = 0x103, kDacCurPos = 0x104;
constexpr uint32_t kDacCurCtrlP0 = 1, kDacCurCtrlP1 = 2;
constexpr uint32_t kDacUctrl = 0x1001, kDacUctrlOvEnab = 0x8, kDacUctrlWmode = 0x30, kDacUctrlManRev = 0xf00;
constexpr uint32_t kDacClut0 = 0x2000;
constexpr uint32_t kDacWtCtrl = 0x3150, kDacWtCtrlDs = 1, kDacWtCtrlTcmd = 2, kDacWtCtrlTe = 4;
constexpr uint32_t kDacPac1Spwlut = 0x3100, kDacPac1Apwlut = 0x3120, kDacPac1WlutDb = 0x20, kDacPac1Wlut24Nt = 0x18;
constexpr uint32_t kDacPac2Spwlut = 0x3200, kDacPac2Apwlut = 0x3240, kDacPac2WlutDb = 0x8000, kDacPac2WlutDepth = 0x4000;
constexpr uint32_t kDacTgen = 0x6000, kDacTgenVide = 1;
constexpr uint32_t kDacVbnp = 0x6001, kDacVbap = 0x6002, kDacVsnp = 0x6003, kDacVsap = 0x6004;
constexpr uint32_t kDacHbnp = 0x6006, kDacHbap = 0x6007, kDacHsyncNp = 0x6008, kDacHsyncAp = 0x6009;
constexpr uint32_t kDacDid = 0x8000, kDacPnumPac2 = 0x236e;

} // namespace fb::ffb
