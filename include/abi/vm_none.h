// Virtual machines on architectures without a backend: what the kernel's common code names
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

namespace abi {

struct VmRegs {};

struct VmExit {
    uint32_t reason; // VmExitReason
    uint32_t mmio_write;
    uint64_t mmio_gpa;
};

struct VmRun {
    uint32_t flags, limit_us;
    VmExit exit;
};

inline bool vm_exit_writes(const VmExit& e) { return e.mmio_write != 0; }
inline void vm_run_again(VmRun&) {}

} // namespace abi
