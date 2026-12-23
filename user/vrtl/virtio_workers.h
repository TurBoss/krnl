// vrtl: VirtIO devices whose threads carry out several requests at once, of any queue
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "virtio.h"

namespace vrtl {

class VirtioWorkers : public VirtioDevice {
protected:
    static constexpr uint32_t kThreads = 4;

    using VirtioDevice::VirtioDevice;

    // Carries out a request and returns how many bytes it wrote.
    virtual size_t request(uint32_t queue, Chain& chain) = 0;
    void reset() override;

private:
    void start() override;
    void notify(uint32_t /*queue*/) override { _work.signal(1); }
    void work();
    bool take(uint32_t queue, Chain& chain);
    void finish(uint32_t queue, const Chain& chain, size_t written);

    Thread _threads[kThreads];
    Event _work;
    uint32_t _idle = 0, _busy = 0; // threads, requests
};

} // namespace vrtl
