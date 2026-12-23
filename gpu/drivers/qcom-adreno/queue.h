// Adreno 7xx command queue of gpu-srv: recorded packets, scratch memory and fence tokens
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

#include "common/vec.h"
#include "drivers/qcom-adreno/gpu.h"
#include "drivers/qcom-adreno/pm4.h"

namespace fb::adreno {

// Packets are recorded into words and copied into GPU memory at flush. Scratch memory (IBs, staging data,
// descriptors) comes from global chunks that are reused once the last submission using them has passed.
class Queue {
public:
    static constexpr uint64_t kChunkBytes = 1u << 20;

    Queue() = default;
    Queue(const Queue&) = delete;
    Queue& operator=(const Queue&) = delete;
    ~Queue() { release(); }

    bool init(Gpu& g, const Context& c, bool coherent);
    // The GPU must be idle
    void release();

    pm4::Writer& cmd() { return w_; }
    // The recorded words, for emitters that append to an IB vector
    usr::Vec<uint32_t>& words() { return words_; }
    bool empty() const { return words_.size() == 0; }
    // Drops what was recorded after mark(), for operations that fail halfway
    size_t mark() const { return words_.size(); }
    void rollback(size_t m) {
        if (m < words_.size()) (void)words_.resize(m);
        w_.ok = true;
    }
    // Packets every submission starts with (static registers)
    usr::Vec<uint32_t>& prologue() { return prologue_; }
    // Submits the recorded packets; true when there were none
    bool flush();
    // Token of the work submitted so far (flushing first), 0 when there is none; tokens grow monotonically
    uint64_t fence();
    bool passed(uint64_t token) const;
    // Waits for all submitted work; false on a timeout
    bool wait_idle(uint32_t timeout_us);

    // GPU and CPU address of scratch memory for the packets recorded before the next flush
    bool scratch(uint64_t bytes, uint32_t align, uint64_t& iova, uint8_t*& cpu);
    uint32_t chunks() const { return static_cast<uint32_t>(chunks_.size()); }

private:
    struct Chunk {
        GpuBuf buf;
        uint64_t used = 0;
        uint64_t token = 0; // submission that last uses it
    };
    uint64_t retired() const;

    Gpu* gpu_ = nullptr;
    const Context* ctx_ = nullptr;
    uint32_t flags_ = 0;
    usr::Vec<Chunk> chunks_;
    size_t cur_ = 0; // chunk scratch comes from, chunks_.size() for none
    usr::Vec<uint32_t> words_, prologue_;
    pm4::Writer w_{words_};
    uint64_t last_ = 0;     // token of the last submission
    uint32_t last_seq_ = 0; // its seqno
};

} // namespace fb::adreno
