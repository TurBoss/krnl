// Host tests of vrtl: a VM without a kernel, whose CPU never runs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "host_vm.h"

#include <stdlib.h>
#include <string.h>

abi::x86::VmRegs g_regs;

namespace vrtl {

Vm::~Vm() { free(_ram); }
bool Vm::create(uint64_t bytes, bool, uint64_t) {
    _ram = static_cast<uint8_t*>(calloc(1, bytes));
    _ram_size = bytes;
    _caps.max_gpa = 1ull << 40;
    return _ram;
}
bool Vm::create_software(uint64_t bytes) {
    _software = true;
    _caps = {};
    _caps.backend = abi::kVmBackendNone;
    _caps.max_vcpus = 1;
    _caps.max_gpa = 1ull << 32;
    _ram = static_cast<uint8_t*>(calloc(1, bytes));
    _ram_size = bytes;
    _ram_base = 0;
    return _ram != nullptr;
}
void Vm::hide(uint64_t gpa) {
    for (uint32_t i = 0; i < _shown_count; ++i) {
        if (_shown[i].gpa == gpa) {
            for (uint32_t j = i + 1u; j < _shown_count; ++j) _shown[j - 1u] = _shown[j];
            --_shown_count;
            ++_map_gen;
            return;
        }
    }
}
bool Vm::map(uint64_t gpa, uint64_t, bool) { return hide(gpa), ++_map_gen, true; }
bool Vm::create_memory(uint64_t bytes, Memory& m) {
    m = {static_cast<uint8_t*>(calloc(1, bytes)), bytes, 1};
    return m.host;
}
bool Vm::show(uint64_t gpa, uint64_t bytes, const Memory& m, uint64_t offset) {
    if (!m.host || bytes == 0 || bytes > m.bytes || offset > m.bytes - bytes) return false;
    hide(gpa);
    if (_shown_count >= kMaxShown) return false;
    _shown[_shown_count++] = {gpa, bytes, m.host + offset};
    ++_map_gen;
    return true;
}
bool Vm::set_ldt(uint32_t, uint32_t, const uint64_t*) { return true; }
int32_t Vm::call(abi::IoRing&, abi::VmOp op, void* arg, uint64_t, uint64_t, uint64_t) {
    op == abi::kVmGetRegs ? memcpy(arg, &g_regs, sizeof(g_regs)) : memcpy(&g_regs, arg, sizeof(g_regs));
    return 0;
}
bool Vm::add_vcpu() { return false; }
void Vm::kick(uint32_t) {}

} // namespace vrtl
