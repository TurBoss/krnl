// Standard VGA register access: legacy or relocated port I/O, memory windows and host test hooks
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Registers are addressed by their offset from 0x3c0; base is where 0x3c0 lives: 0x3c0 for the legacy
// ports, a relocated I/O BAR plus the card's offset, or a mapped MMIO window. Colour CRTC addressing.

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "../probe_scope.h"

namespace fb::vga {

inline constexpr uint16_t kAttr = 0x00, kAttrR = 0x01, kMiscW = 0x02, kSrIdx = 0x04, kPelMask = 0x06, kDacRIdx = 0x07,
                          kDacWIdx = 0x08, kDacData = 0x09, kMiscR = 0x0c, kGrIdx = 0x0e, kCrIdx = 0x14, kInStat = 0x1a;
inline constexpr uint16_t kLegacyBase = 0x3c0;

struct Io {
    void* ctx = nullptr;
    uintptr_t base = 0;
    uint8_t (*in)(void* ctx, uintptr_t addr) = nullptr;
    void (*out)(void* ctx, uintptr_t addr, uint8_t v) = nullptr;

    bool ok() const { return in && out; }
    uint8_t rd(uint16_t off) const { return in(ctx, base + off); }
    void wr(uint16_t off, uint8_t v) const { out(ctx, base + off, v); }

    uint8_t idx_rd(uint16_t port, uint8_t i) const { wr(port, i); return rd(port + 1u); }
    void idx_wr(uint16_t port, uint8_t i, uint8_t v) const { wr(port, i); wr(port + 1u, v); }
    void idx_rmw(uint16_t port, uint8_t i, uint8_t keep, uint8_t set) const {
        idx_wr(port, i, static_cast<uint8_t>((idx_rd(port, i) & keep) | set));
    }

    uint8_t sr(uint8_t i) const { return idx_rd(kSrIdx, i); }
    void sr(uint8_t i, uint8_t v) const { idx_wr(kSrIdx, i, v); }
    void sr_rmw(uint8_t i, uint8_t keep, uint8_t set) const { idx_rmw(kSrIdx, i, keep, set); }
    uint8_t cr(uint8_t i) const { return idx_rd(kCrIdx, i); }
    void cr(uint8_t i, uint8_t v) const { idx_wr(kCrIdx, i, v); }
    void cr_rmw(uint8_t i, uint8_t keep, uint8_t set) const { idx_rmw(kCrIdx, i, keep, set); }
    uint8_t gr(uint8_t i) const { return idx_rd(kGrIdx, i); }
    void gr(uint8_t i, uint8_t v) const { idx_wr(kGrIdx, i, v); }

    // The attribute flip-flop is reset by reading input status 1; bit 5 of the index keeps the palette enabled
    uint8_t attr(uint8_t i) const { (void)rd(kInStat); wr(kAttr, i); const uint8_t v = rd(kAttrR); (void)rd(kInStat); return v; }
    void attr(uint8_t i, uint8_t v) const { (void)rd(kInStat); wr(kAttr, i); wr(kAttr, v); }
    void attr_enable() const { (void)rd(kInStat); wr(kAttr, 0x20); (void)rd(kInStat); }

    uint8_t misc() const { return rd(kMiscR); }
    void misc(uint8_t v) const { wr(kMiscW, v); }

    void dac(uint8_t first, const uint8_t* rgb, size_t n) const {
        wr(kDacWIdx, first);
        for (size_t i = 0; i < n * 3; ++i) wr(kDacData, rgb[i]);
    }

    // CR11 bit 7 write-protects CR00-CR07
    void unlock_crtc() const { cr_rmw(0x11, 0x7f, 0); }
    void lock_crtc() const { cr_rmw(0x11, 0x7f, 0x80); }
    bool in_vretrace() const { return (rd(kInStat) & 8u) != 0; }
    // Waits for the start of vertical retrace, bounded so a stopped CRTC cannot hang the caller
    void wait_vretrace(uint32_t limit = 0x100000u) const {
        for (uint32_t i = 0; i < limit && in_vretrace(); ++i) {}
        for (uint32_t i = 0; i < limit && !in_vretrace(); ++i) {}
    }
    // Sequencer synchronous reset around clock or memory mode changes
    void seq_reset(bool hold) const { sr(0x00, hold ? 0x01 : 0x03); }
    void screen_off(bool off) const { sr_rmw(0x01, 0xdf, off ? 0x20 : 0); }
};

namespace detail {
#if defined(__i386__) || defined(__x86_64__)
inline uint8_t port_in(void*, uintptr_t a) {
    uint8_t v = 0;
    asm volatile("inb %1, %0" : "=a"(v) : "Nd"(static_cast<uint16_t>(a)));
    return v;
}
inline void port_out(void*, uintptr_t a, uint8_t v) { asm volatile("outb %0, %1" : : "a"(v), "Nd"(static_cast<uint16_t>(a))); }
#endif
inline uint8_t mmio_in(void*, uintptr_t a) { return *reinterpret_cast<volatile uint8_t*>(a); }
inline void mmio_out(void*, uintptr_t a, uint8_t v) { *reinterpret_cast<volatile uint8_t*>(a) = v; }
} // namespace detail

// Port I/O where 0x3c0 sits at base (x86 only: elsewhere the result is not ok()). The legacy ports decode on the
// console card only, and only its instance may use them; others get them through an I/O BAR alias, if any.
inline Io port_io(uint16_t base = kLegacyBase) {
    Io io;
    io.base = base;
    if (base == kLegacyBase && !g_probe_scope.console) return io;
#if defined(__i386__) || defined(__x86_64__)
    io.in = detail::port_in;
    io.out = detail::port_out;
#endif
    return io;
}

// Byte accesses to a mapped window where 0x3c0 sits at va
inline Io mmio_io(uintptr_t va) {
    Io io;
    io.base = va;
    io.in = detail::mmio_in;
    io.out = detail::mmio_out;
    return io;
}

} // namespace fb::vga
