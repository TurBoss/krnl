// vrtl: the VirtIO network card
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "virtio_net.h"

namespace vrtl {

using namespace hw;

// Nobody looks at the checksums of the guest, and the Nat takes segments of any size.
VirtioNet::VirtioNet(Vm& vm)
    : VirtioDevice(vm, {kVirtioPciVendor, kVirtioPciNet, kVirtioIdNet, 0x02, 0x00}, kVirtioNetFMac | kVirtioNetFStatus | kVirtioNetFCsum | kVirtioNetFGuestCsum | kVirtioNetFHostTso4, kQueues) {}

void VirtioNet::start() {
    if (_waker.open()) _thread.start<VirtioNet, &VirtioNet::work>(*this);
}

void VirtioNet::reset() {
    Guard guard(_mutex);
    ++_resets; // the descriptors of the poll() are gone
    _nat.reset();
}

void VirtioNet::work() {
    usr::Vec<pollfd> fds;
    for (;;) {
        _waker.clear();
        fds.clear();
        fds.push({_waker.fd(), POLLIN, 0});
        uint64_t due = kNever;
        uint32_t resets = 0;
        bool more = false;
        {
            Guard guard(_mutex);
            if (running()) {
                transmit();
                _nat.flush();
                interrupt(kReceive);
                more = queue(kSend).ask(_vm, true);
                queue(kReceive).ask(_vm, true);
            }
            _nat.add_fds(fds);
            resets = _resets;
            due = _nat.deadline();
        }
        const uint64_t now = now_ns();
        const int ms = more || due <= now ? 0 : due == kNever ? -1 : static_cast<int>((due - now + 999'999u) / 1'000'000u);
        poll(fds.data(), static_cast<nfds_t>(fds.size()), ms);
        Guard guard(_mutex);
        const pollfd* ready = fds.data() + 1;
        if (running() && resets == _resets) _nat.service(ready, now_ns());
    }
}

void VirtioNet::transmit() {
    _header = accepted(kVirtioFVersion1) ? sizeof(VirtioNetHdr) + sizeof(uint16_t) : sizeof(VirtioNetHdr);
    bool any = false;
    for (; queue(kSend).pop(_vm, _chain); any = true) {
        if (_chain.readable() > _header && _frame.resize(_chain.readable() - _header)) {
            _chain.read(_header, _frame.data(), _frame.size());
            _nat.input(_frame.data(), _frame.size());
        }
        queue(kSend).push(_vm, _chain, 0);
    }
    if (any) interrupt(kSend);
}

void VirtioNet::send(const uint8_t* head, size_t head_bytes, const uint8_t* data, size_t bytes) {
    Virtqueue& q = queue(kReceive);
    if (!running() || !q.pop(_vm, _received)) return;
    VirtioNetHdr h{};
    if (trusts_checksums()) h.flags = kVirtioNetHdrDataValid;
    const uint16_t buffers = 1;
    const size_t all = _header + head_bytes + bytes;
    const bool fits = all <= _received.writable();
    if (fits) {
        _received.put(0, h);
        if (_header > sizeof(h)) _received.put(sizeof(h), buffers);
        _received.write(_header, head, head_bytes);
        if (bytes) _received.write(_header + head_bytes, data, bytes);
    }
    q.push(_vm, _received, fits ? all : 0);
}

} // namespace vrtl
