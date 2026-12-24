// ARM Generic Interrupt Controller, architecture version 2 (IHI 0048B): the registers of the distributor and of a CPU interface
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
constexpr uint32_t kDCtlrEnable = 1;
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

// Cells of an interrupt in a device tree: the kind, the number within the kind, the trigger and for a PPI its CPUs
constexpr uint32_t kFdtSpi = 0, kFdtPpi = 1, kFdtLevelHigh = 4;
constexpr unsigned kFdtPpiCpusShift = 8;

} // namespace hw::gic
