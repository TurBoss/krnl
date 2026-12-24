// AArch64 EL2: bits of the hypervisor's system registers (Arm Architecture Reference Manual for A-profile, DDI 0487)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

// For the assembler as well
#define KRNL_HCR_RW       0x80000000 // HCR_EL2 of the host: EL1 is AArch64, nothing traps
#define KRNL_SCTLR_EL2    0x30c51830 // RES1 and I: the MMU and the data cache of EL2 stay off
#define KRNL_SCTLR_EL1    0x30d00800 // RES1: MMU and caches off
#define KRNL_CPTR_EL2     0x33ff     // RES1 (with TZ: SVE traps); FP and SIMD do not trap
#define KRNL_CNTHCTL_HOST 3          // EL1PCTEN, EL1PCEN: counter and timer of EL1 are the physical ones
#define KRNL_MDCR_TRAPS   0xe60      // TPMCR, TPM, TDA, TDOSA, TDRA: a guest has no debug and PMU registers
#define KRNL_SPSR_EL1H    0x3c5      // DAIF masked
#define KRNL_SPSR_EL2H    0x3c9
#define KRNL_ICC_SRE_EL2  s3_4_c12_c9_5
#define KRNL_ICH_HCR_EL2  s3_4_c12_c11_0

#ifndef __ASSEMBLER__
#include <stdint.h>

namespace hw::arm {

// HCR_EL2
constexpr uint64_t kHcrVm = 1u << 0, kHcrSwio = 1u << 1, kHcrFmo = 1u << 3, kHcrImo = 1u << 4, kHcrAmo = 1u << 5;
constexpr uint64_t kHcrVf = 1u << 6, kHcrVi = 1u << 7; // a virtual FIQ, IRQ is pending
constexpr uint64_t kHcrFb = 1u << 9, kHcrBsuInner = 1u << 10; // TLB and cache instructions of one CPU reach all
constexpr uint64_t kHcrTwi = 1u << 13, kHcrTid3 = 1u << 18, kHcrTsc = 1u << 19, kHcrTidcp = 1u << 20;
constexpr uint64_t kHcrTacr = 1u << 21, kHcrTsw = 1u << 22;
// A guest: host interrupts, WFI, SMC, the ID registers, ACTLR_EL1, IMPLEMENTATION DEFINED registers and cache
// instructions by set and way come to EL2
constexpr uint64_t kHcrGuest = KRNL_HCR_RW | kHcrVm | kHcrSwio | kHcrFmo | kHcrImo | kHcrAmo | kHcrFb | kHcrBsuInner |
                               kHcrTwi | kHcrTid3 | kHcrTsc | kHcrTidcp | kHcrTacr | kHcrTsw;

// VTCR_EL2: granule of 4 KiB, walks in write-back memory, inner shareable, from level 1
constexpr uint64_t kVtcrRes1 = 1u << 31, kVtcrSl0Level1 = 1u << 6, kVtcrWalkCached = (1u << 8) | (1u << 10) | (3u << 12);
constexpr unsigned kVtcrPsShift = 16;
constexpr unsigned kVttbrVmidShift = 48;

// A descriptor of the second stage
constexpr uint64_t kS2Valid = 1, kS2Table = 2; // with kS2Valid: a table, or at the last level a page
constexpr uint64_t kS2MemNormal = 0xFu << 2;   // MemAttr: Normal, write-back cacheable
constexpr uint64_t kS2Read = 1u << 6, kS2Write = 1u << 7, kS2Inner = 3u << 8, kS2Af = 1u << 10, kS2Xn = 1ull << 54;
constexpr uint64_t kS2Address = 0x0000'FFFF'FFFF'F000;

// ID_AA64MMFR0_EL1
constexpr unsigned kMmfr0TGran4Shift = 28, kMmfr0TGran4_2Shift = 40;
constexpr uint8_t kPaRangeBits[] = {32, 36, 40, 42, 44, 48};

// ESR_EL2
constexpr unsigned kEsrEcShift = 26;
constexpr uint64_t kEsrIl = 1u << 25; // an instruction of 32 bits
constexpr uint32_t kEcWfx = 0x01, kEcHvc = 0x16, kEcSmc = 0x17, kEcSys = 0x18, kEcInsnAbort = 0x20, kEcDataAbort = 0x24;
constexpr uint64_t kIssWfe = 1u << 0;
constexpr uint64_t kIssSysRead = 1u << 0;
constexpr unsigned kIssSysRtShift = 5;
// Aborts: ISV tells that SAS (the size), SSE (sign extension), SRT (the register) and SF (all 64 bits) are valid
constexpr uint64_t kIssIsv = 1u << 24, kIssSse = 1u << 21, kIssSf = 1u << 15, kIssCm = 1u << 8, kIssS1Ptw = 1u << 7;
constexpr uint64_t kIssWnr = 1u << 6;
constexpr unsigned kIssSasShift = 22, kIssSrtShift = 16;
constexpr uint32_t kFscMask = 0x3F, kFscLevels = 3, kFscTranslation = 0x04, kFscPermission = 0x0C, kFscTlbConflict = 0x30;

constexpr uint64_t kHpfarFipa = 0x0000'0FFF'FFFF'FFF0; // the page of the guest physical address, from bit 4
constexpr uint64_t kHpfarNone = ~0ull;                 // what the stub stores where it found none

// SPSR_EL2
constexpr uint64_t kSpsrMode = 0x1F, kSpsrEl0t = 0, kSpsrEl1t = 4, kSpsrEl1h = 5, kSpsrUser32 = 0x10;

// CNTV_CTL_EL0
constexpr uint64_t kTimerEnable = 1, kTimerMask = 2;

constexpr uint32_t kVirtualTimerPpi = 27;

} // namespace hw::arm
#endif
