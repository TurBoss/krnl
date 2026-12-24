// vrtl: the VirtIO device for sockets between guest and host
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "virtio_vsock.h"

namespace vrtl {

VirtioVsock::VirtioVsock(Vm& vm) : VirtioDevice(vm, {hw::kVirtioPciVendor, hw::kVirtioPciModern + hw::kVirtioIdVsock, hw::kVirtioIdVsock, 0x07, 0x80, 1}, 0, kQueues) {}

void VirtioVsock::start() {
    if (_waker.open()) _thread.start<VirtioVsock, &VirtioVsock::work>(*this);
}

// running() is false already.
void VirtioVsock::reset() {
    Guard guard(_sockets_mutex);
    ++_resets;
    _sockets.reset();
}

// Both return whether there is more to do at once.
bool VirtioVsock::transmit(Chain& chain) {
    Virtqueue& q = queue(kTransmit);
    Guard guard(q.mutex);
    bool any = false;
    for (; q.pop(_vm, chain); any = true) {
        hw::VirtioVsockHdr h{};
        if (chain.get(0, h)) _sockets.input(h, chain);
        q.push(_vm, chain, 0);
    }
    if (any) interrupt(kTransmit);
    return q.ask(_vm, true);
}

bool VirtioVsock::receive(Chain& chain) {
    Virtqueue& q = queue(kReceive);
    Guard guard(q.mutex);
    bool any = false;
    while (_sockets.has_output() && q.pop(_vm, chain)) {
        const size_t n = _sockets.output(chain);
        if (n) q.push(_vm, chain, n), any = true;
        else {
            q.unpop(1);
            break;
        }
    }
    if (any) interrupt(kReceive);
    return q.ask(_vm, true) && _sockets.has_output();
}

void VirtioVsock::work() {
    Chain chain;
    usr::Vec<pollfd> fds;
    for (;;) {
        _waker.clear();
        fds.clear();
        fds.push({_waker.fd(), POLLIN, 0});
        bool more = false;
        uint32_t seen = 0;
        {
            Guard guard(_sockets_mutex);
            seen = _resets;
            if (running()) {
                more = transmit(chain);
                more |= receive(chain);
                _sockets.add_fds(fds);
            }
        }
        const bool polled = fds.size() > 1;
        poll(fds.data(), static_cast<nfds_t>(fds.size()), more ? 0 : -1);
        Guard guard(_sockets_mutex);
        if (polled && running() && seen == _resets) _sockets.service(fds.data() + 1);
    }
}

} // namespace vrtl
