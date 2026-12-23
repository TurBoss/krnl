// VGA: ports and registers, for virtual machines
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hw {

inline constexpr uint16_t kVgaFirst = 0x3B0, kVgaColorFirst = 0x3D0, kVgaLast = 0x3DF; // the CRTC and status ports are at 3Bxh with misc output bit 0 clear
inline constexpr uint16_t kVgaAttrIndex = 0x3C0, kVgaAttrRead = 0x3C1, kVgaMiscWrite = 0x3C2, kVgaSeqIndex = 0x3C4, kVgaSeqData = 0x3C5, kVgaDacMask = 0x3C6, kVgaDacRead = 0x3C7;
inline constexpr uint16_t kVgaDacWrite = 0x3C8, kVgaDacData = 0x3C9, kVgaMiscRead = 0x3CC, kVgaGcIndex = 0x3CE, kVgaGcData = 0x3CF, kVgaCrtcIndex = 0x3D4, kVgaCrtcData = 0x3D5, kVgaStatus = 0x3DA;

inline constexpr uint32_t kVgaSeqRegs = 5, kVgaCrtcRegs = 25, kVgaGcRegs = 9, kVgaAttrRegs = 21;

inline constexpr uint8_t kVgaMiscColor = 0x01;
inline constexpr uint8_t kVgaStatusBlank = 0x01, kVgaStatusRetrace = 0x08;
inline constexpr uint8_t kVgaAttrOn = 0x20; // of the index: the palette goes to the display

// Sequencer
inline constexpr uint32_t kVgaSeqMap = 2, kVgaSeqMemory = 4;
inline constexpr uint8_t kVgaSeqChain4 = 0x08;
// Graphics controller
inline constexpr uint32_t kVgaGcSet = 0, kVgaGcSetEnable = 1, kVgaGcCompare = 2, kVgaGcRotate = 3, kVgaGcReadMap = 4, kVgaGcMode = 5, kVgaGcMisc = 6, kVgaGcCare = 7, kVgaGcMask = 8;
inline constexpr uint8_t kVgaGcReadCompare = 0x08, kVgaGcShift2 = 0x20, kVgaGcShift256 = 0x40, kVgaGcGraphics = 0x01;
// CRTC
inline constexpr uint32_t kVgaCrtcColumns = 0x01, kVgaCrtcOverflow = 0x07, kVgaCrtcMaxScan = 0x09, kVgaCrtcCursorStart = 0x0A, kVgaCrtcCursorEnd = 0x0B, kVgaCrtcStartHigh = 0x0C, kVgaCrtcStartLow = 0x0D;
inline constexpr uint32_t kVgaCrtcCursorHigh = 0x0E, kVgaCrtcCursorLow = 0x0F, kVgaCrtcRetraceEnd = 0x11, kVgaCrtcLines = 0x12, kVgaCrtcOffset = 0x13, kVgaCrtcUnderline = 0x14, kVgaCrtcMode = 0x17;
inline constexpr uint8_t kVgaCrtcProtect = 0x80, kVgaCrtcDoubleScan = 0x80, kVgaCrtcCursorOff = 0x20, kVgaCrtcDwords = 0x40, kVgaCrtcBytes = 0x40; // of the underline and the mode register
// Attribute controller
inline constexpr uint32_t kVgaAttrMode = 0x10, kVgaAttrSelect = 0x14;
inline constexpr uint8_t kVgaAttrBlink = 0x08;

} // namespace hw
