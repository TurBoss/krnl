// VIA Chrome9 HD (VX900): PCIe GART, Command Ring, FE33 fences, and 2D hardware acceleration
// Ported from René Rebe's Linux DRM Chrome9 driver (chrome9_engine.c).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/via-chrome9/chrome9_internal.h"

namespace fb::chrome9 {

namespace {

inline uintptr_t align_up(uintptr_t v, uintptr_t a) {
    return (v + a - 1u) & ~(a - 1u);
}

bool gart_wait_idle(const Chrome9Dev& d) {
    if (d.sim_mode) return true;
    w8(d.mmio, kRegVgaSeqI, 0x6Fu);
    for (uint32_t i = 0; i < 100000u; ++i) {
        if ((r8(d.mmio, kRegVgaSeqD) & 0x80u) == 0u) return true;
    }
    return false;
}

bool gart_flush(const Chrome9Dev& d) {
    if (d.sim_mode) return true;
    w8(d.mmio, kRegVgaSeqI, 0x6Fu);
    const uint8_t req = static_cast<uint8_t>((r8(d.mmio, kRegVgaSeqD) & 0x7Fu) | 0x80u);
    w8(d.mmio, kRegVgaSeqD, req);
    for (uint32_t i = 0; i < 10u; ++i) {
        if ((r8(d.mmio, kRegVgaSeqD) & 0x80u) == 0u) return true;
        w8(d.mmio, kRegVgaSeqD, req);
    }
    for (uint32_t i = 0; i < 600000u; ++i) {
        if ((r8(d.mmio, kRegVgaSeqD) & 0x80u) == 0u) return true;
        if ((i % 10000u) == 9999u) w8(d.mmio, kRegVgaSeqD, req);
    }
    return false;
}

bool gart_bind_ring(Chrome9Dev& d) {
    const uint8_t saved_idx = r8(d.mmio, kRegVgaSeqI);
    const uint8_t saved_6c  = seq_r(d.mmio, 0x6Cu);
    const uint8_t saved_7b  = seq_r(d.mmio, 0x7Bu);
    if (!gart_wait_idle(d)) {
        w8(d.mmio, kRegVgaSeqI, saved_idx);
        return false;
    }

    seq_w(d.mmio, 0x6Cu, static_cast<uint8_t>(saved_6c & ~0x80u));
    seq_w(d.mmio, 0x6Au, static_cast<uint8_t>((d.gart_vram >> 12) & 0xFFu));
    seq_w(d.mmio, 0x6Bu, static_cast<uint8_t>((d.gart_vram >> 20) & 0xFFu));
    const uint8_t prog_6c = static_cast<uint8_t>((saved_6c & ~0x81u) | ((d.gart_vram >> 28) & 1u));
    seq_w(d.mmio, 0x6Cu, prog_6c);
    seq_w(d.mmio, 0x7Bu, static_cast<uint8_t>((saved_7b & 0xF0u) | 4u)); // 64 KiB GART (16384 entries)

    auto* gart = reinterpret_cast<volatile uint32_t*>(d.vram + d.gart_vram);
    const uint32_t scratch_pte = (d.scratch_pa >> 12) & 0x3FFFFFFFu;
    for (uint32_t i = 0; i < kGartEntries; ++i) {
        gart[i] = abi::cpu_to_le32(scratch_pte);
    }
    for (uint32_t i = 0; i < kRingPages; ++i) {
        const uint32_t pte = ((d.ring_pa + i * kPageBytes) >> 12) & 0x3FFFFFFFu;
        gart[i] = abi::cpu_to_le32(pte);
    }
    (void)gart[kRingPages - 1u];
    io_barrier();

    const bool ok = gart_flush(d);
    seq_w(d.mmio, 0x6Cu, static_cast<uint8_t>(prog_6c | 0x80u));
    w8(d.mmio, kRegVgaSeqI, saved_idx);
    return ok;
}

void fill_ring_dummy(Chrome9Dev& d) {
    for (uint32_t i = 0; i < kRingBytes / 4u; i += 2u) {
        d.ring_cpu[i]     = 0xCCCCCCC0u;
        d.ring_cpu[i + 1] = 0xDDD00000u;
    }
}

void install_stopped_ring(Chrome9Dev& d, uint32_t start, uint32_t end, uint32_t pause) {
    w32(d.mmio, kRegCrTransset, 0x00100000u);
    w32(d.mmio, kRegCrTranspace, 0x60000000u | (start & 0x00FFFFF3u));
    w32(d.mmio, kRegCrTranspace, 0x61000000u | (start >> 24));
    w32(d.mmio, kRegCrTranspace, 0x62000000u | (end & 0x00FFFFF0u));
    w32(d.mmio, kRegCrTranspace, 0x63000000u | (end >> 24));
    w32(d.mmio, kRegCrTranspace, 0x64000000u | (pause & 0x00FFFFF0u));
    w32(d.mmio, kRegCrTranspace, 0x65000000u | (pause >> 24));
    w32(d.mmio, kRegCrTranspace, 0x66FFFFF0u);
    w32(d.mmio, kRegCrTranspace, 0x670000FFu);
    io_barrier();
    w32(d.mmio, kRegCrTranspace, 0x680A0001u);
    (void)r32(d.mmio, kRegCrTranspace);
}

bool poll_cr_paused(const Chrome9Dev& d) {
    if (d.sim_mode) return true;
    for (uint32_t i = 0; i < 200000u; ++i) {
        if ((r32(d.mmio, kRegCrStatus) & (1u << 31)) != 0u &&
            (r32(d.mmio, kRegEngineStatus) & kEngineWorkMask) == 0u) {
            return true;
        }
    }
    return false;
}

bool install_prime_ring(Chrome9Dev& d) {
    if (!d.sim_mode) {
        for (uint32_t i = 0; i < 200000u; ++i) {
            if ((r32(d.mmio, kRegCrStatus) & (1u << 31)) == 0u) break;
        }
    }
    fill_ring_dummy(d);
    d.ring_cpu[0] = 0xFE020420u;
    d.ring_cpu[1] = 0x0000041Cu;
    d.ring_cpu[2] = 0x00300000u;
    d.ring_cpu[3] = 0xCC000000u;
    d.ring_cpu[0x80u / 4u + 0u] = 0xFE020420u;
    d.ring_cpu[0x80u / 4u + 1u] = 0x0000041Cu;
    d.ring_cpu[0x80u / 4u + 2u] = 0x00300000u;
    d.ring_cpu[0x80u / 4u + 3u] = 0xCC000000u;
    io_barrier();

    install_stopped_ring(d, 1u, kRingBytes, kPrimePause);
    if (!poll_cr_paused(d)) return false;

    d.active_pause = kPrimePause;
    d.active_stop  = kPrimeStop;
    d.append       = static_cast<uint32_t>(align_up(kPrimeStop + kCrReadAhead, 128u));
    return true;
}

bool stop_active_ring(Chrome9Dev& d) {
    if (!poll_cr_paused(d)) return false;
    const uint32_t addr = d.active_stop;
    io_barrier();
    w32(d.mmio, kRegCrTransset, 0x00100000u);
    w32(d.mmio, kRegCrTranspace, 0x64000000u | (addr & 0x00FFFFF0u));
    w32(d.mmio, kRegCrTranspace, 0x65000200u | (addr >> 24));
    (void)r32(d.mmio, kRegCrTranspace);

    if (!d.sim_mode) {
        for (uint32_t i = 0; i < 200000u; ++i) {
            if ((r32(d.mmio, kRegEngineStatus) & kEngineWaitMask) == 0u) return true;
        }
        return false;
    }
    return true;
}

bool finish_staging(uint32_t* base, uint32_t* p, uint32_t cap_bytes,
                    uint32_t& out_pause, uint32_t& out_stop) {
    const size_t used = static_cast<size_t>(p - base) * 4u;
    if (used > cap_bytes - kCrReadAhead) return false;

    do {
        *p++ = 0xCCCCCCC0u;
        *p++ = 0xDDD00000u;
    } while ((reinterpret_cast<uintptr_t>(p) & 127u) != 0u);
    out_pause = static_cast<uint32_t>(reinterpret_cast<uint8_t*>(p) - reinterpret_cast<uint8_t*>(base)) - 16u;

    *p++ = 0xFE020420u;
    *p++ = 0x0000041Cu;
    *p++ = 0x00300000u;
    *p++ = 0xCC000000u;
    do {
        *p++ = 0xCCCCCCC0u;
        *p++ = 0xDDD00000u;
    } while ((reinterpret_cast<uintptr_t>(p) & 127u) != 0u);
    out_stop = static_cast<uint32_t>(reinterpret_cast<uint8_t*>(p) - reinterpret_cast<uint8_t*>(base)) - 16u;
    if (out_stop <= out_pause || out_stop - out_pause < 0x20u || out_stop > cap_bytes - kCrReadAhead) {
        return false;
    }

    uint32_t* end = base + (out_stop + 16u + kCrReadAhead) / 4u;
    uint32_t* cap_end = base + cap_bytes / 4u;
    if (end > cap_end) end = cap_end;
    while (p < end) {
        *p++ = 0xCCCCCCC0u;
        *p++ = 0xDDD00000u;
    }
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// Packet emitters (chrome9_engine.c)
// ---------------------------------------------------------------------------
void emit_h0(uint32_t*& p, const uint32_t* pairs, uint32_t count) {
    while ((reinterpret_cast<uintptr_t>(p) & 15u) != 0u) *p++ = 0xCC000000u;
    *p++ = 0xFE000000u;
    *p++ = count;
    *p++ = 0u;
    *p++ = 0xCC000000u;
    for (uint32_t i = 0; i < count * 2u; ++i) *p++ = pairs[i];
}

void emit_h2(uint32_t*& p, uint32_t transspace, uint32_t transset, uint32_t paratype,
             const uint32_t* payload, uint32_t count) {
    while ((reinterpret_cast<uintptr_t>(p) & 15u) != 0u) *p++ = 0xCC000000u;
    *p++ = 0xFE020000u | transspace;
    *p++ = transset;
    *p++ = paratype;
    *p++ = 0xCC000000u;
    for (uint32_t i = 0; i < count; ++i) *p++ = payload[i];
}

void emit_h3(uint32_t*& p, uint32_t paratype, const uint32_t* payload, uint32_t count) {
    while ((reinterpret_cast<uintptr_t>(p) & 15u) != 0u) *p++ = 0xCC000000u;
    *p++ = 0xFE03043Cu;
    *p++ = count;
    *p++ = paratype;
    *p++ = 0xCC000000u;
    for (uint32_t i = 0; i < count; ++i) *p++ = payload[i];
}

bool emit_fe33(Chrome9Dev& d, uint32_t*& p, uint32_t& out_id) {
    if (!d.fence_cpu) {
        out_id = 0u;
        return true;
    }
    const uint32_t id = ++d.fence_seq;
    const uint32_t slot_idx = id % kFe33Slots;
    const uint32_t slot_pa  = d.fence_pa + slot_idx * kFe33SlotBytes;
    volatile uint32_t* slot = d.fence_cpu + slot_idx * 4u;
    slot[0] = ~id;
    slot[1] = 0x5AFE3301u;
    slot[2] = 0x5AFE3302u;
    slot[3] = 0x5AFE3303u;
    io_barrier();

    while ((reinterpret_cast<uintptr_t>(p) & 15u) != 0u) *p++ = 0xCC000000u;
    *p++ = kFe33SystemWrite | (d.irq_claimed ? kFe33Irq : 0u);
    *p++ = kFe33Wait3d | ((id & 0xFFu) << 24);
    *p++ = (id >> 8) | ((slot_pa & 0x00000FF0u) << 20);
    *p++ = (slot_pa >> 12) & 0x000FFFFFu;
    out_id = id;
    return true;
}

void emit_occlusion_reset(uint32_t*& p) {
    constexpr uint32_t kReset[4] = {0x1C000000u, 0x1D000000u, 0xCCCCCCCCu, 0xCCCCCCCCu};
    emit_h2(p, 0x440u, 0x0000043Cu, 0x00010000u, kReset, 4u);
}

void emit_occlusion_snapshot(uint32_t*& p, uint32_t sl_addr) {
    // Drain 3D pipeline then fire PPC type 0x17 (HZOcclusionCNT) writeback to SL byte address.
    const uint32_t sync[2] = {kReg2dSync, 0x00800000u};
    const uint32_t ppc[4] = {
        0x01000017u,
        0x02000000u | (sl_addr & 0x00FFFFFFu),
        0x03000100u | (sl_addr >> 24),
        0xCCCCCCCCu,
    };
    emit_h0(p, sync, 1u);
    emit_h2(p, 0x440u, 0x0000043Cu, 0x00080000u, ppc, 4u);
}

void engine_reset_2d(Chrome9Dev& d) {
    const uint8_t saved_idx = r8(d.mmio, kRegVgaSeqI);
    const uint8_t sr4e = seq_r(d.mmio, 0x4Eu);
    seq_w(d.mmio, 0x4Eu, static_cast<uint8_t>((sr4e & ~0x0Cu) | 0x04u));
    if (!d.sim_mode) {
        for (uint32_t i = 0; i < 200u; ++i) (void)r32(d.mmio, kRegEngineStatus);
    }
    seq_w(d.mmio, 0x4Eu, sr4e);
    w8(d.mmio, kRegVgaSeqI, saved_idx);
}

bool submit_segment(Chrome9Dev& d, uint32_t* end_ptr, bool wait) {
    if (!d.ring_ready) return false;
    uint32_t seg_pause = 0, seg_stop = 0;
    if (!finish_staging(d.staging, end_ptr, sizeof(d.staging), seg_pause, seg_stop)) {
        return false;
    }

    const uint32_t copy_len = seg_stop + kCrReadAhead;
    if (copy_len > kRingBytes - kWrapAppend) return false;

    if (d.append > kRingBytes - copy_len) {
        if (!stop_active_ring(d) || !install_prime_ring(d)) return false;
    }

    const uint32_t at = d.append;
    __builtin_memcpy(reinterpret_cast<uint8_t*>(d.ring_cpu) + at, d.staging, copy_len);
    io_barrier();

    const uint32_t ring_pause = at + seg_pause;
    const uint32_t ring_stop  = at + seg_stop;
    w32(d.mmio, kRegCrTransset, 0x00100000u);
    w32(d.mmio, kRegCrTranspace, 0x64000000u | (ring_pause & 0x00FFFFF0u));
    w32(d.mmio, kRegCrTranspace, 0x65000000u | (ring_pause >> 24));
    (void)r32(d.mmio, kRegCrTranspace);

    d.active_pause = ring_pause;
    d.active_stop  = ring_stop;
    d.append       = static_cast<uint32_t>(align_up(ring_stop + kCrReadAhead, 128u));

    if (wait) return poll_cr_paused(d);
    return true;
}

bool engine_init(Chrome9Dev& d) {
    if (!d.ring_cpu || !d.ring_pa || !d.scratch_pa) return false;
    if (!gart_bind_ring(d)) return false;
    if (!install_prime_ring(d)) return false;
    if (d.irq_claimed) {
        // Clear any stale DP/CR interrupts and enable global CR fence IRQ gate.
        w32(d.mmio, kRegDpStatus, kDpStatusIrqAck);
        w32(d.mmio, kRegBaseUpdStatus, kIrqCrBit);
        rmw32(d.mmio, kRegDisplayStatus, kIrqGlobalGate, kIrqGlobalGate);
    }
    d.ring_ready = true;
    return true;
}

// ---------------------------------------------------------------------------
// 2D hardware acceleration (H0 packets through Command Ring)
// ---------------------------------------------------------------------------
bool hw_fill_area(FbDev* self, const Area& dst, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    Chrome9Dev* d = dev_of(self);
    if (!d->ring_ready || w == 0u || h == 0u) return true;
    if (bytes != 4u) return false;
    if ((dst.off & 15u) != 0u || (dst.pitch & 7u) != 0u || dst.off >= d->base.vram_bytes) return false;

    const uint32_t pre_sync[2]  = {kReg2dSync, 0x00C00000u};
    const uint32_t post_sync[2] = {kReg2dSync, 0x00400000u};
    const uint32_t clear_st[8]  = {
        0x30u, 0u, 0x34u, 0u, 0x38u, 0u, 0x48u, 0u,
    };
    const uint32_t fill[14] = {
        kReg2dMode,      0x00000300u, // 32bpp
        kReg2dDstBase,   static_cast<uint32_t>(dst.off >> 3),
        kReg2dPitch,     0x40000000u | ((dst.pitch >> 3) << 16),
        kReg2dDstPos,    (dst.y << 16) | dst.x,
        kReg2dDimension, ((h - 1u) << 16) | (w - 1u),
        kReg2dFgColor,   pixel,
        kReg2dCommand,   0xF0002001u, // PATCOPY solid fill
    };

    uint32_t* p = d->staging;
    emit_h0(p, pre_sync, 1u);
    emit_h0(p, clear_st, 4u);
    emit_h0(p, fill, 7u);
    emit_h0(p, post_sync, 1u);
    return submit_segment(*d, p, false);
}

bool hw_fill_rect(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                  uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    return hw_fill_area(self, Area{dst_vram_off, pitch_px * 4u, x, y}, w, h, 4u, rgb);
}

bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    Chrome9Dev* d = dev_of(self);
    if (!d->ring_ready || w == 0u || h == 0u) return true;
    if (bytes != 4u) return false;
    if ((dst.off & 15u) != 0u || (src.off & 15u) != 0u ||
        (dst.pitch & 7u) != 0u || (src.pitch & 7u) != 0u ||
        dst.off >= d->base.vram_bytes || src.off >= d->base.vram_bytes) {
        return false;
    }

    // Handle overlapping same-surface blits by selecting reverse X/Y scan direction.
    uint32_t cmd = 0xCC000001u; // SRCCOPY
    uint32_t sx = src.x, sy = src.y, dx = dst.x, dy = dst.y;
    if (dst.off == src.off && dst.pitch == src.pitch) {
        if (dy > sy && dy < sy + h) {
            cmd |= (1u << 14); // bottom-to-top
            sy += h - 1u;
            dy += h - 1u;
        }
        if (dx > sx && dx < sx + w) {
            cmd |= (1u << 15); // right-to-left
            sx += w - 1u;
            dx += w - 1u;
        }
    }

    const uint32_t pre_sync[2]  = {kReg2dSync, 0x00C00000u};
    const uint32_t post_sync[2] = {kReg2dSync, 0x00400000u};
    const uint32_t clear_st[8]  = {
        0x30u, 0u, 0x34u, 0u, 0x38u, 0u, 0x48u, 0u,
    };
    const uint32_t copy[16] = {
        kReg2dMode,      0x00000300u,
        kReg2dSrcBase,   static_cast<uint32_t>(src.off >> 3),
        kReg2dDstBase,   static_cast<uint32_t>(dst.off >> 3),
        kReg2dPitch,     0x40001000u | ((dst.pitch >> 3) << 16) | (src.pitch >> 3),
        kReg2dSrcPos,    (sy << 16) | sx,
        kReg2dDstPos,    (dy << 16) | dx,
        kReg2dDimension, ((h - 1u) << 16) | (w - 1u),
        kReg2dCommand,   cmd,
    };

    uint32_t* p = d->staging;
    emit_h0(p, pre_sync, 1u);
    emit_h0(p, clear_st, 4u);
    emit_h0(p, copy, 8u);
    emit_h0(p, post_sync, 1u);
    return submit_segment(*d, p, false);
}

bool hw_blit_2d(FbDev* self, uint32_t dst_vram_off, uint32_t src_vram_off, uint32_t pitch_px,
                uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    return hw_copy_area(self, Area{dst_vram_off, pitch_px * 4u, dx, dy},
                              Area{src_vram_off, pitch_px * 4u, sx, sy}, w, h, 4u);
}

bool hw_vram_clear(FbDev* self, uint64_t off, uint64_t bytes) {
    Chrome9Dev* d = dev_of(self);
    if (!d->ring_ready || bytes == 0u || (off & 15u) != 0u || (bytes & 3u) != 0u) return false;
    uint64_t cur = off;
    uint64_t rem = bytes;
    while (rem >= 4096u) {
        const uint32_t rows = (rem / 4096u > 1024u) ? 1024u : static_cast<uint32_t>(rem / 4096u);
        if (!hw_fill_area(self, Area{cur, 4096u, 0u, 0u}, 1024u, rows, 4u, 0u)) return false;
        cur += static_cast<uint64_t>(rows) * 4096u;
        rem -= static_cast<uint64_t>(rows) * 4096u;
    }
    if (rem > 0u) {
        const uint32_t px = static_cast<uint32_t>(rem / 4u);
        const uint32_t pitch = static_cast<uint32_t>((rem + 7u) & ~7ULL);
        if (!hw_fill_area(self, Area{cur, pitch, 0u, 0u}, px, 1u, 4u, 0u)) return false;
    }
    return true;
}

void hw_flush(FbDev* self) {
    Chrome9Dev* d = dev_of(self);
    (void)poll_cr_paused(*d);
}

void hw_wait_idle(FbDev* self) {
    Chrome9Dev* d = dev_of(self);
    (void)poll_cr_paused(*d);
}

uint64_t hw_fence(FbDev* self) {
    Chrome9Dev* d = dev_of(self);
    if (!d->ring_ready) return 0u;
    uint32_t* p = d->staging;
    uint32_t id = 0;
    if (!emit_fe33(*d, p, id)) return 0u;
    if (!submit_segment(*d, p, false)) return 0u;
    return id;
}

bool hw_fence_passed(FbDev* self, uint64_t seq) {
    Chrome9Dev* d = dev_of(self);
    if (seq == 0u || d->sim_mode) return true;
    if (seq <= d->fence_completed) return true;
    if (d->fence_cpu) {
        if (d->irq_claimed && (r32(d->mmio, kRegBaseUpdStatus) & kIrqCrBit) != 0u) {
            w32(d->mmio, kRegBaseUpdStatus, kIrqCrBit);
            w32(d->mmio, kRegDpStatus, kDpStatusIrqAck);
        }
        const uint32_t slot_idx = static_cast<uint32_t>(seq) % kFe33Slots;
        const uint32_t seen = d->fence_cpu[slot_idx * 4u];
        if (seen == static_cast<uint32_t>(seq)) {
            d->fence_completed = static_cast<uint32_t>(seq);
            return true;
        }
    }
    if ((r32(d->mmio, kRegCrStatus) & (1u << 31)) != 0u &&
        (r32(d->mmio, kRegEngineStatus) & kEngineWorkMask) == 0u) {
        d->fence_completed = d->fence_seq;
        return true;
    }
    return false;
}

} // namespace fb::chrome9
