// ARM Generic Interrupt Controller, architecture versions 2 (IHI 0048B) and 3 (IHI 0069): distributor, redistributor, CPU
// interface and the registers of the virtual CPU interface
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace hw::gic {

constexpr uint32_t kSgis = 16, kPrivate = 32; // INTIDs 0 .. 15 are SGIs, 16 .. 31 PPIs, the shared ones (SPIs) follow
constexpr uint32_t kMaxLines = 1020, kSpurious = 1023;
constexpr uint32_t kMaxCpus = 8; // a bit each in GICD_ITARGETSR and GICD_SGIR

// The distributor. Registers with a bit, two bits or a byte per interrupt are arrays from their address on.
constexpr uint32_t kDCtlr = 0x000, kDTyper = 0x004, kDIidr = 0x008, kDIgroupr = 0x080;
constexpr uint32_t kDIsenabler = 0x100, kDIcenabler = 0x180, kDIspendr = 0x200, kDIcpendr = 0x280;
constexpr uint32_t kDIsactiver = 0x300, kDIcactiver = 0x380, kDIpriorityr = 0x400, kDItargetsr = 0x800;
constexpr uint32_t kDIcfgr = 0xC00, kDSgir = 0xF00, kDCpendsgir = 0xF10, kDSpendsgir = 0xF20, kDPidr2 = 0xFE8, kDEnd = 0x1000;
constexpr uint32_t kDCtlrEnable = 1, kDCtlrEnableGrp1 = 2;
constexpr unsigned kDTyperCpusShift = 5; // CPUNumber: one less than there are; ITLinesNumber below it, in 32 lines less one
constexpr uint32_t kDIcfgrEdge = 2;      // of the two bits of an interrupt
constexpr uint32_t kDSgirId = 0xF, kDSgirTargets = 0xFF, kDSgirFilter = 3;
constexpr unsigned kDSgirTargetsShift = 16, kDSgirFilterShift = 24;
constexpr uint32_t kDSgirToList = 0, kDSgirToOthers = 1, kDSgirToSelf = 2;
constexpr uint32_t kDPidr2Version2 = 2u << 4; // ArchRev

// A CPU interface
constexpr uint32_t kCCtlr = 0x00, kCPmr = 0x04, kCBpr = 0x08, kCIar = 0x0C, kCEoir = 0x10, kCRpr = 0x14, kCHppir = 0x18;
constexpr uint32_t kCApr = 0xD0, kCIidr = 0xFC, kCDir = 0x1000, kCEnd = 0x2000;
constexpr uint32_t kCCtlrEnable = 1, kCCtlrEoiMode = 1u << 9; // EOImode: GICC_EOIR drops the priority only, GICC_DIR deactivates
constexpr uint32_t kCIarId = 0x3FF;
constexpr unsigned kCIarCpuShift = 10; // of an SGI: the CPU that sent it
constexpr uint32_t kCIidrVersion2 = 2u << 16; // architecture version
constexpr uint32_t kIdlePriority = 0xFF;

// GICv3: the distributor with affinity routing and one security state, and the two frames of a redistributor
constexpr uint32_t kDCtlrAre = 1u << 4, kDCtlrDs = 1u << 6;
constexpr uint32_t kDTyperNo1N = 1u << 25;
constexpr unsigned kDTyperIdBitsShift = 19; // one less than the bits of an INTID
constexpr uint32_t kDIgrpmodr = 0xD00, kDIrouter = 0x6000, kDPidr2V3 = 0xFFE8, kDEndV3 = 0x10000; // GICD_IROUTER: 8 bytes each
constexpr uint32_t kDPidr2Version3 = 3u << 4;
constexpr uint64_t kDIrouterAffinity = 0x00FF'FFFF; // Aff2, Aff1, Aff0; Aff3 is above bit 32
constexpr uint32_t kRCtlr = 0x00, kRIidr = 0x04, kRTyper = 0x08, kRWaker = 0x14, kRSgiFrame = 0x10000, kREnd = 0x20000;
constexpr uint32_t kRTyperLast = 1u << 4;
constexpr unsigned kRTyperNumberShift = 8, kRTyperAffinityShift = 32;
// ICC_SGI1R_EL1 and ICC_SGI0R_EL1
constexpr uint64_t kSgirTargets = 0xFFFF, kSgirIrm = 1ull << 40;
constexpr unsigned kSgirAff1Shift = 16, kSgirIdShift = 24, kSgirAff2Shift = 32, kSgirRsShift = 44, kSgirAff3Shift = 48;
constexpr uint32_t kSgirTargetsPerRange = 16;
constexpr uint64_t kSreEl1 = 7; // ICC_SRE_EL1: SRE, DFB, DIB

// The virtual interface control of a GICv2 (IHI 0048B, 5.3): GICH_*, with list registers of 32 bits from kHLr on
constexpr uint32_t kHHcr = 0x00, kHVtr = 0x04, kHVmcr = 0x08, kHApr = 0xF0, kHLr = 0x100;
constexpr uint32_t kHcrEn = 1; // GICH_HCR and ICH_HCR_EL2
constexpr uint32_t kVtrListRegs = 0x1F; // GICH_VTR and ICH_VTR_EL2: one less than there are (GICH_VTR has a bit more: up to 64)
constexpr unsigned kVtrPreBitsShift = 26, kVtrPriBitsShift = 29; // one less than the bits of the preemption and of the priority
constexpr unsigned kHVmcrPmrShift = 27, kHLrSourceShift = 10, kHLrPriorityShift = 23, kHLrStateShift = 28;
constexpr uint32_t kHVmcrEnableGrp0 = 1, kHVmcrEnableGrp1 = 2;
constexpr uint32_t kHLrId = 0x3FF, kHLrSource = 7, kHLrEoi = 1u << 19, kHLrGrp1 = 1u << 30;
constexpr unsigned kHLrPriorityUnused = 3; // the list register has the upper five bits of a priority
// ICH_VMCR_EL2 and ICH_LR<n>_EL2 (IHI 0069)
constexpr uint64_t kIchVmcrEnableGrp0 = 1, kIchVmcrEnableGrp1 = 2, kIchVmcrFiqEn = 1u << 3;
constexpr unsigned kIchVmcrPmrShift = 24, kIchLrPriorityShift = 48, kIchLrStateShift = 62;
constexpr uint64_t kIchLrId = 0xFFFF'FFFF, kIchLrEoi = 1ull << 41, kIchLrGrp1 = 1ull << 60;
constexpr uint32_t kLrPending = 1, kLrActive = 2; // the state of a list register
constexpr uint32_t kMaxListRegs = 16;             // of ICH_LR<n>_EL2
constexpr uint32_t kMaxActivePriorityRegs = 4;    // ICH_AP0R<n>_EL2 and ICH_AP1R<n>_EL2: 32 preemption levels each

// Cells of an interrupt in a device tree: the kind, the number within the kind, the trigger and for a PPI its CPUs
constexpr uint32_t kFdtSpi = 0, kFdtPpi = 1, kFdtLevelHigh = 4;
constexpr unsigned kFdtPpiCpusShift = 8;

} // namespace hw::gic
