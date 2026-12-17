// GPU container allocation for standalone host tests.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <cstdlib>
namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr
