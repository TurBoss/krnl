// Second virtual processor of MIPS MT cores (34K): start and interrupts between the VPEs of one core
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "../common/mips_hal.h"

namespace mips_hal {

// Registers of another thread context, which VPEControl.TargTC selects; MIPS32 MT ASE, MD00378
#define MIPS_MT(insn, ...) asm volatile(".set push\n.set mips32r2\n.set mt\n" insn "; ehb\n.set pop" __VA_ARGS__)
#define MIPS_MTTC0(reg, sel, v) MIPS_MT("mttc0 %0, $" #reg ", " #sel, : : "r"(static_cast<uint32_t>(v)) : "memory")
#define MIPS_MFTC0(reg, sel) ({ uint32_t v_; MIPS_MT("mftc0 %0, $" #reg ", " #sel, : "=r"(v_)); v_; })

constexpr uint32_t kConfig3Mt = 1u << 2;
constexpr uint32_t kMvpEvp = 1u << 0, kMvpVpc = 1u << 1;             // MVPControl: VPEs run, configuration writable
constexpr uint32_t kVpeTargTc = 0xFFu, kVpeTe = 1u << 15;            // VPEControl
constexpr uint32_t kVpeActive = 1u << 0, kVpeMaster = 1u << 1, kVpeXtcShift = 21u; // VPEConf0
constexpr uint32_t kTcActive = 1u << 13, kTcAllocatable = 1u << 15, kTcIntExempt = 1u << 10; // TCStatus
constexpr uint32_t kCauseIp0 = 1u << 8;                              // software interrupt 0: another VPE wants this one

// Only this VPE runs while an object lives.
class VpeHold {
public:
    VpeHold() { MIPS_MT("dvpe %0", : "=r"(before_) : : "memory"); }
    ~VpeHold() { if (before_ & kMvpEvp) resume(); }
    static void resume() { MIPS_MT("evpe", : : : "memory"); }

private:
    uint32_t before_;
};

inline void target_tc(uint32_t tc) { MIPS_MTC0(1, 1, (MIPS_MFC0(1, 1) & ~kVpeTargTc) | tc); }

// VPEs with a thread context each. An emulator may name more than it has: writes to a missing one arrive here.
inline uint32_t vpe_count() {
    if (!(MIPS_MFC0(16, 0) >> 31) || !(MIPS_MFC0(16, 1) >> 31) || !(MIPS_MFC0(16, 2) >> 31) || !(MIPS_MFC0(16, 3) & kConfig3Mt)) return 1;
    const uint32_t conf = MIPS_MFC0(0, 2), vpes = (conf >> 10 & 0xFu) + 1u, tcs = (conf & 0xFFu) + 1u;
    VpeHold hold;
    MIPS_MTC0(2, 5, 0); // TCContext
    uint32_t n = 1;
    for (; n < vpes && n < tcs; ++n) {
        target_tc(n);
        MIPS_MTTC0(2, 5, n);
        if (MIPS_MFC0(2, 5) != 0) break;
    }
    MIPS_MTC0(2, 5, 0);
    return n;
}

// Thread context n on VPE n, with this VPE's configuration and time
inline const char* vpe_start(hal::CpuId cpu, void (*entry)(hal::CpuId)) {
    if (!g_cpus.has(cpu)) return "no record for it";
    secondary_prepare(cpu, entry);
    {
        VpeHold hold;
        MIPS_MTC0(0, 1, MIPS_MFC0(0, 1) | kMvpVpc);
        MIPS_MTC0(1, 1, MIPS_MFC0(1, 1) & ~kVpeTe);
        target_tc(cpu);
        MIPS_MTTC0(2, 4, 1); // TCHalt
        MIPS_MTTC0(2, 1, (MIPS_MFTC0(2, 1) & ~(kTcActive | kTcAllocatable)) | kTcIntExempt);
        MIPS_MTTC0(2, 2, (MIPS_MFTC0(2, 2) & ~0xFu) | cpu); // TCBind.CurVPE
        MIPS_MTTC0(1, 2, (MIPS_MFTC0(1, 2) & ~(kVpeActive | 0xFFu << kVpeXtcShift)) | kVpeMaster | cpu << kVpeXtcShift);
        MIPS_MTTC0(12, 0, 0);
        MIPS_MTTC0(16, 0, MIPS_MFC0(16, 0));
        MIPS_MTTC0(16, 7, MIPS_MFC0(16, 7));
        MIPS_MTTC0(13, 0, 0);
        const uint64_t now = timer_now();
        Cpu& other = g_cpus[cpu];
        other.count_hi = now & ~uint64_t{0xFFFFFFFFu};
        other.last_count = static_cast<uint32_t>(now);
        MIPS_MTTC0(9, 0, cp0_count());
        MIPS_MTTC0(2, 3, reinterpret_cast<uintptr_t>(hal_secondary_start)); // TCRestart
        MIPS_MTTC0(2, 1, (MIPS_MFTC0(2, 1) & ~kTcIntExempt) | kTcActive);
        MIPS_MTTC0(2, 4, 0);
        MIPS_MTTC0(1, 2, MIPS_MFTC0(1, 2) | kVpeActive);
        MIPS_MTC0(0, 1, MIPS_MFC0(0, 1) & ~kMvpVpc);
    }
    VpeHold::resume();
    return nullptr;
}

inline void vpe_ipi_send(hal::CpuId cpu) {
    VpeHold hold;
    target_tc(cpu);
    MIPS_MTTC0(13, 0, MIPS_MFTC0(13, 0) | kCauseIp0);
}

// The request goes first: what arrives from here on raises it again.
inline void vpe_ipi_irq() {
    MIPS_MTC0(13, 0, MIPS_MFC0(13, 0) & ~kCauseIp0);
    got_ipi();
}

} // namespace mips_hal
