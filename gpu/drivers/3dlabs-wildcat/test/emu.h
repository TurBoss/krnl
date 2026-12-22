// Model of the 3Dlabs Wildcat II for host tests: BAR1 registers with the answers of the bring-up, the unit select
// rule, the FIFO with its free count and read-back, the rasteriser packets of the 2D code (fills, copies, mono
// expansion, reads, select plane fills, the frame buffer clear), cursor, LUT and the frame buffer windows of the
// aperture. Packet meanings follow docs/wildcat2 of mesa-remeber (WCGDD-NOTES, GL3D-NOTES, ICD-NOTES). What the notes
// do not cover, the model refuses.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/test/ddc_eeprom.h"

#include <cstdint>
#include <algorithm>
#include <cstdio>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace emu {

struct Wildcat {
    std::function<void(const std::string&)> error;
    std::vector<uint8_t>* aperture = nullptr; // BAR0
    uint64_t bus = 0x08000000;                // bus address of BAR0
    std::map<uint32_t, uint32_t> reg;         // BAR1 by offset; per unit registers in unit_reg
    std::map<uint32_t, uint32_t> unit_reg[8];
    uint8_t cfg[0x50] = {};
    bool running = true; // firmware brought the board up
    DdcSlave* ddc = nullptr; // the monitor on head 0: 0x31b0 SDA out bit 0, SCL out bit 1, SDA in bit 2

    // FIFO
    std::vector<uint32_t> pending;  // words of the packet being collected
    std::deque<uint32_t> readback;
    uint32_t readback_bytes = 0;    // armed by 0x3018
    uint32_t free_seen = 0, written = 0;
    uint32_t ucode_words = 0, ga_writes = 0;
    bool ga_init = false, sincos = false;
    uint32_t block_left = 0;        // words left in the current 0040nnnn block
    bool in_block = false;          // the packet being collected came in a block
    uint32_t data_left = 0;         // words of mono data still expected
    std::vector<uint32_t> mono_bits;
    uint32_t mono_op = 0, mono_yx = 0, mono_wh = 0;
    uint32_t units = 0xff01ff;      // 0x54 immediate
    uint32_t g1[32] = {}, g3[32] = {}, g4[32] = {};
    std::vector<uint8_t> select;    // control plane bit 0 per pixel of the window: screen shown there
    int displayed = 0;              // the screen all pixels show, -1 mixed
    uint32_t settle_due = 0;        // settle writes owed after a change of the unit byte
    uint32_t fills = 0, copies = 0, monos = 0, reads = 0, selects = 0, clears = 0;

    // cursor and LUT
    uint32_t cursor_words[64] = {};
    uint32_t cursor_index = 0, cursor_loads = 0, cursor_mode = 0, cursor_pos = 0x80000000;
    uint32_t lut[256] = {}, lut_index = 0;

    void fail(const std::string& s) {
        if (error) error(s);
    }
    uint32_t sel() const { return reg.count(0x8040) ? reg.at(0x8040) : 0x010f01ff; }
    // 0x8040: bits 0..7 the units a write reaches, bits 8..15 the unit a read answers from
    uint32_t unit_mask() const { return sel() & 0xff; }
    uint32_t read_unit() const { return static_cast<uint32_t>(__builtin_ctz((sel() >> 8 & 0xff) | 0x100)); }

    // per unit display registers of unit 0
    uint32_t u0(uint32_t off) const {
        auto it = unit_reg[0].find(off);
        return it == unit_reg[0].end() ? 0 : it->second;
    }
    uint32_t width() const { return (u0(0x806c) & 0xffff) + 1; }
    uint32_t height() const { return u0(0x806c) >> 16; }
    uint32_t pitch() const { return 1u << (u0(0x8074) >> 16 & 0x1f); }
    uint64_t screen_base(uint32_t s) const { return (s ? u0(0x807c) : u0(0x8078)) - (bus & 0x1fffffff); }
    uint32_t* px(uint32_t s, uint32_t x, uint32_t y) {
        const uint64_t at = screen_base(s) + (uint64_t{y} * pitch() + x) * 4;
        if (!aperture || at + 4 > aperture->size()) return fail("pixel outside the aperture"), nullptr;
        return reinterpret_cast<uint32_t*>(aperture->data() + at);
    }

    uint32_t read(uint32_t off) {
        if (settle_due && off != 0x80cc) fail("register read before the ten settle writes after a unit change");
        if (off == 0x4010) fail("32 bit read of 0x4010: bus error while the GA works");
        if (off >= 0x8000 && off < 0x8400 && !running) fail("display register read before the board runs");
        switch (off) {
            case 0x3014: {
                free_seen = 0x100, written = 0;
                const uint32_t words = static_cast<uint32_t>(readback.size()) < 0xffff ? static_cast<uint32_t>(readback.size()) : 0xffff;
                return 0x100 | 0x8000 | words << 16;
            }
            case 0x1000:
                if (readback.empty()) return fail("FIFO read without data"), 0;
                {
                    const uint32_t v = readback.front();
                    readback.pop_front();
                    return v;
                }
            case 0x3008: return reg[off] | 0x2000000;
            case 0x3190: return reg[off] & ~3u;
            case 0x8044: return reg[off] | 4;
            case 0x31b0: return (reg[off] & ~4u) | (!ddc || ddc->line_sda() ? 4u : 0u);
        }
        if (off >= 0x8000 && off < 0x8400 && off != 0x8040) {
            const uint32_t u = read_unit();
            if (u > 7) return fail("display register read without a unit"), 0;
            return unit_reg[u].count(off) ? unit_reg[u][off] : 0;
        }
        if (off >= 0x32a0 && off < 0x32f0) return cfg[off - 0x32a0] | cfg[off - 0x32a0 + 1] << 8 | cfg[off - 0x32a0 + 2] << 16 | uint32_t{cfg[off - 0x32a0 + 3]} << 24;
        return reg.count(off) ? reg[off] : 0;
    }
    uint8_t read8(uint32_t off) {
        if (off == 0x4010) return 4;
        if (off >= 0x32a0 && off < 0x32f0) return cfg[off - 0x32a0];
        return static_cast<uint8_t>(read(off & ~3u) >> 8 * (off & 3));
    }

    void write(uint32_t off, uint32_t v) {
        if (off == 0x80cc) {
            if (settle_due) --settle_due;
            return;
        }
        if (settle_due) fail("register write before the ten settle writes after a unit change");
        if (off >= 0x1000 && off < 0x1400) return fifo(v);
        if (off == 0x8040) {
            if ((sel() ^ v) & 0xff00) settle_due = 10;
            reg[off] = v;
            return;
        }
        if (off == 0x31b0 && ddc) ddc->update(v & 2, v & 1);
        if (off == 0x3018) {
            readback_bytes = v;
            return;
        }
        if (off == 0x80b0 && unit_mask() != 1) fail("cursor position written to more than head 0");
        if (off == 0x80ac) cursor_mode = v, cursor_index = 0;
        if (off == 0x80b4) {
            if (cursor_index >= 64) return fail("more than 64 cursor rows");
            cursor_words[cursor_index++] = v;
            cursor_loads += cursor_index == 64;
        }
        if (off == 0x80b0) cursor_pos = v;
        if (off == 0x80bc) lut_index = v & 0x1ff;
        if (off == 0x80c0) {
            if (lut_index < 256) lut[lut_index] = v;
            ++lut_index;
        }
        if (off >= 0x8000 && off < 0x8400) {
            const uint32_t m = unit_mask();
            for (uint32_t u = 0; u < 8; ++u)
                if (m >> u & 1) unit_reg[u][off] = v;
            if (off == 0x806c && (m & 1) && width() <= 4096 && height() <= 4096) select.assign(size_t{width()} * height(), 0);
            return;
        }
        reg[off] = v;
    }

    // 32 AND and 32 XOR rows, MSB first after the byte swap the XVR-500 shows
    int cursor_pixel(uint32_t x, uint32_t y) const { // 0 transparent, 1 black, 2 white, 3 inverted
        const uint32_t a = __builtin_bswap32(cursor_words[y]) >> (31 - x) & 1, b = __builtin_bswap32(cursor_words[32 + y]) >> (31 - x) & 1;
        return a ? (b ? 3 : 0) : (b ? 2 : 1);
    }

    // --- FIFO ---

    void fifo(uint32_t w) {
        if (++written > free_seen) fail("FIFO written beyond the free count");
        if (data_left) {
            if (!block_left && (w >> 16) == 0x0040) {
                block_left = w & 0xffff;
                return;
            }
            if (!block_left) return fail("mono data outside a block");
            --block_left;
            mono_bits.push_back(w);
            if (!--data_left) mono_draw();
            return;
        }
        if (pending.empty() && !block_left && (w >> 16) == 0x0040) {
            block_left = w & 0xffff;
            return;
        }
        if (pending.empty()) in_block = block_left != 0;
        if (block_left) --block_left;
        pending.push_back(w);
        const uint32_t need = packet_words(pending, in_block);
        if (need == 0) {
            fail("unknown packet " + hex(pending[0]));
            pending.clear();
            return;
        }
        if (pending.size() < need) {
            if (in_block && !block_left) fail("packet crosses its block " + hex(pending[0]));
            return;
        }
        execute(pending, in_block);
        pending.clear();
    }

    static std::string hex(uint32_t v) {
        char b[16];
        snprintf(b, sizeof(b), "%08x", v);
        return b;
    }
    // words of the packet including its header, 0: unknown; more than collected: wait. Outside a 0040nnnn block come
    // the microcode and the GA register writes, inside the rasteriser packets.
    static uint32_t packet_words(const std::vector<uint32_t>& p, bool in_block) {
        const uint32_t h = p[0], op = h >> 24;
        if (!in_block) {
            if ((h >> 28) == 0xa) return 1 + 8 * (h & 0xfff);
            if (op == 0x10 || op == 0x11) return 1 + (h & 0xfff);
        }
        switch (op) {
            case 0x51: return 1 + (h & 0xffffff);                        // skip
            case 0x52: case 0x53: case 0x54: case 0x5a: case 0x5b: return 1;
            case 0x55: return p.size() < 3 ? 3 : 3 + p[2];
            case 0x56: case 0x59: return 3;
            case 0x58: return 1; // pattern words follow until ffffffff (bring-up only)
            case 0x61: case 0x62: case 0x63: case 0x64: return 1 + __builtin_popcount(h & 0xffffff);
            case 0x11: case 0x13: case 0x31: case 0x32: return 3;
            case 0x33: return 4;
            case 0x41: return 3;
        }
        return 0;
    }

    uint32_t* group(uint32_t op) { return op == 0x61 ? g1 : op == 0x63 ? g3 : op == 0x64 ? g4 : nullptr; }

    // g4[9]: write bits 2 / 3 front / back, read 0x100 / 0x200, bit 24 the displayed screen, bit 7 a pbuffer
    bool target(uint32_t& w, uint32_t& r) {
        const uint32_t v = g4[9], shown = v >> 24 & 1;
        if (!(v & 0x02000000) || (v & 0x80)) return fail("g4[9] " + hex(v) + ": not a screen"), false;
        if (displayed < 0 || shown != static_cast<uint32_t>(displayed)) return fail("g4[9] " + hex(v) + ": bit 24 is not the screen shown"), false;
        if (((v >> 2) & 3) == 0 || ((v >> 2) & 3) == 3) return fail("g4[9] " + hex(v) + ": not one screen to write"), false;
        w = (v & 4) ? shown : shown ^ 1;
        r = (v & 0x200) ? shown ^ 1 : shown;
        return true;
    }
    bool inside(uint32_t yx, uint32_t wh) {
        const uint32_t x = yx & 0xffff, y = yx >> 16, w = wh & 0xffff, h = wh >> 16;
        if (!w || !h || x + w > width() || y + h > height()) return fail("rectangle outside the window"), false;
        return true;
    }
    static uint32_t from_bgr(uint32_t c) { return (c & 0xff) << 16 | (c & 0xff00) | (c >> 16 & 0xff); }

    void execute(const std::vector<uint32_t>& p, bool blk) {
        const uint32_t h = p[0], op = h >> 24;
        if (!blk && (h >> 28) == 0xa) {
            ucode_words = h & 0xfff;
            return;
        }
        if (!blk && (op == 0x10 || op == 0x11)) {
            if (!ucode_words) return fail("GA write before the microcode");
            ga_init |= h == 0x1140001a, sincos |= h == 0x109e8018;
            ++ga_writes;
            return;
        }
        if (op == 0x54) return void(units = h & 0xffffff);
        if (op == 0x51 || op == 0x52 || op == 0x53 || op == 0x5a || op == 0x5b) return;
        if (op >= 0x55 && op <= 0x59) return fail("bring-up packet " + hex(h) + " with the board running");
        if (!ucode_words) return fail("rasteriser packet " + hex(h) + " before the microcode");
        if (uint32_t* g = group(op)) {
            size_t i = 1;
            for (uint32_t b = 0; b < 24; ++b)
                if (h >> b & 1) g[b] = p[i++];
            if (op == 0x63 && (g3[14] >> 16 & 0xff) != 0x33) fail("logic op other than COPY");
            return;
        }
        if (op == 0x62) return fail("texture registers in the 2D model");
        uint32_t w = 0, r = 0;
        switch (h) {
            case 0x11000000:
                if (g4[9] == 0x18 && units == 0xff0101) return frame_clear(p);
                if (!target(w, r) || !inside(p[1], p[2])) return;
                for (uint32_t y = 0; y < p[2] >> 16; ++y)
                    for (uint32_t x = 0; x < (p[2] & 0xffff); ++x)
                        if (uint32_t* q = px(w, (p[1] & 0xffff) + x, (p[1] >> 16) + y)) *q = (*q & ~g3[15]) | (from_bgr(g1[19]) & g3[15]);
                ++fills;
                return;
            case 0x13010000:
            case 0x13010100:
                if (!inside(p[1], p[2])) return;
                for (uint32_t y = 0; y < p[2] >> 16; ++y)
                    for (uint32_t x = 0; x < (p[2] & 0xffff); ++x) select[size_t{(p[1] >> 16) + y} * width() + (p[1] & 0xffff) + x] = h >> 8 & 1;
                displayed = h >> 8 & 1;
                for (uint8_t v : select)
                    if (v != displayed) displayed = -1;
                ++selects;
                return;
            case 0x32000c00:
                if (!target(w, r) || !inside(p[1], p[2])) return;
                mono_op = h, mono_yx = p[1], mono_wh = p[2], mono_bits.clear();
                data_left = ((p[2] & 0xffff) + 7) / 8 * (p[2] >> 16);
                data_left = (data_left + 3) / 4;
                if (block_left) fail("mono data must start a new block");
                return;
            case 0x41001000:
            case 0x41f81000:
                if (units == 0xff00ff) return fail("read under the GL unit select: unit stall, bus error");
                return read_rect(p);
        }
        if ((h & 0xfffffff0) == 0x33f01000) return copy(p);
        fail("packet " + hex(h) + " not in the 2D model");
    }

    // the engine_surface clear block: every frame buffer word 0, all pixels show screen A (inf)
    void frame_clear(const std::vector<uint32_t>& p) {
        if ((p[2] & 0x2000) == 0) fail("frame buffer clear without 0x2000");
        if (aperture) std::fill(aperture->begin(), aperture->end(), 0);
        std::fill(select.begin(), select.end(), 0);
        displayed = 0;
        ++clears;
    }

    void read_rect(const std::vector<uint32_t>& p) {
        uint32_t w = 0, r = 0;
        if (p[0] == 0x41001000) {
            readback.push_back(0);
        } else {
            if (!target(w, r) || !inside(p[1], p[2])) return;
            for (uint32_t y = 0; y < p[2] >> 16; ++y)
                for (uint32_t x = 0; x < (p[2] & 0xffff); ++x)
                    if (uint32_t* q = px(r, (p[1] & 0xffff) + x, (p[1] >> 16) + y)) readback.push_back(*q);
        }
        ++reads;
    }

    // dd 0 forward, 05 right to left, 0a bottom to top; reversed directions name the exclusive end of the destination
    // and the last pixel of the source
    void copy(const std::vector<uint32_t>& p) {
        uint32_t w = 0, r = 0;
        if (!target(w, r)) return;
        const uint32_t dir = p[0] & 0xf, cw = p[2] & 0xffff, ch = p[2] >> 16;
        int64_t dx = p[1] & 0xffff, dy = p[1] >> 16, sx = p[3] & 0xffff, sy = p[3] >> 16;
        if (dir == 0x5) dx -= cw, sx -= cw - 1;
        else if (dir == 0xa) dy -= ch, sy -= ch - 1;
        else if (dir) return fail("copy direction " + hex(dir));
        if (dx < 0 || dy < 0 || sx < 0 || sy < 0) return fail("copy before the origin");
        if (!inside(static_cast<uint32_t>(dy << 16 | dx), p[2]) || !inside(static_cast<uint32_t>(sy << 16 | sx), p[2])) return;
        const bool overlap = w == r && dx < sx + cw && sx < dx + cw && dy < sy + ch && sy < dy + ch;
        if (overlap && dir == 0 && (dy > sy || (dy == sy && dx > sx))) fail("forward copy over its own source");
        if (overlap && dir == 0x5 && dy != sy) fail("right to left copy between different rows");
        // the engine walks in its direction, so a wrong one shows in the pixels
        for (uint32_t i = 0; i < ch; ++i) {
            const uint32_t y = dir == 0xa ? ch - 1 - i : i;
            for (uint32_t k = 0; k < cw; ++k) {
                const uint32_t x = dir == 0x5 ? cw - 1 - k : k;
                uint32_t* s = px(r, static_cast<uint32_t>(sx) + x, static_cast<uint32_t>(sy) + y);
                uint32_t* d = px(w, static_cast<uint32_t>(dx) + x, static_cast<uint32_t>(dy) + y);
                if (s && d) *d = (*d & ~g3[15]) | (*s & g3[15]);
            }
        }
        ++copies;
    }

    // rows of (w + 7) / 8 bytes, packed, as a byte stream in little-endian words; bit 7 the leftmost pixel
    void mono_draw() {
        uint32_t w = 0, r = 0;
        if (!target(w, r)) return;
        const uint32_t x0 = mono_yx & 0xffff, y0 = mono_yx >> 16, mw = mono_wh & 0xffff, mh = mono_wh >> 16, row = (mw + 7) / 8;
        for (uint32_t y = 0; y < mh; ++y)
            for (uint32_t x = 0; x < mw; ++x) {
                const size_t byte = size_t{y} * row + x / 8;
                const bool on = mono_bits[byte / 4] >> (8 * (byte % 4) + 7 - x % 8) & 1;
                if (uint32_t* q = px(w, x0 + x, y0 + y)) *q = from_bgr(on ? g1[19] : g1[20]);
            }
        ++monos;
    }
};

} // namespace emu
