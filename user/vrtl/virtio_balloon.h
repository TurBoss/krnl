// vrtl: takes memory that the guest does not use back for the host
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "virtio_workers.h"

namespace vrtl {

// The guest reports its free memory, and gives up more of it, such as file caches, while the host has little.
class VirtioBalloon : public VirtioWorkers {
public:
    ~VirtioBalloon() override;
    static VirtioBalloon* open(Vm& vm); // or prints why it cannot

private:
    explicit VirtioBalloon(Vm& vm);

    enum : uint32_t { kInflate, kDeflate, kReport, kQueues };

    size_t request(uint32_t queue, Chain& chain) override;
    void reset() override;
    const uint8_t* config(size_t& size) const override { return size = sizeof(_config), reinterpret_cast<const uint8_t*>(&_config); }
    void config_write(uint32_t at, uint32_t size, uint32_t v) override;
    void inflate(const Chain& chain);
    void watch(); // the memory of the host

    abi::IoRing _ring; // of the thread that takes requests
    usr::Vec<uint32_t> _frames;
    hw::VirtioBalloonConfig _config{};
    Thread _watcher;
    uint32_t _ending = 0;
};

} // namespace vrtl
