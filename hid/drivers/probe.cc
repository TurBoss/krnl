// HID input device discovery and driver probe dispatcher
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/usb_hid.h"
#include "drivers/hid_drv.h"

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
    // 0. Prefer an already-running isolated USB HID driver (e.g. /ext2/drv/xhci-drv).
    if (HidDev* ipc = probe_hid_ipc(ring)) return ipc;

    // 1. Scan /dev/pci for VirtIO-Input (1af4:1052).
    const int32_t pfd = usr::p9_open(ring, "/dev/pci", abi::kOpenRead);
    if (pfd >= 0) {
        static char pbuf[8192]{};
        const int32_t pn = usr::p9_read(ring, pfd, pbuf, sizeof(pbuf) - 1);
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(pfd), 0, 0, 0, 108));
        if (pn > 0) {
            pbuf[pn] = '\0';
            const char* p = pbuf;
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
                // Class-based USB host controller discovery (cls=0c:03: UHCI/OHCI/EHCI/xHCI).
                for (size_t k = 17; k + 9 <= ll; ++k) {
                    if (ln[k] == 'c' && ln[k + 1] == 'l' && ln[k + 2] == 's' && ln[k + 3] == '=' &&
                        ln[k + 4] == '0' && ln[k + 5] == 'c' && ln[k + 6] == ':' &&
                        ln[k + 7] == '0' && ln[k + 8] == '3') {
                        const uint8_t bus  = static_cast<uint8_t>(parse_hex_n(ln, 2));
                        const uint8_t slot = static_cast<uint8_t>(parse_hex_n(ln + 3, 2));
                        const uint8_t func = static_cast<uint8_t>(ln[6] - '0');
                        abi::PciDevInfo pinfo{};
                        abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0,
                                                   reinterpret_cast<uintptr_t>(&pinfo),
                                                   sizeof(pinfo), 3, 109);
                        q.aux[0] = abi::pci_encode_bdf(bus, slot, func);
                        if (usr::ring_call(ring, q) == 0 && pinfo.present) {
                            if (pinfo.prog_if == usb::kProgIfXhci) {
                                if (HidDev* d = probe_xhci_pci(ring, pinfo)) return d;
                            } else {
                                if (HidDev* d = usb::probe_usb_hid_pci(ring, pinfo)) return d;
                            }
                        }
                        break;
                    }
                }
            }
        }
    }
    // 2. Fallback to i8042 PS/2 keyboard + mouse driver.
    return probe_ps2(ring);
}

} // namespace hid
