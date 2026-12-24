// Self-test of the VM interface: a small guest of the host's architecture
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/ring.h"
#include "abi/vm.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include "common/ring_client.h"
#include "common/shm_map.h"
#if defined(__powerpc64__)
#include "abi/endian.h"
#include "hw/ppc_radix.h"
#endif

namespace {

int32_t vm_op(abi::IoRing& ring, int32_t vm_fd, abi::VmOp op, void* ptr = nullptr, uint64_t aux0 = 0) {
    abi::Sqe s = usr::make_sqe(abi::OpCode::kVm, vm_fd >= 0 ? static_cast<uint32_t>(vm_fd) : 0u,
                               reinterpret_cast<uintptr_t>(ptr), 0, static_cast<uint32_t>(op), 300);
    s.aux[0] = aux0;
    return usr::ring_call(ring, s);
}

#if defined(__x86_64__) || defined(__i386__)
#include "guest_x86.h"
#elif defined(__riscv) && __riscv_xlen == 64
#include "guest_riscv.h"
#elif defined(__aarch64__)
#include "guest_arm64.h"
#elif defined(__powerpc64__)
#include "guest_ppc64.h"
#else
constexpr uint32_t kGuestCap = 0;
constexpr uint64_t kGuestBase = 0;
inline bool run_guest(abi::IoRing&, int32_t, uint8_t*, uint32_t) { return false; }
#endif

} // namespace

// Memory of a guest that 32 bits do not count: pages come with their use, so the object costs two of them.
// Only these ports give a process the address space for it.
#if defined(__x86_64__) || defined(__aarch64__) || (defined(__riscv) && __riscv_xlen == 64)
bool big_memory(abi::IoRing& ring) {
    constexpr size_t kBytes = size_t{5} << 30, kHigh = (size_t{4} << 30) + 4096;
    const int32_t id = usr::shm_create(ring, kBytes, abi::kShmLazy);
    uint64_t mapped = 0;
    auto* const p = id > 0 ? reinterpret_cast<volatile uint8_t*>(usr::shm_map(ring, static_cast<uint32_t>(id), kBytes, 0, &mapped)) : nullptr;
    bool ok = p && mapped == kBytes;
    if (ok) {
        p[0] = 0x5A;
        p[kHigh] = 0xA5;
        ok = p[0] == 0x5A && p[kHigh] == 0xA5 && p[kHigh - 4096] == 0;
    }
    if (id > 0) (void)usr::shm_unmap(ring, static_cast<uint32_t>(id));
    printf("[vmtest] memory of 5 GiB: id=%d mapped=%llu %s\n", id, static_cast<unsigned long long>(mapped), ok ? "OK" : "FAIL");
    return ok;
}
#else
bool big_memory(abi::IoRing&) { return true; }
#endif

// Only the operations on memory take a length beyond 32 bits.
bool long_lengths(abi::IoRing& ring) {
    constexpr uint64_t kLong = (uint64_t{1} << 32) + 1;
    const int32_t write = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kWrite, 1, reinterpret_cast<uintptr_t>(""), kLong, 0, 303));
    const int32_t map = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kMap, 0, 0, ~uint64_t{0}, 0, 304));
    const bool ok = write == abi::kErrInval && map == abi::kErrInval;
    printf("[vmtest] lengths of 64 bits: write=%d map=%d %s\n", write, map, ok ? "OK" : "FAIL");
    return ok;
}

extern "C" int main(int /*argc*/, char** /*argv*/) {
    abi::IoRing ring{};
    usr::ring_init(ring);

    abi::VmCaps caps{};
    if (vm_op(ring, -1, abi::kVmQuery, &caps) != 0) {
        printf("[vmtest] kVmQuery failed\n");
        return 1;
    }
    const char* backend = abi::vm_backend_name(caps.backend);
    printf("[vmtest] backend=%s caps=0x%x rev=%u max_vcpus=%u max_gpa=0x%llx iommu_units=%u\n",
           backend, caps.caps, caps.revision, caps.max_vcpus,
           static_cast<unsigned long long>(caps.max_gpa), caps.iommu_units);
    if (caps.backend == abi::kVmBackendNone || (caps.caps & kGuestCap) == 0u) {
        printf("[vmtest] SKIP: no hardware virtualization for the test guest\n");
        return 0;
    }

    const int32_t vm_fd = vm_op(ring, -1, abi::kVmCreate);
    if (vm_fd < 0) {
        printf("[vmtest] kVmCreate failed (%d)\n", vm_fd);
        return 1;
    }

    constexpr uint32_t kGuestMemBytes = 65536u;
    const int32_t shm_id = usr::ring_call(ring, usr::make_sqe(abi::OpCode::kShmCreate, 0, 0, kGuestMemBytes, 0, 301));
    if (shm_id <= 0) {
        printf("[vmtest] kShmCreate failed (%d)\n", shm_id);
        return 1;
    }
    auto* guest_mem = reinterpret_cast<uint8_t*>(usr::shm_map(ring, static_cast<uint32_t>(shm_id), kGuestMemBytes));
    if (!guest_mem) {
        printf("[vmtest] shm_map failed\n");
        return 1;
    }
    memset(guest_mem, 0, kGuestMemBytes);

    abi::VmMapReq map{};
    map.gpa = kGuestBase;
    map.size = kGuestMemBytes;
    map.shm_id = static_cast<uint32_t>(shm_id);
    map.flags = 1u; // writable
    if (vm_op(ring, vm_fd, abi::kVmMapMem, &map) != 0) {
        printf("[vmtest] kVmMapMem failed\n");
        return 1;
    }

    bool ok = run_guest(ring, vm_fd, guest_mem, static_cast<uint32_t>(shm_id));
    (void)usr::shm_unmap(ring, static_cast<uint32_t>(shm_id));
    usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(vm_fd), 0, 0, 0, 302));
    ok = big_memory(ring) && long_lengths(ring) && ok;
    printf("[vmtest] %s %s\n", backend, ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
