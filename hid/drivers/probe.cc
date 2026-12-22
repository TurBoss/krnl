// HID input device discovery and driver probe dispatcher
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/usb_hid.h"
#include "drivers/hid_drv.h"
#include "common/pci_client.h"
#include "common/read_all.h"

namespace hid {

HidDev* probe_hid(abi::IoRing& ring) {
    // 0. Prefer an input driver that runs in a process of its own (/ext2/drv/virtio-input-drv).
    if (HidDev* ipc = probe_hid_ipc(ring)) return ipc;

    // 1. Scan /dev/pci for VirtIO-Input (1af4:1052) or SGI Octane IOC3 PS/2 (10a9:0003).
    {
        usr::Vec<char> pbuf;
        HidDev* found = nullptr;
        if (usr::read_all(ring, "/dev/pci", pbuf)) {
            usr::for_each_pci_row(pbuf.data(), [&](const usr::PciRow& r) {
                const bool is_virtio = (r.vendor == abi::kPciVendVirtio && r.device == abi::kPciDevVirtioInpModern);
                const bool is_ioc3   = (r.vendor == abi::kPciVendSgi && r.device == abi::kPciDevSgiIoc3);
                if (!is_virtio && !is_ioc3) return true;
                abi::PciDevInfo pinfo{};
                if (usr::pci_map(ring, r.bdf, &pinfo) == 0) {
                    if (HidDev* d = is_virtio ? probe_virtio_input_pci(ring, pinfo) : probe_ioc3_ps2_pci(ring, pinfo)) {
                        found = d;
                        return false;
                    }
                }
                return true;
            });
        }
        if (found) return found;
    }
    // 2. Platform handheld gamepad (RK3326 / R36S) or USB / PS/2.
    if (HidDev* pad = probe_rk_gamepad(ring)) return pad;
    if (HidDev* d = usb::probe_usb_hid(ring)) return d;
    return probe_ps2(ring);
}

} // namespace hid
