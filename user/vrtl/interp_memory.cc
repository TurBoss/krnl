// vrtl: the interpreter's memory accesses: segments, paging and devices
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "interp.h"

#include "hw/x86_regs.h"
#include "libc/string.h"
#include "machine.h"

namespace vrtl {

using namespace hw;

constexpr uint64_t kPageBytes = 4096, kPagePresent = 1, kPageWrite = 2, kPageUser = 4, kPageAccessed = 0x20, kPageDirty = 0x40, kPageLarge = 0x80, kPaeAddress = 0x000FFFFFFFFFF000;

static uint32_t privilege(const abi::VmRegs& g) { return g.ss.attrib >> 5 & 3u; }

bool Interpreter::translate(uint64_t va, bool write, uint64_t& gpa) {
    Vm& vm = machine_.vm();
    if (!(g_.cr0 & kCr0Pg)) {
        gpa = va;
        return true;
    }
    const bool pae = g_.cr4 & kCr4Pae, long_mode = g_.efer & kEferLma, user = privilege(g_) == 3;
    const uint32_t bits = pae ? 9 : 10, bytes = pae ? 8 : 4;
    uint64_t table = g_.cr3 & (long_mode ? kPaeAddress : pae ? 0xFFFFFFE0u : 0xFFFFF000u);
    for (uint32_t shift = long_mode ? 39 : pae ? 30 : 22;; shift -= bits) {
        const uint64_t at = table + (va >> shift & ((1u << bits) - 1u)) * bytes;
        if (!vm.at(at, bytes)) return false;
        const uint64_t e = pae ? vm.get<uint64_t>(at) : vm.get<uint32_t>(at);
        const bool pointer = shift == 30 && !long_mode; // these have no rights
        if (!(e & kPagePresent) || (!pointer && user && !(e & kPageUser))) return false;
        if (write && !pointer && !(e & kPageWrite) && (user || (g_.cr0 & kCr0Wp))) return false;
        const bool may_be_large = shift == 21 || (shift == 22 && (g_.cr4 & kCr4Pse)) || (shift == 30 && long_mode), leaf = shift == 12 || (may_be_large && (e & kPageLarge));
        const uint64_t used = e | (pointer ? 0 : kPageAccessed) | (leaf && write ? kPageDirty : 0);
        if (used != e) vm.put(at, static_cast<uint8_t>(used));
        if (leaf) {
            const uint64_t within = (1ull << shift) - 1u;
            gpa = (e & kPaeAddress & ~within) | (va & within);
            if (shift == 22) gpa |= (e >> 13 & 0xFFu) << 32; // PSE-36
            return true;
        }
        table = e & (pae ? kPaeAddress : 0xFFFFF000u);
    }
}

const Interpreter::Page* Interpreter::page(uint64_t va, bool write) {
    va &= ~(kPageBytes - 1u);
    Page& p = pages_[va / kPageBytes % kPages];
    if (p.va == va && (p.write || !write)) return &p;
    uint64_t gpa = 0;
    if (!translate(va, write, gpa)) {
        ok_ = false;
        return nullptr;
    }
    p = Page{va, gpa, machine_.device(gpa) ? nullptr : machine_.vm().at(gpa, kPageBytes), write};
    return &p;
}

uint64_t Interpreter::linear(Seg seg, uint64_t offset, uint32_t bytes, bool write) {
    const abi::VmSeg& s = *(const abi::VmSeg*[]){&g_.es, &g_.cs, &g_.ss, &g_.ds, &g_.fs, &g_.gs}[seg];
    if (mode_ == 8) return seg == kFs || seg == kGs ? s.base + offset : offset;
    constexpr uint16_t kPresent = 0x80, kCode = 8, kDown = 4, kAccess = 2; // writable data, readable code
    const bool real = !(g_.cr0 & kCr0Pe) || (g_.rflags & kEflagsVm), code = s.attrib & kCode;
    if (!real && (!(s.attrib & kPresent) || (write ? code || !(s.attrib & kAccess) : code && !(s.attrib & kAccess)))) ok_ = false;
    const uint64_t last = offset + bytes - 1u;
    if (!real && !code && (s.attrib & kDown)) ok_ = ok_ && offset > s.limit && last <= (s.attrib & kSegDefault32 ? 0xFFFFFFFFu : 0xFFFFu);
    else ok_ = ok_ && last <= s.limit;
    return (s.base + offset) & 0xFFFFFFFFu;
}

uint64_t Interpreter::load(uint64_t va, uint32_t bytes) {
    uint64_t v = 0;
    for (uint32_t done = 0; done < bytes && ok_;) {
        const Page* p = page(va + done, false);
        if (!p) return 0;
        const uint64_t at = (va + done) % kPageBytes;
        const uint32_t n = kPageBytes - at < bytes - done ? static_cast<uint32_t>(kPageBytes - at) : bytes - done;
        if (p->host) memcpy(reinterpret_cast<uint8_t*>(&v) + done, p->host + at, n);
        else {
            device_ = true;
            for (uint32_t i = 0; i < n; ++i) v |= static_cast<uint64_t>(machine_.device_load(p->gpa + at + i)) << (done + i) * 8u;
        }
        done += n;
    }
    return v;
}

void Interpreter::store(uint64_t va, uint32_t bytes, uint64_t v) {
    if (!ok_ || !page(va, true) || !page(va + bytes - 1u, true)) return; // all of it or nothing
    for (uint32_t done = 0; done < bytes;) {
        const Page* p = page(va + done, true);
        const uint64_t at = (va + done) % kPageBytes;
        const uint32_t n = kPageBytes - at < bytes - done ? static_cast<uint32_t>(kPageBytes - at) : bytes - done;
        if (p->host) memcpy(p->host + at, reinterpret_cast<const uint8_t*>(&v) + done, n);
        else {
            device_ = true;
            for (uint32_t i = 0; i < n; ++i) machine_.device_store(p->gpa + at + i, static_cast<uint8_t>(v >> (done + i) * 8u));
        }
        done += n;
    }
}

// The instruction at RIP. A kept one counts only while its bytes are still the same, as programs change their code.
const Insn* Interpreter::fetch() {
    const uint64_t va = mode_ == 8 ? g_.rip : (g_.cs.base + g_.rip) & 0xFFFFFFFFu, at = va % kPageBytes;
    if (mode_ != 8 && g_.rip > g_.cs.limit) return nullptr;
    const Page* p = page(va, false);
    if (!p || !p->host) return nullptr;
    const uint8_t* code = p->host + at;
    size_t n = kPageBytes - at;
    uint8_t joined[kMaxInsn];
    if (n < kMaxInsn) {
        memcpy(joined, code, n);
        const Page* next = page(va + n, false);
        ok_ = true; // it may be short enough
        if (next && next->host) memcpy(joined + n, next->host, kMaxInsn - n), n = kMaxInsn;
        code = joined;
    }
    Cached& c = insns_[va % kInsns];
    if (c.va != va || c.mode != mode_ || c.insn.len > n || memcmp(c.bytes, code, c.insn.len)) {
        c.va = ~0ull;
        if (!decode(code, n, mode_, c.insn)) return nullptr;
        c.va = va, c.mode = mode_;
        memcpy(c.bytes, code, c.insn.len);
    }
    return mode_ == 8 || g_.rip + c.insn.len - 1u <= g_.cs.limit ? &c.insn : nullptr;
}

} // namespace vrtl
