// Random bytes for keys and nonces
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "ring_client.h"

namespace usr {

// Fills out from /dev/random, opened at the first call as fd. False while the kernel has no good seed.
inline bool try_random(abi::IoRing& ring, int32_t& fd, void* out, size_t len) {
    if (fd < 0) fd = p9_open(ring, "/dev/random", abi::kOpenRead);
    if (fd < 0) return false;
    auto* p = static_cast<uint8_t*>(out);
    while (len) {
        abi::Sqe read = make_sqe(abi::OpCode::kRead, static_cast<uint32_t>(fd), reinterpret_cast<uintptr_t>(p), static_cast<uint32_t>(len < 256 ? len : 256), 0, 2);
        read.flags |= abi::kSqeFlagNonBlock;
        const int32_t n = ring_call(ring, read);
        if (n <= 0) return false;
        p += n, len -= static_cast<uint32_t>(n);
    }
    return true;
}

// Waits a little for the seed, less than the clients of a server wait for its answer.
inline bool wait_random(abi::IoRing& ring, void* out, size_t len, uint32_t ms = 3000) {
    constexpr uint32_t kStep = 10;
    int32_t fd = -1;
    bool ok;
    for (uint32_t at = 0; !(ok = try_random(ring, fd, out, len)) && at < ms; at += kStep) sleep_ms(ring, kStep);
    if (fd >= 0) ring_call(ring, make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 3));
    return ok;
}

} // namespace usr
