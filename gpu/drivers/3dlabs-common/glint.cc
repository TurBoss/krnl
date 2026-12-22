// 3Dlabs GLINT family: command DMA ring with Sync fences
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/3dlabs-common/glint.h"

namespace fb::glint {

namespace {

constexpr uint32_t kFifoBytes = 65536, kBlindPolls = 1u << 22, kSpinPolls = 64;

void pump(Ring& r) {
    if (r.started >= r.queued || !r.va || r32(r.mmio, kDmaCount)) return;
    const auto s = static_cast<uint32_t>((r.started + 1) % r.slots);
    r.start(r, s, r.len[s]);
    ++r.started;
}

// Without DMA memory the words go to the registers of their tags
void fifo_send(Ring& r) {
    const uint32_t* p = r.fifo.data();
    const uint32_t n = r.tail / 4;
    uint32_t room = 0;
    auto out = [&](uint32_t tag, uint32_t v) {
        for (uint32_t spin = 0; !room && spin < kBlindPolls; ++spin) room = r32(r.mmio, kInFifoSpace);
        if (room) --room;
        w32(r.mmio, tag_reg(tag), v);
    };
    for (uint32_t i = 0; i < n;) {
        const uint32_t c = abi::le32_to_cpu(p[i++]), tag = cmd_tag(c);
        if (cmd_mode(c) == 2) {
            for (uint32_t m = cmd_count(c), k = 0; m && i < n; m >>= 1, ++k)
                if (m & 1) out((tag & ~15u) | k, abi::le32_to_cpu(p[i++]));
            continue;
        }
        const uint32_t count = cmd_count(c) + 1, step = cmd_mode(c) == 1;
        for (uint32_t k = 0; k < count && i < n; ++k) out(tag + k * step, abi::le32_to_cpu(p[i++]));
    }
}

void reset_engine(Ring& r) {
    const uint64_t hung = r.done + 1;
    const bool ok = r.reset && r.reset(r);
    ring_forget(r);
    ++r.resets;
    if (!ok) r.lost = true;
    if (r.on_reset) r.on_reset(r, ok, hung);
}

} // namespace

bool ring_init(Ring& r, uint8_t* va, uint32_t pa, uint32_t slot_bytes, uint32_t slots) {
    r.va = slots ? va : nullptr, r.pa = pa, r.slot_bytes = slot_bytes, r.slots = slots;
    r.tail = 0, r.queued = r.started = r.done = 0, r.lost = false, r.sync_data = false;
    if (slots) return r.len.resize(slots);
    return r.fifo.resize(kFifoBytes / 4);
}

bool ring_room(Ring& r, uint32_t n) {
    if (r.lost) return false;
    const uint32_t need = (n + kTrailerWords) * 4, cap = r.va ? r.slot_bytes : kFifoBytes;
    if (r.tail + need > cap) ring_kick(r);
    // the slot filled next held the batch `slots` before
    if (!r.tail && r.va && r.queued + 1 > r.slots && !ring_wait(r, r.queued + 1 - r.slots)) return !r.lost;
    return !r.lost;
}

void ring_words(Ring& r, const uint32_t* v, uint32_t n) {
    uint32_t* p = ring_at(r);
    for (uint32_t i = 0; i < n; ++i) p[i] = abi::cpu_to_le32(v[i]);
    r.tail += n * 4;
}

uint64_t ring_kick(Ring& r) {
    if (!r.tail || r.lost) return r.queued;
    r.trailer(r, r.queued + 1);
    if (!r.va) {
        fifo_send(r);
        r.tail = 0;
        r.started = ++r.queued;
        return r.queued;
    }
    r.len[static_cast<uint32_t>((r.queued + 1) % r.slots)] = r.tail;
    mb();
    ++r.queued, r.tail = 0;
    pump(r);
    return r.queued;
}

bool ring_poll(Ring& r, uint64_t seq) {
    if (r.done >= seq || r.lost) return true;
    r.read_output(r, true);
    pump(r);
    return r.done >= seq;
}

bool ring_wait(Ring& r, uint64_t seq) {
    if (seq > r.queued) seq = r.queued;
    for (uint32_t i = 0; i < kSpinPolls; ++i)
        if (ring_poll(r, seq)) return !r.lost;
    if (!r.io) {
        for (uint32_t i = 0; i < kBlindPolls; ++i)
            if (ring_poll(r, seq)) return !r.lost;
        return reset_engine(r), false;
    }
    uint64_t since = usr::clock_us(*r.io), seen_done = r.done, seen_started = r.started;
    uint32_t seen_count = r32(r.mmio, kDmaCount);
    for (uint32_t iter = 0;; ++iter) {
        if (ring_poll(r, seq)) return !r.lost;
        if (r.irq_claimed) {
            (void)usr::ring_call(*r.io, usr::make_sqe(abi::OpCode::kIrqWait, r.irq, 0, 0, 20u, 134));
            if (r.irq_ack) r.irq_ack(r);
            else w32(r.mmio, kIntFlags, r.irq_mask);
        } else if (iter > 256) {
            usr::sleep_ms(*r.io, 1);
        }
        const uint64_t now = usr::clock_us(*r.io);
        const uint32_t count = r32(r.mmio, kDmaCount);
        if (r.done != seen_done || r.started != seen_started || count != seen_count) {
            since = now, seen_done = r.done, seen_started = r.started, seen_count = count;
        } else if (now - since > kStallUs) {
            return reset_engine(r), false;
        }
    }
}

void ring_forget(Ring& r) {
    r.tail = 0, r.started = r.done = r.queued, r.sync_data = false;
}

void pm_trailer(Ring& r, uint64_t seq) {
    ring_reg(r, kFilterMode, kFilterSyncTagData);
    ring_reg(r, kSync, (static_cast<uint32_t>(seq) & ~kSyncInterrupt) | (r.irq_claimed ? kSyncInterrupt : 0u));
}

void pm_read_output(Ring& r, bool count) {
    // bounded, a removed card reads all ones
    for (uint32_t reads = 0, words; reads < 1024 && (words = r32(r.mmio, kOutFifoWords));) {
        for (; words && reads < 1024; --words, ++reads) {
            const uint32_t v = r32(r.mmio, kOutputFifo);
            if (r.sync_data) {
                r.sync_data = false;
                const uint32_t diff = (static_cast<uint32_t>(r.started) - v) & ~kSyncInterrupt;
                if (count && diff <= r.started && r.started - diff > r.done) r.done = r.started - diff;
            } else if (v == kSync) {
                r.sync_data = true;
            }
        }
    }
}

void pm_start(Ring& r, uint32_t s, uint32_t bytes) {
    w32(r.mmio, kDmaAddress, r.pa + s * r.slot_bytes);
    w32(r.mmio, kDmaCount, bytes / 4);
}

} // namespace fb::glint
