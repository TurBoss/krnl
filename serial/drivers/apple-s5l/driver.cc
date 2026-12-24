// Apple Silicon serial port, derived from the Samsung S5L UART (apple,s5l-uart)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/serial_drv.h"

namespace serial {
namespace {

constexpr uint32_t kUcon = 0x04u, kUtrstat = 0x10u, kUfstat = 0x18u, kUtxh = 0x20u, kUrxh = 0x24u;
constexpr uint32_t kUfstatTxFull = 1u << 9, kUfstatRxMask = 0x10Fu; // count and full flag
constexpr uint32_t kUtrstatRxReady = 1u << 0, kUtrstatRxAck = (1u << 4) | (1u << 9); // received, receive timeout
constexpr uint32_t kUconRxIrqs = (1u << 9) | (1u << 12) | (1u << 13);

struct S5l : SerialDev {
    uintptr_t base = 0;
    volatile uint32_t& reg(uint32_t off) const { return *reinterpret_cast<volatile uint32_t*>(base + off); }
};

Tx s5l_tx(SerialDev* self, uint8_t c) {
    auto* d = static_cast<S5l*>(self);
    const uint32_t ufstat = d->reg(kUfstat);
    if (ufstat == 0xFFFFFFFFu) return Tx::kGone;
    if (ufstat & kUfstatTxFull) return Tx::kBusy;
    d->reg(kUtxh) = c;
    return Tx::kSent;
}

bool s5l_rx(SerialDev* self, uint8_t* out) {
    auto* d = static_cast<S5l*>(self);
    const uint32_t utrstat = d->reg(kUtrstat), ufstat = d->reg(kUfstat);
    if (utrstat == 0xFFFFFFFFu || !((utrstat & kUtrstatRxReady) || (ufstat & kUfstatRxMask))) return false;
    *out = static_cast<uint8_t>(d->reg(kUrxh));
    d->reg(kUtrstat) = kUtrstatRxAck;
    return true;
}

void s5l_rx_irq_enable(SerialDev* self) {
    auto* d = static_cast<S5l*>(self);
    d->reg(kUcon) = d->reg(kUcon) | kUconRxIrqs;
    d->reg(kUtrstat) = kUtrstatRxAck;
}

} // namespace

SerialDev* probe_apple_s5l(uintptr_t base, uint32_t irq) {
    if (!base) return nullptr;
    auto* d = usr::make<S5l>();
    if (!d) return nullptr;
    d->name = "apple-s5l";
    d->base = base;
    d->irq = irq;
    d->tx = s5l_tx;
    d->rx = s5l_rx;
    d->rx_irq_enable = s5l_rx_irq_enable;
    return d;
}

} // namespace serial
