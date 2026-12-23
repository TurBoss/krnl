// Host shim mapping the krnl user allocator onto libc for unit tests
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <cstdlib>
#include <cstddef>
namespace abi { struct IoRing; }
namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
void init_heap(abi::IoRing*) {}
}
