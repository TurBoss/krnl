// SGI Octane (IP30) IOC3 PS/2 Keyboard & Mouse driver (PCI 10a9:0003)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "drivers/hid_drv.h"

namespace hid {
namespace {

// IOC3 Keyboard/Mouse SerIO registers (offset from BAR0).
constexpr uintptr_t kKmCsr  = 0x20100u;
constexpr uintptr_t kKRd    = 0x20104u;
constexpr uintptr_t kMRd    = 0x20108u;
constexpr uintptr_t kKWd    = 0x2010Cu;
constexpr uintptr_t kMWd    = 0x20110u;

constexpr uint32_t kCsrKWrtPend    = 1u << 0;
constexpr uint32_t kCsrMWrtPend    = 1u << 4;
constexpr uint32_t kCsrKClampThree = 1u << 16;
constexpr uint32_t kCsrMClampThree = 1u << 17;

// Each K_RD / M_RD 32-bit word holds up to 3 received bytes (bits 0..7, 8..15, 16..23)
// with per-byte valid flags in bits 31, 30, 29.
constexpr uint32_t kRdValid0 = 1u << 31;
constexpr uint32_t kRdValid1 = 1u << 30;
constexpr uint32_t kRdValid2 = 1u << 29;

// PS/2 Set-2 to Set-1 scancode translation table (IOC3 passes raw Set-2 bytes).
constexpr uint8_t kSet2ToSet1[132] = {
    0x00, 0x43, 0x00, 0x3F, 0x3D, 0x3B, 0x3C, 0x58, 0x00, 0x44, 0x42, 0x40, 0x3E, 0x0F, 0x29, 0x00,
    0x00, 0x38, 0x2A, 0x00, 0x1D, 0x10, 0x02, 0x00, 0x00, 0x00, 0x2C, 0x1F, 0x1E, 0x11, 0x03, 0x00,
    0x00, 0x2E, 0x2D, 0x20, 0x12, 0x05, 0x04, 0x00, 0x00, 0x39, 0x2F, 0x21, 0x14, 0x13, 0x06, 0x00,
    0x00, 0x31, 0x30, 0x23, 0x22, 0x15, 0x07, 0x00, 0x00, 0x00, 0x32, 0x24, 0x16, 0x08, 0x09, 0x00,
    0x00, 0x33, 0x25, 0x17, 0x18, 0x0B, 0x0A, 0x00, 0x00, 0x34, 0x35, 0x26, 0x27, 0x19, 0x0C, 0x00,
    0x00, 0x00, 0x28, 0x00, 0x1A, 0x0D, 0x00, 0x00, 0x3A, 0x36, 0x1C, 0x1B, 0x00, 0x2B, 0x00, 0x00,
    0x00, 0x56, 0x00, 0x00, 0x00, 0x00, 0x0E, 0x00, 0x00, 0x4F, 0x00, 0x4B, 0x47, 0x00, 0x00, 0x00,
    0x52, 0x53, 0x50, 0x4C, 0x4D, 0x48, 0x01, 0x45, 0x57, 0x4E, 0x51, 0x4A, 0x37, 0x49, 0x46, 0x00,
    0x00, 0x00, 0x00, 0x41,
};

struct Ioc3Ps2 {
    HidDev        base{};
    uintptr_t     mmio = 0;
    KeyboardState kbd{};
    bool          set2_break = false;
    uint8_t       mouse_pkt[3]{};
    uint8_t       mouse_idx = 0;
    uint8_t       mouse_btns = 0;
};

Ioc3Ps2 g_ioc3_ps2{};

inline uint32_t r32(uintptr_t b, uintptr_t o) { return *reinterpret_cast<const volatile uint32_t*>(b + o); }
inline void w32(uintptr_t b, uintptr_t o, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(b + o) = v; }

void write_kbd(uintptr_t mmio, uint8_t b) {
    for (uint32_t i = 0; i < 10000u; ++i) {
        if ((r32(mmio, kKmCsr) & kCsrKWrtPend) == 0u) break;
    }
    w32(mmio, kKWd, b);
}

void write_mouse(uintptr_t mmio, uint8_t b) {
    for (uint32_t i = 0; i < 10000u; ++i) {
        if ((r32(mmio, kKmCsr) & kCsrMWrtPend) == 0u) break;
    }
    w32(mmio, kMWd, b);
}

void feed_set2_byte(Ioc3Ps2& d, uint8_t b, const EventSink& sink) {
    if (b == 0xF0u) {
        d.set2_break = true;
        return;
    }
    if (b == 0xE0u || b == 0xE1u) {
        d.kbd.feed_set1(b, sink);
        return;
    }
    const uint8_t s1 = (b < sizeof(kSet2ToSet1)) ? kSet2ToSet1[b] : 0u;
    const bool brk = d.set2_break;
    d.set2_break = false;
    if (s1 != 0u) d.kbd.feed_set1(brk ? static_cast<uint8_t>(s1 | 0x80u) : s1, sink);
}

void feed_mouse_byte(HidDev* self, uint8_t b, const EventSink& sink) {
    auto* d = reinterpret_cast<Ioc3Ps2*>(self);
    if (d->mouse_idx == 0u && (b & 0x08u) == 0u) return; // Sync on bit 3
    d->mouse_pkt[d->mouse_idx++] = b;
    if (d->mouse_idx < 3u) return;
    d->mouse_idx = 0u;

    const uint8_t b0 = d->mouse_pkt[0];
    int16_t dx = static_cast<int16_t>(d->mouse_pkt[1]) - ((b0 & 0x10u) ? 256 : 0);
    int16_t dy = static_cast<int16_t>(d->mouse_pkt[2]) - ((b0 & 0x20u) ? 256 : 0);
    dy = static_cast<int16_t>(-dy); // PS/2 +Y is up; InputEvent +Y is down
    const uint8_t btns = b0 & 0x07u;

    if (sink.push_mouse) {
        if (dx != 0) sink.push_mouse(sink.ctx, abi::InputEvent{static_cast<uint16_t>(abi::InputEvType::kRel), 0u, dx, 0, 0, 0});
        if (dy != 0) sink.push_mouse(sink.ctx, abi::InputEvent{static_cast<uint16_t>(abi::InputEvType::kRel), 1u, dy, 0, 0, 0});
        const uint8_t diff = static_cast<uint8_t>(btns ^ d->mouse_btns);
        for (uint16_t bit = 0; bit < 3u; ++bit) {
            if (diff & (1u << bit)) {
                sink.push_mouse(sink.ctx, abi::InputEvent{
                    static_cast<uint16_t>(abi::InputEvType::kBtn), bit, (btns & (1u << bit)) ? 1 : 0, 0, 0, 0});
            }
        }
        d->mouse_btns = btns;
        if (dx != 0 || dy != 0 || diff != 0) {
            sink.push_mouse(sink.ctx, abi::InputEvent{static_cast<uint16_t>(abi::InputEvType::kSync), 0u, 0, 0, 0, 0});
        }
    }
}

void feed_scancode(HidDev* self, uint8_t sc, const EventSink& sink) {
    reinterpret_cast<Ioc3Ps2*>(self)->kbd.feed_set1(sc, sink);
}

void poll_hw(HidDev* self, abi::IoRing& /*ring*/, const EventSink& sink) {
    auto* d = reinterpret_cast<Ioc3Ps2*>(self);
    for (int iter = 0; iter < 8; ++iter) {
        const uint32_t kr = r32(d->mmio, kKRd);
        const uint32_t mr = r32(d->mmio, kMRd);
        bool any = false;
        if (kr & kRdValid0) { feed_set2_byte(*d, static_cast<uint8_t>(kr & 0xFFu), sink); any = true; }
        if (kr & kRdValid1) { feed_set2_byte(*d, static_cast<uint8_t>((kr >> 8) & 0xFFu), sink); any = true; }
        if (kr & kRdValid2) { feed_set2_byte(*d, static_cast<uint8_t>((kr >> 16) & 0xFFu), sink); any = true; }
        if (mr & kRdValid0) { feed_mouse_byte(self, static_cast<uint8_t>(mr & 0xFFu), sink); any = true; }
        if (mr & kRdValid1) { feed_mouse_byte(self, static_cast<uint8_t>((mr >> 8) & 0xFFu), sink); any = true; }
        if (mr & kRdValid2) { feed_mouse_byte(self, static_cast<uint8_t>((mr >> 16) & 0xFFu), sink); any = true; }
        if (!any) break;
    }
}

} // namespace

HidDev* probe_ioc3_ps2_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    const uintptr_t mmio = abi::pci_bar_va(pinfo, 0);
    if (pinfo.vendor != abi::kPciVendSgi || pinfo.device != abi::kPciDevSgiIoc3 || mmio == 0) return nullptr;

    g_ioc3_ps2 = Ioc3Ps2{};
    g_ioc3_ps2.mmio = mmio;

    // Enable 3-byte clamping on both PS/2 ports and enable keyboard/mouse data reporting.
    w32(mmio, kKmCsr, kCsrKClampThree | kCsrMClampThree);
    (void)r32(mmio, kKRd);
    (void)r32(mmio, kMRd);
    write_kbd(mmio, 0xF4u);   // Enable keyboard scanning
    write_mouse(mmio, 0xF4u); // Enable mouse data reporting

    g_ioc3_ps2.base.name            = "ioc3-ps2";
    g_ioc3_ps2.base.hw_present      = true;
    g_ioc3_ps2.base.poll_ms         = 10u;
    g_ioc3_ps2.base.poll_hw         = poll_hw;
    g_ioc3_ps2.base.feed_scancode   = feed_scancode;
    g_ioc3_ps2.base.feed_mouse_byte = feed_mouse_byte;

    usr::KlogLine(ring).s("[ioc3-ps2] SGI Octane IOC3 PS/2 keyboard & mouse ready");
    return &g_ioc3_ps2.base;
}

} // namespace hid
