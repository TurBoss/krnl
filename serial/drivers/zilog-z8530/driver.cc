// Zilog Z8530 SCC / Z85C30 ESCC serial channel, as set up by the firmware
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/serial_drv.h"

namespace serial {
namespace {

constexpr uint8_t kRr0RxAvailable = 1u << 0, kRr0TxEmpty = 1u << 2;

struct Z8530 : SerialDev {
    volatile uint8_t* ctrl = nullptr;
    volatile uint8_t* data = nullptr;
};

Tx z_tx(SerialDev* self, uint8_t c) {
    auto* d = static_cast<Z8530*>(self);
    const uint8_t rr0 = *d->ctrl;
    if (rr0 == 0xFFu) return Tx::kGone;
    if (!(rr0 & kRr0TxEmpty)) return Tx::kBusy;
    *d->data = c;
    return Tx::kSent;
}

bool z_rx(SerialDev* self, uint8_t* out) {
    auto* d = static_cast<Z8530*>(self);
    const uint8_t rr0 = *d->ctrl;
    if (rr0 == 0xFFu || !(rr0 & kRr0RxAvailable)) return false;
    *out = *d->data;
    return true;
}

} // namespace

SerialDev* probe_zilog_z8530(uintptr_t base, uint32_t irq, uint32_t ctrl, uint32_t data) {
    if (!base) return nullptr;
    auto* d = usr::make<Z8530>();
    if (!d) return nullptr;
    d->name = "zilog-z8530";
    d->ctrl = reinterpret_cast<volatile uint8_t*>(base + ctrl);
    d->data = reinterpret_cast<volatile uint8_t*>(base + data);
    d->irq = irq;
    d->tx = z_tx;
    d->rx = z_rx;
    return d;
}

} // namespace serial
