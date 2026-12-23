// vrtl: CPUID and the model-specific registers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "machine.h"

#include "hw/x86_regs.h"
#include "libc/string.h"

namespace vrtl {

using namespace hw;

// The host's CPU without what this machine or the kernel's VM does not have: APIC, XSAVE and what builds on it, TSC_AUX,
// machine check, MTRRs, performance counters, nested virtualization.
void Machine::cpuid(abi::VmRun& r) const {
    const uint32_t leaf = static_cast<uint32_t>(r.rax), sub = static_cast<uint32_t>(r.rcx);
    constexpr uint32_t kMaxLeaf = 7, kHypervisor = 0x40000000, kTscLeaf = 0x40000010, kExtended = 0x80000000, kMaxExtended = 0x80000008;
    uint32_t a = leaf, b = 0, c = sub, d = 0;
    auto bits = [](auto... n) { return ((1u << n) | ...); };
    if (leaf >= kHypervisor && leaf < kExtended) {
        a = b = c = d = 0;
        if (leaf == kHypervisor) {
            a = kTscLeaf;
            memcpy(&b, "vrtl", 4);
            c = d = b;
        } else if (leaf == kTscLeaf) {
            a = _tsc_khz;
        }
    } else if (leaf > kMaxExtended || (leaf > kMaxLeaf && leaf < kExtended)) {
        a = b = c = d = 0;
    } else {
        asm volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    }
    switch (leaf) {
    case 0:
        if (a > kMaxLeaf) a = kMaxLeaf;
        break;
    case 1: {
        b = (b & 0xFF00u) | 1u << 16; // CLFLUSH size, one CPU with APIC ID 0
        c &= ~bits(2, 3, 5, 6, 7, 8, 12, 15, 17, 21, 24, 26, 27, 28, 29); // DTES64 MONITOR VMX SMX EST TM2 FMA PDCM PCID x2APIC TSC-deadline XSAVE OSXSAVE AVX F16C
        c |= bits(31);
        d &= ~bits(7, 9, 12, 14, 21, 22, 28, 29, 31); // MCE APIC MTRR MCA DS ACPI HTT TM PBE
        break;
    }
    case 4:
        a &= 0x3FFFu; // caches of one core
        break;
    case 5:
    case 6:
        a = b = c = d = 0;
        break;
    case 7:
        if (sub != 0) {
            a = b = c = d = 0;
            break;
        }
        a = 0;
        b &= bits(0, 3, 7, 8, 9, 18, 19, 20, 23, 24, 29); // FSGSBASE BMI1 SMEP BMI2 ERMS RDSEED ADX SMAP CLFLUSHOPT CLWB SHA
        c &= bits(2, 8);                                 // UMIP GFNI
        d = 0;
        break;
    case kExtended:
        if (a > kMaxExtended) a = kMaxExtended;
        break;
    case 0x80000001:
        c &= bits(0, 4, 5, 6, 7, 8);      // LAHF CR8 LZCNT SSE4A MISALIGNSSE PREFETCHW
        d &= ~bits(7, 9, 12, 14, 27);     // MCE APIC MTRR MCA RDTSCP
        break;
    case 0x80000007:
        a = b = c = 0;
        d &= bits(8); // invariant TSC
        break;
    case 0x80000008:
        b = c = d = 0;
        break;
    default:
        break;
    }
    if (leaf == 0x80000001 && !(_vm.caps().caps & abi::kVmCapNestedPaging)) d &= ~bits(20); // NX: the kernel's shadow tables have none
    if (leaf == 0x80000001 && !(_vm.caps().caps & abi::kVmCapLong64)) d &= ~bits(11, 29);  // SYSCALL LM
    r.rax = a, r.rbx = b, r.rcx = c, r.rdx = d;
}

bool Machine::msr(uint32_t index, bool read, uint64_t& v) {
    switch (index) {
    case kMsrEfer: {
        abi::VmRegs regs{};
        if (!_vm.get_regs(regs)) return false;
        if (read) {
            v = regs.efer;
            return true;
        }
        if (v & ~(kEferSce | kEferLma | (_vm.caps().caps & abi::kVmCapLong64 ? kEferLme : 0u) | (_vm.caps().caps & abi::kVmCapNestedPaging ? kEferNxe : 0u))) return false;
        regs.efer = (v & ~kEferLma) | (regs.efer & kEferLma);
        return _vm.set_regs(regs);
    }
    case kMsrTsc:
        if (read) v = rdtsc();
        return true;
    case kMsrApicBase: // no local APIC
        if (read) v = _apic_base;
        else _apic_base = 0;
        return true;
    case kMsrMiscEnable:
        if (read) v = _misc_enable;
        else _misc_enable = v;
        return true;
    default:
        return false;
    }
}

} // namespace vrtl
