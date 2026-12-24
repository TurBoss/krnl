// PowerVR Rogue CDM (Compute Data Master) control stream emitter and runtime
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/pvr-rogue/cdm.h"
#include "drivers/pvr-rogue/boot.h"
#include "drivers/pvr-rogue/fw_defs.h"
#include "drivers/pvr-rogue/rt.h"
#include "drivers/pvr-rogue/target.h"

namespace pvr::rogue::cdm {

namespace {

struct CdmRuntime {
    bool initialized = false;
    abi::IoRing* ring = nullptr;
    uint64_t arena_off = 0u;
    uint64_t arena_gva = 0u;
    uint8_t* arena_cpu = nullptr;
    uint32_t dispatches = 0u;
};

CdmRuntime g_cdm{};

// Arena layout inside one 64 KiB GPU-mapped scratch buffer for CDM kicks.
constexpr uint32_t kArenaBytes     = 64u * 1024u;
constexpr uint32_t kOffUscCode     = 0x0000u; // 4 KiB
constexpr uint32_t kOffPdsCode     = 0x1000u; // 4 KiB
constexpr uint32_t kOffPdsData     = 0x2000u; // 4 KiB
constexpr uint32_t kOffSharedData  = 0x3000u; // 4 KiB
constexpr uint32_t kOffCtrlStream  = 0x4000u; // 4 KiB
static_assert(kOffUscCode + usc::ComputeProgram::kMaxBytes <= kOffPdsCode);

} // namespace

uint32_t emit_dispatch(uint32_t* out, uint32_t max_words, const DispatchDesc& d, bool terminate) {
    if (!out) return 0u;
    const uint32_t need = (d.indirect ? 6u : 7u) + (terminate ? 1u : 0u);
    if (max_words < need) return 0u;
    if (d.local_x == 0u || d.local_y == 0u || d.local_z == 0u) return 0u;
    if (d.local_x * d.local_y * d.local_z > kMaxWorkgroupInvocations) return 0u;

    const uint32_t common_64b = d.usc_common_dwords ? ceil_div(d.usc_common_dwords * 4u, 64u) : 0u;
    const uint32_t unified_16b = d.usc_temps ? ceil_div(d.usc_temps * 4u, 16u) : 0u;
    const uint32_t pds_temp_16b = d.pds_temp_dwords ? ceil_div(d.pds_temp_dwords * 4u, 16u) : 0u;
    const uint32_t pds_data_16b = d.pds_data_dwords ? ceil_div(d.pds_data_dwords * 4u, 16u) : 1u;

    uint32_t n = 0u;
    out[n++] = kernel0(common_64b, unified_16b, pds_temp_16b, pds_data_16b,
                       d.shared_update ? kUscTargetAll : kUscTargetAny,
                       d.fence, d.indirect, false, false);
    out[n++] = kernel1(d.pds_data_addr, d.shared_update ? kSdPds : kSdNone, d.shared_update);
    out[n++] = kernel2(d.pds_code_addr, d.one_wg_per_task);
    if (d.indirect) {
        out[n++] = static_cast<uint32_t>((d.indirect_va >> 32u) & 0xffu);
        out[n++] = static_cast<uint32_t>(d.indirect_va & 0xFFFFFFFCu);
    } else {
        out[n++] = d.groups_x ? (d.groups_x - 1u) : 0u;
        out[n++] = d.groups_y ? (d.groups_y - 1u) : 0u;
        out[n++] = d.groups_z ? (d.groups_z - 1u) : 0u;
    }
    out[n++] = kernel8(d.local_x, d.local_y, d.local_z, 0u);
    if (terminate) out[n++] = stream_terminate();
    return n;
}

bool init(abi::IoRing& ring) {
    if (g_cdm.initialized) return true;
    if (!rt::ready()) return false;
    uint64_t off = 0u, gva = 0u;
    uint8_t* cpu = nullptr;
    if (!rt::sys_take(kArenaBytes, off, cpu) || !cpu) return false;
    if (!rt::host_to_gpu(reinterpret_cast<uintptr_t>(cpu), kArenaBytes, gva)) {
        rt::sys_give(off);
        return false;
    }
    g_cdm.ring = &ring;
    g_cdm.arena_off = off;
    g_cdm.arena_gva = gva;
    g_cdm.arena_cpu = cpu;
    g_cdm.initialized = true;
    return true;
}

bool ready() { return g_cdm.initialized; }

bool dispatch(const usc::ComputeProgram& prog, const Binding& bind,
              uint32_t gx, uint32_t gy, uint32_t gz, uint64_t indirect_va) {
    if (!g_cdm.initialized || !prog.bytes() || (!indirect_va && (!gx || !gy || !gz))) return false;
    if (prog.bytes() > usc::ComputeProgram::kMaxBytes) return false;

    // Upload USC compute shader code.
    __builtin_memcpy(g_cdm.arena_cpu + kOffUscCode, prog.code.data(), prog.bytes());

    // Upload shared-register buffer (64-bit GPU VAs for bound storage buffers 0..7).
    uint32_t* shared_buf = reinterpret_cast<uint32_t*>(g_cdm.arena_cpu + kOffSharedData);
    for (uint32_t i = 0; i < 8u; ++i) {
        shared_buf[2u * i] = static_cast<uint32_t>(bind.sbuf_va[i]);
        shared_buf[2u * i + 1u] = static_cast<uint32_t>(bind.sbuf_va[i] >> 32u);
    }

    // Build PDS compute kick and optional shared-register DOUTD update program.
    const uint32_t usc_off = static_cast<uint32_t>((g_cdm.arena_gva + kOffUscCode) - fw::kUscExecHeapBase);
    const pds::Program kick = pds::compute_kick(usc_off, prog.temps, prog.coeffs);
    const uint32_t pds_code_off = static_cast<uint32_t>((g_cdm.arena_gva + kOffPdsCode) - fw::kPdsExecHeapBase);
    const uint32_t pds_data_off = static_cast<uint32_t>((g_cdm.arena_gva + kOffPdsData) - fw::kPdsExecHeapBase);

    if (kick.empty()) return false;
    __builtin_memcpy(g_cdm.arena_cpu + kOffPdsCode, kick.code.data(), kick.code_words() * 4u);
    __builtin_memcpy(g_cdm.arena_cpu + kOffPdsData, kick.data.data(), kick.data_words() * 4u);

    uint32_t* cs = reinterpret_cast<uint32_t*>(g_cdm.arena_cpu + kOffCtrlStream);
    uint32_t cs_words = 0u;
    if (prog.shared_dwords > 0u) {
        const pds::Program sh = pds::compute_shared_update(g_cdm.arena_gva + kOffSharedData, prog.shared_dwords);
        if (sh.empty()) return false;
        __builtin_memcpy(g_cdm.arena_cpu + kOffPdsCode + 0x100u, sh.code.data(), sh.code_words() * 4u);
        __builtin_memcpy(g_cdm.arena_cpu + kOffPdsData + 0x100u, sh.data.data(), sh.data_words() * 4u);
        DispatchDesc sd{};
        sd.pds_code_addr = pds_code_off + 0x100u;
        sd.pds_data_addr = pds_data_off + 0x100u;
        sd.pds_data_dwords = sh.data_words();
        sd.usc_common_dwords = prog.shared_dwords;
        sd.shared_update = true;
        sd.fence = true;
        cs_words += emit_dispatch(cs + cs_words, 16u, sd, false);
    }

    DispatchDesc d{};
    d.groups_x = gx;
    d.groups_y = gy;
    d.groups_z = gz;
    d.local_x = prog.local_size[0];
    d.local_y = prog.local_size[1];
    d.local_z = prog.local_size[2];
    d.pds_code_addr = pds_code_off;
    d.pds_data_addr = pds_data_off;
    d.pds_data_dwords = kick.data_words();
    d.usc_temps = prog.temps;
    d.usc_common_dwords = prog.coeffs;
    d.indirect = indirect_va != 0u;
    d.indirect_va = indirect_va;
    d.fence = true;
    const uint32_t kw = emit_dispatch(cs + cs_words, 16u, d, true);
    if (!kw) return false;
    cs_words += kw;

    if (!rt::flush_gpu_range(g_cdm.arena_gva, kOffCtrlStream + cs_words * 4u)) return false;
    if (!rt::submit_cdm(g_cdm.arena_gva + kOffCtrlStream)) return false;
    ++g_cdm.dispatches;
    return true;
}

uint32_t dispatch_count() { return g_cdm.dispatches; }

} // namespace pvr::rogue::cdm
