// vrtl: the VirtIO sound card. Each of its streams is one of the host
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "sound_out.h"
#include "virtio.h"

#include <deque>
#include <memory>

namespace vrtl {

// It plays only. A single thread takes the requests and the samples.
class VirtioSound : public VirtioDevice {
public:
    explicit VirtioSound(Vm& vm);

private:
    static constexpr uint32_t kStreams = 4;

    // Samples of the guest, given back once the host has played them
    struct Buffer {
        std::unique_ptr<Chain> chain;
        size_t copied = 0;   // of its samples
        uint64_t end = 0;    // position of the stream behind them, once all are copied
        bool done = false;
    };
    struct Stream {
        abi::PcmParams params{};
        usr::PcmStream out{};
        std::deque<Buffer> buffers{};
        uint64_t written = 0;
        bool started = false;
    };

    void start() override { (void)_thread.start<VirtioSound, &VirtioSound::work>(*this); }
    void notify(uint32_t /*queue*/) override { _work.signal(); }
    void reset() override;
    const uint8_t* config(size_t& size) const override { return size = sizeof(_config), reinterpret_cast<const uint8_t*>(&_config); }

    void work();
    bool take(uint32_t queue, Chain& chain);
    void give(uint32_t queue, const Chain& chain, size_t written);
    uint32_t request(const Chain& chain, Chain& answer, size_t& written);
    uint32_t set_params(const hw::VirtioSoundPcmParams& p, Stream& s);
    void queue_samples(std::unique_ptr<Chain> chain, uint32_t limit);
    void play(Stream& s);
    void finish(const Buffer& b, uint32_t status, uint32_t latency);
    void release(Stream& s);

    hw::VirtioSoundConfig _config{0, kStreams, 0};
    abi::IoRing _ring; // of the thread
    Thread _thread;
    Event _work;
    Mutex _mutex; // while the thread works
    Stream _streams[kStreams];
};

} // namespace vrtl
