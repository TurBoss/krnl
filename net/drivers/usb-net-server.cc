// Isolated USB network driver server: finds its device in the USB service
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nic_server.h"
#include "drivers/usb-net.h"

namespace net {

void run_usb_nic_server(abi::IoRing& ring, const UsbNetFraming* framing) {
    constexpr uint32_t kServiceMs = 10000;
    NicDev* nic = nullptr;
    abi::UsbDevInfo info{};
    const bool attached = usb::client_attach(ring, kServiceMs);
    for (uint32_t id = 0; attached && !nic && usb::client_next(id, &info); id = info.id) nic = probe_usb_net(ring, info, &framing, 1);
    serve_nic(ring, nic);
}

} // namespace net
