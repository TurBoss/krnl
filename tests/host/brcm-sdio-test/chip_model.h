// Model of a Broadcom Wi-Fi chip on SDIO: card registers, backplane, SDPCM firmware and an access point behind it
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <array>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <vector>

#include "abi/endian.h"
#include "crypto/aes_modes.h"
#include "crypto/hmac.h"
#include "crypto/sha1.h"
#include "net/wifi/crypto.h"

using Bytes = std::vector<uint8_t>;

inline void put16(Bytes& b, uint32_t v) { b.push_back(uint8_t(v)), b.push_back(uint8_t(v >> 8)); }
inline void put32(Bytes& b, uint32_t v) { put16(b, v), put16(b, v >> 16); }
inline void put16be(Bytes& b, uint32_t v) { b.push_back(uint8_t(v >> 8)), b.push_back(uint8_t(v)); }
inline void put32be(Bytes& b, uint32_t v) { put16be(b, v >> 16), put16be(b, v); }
inline void append(Bytes& b, const void* p, size_t n) { b.insert(b.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n); }

struct ChipModel {
    static constexpr uint32_t kCc = 0x18000000u, kSdio = 0x18004000u, kErom = 0x18109000u;
    struct Core { uint32_t id, rev, base, wrap; bool in_reset; uint32_t ioctl; };

    // --- what the test sets ---
    uint16_t id;                // 0x4330, 0x4345 or 43430
    bool cm3;                   // the Cortex-M3 of the first and the last
    Bytes firmware;             // that starts it
    Bytes nvram;                // expected at the end of the RAM, with its token; empty: none
    uint8_t mac[6] = {0x00, 0x90, 0x4C, 0x11, 0x22, 0x33};
    uint32_t credit_window = 4;
    uint8_t held_priorities = 0;
    bool hold_message4 = false;
    bool grant = true;          // new credits come with frames from the chip
    int fail_read = -1, fail_write = -1; // CMD53 of function 2 until one ends in a data error
    uint8_t ap[6] = {0xAA, 0xBB, 0xCC, 0, 0, 1}, other_ap[6] = {0xAA, 0xBB, 0xCC, 0, 0, 2};
    std::string ssid = "krnl", pass = "correct horse";
    uint32_t hold_polls = 0;
    bool deny_join = false;     // the firmware has no "join"
    uint16_t beacon_spec = 0;

    // --- what the test looks at ---
    std::vector<std::string> errors, trace;
    std::vector<Bytes> at_ap;   // Ethernet frames
    std::map<std::string, Bytes> vars;
    std::map<uint32_t, Bytes> commands;
    std::vector<Bytes> keys;
    uint32_t starts = 0, commands_seen = 0, naks = 0, max_open_credits = 0, joins = 0;
    bool associated = false, m4_seen = false;

    std::vector<Core> cores;
    std::vector<uint32_t> erom;
    Bytes ram;
    uint32_t ram_base;

    explicit ChipModel(uint16_t chip_id) : id(chip_id), cm3(chip_id != 0x4345u) {
        if (id == 43430u) {
            cores = {{0x800, 49, kCc, 0x18100000, false, 1}, {0x812, 38, 0x18001000, 0x18101000, true, 0}, {0x82A, 7, 0x18002000, 0x18102000, false, 1},
                     {0x829, 18, kSdio, 0x18104000, false, 1}, {0x80E, 24, 0x18003000, 0x18103000, true, 0}, {0x827, 24, kCc, 0, false, 0}};
            ram.resize(16 * 32768);
            ram_base = 0;
        } else if (cm3) {
            cores = {{0x800, 37, kCc, 0x18100000, false, 1}, {0x812, 23, 0x18001000, 0x18101000, true, 0}, {0x82A, 3, 0x18002000, 0x18102000, false, 1},
                     {0x829, 10, kSdio, 0x18104000, false, 1}, {0x80E, 16, 0x18003000, 0x18103000, true, 0}, {0x827, 12, kCc, 0, false, 0}};
            ram.resize(9 * 32768);
            ram_base = 0;
        } else {
            cores = {{0x800, 54, kCc, 0x18100000, false, 1}, {0x812, 60, 0x18001000, 0x18101000, true, 0}, {0x83E, 7, 0x18002000, 0x18102000, false, 1},
                     {0x829, 21, kSdio, 0x18104000, false, 1}, {0x827, 27, kCc, 0, false, 0}};
            ram.resize(0xC8000);
            ram_base = 0x198000;
        }
        beacon_spec = cm3 ? 0x2B06 : 0x1006; // channel 6, 20 MHz
        build_erom();
        power_on();
    }

    void power_on() {
        selected = false;
        cccr = {};
        cccr[8] = 0x02;                   // capabilities: high speed only, so four data lines are allowed
        cccr[9] = 0x00, cccr[10] = 0x10;  // CIS at 0x1000
        window = 0;
        chip_clk = 0;
        running = false;
        int_status = int_mask = 0;
        block[0] = block[1] = block[2] = 0;
        to_host.clear();
        current.clear();
        partial.clear();
        tx_seq = 0, expect_seq = 0xFF, granted = 0;
        associated = false;
    }

    // --- SDIO ---

    // False: no answer
    bool command(uint32_t op, uint32_t arg, uint32_t* resp) {
        note(op, arg);
        *resp = 0;
        switch (op) {
        case 5:
            if (selected) return false;
            *resp = 0x20FF8000u | (arg ? 1u << 31 : 0u);
            return true;
        case 3: *resp = 0x00010000u; return true;
        case 7: return selected = arg >> 16 == 1u;
        case 52: return direct(arg, resp);
        case 53:
            if (!selected) return false;
            *resp = 0x1000u;
            return true;
        default: errors.push_back("command " + std::to_string(op)); return false;
        }
    }

    static uint32_t bytes_of(uint32_t arg, uint32_t block_bytes) {
        const uint32_t n = arg & 0x1FFu;
        return arg >> 27 & 1u ? n * block_bytes : n ? n : 512u;
    }

    // Data of a CMD53; false: a CRC error
    bool read(uint32_t arg, Bytes& out) {
        const uint32_t fn = arg >> 28 & 7u, addr = arg >> 9 & 0x1FFFFu, len = bytes_of(arg, block[fn]);
        out.assign(len, 0);
        if (fn == 1u) {
            if (!(addr & 0x8000u) || len != 4u) errors.push_back("odd backplane read");
            abi::wr_le32(out.data(), bp_read(window | (addr & 0x7FFFu)));
            return true;
        }
        if (arg >> 26 & 1u) errors.push_back("frames come from a fixed address");
        need_frames();
        if (fail_read >= 0 && fail_read-- == 0) return false;
        if (current.empty() && !to_host.empty()) {
            current = to_host.front();
            at = 0;
        }
        for (uint32_t i = 0; i < len && at + i < current.size(); ++i) out[i] = current[at + i];
        at += len;
        if (!current.empty() && at >= current.size()) {
            to_host.pop_front();
            current.clear();
        }
        return true;
    }

    bool write(uint32_t arg, const Bytes& data) {
        const uint32_t fn = arg >> 28 & 7u, addr = arg >> 9 & 0x1FFFFu;
        if (data.size() != bytes_of(arg, block[fn])) errors.push_back("length of a transfer");
        if (fn == 1u) {
            const uint32_t to = window | (addr & 0x7FFFu);
            if (to - ram_base < ram.size()) {
                ram_write(to - ram_base, data);
            } else if (data.size() == 4u && (addr & 0x8000u)) {
                bp_write(to, abi::rd_le32(data.data()));
            } else {
                errors.push_back("odd backplane write");
            }
            return true;
        }
        need_frames();
        if (fail_write >= 0 && fail_write-- == 0) return false;
        append(partial, data.data(), data.size());
        while (partial.size() >= 4u && partial.size() >= abi::rd_le16(partial.data())) {
            frame_in(partial);
            partial.clear();
        }
        return true;
    }

    uint8_t clock_request() const { return chip_clk; }
    bool interrupt() const { return (cccr[4] & 1u) && (cccr[4] & 6u) && (int_status & int_mask); }

    // --- firmware ---

    void raise(uint32_t bits) { int_status |= bits; }

    void send(uint8_t channel, const Bytes& payload) {
        Bytes f(12);
        const uint32_t len = 12u + uint32_t(payload.size());
        abi::wr_le16(f.data(), uint16_t(len));
        abi::wr_le16(f.data() + 2, uint16_t(~len));
        f[4] = tx_seq++, f[5] = channel, f[7] = 12, f[8] = held_priorities;
        if (grant) granted = uint8_t(expect_seq + credit_window);
        f[9] = granted;
        append(f, payload.data(), payload.size());
        to_host.push_back(f);
        raise(1u << 6);
    }

    void send_eth(const Bytes& eth, uint8_t channel = 2) {
        Bytes p = {0x20, 0, 0, 1, 1, 2, 3, 4}; // four bytes of firmware signals before the frame
        append(p, eth.data(), eth.size());
        send(channel, p);
    }

    void send_event(uint32_t type, uint32_t status, uint16_t flags = 0, const Bytes& data = {}, uint8_t channel = 1) {
        Bytes e;
        append(e, mac, 6), append(e, ap, 6);
        put16be(e, 0x886C);
        put16be(e, 0x8001), put16be(e, uint32_t(data.size()) + 58u);
        append(e, "\0\0\x10\x18", 4);
        put16be(e, 1);
        put16be(e, 2), put16be(e, flags), put32be(e, type), put32be(e, status), put32be(e, 0), put32be(e, 0), put32be(e, uint32_t(data.size()));
        append(e, ap, 6);
        e.resize(e.size() + 18);
        append(e, data.data(), data.size());
        send_eth(e, channel);
    }

    void halt() {
        running = false;
        mail = 1u << 4;
        raise(1u << 7);
    }

    // --- the access point: message 1 and 3 of the handshake, a new group key ---

    uint8_t anonce[32]{}, snonce[32]{}, ptk[48]{}, gtk[16]{};
    uint64_t replay = 0;
    uint8_t gtk_id = 1;

    void eapol(uint16_t info, const Bytes& key_data, bool mic) {
        Bytes k(95);
        k[0] = 2;
        abi::wr_be16(k.data() + 1, info);
        abi::wr_be16(k.data() + 3, info & 8u ? 16 : 0);
        abi::wr_be64(k.data() + 5, ++replay);
        if (info & 8u) std::memcpy(k.data() + 13, anonce, 32);
        if (info & 0x1000u) k[61] = 0x34, k[62] = 0x12, k[63] = 0x56; // receive counter of the group key
        abi::wr_be16(k.data() + 93, uint16_t(key_data.size()));
        append(k, key_data.data(), key_data.size());
        Bytes body = {2, 3};
        put16be(body, uint32_t(k.size()));
        append(body, k.data(), k.size());
        if (mic) {
            uint8_t sum[20];
            crypto::hmac<crypto::Sha1>(sum, ptk, 16, body.data(), body.size());
            std::memcpy(body.data() + 4 + 77, sum, 16);
        }
        Bytes eth;
        append(eth, mac, 6), append(eth, ap, 6);
        put16be(eth, 0x888E);
        append(eth, body.data(), body.size());
        send_eth(eth);
    }
    void message1() {
        for (int i = 0; i < 32; ++i) anonce[i] = uint8_t(i * 7 + starts + joins);
        eapol(0x008A, {}, false);
    }
    Bytes wrapped_gtk() {
        Bytes kde = {0xDD, 22, 0x00, 0x0F, 0xAC, 1, gtk_id, 0};
        append(kde, gtk, 16);
        Bytes out(kde.size() + 8);
        crypto::aes_key_wrap(out.data(), ptk + 16, kde.data(), kde.size() / 8);
        return out;
    }
    // The radio takes the answer to message 3 only a little later.
    void hold_answer() {
        held_priorities = 4;
        hold_polls = 5000;
    }
    void time_passes() {
        if (!hold_polls || --hold_polls) return;
        held_priorities = 0;
        send(2, {});
    }
    void message3() { eapol(0x13CA, wrapped_gtk(), true); }
    void group_message() { eapol(0x1382, wrapped_gtk(), true); }

private:
    bool selected = false, running = false;
    std::array<uint8_t, 256> cccr{};
    uint32_t window = 0, block[8]{}, int_status = 0, int_mask = 0, mail = 0, clk_polls = 0;
    uint8_t chip_clk = 0, tx_seq = 0, expect_seq = 0xFF, granted = 0;
    uint32_t bank = 0, at = 0;
    std::deque<Bytes> to_host;
    Bytes current, partial;

    void note(uint32_t op, uint32_t arg) {
        char b[64];
        snprintf(b, sizeof(b), "%u:%08x", op, arg);
        trace.push_back(b);
    }

    void build_erom() {
        for (const Core& c : cores) {
            const uint32_t wraps = c.wrap ? 1u : 0u;
            erom.push_back(0xBFu << 24 >> 4 | c.id << 8 | 1u);
            erom.push_back(c.rev << 24 | wraps << 14 | 1u << 9 | wraps << 4 | 1u);
            if (wraps) erom.push_back(0x3u);
            erom.push_back(c.base | 0x5u);
            if (c.id == 0x812) erom.push_back(0x20000000u | 3u << 4 | 0x5u), erom.push_back(0x00100000u); // a region with its size
            if (c.id == 0x829) erom.push_back(0x30000000u | 0xDu), erom.push_back(1u);                    // a 64-bit address
            if (wraps) erom.push_back(c.wrap | 3u << 6 | 0x5u);
        }
        erom.push_back(0xFu);
    }

    Core* find(uint32_t id) {
        for (Core& c : cores) if (c.id == id) return &c;
        return nullptr;
    }

    bool direct(uint32_t arg, uint32_t* resp) {
        const bool wr = arg >> 31;
        const uint32_t fn = arg >> 28 & 7u, addr = arg >> 9 & 0x1FFFFu;
        const uint8_t val = uint8_t(arg);
        uint8_t out = val;
        if (fn == 0u && wr && addr == 6u && (val & 8u)) {
            power_on();
            *resp = 0x1000u;
            return true;
        }
        if (!selected) return false;
        if (fn == 0u) {
            static constexpr uint8_t cis[] = {0x21, 2, 0x0C, 0, 0x00, 0x20, 4, 0xD0, 0x02, 0x30, 0x43, 0xFF};
            if (addr >= 0x1000u) out = addr - 0x1000u < sizeof(cis) ? cis[addr - 0x1000u] : 0xFFu;
            else if (addr >= 0x100u) {
                const uint32_t f = addr >> 8, r = addr & 0xFFu;
                if (wr && r == 0x10u) block[f] = (block[f] & 0xFF00u) | val;
                if (wr && r == 0x11u) block[f] = (block[f] & 0xFFu) | uint32_t(val) << 8;
                if (r != 0x10u && r != 0x11u) errors.push_back("FBR register");
            } else if (addr == 3u) out = uint8_t((cccr[2] & 2u) | (running ? cccr[2] & 4u : 0u));
            else if (addr == 5u) out = interrupt() ? 2u : 0u;
            else if (wr) cccr[addr] = val;
            else out = cccr[addr];
        } else if (fn == 1u) {
            out = function1(addr, wr, val);
        } else errors.push_back("CMD52 to function 2");
        *resp = 0x1000u | out;
        return true;
    }

    uint8_t function1(uint32_t addr, bool wr, uint8_t val) {
        switch (addr) {
        case 0x1000A: if (wr) window = (window & 0xFFFF0000u) | uint32_t(val & 0x80u) << 8; return uint8_t(window >> 8);
        case 0x1000B: if (wr) window = (window & 0xFF00FFFFu) | uint32_t(val) << 16; return uint8_t(window >> 16);
        case 0x1000C: if (wr) window = (window & 0x00FFFFFFu) | uint32_t(val) << 24; return uint8_t(window >> 24);
        case 0x1000D:
            if (wr && (val & 1u)) current.clear();
            if (wr && (val & 2u)) partial.clear();
            return 0;
        case 0x1000E:
            if (wr) {
                if (((val & 0x12u) && !(chip_clk & 0x12u)) || !(chip_clk & 0x1Bu)) clk_polls = 0; // a clock that was off
                chip_clk = val & 0x3Fu;
            } else if (clk_polls < 3u) ++clk_polls;
            return uint8_t(chip_clk | clock_bits());
        default: {
            uint8_t& r = regs1[addr];
            if (wr) r = val;
            return r;
        }
        }
    }
    std::map<uint32_t, uint8_t> regs1;

    // The clocks come a few polls after the request.
    uint8_t clock_bits() const {
        if (clk_polls < 3u) return 0;
        return uint8_t((chip_clk & 0x1Bu ? 0x40u : 0u) | (chip_clk & 0x12u ? 0x80u : 0u));
    }

    void need_frames() {
        if (!running || !(cccr[2] & 4u)) errors.push_back("function 2 is not on");
        if (window != kCc) errors.push_back("window of the frames");
        if (cm3 && !(clock_bits() & 0x80u)) errors.push_back("frames without the HT clock");
    }

    void ram_write(uint32_t off, const Bytes& data) {
        const Core* cpu = find(cm3 ? 0x82A : 0x83E);
        const bool halted = cm3 ? cpu->in_reset && !find(0x80E)->in_reset : (cpu->ioctl & 0x20u) != 0;
        if (!running && !(off == 0u && !cm3)) {
            if (!halted) errors.push_back("the processor runs during the download");
            if (!(clock_bits() & 0xC0u)) errors.push_back("download without a clock");
        }
        if (off + data.size() > ram.size()) return errors.push_back("write beyond the memory");
        std::memcpy(ram.data() + off, data.data(), data.size());
    }

    void maybe_start() {
        const Core* cpu = find(cm3 ? 0x82A : 0x83E);
        if (running || cpu->in_reset || !(cpu->ioctl & 1u) || (cpu->ioctl & 0x22u)) return;
        if (ram.size() < firmware.size() || std::memcmp(ram.data(), firmware.data(), firmware.size()) != 0) return errors.push_back("other firmware in the memory");
        if (!nvram.empty() && std::memcmp(ram.data() + ram.size() - nvram.size(), nvram.data(), nvram.size()) != 0) errors.push_back("other NVRAM in the memory");
        if (id == 43430u && bank3_remap) errors.push_back("remap of bank 3");
        if (!cm3 && start_vector != abi::rd_le32(firmware.data())) errors.push_back("start vector");
        running = true;
        ++starts;
        mail = 8u | 4u << 16;
        raise(1u << 7);
    }
    uint32_t start_vector = 0;
    bool bank3_remap = true;

    uint32_t bp_read(uint32_t a) {
        if (a - ram_base < ram.size() && !(a & 3u)) return abi::rd_le32(ram.data() + (a - ram_base));
        if (a - kErom < erom.size() * 4u) return erom[(a - kErom) / 4u];
        if (a == kCc) return id == 43430u ? 0x10010000u | id : cm3 ? 0x10044330u : 0x10064345u;
        if (a == kCc + 0xFCu) return kErom;
        if (a == kSdio + 0x20u) return need_clock(), int_status;
        if (a == kSdio + 0x4Cu) return mail;
        if (a == 0x18003000u) return uint32_t(ram.size() / 32768u) << 4; // SOCRAM: banks
        if (a == 0x18003040u) return bank < ram.size() / 32768u ? 3u : 0u; // of 32 KiB
        for (const Core& c : cores) {
            if (c.wrap && a == c.wrap + 0x800u) return c.in_reset ? 1u : 0u;
            if (c.wrap && a == c.wrap + 0x408u) return c.ioctl;
        }
        return plain[a];
    }
    std::map<uint32_t, uint32_t> plain;

    void need_clock() {
        if (cm3 && running && !(clock_bits() & 0x80u)) errors.push_back("backplane without the HT clock");
    }

    void bp_write(uint32_t a, uint32_t v) {
        if (a == 0u && !cm3) { start_vector = v; return; }
        if (a == kSdio + 0x20u) { need_clock(); int_status &= ~v; return; }
        if (a == kSdio + 0x24u) { int_mask = v; return; }
        if (a == kSdio + 0x40u) {
            if (v & 1u) { // the frame comes again
                ++naks;
                mail = 1u;
                raise(1u << 7);
            }
            return;
        }
        if (a == kSdio + 0x48u) { if (v != 4u << 16) errors.push_back("protocol version"); return; }
        if (a == 0x18003010u) { bank = v; return; }
        if (a == 0x18003044u) { if (bank == 3u && !v) bank3_remap = false; return; }
        for (Core& c : cores) {
            if (!c.wrap) continue;
            if (a == c.wrap + 0x408u) { c.ioctl = v; return maybe_start(); }
            if (a == c.wrap + 0x800u) { c.in_reset = v & 1u; return maybe_start(); }
        }
        plain[a] = v;
    }

    // --- frames from the host ---

    void frame_in(const Bytes& f) {
        const uint32_t len = abi::rd_le16(f.data());
        if (len < 12u || uint16_t(len ^ abi::rd_le16(f.data() + 2)) != 0xFFFFu || f[7] < 12u || f[7] > len) return errors.push_back("frame header");
        if (f[4] != expect_seq) errors.push_back("sequence number");
        const uint8_t open = uint8_t(granted - f[4]);
        if (open == 0u || open > 0x40u) errors.push_back("no credit for this frame");
        if (open > max_open_credits) max_open_credits = open;
        expect_seq = uint8_t(f[4] + 1u);
        const Bytes body(f.begin() + f[7], f.begin() + len);
        const uint8_t channel = f[5] & 15u;
        if (channel == 0u) request(body);
        else if (channel == 2u) data_in(body);
        else errors.push_back("channel");
        if (grant && running && granted == expect_seq) send(2, {}); // carries only new credits
    }

    void data_in(const Bytes& b) {
        if (b.size() < 18u || b[0] != 0x20u) return errors.push_back("data header");
        const Bytes eth(b.begin() + 4 + b[3] * 4, b.end());
        if (held_priorities && !b[1] && (held_priorities & 4u)) errors.push_back("frame of a held priority");
        if (abi::rd_be16(eth.data() + 12) == 0x888Eu) eapol_in(eth);
        else at_ap.push_back(eth);
    }

    void eapol_in(const Bytes& eth) {
        const uint8_t* e = eth.data() + 14;
        const uint32_t len = 4u + abi::rd_be16(e + 2);
        const uint16_t info = abi::rd_be16(e + 5);
        if (std::memcmp(eth.data(), ap, 6) != 0 || std::memcmp(eth.data() + 6, mac, 6) != 0) errors.push_back("addresses of the handshake");
        const uint16_t data_len = abi::rd_be16(e + 4 + 93);
        const bool second = (info & 8u) && data_len;
        if (second) {
            uint8_t pmk[32];
            crypto::pbkdf2<crypto::Sha1>(pmk, 32, pass.data(), pass.size(), reinterpret_cast<const uint8_t*>(ssid.data()), ssid.size(), 4096);
            std::memcpy(snonce, e + 4 + 13, 32);
            net::wifi::wpa_derive_ptk(pmk, ap, mac, anonce, snonce, ptk, 48);
        }
        Bytes copy(e, e + len);
        std::memset(copy.data() + 4 + 77, 0, 16);
        uint8_t sum[20];
        crypto::hmac<crypto::Sha1>(sum, ptk, 16, copy.data(), len);
        if (std::memcmp(sum, e + 4 + 77, 16) != 0) return second ? message3() : errors.push_back("MIC of the station"); // another key
        if (second) {
            if (vars["wpaie"] != Bytes(e + 4 + 95, e + 4 + 95 + data_len)) errors.push_back("RSN elements differ");
            if (hold_message4) hold_answer();
            message3();
        } else if (info & 8u) m4_seen = true;
        else group_answers++;
    }

public:
    uint32_t group_answers = 0;
    std::vector<uint8_t> last_scan;

private:
    void answer(const Bytes& head, uint32_t status, const Bytes& data) {
        Bytes r(head.begin(), head.begin() + 16);
        abi::wr_le32(r.data() + 8, abi::rd_le32(head.data() + 8) | (status ? 1u : 0u));
        abi::wr_le32(r.data() + 12, status);
        append(r, data.data(), data.size());
        send(0, r);
    }

    static constexpr uint32_t kUnsupported = 0xFFFFFFE9u;

    void request(const Bytes& b) {
        if (b.size() < 16u) return errors.push_back("short request");
        ++commands_seen;
        const uint32_t cmd = abi::rd_le32(b.data()), flags = abi::rd_le32(b.data() + 8);
        const Bytes data(b.begin() + 16, b.end());
        if (abi::rd_le32(b.data() + 4) != data.size()) errors.push_back("length of a request");
        if (cmd == 262u) {
            const std::string name(reinterpret_cast<const char*>(data.data()));
            Bytes out(data.size());
            if (name == "cur_etheraddr") std::memcpy(out.data(), mac, 6);
            else if (name == "ver") std::snprintf(reinterpret_cast<char*>(out.data()), out.size(), "wl0: model version 5.90\n");
            else if (name != "event_msgs") return answer(b, kUnsupported, {});
            return answer(b, 0, out);
        }
        if (cmd == 263u) {
            const std::string name(reinterpret_cast<const char*>(data.data()));
            return set_var(b, name, Bytes(data.begin() + long(name.size()) + 1, data.end()));
        }
        if (cmd == 1u) return answer(b, 0, {uint8_t(cm3 ? 1 : 2), 0, 0, 0});
        if (cmd == 127u) return answer(b, 0, {0xC4, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0, 0, 0, 0, 0});
        if (cmd == 12u) return answer(b, 0, {130, 0, 0, 0});
        if (!(flags & 2u)) return answer(b, kUnsupported, {});
        commands[cmd] = data;
        answer(b, 0, {});
        if (cmd == 26u) join();
        if (cmd == 52u && associated) {
            associated = false;
            send_event(16, 0, 0);
        }
    }

    void set_var(const Bytes& head, const std::string& name, const Bytes& val) {
        if (name == "join" && deny_join) return answer(head, kUnsupported, {});
        vars[name] = val;
        if (name == "cur_etheraddr") std::memcpy(mac, val.data(), 6);
        if (name == "wsec_key") {
            if (!m4_seen) errors.push_back("key before message 4");
            keys.push_back(val);
        }
        answer(head, 0, {});
        if (name == "join") join();
        if (name == "escan") scan(val);
    }

    Bytes network(const uint8_t* bssid, const std::string& name, bool rsn, int16_t rssi, uint16_t spec) {
        Bytes ies = {0, uint8_t(name.size())};
        append(ies, name.data(), name.size());
        if (rsn) {
            const uint8_t e[] = {48, 20, 1, 0, 0, 0x0F, 0xAC, 4, 1, 0, 0, 0x0F, 0xAC, 4, 1, 0, 0, 0x0F, 0xAC, 2, 0, 0};
            append(ies, e, sizeof(e));
        }
        Bytes n(128);
        abi::wr_le32(n.data(), 109);
        std::memcpy(n.data() + 8, bssid, 6);
        abi::wr_le16(n.data() + 14, 100);
        abi::wr_le16(n.data() + 16, rsn ? 0x11 : 0x01);
        abi::wr_le16(n.data() + 72, spec);
        abi::wr_le16(n.data() + 78, uint16_t(rssi));
        abi::wr_le16(n.data() + 116, 128);
        abi::wr_le32(n.data() + 120, uint32_t(ies.size()));
        append(n, ies.data(), ies.size());
        n.resize((n.size() + 3u) & ~3u);
        abi::wr_le32(n.data() + 4, uint32_t(n.size()));
        return n;
    }

    void scan(const Bytes& req) {
        last_scan = req;
        const auto result = [&](const std::vector<Bytes>& nets) {
            Bytes r;
            uint32_t size = 12;
            for (const Bytes& n : nets) size += uint32_t(n.size());
            put32(r, size), put32(r, 109), put16(r, abi::rd_le16(req.data() + 6)), put16(r, uint32_t(nets.size()));
            for (const Bytes& n : nets) append(r, n.data(), n.size());
            return r;
        };
        // 40 MHz on 5 GHz: the control channel is the lower one
        const uint16_t wide = cm3 ? 0x1000u | 0x0C00u | 0x0100u | 38u : 0xC000u | 0x1800u | 38u;
        send_event(69, 8, 0, result({network(ap, ssid, true, -60, beacon_spec), network(other_ap, "open", false, -48, wide)}));
        send_event(69, 0, 0, result({}));
    }

    void join() {
        ++joins;
        m4_seen = false;
        associated = true;
        send_event(16, 0, 1);
        if (abi::rd_le32(vars["wpa_auth"].data())) message1(); // before the end of the association is told
        send_event(0, 0);
    }
};
