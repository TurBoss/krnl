// Virtual machines on AArch64 (EL2): registers, exits and the block of kVmRun
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace abi {

// A CPU in EL1 or EL0, with the EL1 system registers of its own
struct VmRegs {
    uint64_t x[31];
    uint64_t pc, pstate; // pstate as in an SPSR: EL0t, EL1t or EL1h, or the user mode of AArch32
    uint64_t sp_el0, sp_el1, elr_el1, spsr_el1, sctlr_el1, cpacr_el1, ttbr0_el1, ttbr1_el1, tcr_el1;
    uint64_t esr_el1, far_el1, afsr0_el1, afsr1_el1, mair_el1, amair_el1, vbar_el1, contextidr_el1;
    uint64_t tpidr_el0, tpidrro_el0, tpidr_el1, par_el1, cntkctl_el1, csselr_el1, mdscr_el1, mpidr_el1;
    uint64_t cntv_ctl_el0, cntv_cval_el0; // its virtual timer
    uint64_t cntvoff;                     // its virtual count is the host's count minus this
    uint64_t irq;                         // the lines that are high: kVmIrq*
    struct {
        uint64_t low, high;
    } v[32];
    uint64_t fpcr, fpsr;
};

// The interrupt lines of the CPU, as the bits of HCR_EL2
constexpr uint64_t kVmIrqFiq = 1u << 6;
constexpr uint64_t kVmIrqIrq = 1u << 7;

struct VmExit {
    uint32_t reason;     // VmExitReason: Mmio, Msr (MRS, MSR and system instructions that trap), Hlt (WFI), Intr,
                         // Vmmcall (HVC, SMC: x[] of VmRun), Vendor
    uint8_t  mmio_write; // Mmio: a store of mmio_data, else a load that kVmRunMmio completes; Msr: MSR of mmio_data
    uint8_t  mmio_size;  // 1, 2, 4 or 8 bytes; Mmio with 0: an access the syndrome does not describe
    uint8_t  insn_len;   // Hlt, Vmmcall: pc is behind this instruction already; Mmio with a size, Msr: kVmRunMmio steps over it
    uint8_t  pad;
    uint64_t mmio_gpa;
    uint64_t mmio_data;
    uint64_t esr, far, hpfar; // ESR_EL2, FAR_EL2, HPFAR_EL2 of exceptions (not of interrupts)
};

// VmRun::flags
constexpr uint32_t kVmRunGprs = 1u << 0; // x[] and pc go to the guest
constexpr uint32_t kVmRunMmio = 1u << 1; // the access that exited is done (a load or MRS read `load`): pc goes behind it
constexpr uint32_t kVmRunIrqs = 1u << 2; // irq_clear, then irq_set change the lines; not with the kernel's interrupt controller
constexpr uint32_t kVmRunWait = 1u << 3; // with that controller: the vCPU first waits for an interrupt, as after WFI

struct VmRun {
    uint32_t flags;    // kVmRun*
    uint32_t limit_us; // exit with kVmExitIntr after this time; 0 = only at host interrupts
    uint64_t irq_set, irq_clear; // kVmIrq*
    uint64_t load;
    uint64_t x[8], pc;     // x0 .. x7; out: always
    uint32_t timer_fired;  // out: the interrupt of the virtual timer (PPI 27 of the guest) is high
    uint32_t pad;
    VmExit   exit;         // out
};

// kVmCreateIrqChip: aux[0] = address of the distributor, aux[1] = of the CPU interface (GICv2, kVmCapGicV2) or of the
// redistributors (GICv3, kVmCapGicV3: two frames of 64 KiB for each vCPU), aux[2] = interrupts, the 32 private ones
// of a CPU included. vCPU n of a guest with the controller has this in the affinity fields of its MPIDR_EL1.
constexpr uint64_t vm_gic_affinity(uint32_t vcpu) { return (vcpu & 15u) | static_cast<uint64_t>(vcpu >> 4) << 8; }
constexpr uint32_t kVmGicV2Cpus = 8;

inline bool vm_exit_writes(const VmExit& e) { return e.mmio_write != 0; }
inline void vm_run_again(VmRun& r) { r.flags = 0; } // after the kernel filled a page: the vCPU has all of it

} // namespace abi
