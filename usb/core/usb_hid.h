// Generic USB HID class driver interface
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/usb.h"
#include "drivers/hid_drv.h"

namespace usb {

// Probe an OHCI (0x10), UHCI (0x00), or EHCI (0x20) PCI controller, enumerate its root ports,
// and return a hid::HidDev* driving any attached USB HID Boot Keyboard and/or Boot Mouse.
hid::HidDev* probe_usb_hid_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo);

// Query discovered USB HID device counts/addresses on the active USB HID driver.
void usb_hid_info(const hid::HidDev* dev, uint8_t* kbd_addr, uint8_t* mouse_addr, uint8_t* dev_count);

} // namespace usb
