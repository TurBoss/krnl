// Matrox M9x: requester/command ring, restore pool, fences, and 2D fill/copy engine
// Ported from René Rebe's Linux DRM M9x driver (m9_requester.c, m9_engine_2d_state.c, m9_engine_fill_encode.c).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/matrox-m9x/m9x_internal.h"

namespace fb::m9x {

namespace {

// Live M9x local restore-pool prefix and per-record template (from m9_requester.c).
constexpr uint32_t kRestorePrefix[62] = {
    0x45454747u, 0xEEEDEFF0u, 0xF4F3F2ECu, 0x47474747u,
    0xB3B2B1B0u, 0xB7B6B5B4u, 0xBBBAB9B8u, 0x45BDBCBEu,
    0x47474747u, 0xABAAA9A8u, 0xF6F5AEACu, 0xA5A7C0AFu,
    0xC7C6C5C4u, 0x45454547u, 0xADA4A3A1u, 0x47474747u,
    0xC28A8988u, 0x8E8D8CC3u, 0x75797874u, 0x78767978u,
    0x45454547u, 0x79787779u, 0x47474747u, 0x7A797870u,
    0x83827D7Cu, 0x81808584u, 0x45877F7Eu, 0x47474747u,
    0x7A797871u, 0x83827D7Cu, 0x81808584u, 0x45457F7Eu,
    0x47474747u, 0x7A797872u, 0x83827D7Cu, 0x81808584u,
    0x45457F7Eu, 0x47474747u, 0x7A797873u, 0x83827D7Cu,
    0x81808584u, 0x45457F7Eu, 0x45474747u, 0xD1D0EBEAu,
    0x45D4D3EDu, 0xC1D68B8Fu, 0x47474747u, 0x93929190u,
    0x97969594u, 0x9B9A9998u, 0x9F9E9D9Cu, 0x47474747u,
    0x6B6A6968u, 0x456E6D6Cu, 0x63626160u, 0x67666564u,
    0x45474747u, 0x45F3D7F1u, 0xDAD9D8D7u, 0xDEDDDCDBu,
    0x45454547u, 0xE8D5A2D2u,
};

constexpr uint32_t kRestoreRecord[20] = {
    0x454545E6u, 0x624F7FFFu, 0x45E3E6E6u, 0x00000000u,
    0x00000002u, 0xFFFFFFF0u, 0x2F2E3C28u, 0x00000000u,
    0x00000000u, 0x00000000u, 0x00000000u, 0x45454543u,
    0xFFFFFFF0u, 0x45452F2Eu, 0x00000000u, 0x00000000u,
    0x453EE6E6u, 0x08000000u, 0x624FBFBFu, 0x00000000u,
};

void init_restore_pool(M9xDev& d) {
    volatile uint32_t* pool = d.base.pixels + (d.restore_vram >> 2);
    const uint32_t total_dw = kRestoreBytes / 4u;
    for (uint32_t i = 0; i < total_dw; ++i) pool[i] = abi::cpu_to_le32(0x45454545u);
    for (uint32_t i = 0; i < 62u; ++i) pool[i] = abi::cpu_to_le32(kRestorePrefix[i]);
    for (uint32_t i = 0; i < 0x400u; ++i) {
        volatile uint32_t* rec = pool + (0x700u + i * 0x600u) / 4u;
        const uint32_t work = d.restore_vram + 0x200u + i * 0x600u;
        for (uint32_t j = 0; j < 20u; ++j) rec[j] = abi::cpu_to_le32(kRestoreRecord[j]);
        rec[3]  = abi::cpu_to_le32(i == 1u ? 0x0C000000u : 0x62000000u);
        rec[9]  = abi::cpu_to_le32(work);
        rec[10] = abi::cpu_to_le32(work + 0x401u);
        rec[14] = abi::cpu_to_le32(d.restore_vram);
        rec[15] = abi::cpu_to_le32(d.restore_vram + 0xF8u);
        rec[19] = abi::cpu_to_le32(work + 0x440u);
    }
    mb();
}

// 2D blit fragment program (from m9_engine_2d_state.c).
constexpr uint32_t kProg2d[] = {
    0xE63F291Du, 0xF2FE014Fu, 0xE6BF291Eu, 0xB2FE014Fu, 0x00000000u, 0x00000000u,
    0x00000000u, 0x00000000u, 0xE63F0A1Cu, 0xB2FE014Fu, 0xE6BF0B1Cu, 0xB2FE014Fu,
    0xE2BF861Cu, 0xA2DEB14Fu, 0xE2FF871Cu, 0xA2DEB14Fu, 0xE63F881Cu, 0xE2DE817Fu,
    0xE6BF891Cu, 0xA2DE817Fu, 0xC23FA91Du, 0xAEDFFD70u, 0xE27FA91Eu, 0xAEDFFD70u,
    0x063FA91Du, 0xEEFF8140u, 0x46BFA91Eu, 0xAEFF8140u, 0x00000000u, 0x00000000u,
    0x00000000u, 0x00000000u, 0x063F841Cu, 0xAEFF8140u, 0x46BF851Cu, 0xAEFF8140u,
    0xE13F861Cu, 0xA2DEB14Fu, 0xE17F871Cu, 0xA2DEB14Fu, 0xE63F881Cu, 0xE2DE817Fu,
    0xE6BF891Cu, 0xA2DE817Fu, 0xC23FA91Du, 0xAEDFFD70u, 0xE27FA91Eu, 0xAEDFFD70u,
    0xFFFF911Cu, 0xEE80831Fu, 0xFFFF931Cu, 0xAE80C31Fu, 0x00000000u, 0x00000000u,
    0x00000000u, 0x00000000u, 0xE03C049Cu, 0xF37E415Fu, 0xE0BC059Cu, 0xB37E415Fu,
    0x863FA91Du, 0xAEFF8140u, 0xA6BFA91Eu, 0xAEFF8140u, 0xFFFF841Cu, 0xAE9E031Fu,
    0x1FFF839Cu, 0xEFDFC100u, 0x5FFF8C9Cu, 0xAFDFC100u, 0x863FA91Du, 0xAEFF8140u,
    0x86BFA91Eu, 0xAEFF8140u, 0xFFC0111Cu, 0xEE9FCF1Fu, 0xFFC1131Cu, 0xAE9FCF1Fu,
};

bool emit_2d_state(M9xDev& d, uint32_t token) {
    if (d.state_2d_loaded) return true;
    const uint32_t hdr_init[] = {
        hw_hdr3(0xF0, 0xEF, 0xD7), 0u, 0x180000AAu, 0u,
        hw_hdr1(0xEE), 0xFFFF0000u,
        hw_hdr(0xEC, 0xF2, 0xF3, 0xF4), 0u, 0u, 0u, 0u,
        hw_hdr3(0xA8, 0xA9, 0xAA), 0u, 0u, 0u,
        hw_hdr3(0xAB, 0xAC, 0xAE), 0xFFFFFFFFu, 0xFFFFFFFFu, 0x22444442u,
        hw_hdr(0xF5, 0xF6, 0xC4, 0xC5), 0u, 0x7FFF7FFFu, 0u, 0x40004000u,
        hw_hdr(0x88, 0x89, 0x8A, 0xC1), 0x00103303u, 0xFE207FF8u, 0u, 0u,
        hw_hdr2(0xE6, 0xE3), 0x04000001u, token,
        hw_hdr2(0xC2, 0xC3), 4u, 0u,
    };
    for (uint32_t w : hdr_init) if (!cmd_put(d, w)) return false;

    const size_t nwords = sizeof(kProg2d) / sizeof(kProg2d[0]);
    for (size_t i = 0; i < nwords; i += 2) {
        const uint32_t pair = static_cast<uint32_t>((i / 2u) % 8u);
        const uint32_t block = static_cast<uint32_t>((i / 2u) / 8u);
        if (!cmd_put(d, hw_hdr3(0x8F, 0x90u + 2u * pair, 0x91u + 2u * pair)) ||
            !cmd_put(d, 0x80000000u + block * 0x40u) ||
            !cmd_put(d, kProg2d[i]) ||
            !cmd_put(d, kProg2d[i + 1])) return false;
    }

    const uint32_t tail[] = {
        hw_hdr(0x8C, 0x8D, 0x8E, 0x8F), 0u, 0u, 0u, 0u,
        hw_hdr3(0x8F, 0x90, 0x91), 0xC0000680u, 0u, 0x3F800000u,
        hw_hdr3(0x8F, 0x92, 0x93), 0xC0000680u, 0x40888889u, 0u,
        hw_hdr2(0xE6, 0x8F), 0x04000001u, 0x80000600u,
        hw_hdr3(0x90, 0x91, 0x92), 0u, 0u, 0xFFFFFFFFu,
        hw_hdr1(0xF0), 0u,
    };
    for (uint32_t w : tail) if (!cmd_put(d, w)) return false;
    d.state_2d_loaded = true;
    return true;
}

uint32_t m9_extent(uint32_t rows, uint32_t span) {
    return (((0u - rows) & 0xFFFFu) << 16) | ((0u - span) & 0xFFFFu);
}

} // namespace

bool cmd_begin(M9xDev& d) {
    if (!d.engine_ok || d.hung || !d.cmd_cpu) return false;
    d.cmd_len = 0u;
    return true;
}

bool cmd_put(M9xDev& d, uint32_t word) {
    if (!d.engine_ok || d.hung || !d.cmd_cpu) return false;
    if (d.cmd_len + 8u >= kCmdRingBytes / 4u) return false;
    d.cmd_cpu[d.cmd_len++] = abi::cpu_to_le32(word);
    return true;
}

bool cmd_submit(M9xDev& d, bool wait) {
    if (!d.engine_ok || d.hung || !d.cmd_cpu || !d.fence_cpu) return false;
    if (d.cmd_len == 0u) return true;

    const uint32_t tok = d.token_hw;
    d.token_hw = (d.token_hw + 0x10u) & 0xFFFFFFF0u;
    if (d.token_hw < 0x10u) d.token_hw = 0x10u;

    // Ordinary completion footer: bind writeback fence target, emit fence token | 1.
    d.cmd_cpu[d.cmd_len++] = abi::cpu_to_le32(hw_hdr1(0x1B));
    d.cmd_cpu[d.cmd_len++] = abi::cpu_to_le32(d.fence_bus | kTagBus);
    d.cmd_cpu[d.cmd_len++] = abi::cpu_to_le32(hw_hdr2(0xE6, 0xE3));
    d.cmd_cpu[d.cmd_len++] = abi::cpu_to_le32(0x00000002u);
    d.cmd_cpu[d.cmd_len++] = abi::cpu_to_le32(tok | 1u);

    mb();
    const uint32_t start = d.cmd_bus | kTagBus;
    const uint32_t end = (d.cmd_bus + d.cmd_len * 4u) | kTagBus;
    w32(d.mmio, kRegCommandBase, start);
    w32(d.mmio, kRegCommandEnd, end);
    w32(d.mmio, kRegFrontendKick, 1u);

    ++d.token_seq;
    d.cmd_len = 0u;

    if (!wait) return true;

    for (uint32_t i = 0; i < 4000000u; ++i) {
        if (abi::le32_to_cpu(d.fence_cpu[0]) == (tok | 1u)) {
            d.token_done = d.token_seq;
            return true;
        }
        asm volatile("" ::: "memory");
    }
    d.hung = true;
    return false;
}

bool engine_wait_idle(M9xDev& d) {
    if (!d.engine_ok || d.hung) return false;
    if (d.cmd_len > 0u) return cmd_submit(d, true);
    for (uint32_t i = 0; i < 1000000u; ++i) {
        if ((r32(d.mmio, kRegEngineStatus) & 1u) == 0u) return true;
        asm volatile("" ::: "memory");
    }
    return true;
}

bool engine_init(M9xDev& d) {
    if (!d.mmio || !d.cmd_cpu || !d.fence_cpu || !d.restore_vram) return false;

    init_restore_pool(d);
    for (size_t i = 0; i < kFencePageBytes / 4u; ++i) d.fence_cpu[i] = 0u;
    mb();

    // Preserve warm requester partition controls if already programmed, else install fallback.
    if (r32(d.mmio, kRegRequesterCtl0) == 0u) {
        w32(d.mmio, kRegRequesterCtl0, kReqCtl0Fallback);
        w32(d.mmio, kRegRequesterCtl1, kReqCtl1Fallback);
        w32(d.mmio, kRegRequesterCtl2, kReqCtl2Fallback);
    }

    w32(d.mmio, kRegRestoreBase, d.restore_vram | kTagLocal);
    w32(d.mmio, kRegRestoreLimit, (d.restore_vram + kRestoreBytes) | kTagLocal);
    w32(d.mmio, kRegContextBase, d.restore_vram | kTagLocal);
    w32(d.mmio, kRegFence0Addr, d.fence_bus | kTagBus);
    w32(d.mmio, kRegFence1Addr, (d.fence_bus + 0x10u) | kTagBus);
    w32(d.mmio, kRegFence2Addr, (d.fence_bus + 0x20u) | kTagBus);

    d.engine_ok = true;
    d.state_2d_loaded = false;
    return true;
}

// ---------------------------------------------------------------------------
// Hardware 2D tiled upload (m9_engine_write_encode.c) & readback (m9_engine_read_encode.c)
// ---------------------------------------------------------------------------
bool hw_write_tiled(M9xDev& d, uint32_t dst_vram, uint32_t desc0, uint32_t desc1,
                    uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                    uint32_t src_vram, uint32_t src_bytes) {
    if (!d.engine_ok || d.hung || !dst_vram || (dst_vram & 0xFFu) || !src_vram || (src_vram & 0xFFFu)) {
        return false;
    }
    const uint32_t span = desc0 & 0xFFFFu;
    const uint32_t pitch = span * 4u;
    if (span == 0u || (span & 31u) || w == 0u || h == 0u || x + w > span || y + h > (desc1 & 0xFFFFu)) {
        return false;
    }
    const uint32_t held = src_bytes / pitch;
    if (held == 0u) return false;
    const uint32_t rows = held < h ? held : h;
    const uint32_t ext = m9_extent(rows, w);
    const uint32_t t0 = d.token_hw;

    if (!cmd_begin(d) || !emit_2d_state(d, t0)) return false;
    const uint32_t cmds[] = {
        hw_hdr3(0xF0, 0xEF, 0xD7), 0x080C040Cu, 0x000000AAu, 0u,
        hw_hdr(0xEC, 0xF2, 0xF3, 0xF4), 0u, 0u, (y << 16) | (x & 0xFFFFu), ext,
        hw_hdr2(0xB0, 0xB1), dst_vram | kTagLocal, (kFmtRaw32 << 25) | (desc0 & 0x00FFFFFFu),
        hw_hdr2(0xB8, 0xB9), 0u, 0u,
        hw_hdr(0xAD, 0xAD, 0xAD, 0xAD), 0x20u, 0x20u, 0x20u, 0x20u,
        hw_hdr1(0xAF), 0u,
        hw_hdr(0xF5, 0xF6, 0xC4, 0xC5), 0u, 0x7FFF7FFFu, 0x40004000u, 0x40004000u,
        hw_hdr1(0x70), 0u,
        hw_hdr3(0x78, 0x79, 0x7A), src_vram | kTagLocal, (kFmtRaw32 << 25) | span, (1u << 16) | held,
        hw_hdr3(0x7C, 0x7D, 0x87), 0u, 0u, 0u,
        hw_hdr(0x82, 0x83, 0x84, 0x85), 0u, 0u, 0u, 0u,
        hw_hdr(0x80, 0x81, 0x7E, 0x7F), 0u, 0u, 0u, 0u,
        hw_hdr1(0xF0), 0x080C040Cu,
        hw_hdr1(0xFC), ext,
        hw_hdr3(0x78, 0x79, 0x7A), 0u, 0u, 0u,
        hw_hdr(0xEC, 0xF2, 0xF3, 0xF4), 0u, 0u, 0u, 0u,
        hw_hdr(0xE6, 0x8F, 0x90, 0x91), 0x04000001u, 0x80000600u, 0x007FF000u, 0u,
        hw_hdr1(0x92), 0xFFFFFFFFu,
    };
    for (uint32_t cw : cmds) if (!cmd_put(d, cw)) return false;
    return cmd_submit(d, false);
}

bool hw_read_tiled(M9xDev& d, uint32_t src_vram, uint32_t desc0, uint32_t desc1,
                   uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                   uint32_t dst_bus, uint32_t dst_bytes) {
    if (!d.engine_ok || d.hung || !src_vram || (src_vram & 0xFFu) || !dst_bus || (dst_bus & 0x7Fu)) {
        return false;
    }
    const uint32_t pitch_px = (w + 7u) & ~7u;
    const uint32_t pitch = pitch_px * 4u;
    if (w == 0u || h == 0u || dst_bytes < pitch || x + w > (desc0 & 0xFFFFu) || y + h > (desc1 & 0xFFFFu)) {
        return false;
    }
    const uint32_t t0 = d.token_hw;
    if (!cmd_begin(d) || !emit_2d_state(d, t0)) return false;

    const uint32_t setup[] = {
        hw_hdr3(0xE6, 0x8F, 0x93), 0x04000001u, 0xC0000600u, 0xFFFFFFFFu,
        hw_hdr(0xF0, 0x78, 0x79, 0x7A), 0x280C1C0Cu, src_vram | kTagLocal,
            (kFmtRaw32 << 25) | (desc0 & 0x01FFFFFFu), desc1,
        hw_hdr2(0xF3, 0xB7), 0u, (kFmtRaw32 << 25) | (desc0 & 0x00800000u) | pitch_px,
    };
    for (uint32_t cw : setup) if (!cmd_put(d, cw)) return false;

    uint32_t row = 0u, off = 0u;
    while (row < h) {
        uint32_t rows = h - row;
        if (rows > 32u) rows = 32u;
        if (off + rows * pitch > dst_bytes) break;
        const uint32_t chunk[4] = {
            hw_hdr3(0xB6, 0xF2, 0xFC),
            (dst_bus + off) | kTagBus,
            ((y + row) << 16) | (x & 0xFFFFu),
            (rows << 16) | (w & 0xFFFFu),
        };
        for (uint32_t cw : chunk) if (!cmd_put(d, cw)) return false;
        row += rows;
        off = (off + rows * pitch + 127u) & ~127u;
    }

    const uint32_t cleanup[] = {
        hw_hdr3(0xF2, 0xB6, 0xB7), 0u, 0u, 0xCC010100u,
        hw_hdr(0xE6, 0x8F, 0x90, 0x91), 0x04000001u, 0x80000600u, 0x007FF000u, 0u,
        hw_hdr1(0x92), 0xFFFFFFFFu,
    };
    for (uint32_t cw : cleanup) if (!cmd_put(d, cw)) return false;
    return cmd_submit(d, false);
}

// ---------------------------------------------------------------------------
// Hardware 2D fill & copy via M9x 2D engine
// ---------------------------------------------------------------------------
bool hw_copy_area(FbDev* self, const Area& dst, const Area& src, uint32_t w, uint32_t h, uint32_t bytes) {
    auto* d = reinterpret_cast<M9xDev*>(self);
    if (!d || !d->engine_ok || d->hung || bytes != 4u || w == 0u || h == 0u) return false;
    if ((dst.off & 0xFFFu) != 0u || (src.off & 0xFFFu) != 0u) return false;
    if ((dst.pitch & 0x7Fu) != 0u || (src.pitch & 0x7Fu) != 0u) return false;
    if (dst.off == src.off) return false; // Avoid overlapping self-copy hazard

    const uint32_t dst_span = dst.pitch / 4u;
    const uint32_t src_span = src.pitch / 4u;
    if (!cmd_begin(*d) || !emit_2d_state(*d, d->token_hw)) return false;

    const uint32_t ext = m9_extent(h, w);
    const uint32_t cmds[] = {
        hw_hdr3(0xF0, 0xEF, 0xD7), 0x280C040Cu, 0x000000AAu, 0u,
        hw_hdr(0xEC, 0xF2, 0xF3, 0xF4),
            (src.y << 16) | (src.x & 0xFFFFu),
            (dst.y << 16) | (dst.x & 0xFFFFu),
            0u, ext,
        hw_hdr2(0xB0, 0xB1),
            static_cast<uint32_t>(dst.off) | kTagLocal,
            (kFmtRaw32 << 25) | dst_span,
        hw_hdr2(0xB8, 0xB9), 0u, 0u,
        hw_hdr1(0x70), 0u,
        hw_hdr3(0x78, 0x79, 0x7A),
            static_cast<uint32_t>(src.off) | kTagLocal,
            (kFmtRaw32 << 25) | src_span,
            (1u << 16) | (src.y + h),
        hw_hdr1(0xF0), 0x280C040Cu,
        hw_hdr1(0xFC), ext,
    };
    for (uint32_t cw : cmds) if (!cmd_put(*d, cw)) return false;
    return cmd_submit(*d, false);
}

bool hw_fill_area(FbDev* self, const Area& dst, uint32_t w, uint32_t h, uint32_t bytes, uint32_t pixel) {
    auto* d = reinterpret_cast<M9xDev*>(self);
    if (!d || !d->engine_ok || d->hung || !d->fill_src_vram || bytes != 4u || w == 0u || h == 0u) return false;
    if ((dst.off & 0xFFFu) != 0u || (dst.pitch & 0x7Fu) != 0u) return false;
    if (w > 2048u) return false;

    // Populate 1-row constant colour tile in scratch VRAM, then blit it across all rows.
    const uint32_t span = (w + 31u) & ~31u;
    if (span * 4u > kFillScratchBytes) return false;
    volatile uint32_t* scratch = d->base.pixels + (d->fill_src_vram >> 2);
    for (uint32_t i = 0; i < span; ++i) scratch[i] = abi::cpu_to_le32(pixel);
    mb();

    const uint32_t dst_span = dst.pitch / 4u;
    if (!cmd_begin(*d) || !emit_2d_state(*d, d->token_hw)) return false;

    const uint32_t ext = m9_extent(h, w);
    const uint32_t cmds[] = {
        hw_hdr3(0xF0, 0xEF, 0xD7), 0x280C040Cu, 0x000000AAu, 0u,
        hw_hdr(0xEC, 0xF2, 0xF3, 0xF4),
            0u, (dst.y << 16) | (dst.x & 0xFFFFu), 0u, ext,
        hw_hdr2(0xB0, 0xB1),
            static_cast<uint32_t>(dst.off) | kTagLocal,
            (kFmtRaw32 << 25) | dst_span,
        hw_hdr2(0xB8, 0xB9), 0u, 0u,
        hw_hdr1(0x70), 0u,
        hw_hdr3(0x78, 0x79, 0x7A),
            d->fill_src_vram | kTagLocal,
            (kFmtRaw32 << 25) | span,
            (1u << 16) | 1u, // 1-row repeating source
        hw_hdr1(0xF0), 0x280C040Cu,
        hw_hdr1(0xFC), ext,
    };
    for (uint32_t cw : cmds) if (!cmd_put(*d, cw)) return false;
    return cmd_submit(*d, false);
}

bool hw_fill_rect(FbDev* self, uint32_t dst_vram_off, uint32_t pitch_px,
                  uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t rgb) {
    return hw_fill_area(self, Area{dst_vram_off, pitch_px * 4u, x, y}, w, h, 4u, rgb);
}

bool hw_blit_2d(FbDev* self, uint32_t dst_vram_off, uint32_t src_vram_off, uint32_t pitch_px,
                uint32_t dx, uint32_t dy, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h) {
    return hw_copy_area(self, Area{dst_vram_off, pitch_px * 4u, dx, dy},
                        Area{src_vram_off, pitch_px * 4u, sx, sy}, w, h, 4u);
}

void hw_flush(FbDev* self) {
    auto* d = reinterpret_cast<M9xDev*>(self);
    if (d && d->cmd_len > 0u) (void)cmd_submit(*d, false);
}

void hw_wait_idle(FbDev* self) {
    auto* d = reinterpret_cast<M9xDev*>(self);
    if (d) (void)engine_wait_idle(*d);
}

uint64_t hw_fence(FbDev* self) {
    auto* d = reinterpret_cast<M9xDev*>(self);
    if (!d || !d->engine_ok || d->hung) return 0u;
    if (d->cmd_len > 0u && !cmd_submit(*d, false)) return 0u;
    return d->token_seq;
}

bool hw_fence_passed(FbDev* self, uint64_t token) {
    auto* d = reinterpret_cast<M9xDev*>(self);
    if (!d || token == 0u || d->token_done >= token) return true;
    if (!d->engine_ok || d->hung || !d->fence_cpu) return true;
    const uint32_t last_tok = ((d->token_hw - 0x10u) & 0xFFFFFFF0u) | 1u;
    if (abi::le32_to_cpu(d->fence_cpu[0]) == last_tok) {
        d->token_done = d->token_seq;
        return d->token_done >= token;
    }
    return false;
}

} // namespace fb::m9x
