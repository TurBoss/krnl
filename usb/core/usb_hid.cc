// USB HID class driver: keyboards, mice, tablets, touch screens and pens
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/usb_hid.h"
#include "common/mem.h"
#include "core/hid_input.h"

namespace usb {
namespace {

struct HidIface {
    UsbHidEndpoint ep{};
    hid::Input input{};
    usr::Vec<uint8_t> report{}; // packets of the report being received
    HidIface* next = nullptr;
};

struct UsbHidDev {
    hid::HidDev base;
    UsbBus      bus;
    HidIface*   ifaces = nullptr;
    hid::HidDev* ps2_fb = nullptr;
    abi::PciDevInfo pci{};
    uint32_t    pid = 0;
    uint64_t    ports = 0;  // root ports connected when the bus was enumerated
    uint32_t    errors = 0; // consecutive polls with a failed report transfer
};

UsbHidDev g_usb_hid{};

// Boot protocol reports (HID 1.11 appendix B), for devices without a usable descriptor of their own
constexpr uint8_t kBootKeyboard[] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08,
    0x81, 0x02, 0x75, 0x08, 0x95, 0x01, 0x81, 0x01, 0x95, 0x06, 0x26, 0xFF, 0x00, 0x19, 0x00, 0x2A, 0xFF, 0x00, 0x81, 0x00, 0xC0,
};
constexpr uint8_t kBootMouse[] = {
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x03,
    0x81, 0x02, 0x75, 0x05, 0x95, 0x01, 0x81, 0x01, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7F, 0x75, 0x08,
    0x95, 0x02, 0x81, 0x06, 0xC0,
};

int32_t request(UsbHcd* hcd, const UsbHidEndpoint& ep, uint8_t type, uint8_t req, uint16_t value, void* data = nullptr, uint16_t len = 0) {
    return hcd->control_xfer(hcd, ep.dev_addr, ep.speed, ep.ep0_max_pkt, make_setup(type, req, value, ep.iface_num, len), data, len);
}

bool read_descriptor(UsbHcd* hcd, HidIface* h) {
    const uint16_t len = h->ep.report_desc;
    usr::Vec<uint8_t> desc;
    if (!len || !desc.resize(len)) return false;
    const int32_t n = request(hcd, h->ep, 0x81u, kReqGetDescriptor, kDescHidReport << 8, desc.data(), len);
    return n == len && h->input.init(desc.data(), len);
}

bool start_iface(UsbHcd* hcd, HidIface* h) {
    const uint8_t boot = h->ep.boot;
    const bool own = read_descriptor(hcd, h);
    if (!own && !(boot == kProtoKeyboard && h->input.init(kBootKeyboard, sizeof(kBootKeyboard))) &&
        !(boot == kProtoMouse && h->input.init(kBootMouse, sizeof(kBootMouse)))) return false;
    // Only boot interfaces have two protocols; reports on changes alone may be refused.
    if (boot) (void)request(hcd, h->ep, 0x21u, kReqHidSetProtocol, own ? 1u : 0u);
    (void)request(hcd, h->ep, 0x21u, kReqHidSetIdle, 0u);
    return true;
}

void drop_ifaces(UsbHidDev* d) {
    while (HidIface* h = d->ifaces) {
        d->ifaces = h->next;
        usr::destroy(h);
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
    HidIface** tail = &d->ifaces;
    for (const UsbHidEndpoint& ep : d->bus.hid) {
        auto* h = usr::make<HidIface>();
        if (!h) break;
        h->ep = ep;
        if (!hcd->intr_in || !start_iface(hcd, h)) {
            usr::destroy(h);
            continue;
        }
        *tail = h;
        tail = &h->next;
    }
    return d->ifaces != nullptr;
}

// Starts over when a device was plugged in, or when one stopped answering because it was removed or its port was
// handed to another controller.
void check_bus(UsbHidDev* d, abi::IoRing& ring, const hid::EventSink& sink) {
    UsbHcd* hcd = d->bus.hcd;
    if (!hcd) {
        if (++d->errors >= 500u) (void)start(d, ring);
    } else {
        const uint64_t now = usb_connected_ports(hcd);
        const bool added = (now & ~d->ports) != 0u;
        d->ports &= now;
        if (!added && d->errors < 4u) return;
        for (HidIface* h = d->ifaces; h; h = h->next) h->input.release(sink);
        drop_ifaces(d);
        close_controller(hcd);
        (void)start(d, ring);
    }
    if (d->bus.hcd) keep_controller(d->bus.hcd, "hid-srv");
}

// Takes the packets that have arrived; false if the device does not answer.
bool poll_iface(UsbHcd* hcd, HidIface* h, const hid::EventSink& sink) {
    for (uint32_t packets = 0; packets < 64u; ++packets) {
        const size_t have = h->report.size();
        if (!h->report.resize(have + h->ep.max_pkt)) return true;
        const int32_t n = hcd->intr_in(hcd, h->ep.dev_addr, h->ep.speed, h->ep.ep_num, h->ep.max_pkt, &h->ep.toggle,
                                       h->report.data() + have, h->ep.max_pkt);
        (void)h->report.resize(n > 0 ? have + static_cast<size_t>(n) : n < 0 ? 0u : have);
        if (n <= 0) return n == 0;
        // A long report comes in several packets. A short packet ends it, too.
        if (n == h->ep.max_pkt && h->report.size() < h->input.map().report_bytes(h->report[0])) continue;
        h->input.report(h->report.data(), h->report.size(), sink);
        h->report.clear();
    }
    return true;
}

void usb_hid_poll_hw(hid::HidDev* self, abi::IoRing& ring, const hid::EventSink& sink) {
    auto* d = reinterpret_cast<UsbHidDev*>(self);
    // Always poll PS/2 i8042 alongside USB HID so both PS/2 and USB keyboards/mice work.
    if (d->ps2_fb && d->ps2_fb->poll_hw) {
        d->ps2_fb->poll_hw(d->ps2_fb, ring, sink);
    }
    check_bus(d, ring, sink);
    bool failed = false;
    for (HidIface* h = d->ifaces; h; h = h->next) failed |= !poll_iface(d->bus.hcd, h, sink);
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
        drop_ifaces(&d);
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
    for (const HidIface* h = g_usb_hid.ifaces; h; h = h->next) {
        if (kbd_addr && !*kbd_addr && h->input.keyboard()) *kbd_addr = h->ep.dev_addr;
        if (mouse_addr && !*mouse_addr && h->input.pointer()) *mouse_addr = h->ep.dev_addr;
    }
    if (dev_count) *dev_count = g_usb_hid.bus.dev_count;
}

} // namespace usb
