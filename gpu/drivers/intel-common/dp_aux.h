// Intel DDI DP AUX channel: native and I2C-over-AUX requests, DPCD access and EDID over AUX (Gen8 to Xe)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/vec.h"
#include <stdint.h>

namespace fb::intel {

// DP_AUX_CH_CTL and its five data registers (intel_dp_aux_regs.h:24-87); the DDI channels at 0x64010 + ch * 0x100.
constexpr uint32_t dp_aux_ctl(uint32_t ch) { return 0x64010 + ch * 0x100; }

// The control register and the platform's send bits: timeout, interrupt, sync pulses or clock divider
struct AuxCh {
    uint32_t ctl;
    uint32_t send;
};

namespace aux {

constexpr uint32_t kSendBusy = 1u << 31, kDone = 1u << 30, kTimeOutError = 1u << 28, kReceiveError = 1u << 25;
constexpr uint32_t kSizeShift = 20, kSizeMask = 0x1fu << 20;

// AUX request and reply codes (DisplayPort 1.4, include/drm/display/drm_dp.h).
constexpr uint8_t kI2cWrite = 0x0, kI2cRead = 0x1, kI2cMot = 0x4, kNativeWrite = 0x8, kNativeRead = 0x9;
constexpr uint8_t kReplyAck = 0, kReplyDefer = 2;

constexpr uint32_t data(const AuxCh& ch, uint32_t i) { return ch.ctl + 4 + i * 4; }

// One AUX transaction with timeout and receive error retries; rx_len in: room, out: bytes received.
template <class D> bool send(D& d, const AuxCh& ch, const uint8_t* tx, uint32_t tx_len, uint8_t* rx, uint32_t& rx_len) {
    if (!d.wait(ch.ctl, kSendBusy, 0, 10000)) return false;
    for (uint32_t i = 0; i < 5; ++i) {
        uint32_t w = 0;
        for (uint32_t b = 0; b < 4; ++b) w = w << 8 | (i * 4 + b < tx_len ? tx[i * 4 + b] : 0);
        if (i * 4 < tx_len) d.wr(data(ch, i), w);
    }
    const uint32_t ctl = kSendBusy | kDone | kTimeOutError | kReceiveError | tx_len << kSizeShift | ch.send;
    uint32_t st = 0;
    for (uint32_t attempt = 0; attempt < 5; ++attempt) {
        d.wr(ch.ctl, ctl);
        if (!d.wait(ch.ctl, kSendBusy, 0, 10000)) return false;
        st = d.rd(ch.ctl);
        d.wr(ch.ctl, st | kDone | kTimeOutError | kReceiveError);
        if (st & kTimeOutError) continue;
        if (st & kReceiveError) {
            d.delay_us(500);
            continue;
        }
        if (st & kDone) break;
    }
    if (!(st & kDone) || (st & (kTimeOutError | kReceiveError))) return false;
    const uint32_t n = (st & kSizeMask) >> kSizeShift;
    if (n == 0 || n > 20) return false;
    rx_len = n < rx_len ? n : rx_len;
    for (uint32_t i = 0; i < rx_len; i += 4) {
        const uint32_t w = d.rd(data(ch, i / 4));
        for (uint32_t b = 0; b < 4 && i + b < rx_len; ++b) rx[i + b] = static_cast<uint8_t>(w >> (24 - 8 * b));
    }
    return true;
}

// One AUX request with DEFER retries (drm_dp_dpcd_access / drm_dp_i2c_do_msg); returns the payload length.
template <class D>
int32_t req(D& d, const AuxCh& ch, uint8_t code, uint32_t addr, const uint8_t* wbuf, uint32_t len, uint8_t* rbuf) {
    uint8_t tx[20];
    tx[0] = static_cast<uint8_t>(code << 4 | (addr >> 16 & 0xf));
    tx[1] = static_cast<uint8_t>(addr >> 8);
    tx[2] = static_cast<uint8_t>(addr);
    tx[3] = static_cast<uint8_t>(len ? len - 1 : 0);
    const bool write = !(code & 1);
    uint32_t tx_len = len ? 4 : 3;
    if (write && len)
        for (uint32_t i = 0; i < len; ++i) tx[tx_len++] = wbuf[i];
    for (uint32_t retry = 0; retry < 32; ++retry) {
        uint8_t rx[20];
        uint32_t rx_len = sizeof(rx);
        if (!send(d, ch, tx, tx_len, rx, rx_len)) return -1;
        const uint8_t reply = code & 8 ? rx[0] >> 4 & 3 : rx[0] >> 6 & 3;
        if ((code & 8) == 0 && (rx[0] >> 4 & 3) != kReplyAck) { // native layer of an I2C reply
            if ((rx[0] >> 4 & 3) == kReplyDefer) {
                d.delay_us(500);
                continue;
            }
            return -1;
        }
        if (reply == kReplyDefer) {
            d.delay_us(500);
            continue;
        }
        if (reply != kReplyAck) return -1;
        if (write) return static_cast<int32_t>(len);
        const uint32_t got = rx_len - 1;
        for (uint32_t i = 0; i < got && i < len; ++i) rbuf[i] = rx[1 + i];
        return static_cast<int32_t>(got < len ? got : len);
    }
    return -1;
}

} // namespace aux

template <class D> bool dpcd_read(D& d, const AuxCh& ch, uint32_t addr, uint8_t* buf, uint32_t len) {
    for (uint32_t off = 0; off < len;) {
        const uint32_t n = len - off > 16 ? 16 : len - off;
        const int32_t got = aux::req(d, ch, aux::kNativeRead, addr + off, nullptr, n, buf + off);
        if (got <= 0) return false;
        off += static_cast<uint32_t>(got);
    }
    return true;
}

template <class D> bool dpcd_write(D& d, const AuxCh& ch, uint32_t addr, const uint8_t* buf, uint32_t len) {
    for (uint32_t off = 0; off < len;) {
        const uint32_t n = len - off > 16 ? 16 : len - off;
        if (aux::req(d, ch, aux::kNativeWrite, addr + off, buf + off, n, nullptr) != static_cast<int32_t>(n)) return false;
        off += n;
    }
    return true;
}

// E-DDC over I2C-over-AUX: segment pointer 0x30, offset and 16 byte reads at 0x50 (drm_dp_i2c_xfer).
template <class D> bool aux_edid(D& d, const AuxCh& ch, gpu::Vec<uint8_t>& out) {
    using namespace aux;
    auto read_block = [&](uint32_t block, uint8_t* dst) {
        const uint8_t seg = static_cast<uint8_t>(block / 2), off = static_cast<uint8_t>(block % 2 * 128);
        if (seg) {
            if (req(d, ch, kI2cWrite | kI2cMot, 0x30, nullptr, 0, nullptr) < 0) return false;
            if (req(d, ch, kI2cWrite | kI2cMot, 0x30, &seg, 1, nullptr) != 1) return false;
        }
        bool ok = req(d, ch, kI2cWrite | kI2cMot, 0x50, nullptr, 0, nullptr) >= 0 &&
                  req(d, ch, kI2cWrite | kI2cMot, 0x50, &off, 1, nullptr) == 1 &&
                  req(d, ch, kI2cRead | kI2cMot, 0x50, nullptr, 0, nullptr) >= 0;
        for (uint32_t i = 0; ok && i < 128;) {
            const int32_t got = req(d, ch, kI2cRead | kI2cMot, 0x50, nullptr, 16, dst + i);
            ok = got > 0;
            i += got > 0 ? static_cast<uint32_t>(got) : 0;
        }
        (void)req(d, ch, kI2cRead, 0x50, nullptr, 0, nullptr); // stop
        return ok;
    };
    out.clear();
    if (!out.resize(128) || !read_block(0, out.data())) return false;
    const uint32_t ext = out[126];
    if (ext && out.resize(128u * (1 + ext)))
        for (uint32_t b = 1; b <= ext; ++b)
            if (!read_block(b, out.data() + 128 * b)) {
                (void)out.resize(128u * b);
                break;
            }
    return true;
}

} // namespace fb::intel
