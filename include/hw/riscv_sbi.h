// RISC-V Supervisor Binary Interface (SBI specification 1.0): extensions, functions and errors
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hw::sbi {

// a7
constexpr uint64_t kLegacySetTimer = 0, kLegacyPutChar = 1, kLegacyGetChar = 2, kLegacyShutdown = 8;
constexpr uint64_t kExtBase = 0x10, kExtTime = 0x54494D45, kExtIpi = 0x735049, kExtRfence = 0x52464E43, kExtHsm = 0x48534D;
constexpr uint64_t kExtReset = 0x53525354, kExtConsole = 0x4442434E;

// a6
constexpr uint64_t kBaseSpecVersion = 0, kBaseImplId = 1, kBaseImplVersion = 2, kBaseProbe = 3, kBaseVendor = 4, kBaseArch = 5, kBaseImp = 6;
constexpr uint64_t kHsmStart = 0, kHsmStop = 1, kHsmStatus = 2;
constexpr uint64_t kConsoleWrite = 0, kConsoleRead = 1, kConsoleWriteByte = 2;
constexpr uint64_t kRfenceFenceI = 0, kRfenceLast = 6; // all of them fence addresses

constexpr uint64_t kSpecVersion1 = 1u << 24;
constexpr uint64_t kHsmStarted = 0, kHsmStopped = 1;
constexpr uint64_t kResetShutdown = 0, kResetCold = 1, kResetWarm = 2;

constexpr int64_t kOk = 0, kErrFailed = -1, kErrNotSupported = -2, kErrInvalidParam = -3, kErrAlreadyAvailable = -6;

} // namespace hw::sbi
