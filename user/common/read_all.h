// Reads a whole text node
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "ring_client.h"
#include "shm_map.h"
#include "vec.h"

namespace usr {

// Fills out with everything path has and a final NUL; false when there is nothing.
// Kernel nodes take a plain read, services a shared page.
inline bool read_all(abi::IoRing& ring, const char* path, Vec<char>& out) {
    init_heap(&ring);
    constexpr uint32_t kStep = 4096;
    out.clear();
    const int32_t fd = p9_open(ring, path, abi::kOpenRead);
    if (fd < 0) return false;
    SharedPage page(ring);
    int32_t n = 0;
    bool service = false;
    do {
        const size_t have = out.size();
        if (!out.resize(have + kStep)) break;
        abi::Sqe q = make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(fd), reinterpret_cast<uintptr_t>(out.data() + have), kStep, 0, 2);
        q.aux[1] = have; // the kernel keeps no position
        if (!service) n = ring_call(ring, q);
        if (!have && n == abi::kErrInval) service = true;
        if (service && (n = page.read(fd, have)) > 0) __builtin_memcpy(out.data() + have, page.data(), static_cast<size_t>(n));
        (void)out.resize(have + (n > 0 ? static_cast<size_t>(n) : 0u));
    } while (n > 0);
    ring_call(ring, make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 108));
    return !out.empty() && out.push('\0');
}

} // namespace usr
