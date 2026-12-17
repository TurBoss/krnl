// IEEE 1394 OHCI 1.1 PCI host controller driver interface
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/pci.h"
#include "common/pci_client.h"
#include "common/ring_client.h"
#include "core/firewire.h"

namespace firewire {

// IEEE 1394 OHCI 1.1 MMIO Register Offsets (BAR0)
namespace ohci_reg {
inline constexpr uintptr_t kVersion             = 0x000u;
inline constexpr uintptr_t kGuidRom             = 0x004u;
inline constexpr uintptr_t kAtRetries           = 0x008u;
inline constexpr uintptr_t kCsrData             = 0x00Cu;
inline constexpr uintptr_t kCsrCompareData      = 0x010u;
inline constexpr uintptr_t kCsrControl          = 0x014u;
inline constexpr uintptr_t kConfigRomHdr        = 0x018u;
inline constexpr uintptr_t kBusId               = 0x01Cu;
inline constexpr uintptr_t kBusOptions          = 0x020u;
inline constexpr uintptr_t kGuidHi              = 0x024u;
inline constexpr uintptr_t kGuidLo              = 0x028u;
inline constexpr uintptr_t kConfigRomMap        = 0x034u;
inline constexpr uintptr_t kPostedWriteAddrLo   = 0x038u;
inline constexpr uintptr_t kPostedWriteAddrHi   = 0x03Cu;
inline constexpr uintptr_t kHcControlSet        = 0x050u;
inline constexpr uintptr_t kHcControlClear      = 0x054u;
inline constexpr uintptr_t kSelfIdBuffer        = 0x064u;
inline constexpr uintptr_t kSelfIdCount         = 0x068u;
inline constexpr uintptr_t kIrMultiChanMaskHiS  = 0x070u;
inline constexpr uintptr_t kIrMultiChanMaskHiC  = 0x074u;
inline constexpr uintptr_t kIrMultiChanMaskLoS  = 0x078u;
inline constexpr uintptr_t kIrMultiChanMaskLoC  = 0x07Cu;
inline constexpr uintptr_t kIntEventSet         = 0x080u;
inline constexpr uintptr_t kIntEventClear       = 0x084u;
inline constexpr uintptr_t kIntMaskSet          = 0x088u;
inline constexpr uintptr_t kIntMaskClear        = 0x08Cu;
inline constexpr uintptr_t kLinkControlSet      = 0x0E0u;
inline constexpr uintptr_t kLinkControlClear    = 0x0E4u;
inline constexpr uintptr_t kNodeId              = 0x0E8u;
inline constexpr uintptr_t kPhyControl          = 0x0ECu;
inline constexpr uintptr_t kAsyncReqFilterHiSet = 0x100u;
inline constexpr uintptr_t kAsyncReqFilterLoSet = 0x108u;
inline constexpr uintptr_t kPhyReqFilterHiSet   = 0x110u;
inline constexpr uintptr_t kPhyReqFilterLoSet   = 0x118u;
inline constexpr uintptr_t kPhyUpperBound       = 0x120u;
} // namespace ohci_reg

// Probe and initialize an IEEE 1394 OHCI 1.1 PCI host controller
// (cls == 0x0C, sub == 0x00, prog_if == 0x10).
// Returns an initialized FwHost* on success, or nullptr if not supported / init failed.
FwHost* probe_ohci_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);

} // namespace firewire
