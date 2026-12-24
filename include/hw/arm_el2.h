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
#define KRNL_CNTHCTL_GUEST 1         // EL1PCTEN: a guest reads the physical count, its physical timer traps
#define KRNL_MDCR_TRAPS   0xe60      // TPMCR, TPM, TDA, TDOSA, TDRA: a guest has no debug and PMU registers
#define KRNL_SPSR_EL1H    0x3c5      // DAIF masked
#define KRNL_SPSR_EL2H    0x3c9
#define KRNL_ICC_SRE_EL2  s3_4_c12_c9_5
#define KRNL_ICH_HCR_EL2  s3_4_c12_c11_0
#define KRNL_ICH_VTR_EL2  s3_4_c12_c11_1
#define KRNL_ICH_VMCR_EL2 s3_4_c12_c11_7
#define KRNL_ICC_SRE_ENABLE 8        // ICC_SRE_EL2: EL1 has ICC_SRE_EL1; without it the register traps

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
constexpr uint64_t kS2MemDevice = 1u << 2;     // MemAttr: Device-nGnRE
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
// The register of a trapped MRS, MSR or system instruction, as the syndrome has it
constexpr unsigned kIssSysOp0Shift = 20, kIssSysOp2Shift = 17, kIssSysOp1Shift = 14, kIssSysCrnShift = 10, kIssSysCrmShift = 1;
constexpr uint64_t iss_sys(uint64_t op0, uint64_t op1, uint64_t crn, uint64_t crm, uint64_t op2) {
    return op0 << kIssSysOp0Shift | op2 << kIssSysOp2Shift | op1 << kIssSysOp1Shift | crn << kIssSysCrnShift | crm << kIssSysCrmShift;
}
constexpr uint64_t kIssSysRegister = iss_sys(3, 7, 15, 15, 7);
constexpr uint64_t kSysIdSpace = iss_sys(3, 0, 0, 0, 0), kSysIdSpaceMask = iss_sys(3, 7, 15, 8, 0); // CRm 1 .. 7 of it: the ID registers
constexpr uint64_t kSysActlrEl1 = iss_sys(3, 0, 1, 0, 1);
constexpr uint64_t kSysCntpTval = iss_sys(3, 3, 14, 2, 0), kSysCntpCtl = iss_sys(3, 3, 14, 2, 1), kSysCntpCval = iss_sys(3, 3, 14, 2, 2);
constexpr uint64_t kSysIccSgi1r = iss_sys(3, 0, 12, 11, 5), kSysIccSgi0r = iss_sys(3, 0, 12, 11, 7), kSysIccSre = iss_sys(3, 0, 12, 12, 5);
constexpr uint64_t kSysOp0Mask = iss_sys(3, 0, 0, 0, 0), kSysOp0Debug = iss_sys(2, 0, 0, 0, 0);
// DC ISW, CSW and CISW: op0 1, op1 0, CRn 7, op2 2, with CRm 6, 10 and 14
constexpr uint64_t kSysDcSetWay = iss_sys(1, 0, 7, 2, 2), kSysDcSetWayMask = iss_sys(3, 7, 15, 3, 7);
// Aborts: ISV tells that SAS (the size), SSE (sign extension), SRT (the register) and SF (all 64 bits) are valid
constexpr uint64_t kIssIsv = 1u << 24, kIssSse = 1u << 21, kIssSf = 1u << 15, kIssCm = 1u << 8, kIssS1Ptw = 1u << 7;
constexpr uint64_t kIssWnr = 1u << 6;
constexpr unsigned kIssSasShift = 22, kIssSrtShift = 16;
constexpr uint32_t kFscMask = 0x3F, kFscLevels = 3, kFscTranslation = 0x04, kFscPermission = 0x0C, kFscTlbConflict = 0x30;

constexpr uint64_t kHpfarFipa = 0x0000'0FFF'FFFF'FFF0; // the page of the guest physical address, from bit 4
constexpr uint64_t kHpfarNone = ~0ull;                 // what the stub stores where it found none

// SPSR_EL2
constexpr uint64_t kSpsrMode = 0x1F, kSpsrEl0t = 0, kSpsrEl1t = 4, kSpsrEl1h = 5, kSpsrUser32 = 0x10;
constexpr uint64_t kSpsrDaif = 0xFu << 6, kSpsrSsbs = 1u << 12, kSpsrPan = 1u << 22, kSpsrDit = 1u << 24, kSpsrNzcv = 0xFu << 28;

// An exception to EL1 (DDI 0487, AArch64.TakeException): the offset of its synchronous vector by where it came from, and
// what SCTLR_EL1 says of the new PSTATE
constexpr uint64_t kVectorEl1t = 0x000, kVectorEl1h = 0x200, kVectorEl0 = 0x400, kVectorEl0User32 = 0x600;
constexpr uint64_t kSctlrSpan = 1u << 23, kSctlrDssbs = 1ull << 44; // PAN stays as it is; SSBS of the handler
constexpr uint64_t kEsrUnknown = kEsrIl; // EC 0: an instruction that is not defined

constexpr uint64_t kMpidrRes1 = 1u << 31;

// ISR_EL1: an interrupt of the host is pending
constexpr uint64_t kIsrPending = 7u << 6;

// CNTV_CTL_EL0
constexpr uint64_t kTimerEnable = 1, kTimerMask = 2, kTimerStatus = 4;

// The interrupts of a CPU's timers, as the Base System Architecture (DEN 0094) assigns them
constexpr uint32_t kHypervisorTimerPpi = 26, kVirtualTimerPpi = 27, kSecureTimerPpi = 29, kPhysicalTimerPpi = 30;

} // namespace hw::arm
#endif
