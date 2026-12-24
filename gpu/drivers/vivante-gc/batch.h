// Vivante GC command batches: chunks of contiguous memory the FE reads, reused once their submit has passed
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/vivante-gc/device.h"

namespace fb::viv {

struct Chunk {
    Dma mem;
    uint32_t gpu = 0;
    uint64_t seq = 0; // the submit that reads it, 0: free
};

struct Batch {
    static constexpr uint32_t kChunkBytes = 64 * 1024;
    gpu::Vec<Chunk> chunks;
    uint32_t cur = ~0u; // chunk of the open batch
    Cmds cmds;

    bool open() const { return cur != ~0u; }
};

// Commands of the open batch, opened on first use; nullptr when no memory is left
Cmds* batch_cmds(Device& d, Batch& b);
// Submits the open batch; returns its submit, the last one when nothing was open, 0 when it was lost
uint64_t batch_flush(Device& d, Batch& b);

} // namespace fb::viv
