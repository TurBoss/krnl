// Orderly stop of a server: SIGTERM ends the wait of its main loop, which then leaves its device at rest and exits
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "ring_client.h"

namespace usr {

inline uint32_t g_stop_request = 0;
inline abi::IoRing g_stop_ring; // the ring of the interrupted code may be in use

inline bool stop_requested() { return __atomic_load_n(&g_stop_request, __ATOMIC_ACQUIRE) != 0; }

[[noreturn]] inline void stop_handler(uintptr_t) {
    __atomic_store_n(&g_stop_request, 1u, __ATOMIC_RELEASE);
    ring_init(g_stop_ring);
    for (;;) (void)ring_call(g_stop_ring, make_sqe(abi::OpCode::kSigReturn, 0, 0, 0, 0, 0));
}

inline bool take_stop_requests(abi::IoRing& ring) {
    return ring_call(ring, make_sqe(abi::OpCode::kSigAction, abi::kSigTerm, reinterpret_cast<uintptr_t>(stop_handler), 0, 0, 0)) == abi::kErrOk;
}

// For a kIpcRecvAny without another futex: a request ends the wait, also one that came just before it.
inline void stop_ends_wait(abi::Sqe& recv) {
    recv.op_flags |= abi::kIpcRecvWakeFutex;
    recv.aux[2] = reinterpret_cast<uintptr_t>(&g_stop_request);
    recv.offset = 0;
}

} // namespace usr
