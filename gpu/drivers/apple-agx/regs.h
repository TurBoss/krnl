// Apple AGX (G13/G14) GPU: chip table, SGX registers and the firmware endpoint messages
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Values from Asahi Linux drm/asahi hw/*.rs, regs.rs and gpu.rs (documentation only, cited per table).

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace fb::apple_agx {

enum class Gen : uint8_t { kUnknown = 0, kG13 = 13, kG14 = 14 };
enum class Variant : uint8_t { kG, kS, kC, kD }; // base, Pro, Max, Ultra

// hw/t8103.rs:9-20, t8112.rs:9-20, t600x.rs:46-160, t602x.rs:49-178
struct ChipInfo {
    const char* compat;
    const char* soc_name;
    Gen gen;
    Variant variant;
    uint16_t chip_id;
    uint8_t dies, max_clusters, max_cores; // cores per cluster
    uint8_t uat_oas;                       // output address bits of the UAT
};

// Render target sample counts as bits: 1, 2 and 4 on G13 and G14 (agx_pipe.c:2227-2228)
constexpr uint32_t sample_counts(Gen g) { return g == Gen::kG13 || g == Gen::kG14 ? 1u | 2u | 4u : 1u; }

inline constexpr ChipInfo kChipTable[] = {
    {"apple,agx-t8103", "M1", Gen::kG13, Variant::kG, 0x8103, 1, 1, 8, 40},
    {"apple,agx-t6000", "M1 Pro", Gen::kG13, Variant::kS, 0x6000, 1, 2, 8, 42},
    {"apple,agx-t6001", "M1 Max", Gen::kG13, Variant::kC, 0x6001, 1, 4, 8, 42},
    {"apple,agx-t6002", "M1 Ultra", Gen::kG13, Variant::kD, 0x6002, 2, 8, 8, 42},
    {"apple,agx-t8112", "M2", Gen::kG14, Variant::kG, 0x8112, 1, 1, 10, 40},
    {"apple,agx-t6020", "M2 Pro", Gen::kG14, Variant::kS, 0x6020, 1, 2, 10, 42},
    {"apple,agx-t6021", "M2 Max", Gen::kG14, Variant::kC, 0x6021, 1, 4, 10, 42},
    {"apple,agx-t6022", "M2 Ultra", Gen::kG14, Variant::kD, 0x6022, 2, 8, 10, 42},
};

inline bool compat_eq(const char* a, const char* b) {
    if (!a || !b) return false;
    while (*a && *b)
        if (*a++ != *b++) return false;
    return *a == '\0' && *b == '\0';
}

inline const ChipInfo* lookup_chip(const char* compat) {
    for (const auto& c : kChipTable)
        if (compat_eq(compat, c.compat)) return &c;
    return nullptr;
}

constexpr const char* gen_name(Gen g) { return g == Gen::kG13 ? "G13" : g == Gen::kG14 ? "G14" : "unknown"; }

// ASC coprocessor CPU control in the "asc" region (regs.rs:197-203, m1n1 src/asc.c:8-9)
constexpr uint32_t kAscCpuControl = 0x44, kAscCpuRun = 1u << 4;
constexpr uint64_t kAscCtlBytes = 0x4000;

// SGX registers (regs.rs:32-48)
constexpr uint64_t kSgxBytes = 0x1000000;
constexpr uint32_t kFaultInfo = 0x17030, kFaultInfoG14x = 0xd8c0, kFaultAddrG14x = 0xd8c8;
constexpr uint32_t kIdVersion = 0xd04000, kIdCounts1 = 0xd04010, kIdCounts2 = 0xd04014, kIdClusters = 0xd0401c;
constexpr uint32_t kCoreMask0 = 0xd01500, kCoreMask1 = 0xd01514, kCoreMasksG14x = 0xe01500;

// RTKit endpoints and messages of the AGX firmware (gpu.rs:92-114)
constexpr uint8_t kEpFirmware = 0x20, kEpDoorbell = 0x21;
constexpr uint64_t kMsgShift = 48;
constexpr uint64_t kMsgInit = 0x81ull << kMsgShift;       // | initdata GPU address (44 bits)
constexpr uint64_t kMsgTxDoorbell = 0x83ull << kMsgShift; // | channel
constexpr uint64_t kMsgFwCtl = 0x84ull << kMsgShift;
constexpr uint64_t kMsgHalt = 0x85ull << kMsgShift;
constexpr uint64_t kMsgRxDoorbell = 0x42ull << kMsgShift;
constexpr uint64_t kMsgAddrMask = (1ull << 44) - 1;
constexpr uint32_t kDoorbellKickFw = 0x10, kDoorbellDevCtrl = 0x11;

} // namespace fb::apple_agx
