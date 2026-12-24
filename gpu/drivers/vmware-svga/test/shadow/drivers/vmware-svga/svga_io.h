// VMware SVGA II port access and waiting in the host test: the model of the device
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/ring_client.h"

namespace fb::svga {

uint32_t port_in32(uint16_t port);
void port_out32(uint16_t port, uint32_t v);
void host_yield();      // the device reads its FIFO
uint64_t host_clock();  // advances with each call

struct Sys {
    abi::IoRing* ring = nullptr;
    void yield() const { host_yield(); }
    void sleep_ms(uint32_t) const { host_yield(); }
    uint64_t now_us() const { return host_clock(); }
};

} // namespace fb::svga
