// vrtl: the VirtIO disk, on an image or block device
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "virtio.h"

namespace vrtl {

// Its threads carry out several requests at once, of any queue.
class VirtioBlk : public VirtioDevice {
public:
    static constexpr uint32_t kThreads = 4, kMaxQueues = 64;

    VirtioBlk(Vm& vm, int fd, uint64_t bytes, bool read_only, bool discards, uint32_t queues);

    // Opens an image, or prints why it cannot.
    static VirtioBlk* open(Vm& vm, const char* path, bool read_only, uint32_t queues);

private:
    void start() override;
    void notify(uint32_t queue) override;
    void reset() override;
    const uint8_t* config(size_t& size) const override {
        size = sizeof(_config);
        return reinterpret_cast<const uint8_t*>(&_config);
    }
    void work();
    bool take(uint32_t queue, Chain& chain);
    void finish(uint32_t queue, Chain& chain);
    uint8_t request(Chain& chain, size_t& written);
    bool holds(uint64_t sector, size_t bytes) const { return sector <= _config.capacity && bytes / hw::kVirtioBlkSector <= _config.capacity - sector; }
    uint8_t clear(const Chain& chain, bool discard); // or write zeroes
    uint8_t transfer(const Chain& chain, bool in, uint64_t sector, size_t from, size_t n);

    int _fd;
    bool _read_only;
    hw::VirtioBlkConfig _config{};
    Thread _threads[kThreads];
    Event _work;
    uint32_t _idle = 0, _busy = 0; // threads, requests
};

} // namespace vrtl
