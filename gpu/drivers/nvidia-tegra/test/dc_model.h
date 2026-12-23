// Register-level host model of the Tegra20/30 display path: CAR (PLL_D/D2, sources, gates), DC A/B, HDMI, I2C, GPIO
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace model {

constexpr uintptr_t kCar = 0x60006000, kDcA = 0x54200000, kDcB = 0x54240000, kHdmi = 0x54280000;
constexpr uintptr_t kI2c = 0x7000c700, kGpio = 0x6000d000, kBlock = 0x40000;

// DC words outside the double-buffered state (DC_CMD_* except DISPLAY_COMMAND)
inline bool dc_unshadowed(uint32_t word) { return word < 0x400 && word != 0x032; }

struct Dc {
    uint32_t clk = 0;
    std::map<uint32_t, uint32_t> direct;
    std::map<uint32_t, uint32_t> asm_[4], act[4]; // [0] general, [1..3] window A..C
    uint32_t pending = 0, armed = 0;
    uint32_t vblank_status = 0;
};

struct Model {
    bool t30 = true;
    std::map<uint32_t, uint32_t> car;
    Dc dc[2];
    std::map<uint32_t, uint32_t> hdmi, gpio;
    uint32_t sor_pwr_busy = 0;
    // I2C
    std::map<uint32_t, uint32_t> i2c;
    std::vector<uint32_t> tx, rx;
    bool eeprom = true, segment_ack = true;
    std::vector<uint8_t> edid;
    uint32_t edid_ptr = 0, edid_seg = 0, nacks = 0, xfers = 0;
    // HPD
    uint32_t hpd_pin = 13 * 8 + 7;
    bool hpd = true;
    uint32_t i2c_clk = 103;
    // time and checks
    uint64_t us = 0;
    uint64_t next_frame = 16667;
    std::vector<std::string> violations;
    uint32_t ac_writes = 0;

    uint32_t hdmi_clk() const { return 51; }
    bool gated(uint32_t clk) const {
        const uint32_t enb[] = {0x010, 0x014, 0x018, 0x360, 0x364}, rst[] = {0x004, 0x008, 0x00c, 0x358, 0x35c};
        auto get = [&](uint32_t r) {
            auto it = car.find(r);
            return it == car.end() ? 0u : it->second;
        };
        return !(get(enb[clk / 32]) & (1u << (clk % 32))) || (get(rst[clk / 32]) & (1u << (clk % 32)));
    }
    void violation(const char* what, uintptr_t a) {
        char b[96];
        std::snprintf(b, sizeof(b), "%s at 0x%08lx", what, static_cast<unsigned long>(a));
        violations.push_back(b);
    }

    // CAR
    uint32_t plld_base() const { return 0xd0; }
    uint32_t plld2_base() const { return 0x4b8; }
    bool pll_on(uint32_t base) const {
        auto it = car.find(base);
        return it != car.end() && (it->second & (1u << 30));
    }
    // Mux index of a clock source register to the PLL base it selects (display PLLs only), 0 otherwise
    uint32_t mux_pll(uint32_t v) const {
        if (t30) {
            const uint32_t sel = v >> 29;
            return sel == 2 ? plld_base() : sel == 5 ? plld2_base() : 0;
        }
        return (v >> 30) == 1 ? plld_base() : 0;
    }
    // CLK_ENB/RST_DEV set and clear registers per bank (Linux drivers/clk/tegra/clk.h:21-52)
    bool car_setclr(uint32_t off, uint32_t v) {
        const uint32_t enb_set[] = {0x320, 0x328, 0x330, 0x440, 0x448}, rst_set[] = {0x300, 0x308, 0x310, 0x430, 0x438};
        const uint32_t enb[] = {0x010, 0x014, 0x018, 0x360, 0x364}, rst[] = {0x004, 0x008, 0x00c, 0x358, 0x35c};
        for (uint32_t b = 0; b < 5; ++b)
            for (uint32_t clr = 0; clr < 2; ++clr) {
                if (off == enb_set[b] + clr * 4) car[enb[b]] = clr ? car[enb[b]] & ~v : car[enb[b]] | v;
                else if (off == rst_set[b] + clr * 4) car[rst[b]] = clr ? car[rst[b]] & ~v : car[rst[b]] | v;
                else continue;
                return true;
            }
        return false;
    }
    void car_write(uint32_t off, uint32_t v) {
        if (car_setclr(off, v)) return;
        if (off == 0x138 || off == 0x13c || off == 0x18c) {
            const uint32_t old = car[off], op = mux_pll(old), np = mux_pll(v);
            const uint32_t mask = t30 ? 7u << 29 : 3u << 30;
            if ((old & mask) != (v & mask)) {
                if (op && !pll_on(op)) violation("mux switch away from a stopped PLL", kCar + off);
                if (np && !pll_on(np)) violation("mux switch to a stopped PLL", kCar + off);
            }
        }
        car[off] = v;
    }
    uint32_t car_read(uint32_t off) {
        uint32_t v = car[off];
        if ((off == plld_base() || off == plld2_base()) && (v & (1u << 30))) v |= 1u << 27;
        return v;
    }

    // DC: writes to the double-buffered state go to the assembly copy of the selected window or the general state
    uint32_t dc_sel(const Dc& d) const {
        auto it = d.direct.find(0x042);
        const uint32_t h = it == d.direct.end() ? 0 : it->second;
        for (uint32_t w = 0; w < 3; ++w)
            if (h & (0x10u << w)) return w + 1;
        return 1;
    }
    std::map<uint32_t, uint32_t>& dc_bank(Dc& d, uint32_t word, bool active) {
        const uint32_t b = word >= 0x700 ? dc_sel(d) : 0;
        return active ? d.act[b] : d.asm_[b];
    }
    bool dc_running(Dc& d) { return (d.act[0][0x032] >> 5) & 3; }
    void latch(Dc& d, uint32_t mask) {
        for (uint32_t b = 0; b < 4; ++b)
            if (mask & (1u << b))
                for (auto& kv : d.asm_[b]) d.act[b][kv.first] = kv.second;
        d.pending &= ~mask;
    }
    void dc_write(Dc& d, uint32_t word, uint32_t v) {
        if (word == 0x041) {
            d.armed |= (v >> 8) & 0xf;
            const uint32_t req = v & 0xf;
            if (req & ~d.armed) violation("ACT_REQ without UPDATE", word);
            d.pending |= req;
            d.armed &= ~req;
            if (req && !dc_running(d)) latch(d, d.pending);
            if (req) ++ac_writes;
            return;
        }
        if (word == 0x037) {
            d.vblank_status &= ~v;
            return;
        }
        if (dc_unshadowed(word)) {
            d.direct[word] = v;
            return;
        }
        dc_bank(d, word, false)[word] = v;
    }
    uint32_t dc_read(Dc& d, uint32_t word) {
        if (word == 0x041) return d.pending;
        if (word == 0x037) return d.vblank_status;
        if (dc_unshadowed(word)) return d.direct[word];
        return dc_bank(d, word, d.direct[0x040] & 1)[word];
    }
    void frame() {
        for (Dc& d : dc) {
            if (!dc_running(d)) continue;
            latch(d, d.pending);
            if (d.direct[0x039] & 4) d.vblank_status |= 4;
        }
    }
    void delay(uint32_t n) {
        us += n ? n : 1;
        while (us >= next_frame) {
            frame();
            next_frame += 16667;
        }
    }

    // I2C packet mode: three header words, then the payload of a write
    void i2c_exec() {
        if (tx.size() < 3) return;
        const uint32_t len = (tx[1] & 0xfff) + 1, h = tx[2], addr = (h >> 1) & 0x7f;
        const bool read = h & (1u << 19);
        const size_t need = 3 + (read ? 0 : (len + 3) / 4);
        if (tx.size() < need) return;
        ++xfers;
        const bool ack = (addr == 0x50 && eeprom) || (addr == 0x30 && segment_ack && eeprom);
        if (!ack) {
            ++nacks;
            i2c[0x068] |= 1u << 3;
            tx.clear();
            return;
        }
        if (read) {
            for (uint32_t i = 0; i < len; i += 4) {
                uint32_t w = 0;
                for (uint32_t j = 0; j < 4 && i + j < len; ++j) {
                    const uint32_t a = edid_seg * 256 + edid_ptr++;
                    w |= uint32_t{a < edid.size() ? edid[a] : 0xffu} << (8 * j);
                }
                rx.push_back(w);
            }
            edid_ptr &= 0xff;
        } else {
            const uint8_t first = static_cast<uint8_t>(tx[3]);
            if (addr == 0x30) edid_seg = first;
            else edid_ptr = first;
        }
        if (!(h & (1u << 16)) && addr == 0x50) edid_seg = 0; // segment pointer resets at STOP
        tx.clear();
        i2c[0x068] |= 1u << 7;
    }
    void i2c_write(uint32_t off, uint32_t v) {
        if (off == 0x050) {
            tx.push_back(v);
            i2c_exec();
        } else if (off == 0x05c) {
            if (v & 3) tx.clear(), rx.clear();
            i2c[off] = v & ~3u;
        } else if (off == 0x068) {
            i2c[off] &= ~v;
        } else {
            i2c[off] = v;
        }
    }
    uint32_t i2c_read(uint32_t off) {
        if (off == 0x054) {
            if (rx.empty()) {
                violation("RX FIFO underrun", kI2c + off);
                return 0;
            }
            const uint32_t w = rx.front();
            rx.erase(rx.begin());
            return w;
        }
        if (off == 0x060) return (8u << 4) | static_cast<uint32_t>(rx.size() > 8 ? 8 : rx.size());
        return i2c[off];
    }

    // GPIO: masked writes at the upper offset update CNF/OE/OUT
    uint32_t gpio_stride() const { return t30 ? 0x100 : 0x80; }
    uint32_t gpio_upper() const { return t30 ? 0x80 : 0x800; }
    void gpio_write(uint32_t off, uint32_t v) {
        const uint32_t port_end = gpio_stride();
        const uint32_t in_bank = off % port_end;
        if (t30 ? (in_bank >= 0x80) : (off >= 0x800)) {
            const uint32_t base = off - gpio_upper();
            gpio[base] = (gpio[base] & ~(v >> 8)) | (v & (v >> 8) & 0xff);
            return;
        }
        gpio[off] = v;
    }
    uint32_t gpio_read(uint32_t off) {
        const uint32_t in = (hpd_pin >> 5) * gpio_stride() + ((hpd_pin >> 3) & 3) * 4 + 0x30;
        if (off == in) return hpd ? 1u << (hpd_pin & 7) : 0;
        return gpio[off];
    }

    uint32_t rd(uintptr_t a) {
        if (a >= kCar && a < kCar + 0x1000) return car_read(static_cast<uint32_t>(a - kCar));
        for (uint32_t h = 0; h < 2; ++h) {
            const uintptr_t base = h ? kDcB : kDcA;
            if (a >= base && a < base + kBlock) {
                if (gated(h ? 26 : 27)) violation("DC read while gated", a);
                return dc_read(dc[h], static_cast<uint32_t>(a - base) / 4);
            }
        }
        if (a >= kHdmi && a < kHdmi + kBlock) {
            if (gated(51)) violation("HDMI read while gated", a);
            const uint32_t off = static_cast<uint32_t>(a - kHdmi);
            if (off == 0x55 * 4 && sor_pwr_busy) {
                --sor_pwr_busy;
                return hdmi[off];
            }
            if (off == 0x55 * 4) return hdmi[off] & ~(1u << 31);
            return hdmi[off];
        }
        if (a >= kI2c && a < kI2c + 0x100) {
            if (gated(i2c_clk)) violation("I2C read while gated", a);
            return i2c_read(static_cast<uint32_t>(a - kI2c));
        }
        if (a >= kGpio && a < kGpio + 0x1000) return gpio_read(static_cast<uint32_t>(a - kGpio));
        violation("read outside the model", a);
        return 0;
    }
    void wr(uintptr_t a, uint32_t v) {
        if (a >= kCar && a < kCar + 0x1000) return car_write(static_cast<uint32_t>(a - kCar), v);
        for (uint32_t h = 0; h < 2; ++h) {
            const uintptr_t base = h ? kDcB : kDcA;
            if (a >= base && a < base + kBlock) {
                if (gated(h ? 26 : 27)) violation("DC write while gated", a);
                return dc_write(dc[h], static_cast<uint32_t>(a - base) / 4, v);
            }
        }
        if (a >= kHdmi && a < kHdmi + kBlock) {
            if (gated(51)) violation("HDMI write while gated", a);
            const uint32_t off = static_cast<uint32_t>(a - kHdmi);
            if (off == 0x55 * 4 && (v & (1u << 31))) sor_pwr_busy = 3;
            hdmi[off] = v;
            return;
        }
        if (a >= kI2c && a < kI2c + 0x100) {
            if (gated(i2c_clk)) violation("I2C write while gated", a);
            return i2c_write(static_cast<uint32_t>(a - kI2c), v);
        }
        if (a >= kGpio && a < kGpio + 0x1000) return gpio_write(static_cast<uint32_t>(a - kGpio), v);
        violation("write outside the model", a);
    }

    // Reset state after a cold boot without display: 12 MHz oscillator, PLL_P 408 MHz, display blocks gated
    void cold(bool tegra30) {
        *this = Model{};
        t30 = tegra30;
        car[0x50] = tegra30 ? 8u << 28 : 2u << 30;
        car[0xa0] = (1u << 30) | 12u | (408u << 8);
        car[0x004] = car[0x008] = car[0x00c] = car[0x358] = car[0x35c] = 0xffffffffu;
        hpd_pin = 13 * 8 + 7;
        i2c_clk = tegra30 ? 103 : 54;
    }
};

} // namespace model
