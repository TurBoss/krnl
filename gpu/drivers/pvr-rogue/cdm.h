// PowerVR Rogue CDM (Compute Data Master) control stream builders and runtime
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Packet bitfield layouts follow the Imagination Rogue CDM control stream
// hardware specification (CDMCTRL_KERNEL0..11, STREAM_LINK, STREAM_TERMINATE).

#pragma once

#include "abi/ring.h"
#include "drivers/pvr-rogue/pds.h"
#include "drivers/pvr-rogue/usc.h"
#include <stdint.h>

namespace pvr::rogue::cdm {

enum : uint32_t {
    kBlockComputeKernel   = 0u,
    kBlockStreamLink      = 1u,
    kBlockStreamTerminate = 2u,

    kUscTargetAll = 0u,
    kUscTargetAny = 1u,

    kSdNone = 0u,
    kSdPds  = 1u,
    kSdUsc  = 2u,

    kGuardSizeBytes = 64u,
    kMaxWorkgroupInvocations = 512u,
};

constexpr uint32_t kernel0(uint32_t usc_common_64b, uint32_t usc_unified_16b,
                           uint32_t pds_temp_16b, uint32_t pds_data_16b,
                           uint32_t usc_target = kUscTargetAny,
                           bool fence = false, bool indirect = false,
                           bool global_offsets = false, bool event_obj = false) {
    return (kBlockComputeKernel << 30u) |
           (indirect ? (1u << 29u) : 0u) |
           (global_offsets ? (1u << 28u) : 0u) |
           (event_obj ? (1u << 27u) : 0u) |
           ((usc_common_64b & 0x1ffu) << 18u) |
           ((usc_unified_16b & 0x3fu) << 12u) |
           ((pds_temp_16b & 0xfu) << 8u) |
           ((pds_data_16b & 0x3fu) << 2u) |
           ((usc_target & 1u) << 1u) |
           (fence ? 1u : 0u);
}

constexpr uint32_t kernel1(uint32_t pds_data_addr, uint32_t sd_type = kSdNone,
                           bool usc_common_shared = false) {
    return (pds_data_addr & 0xFFFFFFF0u) |
           ((sd_type & 3u) << 2u) |
           (usc_common_shared ? (1u << 1u) : 0u);
}

constexpr uint32_t kernel2(uint32_t pds_code_addr, bool one_wg_per_task = false) {
    return (pds_code_addr & 0xFFFFFFF0u) | (one_wg_per_task ? 1u : 0u);
}

constexpr uint32_t kernel8(uint32_t local_x, uint32_t local_y, uint32_t local_z,
                           uint32_t max_instances = 0u) {
    const uint32_t sx = local_x ? (local_x - 1u) : 0u;
    const uint32_t sy = local_y ? (local_y - 1u) : 0u;
    const uint32_t sz = local_z ? (local_z - 1u) : 0u;
    return ((max_instances & 0x1fu) << 27u) |
           ((sx & 0x1ffu) << 18u) |
           ((sy & 0x1ffu) << 9u) |
           (sz & 0x1ffu);
}

constexpr uint32_t stream_link0(uint64_t target_va) {
    return (kBlockStreamLink << 30u) | static_cast<uint32_t>((target_va >> 32u) & 0xffu);
}

constexpr uint32_t stream_link1(uint64_t target_va) {
    return static_cast<uint32_t>(target_va & 0xFFFFFFFCu);
}

constexpr uint32_t stream_terminate() {
    return kBlockStreamTerminate << 30u;
}

struct DispatchDesc {
    uint32_t groups_x = 1u, groups_y = 1u, groups_z = 1u;
    uint32_t local_x = 1u, local_y = 1u, local_z = 1u;
    uint32_t pds_data_addr = 0u;
    uint32_t pds_code_addr = 0u;
    uint32_t pds_data_dwords = 4u;
    uint32_t pds_temp_dwords = 0u;
    uint32_t usc_temps = 4u;
    uint32_t usc_common_dwords = 0u;
    bool shared_update = false;
    bool indirect = false;
    uint64_t indirect_va = 0u;
    bool fence = false;
    bool one_wg_per_task = false;
};

// Emit a CDM compute dispatch block (direct or indirect) + optional terminator.
// Returns number of 32-bit words written to `out` (max 16 words).
uint32_t emit_dispatch(uint32_t* out, uint32_t max_words, const DispatchDesc& d,
                       bool terminate = true);

// Persistent CDM compute runtime.
struct Binding {
    uint64_t sbuf_va[8]{};
    uint32_t sbuf_mask = 0u;
};

bool init(abi::IoRing& ring);
bool ready();
bool dispatch(const usc::ComputeProgram& prog, const Binding& bind,
              uint32_t gx, uint32_t gy, uint32_t gz,
              uint64_t indirect_va = 0u);
uint32_t dispatch_count();

} // namespace pvr::rogue::cdm
