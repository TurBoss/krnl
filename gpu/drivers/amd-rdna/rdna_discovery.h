// AMD IP discovery table: IP versions, register bases and GC configuration
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "core/vec.h"
#include <stdint.h>

namespace fb::rdna {

// Hardware IDs from AMD's soc15_hw_ip.h.
enum HwId : uint16_t {
    kHwMp1 = 1, kHwSmuio = 4, kHwGc = 11, kHwVcn = 12, kHwMmhub = 34, kHwAthub = 35, kHwOss = 40,
    kHwHdp = 41, kHwSdma0 = 42, kHwSdma1 = 43, kHwNbif = 108, kHwMp0 = 255, kHwDmu = 271,
};

constexpr uint32_t ip_version(uint32_t major, uint32_t minor, uint32_t rev) {
    return major << 16 | minor << 8 | rev;
}

struct IpBlock {
    uint16_t hw_id = 0;
    uint8_t instance = 0, major = 0, minor = 0, revision = 0, harvest = 0;
    uint32_t first_base = 0, bases = 0; // range in Discovery::base_list
    uint32_t version() const { return ip_version(major, minor, revision); }
};

// Fields of the GC table common to its versions 1 and 2.
struct GcInfo {
    uint32_t se = 0, wgp_per_sa = 0, rb_per_se = 0, gl2c = 0, sa_per_se = 0, lds = 0;
};

struct Discovery {
    gpu::Vec<IpBlock> ips;
    gpu::Vec<uint32_t> base_list;
    GcInfo gc;

    // Validates signatures and checksums. Register bases are dword offsets
    // into the MMIO BAR; 64-bit tables keep the low 30 bits like amdgpu.
    bool parse(const uint8_t* bin, uint32_t size);
    const IpBlock* find(uint16_t hw_id, uint8_t instance = 0) const;
    uint32_t version(uint16_t hw_id, uint8_t instance = 0) const {
        const auto* ip = find(hw_id, instance);
        return ip ? ip->version() : 0;
    }
    // Zero if the block or segment does not exist.
    uint32_t base(uint16_t hw_id, uint32_t segment, uint8_t instance = 0) const;
};

// The table is in the last 64 KiB of VRAM, written by the IFWI at power-on.
constexpr uint32_t kDiscoveryOffset = 64u << 10, kDiscoveryBytes = 10u << 10;

} // namespace fb::rdna
