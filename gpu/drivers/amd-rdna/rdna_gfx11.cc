// GFX11 command processor and hub setup after the PSP RLC autoload
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/amd-rdna/rdna_gfx11.h"
#include "drivers/amd-rdna/rdna_device.h"

namespace fb::rdna {
namespace {

// gc_11_0_0_offset.h, segment 0
constexpr uint32_t kPfpStart = 0x1e44, kMeStart = 0x1e45, kPfpStartHi = 0x1e59, kMeStartHi = 0x1e79;
constexpr uint32_t kGrbmCntl = 0xda0, kDefaultLsb = 0x15a8, kDefaultMsb = 0x15a9;
constexpr uint32_t kL2Cntl = 0x15bc, kL2Cntl2 = 0x15bd;
constexpr uint32_t kAgpTop = 0x167a, kAgpBot = 0x167b, kAgpBase = 0x167c, kTlbCntl = 0x167f;
// segment 1
constexpr uint32_t kMecStart = 0x2900, kMecStartHi = 0x2938, kTcpCntl = 0x19a2, kSrmCntl = 0x4c80;

uint32_t program_counter(Rs64Start s) { return (s.hi << 30) | (s.lo >> 2); }

void pulse(Device& d, uint32_t reg, uint32_t bits) {
    const uint32_t v = d.read(reg);
    d.write(reg, v | bits);
    d.write(reg, v & ~bits);
}

// gfx_v11_0_config_gfx_rs64: per-pipe start address, then a pipe reset.
void program_rs64(Device& d) {
    const Regs& r = d.regs;
    const CpStarts& s = d.cp_starts;
    for (uint32_t pipe = 0; pipe < 2; ++pipe) {
        d.write(r.grbm_gfx_cntl, pipe);
        d.write(r.gc + kPfpStart, program_counter(s.pfp));
        d.write(r.gc + kPfpStartHi, s.pfp.hi >> 2);
    }
    d.write(r.grbm_gfx_cntl, 0);
    pulse(d, r.me_cntl, 3u << 18);
    for (uint32_t pipe = 0; pipe < 2; ++pipe) {
        d.write(r.grbm_gfx_cntl, pipe);
        d.write(r.gc + kMeStart, program_counter(s.me));
        d.write(r.gc + kMeStartHi, s.me.hi >> 2);
    }
    d.write(r.grbm_gfx_cntl, 0);
    pulse(d, r.me_cntl, 3u << 20);
    for (uint32_t pipe = 0; pipe < 4; ++pipe) {
        d.write(r.grbm_gfx_cntl, 1u << 2 | pipe);
        d.write(r.gc1 + kMecStart, program_counter(s.mec));
        d.write(r.gc1 + kMecStartHi, s.mec.hi >> 2);
    }
    d.write(r.grbm_gfx_cntl, 0);
    pulse(d, r.mec_cntl, 15u << 16);
}

// gfxhub_v3_0: VMID 0 reaches VRAM through the system aperture only.
const char* program_hub(Device& d, uint64_t scratch) {
    const Regs& r = d.regs;
    const uint32_t base = d.read(r.fb_base), top = d.read(r.fb_top);
    if (base != static_cast<uint32_t>(d.mc >> 24) || top < base || top > 0xffffff) return "GC hub VRAM location";
    if (d.read(r.context0) & 1u) return "GC VMID0 page table active";
    d.write(r.gc + kAgpBase, 0);
    d.write(r.gc + kAgpBot, 0xffffff);
    d.write(r.gc + kAgpTop, 0);
    d.write(r.sys_low, base << 6);
    d.write(r.sys_high, ((top + 1u) << 6) - 1u);
    d.write(r.gc + kDefaultLsb, static_cast<uint32_t>(scratch >> 12));
    d.write(r.gc + kDefaultMsb, static_cast<uint32_t>(scratch >> 44));
    // L1 TLB on, unmapped aperture access to the default page, uncached.
    const uint32_t tlb = d.read(r.gc + kTlbCntl) & ~0x3fffu;
    d.write(r.gc + kTlbCntl, tlb | 1u | 3u << 3 | 1u << 6 | 3u << 11);
    const uint32_t l2 = d.read(r.gc + kL2Cntl) & ~(0x2u | 0x100u | 0x40000u | 0x180000u | 0x3e00000u);
    d.write(r.gc + kL2Cntl, l2 | 1u | 0x800u | 1u << 19);
    d.write(r.gc + kL2Cntl2, d.read(r.gc + kL2Cntl2) | 3u);
    return nullptr;
}

} // namespace

void pcie_write(Device& d, uint32_t reg, uint32_t value) {
    d.write(d.regs.pcie_index, reg * 4u);
    (void)d.read(d.regs.pcie_index);
    d.write(d.regs.pcie_data, value);
    (void)d.read(d.regs.pcie_data);
}

uint32_t pcie_read(Device& d, uint32_t reg) {
    d.write(d.regs.pcie_index, reg * 4u);
    (void)d.read(d.regs.pcie_index);
    return d.read(d.regs.pcie_data);
}

const char* gfx11_init(Device& d, bool fresh) {
    const Regs& r = d.regs;
    if (!r.gc1 || !r.pcie_index || !r.s2a_doorbell) return "GC 11 register map";
    if (fresh) {
        if (!d.cp_starts.mec.lo && !d.cp_starts.mec.hi) return "RS64 start address";
        program_rs64(d);
    }
    const uint32_t scratch = d.alloc(4096, 4096);
    if (!scratch) return "hub scratch page";
    if (const char* why = program_hub(d, d.physical + scratch)) return why;
    d.write(r.gc1 + kTcpCntl, d.read(r.gc1 + kTcpCntl) | 1u << 29);
    d.write(r.gc + kGrbmCntl, d.read(r.gc + kGrbmCntl) | 0xffu);
    d.write(r.gc1 + kSrmCntl, d.read(r.gc1 + kSrmCntl) | 3u);
    // nbio_v4_3_gc_doorbell_init: route the GC doorbell ranges to the CP.
    pcie_write(d, r.s2a_doorbell, 0x30000007);
    pcie_write(d, r.s2a_doorbell + 3, 0x3000000d);
    return nullptr;
}

} // namespace fb::rdna
