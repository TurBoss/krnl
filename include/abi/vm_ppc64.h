// Virtual machines on 64-bit PowerPC (radix guests of a hypervisor): registers, exits and the block of kVmRun
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace abi {

// A CPU in supervisor or problem state (MSR[HV] = 0) with the radix MMU
struct VmRegs {
    uint64_t gpr[32];
    uint64_t nia, msr, lr, ctr, xer, cr;
    uint64_t srr0, srr1, sprg[4], dar, dsisr, pidr;
    uint64_t amr, iamr, uamor, fscr, dscr, tar, vrsave;
    uint64_t lpcr;          // in: kVmLpcrGuest of it, as the guest asks its hypervisor for; out: all the CPU has
    uint64_t dec_expiry;    // the host's timebase at which DEC of the guest becomes negative
    uint64_t tb_offset;     // of the VM: its timebase is the host's plus this
    uint64_t process_table; // of the VM: PRTB | PRTS as in a partition table entry; 0 = none, for translation off only
    uint64_t irq;           // kVmIrq* that are high; in: kVmIrqExt alone (dec_expiry tells the other)
    uint64_t fpscr, vscr;
    struct {
        uint64_t high, low;
    } vsr[64];              // FPR n is vsr[n].high, VR n is vsr[32 + n]
};

constexpr uint64_t kVmLpcrGuest = 0x0070000003820000; // DPFD, ILE, AIL, LD

constexpr uint64_t kVmIrqExt = 1u << 0; // an external interrupt
constexpr uint64_t kVmIrqDec = 1u << 1; // set: DEC of the guest is negative, clear: it has its largest value

struct VmExit {
    uint32_t reason;     // VmExitReason: Mmio, Intr, Vmmcall (sc 1: r[] of VmRun), Vendor
    uint8_t  mmio_write; // kVmExitMmio: a store of mmio_data, else a load that kVmRunMmio completes
    uint8_t  mmio_size;  // 1, 2, 4 or 8 bytes; 0 = an access the kernel does not decode (trap, nia, hdar tell)
    uint8_t  insn_len;   // Vmmcall: nia is behind this instruction already; Mmio with a size: kVmRunMmio steps over it
    uint8_t  pad;
    uint64_t mmio_gpa;
    uint64_t mmio_data;  // as the register has it (reversed for the byte-reversed forms); MSR[LE] orders its bytes
    uint64_t trap;       // the hypervisor interrupt: 0xC00, 0xE00, 0xE20, 0x980, 0xE40, 0xF80 ..., 0 for none
    uint64_t nia, msr;   // of storage, emulation and facility interrupts, else 0 (kVmGetRegs tells)
    uint64_t hdar, hdsisr, asdr, heir, hfscr; // what belongs to the interrupt
};

// VmRun::flags
constexpr uint32_t kVmRunGprs = 1u << 0; // r[] go to the guest
constexpr uint32_t kVmRunMmio = 1u << 1; // the access that exited with a size is done (a load read `load`): nia goes behind it
constexpr uint32_t kVmRunIrqs = 1u << 2; // irq_clear, then irq_set change the lines
constexpr uint32_t kVmRunNia  = 1u << 3; // nia goes to the guest

struct VmRun {
    uint32_t flags;    // kVmRun*
    uint32_t limit_us; // exit with kVmExitIntr after this time; 0 = only at host interrupts
    uint64_t irq_set, irq_clear; // kVmIrq*
    uint64_t load;     // as mmio_data
    uint64_t r[10];    // r3 .. r12; out: at kVmExitVmmcall
    uint64_t nia;
    VmExit   exit;     // out
};

inline bool vm_exit_writes(const VmExit& e) { return e.mmio_write != 0; }
inline void vm_run_again(VmRun& r) { r.flags = 0; } // after the kernel filled a page: the vCPU has all of it

} // namespace abi
