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
        while (running() && queue(kSend).pop(vm_, chain_)) {
            if (chain_.readable() > sizeof(VirtioNetHdr) && frame_.resize(chain_.readable() - sizeof(VirtioNetHdr))) {
                chain_.read(sizeof(VirtioNetHdr), frame_.data(), frame_.size());
                nat_.input(frame_.data(), frame_.size());
            }
            complete(kSend, chain_, 0);
            any = true;
        }
        if (any) interrupt(kSend);
    }
    nat_.flush();
}

void VirtioNet::send(const uint8_t* head, size_t head_bytes, const uint8_t* data, size_t bytes) {
    if (!running() || !queue(kReceive).pop(vm_, received_)) return;
    VirtioNetHdr h{};
    if (trusts_checksums()) h.flags = kVirtioNetHdrDataValid;
    const size_t all = sizeof(h) + head_bytes + bytes;
    const bool fits = all <= received_.writable();
    if (fits) {
        received_.write(0, &h, sizeof(h));
        received_.write(sizeof(h), head, head_bytes);
        if (bytes) received_.write(sizeof(h) + head_bytes, data, bytes);
    }
    complete(kReceive, received_, fits ? all : 0);
    interrupt(kReceive);
}

} // namespace vrtl
