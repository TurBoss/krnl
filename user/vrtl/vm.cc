// vrtl: a virtual machine of the kernel with its memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "vm.h"

#include "common/shm_map.h"
#include "libc/stdio.h"

namespace vrtl {

int32_t Vm::call(abi::IoRing& ring, abi::VmOp op, void* arg, uint32_t vcpu) {
    abi::Sqe s = usr::make_sqe(abi::OpCode::kVm, _fd >= 0 ? static_cast<uint32_t>(_fd) : 0u, reinterpret_cast<uintptr_t>(arg), 0, op, 1);
    s.aux[0] = vcpu;
    return usr::ring_call(ring, s);
}

bool Vm::add_vcpu() { return op(abi::kVmCreateVcpu, nullptr) > 0; }

void Vm::kick(uint32_t vcpu) {
    abi::IoRing ring;
    usr::ring_init(ring);
    call(ring, abi::kVmKick, nullptr, vcpu);
}

Vm::~Vm() {
    if (_fd >= 0) usr::ring_call(_ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(_fd), 0, 0, 0, 1));
}

bool Vm::query(abi::VmCaps& caps) {
    Vm vm;
    usr::ring_init(vm._ring);
    return vm.op(abi::kVmQuery, &caps) == 0;
}

bool Vm::create_memory(uint64_t bytes, Memory& m) {
    const bool lazy = _caps.backend != abi::kVmBackendVm86; // which has no exits for missing pages
    const int32_t shm = usr::ring_call(_ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, static_cast<uint32_t>(bytes), lazy ? abi::kShmLazy : 0u, 1));
    if (shm <= 0) return false;
    m.host = reinterpret_cast<uint8_t*>(usr::shm_map(_ring, static_cast<uint32_t>(shm), static_cast<uint32_t>(bytes)));
    m.shm = static_cast<uint32_t>(shm), m.bytes = m.host ? bytes : 0;
    return m.host != nullptr;
}

void Vm::hide(uint64_t gpa) {
    for (size_t i = 0; i < _shown.size(); ++i)
        if (_shown[i].gpa == gpa) return void(_shown.erase(_shown.begin() + static_cast<ptrdiff_t>(i)));
}

bool Vm::show(uint64_t gpa, uint64_t bytes, const Memory& m, uint64_t offset) {
    abi::VmMapReq req{.gpa = gpa, .size = bytes, .shm_id = m.shm, .flags = abi::kVmMapWritable, .offset = offset};
    hide(gpa);
    if (op(abi::kVmMapMem, &req) != 0) return false;
    _shown.push_back({gpa, bytes, m.host + offset});
    return true;
}

bool Vm::map(uint64_t gpa, uint64_t bytes, bool present) {
    hide(gpa);
    abi::VmMapReq req{.gpa = gpa, .size = bytes, .shm_id = _shm, .flags = present ? abi::kVmMapWritable : abi::kVmMapNone, .offset = gpa};
    return op(abi::kVmMapMem, &req) == 0;
}

void Vm::give_back(abi::IoRing& ring, uint8_t* p, uint64_t bytes) {
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kAdvise, 0, reinterpret_cast<uintptr_t>(p), static_cast<uint32_t>(bytes), abi::kAdvDontNeed, 1));
}

bool Vm::set_ldt(uint32_t first, uint32_t count, const uint64_t* descriptors) {
    abi::VmLdtReq req{.first = first, .count = count, .descriptors = reinterpret_cast<uintptr_t>(descriptors)};
    return op(abi::kVmSetLdt, &req) == 0;
}

bool Vm::create(uint64_t bytes, bool user) {
    usr::ring_init(_ring);
    if (op(abi::kVmQuery, &_caps) != 0 || _caps.backend == abi::kVmBackendNone) {
        fprintf(stderr, "vrtl: this CPU or kernel has no virtualization\n");
        return false;
    }
    // The CPU's own real mode needs Unrestricted Guest: where the kernel has VM86, DOS programs run on that.
    user = user && (_caps.caps & abi::kVmCapUser32);
    if (user) {
        _caps.backend = abi::kVmBackendVm86;
        _caps.caps = abi::kVmCapRealMode | abi::kVmCapUser32 | abi::kVmCapIrqInject;
    }
    if (bytes > _caps.max_gpa) {
        fprintf(stderr, "vrtl: %s is limited to %llu KiB of memory\n", abi::vm_backend_name(_caps.backend), static_cast<unsigned long long>(_caps.max_gpa >> 10));
        return false;
    }
    const int32_t fd = op(abi::kVmCreate, reinterpret_cast<void*>(user ? uintptr_t{abi::kVmCreateUser32} : 0));
    if (fd < 0) {
        fprintf(stderr, "vrtl: cannot create a VM: error %d%s\n", fd, fd == abi::kErrPerm ? " (only root may)" : "");
        return false;
    }
    _fd = fd;
    const int32_t shm = usr::ring_call(_ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, static_cast<uint32_t>(bytes), user ? 0u : abi::kShmLazy, 1));
    _ram = shm > 0 ? reinterpret_cast<uint8_t*>(usr::shm_map(_ring, static_cast<uint32_t>(shm), static_cast<uint32_t>(bytes))) : nullptr;
    _shm = static_cast<uint32_t>(shm);
    if (!_ram || !map(0, bytes, true)) {
        fprintf(stderr, "vrtl: no memory for a guest of %llu KiB\n", static_cast<unsigned long long>(bytes >> 10));
        return false;
    }
    _ram_size = bytes;
    return true;
}

} // namespace vrtl
