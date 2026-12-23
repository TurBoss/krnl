// NVIDIA Tegra20/30 GPU device memory and command streams
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/nvidia-tegra/device.h"

namespace fb::tegra {

bool bo_alloc(Device& d, uint32_t bytes, Bo& out, uint32_t align) {
    const uint32_t size = (bytes + kPage - 1u) & ~(kPage - 1u);
    if (!size || size < bytes || !d.pages.alloc) return false;
    gpu::Vec<uint64_t> bus;
    if (!bus.resize(size / kPage)) return false;
    uint8_t* cpu = nullptr;
    uint32_t handle = 0;
    if (!d.pages.alloc(d.pages.ctx, size, cpu, bus.data(), handle)) return false;
    const uint64_t at = d.iova.alloc(size, align < kPage ? kPage : align);
    if (!at || !d.mmu.map(static_cast<uint32_t>(at), bus.data(), size / kPage)) {
        if (at) d.iova.release(at, size);
        d.pages.release(d.pages.ctx, handle);
        return false;
    }
    out = {cpu, static_cast<uint32_t>(at), size, handle};
    return true;
}

void bo_free(Device& d, Bo& bo) {
    if (!bo.valid()) return;
    d.mmu.unmap(bo.iova, bo.bytes);
    d.iova.release(bo.iova, bo.bytes);
    d.pages.release(d.pages.ctx, bo.handle);
    bo = {};
}

bool device_init(Device& d, uint32_t pb_bytes) {
    if (!d.iova.init(d.mmu.base(), d.mmu.size())) return false;
    // Push buffers: slots plus the RESTART word
    if (!bo_alloc(d, pb_bytes + 4u, d.pb2d) || !bo_alloc(d, pb_bytes + 4u, d.pb3d)) return false;
    return channel_init(d.gr2d, d.host, kChannel2d, reinterpret_cast<uint32_t*>(d.pb2d.cpu), d.pb2d.iova, pb_bytes,
                        kSyncpt2d) &&
           channel_init(d.gr3d, d.host, kChannel3d, reinterpret_cast<uint32_t*>(d.pb3d.cpu), d.pb3d.iova, pb_bytes,
                        kSyncpt3d);
}

void device_fini(Device& d) {
    channel_stop(d.gr2d);
    channel_stop(d.gr3d);
    for (size_t i = 0; i < d.chunks.size(); ++i) bo_free(d, d.chunks[i].bo);
    d.chunks.reset();
    bo_free(d, d.pb2d);
    bo_free(d, d.pb3d);
    d.iova.reset();
}

bool stream_begin(Device& d, Stream& s, uint32_t words) {
    const uint32_t need = (words + 2u) * 4u;
    Device::Chunk* pick = nullptr;
    for (size_t i = 0; i < d.chunks.size() && !pick; ++i) {
        Device::Chunk& c = d.chunks[i];
        if (c.busy || c.bo.bytes < need) continue;
        if (!c.ch || syncpt_passed(syncpt_read(d.host, c.ch->syncpt), c.fence)) pick = &c;
    }
    if (!pick) {
        Device::Chunk c;
        if (!bo_alloc(d, need > d.chunk_bytes ? need : d.chunk_bytes, c.bo) || !d.chunks.push(c)) {
            bo_free(d, c.bo);
            return false;
        }
        pick = &d.chunks[d.chunks.size() - 1];
    }
    pick->busy = true;
    s = Stream{reinterpret_cast<uint32_t*>(pick->bo.cpu), pick->bo.iova, pick->bo.bytes / 4u - 2u, 0, 0,
               static_cast<uint32_t>(pick - d.chunks.data()), false};
    return true;
}

bool stream_submit(Device& d, Channel& ch, uint32_t cls, Stream& s, uint32_t& fence) {
    if (s.chunk >= d.chunks.size() || !s.cpu) return false;
    Device::Chunk& c = d.chunks[s.chunk];
    c.busy = false;
    s.cap += 2u;
    s.push(op::nonincr(kIncrSyncpt, 1));
    s.push(incr_syncpt(kCondOpDone, ch.syncpt));
    ++s.incrs;
    const bool ok = !s.overflow && channel_submit(ch, cls, s.iova, s.n, s.incrs, fence);
    if (ok) c.ch = &ch, c.fence = fence;
    s = Stream{};
    return ok;
}

bool wait_fence(Device& d, const Channel& ch, uint32_t fence, uint32_t timeout_us) {
    return syncpt_wait(d.host, ch.syncpt, fence, timeout_us);
}

} // namespace fb::tegra
