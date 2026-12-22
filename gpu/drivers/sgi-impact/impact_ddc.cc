// SGI IMPACT DDC: the PCF8584 I2C controller on the monitor connector, EDID with the IRIX SGI-monitor repairs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Port of the mesa-remeber drm/impact impact_ddc.c and the Linux i2c-algo-pcf transfer algorithm, with IRIX's
// controller set-up and control values (DDC reference §3a, §4): the i2c-algo-pcf set-up with its S1/S0'/S2 readbacks
// locked up an Octane MXI [T(hw)]. Every access is 8 bits wide and waits for DCB credits.

#include "drivers/common/edid.h"
#include "drivers/sgi-impact/impact.h"

namespace fb::impact {

namespace {

// S1 control writes and status reads (PCF8584)
constexpr uint8_t kDdcPin = 0x80, kDdcEso = 0x40, kDdcEs1 = 0x20, kDdcSta = 0x04, kDdcSto = 0x02, kDdcAck = 0x01;
constexpr uint8_t kDdcBer = 0x10, kDdcLrb = 0x08, kDdcLab = 0x02, kDdcNotBusy = 0x01;
// IRIX's values (PIN clear on START and STOP): idle, START / repeated START, STOP, NACK of the next byte
constexpr uint8_t kDdcIdle = kDdcEso | kDdcAck, kDdcStart = kDdcEso | kDdcSta | kDdcAck,
                  kDdcStop = kDdcEso | kDdcSto | kDdcAck, kDdcNack = kDdcEso;
constexpr uint8_t kDdcOwnAddr = 0x50 >> 1, kDdcClock = 0x18; // S0' and S2 as IRIX writes them
constexpr uint32_t kDdcPinPolls = 1000, kDdcPollUs = 100, kDdcByteUs = 50, kDdcBusPolls = 10;
constexpr uint8_t kDdcEdidHeader[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};

void ddc_delay_us(ImpactDev* d, uint32_t us) {
    for (const uint64_t end = now_us(d) + us; now_us(d) < end;) {}
}

// Every DDC byte access waits for ((giostatus & 0x1f) + 1) >> 1 < 8 (DDC §2)
bool ddc_pcf_set(ImpactDev* d, bool s1, uint8_t v) {
    if (!dcb_wait(d, 8)) return false;
    w8(d->mmio, s1 ? d->chip->ddc_s1 : d->chip->ddc_s0, v);
    ddc_delay_us(d, 1);
    return true;
}

int32_t ddc_pcf_get(ImpactDev* d, bool s1) {
    if (!dcb_wait(d, 8)) return -1;
    const uint8_t v = r8(d->mmio, s1 ? d->chip->ddc_s1 : d->chip->ddc_s0);
    ddc_delay_us(d, 1);
    return v;
}

// mgras_i2cFixupAfterErr: STOP, then reset the status
void ddc_fixup(ImpactDev* d) {
    ddc_delay_us(d, 150);
    ddc_pcf_set(d, true, kDdcStop);
    ddc_delay_us(d, 500);
    ddc_pcf_set(d, true, kDdcPin);
    ddc_pcf_set(d, true, kDdcIdle);
}

// mgras_i2cSetup: no readbacks, S1 is never read while ES0 is clear
bool ddc_setup(ImpactDev* d) {
    return ddc_pcf_set(d, true, kDdcPin) && ddc_pcf_set(d, false, kDdcOwnAddr) &&
           ddc_pcf_set(d, true, kDdcPin | kDdcEs1) && ddc_pcf_set(d, false, kDdcClock) &&
           ddc_pcf_set(d, true, kDdcIdle);
}

// mgras_i2cDcbProbe: the S0 data register echoes with ES0 set
bool ddc_present(ImpactDev* d) {
    if (!ddc_pcf_set(d, false, 0)) return false;
    ddc_delay_us(d, 500);
    static constexpr uint8_t kEcho[2] = {0x55, 0xaa};
    for (uint8_t v : kEcho)
        if (!ddc_pcf_set(d, true, kDdcEso) || !ddc_pcf_set(d, false, v) || !ddc_pcf_set(d, true, kDdcEso) ||
            ddc_pcf_get(d, false) != v)
            return false;
    return true;
}

// mgrasWaitForBus: /BB set, two rounds with a recovery in between
bool ddc_wait_bus(ImpactDev* d) {
    for (uint32_t round = 0; round < 2; round++) {
        for (uint32_t i = 0; i < kDdcBusPolls; i++) {
            const int32_t s = ddc_pcf_get(d, true);
            if (s < 0) return false;
            if (s & kDdcNotBusy) return ddc_delay_us(d, kDdcByteUs), true;
            ddc_delay_us(d, kDdcPollUs);
        }
        ddc_fixup(d);
    }
    return false;
}

// mgrasWaitForPIN0: the byte is done; bus error or lost arbitration end the transfer
int32_t ddc_wait_pin(ImpactDev* d, uint8_t& status) {
    for (uint32_t i = 0; i < kDdcPinPolls; i++) {
        const int32_t s = ddc_pcf_get(d, true);
        if (s < 0) return abi::kErrIo;
        status = static_cast<uint8_t>(s);
        if (s & kDdcLab) return abi::kI2cErrArbLost;
        if (s & kDdcBer) return abi::kI2cErrProto;
        if (!(s & kDdcPin)) return 0;
        ddc_delay_us(d, kDdcPollUs);
    }
    return abi::kErrTimedOut;
}

int32_t ddc_send_bytes(ImpactDev* d, const uint8_t* buf, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        uint8_t st = 0;
        if (!ddc_pcf_set(d, false, buf[i])) return abi::kErrIo;
        if (const int32_t r = ddc_wait_pin(d, st)) return r;
        if (st & kDdcLrb) return abi::kI2cErrNak;
        ddc_delay_us(d, kDdcByteUs);
    }
    return 0;
}

// A dummy S0 read starts the first byte; the last byte is NACKed and S1 ends the message before reading it
int32_t ddc_read_bytes(ImpactDev* d, uint8_t* buf, uint32_t n, uint8_t end) {
    for (uint32_t i = 0; i <= n; i++) {
        uint8_t st = 0;
        if (const int32_t r = ddc_wait_pin(d, st)) return r;
        if ((st & kDdcLrb) && i && i != n) return abi::kI2cErrNak;
        if (i + 1 == n && !ddc_pcf_set(d, true, kDdcNack)) return abi::kErrIo;
        if (i == n && !ddc_pcf_set(d, true, end)) return abi::kErrIo;
        const int32_t v = ddc_pcf_get(d, false);
        if (v < 0) return abi::kErrIo;
        if (i) buf[i - 1] = static_cast<uint8_t>(v);
        ddc_delay_us(d, i ? (i < n ? kDdcByteUs : 0) : 1);
    }
    return 0;
}

// i2c-algo-pcf ddc_pcf_xfer with IRIX's control values
int32_t ddc_pcf_xfer(i2c::Adapter& ad, i2c::Msg* msgs, size_t n) {
    ImpactDev* d = static_cast<ImpactDev*>(ad.priv);
    int32_t r = 0;
    for (size_t i = 0; i < n && !r; i++) {
        const i2c::Msg& m = msgs[i];
        const bool rd = m.flags & abi::kI2cMsgRead, last = i + 1 == n;
        if ((m.flags & (abi::kI2cMsgTen | abi::kI2cMsgNoStart | abi::kI2cMsgRecvLen)) || (rd && !m.len)) {
            r = abi::kErrNotImpl;
            break;
        }
        uint8_t st = 0;
        if (!ddc_pcf_set(d, false, static_cast<uint8_t>(m.addr << 1 | rd)) || (!i && !ddc_pcf_set(d, true, kDdcStart)))
            r = abi::kErrIo;
        if (!r) r = ddc_wait_pin(d, st);
        if (!r && (st & kDdcLrb)) r = abi::kI2cErrNak;
        if (r) break;
        ddc_delay_us(d, kDdcByteUs);
        if (rd) {
            r = ddc_read_bytes(d, m.buf, m.len, last ? kDdcStop : kDdcStart);
        } else {
            r = ddc_send_bytes(d, m.buf, m.len);
            if (!r && !ddc_pcf_set(d, true, last ? kDdcStop : kDdcStart)) r = abi::kErrIo;
        }
    }
    if (r && r != abi::kErrIo) ddc_fixup(d);
    return r ? r : static_cast<int32_t>(n);
}

constexpr i2c::AdapterOps kDdcPcfOps = {ddc_pcf_xfer, nullptr};

uint8_t ddc_edid_sum(const uint8_t* e) {
    uint8_t s = 0;
    for (uint32_t i = 0; i < 128; i++) s = static_cast<uint8_t>(s + e[i]);
    return s;
}

bool ddc_sgi_vendor(const uint8_t* e) { return e[8] == 0x4c && (e[9] == 0xe9 || e[9] == 0xf8); }

// mgras_validate_ddc_data repairs for SGI/SGX monitors (DDC §5)
bool ddc_edid_sgi_repair(uint8_t* e) {
    const uint8_t w = e[0x15], h = e[0x16];
    if (!ddc_sgi_vendor(e) || e[0x0a]) return false;
    switch (e[0x0b]) {
    case 0x10:
    case 0x12:
        if (w != 33 || h != 24) return false;
        break;
    case 0x01:
    case 0x02:
        if (w != 38 || h != 29) return false;
        break;
    case 0x11:
        if (w != 48 || h != 31) return false;
        break;
    default:
        return false;
    }
    e[0x24] |= 1; // 1280x1024@75
    for (uint32_t i = 0; i < 8; i++) e[i] = kDdcEdidHeader[i];
    return true;
}

// mgrasFixupSony24
void ddc_edid_sony24(uint8_t* e) {
    if (ddc_sgi_vendor(e) && e[0x0a] == 0x00 && e[0x0b] == 0x01 && e[0x15] == 48) e[0x0b] = 0x11;
}

bool ddc_header_ok(const uint8_t* e) {
    for (uint32_t i = 0; i < 8; i++)
        if (e[i] != kDdcEdidHeader[i]) return false;
    return true;
}

// The base block at offset 0: no device or a blank EEPROM (16 equal bytes) fail, a read that did not start at offset 0
// is realigned (findStartOfEDID)
bool ddc_read_base(i2c::Adapter& ad, uint8_t* e) {
    uint8_t off = 0, buf[128];
    i2c::Msg msgs[2] = {{kEdidI2cAddr, 0, 1, &off}, {kEdidI2cAddr, abi::kI2cMsgRead, 128, buf}};
    for (uint32_t attempt = 0; attempt < 2; attempt++) {
        if (i2c::transfer(ad, msgs, 2) != 2) return false;
        uint32_t i = 1;
        while (i < 16 && buf[i] == buf[0]) i++;
        if (i < 16) break;
        if (attempt) return false;
    }
    uint32_t start = 0;
    for (uint32_t i = 0; i < 128; i++) {
        uint32_t j = 0;
        while (j < 8 && buf[(i + j) % 128] == kDdcEdidHeader[j]) j++;
        if (j == 8) {
            start = i;
            break;
        }
    }
    for (uint32_t i = 0; i < 128; i++) e[i] = buf[(start + i) % 128];
    return true;
}

} // namespace

bool ddc_read_edid(ImpactDev* d, gpu::Vec<uint8_t>& out) {
    out.clear();
    if (!d->chip->ddc || !ddc_present(d) || !ddc_setup(d) || !ddc_wait_bus(d)) return false;
    i2c::Adapter ad;
    ad.ops = &kDdcPcfOps;
    ad.priv = d;
    ad.hw_func = abi::kI2cFuncI2c;
    ad.detect = false;
    ad.driver = "sgi-impact";
    i2c::set_name(ad, "IMPACT DDC");

    uint8_t e[128];
    if (!ddc_read_base(ad, e)) return false;
    const bool valid = ddc_header_ok(e) && !ddc_edid_sum(e);
    bool ok = false;
    if (valid && e[0x7e]) ok = edid_read_all(ad, out) && out.size() >= 128;
    if (!ok) {
        if (!valid && !ddc_edid_sgi_repair(e)) return false;
        ddc_edid_sony24(e);
        e[0x7e] = 0;
        e[0x7f] = static_cast<uint8_t>(e[0x7f] - ddc_edid_sum(e)); // ours: the parsers need a good checksum
        if (!out.append(e, 128)) return false;
    }
    d->edid_dpms = out[0x18] & 0x20;
    return true;
}

} // namespace fb::impact
