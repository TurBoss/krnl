// vrtl: DPMI: installation, the client's start and end, and switches of the mode
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "dpmi.h"

#include <iterator>

#include "bios_data.h"
#include "dos.h"
#include "dos_data.h"

#include "libc/stdio.h"
#include "libc/string.h"

namespace vrtl {

using namespace hw;

static void low(uint64_t& r, uint32_t v) { r = (r & ~0xFFFFull) | (v & 0xFFFFu); }
static abi::VmSeg segment(uint32_t selector) { return {static_cast<uint16_t>(selector), 0, 0, 0}; }

void Dpmi::install(Machine& machine) {
    machine_ = &machine;
    for (uint32_t i = 0; i < kFirstCallback + kDpmiCallbacks; ++i) {
        const uint8_t code[kDpmiStub] = {0xE6, kFirmwarePort, 0xCB, 0x90}; // OUT; RETF
        vm_.put(linear(kRom, kDpmiStubs + i * kDpmiStub), code);
    }
    constexpr uint8_t kHlt = 0xF4;
    memset(vm_.at(linear(kRom, kDpmiHalts), kDefaultException + 32u), kHlt, kDefaultException + 32u);
}

void Dpmi::describe(abi::VmRegs& g) {
    if (active_) return; // one client at a time
    low(g.rax, 0), low(g.rbx, 1), g.rcx = (g.rcx & ~0xFFull) | 4u, low(g.rdx, kDpmiVersion); // 32-bit programs, a 486, version 0.9
    low(g.rsi, (kSlices + 1u) * kRealSlice / 16u);                                     // paragraphs that the client gives us
    g.es = segment(kRom), g.es.base = kRom << 4;
    low(g.rdi, kDpmiStubs + kEnter * kDpmiStub);
}

void Dpmi::enter(abi::VmRegs& g) {
    const uint32_t stack = linear(g.ss.selector, g.rsp);
    const uint16_t ip = vm_.get<uint16_t>(stack), cs = vm_.get<uint16_t>(stack + 2u);
    wide_ = g.rax & 1u;
    real_stack_ = g.es.selector, psp_ = dos_.psp();
    table_.assign(kFirstSelector, 0), used_.assign(kFirstSelector, 0);
    blocks_.clear(), saved_.clear();
    for (Callback& c : callbacks_) c = {};
    for (uint32_t i = 0; i < std::size(vectors_); ++i) vectors_[i] = {kHostSelector, kDpmiHalts + i};
    for (uint32_t i = 0; i < std::size(exceptions_); ++i) exceptions_[i] = {kHostSelector, kDpmiHalts + kDefaultException + i};

    used_[kHostSelector >> 3] = 1;
    table_[kHostSelector >> 3] = make(linear(kRom, 0), 0xFFFF, kSegCode16);
    update(kHostSelector);
    constexpr uint32_t kLocked = (kSlices + 1u) * kLockedSlice;
    locked_base_ = allocate_memory(kLocked);
    locked_ = locked_base_ ? selector_for(locked_base_, kLocked - 1u, wide_ ? kSegData32 : kSegData16) : 0;
    const uint32_t environment = linear(psp_, kPspEnv);
    environment_ = vm_.get<uint16_t>(environment);
    const uint16_t code = selector_for(static_cast<uint32_t>(cs) << 4, 0xFFFF, kSegCode16), data = selector_for(static_cast<uint32_t>(g.ds.selector) << 4, 0xFFFF, kSegData16);
    const uint16_t ss = g.ss.selector == g.ds.selector ? data : selector_for(static_cast<uint32_t>(g.ss.selector) << 4, 0xFFFF, kSegData16);
    const uint16_t psp = selector_for(linear(psp_, 0), kPspBytes - 1u, kSegData16);
    const uint16_t env = environment_ ? selector_for(linear(environment_, 0), 0xFFFF, kSegData16) : 0;
    if (!locked_ || !psp || (environment_ && !env)) {
        g.rflags |= kEflagsCf, low(g.rax, 0x8011);
        return;
    }
    vm_.put(environment, env);
    active_ = true;
    set(g, true);
    g.cs = segment(code), g.rip = ip;
    g.ss = segment(ss), g.rsp = static_cast<uint16_t>(g.rsp + 4u);
    g.ds = segment(data), g.es = segment(psp), g.fs = g.gs = {};
    g.rflags &= ~kEflagsCf;
}

void Dpmi::stub(abi::VmRegs& g, uint32_t index) {
    if (index == kEnter) return enter(g);
    if (!active_) return;
    if (index == kToProtected) return switch_mode(g, true);
    if (index == kRealReturn) return real_return(g);
    if (index >= kFirstCallback && index < kFirstCallback + kDpmiCallbacks) callback(g, index - kFirstCallback);
}

// Function 0306h's addresses: AX, CX, DX, (E)BX, SI and (E)DI are the new DS, ES, SS, (E)SP, CS and (E)IP.
void Dpmi::switch_mode(abi::VmRegs& g, bool to_protected) {
    set(g, to_protected);
    g.ds = segment(static_cast<uint32_t>(g.rax)), g.es = segment(static_cast<uint32_t>(g.rcx)), g.ss = segment(static_cast<uint32_t>(g.rdx)), g.cs = segment(static_cast<uint32_t>(g.rsi));
    g.fs = g.gs = {};
    g.rsp = to_protected ? reach(g.rbx) : g.rbx & 0xFFFFu, g.rip = to_protected ? reach(g.rdi) : g.rdi & 0xFFFFu;
}

// The client ends as a DOS program does: with INT 21h, AH=4Ch in real mode.
void Dpmi::end(abi::VmRegs& g, uint8_t code) {
    vm_.put(linear(psp_, kPspEnv), environment_);
    active_ = false;
    saved_.clear();
    g.ds = g.es = g.fs = g.gs = segment(psp_);
    g.rflags = kEflagsFixed;
    enter_real(g, kRom, 0x21 * kStub, true);
    low(g.rax, 0x4C00u | code);
}

void Dpmi::broken(abi::VmRegs& g, const char* why) {
    fprintf(stderr, "\r\nvrtl: DPMI: %s at %04x:%08x\r\n", why, g.cs.selector, static_cast<unsigned>(g.rip));
    end(g, 255);
}

} // namespace vrtl
