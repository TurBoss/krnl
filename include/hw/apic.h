// Local APIC and I/O APIC of the PC, for drivers and device models
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hw {

inline constexpr uint32_t kLapicBase = 0xFEE00000, kLapicBytes = 0x1000, kIoApicBase = 0xFEC00000, kIoApicBytes = 0x1000;

// Registers by their offset; x2APIC has them as the MSRs kMsrX2Apic + offset / 16.
inline constexpr uint32_t kApicId = 0x020, kApicVersion = 0x030, kApicTpr = 0x080, kApicPpr = 0x0A0, kApicEoi = 0x0B0, kApicLdr = 0x0D0, kApicDfr = 0x0E0, kApicSvr = 0x0F0,
                          kApicIsr = 0x100, kApicTmr = 0x180, kApicIrr = 0x200, kApicEsr = 0x280, kApicIcrLow = 0x300, kApicIcrHigh = 0x310, kApicLvtTimer = 0x320,
                          kApicLvtThermal = 0x330, kApicLvtPerf = 0x340, kApicLvtLint0 = 0x350, kApicLvtLint1 = 0x360, kApicLvtError = 0x370, kApicTimerInit = 0x380,
                          kApicTimerCount = 0x390, kApicTimerDiv = 0x3E0, kApicSelfIpi = 0x3F0;
inline constexpr uint32_t kMsrX2Apic = 0x800, kMsrX2ApicEnd = 0x900, kMsrTscDeadline = 0x6E0;
inline constexpr uint64_t kApicBaseBsp = 1u << 8, kApicBaseX2 = 1u << 10, kApicBaseEnable = 1u << 11; // kMsrApicBase

inline constexpr uint32_t kApicSvrEnable = 1u << 8;
inline constexpr uint32_t kApicLvtMasked = 1u << 16, kApicLvtPeriodic = 1u << 17, kApicLvtDeadline = 2u << 17;

// Interrupt command, redirection entries and MSI data share these.
inline constexpr uint32_t kApicModeShift = 8, kApicModeMask = 7u << kApicModeShift;
enum ApicMode : uint32_t { kApicFixed = 0, kApicLowest = 1, kApicSmi = 2, kApicNmi = 4, kApicInit = 5, kApicStartup = 6, kApicExtInt = 7 };
inline constexpr uint32_t kApicLogical = 1u << 11, kApicPending = 1u << 12, kApicAssert = 1u << 14, kApicLevel = 1u << 15;
inline constexpr uint32_t kApicShorthandShift = 18; // 1 self, 2 all, 3 all but self

inline constexpr uint32_t kIoApicSelect = 0x00, kIoApicWindow = 0x10;
inline constexpr uint32_t kIoApicRegId = 0, kIoApicRegVersion = 1, kIoApicRegEntries = 0x10; // two for each pin
inline constexpr uint32_t kIoApicActiveLow = 1u << 13, kIoApicRemoteIrr = 1u << 14, kIoApicMasked = 1u << 16;

// A message to interrupt a CPU: bits 19:12 of the address are its ID, bit 2 its logical one
inline constexpr uint32_t kMsiAddress = 0xFEE00000, kMsiAddressMask = 0xFFF00000, kMsiDestShift = 12, kMsiLogical = 1u << 2;

} // namespace hw
