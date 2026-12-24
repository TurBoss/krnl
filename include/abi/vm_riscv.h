// Virtual machines on RISC-V (hypervisor extension): registers, exits and the block of kVmRun
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace abi {

// A hart in VS or VU mode. The supervisor CSRs are the guest's own (the vs* ones of the host).
struct VmRegs {
    uint64_t x[32]; // x[0] is not used
    uint64_t pc;
    uint64_t f[32], fcsr;
    uint64_t sstatus, sie, stvec, sscratch, sepc, scause, stval, satp;
    uint64_t sip;        // what is pending for the guest (hvip): kVmIrq*, and its own SSIP
    uint64_t time_delta; // its `time` is the host's plus this
    uint64_t supervisor; // 1 = VS mode, 0 = VU mode
};

// Interrupts of the guest's supervisor, as the bits of hvip
constexpr uint64_t kVmIrqSoft  = 1u << 2;
constexpr uint64_t kVmIrqTimer = 1u << 6;
constexpr uint64_t kVmIrqExt   = 1u << 10;

struct VmExit {
    uint32_t reason;      // VmExitReason: Mmio, Hlt (WFI), Intr, Vmmcall (ecall of the supervisor: a[] of VmRun), Vendor
    uint8_t  mmio_write;  // kVmExitMmio: a store of mmio_data, else a load that kVmRunMmio completes
    uint8_t  mmio_size;   // 1, 2, 4 or 8 bytes; 0 = an access the kernel does not decode (cause, tval, tinst tell)
    uint8_t  insn_len;    // Hlt, Vmmcall: pc is behind this instruction already; Mmio with a size: kVmRunMmio steps over it
    uint8_t  pad;
    uint64_t mmio_gpa;
    uint64_t mmio_data;
    uint64_t cause, tval, tval2, tinst; // scause, stval, htval, htinst
};

// VmRun::flags
constexpr uint32_t kVmRunGprs = 1u << 0; // a[] and pc go to the guest
constexpr uint32_t kVmRunMmio = 1u << 1; // the access that exited with a size is done (a load read `load`): pc goes behind it
constexpr uint32_t kVmRunIrqs = 1u << 2; // irq_clear, then irq_set change what is pending
constexpr uint32_t kVmRunFlush = 1u << 3; // the hart forgets its translations and instructions, as the guest's SBI calls for fences ask

struct VmRun {
    uint32_t flags;    // kVmRun*
    uint32_t limit_us; // exit with kVmExitIntr after this time; 0 = only at host interrupts
    uint64_t irq_set, irq_clear; // kVmIrq*
    uint64_t load;
    uint64_t a[8], pc; // x10 .. x17; out: always
    uint64_t sip, sie; // out: pending now, and what the guest has enabled, both as kVmIrq*
    VmExit   exit;     // out
};

inline bool vm_exit_writes(const VmExit& e) { return e.mmio_write != 0; }
inline void vm_run_again(VmRun& r) { r.flags = 0; } // after the kernel filled a page: the vCPU has all of it

} // namespace abi
