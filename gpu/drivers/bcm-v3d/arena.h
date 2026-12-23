// Broadcom V3D per-job memory: control lists, shader records and uniforms, returned once the job passed
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/vec.h"
#include "drivers/bcm-v3d/cl.h"
#include "drivers/bcm-v3d/job.h"

namespace fb::v3d {

class Arena {
public:
    static constexpr uint32_t kChunk = 256u * 1024u;
    // Zeroed is not promised: callers write what they use
    bool alloc(Device& d, uint32_t bytes, uint32_t align, uint8_t*& cpu, uint32_t& gpu);
    // What is in use belongs to the job seq from now on
    void retire(uint64_t seq);
    // Chunks of passed jobs come back; keeps at most `keep` spare ones
    void reclaim(Device& d, const Queue& q, uint32_t keep = 8);
    void release(Device& d);
    // CPU view of a GPU address in a chunk not yet given back, nullptr if none
    const uint8_t* cpu_of(uint32_t gpu, uint32_t* avail) const;

private:
    struct Held {
        Bo bo;
        uint64_t seq;
    };
    gpu::Vec<Bo> live_, spare_;
    gpu::Vec<Held> held_;
    uint32_t used_ = 0; // of live_.back()
};

// A control list in arena chunks; it branches to the next chunk when one is full
class ClStream {
public:
    static constexpr uint32_t kBranchBytes = 5;
    bool begin(Device& d, Arena& a, uint32_t ver);
    // Room for n bytes of packets in a row
    cl::Writer& w(uint32_t n = 64);
    uint32_t start() const { return start_; }
    uint32_t end() const { return w_.here(); }
    bool ok() const { return ok_ && w_.ok(); }

private:
    bool chunk(uint32_t n);
    Device* d_ = nullptr;
    Arena* a_ = nullptr;
    uint32_t ver_ = 0, start_ = 0;
    bool ok_ = false;
    cl::Writer w_;
};

} // namespace fb::v3d
