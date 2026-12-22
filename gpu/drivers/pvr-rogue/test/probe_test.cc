// Host checks for the PowerVR Rogue Phase 0 identification probe
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/pvr-rogue/regs.h"
#include <cassert>
#include <cstdio>
#include <cstring>

int main() {
    namespace rogue = pvr::rogue;
    static_assert(rogue::kMmioSize == 0x100000u);
    static_assert(rogue::kIrq == 82);
    static_assert(rogue::kPbvncLo == 0x20u);
    static_assert(rogue::kPbvncHi == 0x24u);
    static_assert(rogue::kExpectedBvnc == 0x00240032003600B6ULL);
    assert(rogue::kBvncB == 36 && rogue::kBvncV == 50 &&
           rogue::kBvncN == 54 && rogue::kBvncC == 182);
    assert(rogue::bvnc_from_id(0x003600B6u, 0x00240032u) == 0x00240032003600B6ULL);
    assert(rogue::bvnc_from_id(0u, 0u) == 0);
    assert(rogue::bvnc_from_id(0xFFFFFFFFu, 0xFFFFFFFFu) == 0xFFFFFFFFFFFFFFFFULL);

    // Multi-BVNC device database (Mesa pvr_device_info + fml13v05-linux).
    const rogue::DeviceInfo* bxe = rogue::find_device_info(rogue::kBvncBxe4_32);
    assert(bxe && std::strcmp(bxe->name, "BXE-4-32") == 0 && bxe->fw_proc == rogue::FwProcessor::kMips);
    const rogue::DeviceInfo* bxm = rogue::find_device_info(rogue::kBvncBxm4_64);
    assert(bxm && std::strcmp(bxm->name, "BXM-4-64") == 0 && bxm->fw_proc == rogue::FwProcessor::kRiscv);
    const rogue::DeviceInfo* bxm2 = rogue::find_device_info(rogue::kBvncBxm4_64V2);
    assert(bxm2 && std::strcmp(bxm2->name, "BXM-4-64") == 0 && bxm2->fw_proc == rogue::FwProcessor::kRiscv);
    const rogue::DeviceInfo* bxs = rogue::find_device_info(rogue::kBvncBxs4_64);
    assert(bxs && std::strcmp(bxs->name, "BXS-4-64") == 0 && bxs->fw_proc == rogue::FwProcessor::kRiscv);
    const rogue::DeviceInfo* axe = rogue::find_device_info(rogue::kBvncAxe1_16M);
    assert(axe && std::strcmp(axe->name, "AXE-1-16M") == 0 && axe->fw_proc == rogue::FwProcessor::kMips && axe->has_brn71242);
    assert(rogue::find_device_info(0x123456789ABCDEF0ULL) == nullptr);

    std::puts("pvr-rogue probe constants: ok");
    return 0;
}
