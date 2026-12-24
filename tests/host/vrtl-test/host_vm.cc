// Host tests of vrtl: a VM without a kernel, whose CPU never runs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "host_vm.h"

#include <stdlib.h>
#include <string.h>

abi::VmRegs g_regs;

namespace vrtl {

Vm::~Vm() { free(_ram); }
bool Vm::create(uint64_t bytes, bool) {
    _ram = static_cast<uint8_t*>(calloc(1, bytes));
    _ram_size = bytes;
    _caps.max_gpa = 1ull << 40;
    return _ram;
}
void Vm::hide(uint64_t gpa) {
    for (size_t i = 0; i < _shown.size(); ++i)
        if (_shown[i].gpa == gpa) return void(_shown.erase(_shown.begin() + static_cast<ptrdiff_t>(i)));
}
bool Vm::map(uint64_t gpa, uint64_t, bool) { return hide(gpa), true; }
bool Vm::create_memory(uint64_t bytes, Memory& m) {
    m = {static_cast<uint8_t*>(calloc(1, bytes)), bytes, 1};
    return m.host;
}
bool Vm::show(uint64_t gpa, uint64_t bytes, const Memory& m, uint64_t offset) {
    hide(gpa);
    _shown.push_back({gpa, bytes, m.host + offset});
    return true;
}
int32_t Vm::call(abi::IoRing&, abi::VmOp op, void* arg, uint32_t) {
    op == abi::kVmGetRegs ? memcpy(arg, &g_regs, sizeof(g_regs)) : memcpy(&g_regs, arg, sizeof(g_regs));
    return 0;
}
bool Vm::add_vcpu() { return false; }
void Vm::kick(uint32_t) {}

} // namespace vrtl
