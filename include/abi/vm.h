// Hardware virtualization (AMD SVM) and IOMMU userspace ABI
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace abi {

enum VmOp : uint32_t {
    kVmQuery     = 0, // addr = VmCaps* -> 0
    kVmCreate    = 1, // -> vm fd (>= 0)
    kVmMapMem    = 2, // handle = vm fd, addr = VmMapReq* -> 0
    kVmGetRegs   = 3, // handle = vm fd, addr = VmRegs* -> 0
    kVmSetRegs   = 4, // handle = vm fd, addr = const VmRegs* -> 0
    kVmRun       = 5, // handle = vm fd, addr = VmExit* -> 0
    kVmAttachPci = 6, // handle = vm fd, aux[0] = PCI bdf -> 0 (binds IOMMU domain)
};

// Standard AMD SVM VMEXIT codes
constexpr uint64_t kVmExitCpuid    = 0x72ULL;
constexpr uint64_t kVmExitHlt      = 0x78ULL;
constexpr uint64_t kVmExitIoio     = 0x7BULL;
constexpr uint64_t kVmExitMsr      = 0x7CULL;
constexpr uint64_t kVmExitShutdown = 0x7FULL;
constexpr uint64_t kVmExitVmmcall  = 0x81ULL;
constexpr uint64_t kVmExitNpf      = 0x400ULL;
constexpr uint64_t kVmExitInt      = 0x1001ULL; // Software INT n (VM86: exitinfo1 = vector)
constexpr uint64_t kVmExitInvalid  = 0xFFFFFFFFFFFFFFFFULL;

struct VmCaps {
    uint32_t svm_available;
    uint32_t npt_available;
    uint32_t svm_rev;
    uint32_t max_asid;
    uint32_t iommu_available;
    uint32_t iommu_units;
    uint32_t iommu_ivmds;
    uint32_t iommu_faults;
};

struct VmSeg {
    uint16_t selector;
    uint16_t attrib;
    uint32_t limit;
    uint64_t base;
};

struct VmRegs {
    uint64_t rax, rbx, rcx, rdx;
    uint64_t rsi, rdi, rbp, rsp;
    uint64_t r8, r9, r10, r11;
    uint64_t r12, r13, r14, r15;
    uint64_t rip, rflags;
    uint64_t cr0, cr3, cr4, efer;
    VmSeg    cs, ds, es, ss;
};

struct VmExit {
    uint64_t exitcode;
    uint64_t exitinfo1;
    uint64_t exitinfo2;
    uint64_t next_rip;
    uint32_t io_port;
    uint8_t  io_size;   // 1, 2, or 4
    uint8_t  io_is_in;  // 1 = IN, 0 = OUT
    uint16_t pad;
    uint32_t io_data;   // for OUT: low bits of guest RAX
    uint32_t pad2;
};

struct VmMapReq {
    uint64_t gpa;
    uint64_t size;
    uint32_t shm_id;
    uint32_t flags; // bit 0 = writable
};

} // namespace abi
