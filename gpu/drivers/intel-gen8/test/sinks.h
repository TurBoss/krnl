// Host test model of display sinks: EDID behind the GMBUS pins, DPCD and EDID behind the AUX channels
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <map>
#include <stdint.h>
#include <utility>
#include <vector>

namespace gen8_test {

// EDID with `ext` extension blocks; byte 8 + block numbers every block
inline std::vector<uint8_t> make_edid(uint32_t ext, uint8_t tag) {
    std::vector<uint8_t> e(128u * (1 + ext), 0);
    static constexpr uint8_t kHeader[] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
    for (uint32_t i = 0; i < 8; ++i) e[i] = kHeader[i];
    e[126] = static_cast<uint8_t>(ext);
    for (uint32_t b = 0; b <= ext; ++b) e[128 * b + 8 + (b ? 0 : 2)] = static_cast<uint8_t>(tag + b);
    return e;
}

// One detailed timing: kHz, active, blank, sync offset, sync width per direction, sync polarities
struct Dtd {
    uint32_t khz;
    uint16_t ha, hb, hso, hsw, va, vb, vso, vsw;
    bool hpos, vpos;
};

inline void block_sum(uint8_t* b) {
    uint8_t sum = 0;
    for (uint32_t i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + b[i]);
    b[127] = static_cast<uint8_t>(-sum);
}

// EDID 1.4 of a digital sink with up to four detailed timings, the first preferred; hdmi adds a CTA-861 block with
// the HDMI vendor data block
inline std::vector<uint8_t> make_edid_modes(const std::vector<Dtd>& dtds, bool hdmi) {
    std::vector<uint8_t> e(hdmi ? 256 : 128, 0);
    static constexpr uint8_t kHeader[] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
    for (uint32_t i = 0; i < 8; ++i) e[i] = kHeader[i];
    e[18] = 1, e[19] = 4, e[20] = 0x80 | 0x20, e[24] = 0x02, e[126] = hdmi ? 1 : 0;
    for (size_t n = 0; n < dtds.size() && n < 4; ++n) {
        const Dtd& t = dtds[n];
        uint8_t* p = &e[54 + 18 * n];
        p[0] = static_cast<uint8_t>(t.khz / 10), p[1] = static_cast<uint8_t>(t.khz / 10 >> 8);
        p[2] = static_cast<uint8_t>(t.ha), p[3] = static_cast<uint8_t>(t.hb), p[4] = static_cast<uint8_t>((t.ha >> 8) << 4 | t.hb >> 8);
        p[5] = static_cast<uint8_t>(t.va), p[6] = static_cast<uint8_t>(t.vb), p[7] = static_cast<uint8_t>((t.va >> 8) << 4 | t.vb >> 8);
        p[8] = static_cast<uint8_t>(t.hso), p[9] = static_cast<uint8_t>(t.hsw);
        p[10] = static_cast<uint8_t>((t.vso & 0xf) << 4 | (t.vsw & 0xf));
        p[11] = static_cast<uint8_t>((t.hso >> 8) << 6 | (t.hsw >> 8) << 4 | (t.vso >> 4) << 2 | t.vsw >> 4);
        p[17] = static_cast<uint8_t>(0x18 | (t.vpos ? 0x04 : 0) | (t.hpos ? 0x02 : 0));
    }
    block_sum(e.data());
    if (hdmi) {
        uint8_t* c = &e[128];
        c[0] = 0x02, c[1] = 3, c[2] = 4 + 6;
        static constexpr uint8_t kVsdb[] = {0x65, 0x03, 0x0c, 0x00, 0x10, 0x00}; // tag 3, length 5, OUI 000c03, CEC 1.0.0.0
        for (uint32_t i = 0; i < 6; ++i) c[4 + i] = kVsdb[i];
        block_sum(c);
    }
    return e;
}

// A DP receiver: DPCD and EDID over I2C-over-AUX; answers only at divider `need_div` if set. Training: clock
// recovery locks once every lane drives swing `want_vs` or reports MAX_SWING_REACHED, which it requests until then.
struct DpSink {
    std::vector<uint8_t> edid;
    std::map<uint32_t, uint8_t> dpcd;
    uint32_t need_div = 0;
    uint8_t i2c_off = 0, i2c_seg = 0;
    uint8_t want_vs = 0;
    uint32_t fail_rate = 0;         // channel equalization never completes at this link rate (kHz)
    std::vector<uint8_t> lane_sets; // TRAINING_LANE0_SET of every pattern write
    bool trained = false;

    void train() {
        const uint8_t pat = dpcd[0x102] & 0xf, lanes = dpcd[0x101] & 0x1f;
        if (!pat) return;
        lane_sets.push_back(dpcd[0x103]);
        bool cr = pat != 1 ? (dpcd[0x202] & 1) != 0 : true;
        for (uint32_t ln = 0; pat == 1 && ln < lanes; ++ln)
            if ((dpcd[0x103 + ln] & 3) < want_vs && !(dpcd[0x103 + ln] & 4)) cr = false;
        const bool eq = cr && pat != 1 && dpcd[0x100] * 27000u != fail_rate;
        trained = trained || eq;
        const uint8_t lane = static_cast<uint8_t>((cr ? 1 : 0) | (eq ? 6 : 0));
        dpcd[0x202] = static_cast<uint8_t>(lanes >= 2 ? lane | lane << 4 : lane);
        dpcd[0x203] = static_cast<uint8_t>(lanes >= 4 ? lane | lane << 4 : 0);
        dpcd[0x204] = eq ? 1 : 0;
        dpcd[0x206] = dpcd[0x207] = static_cast<uint8_t>(want_vs | want_vs << 4);
    }
};

// GMBUS0-3 at gm0 (vol 2c GMBUS0-GMBUS3): index reads at 0x50, segment pointer writes at 0x30. AUX control and
// data of DDI A-F (0x64010) and of the PCH channels B-D (0xe4110), answered from `dp` by control register.
struct Sinks {
    static constexpr uint32_t kAuxBusy = 1u << 31, kAuxDone = 1u << 30, kAuxTimeout = 1u << 28, kAuxRxErr = 1u << 25;
    std::map<uint32_t, DpSink> dp;
    std::map<uint32_t, uint32_t> aux; // AUX registers as the hardware shows them
    uint32_t aux_send = 0, aux_xfers = 0; // send bits of the last transaction, transactions

    static constexpr uint32_t kHwRdy = 1u << 11, kSatoer = 1u << 10, kActive = 1u << 9, kWaitPhase = 1u << 14;
    uint32_t gm0 = 0xc5100;
    std::map<uint32_t, std::vector<uint8_t>> ddc; // EDID by GMBUS pin
    uint32_t pin = 0, status = 0, seg = 0, ptr = 0, remaining = 0, data = 0;
    bool active = false;
    uint32_t reads = 0; // index reads started

    const std::vector<uint8_t>* sink() const {
        const auto it = ddc.find(pin);
        return it == ddc.end() ? nullptr : &it->second;
    }

    static uint32_t aux_ctl(uint32_t r) {
        for (uint32_t n = 0; n < 6; ++n)
            if (r >= 0x64010 + n * 0x100 && r < 0x64028 + n * 0x100) return 0x64010 + n * 0x100;
        for (uint32_t n = 1; n < 4; ++n)
            if (r >= 0xe4010 + n * 0x100 && r < 0xe4028 + n * 0x100) return 0xe4010 + n * 0x100;
        return 0;
    }

    bool read(uint32_t r, uint32_t& v) {
        if (aux_ctl(r)) return v = aux[r], true;
        if (r == gm0 + 8) return v = status | (active ? kActive : 0), true;
        if (r != gm0 + 12) return false;
        v = 0;
        const std::vector<uint8_t>* s = sink();
        for (uint32_t b = 0; b < 4 && remaining; ++b, --remaining) {
            const uint32_t at = seg * 256 + ptr++;
            v |= uint32_t{s && at < s->size() ? (*s)[at] : uint8_t{0xff}} << (8 * b);
        }
        if (!remaining) status = (status & ~kHwRdy) | kWaitPhase;
        return true;
    }

    void written(uint32_t r, uint32_t v) {
        if (const uint32_t ctl = aux_ctl(r)) {
            if (r != ctl) aux[r] = v;
            else if (v & kAuxBusy) aux_xfer(ctl, v);
            else aux[ctl] &= ~(v & (kAuxDone | kAuxTimeout | kAuxRxErr));
            return;
        }
        if (r == gm0) pin = v & 0x1f;
        else if (r == gm0 + 12) data = v;
        else if (r == gm0 + 4) gmbus1(v);
    }

    void gmbus1(uint32_t v) {
        if (v & 1u << 31) return void((status = 0, active = false)); // SW_CLR_INT
        if (!(v & 1u << 30)) return;
        const uint32_t cycle = v >> 25 & 7, addr = v >> 1 & 0x7f, count = v >> 16 & 0x1ff;
        if (cycle & 4) return void((active = false, status = 0, seg = 0)); // STOP
        active = true;
        if (!sink() || (addr != 0x50 && addr != 0x30) || ((v & 1) && addr != 0x50)) return void(status = kSatoer);
        if (v & 1) {
            if (cycle & 2) ptr = v >> 8 & 0xff; // INDEX cycle
            remaining = count, ++reads;
            status = count ? kHwRdy : kWaitPhase;
        } else {
            (addr == 0x30 ? seg : ptr) = data & 0xff;
            status = kHwRdy | kWaitPhase;
        }
    }

    // One AUX transaction as xe's sim answers it: native DPCD reads and writes, I2C writes and reads at 0x50/0x30
    void aux_xfer(uint32_t ctl, uint32_t v) {
        const uint32_t size = v >> 20 & 0x1f;
        aux_send = v & ~(kAuxBusy | kAuxDone | kAuxTimeout | kAuxRxErr | 0x1fu << 20), ++aux_xfers;
        uint8_t tx[20]{}, rx[20]{};
        for (uint32_t i = 0; i < 5; ++i)
            for (uint32_t b = 0; b < 4; ++b) tx[i * 4 + b] = static_cast<uint8_t>(aux[ctl + 4 + i * 4] >> (24 - 8 * b));
        const auto it = dp.find(ctl);
        if (it == dp.end() || size < 3 || (it->second.need_div && (v & 0x7ff) != it->second.need_div))
            return void(aux[ctl] = kAuxDone | kAuxTimeout);
        DpSink& s = it->second;
        const uint8_t req = tx[0] >> 4;
        const uint32_t addr = (tx[0] & 0xfu) << 16 | uint32_t{tx[1]} << 8 | tx[2], len = size >= 4 ? tx[3] + 1u : 0;
        uint32_t rx_len = 1;
        if (req == 0x9) {
            for (uint32_t i = 0; i < len; ++i) rx[1 + i] = s.dpcd.count(addr + i) ? s.dpcd[addr + i] : 0;
            rx_len = 1 + len;
        } else if (req == 0x8) {
            for (uint32_t i = 0; i < len; ++i) s.dpcd[addr + i] = tx[4 + i];
            if (addr <= 0x102 && addr + len > 0x102) s.train();
        } else if ((req & ~4) == 0x0) {
            if (addr == 0x50 || addr == 0x30) {
                if (len == 1) (addr == 0x30 ? s.i2c_seg : s.i2c_off) = tx[4];
            } else {
                rx[0] = 0x40; // I2C NACK
            }
        } else if ((req & ~4) == 0x1 && addr == 0x50) {
            for (uint32_t i = 0; i < len; ++i) {
                const uint32_t at = s.i2c_seg * 256u + s.i2c_off++;
                rx[1 + i] = at < s.edid.size() ? s.edid[at] : 0xff;
            }
            rx_len = 1 + len;
            if (req == 0x1) s.i2c_seg = 0; // stop
        } else {
            rx[0] = req & 8 ? 0x10 : 0x40;
        }
        for (uint32_t i = 0; i < 5; ++i) {
            uint32_t w = 0;
            for (uint32_t b = 0; b < 4; ++b) w = w << 8 | rx[i * 4 + b];
            aux[ctl + 4 + i * 4] = w;
        }
        aux[ctl] = kAuxDone | rx_len << 20;
    }
};

// DPCD receiver capabilities: revision, max link rate code, max lanes with enhanced framing
inline DpSink dp_sink(uint8_t rev, uint8_t rate, uint8_t lanes, std::vector<uint8_t> edid) {
    DpSink s;
    s.edid = std::move(edid);
    s.dpcd[0] = rev, s.dpcd[1] = rate, s.dpcd[2] = static_cast<uint8_t>(0x80 | lanes);
    return s;
}

} // namespace gen8_test
