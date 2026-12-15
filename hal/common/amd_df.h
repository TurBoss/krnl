// AMD Zen data fabric MMIO routing: address ranges the CPU forwards to the PCI root complex
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "hal/hal.h"
#include "x86_hwreg.h"

namespace hal::x86 {

// D18F0 MMIO base/limit/control sets of family 17h and Zen 3 family 19h; 64 KiB granularity.
struct AmdDf {
    static constexpr uint8_t  kSlot = 0x18;
    static constexpr uint32_t kSets = 8;
    static constexpr uint16_t kBase = 0x200, kLimit = 0x204, kCtrl = 0x208, kStride = 0x10;
    static constexpr uint32_t kRe = 1u << 0, kWe = 1u << 1;
};

inline bool amd_df_present(const CpuIdent& id) {
    if (id.vendor != Vendor::kAmd && id.vendor != Vendor::kHygon) return false;
    return id.family == 0x17u || (id.family == 0x19u && (id.model < 0x10u || (id.model >= 0x20u && id.model < 0x60u)));
}

inline bool pci_host_info_op(PciHostInfo* out) {
    const CpuIdent id = identify(native_source());
    *out = PciHostInfo{};
    out->cpu_family = id.family;
    out->cpu_model = id.model;
    if (cpuid_native(nullptr, 0x80000000u, 0).a >= 0x80000008u) out->phys_bits = cpuid_native(nullptr, 0x80000008u, 0).a & 0xFFu;
    if (id.vendor == Vendor::kAmd || id.vendor == Vendor::kHygon) {
        (void)rdmsr_native(nullptr, 0xC001001Au, &out->ram_top_low);  // TOP_MEM
        (void)rdmsr_native(nullptr, 0xC001001Du, &out->ram_top_high); // TOP_MEM2
    }
    return true;
}

inline bool pci_host_window_op(uint32_t idx, PciHostWindow* out) {
    Sideband& s = g_sideband;
    if (idx >= AmdDf::kSets || !s.cfg_read || !amd_df_present(identify(native_source()))) return false;
    const uint16_t off = static_cast<uint16_t>(idx * AmdDf::kStride);
    *out = PciHostWindow{};
    out->raw[0] = s.cfg_read(0, AmdDf::kSlot, 0, static_cast<uint16_t>(AmdDf::kBase + off));
    out->raw[1] = s.cfg_read(0, AmdDf::kSlot, 0, static_cast<uint16_t>(AmdDf::kLimit + off));
    out->raw[2] = s.cfg_read(0, AmdDf::kSlot, 0, static_cast<uint16_t>(AmdDf::kCtrl + off));
    out->base = static_cast<uint64_t>(out->raw[0]) << 16;
    out->limit = (static_cast<uint64_t>(out->raw[1]) << 16) | 0xFFFFu;
    out->enabled = (out->raw[2] & (AmdDf::kRe | AmdDf::kWe)) == (AmdDf::kRe | AmdDf::kWe);
    return true;
}

} // namespace hal::x86
