// Generic USB HID boot-protocol keyboard and mouse class driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/usb_hid.h"

namespace usb {
namespace {

struct UsbHidDev {
    hid::HidDev base;
    UsbBus      bus;
    uint8_t     prev_keys[6]{};
    uint8_t     prev_btns = 0;
    hid::HidDev* ps2_fb = nullptr;
};

UsbHidDev g_usb_hid{};

uint8_t usb_hid_to_ascii(uint8_t usage, bool shift) {
    if (usage >= 0x04u && usage <= 0x1Du) {
        return static_cast<uint8_t>((shift ? 'A' : 'a') + (usage - 0x04u));
    }
    static constexpr char kNum[]  = "1234567890";
    static constexpr char kNumS[] = "!@#$%^&*()";
    if (usage >= 0x1Eu && usage <= 0x27u) {
        return static_cast<uint8_t>((shift ? kNumS : kNum)[usage - 0x1Eu]);
    }
    switch (usage) {
        case 0x28u: return '\n';
        case 0x29u: return 0x1Bu; // Esc
        case 0x2Au: return '\b';
        case 0x2Bu: return '\t';
        case 0x2Cu: return ' ';
        case 0x2Du: return shift ? '_' : '-';
        case 0x2Eu: return shift ? '+' : '=';
        case 0x2Fu: return shift ? '{' : '[';
        case 0x30u: return shift ? '}' : ']';
        case 0x31u: return shift ? '|' : '\\';
        case 0x33u: return shift ? ':' : ';';
        case 0x34u: return shift ? '"' : '\'';
        case 0x35u: return shift ? '~' : '`';
        case 0x36u: return shift ? '<' : ',';
        case 0x37u: return shift ? '>' : '.';
        case 0x38u: return shift ? '?' : '/';
        default:    return 0u;
    }
}

void usb_hid_poll_hw(hid::HidDev* self, abi::IoRing& /*ring*/, const hid::EventSink& sink) {
    auto* d = reinterpret_cast<UsbHidDev*>(self);
    UsbHcd* hcd = d->bus.hcd;
    if (!hcd || !hcd->intr_in) return;

    // 1. Poll USB Boot Keyboard (8-byte report: [mods, reserved, key0..key5])
    if (d->bus.kbd.present) {
        uint8_t rep[8]{};
        const int32_t n = hcd->intr_in(hcd, d->bus.kbd.dev_addr, d->bus.kbd.speed,
                                       d->bus.kbd.ep_num, d->bus.kbd.max_pkt,
                                       &d->bus.kbd.toggle, rep, 8u);
        if (n >= 8) {
            const uint8_t mods = rep[0];
            const bool shift = (mods & 0x22u) != 0u;
            for (int i = 0; i < 6; ++i) {
                const uint8_t k = rep[2 + i];
                if (k == 0u) continue;
                bool was_down = false;
                for (int j = 0; j < 6; ++j) {
                    if (d->prev_keys[j] == k) { was_down = true; break; }
                }
                if (!was_down && sink.push_kbd) {
                    abi::InputEvent iev{};
                    iev.type  = static_cast<uint16_t>(abi::InputEvType::kKey);
                    iev.code  = k;
                    iev.value = 1;
                    iev.ascii = usb_hid_to_ascii(k, shift);
                    sink.push_kbd(sink.ctx, iev);
                }
            }
            for (int i = 0; i < 6; ++i) d->prev_keys[i] = rep[2 + i];
        }
    }

    // 2. Poll USB Boot Mouse (3..4-byte report: [buttons, dx, dy, (wheel)])
    if (d->bus.mouse.present) {
        uint8_t rep[8]{};
        const uint16_t rlen = (d->bus.mouse.max_pkt <= 8u) ? d->bus.mouse.max_pkt : 8u;
        const int32_t n = hcd->intr_in(hcd, d->bus.mouse.dev_addr, d->bus.mouse.speed,
                                       d->bus.mouse.ep_num, d->bus.mouse.max_pkt,
                                       &d->bus.mouse.toggle, rep, rlen);
        if (n >= 3) {
            const uint8_t btns = rep[0] & 0x07u;
            const int8_t dx = static_cast<int8_t>(rep[1]);
            const int8_t dy = static_cast<int8_t>(rep[2]);
            if (sink.push_mouse) {
                if (dx != 0) {
                    abi::InputEvent mev{};
                    mev.type  = static_cast<uint16_t>(abi::InputEvType::kRel);
                    mev.code  = 0;
                    mev.value = dx;
                    sink.push_mouse(sink.ctx, mev);
                }
                if (dy != 0) {
                    abi::InputEvent mev{};
                    mev.type  = static_cast<uint16_t>(abi::InputEvType::kRel);
                    mev.code  = 1;
                    mev.value = dy;
                    sink.push_mouse(sink.ctx, mev);
                }
                for (uint16_t b = 0; b < 3u; ++b) {
                    const uint8_t mask = static_cast<uint8_t>(1u << b);
                    if ((btns & mask) != (d->prev_btns & mask)) {
                        abi::InputEvent bev{};
                        bev.type  = static_cast<uint16_t>(abi::InputEvType::kBtn);
                        bev.code  = b;
                        bev.value = (btns & mask) ? 1 : 0;
                        sink.push_mouse(sink.ctx, bev);
                    }
                }
            }
            d->prev_btns = btns;
        }
    }
}

void usb_hid_feed_scancode(hid::HidDev* self, uint8_t sc, const hid::EventSink& sink) {
    auto* d = reinterpret_cast<UsbHidDev*>(self);
    if (d->ps2_fb && d->ps2_fb->feed_scancode) {
        d->ps2_fb->feed_scancode(d->ps2_fb, sc, sink);
    }
}

void usb_hid_feed_mouse_byte(hid::HidDev* self, uint8_t b, const hid::EventSink& sink) {
    auto* d = reinterpret_cast<UsbHidDev*>(self);
    if (d->ps2_fb && d->ps2_fb->feed_mouse_byte) {
        d->ps2_fb->feed_mouse_byte(d->ps2_fb, b, sink);
    }
}

} // namespace

hid::HidDev* probe_usb_hid_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    UsbHcd* hcd = nullptr;
    if (pinfo.prog_if == kProgIfOhci)      hcd = probe_ohci_pci(ring, pinfo);
    else if (pinfo.prog_if == kProgIfUhci) hcd = probe_uhci_pci(ring, pinfo);
    else if (pinfo.prog_if == kProgIfEhci) hcd = probe_ehci_pci(ring, pinfo);
    else if (pinfo.prog_if == kProgIfXhci) hcd = probe_xhci_pci(ring, pinfo);
    else return nullptr;
    if (!hcd) return nullptr;

    UsbBus bus{};
    if (!enumerate_bus(hcd, ring, &bus)) return nullptr;
    if (!bus.kbd.present && !bus.mouse.present) return nullptr;

    UsbHidDev& d = g_usb_hid;
    d = UsbHidDev{};
    d.bus                  = bus;
    d.ps2_fb               = hid::probe_ps2(ring);
    d.base.name            = hcd->name;
    d.base.hw_present      = true;
    d.base.poll_hw         = usb_hid_poll_hw;
    d.base.feed_scancode   = usb_hid_feed_scancode;
    d.base.feed_mouse_byte = usb_hid_feed_mouse_byte;
    return &d.base;
}

void usb_hid_info(const hid::HidDev* dev, uint8_t* kbd_addr, uint8_t* mouse_addr, uint8_t* dev_count) {
    if (kbd_addr) *kbd_addr = 0;
    if (mouse_addr) *mouse_addr = 0;
    if (dev_count) *dev_count = 0;
    if (!dev || dev != &g_usb_hid.base) return;
    if (kbd_addr) *kbd_addr = g_usb_hid.bus.kbd.present ? g_usb_hid.bus.kbd.dev_addr : 0u;
    if (mouse_addr) *mouse_addr = g_usb_hid.bus.mouse.present ? g_usb_hid.bus.mouse.dev_addr : 0u;
    if (dev_count) *dev_count = g_usb_hid.bus.dev_count;
}

} // namespace usb
