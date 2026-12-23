// vrtl: DPMI: interrupts, exceptions and calls between protected and real mode
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "bios_data.h"
#include "dos.h"
#include "dpmi.h"

#include "libc/stdio.h"

namespace vrtl {

using namespace hw;

constexpr uint64_t kArithmetic = kEflagsCf | kEflagsPf | kEflagsAf | kEflagsZf | kEflagsSf | kEflagsDf | kEflagsOf;

static void low(uint64_t& r, uint32_t v) { r = (r & ~0xFFFFull) | (v & 0xFFFFu); }
static abi::VmSeg segment(uint32_t selector) { return {static_cast<uint16_t>(selector), 0, 0, 0}; } // the kernel takes the rest from the LDT

void Dpmi::set(abi::VmRegs& g, bool protected_mode) {
    protected_ = protected_mode;
    g.cr0 = protected_mode ? kCr0Pe : 0;
}

// Values on the client's stack, as words or for a 32-bit client doublewords; the first is pushed first.
void Dpmi::push(abi::VmRegs& g, std::initializer_list<uint32_t> values) {
    const bool big = wide(g.ss.selector);
    for (const uint32_t v : values) {
        const uint32_t sp = static_cast<uint32_t>(g.rsp) - (wide_ ? 4u : 2u);
        big ? void(g.rsp = sp) : low(g.rsp, sp);
        const uint32_t at = address(g.ss.selector, big ? sp : sp & 0xFFFFu);
        wide_ ? vm_.put(at, v) : vm_.put(at, static_cast<uint16_t>(v));
    }
}

uint32_t Dpmi::pop(abi::VmRegs& g) {
    const bool big = wide(g.ss.selector);
    const uint32_t sp = static_cast<uint32_t>(g.rsp), at = address(g.ss.selector, big ? sp : sp & 0xFFFFu);
    big ? void(g.rsp = sp + (wide_ ? 4u : 2u)) : low(g.rsp, sp + (wide_ ? 4u : 2u));
    return wide_ ? vm_.get<uint32_t>(at) : vm_.get<uint16_t>(at);
}

bool Dpmi::save(const abi::VmRegs& g, Kind kind, uint32_t block) {
    if (saved_.size() == kSlices) return false;
    saved_.push_back({kind, protected_, g, block});
    return true;
}

// On the next part of the host's real mode stack; g has the other registers.
void Dpmi::enter_real(abi::VmRegs& g, uint16_t cs, uint16_t ip, bool interrupt) {
    const uint32_t sp = (kSlices + 1u - saved_.size()) * kRealSlice - (interrupt ? 6u : 4u);
    set(g, false);
    g.ss = segment(real_stack_), g.rsp = sp;
    const uint16_t frame[3] = {static_cast<uint16_t>(kDpmiStubs + kRealReturn * kDpmiStub), kRom, static_cast<uint16_t>(g.rflags)};
    for (uint32_t i = 0; i < (interrupt ? 3u : 2u); ++i) vm_.put(linear(real_stack_, sp + i * 2u), frame[i]);
    g.cs = segment(cs), g.rip = ip;
    if (interrupt) g.rflags &= ~(kEflagsIf | kEflagsTf);
}

// On the next part of the locked stack, with interrupts off
void Dpmi::enter_protected(abi::VmRegs& g, const Address& to) {
    set(g, true);
    g.ss = segment(locked_), g.rsp = (kSlices + 1u - saved_.size()) * kLockedSlice;
    g.cs = segment(to.selector), g.rip = to.offset;
    g.rflags &= ~(kEflagsIf | kEflagsTf);
}

void Dpmi::reflect(abi::VmRegs& g, uint32_t vector, Kind kind) {
    if (!save(g, kind)) return broken(g, "too many nested interrupts");
    g.ds = g.es = g.fs = g.gs = segment(real_stack_);
    enter_real(g, vm_.get<uint16_t>(vector * 4u + 2u), vm_.get<uint16_t>(vector * 4u), true);
}

void Dpmi::interrupt(abi::VmRegs& g, uint32_t vector) {
    const Address& to = vectors_[vector];
    if (to.selector == kHostSelector) return reflect(g, vector, Kind::kRealInterrupt);
    if (!save(g, Kind::kInterrupt)) return broken(g, "too many nested interrupts");
    const uint32_t flags = static_cast<uint32_t>(g.rflags & ~kEflagsIopl);
    if (!protected_) g.ds = g.es = g.fs = g.gs = {};
    enter_protected(g, to);
    push(g, {flags, kHostSelector, kDpmiHalts + kReturn});
}

// An INT n that no handler of the client has taken
void Dpmi::default_handler(abi::VmRegs& g, uint32_t vector) {
    const uint32_t ax = g.rax & 0xFFFFu;
    if (vector == 0x31) return int31(g);
    if (vector == 0x21 && ax >> 8 == 0x4C) return end(g, static_cast<uint8_t>(ax));
    if (vector == 0x2F && ax == 0x1686) return low(g.rax, 0); // in protected mode
    const bool device = (vector >= 0x08 && vector < 0x10) || (vector >= 0x70 && vector < 0x78);
    reflect(g, vector, device ? Kind::kRealInterrupt : Kind::kReflected);
}

void Dpmi::load(abi::VmRegs& g, const RealCall& c) {
    g.rdi = c.edi, g.rsi = c.esi, g.rbp = c.ebp, g.rbx = c.ebx, g.rdx = c.edx, g.rcx = c.ecx, g.rax = c.eax;
    g.es = segment(c.es), g.ds = segment(c.ds), g.fs = segment(c.fs), g.gs = segment(c.gs);
    g.rflags = (c.flags & (kArithmetic | kEflagsIf)) | kEflagsFixed;
}

void Dpmi::store(const abi::VmRegs& g, RealCall& c) {
    auto u32 = [](uint64_t v) { return static_cast<uint32_t>(v); };
    c.edi = u32(g.rdi), c.esi = u32(g.rsi), c.ebp = u32(g.rbp), c.ebx = u32(g.rbx), c.edx = u32(g.rdx), c.ecx = u32(g.rcx), c.eax = u32(g.rax);
    c.es = g.es.selector, c.ds = g.ds.selector, c.fs = g.fs.selector, c.gs = g.gs.selector;
    c.flags = static_cast<uint16_t>(g.rflags);
}

// Functions 0300h to 0302h, which return with real_return()
void Dpmi::call_real(abi::VmRegs& g, bool interrupt, bool vector) {
    const uint32_t block = address(g.es.selector, reach(g.rdi)), words = g.rcx & 0xFFFFu, which = g.rbx & 0xFFu;
    const uint32_t from = address(g.ss.selector, wide(g.ss.selector) ? g.rsp : g.rsp & 0xFFFFu);
    if (!vm_.at(block, sizeof(RealCall)) || !vm_.at(from, words * 2u) || words * 2u > kRealSlice / 2u || !save(g, Kind::kCalled, block)) {
        low(g.rax, 0x8021), g.rflags |= kEflagsCf;
        return;
    }
    const RealCall c = vm_.get<RealCall>(block);
    load(g, c);
    const uint16_t cs = vector ? vm_.get<uint16_t>(which * 4u + 2u) : c.cs, ip = vector ? vm_.get<uint16_t>(which * 4u) : c.ip;
    if (interrupt) g.rflags &= ~kEflagsIf;
    enter_real(g, cs, ip, interrupt);
    const uint32_t frame = interrupt ? 6 : 4, top = c.ss || c.sp ? linear(c.ss, c.sp) : linear(real_stack_, g.rsp + frame);
    const uint32_t down = words * 2u + frame;
    uint16_t returns[3];
    for (uint32_t i = 0; i < 3; ++i) returns[i] = vm_.get<uint16_t>(linear(real_stack_, g.rsp + i * 2u));
    for (uint32_t i = 0; i < words; ++i) vm_.put(top - words * 2u + i * 2u, vm_.get<uint16_t>(from + i * 2u));
    for (uint32_t i = 0; i < frame / 2u; ++i) vm_.put(top - down + i * 2u, returns[i]);
    if (c.ss || c.sp) g.ss = segment(c.ss), g.rsp = static_cast<uint16_t>(c.sp - down);
    else g.rsp = static_cast<uint16_t>(g.rsp + frame - down);
}

void Dpmi::real_return(abi::VmRegs& g) {
    if (saved_.empty()) return broken(g, "a return without a call");
    const Saved s = saved_.back();
    saved_.pop_back();
    const abi::VmRegs real = g;
    g = s.regs;
    set(g, s.protected_mode);
    if (s.kind == Kind::kRealInterrupt) return;
    if (s.kind == Kind::kReflected) {
        g.rax = real.rax, g.rbx = real.rbx, g.rcx = real.rcx, g.rdx = real.rdx, g.rsi = real.rsi, g.rdi = real.rdi, g.rbp = real.rbp;
        g.rflags = (g.rflags & ~kArithmetic) | (real.rflags & kArithmetic);
        return;
    }
    if (s.kind != Kind::kCalled) return broken(g, "a return from the wrong mode");
    RealCall c = vm_.get<RealCall>(s.block);
    store(real, c);
    vm_.put(s.block, c);
    g.rflags &= ~kEflagsCf;
}

// The client's handler has ended: by IRET, or RETF for an exception.
void Dpmi::protected_return(abi::VmRegs& g, bool exception) {
    if (saved_.empty()) return broken(g, "a return without a call");
    const Saved s = saved_.back();
    saved_.pop_back();
    if (exception) {
        if (s.kind != Kind::kException) return broken(g, "a return from no exception");
        pop(g); // the error code
        const uint32_t ip = pop(g), cs = pop(g), flags = pop(g), sp = pop(g), ss = pop(g);
        g.rip = ip, g.cs = segment(cs), g.rsp = sp, g.ss = segment(ss);
        g.rflags = (flags & (kArithmetic | kEflagsTf)) | kEflagsFixed | (s.regs.rflags & kEflagsIf);
        return;
    }
    if (s.kind == Kind::kCallback) {
        const RealCall c = vm_.get<RealCall>(address(g.es.selector, reach(g.rdi)));
        load(g, c);
        g.cs = segment(c.cs), g.rip = c.ip, g.ss = segment(c.ss), g.rsp = c.sp;
        return set(g, false);
    }
    if (s.kind != Kind::kInterrupt) return broken(g, "a return from the wrong mode");
    g = s.regs;
    set(g, s.protected_mode);
}

// Real mode called the address of a callback.
void Dpmi::callback(abi::VmRegs& g, uint32_t index) {
    const Callback& c = callbacks_[index];
    if (!c.code.selector) return broken(g, "a call of a freed callback");
    const uint32_t block = address(c.block.selector, c.block.offset);
    RealCall r{};
    store(g, r);
    r.cs = kRom, r.ip = static_cast<uint16_t>(kDpmiStubs + (kFirstCallback + index) * kDpmiStub), r.ss = g.ss.selector, r.sp = static_cast<uint16_t>(g.rsp);
    vm_.put(block, r);
    if (!save(g, Kind::kCallback, block)) return broken(g, "too many nested interrupts");
    set_base(*descriptor(c.stack), static_cast<uint32_t>(r.ss) << 4);
    update(c.stack);
    const uint32_t flags = static_cast<uint32_t>(g.rflags);
    enter_protected(g, c.code);
    g.ds = segment(c.stack), g.rsi = r.sp;
    g.es = segment(c.block.selector), g.rdi = c.block.offset;
    g.fs = g.gs = {};
    push(g, {flags, kHostSelector, kDpmiHalts + kReturn});
}

// --- Exceptions ---

void Dpmi::exception(abi::VmRegs& g, uint32_t vector, uint32_t error) {
    const Address& to = exceptions_[vector];
    if (to.selector == kHostSelector) {
        if (vector < 8 && vector != 6) return interrupt(g, vector);
        fprintf(stderr, "\r\nvrtl: exception %u, error code %x at %04x:%08x, stack %04x:%08x\r\n", vector, error, g.cs.selector, static_cast<unsigned>(g.rip), g.ss.selector,
                static_cast<unsigned>(g.rsp));
        return end(g, 255);
    }
    const abi::VmRegs at = g;
    if (!save(g, Kind::kException)) return broken(g, "too many nested exceptions");
    enter_protected(g, to);
    const auto u32 = [](uint64_t v) { return static_cast<uint32_t>(v); };
    push(g, {at.ss.selector, u32(at.rsp), u32(at.rflags & ~kEflagsIopl), at.cs.selector, u32(at.rip), error, kHostSelector, kDpmiHalts + kExceptionReturn});
}

void Dpmi::fault(abi::VmRegs& g, uint32_t vector, uint32_t error) {
    constexpr uint32_t kInt = 2; // of the error code: it is a vector
    if (vector == kVecGp && g.cs.selector == kHostSelector && g.rip >= kDpmiHalts) {
        const uint32_t halt = static_cast<uint32_t>(g.rip) - kDpmiHalts;
        if (halt == kReturn || halt == kExceptionReturn) return protected_return(g, halt == kExceptionReturn);
        if (halt == kToReal) return switch_mode(g, false);
        // The others were called: back to the caller, by RETF or IRET
        const uint32_t ip = pop(g), cs = pop(g);
        g.rip = ip, g.cs = segment(cs);
        if (halt == kSaveProtected) return;
        if (halt >= kDefaultException) return broken(g, "an exception that nobody handles");
        const uint32_t flags = pop(g);
        g.rflags = (g.rflags & ~(kArithmetic | kEflagsIf)) | (flags & (kArithmetic | kEflagsIf));
        return default_handler(g, halt);
    }
    if (vector == kVecGp && (error & 7u) == kInt) {
        const uint32_t at = address(g.cs.selector, g.rip);
        for (uint32_t i = 0; i < kMaxInsn && vm_.get<uint8_t>(at + i) != 0xCD; ++i) ++g.rip; // behind prefixes
        g.rip += 2u;
        vector = error >> 3 & 0xFFu;
    } else if (vector == kVecGp && error == 0 && (g.rflags & kEflagsIf) && vm_.get<uint8_t>(address(g.cs.selector, g.rip)) == 0xF4) { // HLT
        ++g.rip;
        return machine_->wait();
    } else if (vector != 3) {
        return exception(g, vector, error);
    }
    // INT n
    const Address& to = vectors_[vector];
    if (to.selector == kHostSelector) return default_handler(g, vector);
    push(g, {static_cast<uint32_t>(g.rflags & ~kEflagsIopl), g.cs.selector, static_cast<uint32_t>(g.rip)});
    g.cs = segment(to.selector), g.rip = to.offset;
}

} // namespace vrtl
