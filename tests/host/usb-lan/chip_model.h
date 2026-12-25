// Models of the SMSC LAN95xx and Microchip LAN78xx: registers, PHY and frame formats, with a list of forbidden accesses
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <vector>

using Bytes = std::vector<uint8_t>;

inline uint32_t get32(const uint8_t* p) { return uint32_t{p[0]} | uint32_t{p[1]} << 8 | uint32_t{p[2]} << 16 | uint32_t{p[3]} << 24; }
inline void put32(Bytes& b, uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i))); }

struct Phy {
    uint16_t int_source, int_mask, int_enable; // registers of the interrupt, bits that report the link
    bool gigabit;
    uint16_t partner = 0, gig_partner = 0; // what the other side offers
    bool cable = false, negotiated = false, latched_down = true;
    std::map<uint16_t, uint16_t> regs{};
    int reset_polls = 0;
    bool pending = false;

    uint16_t read(uint16_t reg) {
        if (reg == 0 && reset_polls && --reset_polls == 0) regs[0] = 0x1000;
        if (reg == 0) return regs[0];
        if (reg == 1) {
            const bool up = negotiated && !latched_down;
            latched_down = !negotiated;
            return static_cast<uint16_t>(0x7809 | (up ? 4 : 0) | (negotiated ? 0x20 : 0));
        }
        if (reg == 5) return negotiated ? partner : uint16_t{0};
        if (reg == 10) return negotiated && gigabit ? gig_partner : uint16_t{0};
        if (reg == int_source) {
            pending = false;
            return 0;
        }
        return regs[reg];
    }
    void write(uint16_t reg, uint16_t v) {
        if (reg == 0 && (v & 0x8000)) {
            regs.clear();
            regs[0] = 0x8000;
            reset_polls = 2;
            negotiated = false;
            return;
        }
        regs[reg] = v;
        if (reg == 0 && (v & 0x0200)) negotiate();
    }
    // The result of clause 28 counts only if the driver advertised everything it can do.
    void negotiate() {
        const uint16_t want = 0x0DE1;
        negotiated = cable && (regs[4] & want) == want && (!gigabit || (regs[9] & 0x0200));
        raise();
    }
    void raise() { pending = (regs[int_mask] & int_enable) == int_enable; }
    void plug(uint16_t p, uint16_t g = 0) {
        cable = true, partner = p, gig_partner = g;
        negotiate();
    }
    void unplug() {
        cable = negotiated = false, latched_down = true;
        raise();
    }
};

struct Chip {
    std::map<uint16_t, uint32_t> regs{};
    Phy phy{};
    std::vector<std::string> errors{};
    std::deque<Bytes> to_host{};   // transfers of the bulk IN pipe
    std::vector<Bytes> sent{};     // frames that went out on the wire
    std::map<uint8_t, int> cleared{}; // CLEAR_FEATURE(HALT) per endpoint
    uint16_t mii_access, mii_data;
    int busy = 0;
    int resets = 0;
    bool stuck = false; // a reset never ends
    uint8_t eeprom[6]{};

    virtual ~Chip() = default;
    virtual uint32_t read(uint16_t reg) = 0;
    virtual void write(uint16_t reg, uint32_t v) = 0;
    virtual bool interrupt() = 0;
    virtual uint32_t interrupt_bit() const = 0;
    virtual void transmit(const Bytes& t, uint32_t max_pkt) = 0;
    virtual bool receive(const std::vector<Bytes>& frames, const std::vector<uint32_t>& errors_of = {}) = 0;

    void fail(const std::string& s) { errors.push_back(s); }

    uint32_t mii_read(uint16_t reg) {
        if (reg == mii_access) return busy ? (--busy, regs[reg] | 1u) : regs[reg] & ~1u;
        if (busy) fail("MII data read while busy");
        return regs[reg];
    }
    void mii_write(uint16_t reg, uint32_t v) {
        if (busy) fail("MII write while busy");
        regs[reg] = v;
        if (reg != mii_access) return;
        if (!(v & 1u) || (v >> 11 & 31u) != 1u) return fail("MII access without busy bit or to another PHY");
        const uint16_t at = v >> 6 & 31u;
        if (v & 2u) phy.write(at, static_cast<uint16_t>(regs[mii_data]));
        else regs[mii_data] = phy.read(at);
        busy = 2;
    }
};

inline void add_fcs(Bytes& b) { b.insert(b.end(), {0xDE, 0xAD, 0xBE, 0xEF}); }

struct Lan95xx : Chip {
    Lan95xx() {
        mii_access = 0x114, mii_data = 0x118;
        phy.int_source = 29, phy.int_mask = 30, phy.int_enable = 0x50, phy.gigabit = false;
        reset();
    }
    void reset() {
        regs.clear();
        regs[0x00] = 0xEC000002, regs[0x2C] = 0, regs[0x100] = 0;
        regs[0x104] = 0xFFFF, regs[0x108] = ~0u;
        if (get32(eeprom)) regs[0x108] = get32(eeprom), regs[0x104] = eeprom[4] | uint32_t{eeprom[5]} << 8;
    }
    uint32_t read(uint16_t reg) override {
        if (reg == mii_access || reg == mii_data) return mii_read(reg);
        if (reg == 0x14 && !stuck) {
            const uint32_t v = regs[reg];
            regs[reg] &= ~8u;
            return v;
        }
        if (reg > 0x130 || (reg & 3u)) fail("read of a register that does not exist");
        return regs[reg];
    }
    void write(uint16_t reg, uint32_t v) override {
        if (reg == mii_access || reg == mii_data) return mii_write(reg, v);
        if (reg > 0x130 || (reg & 3u)) fail("write of a register that does not exist");
        if (reg == 0x08) return; // write 1 to clear
        if (reg == 0x14 && (v & 8u)) {
            reset();
            ++resets;
        }
        if (reg == 0x38 && (regs[0x100] & 4u)) fail("burst cap changed while receiving");
        regs[reg] = v;
    }
    bool interrupt() override { return phy.pending && (regs[0x68] & 0x8000u); }
    uint32_t interrupt_bit() const override { return 0x8000u; }
    void transmit(const Bytes& t, uint32_t) override {
        if (!(regs[0x100] & 8u) || !(regs[0x10] & 4u)) return fail("transmit while off");
        if (t.size() < 8) return fail("short transmit transfer");
        const uint32_t a = get32(t.data()), b = get32(t.data() + 4), n = a & 0x7FFu;
        if ((a & 0x3000u) != 0x3000u || (b & 0x7FFu) != n || t.size() != 8u + n) return fail("transmit header");
        sent.emplace_back(t.begin() + 8, t.end());
    }
    bool receive(const std::vector<Bytes>& frames, const std::vector<uint32_t>& bad) override {
        const uint32_t offset = regs[0x14] >> 9 & 3u;
        if (!(regs[0x100] & 4u)) return false;
        if (offset != 2u || (regs[0x14] & 0x1022u) != 0x1022u) fail("receive format or bulk in response not set");
        Bytes t;
        for (size_t i = 0; i < frames.size(); ++i) {
            Bytes f = frames[i];
            add_fcs(f);
            put32(t, static_cast<uint32_t>(f.size()) << 16 | (i < bad.size() ? bad[i] : 0u));
            t.insert(t.end(), offset, 0xA5);
            t.insert(t.end(), f.begin(), f.end());
            if (i + 1 < frames.size()) while (t.size() % 4) t.push_back(0xA5);
        }
        if (t.size() > regs[0x38] * 512u) fail("transfer above the burst cap");
        to_host.push_back(t);
        return true;
    }
};

struct Lan78xx : Chip {
    uint32_t id = 0x78000002;
    Lan78xx() {
        mii_access = 0x120, mii_data = 0x124;
        phy.int_source = 0x1A, phy.int_mask = 0x19, phy.int_enable = 0xA400, phy.gigabit = true;
        reset();
    }
    void reset() {
        regs.clear();
        regs[0x00] = id, regs[0x14] = 0x80, regs[0x100] = 0x1800 | 0x20000;
        regs[0x118] = 0xFFFF, regs[0x11C] = ~0u;
        if (get32(eeprom)) regs[0x11C] = get32(eeprom), regs[0x118] = eeprom[4] | uint32_t{eeprom[5]} << 8;
    }
    uint32_t read(uint16_t reg) override {
        if (reg == mii_access || reg == mii_data) return mii_read(reg);
        if (reg & 3u) fail("read of a register that does not exist");
        const uint32_t v = regs[reg];
        if (!stuck) {
            if (reg == 0x10) regs[reg] &= ~2u;
            if (reg == 0x14) regs[reg] = (v & 0x10u) ? (v & ~0x10u) | 0x80u : v;
            if (reg == 0xC0 || reg == 0xC4) regs[reg] &= ~(1u << 30);
        }
        return v;
    }
    bool on(uint16_t reg) { return regs[reg] & (reg < 0x100 ? 1u << 31 : 1u); }
    void write(uint16_t reg, uint32_t v) override {
        if (reg == mii_access || reg == mii_data) return mii_write(reg, v);
        if (reg & 3u) fail("write of a register that does not exist");
        if (reg == 0x0C) return; // write 1 to clear
        if (reg == 0x10 && (v & 2u)) {
            reset();
            ++resets;
            regs[reg] = v;
            return;
        }
        if (reg == 0x14 && (v & 0x10u)) v &= ~0x80u;
        if (reg == 0xC0 || reg == 0xC4) {
            const bool was = on(reg), now = v >> 31;
            if ((v & 1u << 30) && was) fail("FIFO reset while it runs");
            v = now ? v & ~(1u << 20) : was ? v | 1u << 20 : v;
            if (reg == 0xC4 && now && !was && !on(0x108)) fail("transmit FIFO on before the MAC");
            if (reg == 0xC4 && !now && was && !on(0x108)) fail("transmit MAC off before the FIFO");
            if (reg == 0xC0 && !now && was && on(0x104)) fail("receive FIFO off before the MAC");
        }
        if (reg == 0x104 || reg == 0x108) {
            const bool was = on(reg), now = v & 1u;
            if (reg == 0x104 && now && !was && !on(0xC0)) fail("receive MAC on before the FIFO");
            if (reg == 0x104 && was && now && (v ^ regs[reg]) >> 16) fail("frame length changed while receiving");
            v = now ? v & ~2u : was ? v | 2u : v;
        }
        if (reg == 0x100 && (on(0x104) || on(0x108)) && v != regs[reg]) fail("MAC mode changed while it runs");
        regs[reg] = v;
    }
    bool interrupt() override { return phy.pending && (regs[0x98] & 0x20000u); }
    uint32_t interrupt_bit() const override { return 0x20000u; }
    void transmit(const Bytes& t, uint32_t) override {
        if (!on(0x108) || !on(0xC4)) return fail("transmit while off");
        for (size_t at = 0; at < t.size(); at = (at + 3u) & ~size_t{3}) {
            if (t.size() - at < 8) return fail("short transmit transfer");
            const uint32_t a = get32(&t[at]), n = a & 0xFFFFFu;
            if (!(a & 1u << 22) || get32(&t[at + 4]) || at + 8u + n > t.size()) return fail("transmit header");
            sent.emplace_back(t.begin() + static_cast<long>(at) + 8, t.begin() + static_cast<long>(at + 8u + n));
            at += 8u + n;
        }
    }
    bool receive(const std::vector<Bytes>& frames, const std::vector<uint32_t>& bad) override {
        if (!on(0x104) || !on(0xC0)) return false;
        if ((regs[0x80] & 0x60u) != 0x60u || !(regs[0x10] & 0x10u)) fail("bulk in response or multiple frames not set");
        Bytes t;
        for (size_t i = 0; i < frames.size(); ++i) {
            Bytes f = frames[i];
            add_fcs(f);
            if (f.size() > (regs[0x104] >> 16 & 0x3FFFu)) fail("frame above the receive limit");
            put32(t, static_cast<uint32_t>(f.size()) | (i < bad.size() ? bad[i] : 0u));
            put32(t, 0x12345678u);
            t.insert(t.end(), 2, 0xA5);
            t.insert(t.end(), f.begin(), f.end());
            if (i + 1 < frames.size()) while (t.size() % 4) t.push_back(0xA5);
        }
        if (t.size() > regs[0x90] * 512u) fail("transfer above the burst cap");
        to_host.push_back(t);
        return true;
    }
};
