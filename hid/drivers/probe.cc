// HID input device discovery and driver probe dispatcher
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/usb_hid.h"
#include "drivers/hid_drv.h"
#include "common/read_all.h"

namespace hid {
namespace {

uint16_t parse_hex_n(const char* s, int digs) {
    uint16_t v = 0;
    for (int i = 0; i < digs; ++i) {
        const char c = s[i];
        uint16_t d = 0;
        if (c >= '0' && c <= '9') d = static_cast<uint16_t>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<uint16_t>(10 + c - 'a');
        else if (c >= 'A' && c <= 'F') d = static_cast<uint16_t>(10 + c - 'A');
        v = static_cast<uint16_t>((v << 4) | d);
    }
    return v;
}

} // namespace

HidDev* probe_hid(abi::IoRing& ring) {
    // 0. Prefer an input driver that runs in a process of its own (/ext2/drv/virtio-input-drv).
    if (HidDev* ipc = probe_hid_ipc(ring)) return ipc;

    // 1. Scan /dev/pci for VirtIO-Input (1af4:1052).
    {
        usr::Vec<char> pbuf;
        if (usr::read_all(ring, "/dev/pci", pbuf)) {
            const char* p = pbuf.data();
            while (*p != '\0') {
                const char* ln = p;
                while (*p != '\0' && *p != '\n') ++p;
                const size_t ll = static_cast<size_t>(p - ln);
                if (*p == '\n') ++p;
                if (ll < 17 || ln[2] != ':' || ln[5] != '.' || ln[12] != ':') continue;
                const uint16_t vend = parse_hex_n(ln + 8, 4);
                const uint16_t did  = parse_hex_n(ln + 13, 4);
                if (vend == abi::kPciVendVirtio && did == abi::kPciDevVirtioInpModern) {
                    const uint8_t bus  = static_cast<uint8_t>(parse_hex_n(ln, 2));
                    const uint8_t slot = static_cast<uint8_t>(parse_hex_n(ln + 3, 2));
                    const uint8_t func = static_cast<uint8_t>(ln[6] - '0');
                    abi::PciDevInfo pinfo{};
                    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0,
                                               reinterpret_cast<uintptr_t>(&pinfo),
                                               sizeof(pinfo), 3, 109);
                    q.aux[0] = abi::pci_encode_bdf(bus, slot, func);
                    if (usr::ring_call(ring, q) == 0 && pinfo.present) {
                        if (HidDev* d = probe_virtio_input_pci(ring, pinfo)) return d;
                    }
                }
            }
        }
    }
    // 2. USB, next to the i8042 PS/2 keyboard and mouse.
    if (HidDev* d = usb::probe_usb_hid(ring)) return d;
    return probe_ps2(ring);
}

} // namespace hid
