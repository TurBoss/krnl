// NVIDIA Fermi display: bit-banged DDC/I2C over the NV50-style GPIO pads and EDID retrieval
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Pad/bus registers per nouveau nvkm/subdev/i2c/{busnv50,padg94}.c, timing per i2c/bit.c.

#include "disp.h"

namespace fb::nvf {
namespace {

constexpr uint32_t kBusReg[] = {0x00e138, 0x00e150, 0x00e168, 0x00e180, 0x00e254,
                                0x00e274, 0x00e764, 0x00e780, 0x00e79c, 0x00e7b8};
constexpr uint32_t kRiseFallUs = 1, kHoldUs = 5, kStretchUs = 2200;

class Bus {
public:
    Bus(const Mmio& m, uint32_t reg) : m_(m), reg_(reg) { m_.wr(reg_, data_); }

    bool xfer(I2cMsg* msgs, uint32_t n) {
        bool ok = true;
        for (uint32_t i = 0; ok && i < n; ++i) {
            I2cMsg& msg = msgs[i];
            ok = start() && put((msg.addr << 1 | (msg.read ? 1 : 0)) & 0xff);
            for (uint32_t j = 0; ok && j < msg.len; ++j) {
                if (msg.read) ok = get(msg.buf[j], j + 1 == msg.len);
                else ok = put(msg.buf[j]);
            }
        }
        stop();
        return ok;
    }

private:
    void scl(bool s) { m_.wr(reg_, data_ = s ? (data_ | 1u) : (data_ & ~1u)); }
    void sda(bool s) { m_.wr(reg_, data_ = s ? (data_ | 2u) : (data_ & ~2u)); }
    [[nodiscard]] bool sense_scl() const { return m_.rd(reg_) & 1u; }
    [[nodiscard]] bool sense_sda() const { return m_.rd(reg_) & 2u; }

    // Releases SCL and waits while a slave stretches the clock.
    bool raise_scl() {
        scl(true);
        for (uint32_t t = 0; t < kStretchUs; t += kRiseFallUs) {
            delay_us(m_, kRiseFallUs);
            if (sense_scl()) return true;
        }
        return false;
    }
    bool start() {
        bool ok = true;
        if (!sense_scl() || !sense_sda()) {
            scl(false);
            sda(true);
            ok = raise_scl();
        }
        sda(false);
        delay_us(m_, kHoldUs);
        scl(false);
        delay_us(m_, kHoldUs);
        return ok;
    }
    void stop() {
        scl(false);
        sda(false);
        delay_us(m_, kRiseFallUs);
        scl(true);
        delay_us(m_, kHoldUs);
        sda(true);
        delay_us(m_, kHoldUs);
    }
    bool bitw(bool v) {
        sda(v);
        delay_us(m_, kRiseFallUs);
        if (!raise_scl()) return false;
        delay_us(m_, kHoldUs);
        scl(false);
        delay_us(m_, kHoldUs);
        return true;
    }
    int bitr() {
        sda(true);
        delay_us(m_, kRiseFallUs);
        if (!raise_scl()) return -1;
        delay_us(m_, kHoldUs);
        const int v = sense_sda() ? 1 : 0;
        scl(false);
        delay_us(m_, kHoldUs);
        return v;
    }
    bool put(uint32_t byte) {
        for (int i = 7; i >= 0; --i)
            if (!bitw((byte >> i) & 1u)) return false;
        return bitr() == 0; // ACK
    }
    bool get(uint8_t& byte, bool last) {
        byte = 0;
        for (int i = 7; i >= 0; --i) {
            const int b = bitr();
            if (b < 0) return false;
            byte = static_cast<uint8_t>(byte | b << i);
        }
        return bitw(last);
    }

    const Mmio& m_;
    uint32_t reg_;
    uint32_t data_ = 0x7;
};

// Shared (hybrid) pads are switched to I2C mode for the transfer and restored afterwards.
class PadLock {
public:
    PadLock(const Mmio& m, uint8_t share) : m_(m), base_(share * 0x50u), on_(share != kCcbUnused) {
        if (!on_) return;
        save0_ = m_.rd(0x00e500 + base_);
        save1_ = m_.rd(0x00e50c + base_);
        m_.mask(0x00e500 + base_, 0x0000c003, 0x0000c001);
        m_.mask(0x00e50c + base_, 0x00000001, 0x00000000);
    }
    ~PadLock() {
        if (!on_) return;
        m_.wr(0x00e50c + base_, save1_);
        m_.wr(0x00e500 + base_, save0_);
    }
    PadLock(const PadLock&) = delete;
    PadLock& operator=(const PadLock&) = delete;

private:
    const Mmio& m_;
    uint32_t base_;
    bool on_;
    uint32_t save0_ = 0, save1_ = 0;
};

bool bus_ok(const CcbEntry& e) {
    return (e.type == kCcbNvioBit || e.type == 0x80) && e.drive < sizeof(kBusReg) / sizeof(kBusReg[0]);
}

} // namespace

void delay_us(const Mmio& m, uint32_t us) {
    const uint64_t end = m.ns() + uint64_t{us} * 1000u;
    while (m.ns() < end) {
    }
}

bool i2c_xfer(const Mmio& m, const CcbEntry& e, I2cMsg* msgs, uint32_t n) {
    if (!bus_ok(e)) return false;
    PadLock pad(m, e.share);
    Bus bus(m, kBusReg[e.drive]);
    return bus.xfer(msgs, n);
}

int i2c_rd_reg(const Mmio& m, const CcbEntry& e, uint8_t addr, uint8_t reg) {
    uint8_t v = 0;
    I2cMsg msgs[2] = {{addr, false, &reg, 1}, {addr, true, &v, 1}};
    return i2c_xfer(m, e, msgs, 2) ? v : -1;
}

bool i2c_wr_reg(const Mmio& m, const CcbEntry& e, uint8_t addr, uint8_t reg, uint8_t val) {
    uint8_t buf[2] = {reg, val};
    I2cMsg msg{addr, false, buf, 2};
    return i2c_xfer(m, e, &msg, 1);
}

// E-DDC: 128-byte blocks at 0x50, the segment pointer at 0x30 selects block pairs beyond the first.
bool ddc_read_edid(const Mmio& m, const CcbEntry& e, gpu::Vec<uint8_t>& out) {
    out.clear();
    if (!out.resize(128)) return false;
    for (uint32_t blk = 0, count = 1; blk < count; ++blk) {
        if (blk && !out.resize((blk + 1) * 128u)) return false;
        uint8_t seg = static_cast<uint8_t>(blk / 2), off = static_cast<uint8_t>((blk & 1) * 128);
        I2cMsg msgs[3] = {{0x30, false, &seg, 1}, {0x50, false, &off, 1}, {0x50, true, out.data() + blk * 128, 128}};
        bool ok = false;
        for (uint32_t retry = 0; retry < 3 && !ok; ++retry) ok = i2c_xfer(m, e, seg ? msgs : msgs + 1, seg ? 3 : 2);
        if (!ok) {
            if (!blk) return false;
            out.resize(blk * 128u); // keep the blocks read so far
            break;
        }
        if (!blk) count = 1u + out[126];
    }
    return true;
}

} // namespace fb::nvf
