// HID input device discovery and driver probe dispatcher
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/usb_hid.h"
#include "drivers/hid_drv.h"
#include "common/pci_client.h"
#include "common/read_all.h"

namespace hid {
namespace {

struct CompositeHidDev {
    HidDev  base{};
    HidDev* primary = nullptr;
    HidDev* secondary = nullptr;
};

CompositeHidDev g_composite{};

uint32_t composite_arm(HidDev* self) {
    auto* c = reinterpret_cast<CompositeHidDev*>(self);
    return (c->primary && c->primary->arm) ? c->primary->arm(c->primary) : 0u;
}

void composite_poll_hw(HidDev* self, abi::IoRing& ring, const EventSink& sink) {
    auto* c = reinterpret_cast<CompositeHidDev*>(self);
    if (c->primary && c->primary->poll_hw) c->primary->poll_hw(c->primary, ring, sink);
    if (c->secondary && c->secondary->poll_hw) c->secondary->poll_hw(c->secondary, ring, sink);
}

void composite_feed_scancode(HidDev* self, uint8_t sc, const EventSink& sink) {
    auto* c = reinterpret_cast<CompositeHidDev*>(self);
    if (c->primary && c->primary->feed_scancode) c->primary->feed_scancode(c->primary, sc, sink);
}

void composite_feed_mouse_byte(HidDev* self, uint8_t b, const EventSink& sink) {
    auto* c = reinterpret_cast<CompositeHidDev*>(self);
    if (c->primary && c->primary->feed_mouse_byte) c->primary->feed_mouse_byte(c->primary, b, sink);
}

HidDev* wrap_with_secondary(HidDev* primary, HidDev* secondary) {
    if (!secondary) return primary;
    if (!primary) return secondary;
    g_composite = CompositeHidDev{};
    g_composite.primary = primary;
    g_composite.secondary = secondary;
    g_composite.base.ps2_aux         = primary->ps2_aux;
    g_composite.base.name            = primary->name;
    g_composite.base.hw_present      = primary->hw_present || secondary->hw_present;
    g_composite.base.kbd_irq         = primary->kbd_irq;
    g_composite.base.mouse_irq       = primary->mouse_irq;
    if (primary->poll_ms && secondary->poll_ms) {
        g_composite.base.poll_ms = primary->poll_ms < secondary->poll_ms ? primary->poll_ms : secondary->poll_ms;
    } else {
        g_composite.base.poll_ms = primary->poll_ms ? primary->poll_ms : secondary->poll_ms;
    }
    g_composite.base.event           = primary->event;
    g_composite.base.arm             = primary->arm ? composite_arm : nullptr;
    g_composite.base.poll_hw         = composite_poll_hw;
    g_composite.base.feed_scancode   = composite_feed_scancode;
    g_composite.base.feed_mouse_byte = composite_feed_mouse_byte;
    return &g_composite.base;
}

} // namespace

HidDev* probe_hid(abi::IoRing& ring) {
    // 0. Prefer an input driver that runs in a process of its own (/ext2/drv/virtio-input-drv).
    if (HidDev* ipc = probe_hid_ipc(ring)) return ipc;

    HidDev* primary = nullptr;
    // 1. Scan /dev/pci for VirtIO-Input (1af4:1052) or SGI Octane IOC3 PS/2 (10a9:0003).
    {
        usr::Vec<char> pbuf;
        if (usr::read_all(ring, "/dev/pci", pbuf)) {
            usr::for_each_pci_row(pbuf.data(), [&](const usr::PciRow& r) {
                const bool is_virtio = (r.vendor == abi::kPciVendVirtio && r.device == abi::kPciDevVirtioInpModern);
                const bool is_ioc3   = (r.vendor == abi::kPciVendSgi && r.device == abi::kPciDevSgiIoc3);
                if (!is_virtio && !is_ioc3) return true;
                abi::PciDevInfo pinfo{};
                if (usr::pci_map(ring, r.bdf, &pinfo) == 0) {
                    if (HidDev* d = is_virtio ? probe_virtio_input_pci(ring, pinfo) : probe_ioc3_ps2_pci(ring, pinfo)) {
                        primary = d;
                        return false;
                    }
                }
                return true;
            });
        }
    }
    // 2. Platform handheld gamepad (RK3326 / R36S) or USB / PS/2.
    if (!primary) primary = probe_rk_gamepad(ring);
    if (!primary) primary = usb::probe_usb_hid(ring);
    if (!primary) primary = probe_ps2(ring);

    // 3. Also attach HID-over-I2C devices (modern laptop Precision Touchpads) alongside keyboard/USB/PS/2.
    HidDev* i2c_hid = probe_i2c_hid(ring);
    return wrap_with_secondary(primary, i2c_hid);
}

} // namespace hid
