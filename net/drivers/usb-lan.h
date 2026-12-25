// Microchip (SMSC) USB Ethernet: what the LAN95xx and LAN78xx have in common
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/usb-net.h"

namespace net {

// 32-bit registers through vendor requests
bool lan_read(UsbNet* d, uint16_t reg, uint32_t* value);
bool lan_write(UsbNet* d, uint16_t reg, uint32_t value);
bool lan_update(UsbNet* d, uint16_t reg, uint32_t clear, uint32_t set);
bool lan_wait_clear(UsbNet* d, uint16_t reg, uint32_t bits);

// Reopening the host pipes resets their sequence numbers: the same for those of the device
bool lan_sync_endpoints(UsbNet* d);
// Bytes per receive transfer, at most `want`, in whole packets
uint32_t lan_burst(const UsbNet* d, uint32_t want);

// MAC address: device tree, else what the chip loaded from its EEPROM, else a generated one. Writes the registers.
bool lan_set_address(UsbNet* d, uint16_t reg_low, uint16_t reg_high);
bool lan_program_address(UsbNet* d, uint16_t reg_low, uint16_t reg_high, uint32_t high_flags = 0);

struct LanMii {
    uint16_t access, data; // registers
};
struct LanLink {
    uint16_t mbps = 0; // 0 without link
    bool full = false, pause = false, pause_rx = false; // pause: in both directions, pause_rx: only the partner sends it
};
bool lan_phy_read(UsbNet* d, LanMii mii, uint16_t reg, uint16_t* value);
bool lan_phy_write(UsbNet* d, LanMii mii, uint16_t reg, uint16_t value);
// Resets the internal PHY and negotiates again.
bool lan_phy_start(UsbNet* d, LanMii mii, bool gigabit);
bool lan_phy_link(UsbNet* d, LanMii mii, bool gigabit, LanLink* link);

// Frames of a transfer: header, frame with FCS, padding to 4 bytes
struct LanRxFormat {
    uint32_t header, len_mask, len_shift, errors;
};
bool lan_rx_next(const LanRxFormat& f, const uint8_t* data, UsbNetRx* rx, const uint8_t** frame, uint32_t* len);

} // namespace net
