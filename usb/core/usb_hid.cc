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
    uint8_t     prev_mods = 0;
    uint8_t     prev_btns = 0;
    hid::HidDev* ps2_fb = nullptr;
    abi::PciDevInfo pci{};
    uint32_t    pid = 0;
    uint64_t    ports = 0;  // root ports connected when the bus was enumerated
    uint32_t    errors = 0; // consecutive polls with a failed report transfer
};

UsbHidDev g_usb_hid{};

uint16_t usb_usage_to_set1(uint8_t usage) {
    // Letters A-Z (0x04..0x1D) -> PS/2 Set-1 scancodes
    static constexpr uint8_t kAlpha[26] = {
        30,48,46,32,18,33,34,35,23,36,37,38,50,49,24,25,16,19,31,20,22,47,17,45,21,44
    };
    if (usage >= 0x04u && usage <= 0x1Du) return kAlpha[usage - 0x04u];
    if (usage >= 0x1Eu && usage <= 0x27u) return static_cast<uint16_t>(2u + (usage - 0x1Eu)); // 1..0
    if (usage >= 0x3Au && usage <= 0x43u) return static_cast<uint16_t>(59u + (usage - 0x3Au)); // F1..F10
    switch (usage) {
        case 0x28u: return 28u; // Return
        case 0x29u: return 1u;  // Escape
        case 0x2Au: return 14u; // Backspace
        case 0x2Bu: return 15u; // Tab
        case 0x2Cu: return 57u; // Space
        case 0x2Du: return 12u; // -
        case 0x2Eu: return 13u; // =
        case 0x2Fu: return 26u; // [
        case 0x30u: return 27u; // ]
        case 0x31u: return 43u; // backslash
        case 0x33u: return 39u; // ;
        case 0x34u: return 40u; // '
        case 0x35u: return 41u; // `
        case 0x36u: return 51u; // ,
        case 0x37u: return 52u; // .
        case 0x38u: return 53u; // /
        case 0x44u: return 87u; // F11
        case 0x45u: return 88u; // F12
        case 0x49u: return 82u; // Insert
        case 0x4Au: return 71u; // Home
        case 0x4Bu: return 73u; // PageUp
        case 0x4Cu: return 83u; // Delete
        case 0x4Du: return 79u; // End
        case 0x4Eu: return 81u; // PageDown
        case 0x4Fu: return 77u; // Right
        case 0x50u: return 75u; // Left
        case 0x51u: return 80u; // Down
        case 0x52u: return 72u; // Up
        default:    return usage;
    }
}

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

bool start(UsbHidDev* d, abi::IoRing& ring) {
    d->bus = UsbBus{};
    d->errors = 0;
    UsbHcd* hcd = open_controller(ring, d->pci, d->pid);
    if (!hcd) return false;
    (void)enumerate_bus(hcd, ring, &d->bus);
    d->bus.hcd = hcd;
    d->ports = usb_connected_ports(hcd);
    return d->bus.kbd.present || d->bus.mouse.present;
}

// Starts over when a device was plugged in, or when one stopped answering because it was removed or its port was
// handed to another controller.
void check_bus(UsbHidDev* d, abi::IoRing& ring) {
    UsbHcd* hcd = d->bus.hcd;
    if (!hcd) {
        if (++d->errors >= 500u) (void)start(d, ring);
    } else {
        const uint64_t now = usb_connected_ports(hcd);
        const bool added = (now & ~d->ports) != 0u;
        d->ports &= now;
        if (!added && d->errors < 4u) return;
        close_controller(hcd);
        (void)start(d, ring);
    }
    if (d->bus.hcd) keep_controller(d->bus.hcd, "hid-srv");
}

void usb_hid_poll_hw(hid::HidDev* self, abi::IoRing& ring, const hid::EventSink& sink) {
    auto* d = reinterpret_cast<UsbHidDev*>(self);
    // Always poll PS/2 i8042 alongside USB HID so both PS/2 and USB keyboards/mice work.
    if (d->ps2_fb && d->ps2_fb->poll_hw) {
        d->ps2_fb->poll_hw(d->ps2_fb, ring, sink);
    }
    check_bus(d, ring);
    UsbHcd* hcd = d->bus.hcd;
    if (!hcd || !hcd->intr_in) return;
    bool failed = false;

    // 1. Poll USB Boot Keyboard (8-byte report: [mods, reserved, key0..key5])
    if (d->bus.kbd.present) {
        uint8_t rep[8]{};
        const int32_t n = hcd->intr_in(hcd, d->bus.kbd.dev_addr, d->bus.kbd.speed,
                                       d->bus.kbd.ep_num, d->bus.kbd.max_pkt,
                                       &d->bus.kbd.toggle, rep, 8u);
        failed |= n < 0;
        if (n >= 8) {
            const uint8_t mods = rep[0];
            const bool shift = (mods & 0x22u) != 0u;
            uint8_t kmods = 0u;
            if (mods & 0x22u) kmods |= abi::kModShift;
            if (mods & 0x11u) kmods |= abi::kModCtrl;
            if (mods & 0x44u) kmods |= abi::kModAlt;
            // Modifier key press/release transitions (Ctrl, Shift, Alt)
            static constexpr uint8_t kModBits[6] = {0x01u, 0x02u, 0x04u, 0x10u, 0x20u, 0x40u};
            static constexpr uint16_t kModSc[6]  = {29u,   42u,   56u,   29u,   54u,   56u};
            const uint8_t mod_diff = mods ^ d->prev_mods;
            if (mod_diff != 0u && sink.push_kbd) {
                for (int m = 0; m < 6; ++m) {
                    if (mod_diff & kModBits[m]) {
                        abi::InputEvent iev{};
                        iev.type  = static_cast<uint16_t>(abi::InputEvType::kKey);
                        iev.code  = kModSc[m];
                        iev.value = (mods & kModBits[m]) ? 1 : 0;
                        iev.mods  = kmods;
                        sink.push_kbd(sink.ctx, iev);
                    }
                }
            }
            d->prev_mods = mods;
            // Key releases (was in prev_keys, no longer in rep[2..7])
            for (int i = 0; i < 6; ++i) {
                const uint8_t k = d->prev_keys[i];
                if (k == 0u) continue;
                bool still_down = false;
                for (int j = 0; j < 6; ++j) {
                    if (rep[2 + j] == k) { still_down = true; break; }
                }
                if (!still_down && sink.push_kbd) {
                    abi::InputEvent iev{};
                    iev.type  = static_cast<uint16_t>(abi::InputEvType::kKey);
                    iev.code  = usb_usage_to_set1(k);
                    iev.value = 0;
                    iev.ascii = usb_hid_to_ascii(k, shift);
                    iev.mods  = kmods;
                    sink.push_kbd(sink.ctx, iev);
                }
            }
            // Key presses (in rep[2..7], was not in prev_keys)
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
                    iev.code  = usb_usage_to_set1(k);
                    iev.value = 1;
                    iev.ascii = usb_hid_to_ascii(k, shift);
                    iev.mods  = kmods;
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
        failed |= n < 0;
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
    d->errors = failed ? d->errors + 1u : 0u;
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

hid::HidDev* probe_usb_hid_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo, uint32_t pid) {
    UsbHidDev& d = g_usb_hid;
    d = UsbHidDev{};
    d.pci = pinfo;
    d.pid = pid;
    if (!start(&d, ring)) {
        close_controller(d.bus.hcd);
        d.bus = UsbBus{};
        return nullptr;
    }
    keep_controller(d.bus.hcd, "hid-srv");

    d.ps2_fb               = hid::probe_ps2(ring);
    d.base.name            = d.bus.hcd->name;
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
