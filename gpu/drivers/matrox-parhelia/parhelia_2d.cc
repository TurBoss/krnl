// Matrox Parhelia: DMA command ring, engine init, writeback fences, and 2D acceleration
// Ported from René Rebe's Linux DRM & Mesa Parhelia drivers (parhelia_engine.c, p3d_cs.c, p3d_clear.c).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/matrox-parhelia/parhelia_internal.h"

namespace fb::parhelia {

namespace {

uint32_t fmt_for_bytes(uint32_t bytes) {
    return bytes == 2u ? kFmtRgb565 : kFmtArgb8888;
}

uint32_t* reserve_packet(ParheliaDev& d, size_t n_dwords) {
    if (!d.engine_ok || d.hung || !d.primary_cpu || !d.sec_cpu) return nullptr;
    if (d.sec_len + n_dwords > kSecBytes / 4u || d.primary_len + 5u > kRingBytes / 4u) {
        if (!cs_submit(d, true) || !cs_begin(d)) return nullptr;
        if (d.sec_len + n_dwords > kSecBytes / 4u || d.primary_len + 5u > kRingBytes / 4u) return nullptr;
    }
    const uint32_t sec_off_bytes = d.sec_len * 4u;
    const uint32_t sec_start = (d.sec_bus + sec_off_bytes) | 2u; // |2 header-ful section
    const uint32_t sec_end   = (d.sec_bus + sec_off_bytes + static_cast<uint32_t>(n_dwords) * 4u) | 3u;

    uint32_t* ring = d.primary_cpu + d.primary_len;
    ring[0] = abi::cpu_to_le32(kP3dCallHdr);
    ring[1] = 0u;
    ring[2] = abi::cpu_to_le32(sec_start);
    ring[3] = abi::cpu_to_le32(sec_end);
    ring[4] = 0u;
    d.primary_len += 5u;

    uint32_t* p = d.sec_cpu + d.sec_len;
    d.sec_len += static_cast<uint32_t>(n_dwords);
    return p;
}

size_t reglist_dwords(const Rw* rw, size_t n) {
    size_t i = 0, dw = 1;
    while (i < n) {
        if (rw[i].reg == kP3dBreak) { ++i; continue; }
        size_t g = 0;
        while (i < n && g < 4 && rw[i].reg != kP3dBreak) { ++g; ++i; }
        if (i < n && rw[i].reg == kP3dBreak) ++i;
        dw += 1u + g;
    }
    return dw;
}

void emit_vid_reset_pair(ParheliaDev& d) {
    for (uint32_t head = 0; head < 2u; ++head) {
        const uint32_t clk = head ? kDcmClkCtlB : kDcmClkCtlA;
        const uint32_t dct = kDctBase + head * kDcStride;
        rmw32(d.mmio, kDcmClkCtlA, ~kDcmClkHold, 0u);
        rmw32(d.mmio, kDcmClkCtlB, ~kDcmClkHold, 0u);
        rmw32(d.mmio, dct + kDctMisc, ~0u, kDctReset);
        rmw32(d.mmio, clk, ~0u, kDcmClkRstRoute);
        const uint32_t v = r32(d.mmio, kDcmClkCtlA);
        w32(d.mmio, kDcmClkCtlA, v & ~kDcmClkRstStrobe);
        udelay(10);
        w32(d.mmio, kDcmClkCtlA, v | kDcmClkRstStrobe);
        w32(d.mmio, kDcmClkCtlA, v & ~kDcmClkRstStrobe);
        rmw32(d.mmio, clk, ~kDcmClkRstRoute, 0u);
        rmw32(d.mmio, dct + kDctMisc, ~kDctReset, 0u);
    }
}

} // namespace

bool cs_begin(ParheliaDev& d) {
    if (!d.engine_ok || d.hung) return false;
    d.primary_len = 0u;
    d.sec_len = 0u;
    d.vtx_len = 0u;
    return true;
}

bool cs_reglist(ParheliaDev& d, const Rw* rw, size_t n) {
    const size_t total = reglist_dwords(rw, n);
    uint32_t* p = reserve_packet(d, total);
    if (!p) return false;
    size_t i = 0, w = 1;
    while (i < n) {
        if (rw[i].reg == kP3dBreak) { ++i; continue; }
        const Rw* grp[4];
        size_t g = 0;
        while (i < n && g < 4 && rw[i].reg != kP3dBreak) grp[g++] = &rw[i++];
        if (i < n && rw[i].reg == kP3dBreak) ++i;
        uint32_t tag = 0;
        for (size_t j = 0; j < 4; ++j) {
            const uint32_t idx = (j < g) ? (((grp[j]->reg - kP3dRegBase) >> 2) & 0xFFu) : 0x21u;
            tag |= idx << (8u * j);
        }
        p[w++] = abi::cpu_to_le32(tag);
        for (size_t j = 0; j < g; ++j) p[w++] = abi::cpu_to_le32(grp[j]->val);
    }
    p[0] = abi::cpu_to_le32(static_cast<uint32_t>(w - 2u));
    return true;
}

bool cs_bindpacket(ParheliaDev& d, uint32_t mode, const Rw* rw, size_t n, bool strobe_alone) {
    Rw buf[12];
    size_t k = 0;
    buf[k++] = {kRStrobe, 0u};
    if (strobe_alone) buf[k++] = {kP3dBreak, 0u};
    buf[k++] = {kRWarpMode, mode};
    buf[k++] = {kRWarpMode, mode};
    for (size_t i = 0; i < n && k < 12; ++i) buf[k++] = rw[i];
    return cs_reglist(d, buf, k);
}

bool cs_blockload(ParheliaDev& d, uint32_t first_vec4, const uint32_t* vec4s, size_t nvec) {
    if (nvec == 0u || nvec > 256u) return false;
    const size_t total = 1u + nvec * 4u;
    uint32_t* p = reserve_packet(d, total);
    if (!p) return false;
    // Opcode 0x41: constant-loader block load; [23:16] = first vec4 slot, [15:0] = total - 2.
    p[0] = abi::cpu_to_le32(0x41000000u | ((first_vec4 & 0xFFu) << 16) |
                            static_cast<uint32_t>(total - 2u));
    for (size_t i = 0; i < nvec * 4u; ++i) p[1u + i] = abi::cpu_to_le32(vec4s[i]);
    return true;
}

bool cs_raw(ParheliaDev& d, const uint32_t* dw, size_t n) {
    uint32_t* p = reserve_packet(d, n);
    if (!p) return false;
    for (size_t i = 0; i < n; ++i) p[i] = abi::cpu_to_le32(dw[i]);
    return true;
}

bool cs_draw_vtx(ParheliaDev& d, uint32_t dw_per_vtx, uint32_t vtx_start_bus, uint32_t vtx_end_bus) {
    const uint32_t pkt[3] = {
        0x97000000u | (((dw_per_vtx - 1u) & 0x3Fu) << 17) | 0x0001u,
        vtx_start_bus,
        vtx_end_bus,
    };
    return cs_raw(d, pkt, 3u);
}

bool cs_index_u16(ParheliaDev& d, uint32_t idx_start_bus, uint32_t idx_end_bus) {
    const uint32_t pkt[3] = {0x9B000001u, idx_start_bus, idx_end_bus};
    return cs_raw(d, pkt, 3u);
}

bool cs_index_u32(ParheliaDev& d, uint32_t idx_start_bus, uint32_t idx_end_bus) {
    const uint32_t pkt[3] = {0x9F000001u, idx_start_bus, idx_end_bus};
    return cs_raw(d, pkt, 3u);
}

bool cs_submit(ParheliaDev& d, bool wait) {
    if (!d.engine_ok || d.hung) return false;
    if (d.primary_len == 0u) return true;

    // Emit canonical Parhelia EOB + DWGSYNC fence packets at the end of the batch.
    const uint32_t finish = d.fence_seq;
    d.fence_seq = (d.fence_seq + 8u) & 0xFFFFFFF8u;
    if (d.fence_seq < 0x10u) d.fence_seq = 0x10u;

    const uint32_t eob[3] = {1u, 0x212121AEu, 0x00070601u};
    const uint32_t drain[6] = {
        4u, 0xC0AFAFC0u, 0x307u, finish | 1u, finish, kDwgCtlIdle,
    };
    if (!cs_raw(d, eob, 3u) || !cs_raw(d, drain, 6u)) return false;

    mb();
    const uint32_t start = d.primary_bus;
    const uint32_t end = (d.primary_bus + d.primary_len * 4u) | 3u;
    w32(d.mmio, kMmioRingStart, start);
    w32(d.mmio, kMmioRingEnd, end);

    ++d.token_seq;
    d.primary_len = 0u;
    d.sec_len = 0u;
    d.vtx_len = 0u;

    if (!wait) return true;

    for (uint32_t i = 0; i < 4000000u; ++i) {
        const uint32_t done = r32(d.mmio, kMmioFenceDone);
        if (done == finish || (d.wb_cpu && abi::le32_to_cpu(d.wb_cpu[0]) == finish)) {
            d.fence_done = finish;
            d.token_done = d.token_seq;
            return true;
        }
        asm volatile("" ::: "memory");
    }
    d.hung = true;
    return false;
}

bool engine_wait_idle(ParheliaDev& d) {
    if (!d.engine_ok || d.hung) return false;
    if (d.primary_len > 0u) return cs_submit(d, true);
    for (uint32_t i = 0; i < 1000000u; ++i) {
        if ((r32(d.mmio, kMmioBmStatus) & 1u) == 0u) return true;
        asm volatile("" ::: "memory");
    }
    return true;
}

bool engine_init(ParheliaDev& d) {
    if (!d.mmio || !d.primary_cpu || !d.sec_cpu || !d.wb_cpu) return false;

    emit_vid_reset_pair(d);
    rmw32(d.mmio, kDcmClkCtlA, ~0u,
          d.chip->output_family == OutputFamily::kOriginal ? 0x00001020u : 0x00809020u);
    rmw32(d.mmio, kDcmClkCtlB, ~0u, 0x00000020u);
    udelay(10);
    w32(d.mmio, kDcmClkCtlHead, 2u);
    w32(d.mmio, kRegDvoPwr, 7u);
    w32(d.mmio, kMmioIrqMask, 0u);
    // Cold-boot PInS POST (parhelia_engine.c: HSLS90InitializeHardware / HSLPARInitializeHardware).
    if (d.chip->clock_family == ClockFamily::kSun90) {
        if (d.bios.pins_valid) {
            const uint32_t board = d.bios.u32(0x90u) & 0xFFu;
            const uint32_t r1c50 = d.bios.u32(0x19Cu);
            if (r1c50) w32(d.mmio, 0x1C50u, r1c50);
            if (board == 9u || board == 2u) w32(d.mmio, 0x1C58u, 0x40u);
        }
    } else {
        const uint32_t r1c50 = (d.bios.pins_valid && d.bios.pins_version > 0x0607u)
                               ? d.bios.u32(0x19Cu) : 0x606u;
        w32(d.mmio, 0x1C50u, r1c50 ? r1c50 : 0x606u);
        w32(d.mmio, 0x1C58u, 0x40u);
    }
    rmw32(d.mmio, 0x0920u, 0x7FFFFFFFu, 0u);
    w32(d.mmio, kRPrimWord, 0x40u);
    rmw32(d.mmio, 0x1C0Cu, ~0u, 0x0808u);
    rmw32(d.mmio, 0x1C10u, ~0u, 0x0808u);
    if (d.chip->device == abi::kPciDevMatroxP690 && d.pci_rev == 0u) {
        rmw32(d.mmio, 0x03A8u, ~0u, 1u << 5);
    }
    w32(d.mmio, kREobTag, 0x00070601u);
    w32(d.mmio, kRWatermark, 0u);

    // Initialize owned host-aperture baseline (linear slot 0, clear slots 1..19).
    for (uint32_t i = 1u; i <= 0x13u; ++i) rmw32(d.mmio, i << 4, 0x0FFFFFFFu, 0u);
    w32(d.mmio, 0x0000u, 0x10000000u);
    w32(d.mmio, 0x0004u, 0x00000000u);
    w32(d.mmio, 0x0008u, 0x10000020u);
    w32(d.mmio, 0x000Cu, 0x00010001u);

    rmw32(d.mmio, 0x0300u, 0xE0E0FF3Fu, 0x100u);
    w32(d.mmio, 0x0308u, d.chip->device == abi::kPciDevMatroxParhelia8x ? 0x83u : 0x01u);

    // Arm writeback page and empty primary ring.
    for (size_t i = 0; i < kWbBytes / 4u; ++i) d.wb_cpu[i] = 0u;
    mb();
    w32(d.mmio, kMmioWriteback, d.wb_bus & ~0xFFFu);
    w32(d.mmio, kMmioRingStart, d.primary_bus);
    w32(d.mmio, kMmioRingEnd, d.primary_bus | 3u);

    d.engine_ok = true;
    d.warp_ok = warp_init(d);
    return true;
}

// ---------------------------------------------------------------------------
// Hardware 2D Acceleration (Parhelia solid fill & surface-to-surface BitBlt)
// ---------------------------------------------------------------------------
bool hw_fill_area(FbDev* self, const Area& dst, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    auto* d = reinterpret_cast<ParheliaDev*>(self);
    if (!d || !d->engine_ok || d->hung || w == 0u || h == 0u) return false;
    if (bytes != 2u && bytes != 4u) return false;
    if ((dst.off & 1023u) != 0u || (dst.pitch % bytes) != 0u) return false;

    const uint32_t pitch_px = dst.pitch / bytes;
    const uint32_t cfg = surf_cfg(pitch_px, fmt_for_bytes(bytes), 0u);
    const Rw rw[11] = {
        {kRSurf0Base,     static_cast<uint32_t>(dst.off)},
        {kRSurf0Base + 4, cfg},
        {kRSurf1Base,     static_cast<uint32_t>(dst.off)},
        {kRSurf1Base + 4, cfg},
        {kRPlanemaskHi,   0xFFFFFFFFu},
        {kRColMask,       0xFFFFFFFFu},
        {kRDwgCtl,        kDwgCtlSolid},
        {kRFcol,          pixel},
        {kRSrcXy,         0u},
        {kRDstXy,         (dst.y << 16) | (dst.x & 0xFFFFu)},
        {kRLen,           (h << 16) | (w & 0xFFFFu)},
    };
    return cs_reglist(*d, rw, 11u) && cs_submit(*d, false);
}

bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    auto* d = reinterpret_cast<ParheliaDev*>(self);
    if (!d || !d->engine_ok || d->hung || w == 0u || h == 0u) return false;
    if (bytes != 2u && bytes != 4u) return false;
    if ((dst.off & 1023u) != 0u || (src.off & 1023u) != 0u) return false;
    if ((dst.pitch % bytes) != 0u || (src.pitch % bytes) != 0u) return false;

    const bool same = (dst.off == src.off);
    const bool overlap_y = same && dst.y > src.y && dst.y < src.y + h;
    const bool overlap_x = same && dst.y == src.y && dst.x > src.x && dst.x < src.x + w;
    if (overlap_x) return false; // Parhelia BitBlt supports bottom-up Y walk, not right-to-left X walk

    const uint32_t edge = overlap_y ? (h - 1u) : 0u;
    const uint32_t fmt = fmt_for_bytes(bytes);
    const Rw rw[10] = {
        {kRSurf0Base,     static_cast<uint32_t>(dst.off)},
        {kRSurf0Base + 4, surf_cfg(dst.pitch / bytes, fmt, 0u)},
        {kRSurf2Base,     static_cast<uint32_t>(src.off)},
        {kRSurf2Base + 4, surf_cfg(src.pitch / bytes, fmt, 0u)},
        {kRColMask,       0xFFFFFFFFu},
        {kRDwgCtl,        kDwgCtlIdle},
        {kRDwgCtl,        kDwgCtlBitblt2To0 | (overlap_y ? kDwgCtlBottomUp : 0u)},
        {kRSrcXy,         ((src.y + edge) << 16) | (src.x & 0xFFFFu)},
        {kRDstXy,         ((dst.y + edge) << 16) | (dst.x & 0xFFFFu)},
        {kRLen,           (h << 16) | (w & 0xFFFFu)},
    };
    return cs_reglist(*d, rw, 10u) && cs_submit(*d, false);
}

bool hw_fill_rect(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                  uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    const uint32_t bytes = self->bpp / 8u;
    return hw_fill_area(self, Area{dst_vram_off, pitch_px * bytes, x, y}, w, h, bytes, rgb);
}

bool hw_blit_2d(FbDev* self, uint32_t dst_vram_off, uint32_t src_vram_off, uint32_t pitch_px,
                uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    const uint32_t bytes = self->bpp / 8u;
    return hw_copy_area(self, Area{dst_vram_off, pitch_px * bytes, dx, dy},
                        Area{src_vram_off, pitch_px * bytes, sx, sy}, w, h, bytes);
}

void hw_flush(FbDev* self) {
    auto* d = reinterpret_cast<ParheliaDev*>(self);
    if (d && d->primary_len > 0u) (void)cs_submit(*d, false);
}

void hw_wait_idle(FbDev* self) {
    auto* d = reinterpret_cast<ParheliaDev*>(self);
    if (d) (void)engine_wait_idle(*d);
}

uint64_t hw_fence(FbDev* self) {
    auto* d = reinterpret_cast<ParheliaDev*>(self);
    if (!d || !d->engine_ok || d->hung) return 0u;
    if (d->primary_len > 0u && !cs_submit(*d, false)) return 0u;
    return d->token_seq;
}

bool hw_fence_passed(FbDev* self, uint64_t token) {
    auto* d = reinterpret_cast<ParheliaDev*>(self);
    if (!d || token == 0u) return true;
    if (d->token_done >= token) return true;
    if (!d->engine_ok || d->hung) return true;
    const uint32_t done = r32(d->mmio, kMmioFenceDone);
    if (done == ((d->fence_seq - 8u) & 0xFFFFFFF8u)) {
        d->token_done = d->token_seq;
        return d->token_done >= token;
    }
    return false;
}

} // namespace fb::parhelia
