// vrtl: carries out guest accesses to addresses without a device
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "machine.h"

#include "hw/x86_regs.h"

namespace vrtl {

using namespace hw;

namespace {

constexpr uint64_t kPresent = 1, kLarge = 1u << 7, kPae = 0x000FFFFFFFFFF000;

// Physical address of a linear one through the guest's page tables
bool translate(Vm& vm, const abi::VmRegs& g, uint64_t va, uint64_t& pa) {
    if (!(g.cr0 & kCr0Pg)) {
        pa = va;
        return true;
    }
    const bool pae = g.cr4 & kCr4Pae, long_mode = g.efer & kEferLma;
    const uint32_t bits = pae ? 9 : 10, entry = pae ? 8 : 4;
    uint32_t shift = long_mode ? 39 : pae ? 30 : 22;
    uint64_t table = g.cr3 & (long_mode ? kPae : pae ? 0xFFFFFFE0u : 0xFFFFF000u);
    for (;; shift -= bits) {
        const uint64_t at = table + (va >> shift & ((1u << bits) - 1u)) * entry;
        if (!vm.at(at, entry)) return false;
        const uint64_t e = pae ? vm.get<uint64_t>(at) : vm.get<uint32_t>(at);
        if (!(e & kPresent)) return false;
        const bool may_be_large = shift == 21 || (shift == 22 && (g.cr4 & kCr4Pse)) || (shift == 30 && long_mode);
        if (shift == 12 || (may_be_large && (e & kLarge))) {
            const uint64_t offset = (1ull << shift) - 1u;
            pa = (e & kPae & ~offset) | (va & offset);
            if (shift == 22) pa |= (e >> 13 & 0xFFu) << 32; // PSE-36
            return true;
        }
        table = e & (pae ? kPae : 0xFFFFF000u);
    }
}

// The instruction at the guest's RIP
struct Code {
    Vm& vm;
    const abi::VmRegs& g;
    uint64_t rip;
    bool ok = true;

    uint8_t next() {
        uint64_t pa = 0;
        const uint64_t va = g.cs.base + rip++;
        ok = ok && translate(vm, g, g.efer & kEferLma ? va : va & 0xFFFFFFFFu, pa) && vm.at(pa, 1);
        return ok ? vm.get<uint8_t>(pa) : 0;
    }
};

uint64_t& gpr(abi::VmRegs& g, uint32_t n) {
    uint64_t* const r[] = {&g.rax, &g.rcx, &g.rdx, &g.rbx, &g.rsp, &g.rbp, &g.rsi, &g.rdi, &g.r8, &g.r9, &g.r10, &g.r11, &g.r12, &g.r13, &g.r14, &g.r15};
    return *r[n];
}

} // namespace

// MOV, MOVZX and MOVSX: a read gives all ones, a write goes nowhere.
bool skip_mmio(Vm& vm) {
    abi::VmRegs g{};
    if (!vm.get_regs(g)) return false;
    const bool code64 = (g.efer & kEferLma) && (g.cs.attrib & kSegLong), code32 = !code64 && (g.cs.attrib & kSegDefault32);
    Code code{vm, g, g.rip};
    bool other_size = false, other_address = false;
    uint8_t op = code.next(), rex = 0;
    for (;; op = code.next()) {
        if (op == 0x66) other_size = true;
        else if (op == 0x67) other_address = true;
        else if (op != 0x26 && op != 0x2E && op != 0x36 && op != 0x3E && op != 0x64 && op != 0x65) break;
        if (!code.ok) return false;
    }
    if (code64 && (op & 0xF0u) == 0x40) rex = op, op = code.next();
    const uint32_t size = rex & 8u ? 8 : (code64 || code32) != other_size ? 4 : 2;
    const uint32_t address = code64 ? (other_address ? 4 : 8) : code32 != other_address ? 4 : 2;

    uint32_t bytes = size, load_bytes = size, immediate = 0;
    bool load = false, modrm = true, sign = false;
    if (op == 0x0F) {
        op = code.next();
        if ((op & 0xF6u) != 0xB6) return false;
        load = true, sign = op & 8u;
        load_bytes = op & 1u ? 2 : 1;
    } else if ((op & 0xFCu) == 0x88 || (op & 0xFCu) == 0xA0 || (op & 0xFEu) == 0xC6) {
        if (!(op & 1u)) bytes = load_bytes = 1;
        modrm = (op & 0xFCu) != 0xA0;
        load = op < 0xC0 && (modrm ? (op & 2u) != 0 : (op & 2u) == 0);
        if (op >= 0xC0) immediate = bytes == 8 ? 4 : bytes;
    } else {
        return false;
    }

    uint32_t reg = 0, skip = immediate;
    if (modrm) {
        const uint8_t m = code.next();
        const uint32_t mod = m >> 6, rm = m & 7u;
        if (mod == 3) return false;
        reg = (m >> 3 & 7u) | (rex & 4u) << 1;
        const bool sib = address != 2 && rm == 4;
        const uint32_t base = sib ? code.next() & 7u : rm;
        if (mod == 1) skip += 1;
        else if (mod == 2) skip += address == 2 ? 2 : 4;
        else if (address == 2 ? rm == 6 : base == 5) skip += address == 2 ? 2 : 4;
    } else {
        skip += address;
    }
    if (!code.ok) return false;
    g.rip = code.rip + skip;
    if (load) {
        const bool high_byte = bytes == 1 && !rex && reg >= 4;
        uint64_t& r = gpr(g, high_byte ? reg - 4u : reg);
        const uint64_t v = sign || load_bytes == 8 ? ~0ull : (1ull << load_bytes * 8u) - 1u;
        if (bytes == 8) r = v;
        else if (bytes == 4) r = v & 0xFFFFFFFFu;
        else if (bytes == 2) r = (r & ~0xFFFFull) | (v & 0xFFFFu);
        else r |= high_byte ? 0xFF00u : 0xFFu;
    }
    return vm.set_regs(g);
}

} // namespace vrtl
