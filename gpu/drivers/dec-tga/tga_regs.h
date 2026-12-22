// DEC 21030 TGA and 21130 TGA2 registers (docs/TGA.md, mesa-remeber docs/tga)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::tga {

// Card address space (BAR0); video memory begins at its own size
constexpr uint32_t kRomOff = 0x000000, kClockOff = 0x060000, kDacOff = 0x080000, kRegsOff = 0x100000, kRegsSize = 0x1000;

// Core registers
constexpr uint32_t kForeground = 0x020, kBackground = 0x024, kPlanemask = 0x028, kPixelmask = 0x02c;
constexpr uint32_t kMode = 0x030, kRasterop = 0x034, kPixelshift = 0x038, kAddress = 0x03c;
constexpr uint32_t kBres1 = 0x040, kBres2 = 0x044, kBres3 = 0x048, kContinue = 0x04c;
constexpr uint32_t kDeep = 0x050, kRevision = 0x054, kStencil = 0x058;
constexpr uint32_t kCursorBase = 0x060, kHoriz = 0x064, kVert = 0x068, kBaseAddr = 0x06c, kValid = 0x070, kCursorXy = 0x074;
constexpr uint32_t kIntrStat = 0x07c, kData = 0x080;
constexpr uint32_t kRedIncr = 0x084, kGreenIncr = 0x088, kBlueIncr = 0x08c, kZIncrLo = 0x090, kZIncrHi = 0x094;
constexpr uint32_t kBresWidth = 0x09c, kZValueLo = 0x0a0, kZValueHi = 0x0a4, kZAddr = 0x0a8, kSpanAddr = 0x0ac;
constexpr uint32_t kRedValue = 0x0b0, kGreenValue = 0x0b4, kBlueValue = 0x0b8, kSpanWidth = 0x0bc, kRamdacSetup = 0x0c0;
constexpr uint32_t kClock = 0x1e8, kRamdac = 0x1f0, kCmdStat = 0x1f8;
constexpr uint32_t noslope(uint32_t oct) { return 0x100 + 4 * oct; }
constexpr uint32_t slope(uint32_t oct) { return 0x120 + 4 * oct; }
constexpr uint32_t block_color(uint32_t i) { return 0x140 + 4 * i; }
constexpr uint32_t kOctLtr = 7; // x major, +x, +y: spans left to right

// MODE
constexpr uint32_t kModeSimple = 0x00, kModeCopy = 0x07, kModeBlockFill = 0x2d, kModeLineTransparent = 0x06;
constexpr uint32_t kModeCinter = 0x08, kModeZ = 0x10, kModeDither = 0x20, kModeWin32 = 0x2000, kModeBpp24 = 0x300;
constexpr uint32_t kRopCopy = 0x03, kRopBpp24 = 0x300;

// DEEP, VALID, interrupt status
constexpr uint32_t kDeep32 = 1u << 0, kDeepHalfBase = 1u << 9, kTga2DeepInit = 0x00010400;
constexpr uint32_t kTga1DeepPreset[4] = {0x00004000, 0x0000440d, 0, 0x0000441d}; // tgafb, by board type
constexpr uint32_t kValidVideo = 0x01, kValidBlank = 0x02, kTga2ValidOn = 0x41;
constexpr uint32_t kIntrEof = 1u << 0;

// HORIZ and VERT fields
constexpr uint32_t kHorizActLsb = 0x1ff, kHorizFpShift = 9, kHorizSyncShift = 14, kHorizBpShift = 21, kHorizPol = 1u << 30;
constexpr uint32_t kVertActive = 0x7ff, kVertFpShift = 11, kVertSyncShift = 16, kVertBpShift = 22, kVertPol = 1u << 30;

// Stencil mode register: value mask 7:0, write mask 15:8, function 18:16, fail 21:19, Z fail 24:22, Z pass 27:25, Z function 30:28
constexpr uint32_t kStSFuncShift = 16, kStFailShift = 19, kStZFailShift = 22, kStZPassShift = 25, kStZFuncShift = 28;

// Bt485 (8-plane boards): through RAMDAC_SETUP / RAMDAC on TGA, at kDacOff + 0xe000 + (reg << 7) on TGA2
constexpr uint32_t kBtWriteAddr = 0x00, kBtPalData = 0x02, kBtPixelMask = 0x04, kBtCmd0 = 0x0c, kBtCmd1 = 0x10, kBtCmd2 = 0x12;
constexpr uint32_t kBtCmd3 = 0x14; // behind command 0 bit 7 and address 1
constexpr uint32_t kTga2BtBase = 0xe000;

// Bt463 (TGA 24-plane boards): address low / high, register access, palette
constexpr uint32_t kBt463AddrLo = 0, kBt463AddrHi = 1, kBt463RegAcc = 2, kBt463Palette = 3;
constexpr uint32_t kBt463Cmd0 = 0x0201, kBt463Cmd1 = 0x0202, kBt463Cmd2 = 0x0203, kBt463ReadMask0 = 0x0205, kBt463BlinkMask0 = 0x0209;
constexpr uint32_t kBt463WindowType = 0x0300;

// IBM RGB561 (TGA2 32 bpp boards) at kDacOff + 0xe000 + command
constexpr uint32_t kIbmOneByte = 0xe000, kIbmAddrLo = 0x0000, kIbmAddrHi = 0x0100, kIbmRegs = 0x0200, kIbmWat = 0x0300;
constexpr uint32_t kIbmAuxWat = 0x0200, kIbmCmap = 0x0300;
constexpr uint32_t kIbmCfg1 = 0x01, kIbmCfg2 = 0x02, kIbmCfg3 = 0x03, kIbmCfg4 = 0x04, kIbmWatSeg = 0x06, kIbmChromaKey0 = 0x10;
constexpr uint32_t kIbmSync = 0x20, kIbmPllVcoDiv = 0x21, kIbmPllRef = 0x22, kIbmCursorCtrl = 0x30, kIbmCursorHs = 0x34;
constexpr uint32_t kIbmVramMask = 0x50, kIbmDivDotClk = 0x82;
constexpr uint32_t kIbmFbWat = 0x1000, kIbmAuxFbWat = 0x0e00, kIbmOlWat = 0x1400, kIbmAuxOlWat = 0x0f00;
constexpr uint32_t kIbmGammaRed = 0x3000, kIbmColorTable = 0x4000;

// AV9110 (TGA2) pixel clock synthesizer
constexpr uint32_t kAvData = 0x0000, kAvLatch = 0xf000, kAvSelect = 0xf800;

// Limits
constexpr uint32_t kMaxCoord = 2048;         // targets, spans, fills
constexpr uint32_t kColorMax = 0xfffff;      // 8.12 colour
constexpr int64_t kZMax = int64_t{0xffffff} << 12; // 24.12 depth

} // namespace fb::tga
