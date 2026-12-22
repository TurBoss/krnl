// VIA UniChrome registers: 2D engine, status, the 3D transmission window and the hardware icon, from the
// mesa-remeber DRM (via_drv.h, via_3d_reg.h) and openchrome (via_regs.h, via_eng_regs.h)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace fb::unichrome {

// BAR 1
constexpr uint32_t kRegGeCmd = 0x000, kRegGeMode = 0x004, kRegSrcPos = 0x008, kRegDstPos = 0x00c, kRegDimension = 0x010;
constexpr uint32_t kRegFgColor = 0x018, kRegBgColor = 0x01c, kRegKeyControl = 0x02c, kRegSrcBase = 0x030, kRegDstBase = 0x034;
constexpr uint32_t kRegPitch = 0x038;
constexpr uint32_t kRegHiPosStart = 0x208, kRegHiCenterOffset = 0x20c, kRegHiFbOffset = 0x224, kRegHiControl = 0x260;
constexpr uint32_t kRegAlphaV3PreFifo = 0x268, kRegHiTransColor = 0x270, kRegHiInvColor = 0x274, kRegAlphaV3Fifo = 0x278;
constexpr uint32_t kRegPrimHiInvColor327 = 0x2e4, kRegPrimHiFifo = 0x2e8, kRegPrimHiTransColor = 0x2ec, kRegPrimHiCtrl = 0x2f0;
constexpr uint32_t kRegPrimHiFbOffset = 0x2f4, kRegPrimHiPosStart = 0x2f8, kRegPrimHiCenterOffset = 0x2fc;
constexpr uint32_t kRegStatus = 0x400, kRegTranset = 0x43c, kRegTranspace = 0x440;
constexpr uint32_t kVgaBase = 0x8000;      // 0x3c0 of the VGA registers
constexpr uint32_t kBltBase = 0x200000;    // host data of 2D operations, a 2 MB window
constexpr uint32_t kMmioMin = kBltBase + 4;

// GECMD
constexpr uint32_t kGecBlt = 0x1, kGecMonoTex = 0x2, kGecSrcSys = 0x40, kGecSrcMono = 0x100, kGecFixColorPat = 0x2000;
constexpr uint32_t kGecDecY = 0x4000, kGecDecX = 0x8000, kGecMonoPack = 0x20000;
constexpr uint32_t kRopSrcCopy = 0xcc, kRopPatCopy = 0xf0;
// GEMODE, PITCH, KEYCONTROL
constexpr uint32_t kGem8bpp = 0x000, kGem16bpp = 0x100, kGem32bpp = 0x300;
constexpr uint32_t kPitchEnable = 0x80000000u;
constexpr uint32_t kKeyByteDisableShift = 28;
// 2D limits: 12-bit positions and sizes, pitch in 8 bytes, base in 8 bytes below 512 MB
constexpr uint32_t kMax2dW = 2048, kMax2dH = 4096, kMaxPos = 4095, kMaxPitch = 0x7ff * 8;

// STATUS
constexpr uint32_t kStat3dBusy = 0x1, kStat2dBusy = 0x2, kStatCmdBusy = 0x80, kStatVqEmpty = 0x20000;

// Hardware icon: 64x64 ARGB8888, openchrome viaIGA1InitHI
constexpr uint32_t kHiControlArgb = 0x76000004, kPrimHiCtrlArgb = 0x36000004, kHiEnable = 1;
constexpr uint32_t kCursorBytes = 64 * 64 * 4;

} // namespace fb::unichrome
