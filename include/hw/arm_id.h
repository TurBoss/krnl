// AArch64 ID registers (DDI 0487, "Identification registers"): where they are and their fields of four bits
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hw::arm::id {

// An ID register is op0 3, op1 0, CRn 0 with CRm 1 .. 7 and op2: this number of it
constexpr uint32_t reg(uint32_t crm, uint32_t op2) { return crm * 8 + op2; }
constexpr uint32_t kPfr0 = reg(1, 0), kPfr1 = reg(1, 1), kDfr0 = reg(1, 2), kMmfr0 = reg(1, 4), kMmfr3 = reg(1, 7);
constexpr uint32_t kIsar0 = reg(2, 0), kIsar5 = reg(2, 5), kMmfr4 = reg(2, 6), kIsar6 = reg(2, 7);
constexpr uint32_t kMvfr0 = reg(3, 0), kMvfr2 = reg(3, 2), kPfr2 = reg(3, 4);
constexpr uint32_t kAa64Pfr0 = reg(4, 0), kAa64Pfr1 = reg(4, 1), kAa64Dfr0 = reg(5, 0);
constexpr uint32_t kAa64Isar0 = reg(6, 0), kAa64Isar1 = reg(6, 1), kAa64Isar2 = reg(6, 2);
constexpr uint32_t kAa64Mmfr0 = reg(7, 0), kAa64Mmfr1 = reg(7, 1), kAa64Mmfr2 = reg(7, 2);

// The mask of the fields that begin at these bits
template <class... Bit> constexpr uint64_t fields(Bit... lsb) { return ((uint64_t{15} << lsb) | ...); }
constexpr uint64_t kAll32 = 0xFFFFFFFF;

// Fields by their lowest bit
namespace pfr0 { constexpr unsigned kState0 = 0, kState1 = 4, kState2 = 8, kState3 = 12, kCsv2 = 16, kDit = 24; }
namespace pfr1 { constexpr unsigned kProgMod = 0, kGenTimer = 16; }
namespace dfr0 { constexpr unsigned kCopDbg = 0; }
namespace mmfr4 { constexpr unsigned kAc2 = 4, kCnp = 12, kHpds = 16, kLsm = 20, kCcidx = 24; }
namespace pfr2 { constexpr unsigned kCsv3 = 0, kSsbs = 4; }
namespace aa64pfr0 { constexpr unsigned kEl0 = 0, kEl1 = 4, kFp = 16, kAdvSimd = 20, kGic = 24, kDit = 48, kCsv2 = 56, kCsv3 = 60; }
namespace aa64pfr1 { constexpr unsigned kBt = 0, kSsbs = 4; }
namespace aa64dfr0 { constexpr unsigned kDebugVer = 0, kBrps = 12, kWrps = 20, kCtxCmps = 28, kDoubleLock = 36; }
namespace aa64isar0 {
constexpr unsigned kAes = 4, kSha1 = 8, kSha2 = 12, kCrc32 = 16, kAtomic = 20, kRdm = 28, kSha3 = 32, kSm3 = 36, kSm4 = 40, kDp = 44;
constexpr unsigned kFhm = 48, kTs = 52, kTlb = 56, kRndr = 60;
} // namespace aa64isar0
namespace aa64isar1 {
constexpr unsigned kDpb = 0, kJscvt = 12, kFcma = 16, kLrcpc = 20, kFrintts = 32, kSb = 36, kSpecres = 40, kBf16 = 44, kDgh = 48;
constexpr unsigned kI8mm = 52, kXs = 56;
} // namespace aa64isar1
namespace aa64isar2 { constexpr unsigned kRpres = 4, kBc = 20, kClrbhb = 28, kRprfm = 48, kCssc = 52; }
namespace aa64mmfr0 {
constexpr unsigned kPaRange = 0, kAsidBits = 4, kBigEnd = 8, kSnsMem = 12, kBigEndEl0 = 16, kTGran16 = 20, kTGran64 = 24, kTGran4 = 28;
constexpr unsigned kExs = 44;
} // namespace aa64mmfr0
namespace aa64mmfr1 { constexpr unsigned kHafdbs = 0, kHpds = 12, kPan = 20, kEts = 36, kAfp = 44, kNTlbpa = 48, kEcbhb = 60; }
namespace aa64mmfr2 {
constexpr unsigned kCnp = 0, kUao = 4, kLsm = 8, kIesb = 12, kVaRange = 16, kCcidx = 20, kSt = 28, kAt = 32, kIds = 36, kTtl = 48;
constexpr unsigned kBbm = 52, kE0pd = 60;
} // namespace aa64mmfr2

constexpr uint64_t kEl1Aarch64Only = 1; // of aa64pfr0::kEl1
constexpr uint64_t kGicSystemRegisters = 1; // of aa64pfr0::kGic: those of a GICv3
constexpr uint64_t kCsv2NoRegisters = 1; // of aa64pfr0::kCsv2: from 2 on SCXTNUM_ELx exist

} // namespace hw::arm::id
