// PCI BAR decoding, PCIe extended capability walking and Resizable BAR support
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "pci.h"

namespace kern::pci {

namespace {

uint32_t rd(const hal::HalOps& hal, Bdf f, uint16_t off) { return hal.pci_read32(f.bus, f.slot, f.func, off); }
void wr(const hal::HalOps& hal, Bdf f, uint16_t off, uint32_t v) { hal.pci_write32(f.bus, f.slot, f.func, off, v); }

uint16_t bar_reg(uint32_t i) { return static_cast<uint16_t>(abi::kPciRegBar0 + i * 4u); }

// Size BAR i (decoding must be off); returns the number of BAR slots it occupies.
uint32_t size_bar(const hal::HalOps& hal, Bdf f, uint32_t i, uint32_t nbars, Bar& b) {
    const uint16_t reg = bar_reg(i);
    const uint32_t lo = rd(hal, f, reg);
    b = Bar{};
    if (lo == 0xFFFFFFFFu) return 1;
    if ((lo & 1u) != 0u) {
        wr(hal, f, reg, 0xFFFFFFFFu);
        uint32_t m = rd(hal, f, reg) & ~0x3u;
        wr(hal, f, reg, lo);
        b.flags = abi::kPciBarIo;
        b.addr = lo & ~0x3u;
        if (m == 0u) return 1;
        if ((m & 0xFFFF0000u) == 0u) m |= 0xFFFF0000u; // 16-bit I/O decoder
        b.size = m & (~m + 1u);
        return 1;
    }
    const bool is64 = ((lo >> 1) & 0x3u) == 0x2u && i + 1u < nbars;
    wr(hal, f, reg, 0xFFFFFFFFu);
    const uint32_t mlo = rd(hal, f, reg) & ~0xFu;
    wr(hal, f, reg, lo);
    uint64_t addr = lo & ~0xFu, mask = 0xFFFFFFFF00000000ULL | mlo;
    if (is64) {
        const uint32_t hi = rd(hal, f, static_cast<uint16_t>(reg + 4u));
        wr(hal, f, static_cast<uint16_t>(reg + 4u), 0xFFFFFFFFu);
        const uint32_t mhi = rd(hal, f, static_cast<uint16_t>(reg + 4u));
        wr(hal, f, static_cast<uint16_t>(reg + 4u), hi);
        addr |= static_cast<uint64_t>(hi) << 32;
        mask = (static_cast<uint64_t>(mhi) << 32) | mlo;
    }
    b.flags = (is64 ? abi::kPciBarMem64 : 0u) | ((lo & 0x8u) != 0u ? abi::kPciBarPrefetch : 0u);
    b.addr = addr;
    if ((mask & ~0xFULL) != 0u && (is64 || mlo != 0u)) b.size = mask & (~mask + 1u);
    return is64 ? 2u : 1u;
}

uint32_t cmd_without_decode(const hal::HalOps& hal, Bdf f, uint32_t* saved) {
    *saved = rd(hal, f, abi::kPciRegCommand) & 0xFFFFu;
    const uint32_t off = *saved & ~static_cast<uint32_t>(abi::kPciCmdIoSpace | abi::kPciCmdMemSpace);
    wr(hal, f, abi::kPciRegCommand, off);
    return off;
}

uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1u) & ~(a - 1u); }

// Index of the highest set bit (v != 0); open-coded as sparc64 has no libgcc __clzdi2.
uint32_t top_bit(uint64_t v) {
    uint32_t n = 0;
    for (uint32_t s = 32; s != 0; s >>= 1) {
        if (v >> s) {
            v >>= s;
            n += s;
        }
    }
    return n;
}

} // namespace

void probe_bars(const hal::HalOps& hal, Bdf f, uint8_t hdr_type, Bar* bars) {
    for (uint32_t i = 0; i < abi::kPciNumBars; ++i) bars[i] = Bar{};
    const uint32_t n = bar_count(hdr_type);
    if (n == 0 || !hal.pci_read32 || !hal.pci_write32) return;
    uint32_t saved = 0;
    (void)cmd_without_decode(hal, f, &saved);
    for (uint32_t i = 0; i < n;) i += size_bar(hal, f, i, n, bars[i]);
    wr(hal, f, abi::kPciRegCommand, saved);
}

uint16_t find_ext_cap(const hal::HalOps& hal, Bdf f, uint16_t id, uint16_t start) {
    if (!hal.pci_read32) return 0;
    uint16_t off = start ? static_cast<uint16_t>((rd(hal, f, start) >> 20) & 0xFFCu) : abi::kPciExtCapBase;
    // Each capability is at least one dword, which bounds the walk.
    for (uint32_t hops = 0; off >= abi::kPciExtCapBase && hops < (abi::kPciExtCfgSize - abi::kPciExtCapBase) / 4u; ++hops) {
        const uint32_t h = rd(hal, f, off);
        if (h == 0u || h == 0xFFFFFFFFu) return 0;
        if ((h & 0xFFFFu) == id) return off;
        const uint16_t next = static_cast<uint16_t>((h >> 20) & 0xFFCu);
        if (next <= off) return 0;
        off = next;
    }
    return 0;
}

Range bridge_mem_window(const hal::HalOps& hal, Bdf f) {
    const uint32_t v = rd(hal, f, abi::kPciRegBridgeMem);
    return Range{static_cast<uint64_t>(v & 0xFFF0u) << 16, (static_cast<uint64_t>(v & 0xFFF00000u)) | 0xFFFFFu};
}

Range bridge_pref_window(const hal::HalOps& hal, Bdf f) {
    const uint32_t v = rd(hal, f, abi::kPciRegBridgePref);
    Range r{static_cast<uint64_t>(v & 0xFFF0u) << 16, (static_cast<uint64_t>(v & 0xFFF00000u)) | 0xFFFFFu};
    if ((v & 0xFu) == 0x1u) {
        r.base |= static_cast<uint64_t>(rd(hal, f, abi::kPciRegBridgePrefBaseHi)) << 32;
        r.limit |= static_cast<uint64_t>(rd(hal, f, abi::kPciRegBridgePrefLimitHi)) << 32;
    }
    return r;
}

uint32_t rebar_grow(const hal::HalOps& hal, Bdf f, uint16_t cap, Bar* bars,
                    const Range* windows, uint32_t nwindows, BusyFn busy, void* ctx,
                    RebarResult* out, uint32_t max_out) {
    if (cap == 0 || !hal.pci_read32 || !hal.pci_write32) return 0;
    uint32_t nent = (rd(hal, f, static_cast<uint16_t>(cap + 8u)) >> 5) & 0x7u;
    if (nent == 0 || nent > abi::kPciNumBars) nent = 1;
    uint32_t nout = 0;
    for (uint32_t k = 0; k < nent && nout < max_out; ++k) {
        const uint16_t cap_reg = static_cast<uint16_t>(cap + 4u + k * 8u), ctl_reg = static_cast<uint16_t>(cap + 8u + k * 8u);
        const uint32_t capv = rd(hal, f, cap_reg), ctl = rd(hal, f, ctl_reg);
        const uint32_t idx = ctl & 0x7u;
        if (idx >= abi::kPciNumBars) continue;
        Bar& b = bars[idx];
        if ((b.flags & abi::kPciBarIo) != 0u || b.size == 0u || b.addr == 0u) continue;
        // Bit n of `sizes` = 2^(20+n) bytes supported (capability bits 31:4, control bits 31:16).
        const uint64_t sizes = ((capv >> 4) & 0x0FFFFFFFu) | (static_cast<uint64_t>(ctl >> 16) << 28);
        if (sizes == 0u) continue;
        const uint32_t cur = (ctl >> 8) & 0x3Fu, max_enc = top_bit(sizes);
        RebarResult& r = out[nout++];
        r = RebarResult{RebarResult::kAtMax, static_cast<uint8_t>(idx), b.size,
                        max_enc + 20u < 64u ? (1ULL << (max_enc + 20u)) : 0u, b.size, b.addr};
        if (max_enc <= cur) continue;
        const Range* win = nullptr;
        for (uint32_t w = 0; w < nwindows && !win; ++w) {
            if (windows[w].contains(b.addr, b.size)) win = &windows[w];
        }
        if (!win) {
            r.status = RebarResult::kNoWindow;
            continue;
        }
        r.status = RebarResult::kNoFit;
        const uint64_t addr_max = (b.flags & abi::kPciBarMem64) ? ~0ULL : 0xFFFFFFFFULL;
        for (uint32_t enc = max_enc; enc > cur; --enc) {
            if ((sizes & (1ULL << enc)) == 0u || enc + 20u >= 64u) continue;
            const uint64_t size = 1ULL << (enc + 20u);
            if (size - 1u > win->limit - win->base) continue;
            // Prefer growing in place, otherwise take the first free naturally aligned slot.
            uint64_t pick = 0;
            bool found = false;
            if ((b.addr & (size - 1u)) == 0u && win->contains(b.addr, size) && b.addr + size - 1u <= addr_max &&
                !busy(ctx, idx, b.addr, size)) {
                pick = b.addr;
                found = true;
            }
            for (uint64_t a = align_up(win->base, size); !found && a >= win->base && win->contains(a, size) &&
                                                         a + size - 1u <= addr_max; a += size) {
                if (!busy(ctx, idx, a, size)) {
                    pick = a;
                    found = true;
                }
                if (a + size < a) break;
            }
            if (!found) continue;
            const uint16_t reg = bar_reg(idx);
            const uint32_t lo = rd(hal, f, reg);
            uint32_t saved = 0;
            (void)cmd_without_decode(hal, f, &saved);
            wr(hal, f, ctl_reg, (ctl & ~(0x3Fu << 8)) | (enc << 8));
            wr(hal, f, reg, static_cast<uint32_t>(pick & 0xFFFFFFF0u) | (lo & 0xFu));
            if (b.flags & abi::kPciBarMem64) wr(hal, f, static_cast<uint16_t>(reg + 4u), static_cast<uint32_t>(pick >> 32));
            Bar nb{};
            (void)size_bar(hal, f, idx, abi::kPciNumBars, nb);
            if (nb.size != size || nb.addr != pick) {
                // Roll back to the firmware assignment.
                wr(hal, f, ctl_reg, ctl);
                wr(hal, f, reg, static_cast<uint32_t>(b.addr & 0xFFFFFFF0u) | (lo & 0xFu));
                if (b.flags & abi::kPciBarMem64) wr(hal, f, static_cast<uint16_t>(reg + 4u), static_cast<uint32_t>(b.addr >> 32));
                wr(hal, f, abi::kPciRegCommand, saved);
                r.status = RebarResult::kFailed;
                break;
            }
            wr(hal, f, abi::kPciRegCommand, saved);
            b.addr = pick;
            b.size = size;
            b.flags |= abi::kPciBarResized;
            r.status = RebarResult::kResized;
            r.new_size = size;
            r.new_addr = pick;
            break;
        }
    }
    return nout;
}

} // namespace kern::pci
