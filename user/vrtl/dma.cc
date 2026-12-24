// vrtl: the two 8237A DMA controllers with the page registers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "dma.h"

namespace vrtl {

using namespace hw;

static bool is_page(uint16_t port) { return port >= kDmaPages && port < kDmaPages + kDmaPagePorts; }

bool Dma::has(uint16_t port) { return port < kDma1 + kDmaRegs || is_page(port) || (port >= kDma2 && port < kDma2 + kDmaRegs * 2u); }

void Dma::io(uint16_t port, bool in, uint8_t& v) {
    if (is_page(port)) {
        uint8_t& page = _pages[port - kDmaPages];
        if (in) v = page;
        else page = v;
        return;
    }
    const bool second = port >= kDma2;
    const uint32_t reg = second ? (port - kDma2) / 2u : port - kDma1;
    Controller& c = _controllers[second];
    Channel* const channels = _channels + (second ? kDmaPerController : 0u);
    if (reg < kDmaStatus) {
        Channel& ch = channels[reg / 2u];
        const bool count = reg & 1u, high = c.high;
        c.high = !high;
        if (in) {
            v = static_cast<uint8_t>((count ? ch.count : ch.address) >> (high ? 8 : 0));
        } else {
            uint16_t& base = count ? ch.base_count : ch.base;
            set_half(base, high, v);
            (count ? ch.count : ch.address) = base;
        }
        return;
    }
    if (in) {
        v = 0;
        if (reg == kDmaStatus) v = c.ended, c.ended = 0;
        return;
    }
    Channel& ch = channels[v % kDmaPerController];
    switch (reg) {
    case kDmaMask: ch.masked = v & kDmaMaskSet; break;
    case kDmaMode: ch.mode = v; break;
    case kDmaClearFlipFlop: c.high = false; break;
    case kDmaReset:
        c = {};
        for (uint32_t i = 0; i < kDmaPerController; ++i) channels[i].masked = true;
        break;
    case kDmaClearMask:
    case kDmaMaskAll:
        for (uint32_t i = 0; i < kDmaPerController; ++i) channels[i].masked = reg == kDmaMaskAll && (v >> i & 1u);
        break;
    default: break;
    }
}

uint32_t Dma::move(uint32_t channel, uint8_t* bytes, uint32_t units, uint8_t direction) {
    Channel& ch = _channels[channel];
    const uint32_t unit = channel < kDmaPerController ? 1 : 2;
    const uint32_t page = _pages[kDmaPage[channel] - kDmaPages] & (unit == 2 ? 0xFEu : 0xFFu);
    uint32_t done = 0;
    while (done < units && !ch.masked && (ch.mode & (kDmaModeRead | kDmaModeWrite)) == direction) {
        uint8_t* const memory = _vm.at((page << 16) + ch.address * unit, unit);
        if (direction == kDmaModeRead) {
            if (memory) __builtin_memcpy(bytes, memory, unit);
            else __builtin_memset(bytes, 0xFF, unit);
            bytes += unit;
        } else if (memory) {
            __builtin_memset(memory, *bytes, unit);
        }
        ch.address = static_cast<uint16_t>(ch.mode & kDmaModeDown ? ch.address - 1 : ch.address + 1);
        ++done;
        if (ch.count-- != 0) continue;
        _controllers[channel / kDmaPerController].ended |= static_cast<uint8_t>(1u << channel % kDmaPerController);
        if (ch.mode & kDmaModeAuto) ch.address = ch.base, ch.count = ch.base_count;
        else ch.masked = true;
    }
    return done;
}

} // namespace vrtl
