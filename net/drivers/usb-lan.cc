// Microchip (SMSC) USB Ethernet: registers, PHY, MAC address and receive format
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Requests and MII access as in Linux drivers/net/usb/{smsc95xx,lan78xx}.c

#include "drivers/usb-lan.h"
#include "common/random.h"

namespace net {
namespace {

constexpr uint8_t kReqWriteRegister = 0xA0, kReqReadRegister = 0xA1;
constexpr uint32_t kWaitMs = 1000, kFcs = 4;
constexpr uint32_t kMiiBusy = 1u, kMiiWrite = 2u, kPhy = 1u; // address of the internal PHY

// IEEE 802.3 clause 22
constexpr uint16_t kBmcr = 0, kBmsr = 1, kAdvertise = 4, kPartner = 5, kGigControl = 9, kGigStatus = 10;
constexpr uint16_t kBmcrReset = 0x8000, kBmcrNegotiate = 0x1200, kBmsrLink = 0x0004, kBmsrNegotiated = 0x0020;
constexpr uint16_t kAdvAll = 0x01E1, kAdvPause = 0x0400, kAdvPauseAsym = 0x0800, kAdv100Full = 0x0100, kAdv100 = 0x0080, kAdv10Full = 0x0040;
constexpr uint16_t kGigFull = 0x0200, kGigPartnerFull = 0x0800;

bool valid_address(const uint8_t* mac) {
    uint32_t any = 0;
    for (uint32_t i = 0; i < 6u; ++i) any |= mac[i];
    return any && !(mac[0] & 1u);
}

bool mii_transfer(UsbNet* d, LanMii mii, uint16_t reg, uint32_t op) {
    return lan_write(d, mii.access, kPhy << 11 | uint32_t{reg} << 6 | op | kMiiBusy) && lan_wait_clear(d, mii.access, kMiiBusy);
}

} // namespace

bool lan_read(UsbNet* d, uint16_t reg, uint32_t* value) {
    uint8_t buf[4];
    if (usb_net_request(d, 0xC0u, kReqReadRegister, 0u, reg, buf, sizeof(buf)) != sizeof(buf)) return false;
    *value = abi::rd_le32(buf);
    return true;
}

bool lan_write(UsbNet* d, uint16_t reg, uint32_t value) {
    uint8_t buf[4];
    abi::wr_le32(buf, value);
    return usb_net_request(d, 0x40u, kReqWriteRegister, 0u, reg, buf, sizeof(buf)) == sizeof(buf);
}

bool lan_update(UsbNet* d, uint16_t reg, uint32_t clear, uint32_t set) {
    uint32_t v = 0;
    return lan_read(d, reg, &v) && lan_write(d, reg, (v & ~clear) | set);
}

bool lan_wait_clear(UsbNet* d, uint16_t reg, uint32_t bits) {
    for (uint32_t ms = 0;; ++ms) {
        uint32_t v = 0;
        if (!lan_read(d, reg, &v)) return false;
        if (!(v & bits)) return true;
        if (ms >= kWaitMs) return false;
        usb::usb_sleep_ms(*d->ring, 1u);
    }
}

bool lan_sync_endpoints(UsbNet* d) {
    const uint8_t eps[] = {static_cast<uint8_t>(0x80u | d->fn.ep_in), d->fn.ep_out, static_cast<uint8_t>(0x80u | d->fn.ep_notify)};
    for (const uint8_t ep : eps)
        if (usb_net_request(d, 0x02u, usb::kReqClearFeature, 0u, ep) < 0) return false;
    return true;
}

uint32_t lan_burst(const UsbNet* d, uint32_t want) {
    const uint32_t most = want < d->hcd->max_buf ? want : d->hcd->max_buf;
    return most - most % d->fn.max_pkt_in;
}

bool lan_program_address(UsbNet* d, uint16_t reg_low, uint16_t reg_high, uint32_t high_flags) {
    return lan_write(d, reg_low, abi::rd_le32(d->base.mac)) && lan_write(d, reg_high, abi::rd_le16(d->base.mac + 4) | high_flags);
}

bool lan_set_address(UsbNet* d, uint16_t reg_low, uint16_t reg_high) {
    uint8_t* mac = d->base.mac;
    if (!usb_net_dt_address(d) || !valid_address(mac)) {
        uint32_t low = 0, high = 0;
        if (!lan_read(d, reg_low, &low) || !lan_read(d, reg_high, &high)) return false;
        abi::wr_le32(mac, low);
        abi::wr_le16(mac + 4, static_cast<uint16_t>(high));
    }
    if (!valid_address(mac)) {
        if (!usr::wait_random(*d->ring, mac, 6u)) return false;
        mac[0] = static_cast<uint8_t>((mac[0] & ~1u) | 2u); // unicast, locally administered
    }
    return lan_program_address(d, reg_low, reg_high);
}

bool lan_phy_read(UsbNet* d, LanMii mii, uint16_t reg, uint16_t* value) {
    uint32_t v = 0;
    if (!lan_wait_clear(d, mii.access, kMiiBusy) || !mii_transfer(d, mii, reg, 0u) || !lan_read(d, mii.data, &v)) return false;
    *value = static_cast<uint16_t>(v);
    return true;
}

bool lan_phy_write(UsbNet* d, LanMii mii, uint16_t reg, uint16_t value) {
    return lan_wait_clear(d, mii.access, kMiiBusy) && lan_write(d, mii.data, value) && mii_transfer(d, mii, reg, kMiiWrite);
}

bool lan_phy_start(UsbNet* d, LanMii mii, bool gigabit) {
    if (!lan_phy_write(d, mii, kBmcr, kBmcrReset)) return false;
    uint16_t v = 0;
    for (uint32_t ms = 0;; ms += 10u) { // up to 0.5 s, 802.3 22.2.4.1.1
        usb::usb_sleep_ms(*d->ring, 10u);
        if (!lan_phy_read(d, mii, kBmcr, &v)) return false;
        if (!(v & kBmcrReset)) break;
        if (ms >= 500u) return false;
    }
    return lan_phy_write(d, mii, kAdvertise, kAdvAll | kAdvPause | kAdvPauseAsym) &&
           (!gigabit || lan_phy_write(d, mii, kGigControl, kGigFull)) && lan_phy_write(d, mii, kBmcr, kBmcrNegotiate);
}

bool lan_phy_link(UsbNet* d, LanMii mii, bool gigabit, LanLink* link) {
    *link = LanLink{};
    uint16_t status = 0, partner = 0, gig = 0;
    // The link bit stays low until it was read once.
    if (!lan_phy_read(d, mii, kBmsr, &status) || !lan_phy_read(d, mii, kBmsr, &status)) return false;
    if ((status & (kBmsrLink | kBmsrNegotiated)) != (kBmsrLink | kBmsrNegotiated)) return true;
    if (!lan_phy_read(d, mii, kPartner, &partner) || (gigabit && !lan_phy_read(d, mii, kGigStatus, &gig))) return false;
    if (gig & kGigPartnerFull) link->mbps = 1000u, link->full = true;
    else if (partner & (kAdv100Full | kAdv100)) link->mbps = 100u, link->full = (partner & kAdv100Full) != 0u;
    else link->mbps = 10u, link->full = (partner & kAdv10Full) != 0u;
    link->pause = link->full && (partner & kAdvPause);
    link->pause_rx = link->full && !link->pause && (partner & kAdvPauseAsym);
    return true;
}

bool lan_rx_next(const LanRxFormat& f, const uint8_t* data, UsbNetRx* rx, const uint8_t** frame, uint32_t* len) {
    while (rx->pos + f.header + kFcs <= rx->len) {
        const uint32_t status = abi::rd_le32(data + rx->pos), size = (status & f.len_mask) >> f.len_shift, at = rx->pos + f.header;
        if (size < kFcs || size > rx->len - at) return false;
        rx->pos = (at + size + 3u) & ~3u;
        if (status & f.errors) continue;
        *frame = data + at;
        *len = size - kFcs;
        return true;
    }
    return false;
}

} // namespace net
