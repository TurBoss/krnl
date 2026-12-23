// Adreno 7xx compute dispatch command stream
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Register usage as in freedreno's a7xx compute path (fd6_compute.cc, fd6_program.cc)

#include "drivers/qcom-adreno/cs.h"

#include "drivers/qcom-adreno/pm4.h"
#include "drivers/qcom-adreno/regs.h"

namespace fb::adreno::cs {

namespace {

struct Out {
    usr::Vec<uint32_t>& v;
    bool ok = true;
    void put(uint32_t w) { ok = ok && v.push(w); }
    void reg(uint32_t r, uint32_t val) { put(pm4::type4(r, 1)), put(val); }
    void reg64(uint32_t r, uint64_t val) {
        put(pm4::type4(r, 2)), put(static_cast<uint32_t>(val)), put(static_cast<uint32_t>(val >> 32));
    }
    void pkt(uint32_t op, uint32_t n) { put(pm4::type7(op, n)); }
    void event(uint32_t ev) { pkt(pm4::kEventWrite7, 1), put(ev); }
};

// Work group tiles: taller tiles for heights that are not multiples of 8
uint32_t wg_tile_height(uint32_t ly) { return ly % 8 == 0 ? 3 : ly % 4 == 0 ? 5 : ly % 2 == 0 ? 9 : 17; }

uint32_t local_size(const Dispatch& d) {
    return (d.local[0] - 1) << 2 | (d.local[1] - 1) << 12 | (d.local[2] - 1) << 22;
}

bool valid(const Program& p, const Dispatch& d) {
    if (!p.iova || p.iova % kProgramAlign || !p.instrlen || p.instrlen >= (1u << 28)) return false;
    if (p.full_regs > 63 || p.half_regs > 63 || p.branchstack > kMaxBranchStack) return false;
    if (p.constlen % 4 || p.constlen > kMaxConstVec4 || d.const_vec4 > p.constlen) return false;
    if (d.const_vec4 && !d.consts) return false;
    if (p.shared_bytes > kMaxSharedBytes || p.ntex > 0xff || p.nsamp > 0x1f || p.nuav > 0x7f) return false;
    if (p.pvt_per_fiber % 512 || p.pvt_per_fiber > 0xffu << 9 || p.pvt_per_sp % 4096 || p.pvt_per_sp >= 1u << 30)
        return false;
    if ((p.pvt_per_fiber || p.pvt_per_sp) && !p.pvt_iova) return false;
    if (d.ubo_count > 0x3ff || (d.ubo_count && !d.ubos) || d.border % 128) return false;
    uint64_t n = 1;
    for (uint32_t i = 0; i < 3; ++i) {
        if (!d.local[i] || d.local[i] > kMaxLocalInvocations || !d.groups[i]) return false;
        if (uint64_t(d.local[i]) * d.groups[i] > 0xffffffffu) return false;
        n *= d.local[i];
    }
    return n <= kMaxLocalInvocations;
}

} // namespace

bool emit(usr::Vec<uint32_t>& ib, const Program& p, const Dispatch& d) {
    if (!valid(p, d)) return false;
    const size_t start = ib.size();
    Out o{ib};
    using namespace reg;

    o.pkt(pm4::kSetMarker, 1), o.put(pm4::kRmCompute);

    // Drop state loads queued for an earlier program
    uint32_t bindless_mask = 0;
    for (uint32_t i = 0; i < kSpCsBindlessBases; ++i) bindless_mask |= d.bindless[i] ? 1u << i : 0;
    o.reg(kSpUpdateCntl, kUpdateAllStages | 0xffu << kUpdateCsBindlessShift);

    const uint32_t thread = p.thread128 ? 1 : 0;
    o.reg(kSpCsConstConfig, p.constlen >> 2 | kConstConfigEnabled);
    o.reg(kSpCsConfig, (p.bindless & 0xfu) | kXsConfigEnabled | p.ntex << kXsConfigNtexShift |
                           p.nsamp << kXsConfigNsampShift | p.nuav << kXsConfigNuavShift);
    o.reg(kSpPsWaveCntl, 0);
    o.reg(kSpCsWieCntl0, p.wg_id_const | kInvalidRegId << 8 | kInvalidRegId << 16 | p.local_id_reg << 24);
    o.reg(kSpCsWieCntl1,
          kInvalidRegId | (thread ? kWieCntl1Thread128 : 0) | (p.linear_dispatch ? 0 : kWieCntl1RastOrderTiled));
    o.reg(kSpCsHysteresis, 0);
    o.reg(kSpCsWgeCntl, kInvalidRegId | (thread ? kWgeCntlThread128 : 0) | kWgeCntlZFirst | 4u << kWgeCntlTileWShift |
                            wg_tile_height(d.local[1]) << kWgeCntlTileHShift);
    o.reg(kSpCsNdrange7, local_size(d));

    // Program
    const uint32_t branch = (p.branchstack + 1) & ~1u;
    o.reg(kSpCsCntl0, p.half_regs << kXsCntl0HalfRegShift | p.full_regs << kXsCntl0FullRegShift |
                          branch << kXsCntl0BranchStackShift | (thread ? kCsCntl0Thread128 : 0) |
                          (p.early_preamble ? kCsCntl0EarlyPreamble : 0) | (p.merged_regs ? kXsCntl0MergedRegs : 0));
    o.reg(kSpCsInstrSize, p.instrlen);
    o.reg(kSpCsProgramCounterOffset, 0);
    o.reg64(kSpCsBase, p.iova);
    o.reg(kSpCsPvtMemParam, p.pvt_per_fiber >> 9);
    o.reg64(kSpCsPvtMemBase, p.pvt_iova);
    o.reg(kSpCsPvtMemSize, p.pvt_per_sp >> 12 | (p.pvt_per_wave ? 1u << 31 : 0));
    o.reg(kSpCsPvtMemStackOffset, p.pvt_per_sp >> 11);
    o.reg(kSpCsVgsCntl, 0);
    // Large programs: prefetches may check against SP_PS_INSTR_SIZE of the other context (freedreno MR 19023)
    if (p.instrlen > kInstrCacheUnits) {
        o.reg(kSpPsInstrSize, p.instrlen);
        o.event(pm4::kDebugLabel);
    }

    // Bindless descriptor sets, constants and UBOs
    for (uint32_t i = 0; i < kSpCsBindlessBases; ++i)
        if (bindless_mask & 1u << i) o.reg64(kSpCsBindlessBase + 2 * i, d.bindless[i] | kBindlessDesc64B);
    if (d.border) o.reg64(kTpl1CsBorderColorBase, d.border);
    if (d.const_vec4) {
        o.pkt(pm4::kLoadState6Frag, 3 + 4 * d.const_vec4);
        o.put(pm4::load_state6(0, pm4::kStConstants, pm4::kSsDirect, pm4::kSbCsShader, d.const_vec4));
        o.put(0), o.put(0);
        for (uint32_t i = 0; i < 4 * d.const_vec4; ++i) o.put(d.consts[i]);
    }
    if (d.ubo_count) {
        o.pkt(pm4::kLoadState6Frag, 3 + 2 * d.ubo_count);
        o.put(pm4::load_state6(0, pm4::kStUbo, pm4::kSsDirect, pm4::kSbCsShader, d.ubo_count));
        o.put(0), o.put(0);
        for (uint32_t i = 0; i < d.ubo_count; ++i) {
            const uint32_t vec4 = (d.ubos[i].bytes + 15) / 16;
            o.put(static_cast<uint32_t>(d.ubos[i].iova));
            o.put((static_cast<uint32_t>(d.ubos[i].iova >> 32) & 0x1ffffu) | (vec4 > 0x7fff ? 0x7fff : vec4) << 17);
        }
    }

    // Shared memory size field: 0 means all 32K, else (n + 1) K
    const uint32_t shared = p.shared_bytes > 1024 ? (p.shared_bytes - 1) / 1024 : 1;
    const uint32_t ram = p.constlen > 256 ? 3 : p.constlen > 192 ? 2 : p.constlen > 128 ? 1 : 0;
    o.reg(kSpCsCntl1, shared | ram << kCsCntl1ConstRamModeShift);

    uint32_t dims = 3;
    if (d.groups[2] == 1 && d.local[2] == 1) dims = d.groups[1] == 1 && d.local[1] == 1 ? 1 : 2;
    o.put(pm4::type4(kSpCsNdrange0, 7));
    o.put(dims | local_size(d));
    for (uint32_t i = 0; i < 3; ++i) o.put(d.local[i] * d.groups[i]), o.put(0);
    o.put(pm4::type4(kSpCsKernelGroupX, 3));
    for (uint32_t g : d.groups) o.put(g);

    o.pkt(pm4::kExecCs, 4), o.put(0);
    for (uint32_t g : d.groups) o.put(g);

    // Results visible to later work and the CPU
    o.event(pm4::kCacheClean);
    o.pkt(pm4::kWaitForIdle, 0);
    if (!o.ok) ib.resize(start);
    return o.ok;
}

} // namespace fb::adreno::cs
