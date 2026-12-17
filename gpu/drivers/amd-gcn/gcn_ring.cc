// AMD GCN ring state: the ring given up after a timeout (hw_lost, queued work lost) and taken up again
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/ring_client.h"
#include "drivers/amd-gcn/gcn_internal.h"

namespace fb::gcn {

namespace {
uint32_t ring_rd(const GcnDev* d, uintptr_t reg) { return mmio_r32(d->mmio, reg); }
} // namespace

void gcn_ring_up(GcnDev* d) {
    d->fence_wptr = d->ring_wptr;
    d->ring_ready = true;
    d->base.hw_lost = false;
    d->pipeline_inited = false;
    d->gs_rings_dirty = d->tess_rings_dirty = true; // a reset loses the ring registers
    gcn_invalidate_cache(d);
}

// "lost=<where>,grbm:..,g2:..,cp:..,sh:..,rptr:..,wptr:..,pkt:..,done:..,wait:.." of the last ring timeout
size_t gcn_lost_str(const GcnDev* d, char* buf, size_t p) {
    auto hex = [&](const char* k, uint32_t v) {
        p = usr::append_str(buf, p, k);
        for (int sh = 28; sh >= 0; sh -= 4) {
            const uint32_t nib = (v >> sh) & 0xFu;
            buf[p++] = static_cast<char>(nib < 10u ? ('0' + nib) : ('a' + nib - 10u));
        }
    };
    const auto& l = d->lost;
    p = usr::append_str(buf, p, "lost=");
    buf[p++] = l.where;
    hex(",grbm:", l.grbm), hex(",g2:", l.grbm2), hex(",cp:", l.cp_stat), hex(",sh:", l.sh);
    p = usr::append_str(buf, p, ",rptr:"), p = usr::append_uint(buf, p, l.rptr);
    p = usr::append_str(buf, p, ",wptr:"), p = usr::append_uint(buf, p, l.wptr);
    hex(",pkt:", l.pkt);
    p = usr::append_str(buf, p, ",done:"), p = usr::append_uint(buf, p, l.done);
    p = usr::append_str(buf, p, ",wait:"), p = usr::append_uint(buf, p, l.wait);
    p = usr::append_str(buf, p, ",ops:");
    for (uint32_t i = 0; i < sizeof(l.ops); ++i)
        if (const char c = l.ops[(l.nops + i) % sizeof(l.ops)]) buf[p++] = c;
    return p;
}

void gcn_ring_disable(GcnDev* d, char where) {
    auto& l = d->lost;
    l.grbm = ring_rd(d, kRegGrbmStatus), l.grbm2 = ring_rd(d, 0x8014u), l.cp_stat = ring_rd(d, kRegCpStat), l.sh = ring_rd(d, 0x9B7Cu);
    l.rptr = ring_rd(d, kRegCpRb0Rptr) & kRingMaskDw, l.wptr = d->ring_wptr, l.where = where, l.wait = d->fence_seq;
    for (uint32_t i = 0; i < sizeof(l.ops); ++i) l.ops[i] = d->ops[i];
    for (uint32_t i = 0; i < sizeof(l.draw); ++i) l.draw[i] = d->dbg_last[i];
    for (uint32_t i = 0; i < 24u; ++i) l.tex[i] = d->dbg_tex[i];
    d->lost_fs.clear();
    for (size_t i = 0; i < d->dbg_fs.size(); ++i) (void)d->lost_fs.push(d->dbg_fs[i]);
    l.nops = d->nops;
    l.pkt = abi::le32_to_cpu(reinterpret_cast<volatile uint32_t*>(d->ring_va)[l.rptr]);
    l.done = d->wb_va ? abi::le32_to_cpu(reinterpret_cast<volatile uint32_t*>(d->wb_va)[kWbFenceIdx]) : 0u;
    if (d->ring) {
        char msg[192]{};
        const size_t p = gcn_lost_str(d, msg, 0);
        msg[p] = '\n';
        gcn_log_cons(*d->ring, msg, p + 1u);
    }
    ++d->reset_count;
    d->ring_ready = false;
    d->base.hw_lost = true;
    d->base.hw_2d_accel = false;
    d->base.hw_3d_accel = false;
    d->base.hw_warp1    = false;
    // The ring stays down: everything queued is lost and its fences count as reached
    auto* wb = reinterpret_cast<volatile uint32_t*>(d->wb_va);
    if (!wb) return;
    gcn_hdp_flush(d);
    const uint32_t hung = abi::le32_to_cpu(wb[kWbFenceIdx]) + 1u;
    if (d->ring_wptr != d->fence_wptr) ++d->fence_seq, d->fence_wptr = d->ring_wptr;
    wb[kWbFenceIdx] = abi::cpu_to_le32(d->fence_seq);
    wb[kWbDrawIdx] = abi::cpu_to_le32(d->draw_fence);
    d->busy.clear(), d->untracked = true;
    if (d->base.gpu_reset) d->base.gpu_reset(&d->base, {false, true, 0u, hung, d->fence_seq});
}

} // namespace fb::gcn
