// vrtl: the VirtIO network card
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "net.h"
#include "virtio.h"

namespace vrtl {

// A network card on the Nat, both in one thread
class VirtioNet : public VirtioDevice, private Link {
public:
    explicit VirtioNet(Vm& vm);

private:
    enum { kReceive, kSend, kQueues };

    void start() override;
    void notify(uint32_t) override { _waker.wake(); }
    void activate() override { _waker.wake(); }
    void reset() override;
    const uint8_t* config(size_t& size) const override {
        size = sizeof(_config);
        return reinterpret_cast<const uint8_t*>(&_config);
    }
    size_t room() const override { return running() ? queue(kReceive).waiting(_vm) : 0; }
    void send(const uint8_t* head, size_t head_bytes, const uint8_t* data, size_t bytes) override;
    bool trusts_checksums() const override { return accepted(hw::kVirtioNetFGuestCsum); }

    void work();
    void transmit();

    hw::VirtioNetConfig _config{{0x52, 0x54, 0x00, 0x12, 0x34, 0x57}, hw::kVirtioNetLinkUp};
    Thread _thread;
    Waker _waker;
    Mutex _mutex; // for the Nat and all of the queues
    uint32_t _resets = 0;
    size_t _header = sizeof(hw::VirtioNetHdr);
    Chain _chain, _received;
    usr::Vec<uint8_t> _frame;
    Nat _nat{*this};
};

} // namespace vrtl
