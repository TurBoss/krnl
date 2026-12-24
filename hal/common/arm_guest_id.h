// AArch64 guests: what they read from the ID registers, the host's values without the features that are not switched
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "hw/arm_id.h"

namespace hal::arm {

struct GuestId {
    uint32_t reg;
    uint64_t allow;
};

namespace guest_id_list {
using namespace hw::arm::id;

// The fields a guest sees of each ID register; registers that are not listed read as zero. Not among them: EL2, EL3,
// the GIC's system registers, RAS, SVE, SME, MPAM, AMU, MTE, pointer authentication, LS64, the PMU, SPE, trace,
// LORegions, WFxT (the exit of WFI has no time), MOPS and all that needs HCRX_EL2 or registers the stub does not switch.
inline constexpr GuestId kList[] = {
    {kPfr0, fields(pfr0::kState0, pfr0::kState1, pfr0::kState2, pfr0::kState3, pfr0::kCsv2, pfr0::kDit)},
    {kPfr1, fields(pfr1::kProgMod, pfr1::kGenTimer)},
    {kDfr0, fields(dfr0::kCopDbg)},
    {kMmfr0, kAll32}, {kMmfr0 + 1, kAll32}, {kMmfr0 + 2, kAll32}, {kMmfr3, kAll32},
    {kIsar0, kAll32}, {kIsar0 + 1, kAll32}, {kIsar0 + 2, kAll32}, {kIsar0 + 3, kAll32}, {kIsar0 + 4, kAll32}, {kIsar5, kAll32},
    {kMmfr4, fields(mmfr4::kAc2, mmfr4::kCnp, mmfr4::kHpds, mmfr4::kLsm, mmfr4::kCcidx)},
    {kIsar6, kAll32},
    {kMvfr0, kAll32}, {kMvfr0 + 1, kAll32}, {kMvfr2, kAll32},
    {kPfr2, fields(pfr2::kCsv3, pfr2::kSsbs)},
    {kAa64Pfr0, fields(aa64pfr0::kEl0, aa64pfr0::kEl1, aa64pfr0::kFp, aa64pfr0::kAdvSimd, aa64pfr0::kDit, aa64pfr0::kCsv2, aa64pfr0::kCsv3)},
    {kAa64Pfr1, fields(aa64pfr1::kBt, aa64pfr1::kSsbs)},
    {kAa64Dfr0, fields(aa64dfr0::kDebugVer, aa64dfr0::kBrps, aa64dfr0::kWrps, aa64dfr0::kCtxCmps, aa64dfr0::kDoubleLock)},
    {kAa64Isar0, fields(aa64isar0::kAes, aa64isar0::kSha1, aa64isar0::kSha2, aa64isar0::kCrc32, aa64isar0::kAtomic, aa64isar0::kRdm,
                        aa64isar0::kSha3, aa64isar0::kSm3, aa64isar0::kSm4, aa64isar0::kDp, aa64isar0::kFhm, aa64isar0::kTs, aa64isar0::kTlb,
                        aa64isar0::kRndr)},
    {kAa64Isar1, fields(aa64isar1::kDpb, aa64isar1::kJscvt, aa64isar1::kFcma, aa64isar1::kLrcpc, aa64isar1::kFrintts, aa64isar1::kSb,
                        aa64isar1::kSpecres, aa64isar1::kBf16, aa64isar1::kDgh, aa64isar1::kI8mm, aa64isar1::kXs)},
    {kAa64Isar2, fields(aa64isar2::kRpres, aa64isar2::kBc, aa64isar2::kClrbhb, aa64isar2::kRprfm, aa64isar2::kCssc)},
    {kAa64Mmfr0, fields(aa64mmfr0::kPaRange, aa64mmfr0::kAsidBits, aa64mmfr0::kBigEnd, aa64mmfr0::kSnsMem, aa64mmfr0::kBigEndEl0,
                        aa64mmfr0::kTGran16, aa64mmfr0::kTGran64, aa64mmfr0::kTGran4, aa64mmfr0::kExs)},
    {kAa64Mmfr1, fields(aa64mmfr1::kHafdbs, aa64mmfr1::kHpds, aa64mmfr1::kPan, aa64mmfr1::kEts, aa64mmfr1::kAfp, aa64mmfr1::kNTlbpa,
                        aa64mmfr1::kEcbhb)},
    {kAa64Mmfr2, fields(aa64mmfr2::kCnp, aa64mmfr2::kUao, aa64mmfr2::kLsm, aa64mmfr2::kIesb, aa64mmfr2::kVaRange, aa64mmfr2::kCcidx,
                        aa64mmfr2::kSt, aa64mmfr2::kAt, aa64mmfr2::kIds, aa64mmfr2::kTtl, aa64mmfr2::kBbm, aa64mmfr2::kE0pd)},
};
} // namespace guest_id_list

// The host's value of a listed register
inline uint64_t host_id(uint32_t reg) {
    uint64_t v = 0;
    switch (reg) {
#define KRNL_ID(crm, op2) case hw::arm::id::reg(crm, op2): asm volatile("mrs %0, s3_0_c0_c" #crm "_" #op2 : "=r"(v)); break;
        KRNL_ID(1, 0) KRNL_ID(1, 1) KRNL_ID(1, 2) KRNL_ID(1, 4) KRNL_ID(1, 5) KRNL_ID(1, 6) KRNL_ID(1, 7)
        KRNL_ID(2, 0) KRNL_ID(2, 1) KRNL_ID(2, 2) KRNL_ID(2, 3) KRNL_ID(2, 4) KRNL_ID(2, 5) KRNL_ID(2, 6) KRNL_ID(2, 7)
        KRNL_ID(3, 0) KRNL_ID(3, 1) KRNL_ID(3, 2) KRNL_ID(3, 4)
        KRNL_ID(4, 0) KRNL_ID(4, 1) KRNL_ID(5, 0) KRNL_ID(6, 0) KRNL_ID(6, 1) KRNL_ID(6, 2) KRNL_ID(7, 0) KRNL_ID(7, 1) KRNL_ID(7, 2)
#undef KRNL_ID
    default: break;
    }
    return v;
}

// pa_range: PARange of the guest physical addresses a guest has
inline uint64_t guest_id(uint32_t reg, uint64_t pa_range) {
    using namespace hw::arm::id;
    const auto capped = [](uint64_t v, unsigned lsb, uint64_t most) { return (v >> lsb & 15) > most ? (v & ~fields(lsb)) | most << lsb : v; };
    for (const GuestId& g : guest_id_list::kList) {
        if (g.reg != reg) continue;
        uint64_t v = host_id(reg) & g.allow;
        if (reg == kAa64Pfr0) v = capped(capped(v, aa64pfr0::kEl1, kEl1Aarch64Only), aa64pfr0::kCsv2, kCsv2NoRegisters);
        if (reg == kAa64Mmfr0) v = capped(v, aa64mmfr0::kPaRange, pa_range);
        return v;
    }
    return 0;
}

} // namespace hal::arm
