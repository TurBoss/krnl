// PowerVR Rogue multi-BVNC device identification and feature table
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Device parameters derived from Imagination Technologies Rogue hardware
// specifications (Mesa pvr_device_info and Linux powervr DRM driver).

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace pvr::rogue {

enum class FwProcessor : uint8_t {
    kUnknown = 0,
    kMeta    = 1,
    kMips    = 2,
    kRiscv   = 3,
};

inline const char* fw_processor_name(FwProcessor p) {
    switch (p) {
        case FwProcessor::kMeta:  return "meta";
        case FwProcessor::kMips:  return "mips";
        case FwProcessor::kRiscv: return "riscv";
        default:                  return "unknown";
    }
}

constexpr uint64_t bvnc_pack(uint16_t b, uint16_t v, uint16_t n, uint16_t c) {
    return (uint64_t{b} << 48) | (uint64_t{v} << 32) | (uint64_t{n} << 16) | uint64_t{c};
}

constexpr uint16_t bvnc_b(uint64_t bvnc) { return static_cast<uint16_t>((bvnc >> 48) & 0xFFFFu); }
constexpr uint16_t bvnc_v(uint64_t bvnc) { return static_cast<uint16_t>((bvnc >> 32) & 0xFFFFu); }
constexpr uint16_t bvnc_n(uint64_t bvnc) { return static_cast<uint16_t>((bvnc >> 16) & 0xFFFFu); }
constexpr uint16_t bvnc_c(uint64_t bvnc) { return static_cast<uint16_t>(bvnc & 0xFFFFu); }

struct DeviceInfo {
    uint64_t bvnc;
    const char* name;
    const char* series;
    FwProcessor fw_proc;
    uint16_t tile_size_x;
    uint16_t tile_size_y;
    uint16_t num_clusters;
    uint16_t slc_cache_line_bits;
    uint32_t common_store_dwords;
    uint16_t max_usc_tasks;
    uint16_t max_partitions;
    bool has_pbe2_in_xe;
    bool has_xe_tpu2;
    bool has_screen_size8k;
    bool has_tpu_image_state_v2;
    bool has_gpu_multicore;
    bool has_sys_bus_secure_reset;
    bool has_brn71242;
    bool has_gs_rta_support;
    bool slc_coherent;
    uint16_t optimal_temps;
};

constexpr DeviceInfo kKnownDevices[] = {
    // B-Series (Rogue XE, 16x16 tiles)
    {bvnc_pack(36, 50,  54, 182), "BXE-4-32",  "B-Series", FwProcessor::kMips,  16, 16, 1, 512,  1216u * 16u, 156, 12, true,  false, true,  true,  true,  false, false, false, false, 16},
    {bvnc_pack(36, 29,  52, 182), "BXE-2-32",  "B-Series", FwProcessor::kMips,  16, 16, 1, 512,  1216u * 16u, 156, 12, true,  false, true,  true,  true,  false, false, false, false, 16},
    {bvnc_pack(36, 52, 104, 182), "BXM-4-64",  "B-Series", FwProcessor::kRiscv, 16, 16, 1, 512,  1216u * 16u, 156, 12, true,  false, true,  true,  true,  false, false, true,  true,  16},
    {bvnc_pack(36, 56, 104, 183), "BXM-4-64",  "B-Series", FwProcessor::kRiscv, 16, 16, 1, 512,  1216u * 16u, 156, 12, true,  false, true,  true,  true,  false, false, true,  true,  16},
    {bvnc_pack(36, 53, 104, 796), "BXS-4-64",  "B-Series", FwProcessor::kRiscv, 16, 16, 1, 512,  1216u * 16u, 156, 12, true,  false, true,  true,  true,  false, false, true,  true,  16},
    // A-Series (Rogue XE, 16x16 tiles)
    {bvnc_pack(33, 15,  11,   3), "AXE-1-16M", "A-Series", FwProcessor::kMips,  16, 16, 1, 256,   512u * 16u, 104,  8, true,  false, true,  true,  false, false, true,  false, false, 16},
    // Series8XE (GE8300)
    {bvnc_pack(22, 67,  54,  30), "GE8300",    "Series8XE", FwProcessor::kMeta, 16, 16, 1, 512,  1024u * 16u, 104,  8, false, true,  false, false, false, false, false, false, false, 16},
    {bvnc_pack(22, 68,  54,  30), "GE8300",    "Series8XE", FwProcessor::kMeta, 16, 16, 1, 512,  1024u * 16u, 104,  8, false, true,  false, false, false, false, false, false, false, 16},
    {bvnc_pack(22, 102, 54,  38), "GE8300",    "Series8XE", FwProcessor::kMeta, 16, 16, 1, 512,  1024u * 16u, 104,  8, false, true,  false, false, false, false, false, false, false, 16},
    // Series7XE / Series6XT / Series6 (META FW)
    {bvnc_pack(15,  5,   1,  64), "GE7800",    "Series7XE", FwProcessor::kMeta, 32, 32, 1, 512,  1024u * 16u, 104,  8, false, false, false, false, false, false, false, false, false, 16},
    {bvnc_pack( 5,  9,   1,  46), "GX6110",    "Series6",   FwProcessor::kMeta, 32, 32, 1, 512,  1024u * 16u,  56,  8, false, false, false, false, false, false, false, false, false, 16},
    {bvnc_pack( 4, 40,   2,  51), "GX6250",    "Series6XT", FwProcessor::kMeta, 32, 32, 2, 512,  1152u * 16u,  56,  8, false, false, false, false, false, false, false, false, false, 16},
    {bvnc_pack( 4, 45,   2,  58), "GX6250",    "Series6XT", FwProcessor::kMeta, 32, 32, 2, 512,  1152u * 16u,  56,  8, false, false, false, false, false, false, false, false, false, 16},
    {bvnc_pack( 4, 46,   6,  62), "GX6650",    "Series6XT", FwProcessor::kMeta, 32, 32, 6, 512,  1152u * 16u,  56,  8, false, false, false, false, false, false, false, false, false, 16},
};

inline const DeviceInfo* find_device_info(uint64_t bvnc) {
    for (const DeviceInfo& d : kKnownDevices) {
        if (d.bvnc == bvnc) return &d;
    }
    return nullptr;
}

} // namespace pvr::rogue
