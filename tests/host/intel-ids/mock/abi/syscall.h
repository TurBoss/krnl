// Host test mock: the kernel ring answered by the test (sys_ring_enter defined in probe_tu.cc)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#define sys_ring_enter sys_ring_enter_kernel
#include_next <abi/syscall.h>
#undef sys_ring_enter
namespace abi {
intptr_t sys_ring_enter(IoRing* ring, uintptr_t flags);
}
