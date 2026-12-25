// Microchip LAN7800 and LAN7850 USB Gigabit Ethernet, also in the LAN7515 hub of the Raspberry Pi 3 B+
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Registers: LAN7800 datasheet and Linux drivers/net/usb/lan78xx.h

#include "drivers/usb-lan.h"

namespace net {
namespace {

constexpr uint16_t kId = 0x00, kIntStatus = 0x0C, kHwConfig = 0x10, kPower = 0x14, kUsbConfig0 = 0x80, kUsbConfig1 = 0x84, kBurstCap = 0x90,
                   kBulkInDelay = 0x94, kIntEndpoint = 0x98, kFilter = 0xB0, kRxFifo = 0xC0, kTxFifo = 0xC4, kRxFifoEnd = 0xC8, kTxFifoEnd = 0xCC,
                   kFifoFlow = 0xD0, kMacControl = 0x100, kMacRx = 0x104, kMacTx = 0x108, kFlow = 0x10C, kAddrHigh = 0x118,
                   kAddrLow = 0x11C, kFilterHigh0 = 0x400, kFilterLow0 = 0x404;
constexpr LanMii kMii{0x120, 0x124};

constexpr uint32_t kIdMask = 0xFFFF0000u, kId7800 = 0x78000000u, kId7850 = 0x78500000u;
constexpr uint32_t kHwClocks = 1u << 25 | 1u << 24, kHwLeds = 1u << 21 | 1u << 20, kHwMultipleFrames = 1u << 4, kHwLiteReset = 1u << 1;
constexpr uint32_t kPowerPhyReset = 1u << 4, kPowerReady = 1u << 7;
constexpr uint32_t kUsbNakEmpty = 1u << 6, kUsbBurstCap = 1u << 5, kUsb1U1 = 1u << 10, kUsb1U2 = 1u << 12;
constexpr uint32_t kPhyInterrupt = 1u << 17;
constexpr uint32_t kFilterBroadcast = 1u << 10, kFilterMulticast = 1u << 9, kFilterUnicast = 1u << 8, kFilterPerfect = 1u << 1;
constexpr uint32_t kFifoOn = 1u << 31, kFifoReset = 1u << 30, kFifoOff = 1u << 20, kFifoLast = (12u * 1024u - 512u) / 512u;
constexpr uint32_t kMacGmii = 1u << 19, kMacAuto = 1u << 17 | 1u << 12 | 1u << 11, kMacFullDuplex = 1u << 3, kMacSpeed = 3u << 1,
                   kMac100 = 1u << 1, kMac1000 = 1u << 2;
constexpr uint32_t kMacOn = 1u << 0, kMacOff = 1u << 1, kMacRxMax = 0x3FFF0000u;
constexpr uint32_t kFlowPauseTx = 1u << 30 | 0xFFFFu, kFlowPauseRx = 1u << 29;
constexpr uint32_t kFifoFlowSuper = 18u | 8u << 8, kFifoFlowHigh = 17u | 2u << 8; // on and off, in 512 bytes of the receive FIFO
constexpr uint32_t kFilterValid = 1u << 31;
constexpr uint32_t kBulkInDelayDefault = 0x2000u;

constexpr uint16_t kPhyIntMask = 0x19, kPhyIntStatus = 0x1A, kPhyIntPin = 0x8000, kPhyIntLink = 0x2000, kPhyIntNegotiated = 0x0400;

constexpr uint32_t kTxHeader = 8, kTxFcs = 1u << 22;
constexpr LanRxFormat kRx{10u, 0x3FFFu, 0u, 0x003F0000u}; // three status words

usb::UsbSpeed speed(const UsbNet* d) { return usb::client_device(d->hcd).speed; }

bool reset_phy(UsbNet* d) {
    if (!lan_update(d, kPower, 0u, kPowerPhyReset) || !lan_wait_clear(d, kPower, kPowerPhyReset)) return false;
    uint32_t v = 0;
    for (uint32_t ms = 0; ms < 1000u; ++ms) {
        if (!lan_read(d, kPower, &v)) return false;
        if (v & kPowerReady) return true;
        usb::usb_sleep_ms(*d->ring, 1u);
    }
    return false;
}

bool setup(UsbNet* d) {
    d->rx_size = lan_burst(d, speed(d) == usb::UsbSpeed::kSuper ? 32768u : speed(d) == usb::UsbSpeed::kHigh ? 16384u : 10240u);
    d->tx_size = d->rx_size;
    d->tx_max_frames = 16;
    uint32_t id = 0;
    if (!lan_sync_endpoints(d) || !lan_read(d, kId, &id)) return false;
    id &= kIdMask;
    if (id != kId7800 && id != kId7850) return false; // a LAN7801 has an external PHY
    if (!lan_set_address(d, kAddrLow, kAddrHigh) || !lan_update(d, kHwConfig, 0u, kHwLiteReset) || !lan_wait_clear(d, kHwConfig, kHwLiteReset) ||
        !lan_program_address(d, kAddrLow, kAddrHigh) || !lan_program_address(d, kFilterLow0, kFilterHigh0, kFilterValid) ||
        !lan_write(d, kBurstCap, d->rx_size / d->fn.max_pkt_in) || !lan_write(d, kBulkInDelay, kBulkInDelayDefault) ||
        !lan_update(d, kHwConfig, 0u, kHwMultipleFrames | kHwClocks | kHwLeds) || !lan_update(d, kUsbConfig0, 0u, kUsbNakEmpty | kUsbBurstCap) ||
        !lan_write(d, kRxFifoEnd, kFifoLast) || !lan_write(d, kTxFifoEnd, kFifoLast) || !lan_write(d, kIntStatus, ~0u) ||
        !lan_write(d, kFlow, 0u) || !lan_write(d, kFifoFlow, 0u)) return false;
    d->lan_mac = kFilterBroadcast | kFilterMulticast | kFilterPerfect;
    return lan_write(d, kFilter, d->lan_mac) && reset_phy(d) && lan_update(d, kMacControl, kMacAuto, kMacGmii) &&
           lan_update(d, kMacRx, kMacRxMax, (d->max_frame + 4u + 4u) << 16) && // VLAN tag and FCS
           lan_phy_start(d, kMii, true);
}

int32_t set_promisc(NicDev* n, abi::IoRing&, bool on) {
    auto* d = reinterpret_cast<UsbNet*>(n);
    if (d->gone) return abi::kErrReset;
    d->lan_mac = (d->lan_mac & ~kFilterUnicast) | (on ? kFilterUnicast : 0u);
    return lan_write(d, kFilter, d->lan_mac) ? abi::kErrOk : abi::kErrIo;
}

// Clears the enable bit of a block and waits until it reports that it stopped.
bool halt(UsbNet* d, uint16_t reg, uint32_t on, uint32_t off) {
    uint32_t v = 0;
    if (!lan_read(d, reg, &v)) return false;
    if (!(v & on)) return true;
    if (!lan_write(d, reg, v & ~on)) return false;
    for (uint32_t ms = 0; ms < 100u; ++ms) {
        if (!lan_read(d, reg, &v)) return false;
        if (v & off) return true;
        usb::usb_sleep_ms(*d->ring, 1u);
    }
    return false;
}

bool halt_paths(UsbNet* d) {
    return halt(d, kTxFifo, kFifoOn, kFifoOff) && halt(d, kMacTx, kMacOn, kMacOff) && halt(d, kMacRx, kMacOn, kMacOff) &&
           halt(d, kRxFifo, kFifoOn, kFifoOff);
}

bool update_link(UsbNet* d) {
    LanLink link;
    d->link = false;
    if (!lan_phy_link(d, kMii, true, &link) || !halt_paths(d)) return false;
    if (!link.mbps) return true;
    const uint32_t mac = (link.mbps == 1000u ? kMac1000 : link.mbps == 100u ? kMac100 : 0u) | (link.full ? kMacFullDuplex : 0u);
    const bool super = speed(d) == usb::UsbSpeed::kSuper;
    d->link = lan_update(d, kMacControl, kMacSpeed | kMacFullDuplex, mac) && lan_write(d, kFifoFlow, super ? kFifoFlowSuper : kFifoFlowHigh) &&
              lan_write(d, kFlow, link.pause ? kFlowPauseTx | kFlowPauseRx : link.pause_rx ? kFlowPauseRx : 0u) &&
              (!super || lan_update(d, kUsbConfig1, kUsb1U2, kUsb1U1 | (link.mbps == 1000u ? 0u : kUsb1U2))) &&
              lan_update(d, kRxFifo, 0u, kFifoReset) && lan_wait_clear(d, kRxFifo, kFifoReset) &&
              lan_update(d, kTxFifo, 0u, kFifoReset) && lan_wait_clear(d, kTxFifo, kFifoReset) &&
              lan_update(d, kMacTx, 0u, kMacOn) && lan_update(d, kTxFifo, 0u, kFifoOn) &&
              lan_update(d, kRxFifo, 0u, kFifoOn) && lan_update(d, kMacRx, 0u, kMacOn);
    return d->link;
}

bool start(UsbNet* d) {
    uint16_t status = 0;
    d->base.set_promisc = set_promisc;
    return d->notify.slots && lan_phy_read(d, kMii, kPhyIntStatus, &status) &&
           lan_phy_write(d, kMii, kPhyIntMask, kPhyIntPin | kPhyIntLink | kPhyIntNegotiated) &&
           lan_update(d, kIntEndpoint, 0u, kPhyInterrupt) && update_link(d);
}

bool notify(UsbNet* d, const uint8_t* msg, uint32_t len) {
    const bool before = d->link;
    if (len < 4u || !(abi::rd_le32(msg) & kPhyInterrupt)) return false;
    uint16_t status = 0; // reading ends the interrupt
    if (lan_phy_read(d, kMii, kPhyIntStatus, &status) && lan_write(d, kIntStatus, kPhyInterrupt)) (void)update_link(d);
    return d->link != before;
}

void stop(UsbNet* d) {
    (void)lan_update(d, kIntEndpoint, kPhyInterrupt, 0u);
    (void)halt_paths(d);
}

bool rx_next(UsbNet*, const uint8_t* data, UsbNetRx* rx, const uint8_t** frame, uint32_t* len) {
    return lan_rx_next(kRx, data, rx, frame, len);
}

bool tx_add(UsbNet* d, uint8_t* buf, const uint8_t* frame, uint32_t len) {
    const uint32_t at = (d->tx_len + 3u) & ~3u, size = len < kEthMin ? kEthMin : len;
    if (at + kTxHeader + size > d->tx_size) return false;
    for (uint32_t i = d->tx_len; i < at; ++i) buf[i] = 0u;
    abi::wr_le32(buf + at, size | kTxFcs);
    abi::wr_le32(buf + at + 4u, 0u);
    d->tx_len = at + kTxHeader + usb_net_put_frame(buf + at + kTxHeader, frame, len);
    return true;
}

} // namespace

const UsbNetFraming kUsbLan78xx = {
    .name = "usb-lan78xx",
    .kind = usb::UsbNetKind::kLan78xx,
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
