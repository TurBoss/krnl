// SMSC LAN95xx USB 2.0 Fast Ethernet, also in the USB hubs LAN9512 and LAN9514 of the Raspberry Pi 1 to 3
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Registers: LAN9514 datasheet and Linux drivers/net/usb/smsc95xx.h

#include "drivers/usb-lan.h"

namespace net {
namespace {

constexpr uint16_t kIntStatus = 0x08, kTxConfig = 0x10, kHwConfig = 0x14, kLedConfig = 0x24, kFlowThresholds = 0x2C, kBurstCap = 0x38,
                   kIntEndpoint = 0x68, kBulkInDelay = 0x6C, kMacControl = 0x100, kAddrHigh = 0x104, kAddrLow = 0x108,
                   kFlow = 0x11C, kVlan1 = 0x120, kChecksum = 0x130;
constexpr LanMii kMii{0x114, 0x118};

constexpr uint32_t kHwNakEmpty = 1u << 12, kHwRxOffset = 3u << 9, kHwRxOffset2 = 2u << 9, kHwMultipleFrames = 1u << 5,
                   kHwLiteReset = 1u << 3, kHwBurstCap = 1u << 1;
constexpr uint32_t kTxOn = 1u << 2, kPhyInterrupt = 1u << 15, kLeds = 0x01110000u;
constexpr uint32_t kFlowThresholdsDefault = 0x00F830A1u, kFlowAnyFrame = 0xFu; // back pressure or pause frames for all frames
constexpr uint32_t kFlowPauseRx = 0x00000002u, kFlowPauseTime = 0xFFFF0000u;
constexpr uint32_t kMacNoReceiveOwn = 1u << 23, kMacFullDuplex = 1u << 20, kMacAllMulticast = 1u << 19, kMacPromisc = 1u << 18,
                   kMacHashFilter = 1u << 13, kMacTx = 1u << 3, kMacRx = 1u << 2;
constexpr uint32_t kBulkInDelayDefault = 0x2000u;
constexpr uint32_t kRxHigh = 16u * 1024u + 5u * 512u, kRxFull = 6u * 1024u + 33u * 64u; // most bytes per transfer

constexpr uint16_t kPhyIntSource = 29, kPhyIntMask = 30, kPhyIntNegotiated = 0x40, kPhyIntLinkDown = 0x10;

constexpr uint32_t kTxHeader = 8, kTxFirst = 1u << 13, kTxLast = 1u << 12;
constexpr LanRxFormat kRx{6u, 0x3FFF0000u, 16u, 1u << 15}; // status word and the two bytes that align the IP header

bool setup(UsbNet* d) {
    const bool high = usb::client_device(d->hcd).speed != usb::UsbSpeed::kFull;
    d->rx_size = lan_burst(d, high ? kRxHigh : kRxFull);
    uint32_t mac = 0;
    if (!lan_sync_endpoints(d) || !lan_set_address(d, kAddrLow, kAddrHigh) || !lan_write(d, kHwConfig, kHwLiteReset) ||
        !lan_wait_clear(d, kHwConfig, kHwLiteReset) || !lan_program_address(d, kAddrLow, kAddrHigh) ||
        !lan_write(d, kBurstCap, d->rx_size / d->fn.max_pkt_in) || !lan_write(d, kBulkInDelay, kBulkInDelayDefault) ||
        !lan_update(d, kHwConfig, kHwRxOffset, kHwNakEmpty | kHwMultipleFrames | kHwBurstCap | kHwRxOffset2) ||
        !lan_write(d, kIntStatus, ~0u) || !lan_update(d, kLedConfig, 0u, kLeds) || !lan_write(d, kFlow, 0u) ||
        !lan_write(d, kFlowThresholds, kFlowThresholdsDefault) || !lan_write(d, kVlan1, 0x8100u) ||
        !lan_write(d, kChecksum, 0u) || !lan_read(d, kMacControl, &mac)) return false;
    d->lan_mac = (mac & ~(kMacPromisc | kMacHashFilter | kMacTx | kMacRx)) | kMacAllMulticast;
    return lan_phy_start(d, kMii, false);
}

int32_t set_promisc(NicDev* n, abi::IoRing&, bool on) {
    auto* d = reinterpret_cast<UsbNet*>(n);
    if (d->gone) return abi::kErrReset;
    d->lan_mac = (d->lan_mac & ~kMacPromisc) | (on ? kMacPromisc : 0u);
    return lan_write(d, kMacControl, d->lan_mac) ? abi::kErrOk : abi::kErrIo;
}

bool update_link(UsbNet* d) {
    LanLink link;
    d->link = false;
    if (!lan_phy_link(d, kMii, false, &link)) return false;
    if (!link.mbps) return true;
    d->lan_mac = (d->lan_mac & ~(kMacFullDuplex | kMacNoReceiveOwn)) | (link.full ? kMacFullDuplex : kMacNoReceiveOwn);
    const uint32_t flow = link.pause || link.pause_rx ? kFlowPauseTime | kFlowPauseRx : 0u;
    d->link = lan_write(d, kMacControl, d->lan_mac) && lan_write(d, kFlow, flow) &&
              lan_update(d, kFlowThresholds, kFlowAnyFrame, link.pause || !link.full ? kFlowAnyFrame : 0u);
    return d->link;
}

bool start(UsbNet* d) {
    uint16_t source = 0;
    d->base.set_promisc = set_promisc;
    d->lan_mac |= kMacTx | kMacRx;
    return d->notify.slots && lan_phy_read(d, kMii, kPhyIntSource, &source) &&
           lan_phy_write(d, kMii, kPhyIntMask, kPhyIntNegotiated | kPhyIntLinkDown) &&
           lan_update(d, kIntEndpoint, 0u, kPhyInterrupt) && lan_write(d, kMacControl, d->lan_mac) &&
           lan_write(d, kTxConfig, kTxOn) && update_link(d);
}

bool notify(UsbNet* d, const uint8_t* msg, uint32_t len) {
    const bool before = d->link;
    if (len < 4u || !(abi::rd_le32(msg) & kPhyInterrupt)) return false;
    uint16_t source = 0; // reading ends the interrupt
    if (lan_phy_read(d, kMii, kPhyIntSource, &source) && lan_write(d, kIntStatus, ~0u)) (void)update_link(d);
    return d->link != before;
}

void stop(UsbNet* d) {
    d->lan_mac &= ~(kMacTx | kMacRx);
    (void)lan_update(d, kIntEndpoint, kPhyInterrupt, 0u);
    (void)lan_write(d, kMacControl, d->lan_mac);
    (void)lan_write(d, kTxConfig, 0u);
}

bool rx_next(UsbNet*, const uint8_t* data, UsbNetRx* rx, const uint8_t** frame, uint32_t* len) {
    return lan_rx_next(kRx, data, rx, frame, len);
}

bool tx_add(UsbNet* d, uint8_t* buf, const uint8_t* frame, uint32_t len) {
    if (d->tx_len) return false;
    const uint32_t size = usb_net_put_frame(buf + kTxHeader, frame, len);
    abi::wr_le32(buf, size | kTxFirst | kTxLast);
    abi::wr_le32(buf + 4u, size);
    d->tx_len = kTxHeader + size;
    return true;
}

} // namespace

const UsbNetFraming kUsbSmsc95xx = {
    .name = "usb-smsc95xx",
    .kind = usb::UsbNetKind::kSmsc95xx,
    .send_zlp = true,
    .setup = setup,
    .start = start,
    .rx_next = rx_next,
    .tx_add = tx_add,
    .tx_end = nullptr,
    .notify = notify,
    .stop = stop,
};

} // namespace net
