// PL011 UART H4 Bluetooth HCI transport driver (Raspberry Pi 4B / BCM43455)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "bt/drivers/uart_hci.h"

#include "abi/endian.h"
#include "abi/platform.h"
#include "common/klog.h"
#include "common/pci_client.h"
#include "common/read_all.h"

namespace bt {
namespace {

// ARM PL011 UART register offsets
constexpr uint32_t kPl011Dr   = 0x00u;
constexpr uint32_t kPl011Fr   = 0x18u;
constexpr uint32_t kPl011Ibrd = 0x24u;
constexpr uint32_t kPl011Fbrd = 0x28u;
constexpr uint32_t kPl011Lcrh = 0x2Cu;
constexpr uint32_t kPl011Cr   = 0x30u;
constexpr uint32_t kPl011Imsc = 0x38u;
constexpr uint32_t kPl011Icr  = 0x44u;

constexpr uint32_t kFrRxfe    = 1u << 4;
constexpr uint32_t kFrTxff    = 1u << 5;

// H4 packet indicators
constexpr uint8_t kH4Cmd      = 0x01u;
constexpr uint8_t kH4Acl      = 0x02u;
constexpr uint8_t kH4Evt      = 0x04u;

} // namespace

uint32_t UartHciTransport::r32(uint32_t off) const { return abi::le32_to_cpu(regs_[off / 4u]); }
void UartHciTransport::w32(uint32_t off, uint32_t val) { regs_[off / 4u] = abi::cpu_to_le32(val); }

void UartHciTransport::tx_byte(uint8_t b) {
    for (uint32_t i = 0; i < 200000u; ++i) {
        if ((r32(kPl011Fr) & kFrTxff) == 0u) break;
    }
    w32(kPl011Dr, b);
}

bool UartHciTransport::rx_byte(uint8_t* out) {
    if ((r32(kPl011Fr) & kFrRxfe) != 0u) return false;
    *out = static_cast<uint8_t>(r32(kPl011Dr) & 0xFFu);
    return true;
}

bool UartHciTransport::send_raw(uint8_t pkt_type, const uint8_t* data, size_t len) {
    if (!regs_ || !data || !len) return false;
    tx_byte(pkt_type);
    for (size_t i = 0; i < len; ++i) tx_byte(data[i]);
    return true;
}

bool UartHciTransport::send_cmd(const uint8_t* data, size_t len) {
    return up_ && send_raw(kH4Cmd, data, len);
}

bool UartHciTransport::send_acl(const uint8_t* data, size_t len) {
    return up_ && send_raw(kH4Acl, data, len);
}

void UartHciTransport::drain_rx() {
    if (!regs_) return;
    uint8_t b = 0;
    for (uint32_t budget = 0; budget < 512u && rx_byte(&b); ++budget) {
        if (rx_type_ == 0u) {
            if (b == kH4Evt || b == kH4Acl) {
                rx_type_ = b;
                rx_len_ = 0;
                rx_expected_ = (b == kH4Evt) ? 2u : 4u;
            }
            continue;
        }
        if (rx_len_ < sizeof(rx_buf_)) rx_buf_[rx_len_++] = b;

        if (rx_type_ == kH4Evt && rx_len_ == 2u) {
            rx_expected_ = 2u + rx_buf_[1];
        } else if (rx_type_ == kH4Acl && rx_len_ == 4u) {
            const uint16_t payload = abi::rd_le16(rx_buf_ + 2u);
            rx_expected_ = 4u + payload;
            if (rx_expected_ > sizeof(rx_buf_)) {
                rx_type_ = 0;
                rx_len_ = 0;
                rx_expected_ = 0;
                continue;
            }
        }

        if (rx_expected_ != 0u && rx_len_ >= rx_expected_) {
            if (rx_type_ == kH4Evt && evt_ready_len_ == 0u && rx_len_ <= sizeof(evt_ready_)) {
                __builtin_memcpy(evt_ready_, rx_buf_, rx_len_);
                evt_ready_len_ = rx_len_;
            } else if (rx_type_ == kH4Acl && acl_ready_len_ == 0u && rx_len_ <= sizeof(acl_ready_)) {
                __builtin_memcpy(acl_ready_, rx_buf_, rx_len_);
                acl_ready_len_ = rx_len_;
            }
            rx_type_ = 0;
            rx_len_ = 0;
            rx_expected_ = 0;
        }
    }
}

size_t UartHciTransport::poll_event(uint8_t* buf, size_t cap) {
    drain_rx();
    if (!evt_ready_len_ || evt_ready_len_ > cap) return 0;
    const size_t n = evt_ready_len_;
    __builtin_memcpy(buf, evt_ready_, n);
    evt_ready_len_ = 0;
    return n;
}

size_t UartHciTransport::poll_acl(uint8_t* buf, size_t cap) {
    drain_rx();
    if (!acl_ready_len_ || acl_ready_len_ > cap) return 0;
    const size_t n = acl_ready_len_;
    __builtin_memcpy(buf, acl_ready_, n);
    acl_ready_len_ = 0;
    return n;
}

bool UartHciTransport::wait_cmd_complete(uint16_t opcode, uint32_t timeout_ms, abi::IoRing& ring) {
    uint8_t evt[260]{};
    for (uint32_t t = 0; t < timeout_ms; t += 2u) {
        const size_t n = poll_event(evt, sizeof(evt));
        if (n >= 6u && evt[0] == 0x0Eu && abi::rd_le16(evt + 3u) == opcode) {
            return evt[5] == 0x00u;
        }
        usr::sleep_ms(ring, 2u);
    }
    return false;
}

void UartHciTransport::load_bcm_hcd(abi::IoRing& ring) {
    usr::Vec<char> hcd;
    if (!usr::read_all(ring, "/ext2/lib/firmware/brcm/BCM4345C0.hcd", hcd) || hcd.size() < 4u) return;

    // Broadcom Download Minidriver (OGF 0x3F, OCF 0x02E -> 0xFC2E)
    const uint8_t dl_cmd[3] = {0x2Eu, 0xFCu, 0x00u};
    if (!send_raw(kH4Cmd, dl_cmd, sizeof(dl_cmd)) || !wait_cmd_complete(0xFC2Eu, 200u, ring)) return;
    usr::sleep_ms(ring, 50u);

    size_t pos = 0;
    const auto* raw = reinterpret_cast<const uint8_t*>(hcd.data());
    while (pos + 3u <= hcd.size()) {
        const uint16_t op = abi::rd_le16(raw + pos);
        const uint8_t plen = raw[pos + 2u];
        if (pos + 3u + plen > hcd.size()) break;
        if (!send_raw(kH4Cmd, raw + pos, 3u + plen) || !wait_cmd_complete(op, 200u, ring)) break;
        pos += 3u + plen;
    }
    usr::sleep_ms(ring, 250u);
    usr::KlogLine(ring).s("bt-srv: loaded BCM4345C0.hcd firmware (").u(static_cast<uint32_t>(pos)).s(" bytes)");
}

bool UartHciTransport::probe(abi::IoRing& ring) {
    abi::PlatformDevInfo found{};
    bool ok = false;
    usr::for_each_platform_dev(ring, [&](uint32_t, const abi::PlatformDevInfo& info) {
        found = info;
        ok = true;
        return false;
    }, abi::kPlatformBcmBtUart);
    if (!ok || !found.mmio_va || found.mmio_size < 0x48u) return false;

    regs_ = reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(found.mmio_va));
    // Configure PL011 for 115200 8N1 with hardware RTS/CTS flow control (48 MHz UART clock).
    w32(kPl011Cr, 0u);
    w32(kPl011Icr, 0x7FFu);
    w32(kPl011Imsc, 0u);
    w32(kPl011Ibrd, 26u);
    w32(kPl011Fbrd, 3u);
    w32(kPl011Lcrh, 0x70u);   // 8N1 + FIFO enable
    w32(kPl011Cr, 0xC301u);   // CTSEN | RTSEN | RXE | TXE | UARTEN

    // Flush any stale RX bytes.
    uint8_t dummy = 0;
    for (uint32_t i = 0; i < 64u && rx_byte(&dummy); ++i) {}

    // Probe BCM43455 with HCI_Reset (0x0C03); QEMU/unpopulated UART times out cleanly.
    const uint8_t reset_cmd[3] = {0x03u, 0x0Cu, 0x00u};
    if (!send_raw(kH4Cmd, reset_cmd, sizeof(reset_cmd)) || !wait_cmd_complete(0x0C03u, 150u, ring)) {
        regs_ = nullptr;
        return false;
    }

    load_bcm_hcd(ring);
    up_ = true;
    return true;
}

} // namespace bt
