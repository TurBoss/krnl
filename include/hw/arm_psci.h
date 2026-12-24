// Power State Coordination Interface (DEN 0022): function identifiers and results
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hw::psci {

// In x0 of an SMC or HVC. Functions with addresses also exist for registers of 64 bits: kCall64 instead of kCall32.
inline constexpr uint64_t kCall32 = 0x84000000u, kCall64 = 0xC4000000u, kCallWide = kCall32 ^ kCall64;
inline constexpr uint64_t kVersion = kCall32 | 0, kCpuSuspend32 = kCall32 | 1, kCpuOff = kCall32 | 2, kCpuOn32 = kCall32 | 3;
inline constexpr uint64_t kAffinityInfo32 = kCall32 | 4, kMigrateInfoType = kCall32 | 6, kSystemOff = kCall32 | 8;
inline constexpr uint64_t kSystemReset = kCall32 | 9, kFeatures = kCall32 | 10;
inline constexpr uint64_t kCpuSuspend = kCall64 | 1, kCpuOn = kCall64 | 3, kAffinityInfo = kCall64 | 4;

inline constexpr uint64_t kVersion1_0 = 1u << 16;
inline constexpr uint64_t kAffinityOn = 0, kAffinityOff = 1, kAffinityOnPending = 2;
inline constexpr uint64_t kMigrateNotNeeded = 2; // MIGRATE_INFO_TYPE: no Trusted OS, or one that needs no migration

inline constexpr int64_t kSuccess = 0, kNotSupported = -1, kInvalidParameters = -2, kDenied = -3, kAlreadyOn = -4;
inline constexpr int64_t kOnPending = -5, kInternalFailure = -6, kNotPresent = -7, kDisabled = -8, kInvalidAddress = -9;

} // namespace hw::psci
