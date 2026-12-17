// USB service client: devices of the service behind the host controller interface
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/usb.h"
#include "core/usb.h"

namespace usb {

// Connects to the USB service, waiting up to `wait_ms` for it if the machine has a USB controller.
bool client_attach(abi::IoRing& ring, uint32_t wait_ms = 0);
abi::IoRing& client_ring(); // of client_attach()
// Changes with the device list; 0 without a service.
uint32_t client_generation();
// Next device with an id above `after`.
bool client_next(uint32_t after, abi::UsbDevInfo* info);

// Access to one device. Control transfers and usb_pipe_*() work as on a controller of its own.
UsbHcd* client_open(const abi::UsbDevInfo& info);
void    client_close(UsbHcd* hcd); // closes its pipes and gives up its interfaces
const UsbDevice& client_device(const UsbHcd* hcd);
bool    client_read_config(UsbHcd* hcd, uint8_t index, usr::Vec<uint8_t>* out);
// The configuration that is selected now.
bool    client_selected_config(const abi::UsbDevInfo& info, usr::Vec<uint8_t>* out);
bool    client_configure(UsbHcd* hcd, uint8_t value); // before any interface is claimed
bool    client_claim(UsbHcd* hcd, uint8_t iface, const char* driver);
// Resets the device through its port and closes its pipes; its interfaces stay claimed, with setting 0.
bool    client_reset(UsbHcd* hcd);
bool    client_present(uint32_t id); // false once the device was unplugged

// To sleep until a transfer completes or a device comes or goes: arm, look at the pipes once more, then wait for
// *client_event() to differ from the value returned (futex or kIpcRecvWakeFutex).
const uint32_t* client_event();
uint32_t client_arm();
// Waits for the event; true if `ms` have passed without one.
bool     client_wait(uint32_t seen, uint32_t ms);

} // namespace usb
