// vrtl: the VirtIO network card
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "virtio.h"

namespace vrtl {

using namespace hw;

// Nobody looks at the checksums of the guest, and the Nat takes segments of any size.
VirtioNet::VirtioNet(Vm& vm)
    : VirtioDevice(vm, {kVirtioPciVendor, kVirtioPciNet, kVirtioIdNet, 0x02, 0x00}, kVirtioNetFMac | kVirtioNetFStatus | kVirtioNetFCsum | kVirtioNetFGuestCsum | kVirtioNetFHostTso4, kQueues) {}

void VirtioNet::notify(uint32_t which) {
    if (which == kSend) {
        bool any = false;
        while (running() && queue(kSend).pop(_vm, _chain)) {
            if (_chain.readable() > sizeof(VirtioNetHdr) && _frame.resize(_chain.readable() - sizeof(VirtioNetHdr))) {
                _chain.read(sizeof(VirtioNetHdr), _frame.data(), _frame.size());
                _nat.input(_frame.data(), _frame.size());
            }
            complete(kSend, _chain, 0);
            any = true;
        }
        if (any) interrupt(kSend);
    }
    _nat.flush();
}

void VirtioNet::send(const uint8_t* head, size_t head_bytes, const uint8_t* data, size_t bytes) {
    if (!running() || !queue(kReceive).pop(_vm, _received)) return;
    VirtioNetHdr h{};
    if (trusts_checksums()) h.flags = kVirtioNetHdrDataValid;
    const size_t all = sizeof(h) + head_bytes + bytes;
    const bool fits = all <= _received.writable();
    if (fits) {
        _received.write(0, &h, sizeof(h));
        _received.write(sizeof(h), head, head_bytes);
        if (bytes) _received.write(sizeof(h) + head_bytes, data, bytes);
    }
    complete(kReceive, _received, fits ? all : 0);
    interrupt(kReceive);
}

} // namespace vrtl
