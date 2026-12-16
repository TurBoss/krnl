// x86 faults the kernel cannot continue from: console report, machine check banks
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "x86_hwreg.h"

namespace hal::x86 {

constexpr uint64_t kCr4Mce = 1u << 6;
enum : uint32_t { kVecNmi = 2, kVecDoubleFault = 8, kVecMachineCheck = 18 };

using FaultPutc = void (*)(char);

struct FaultReg {
    const char* name;
    uintptr_t value;
};

inline void fault_str(FaultPutc put, const char* s) {
    while (*s) put(*s++);
}

inline void fault_hex(FaultPutc put, uint64_t v, uint32_t digits) {
    while (digits--) put("0123456789abcdef"[(v >> (digits * 4u)) & 0xFu]);
}

inline void fault_dec(FaultPutc put, uint32_t v) {
    if (v >= 10u) fault_dec(put, v / 10u);
    put(static_cast<char>('0' + v % 10u));
}

inline const char* fault_name(uint32_t vector) {
    switch (vector) {
    case 0: return "divide error";
    case kVecNmi: return "NMI";
    case 6: return "invalid opcode";
    case 7: return "no FPU";
    case kVecDoubleFault: return "double fault";
    case 10: return "invalid TSS";
    case 11: return "segment not present";
    case 12: return "stack fault";
    case 13: return "general protection fault";
    case 14: return "page fault";
    case 16: case 19: return "FPU fault";
    case 17: return "alignment check";
    case kVecMachineCheck: return "machine check";
    default: return "exception";
    }
}

inline uint32_t mca_banks() {
    const CpuidRegs id = cpuid_native(nullptr, 1, 0);
    uint64_t cap = 0;
    if (!(id.d & (1u << 7)) || !(id.d & (1u << 14)) || !rdmsr_native(nullptr, 0x179u, &cap)) return 0; // MCE, MCA
    return static_cast<uint32_t>(cap & 0xFFu);
}

// Prints the banks that hold an error; clear forgets them.
inline uint32_t mca_report(FaultPutc put, const char* when, uint32_t cpu, bool clear) {
    uint32_t found = 0;
    const uint32_t banks = mca_banks();
    for (uint32_t b = 0; b < banks; ++b) {
        const uint32_t msr = 0x401u + b * 4u;
        uint64_t status = 0, v = 0;
        if (hal_rdmsr_safe(msr, &status) != 0 || !(status >> 63)) continue;
        ++found;
        fault_str(put, "[hal] machine check ");
        fault_str(put, when);
        fault_str(put, ": cpu=");
        fault_dec(put, cpu);
        fault_str(put, " bank=");
        fault_dec(put, b);
        fault_str(put, " status=");
        fault_hex(put, status, 16);
        if ((status & (1ULL << 58)) && hal_rdmsr_safe(msr + 1u, &v) == 0) fault_str(put, " addr="), fault_hex(put, v, 16);
        if ((status & (1ULL << 59)) && hal_rdmsr_safe(msr + 2u, &v) == 0) fault_str(put, " misc="), fault_hex(put, v, 16);
        fault_str(put, "\n");
        if (clear) hal_wrmsr_safe(msr, 0);
    }
    return found;
}

// Per CPU, with the exception vectors loaded; the caller then sets CR4.MCE. Returns false without machine checks.
inline bool mca_init(FaultPutc put, uint32_t cpu) {
    const uint32_t banks = mca_banks();
    if (!banks) return false;
    (void)mca_report(put, "left from before this boot", cpu, true);
    const CpuIdent id = identify(native_source());
    uint64_t cap = 0;
    if (hal_rdmsr_safe(0x179u, &cap) == 0 && (cap & (1u << 8))) hal_wrmsr_safe(0x17Bu, ~0ULL);
    for (uint32_t b = 0; b < banks; ++b) {
        uint64_t ctl = ~0ULL;
        if (b == 0 && id.vendor == Vendor::kIntel && id.family == 6 && id.model < 0x1A) continue; // owned by the firmware
        if (b == 4 && id.vendor == Vendor::kAmd && id.family < 0x11) ctl &= ~(1ULL << 10);        // GART walks are no errors
        hal_wrmsr_safe(0x400u + b * 4u, ctl);
    }
    return true;
}

inline uint8_t g_fault_reporting = 0;

// Writes past the console lock, which the faulting CPU may hold. Only the first fault is reported: the stack
// words come last because reading them may fault again.
inline void fault_report(FaultPutc put, uint32_t vector, uint32_t cpu, const FaultReg* regs, size_t n, uintptr_t sp, uintptr_t stack_end) {
    if (__atomic_test_and_set(&g_fault_reporting, __ATOMIC_ACQ_REL)) return;
    constexpr uint32_t kDigits = sizeof(uintptr_t) * 2u, kPerLine = 4u;
    fault_str(put, "\n[hal] KERNEL FAULT: ");
    fault_str(put, fault_name(vector));
    fault_str(put, " (");
    fault_dec(put, vector);
    fault_str(put, ") cpu=");
    fault_dec(put, cpu);
    for (size_t i = 0; i < n; ++i) {
        fault_str(put, i % kPerLine ? " " : "\n  ");
        fault_str(put, regs[i].name);
        put('=');
        fault_hex(put, regs[i].value, kDigits);
    }
    put('\n');
    if (vector == kVecMachineCheck) (void)mca_report(put, "now", cpu, false);
    if (sp < 0x1000u || (sp & (sizeof(uintptr_t) - 1u))) return;
    fault_str(put, "  stack:");
    for (uint32_t i = 0; i < 24u && sp + sizeof(uintptr_t) <= stack_end; ++i, sp += sizeof(uintptr_t)) {
        fault_str(put, i % kPerLine ? " " : "\n  ");
        fault_hex(put, *reinterpret_cast<const volatile uintptr_t*>(sp), kDigits);
    }
    put('\n');
}

} // namespace hal::x86
