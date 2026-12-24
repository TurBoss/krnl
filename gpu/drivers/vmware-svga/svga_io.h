// VMware SVGA II port access and waiting (replaced by the host test model)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/ring_client.h"

namespace fb::svga {

#if defined(__i386__) || defined(__x86_64__)
inline uint32_t port_in32(uint16_t port) {
    uint32_t v = 0;
    asm volatile("inl %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}
inline void port_out32(uint16_t port, uint32_t v) { asm volatile("outl %0, %1" : : "a"(v), "Nd"(port)); }
#else
inline uint32_t port_in32(uint16_t) { return 0xffffffffu; }
inline void port_out32(uint16_t, uint32_t) {}
#endif

struct Sys {
    abi::IoRing* ring = nullptr;
    void yield() const { usr::ring_call(*ring, usr::make_sqe(abi::OpCode::kYield, 0, 0, 0, 0, 0)); }
    void sleep_ms(uint32_t ms) const { usr::sleep_ms(*ring, ms); }
    uint64_t now_us() const { return usr::clock_us(*ring); }
};

} // namespace fb::svga
