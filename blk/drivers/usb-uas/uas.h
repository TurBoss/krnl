// USB Attached SCSI (UAS) block driver interface
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/usb_client.h"
#include "drivers/blk_drv.h"

namespace blk {

// Whether the device can be driven by UAS here; `cfg` is its selected configuration.
bool uas_suitable(const abi::UsbDevInfo& info, const uint8_t* cfg, const usb::UsbUasFunction& fn);
// Null without a usable disk; the interface is free again then.
BlkDev* open_uas_disk(const abi::UsbDevInfo& info, const usb::UsbUasFunction& fn);

} // namespace blk
