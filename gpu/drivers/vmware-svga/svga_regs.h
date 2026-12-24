// VMware SVGA II registers, FIFO layout, capabilities and 2D commands
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Numbers from Linux drivers/gpu/drm/vmwgfx/device_include/svga_reg.h (S below) and vmwgfx_reg.h (R); the rect fill
// that later headers dropped from QEMU hw/display/vmware_vga.c (Q).

#pragma once

#include <stdint.h>

namespace fb::svga {

// I/O BAR 0 ports (S:87-89), id negotiation (S:70-77)
constexpr uint16_t kIndexPort = 0, kValuePort = 1;
constexpr uint32_t kId2 = 0x900000u << 8 | 2u;

// Registers (S:103-215)
enum Reg : uint32_t {
    kRegId = 0, kRegEnable = 1, kRegWidth = 2, kRegHeight = 3, kRegMaxWidth = 4, kRegMaxHeight = 5, kRegDepth = 6,
    kRegBitsPerPixel = 7, kRegPseudocolor = 8, kRegRedMask = 9, kRegGreenMask = 10, kRegBlueMask = 11,
    kRegBytesPerLine = 12, kRegFbStart = 13, kRegFbOffset = 14, kRegVramSize = 15, kRegFbSize = 16,
    kRegCapabilities = 17, kRegMemStart = 18, kRegMemSize = 19, kRegConfigDone = 20, kRegSync = 21, kRegBusy = 22,
    kRegGuestId = 23, kRegCursorX = 25, kRegCursorY = 26, kRegCursorOn = 27, kRegHostBitsPerPixel = 28,
    kRegScratchSize = 29, kRegMemRegs = 30, kRegNumDisplays = 31, kRegPitchlock = 32, kRegIrqMask = 33,
    kRegGmrId = 41, kRegGmrDescriptor = 42, kRegGmrMaxIds = 43, kRegGmrMaxDescriptorLength = 44, kRegTraces = 45,
    kRegGmrsMaxPages = 46, kRegMemorySize = 47, kRegCommandLow = 48, kRegCommandHigh = 49, kRegMaxPrimaryMem = 50,
    kRegSuggestedGbobjectMemSizeKb = 51, kRegDevCap = 52, kRegCmdPrependLow = 53, kRegCmdPrependHigh = 54,
    kRegScreentargetMaxWidth = 55, kRegScreentargetMaxHeight = 56, kRegMobMaxSize = 57, kRegCap2 = 59,
    kRegPaletteBase = 1024,
};
constexpr uint32_t kEnable = 1u, kEnableHide = 2u;              // S:41-43
constexpr uint32_t kCursorHide = 0, kCursorShow = 1;           // S:57-58
constexpr uint32_t kSyncGeneric = 1, kSyncFifoFull = 2;        // R:46-47

// SVGA_REG_CAPABILITIES (S:402-426, rect fill Q:172)
constexpr uint32_t kCapRectFill = 1u << 0, kCapRectCopy = 1u << 1, kCapCursor = 1u << 5, kCapCursorBypass = 1u << 6,
                   kCapCursorBypass2 = 1u << 7, kCap8BitEmulation = 1u << 8, kCapAlphaCursor = 1u << 9,
                   kCap3d = 1u << 14, kCapExtendedFifo = 1u << 15, kCapMultimon = 1u << 16, kCapPitchlock = 1u << 17,
                   kCapIrqMask = 1u << 18, kCapDisplayTopology = 1u << 19, kCapGmr = 1u << 20, kCapTraces = 1u << 21,
                   kCapGmr2 = 1u << 22, kCapScreenObject2 = 1u << 23, kCapCommandBuffers = 1u << 24,
                   kCapCmdBuffers2 = 1u << 26, kCapGbobjects = 1u << 27, kCapDx = 1u << 28, kCapCap2Register = 1u << 31;

// FIFO registers, in words from the start of FIFO memory (S:460-498)
enum FifoReg : uint32_t {
    kFifoMin = 0, kFifoMax = 1, kFifoNextCmd = 2, kFifoStop = 3, kFifoCapabilities = 4, kFifoFlags = 5, kFifoFence = 6,
    kFifo3dHwversion = 7, kFifoPitchlock = 8, kFifoCursorOn = 9, kFifoCursorX = 10, kFifoCursorY = 11,
    kFifoCursorCount = 12, kFifoCursorLastUpdated = 13, kFifoReserved = 14, kFifoCursorScreenId = 15,
    kFifo3dCaps = 32, kFifoGuest3dHwversion = 32 + 256, kFifoFenceGoal = 32 + 257, kFifoBusy = 32 + 258,
    kFifoNumRegs = 32 + 259,
};
// SVGA_FIFO_CAPABILITIES (S:517-529)
constexpr uint32_t kFifoCapFence = 1u << 0, kFifoCapAccelfront = 1u << 1, kFifoCapPitchlock = 1u << 2,
                   kFifoCapCursorBypass3 = 1u << 4, kFifoCapEscape = 1u << 5, kFifoCapReserve = 1u << 6,
                   kFifoCapScreenObject = 1u << 7, kFifoCapGmr2 = 1u << 8, kFifoCapScreenObject2 = 1u << 9;

// FIFO commands (S:635-660, rect fill Q:257) and their words after the id (S:665-866, Q:644-656)
enum Cmd : uint32_t {
    kCmdUpdate = 1,          // x, y, width, height
    kCmdRectFill = 2,        // pixel, x, y, width, height
    kCmdRectCopy = 3,        // src x, src y, dst x, dst y, width, height
    kCmdDefineCursor = 19,   // id, hot x, hot y, width, height, AND depth, XOR depth, AND mask, XOR image
    kCmdDefineAlphaCursor = 22, // id, hot x, hot y, width, height, ARGB pixels
    kCmdFence = 30,          // fence
};
// Words of a 1 bpp or bpp-deep cursor image with rows padded to 32 bits (Q:513-514)
constexpr uint32_t bitmap_words(uint32_t w, uint32_t h, uint32_t bpp) { return (w * bpp + 31) / 32 * h; }

} // namespace fb::svga
