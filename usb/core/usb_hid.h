// USB HID class driver entry point
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/hid_drv.h"

namespace usb {

// Serves the HID interfaces of all USB devices, also those plugged in later, next to a PS/2 keyboard and mouse.
// Null without a USB controller.
hid::HidDev* probe_usb_hid(abi::IoRing& ring);

} // namespace usb
