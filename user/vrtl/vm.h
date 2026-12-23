// vrtl: a virtual machine of the kernel with its memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/vm.h"
#include "common/ring_client.h"

#include <stddef.h>
#include <stdint.h>

namespace vrtl {

class Vm {
public:
    ~Vm();

    static bool query(abi::VmCaps& caps);
    // Creates the VM with bytes of RAM from address 0; prints why it cannot.
    bool create(uint64_t bytes, bool user = false); // user: for a DOS program, by VM86 if the kernel has it

    abi::IoRing& ring() { return ring_; } // of the process
    const abi::VmCaps& caps() const { return caps_; }
    uint64_t ram_size() const { return ram_size_; }

    // Guest memory at gpa, or nullptr if not all of it is RAM
    uint8_t* at(uint64_t gpa, uint64_t bytes) { return bytes <= ram_size_ && gpa <= ram_size_ - bytes ? ram_ + gpa : nullptr; }
    template <class T> bool put(uint64_t gpa, const T& v) {
        uint8_t* p = at(gpa, sizeof(v));
        if (p) __builtin_memcpy(p, &v, sizeof(v));
        return p != nullptr;
    }
    template <class T> T get(uint64_t gpa) {
        T v{};
        if (const uint8_t* p = at(gpa, sizeof(v))) __builtin_memcpy(&v, p, sizeof(v));
        return v;
    }

    // Maps RAM where it was, or takes it away: accesses exit then.
    bool map(uint64_t gpa, uint64_t bytes, bool present);

    bool set_ldt(uint32_t first, uint32_t count, const uint64_t* descriptors);
    bool get_regs(abi::VmRegs& r) { return op(abi::kVmGetRegs, &r) == 0; }
    bool set_regs(abi::VmRegs& r) { return op(abi::kVmSetRegs, &r) == 0; }
    bool run(abi::VmRun& r) { return op(abi::kVmRun, &r) == 0; }

private:
    int32_t op(abi::VmOp op, void* arg);

    abi::IoRing ring_{};
    abi::VmCaps caps_{};
    int32_t fd_ = -1;
    uint32_t shm_ = 0;
    uint8_t* ram_ = nullptr;
    uint64_t ram_size_ = 0;
};

} // namespace vrtl
