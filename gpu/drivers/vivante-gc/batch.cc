// Vivante GC command batches: chunks of contiguous memory the FE reads, reused once their submit has passed
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/vivante-gc/batch.h"

namespace fb::viv {

Cmds* batch_cmds(Device& d, Batch& b) {
    if (b.open()) return &b.cmds;
    progress(d);
    uint32_t pick = ~0u;
    for (uint32_t i = 0; i < b.chunks.size() && pick == ~0u; ++i)
        if (passed(d, b.chunks[i].seq)) pick = i;
    if (pick == ~0u) {
        Chunk c;
        if (!dma_alloc(*d.ring, Batch::kChunkBytes, d.fe_limit(), c.mem) || !d.fe_addr(c.mem, c.gpu) || !b.chunks.push(c))
            return nullptr;
        pick = static_cast<uint32_t>(b.chunks.size() - 1);
    }
    Chunk& c = b.chunks[pick];
    // The last two words stay free for the LINK back to the ring
    b.cmds = Cmds(reinterpret_cast<uint32_t*>(c.mem.cpu), static_cast<uint32_t>(c.mem.bytes / 4) - 2, c.gpu);
    b.cur = pick;
    return &b.cmds;
}

uint64_t batch_flush(Device& d, Batch& b) {
    if (!b.open()) return d.next_seq - 1;
    Chunk& c = b.chunks[b.cur];
    b.cur = ~0u;
    if (b.cmds.full()) return 0;
    const uint64_t seq = submit(d, reinterpret_cast<uint32_t*>(c.mem.cpu), c.gpu, b.cmds.words() + 2);
    c.seq = seq ? seq : c.seq;
    return seq;
}

} // namespace fb::viv
