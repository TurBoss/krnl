// PL011 UART H4 Bluetooth HCI transport driver (Raspberry Pi 4B / BCM43455)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "abi/ring.h"
#include "bt/core/bt_types.h"

namespace bt {

class UartHciTransport final : public HciTransport {
public:
    UartHciTransport() = default;
    ~UartHciTransport() override = default;

    UartHciTransport(const UartHciTransport&) = delete;
    UartHciTransport& operator=(const UartHciTransport&) = delete;

    // Probe platform BCM43455 PL011 BT UART (abi::kPlatformBcmBtUart), initialize H4,
    // verify HCI_Reset response, and optionally load BCM4345C0.hcd firmware.
    bool probe(abi::IoRing& ring);

    // HciTransport implementation
    const char* driver_name() const override { return "bcm43455-uart"; }
    bool   is_up() const override { return up_ && regs_ != nullptr; }
    bool   send_cmd(const uint8_t* data, size_t len) override;
    bool   send_acl(const uint8_t* data, size_t len) override;
    size_t poll_event(uint8_t* buf, size_t cap) override;
    size_t poll_acl(uint8_t* buf, size_t cap) override;

private:
    uint32_t r32(uint32_t off) const;
    void     w32(uint32_t off, uint32_t val);
    void     tx_byte(uint8_t b);
    bool     rx_byte(uint8_t* out);
    void     drain_rx();
    bool     send_raw(uint8_t pkt_type, const uint8_t* data, size_t len);
    bool     wait_cmd_complete(uint16_t opcode, uint32_t timeout_ms, abi::IoRing& ring);
    void     load_bcm_hcd(abi::IoRing& ring);

    volatile uint32_t* regs_ = nullptr;
    bool     up_ = false;

    // H4 RX framing state machine
    uint8_t  rx_type_ = 0;
    uint8_t  rx_buf_[2048]{};
    size_t   rx_len_ = 0;
    size_t   rx_expected_ = 0;

    // Completed packet staging buffers (one event, one ACL)
    uint8_t  evt_ready_[512]{};
    size_t   evt_ready_len_ = 0;
    uint8_t  acl_ready_[2048]{};
    size_t   acl_ready_len_ = 0;
};

} // namespace bt
