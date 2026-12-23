// Unified Intel Wi-Fi PCI driver entry point (ipw2x00, iwlegacy, iwlwifi DVM/MVM/MLD)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-wifi/common.h"

namespace net {

bool intel_wifi_claims(uint16_t vendor_id, uint16_t device_id) {
    return iwl::claims_pci(vendor_id, device_id);
}

NicDev* probe_intel_wifi_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    const iwl::ChipInfo* chip = iwl::find_chip(pinfo.vendor, pinfo.device);
    if (!chip) return nullptr;

    switch (chip->family) {
    case iwl::Family::kIpw2100:
    case iwl::Family::kIpw2200:
        return iwl::probe_ipw2x00(ring, pinfo, *chip);
    case iwl::Family::kIwl3945:
    case iwl::Family::kIwl4965:
    case iwl::Family::kDvm:
        return iwl::probe_legacy_dvm(ring, pinfo, *chip);
    case iwl::Family::kMvm:
    case iwl::Family::kMld:
        return iwl::probe_mvm_mld(ring, pinfo, *chip);
    }
    return nullptr;
}

} // namespace net
