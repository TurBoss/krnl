// PowerVR SGX535 Pipe Backend Internal Helpers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/pvr-sgx/pipe.h"

namespace pvr::sgx::detail {

inline bool same_surface(const gpu::pipe::Surface& a, const gpu::pipe::Surface& b) {
    return a.valid() && b.valid() &&
           a.mem.vram == b.mem.vram && a.width == b.width &&
           a.height == b.height && a.pitch == b.pitch && a.fmt == b.fmt;
}

inline bool overlaps_mem(const gpu::pipe::Mem& m, uintptr_t start, uint64_t bytes) {
    if (!m.size || !bytes) return false;
    return m.vram < start + bytes && start < m.vram + m.size;
}

} // namespace pvr::sgx::detail
