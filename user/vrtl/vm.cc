// vrtl: a virtual machine of the kernel with its memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "vm.h"

#include "common/shm_map.h"
#include "libc/stdio.h"

namespace vrtl {

int32_t Vm::op(abi::VmOp op, void* arg) {
    return usr::ring_call(ring_, usr::make_sqe(abi::OpCode::kVm, fd_ >= 0 ? static_cast<uint32_t>(fd_) : 0u, reinterpret_cast<uintptr_t>(arg), 0, op, 1));
}

Vm::~Vm() {
    if (fd_ >= 0) usr::ring_call(ring_, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd_), 0, 0, 0, 1));
}

bool Vm::query(abi::VmCaps& caps) {
    Vm vm;
    usr::ring_init(vm.ring_);
    return vm.op(abi::kVmQuery, &caps) == 0;
}

bool Vm::map(uint64_t gpa, uint64_t bytes, bool present) {
    abi::VmMapReq req{.gpa = gpa, .size = bytes, .shm_id = shm_, .flags = present ? abi::kVmMapWritable : abi::kVmMapNone, .offset = gpa};
    return op(abi::kVmMapMem, &req) == 0;
}

bool Vm::set_ldt(uint32_t first, uint32_t count, const uint64_t* descriptors) {
    abi::VmLdtReq req{.first = first, .count = count, .descriptors = reinterpret_cast<uintptr_t>(descriptors)};
    return op(abi::kVmSetLdt, &req) == 0;
}

bool Vm::create(uint64_t bytes, bool user) {
    usr::ring_init(ring_);
    if (op(abi::kVmQuery, &caps_) != 0 || caps_.backend == abi::kVmBackendNone) {
        fprintf(stderr, "vrtl: this CPU or kernel has no virtualization\n");
        return false;
    }
    // The CPU's own real mode needs Unrestricted Guest: where the kernel has VM86, DOS programs run on that.
    user = user && (caps_.caps & abi::kVmCapUser32);
    if (user) {
        caps_.backend = abi::kVmBackendVm86;
        caps_.caps = abi::kVmCapRealMode | abi::kVmCapUser32 | abi::kVmCapIrqInject;
    }
    if (bytes > caps_.max_gpa) {
        fprintf(stderr, "vrtl: %s is limited to %llu KiB of memory\n", abi::vm_backend_name(caps_.backend), static_cast<unsigned long long>(caps_.max_gpa >> 10));
        return false;
    }
    const int32_t fd = op(abi::kVmCreate, reinterpret_cast<void*>(user ? uintptr_t{abi::kVmCreateUser32} : 0));
    if (fd < 0) {
        fprintf(stderr, "vrtl: cannot create a VM: error %d%s\n", fd, fd == abi::kErrPerm ? " (only root may)" : "");
        return false;
    }
    fd_ = fd;
    const int32_t shm = usr::ring_call(ring_, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, static_cast<uint32_t>(bytes), 0, 1));
    ram_ = shm > 0 ? reinterpret_cast<uint8_t*>(usr::shm_map(ring_, static_cast<uint32_t>(shm), static_cast<uint32_t>(bytes))) : nullptr;
    shm_ = static_cast<uint32_t>(shm);
    if (!ram_ || !map(0, bytes, true)) {
        fprintf(stderr, "vrtl: no memory for a guest of %llu KiB\n", static_cast<unsigned long long>(bytes >> 10));
        return false;
    }
    ram_size_ = bytes;
    return true;
}

} // namespace vrtl
