// Model of the 3Dlabs Wildcat II for host tests: BAR1 registers with the answers of the bring-up, the unit select
// rule, the FIFO with its free count and read-back, the rasteriser packets of the 2D code (fills, copies, mono
// expansion, reads, select plane fills, the frame buffer clear), cursor, LUT and the frame buffer windows of the
// aperture; for 3D the GA stream of clip-space triangles, the rasteriser state of the ICD's images, clears and texture
// memory with uploads, reads and the texture unit. Packet meanings follow docs/wildcat2 of mesa-remeber (WCGDD-NOTES,
// GL3D-NOTES, ICD-NOTES, GASTATE-NOTES, TEXTURE-NOTES). What the notes do not cover, the model refuses.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/test/ddc_eeprom.h"

#include <cstdint>
#include <algorithm>
#include <cmath>
#include <cstring>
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
    uint32_t g1[32] = {}, g2[32] = {}, g3[32] = {}, g4[32] = {};
    std::vector<uint8_t> select;    // control plane bit 0 per pixel of the window: screen shown there
    int displayed = 0;              // the screen all pixels show, -1 mixed
    uint32_t settle_due = 0;        // settle writes owed after a change of the unit byte
    uint32_t fills = 0, copies = 0, monos = 0, reads = 0, selects = 0, clears = 0;

    // 3D: texture memory in words (bank 1 from the middle), the GA's parameters by address, the current attributes
    std::vector<uint32_t> texmem;
    std::vector<uint32_t> ga_ctx;
    std::map<uint32_t, std::vector<uint32_t>> ga;
    struct Vtx {
        float p[4];
        uint32_t abgr;
        float tc[4];
    };
    std::vector<Vtx> prim;
    bool in_prim = false;
    uint32_t color = 0xffffffff;
    float tc[4] = {0, 0, 0, 1};
    uint64_t triangles = 0, uploads = 0, tex_reads = 0, binds = 0, pixels = 0;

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

    std::vector<uint32_t>* fifo_log = nullptr; // every FIFO word, when set

    void fifo(uint32_t w) {
        if (fifo_log) fifo_log->push_back(w);
        if (++written > free_seen) fail("FIFO written beyond the free count");
        if (data_left) {
            if (!block_left && (w & 0xffc00000) == 0x00400000) {
                block_left = w & 0x3fffff;
                return;
            }
            if (!block_left) return fail("mono data outside a block");
            --block_left;
            mono_bits.push_back(w);
            if (!--data_left) mono_draw();
            return;
        }
        if (pending.empty() && !block_left && (w & 0xffc00000) == 0x00400000) {
            block_left = w & 0x3fffff;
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
    // the microcode and the GA stream, inside the rasteriser packets.
    static uint32_t packet_words(const std::vector<uint32_t>& p, bool in_block) {
        const uint32_t h = p[0], op = h >> 24;
        if (!in_block) {
            if ((h >> 28) == 0xa) return 1 + 8 * (h & 0xfff);
            if (op == 0x10 || op == 0x11) return 1 + (h & 0xfff);
            if (op == 0x1c || op == 0x1d || op == 0x30) return 1 + (h & 0xff);
            if (h == 0x48000000) return 1 + 203;          // GA context
            if (op == 0x74) return 1 + 4 * (h & 0x1ff);   // vertices
            if (op == 0x62 || h == 0x61c00000) return 1;  // begin, end
            if (h == 0x51000000) return 2;                // after the state image
            return 0;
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
            case 0x42: return 4;
            case 0x36: return p.size() < 4 ? 4 : 4 + (p[1] >> 16) * (p[2] >> 16) * (p[3] >> 16);
            case 0x67: return 33;
        }
        return 0;
    }

    uint32_t* group(uint32_t op) { return op == 0x61 ? g1 : op == 0x62 ? g2 : op == 0x63 ? g3 : op == 0x64 ? g4 : nullptr; }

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
    static uint32_t from_abgr(uint32_t c) { return from_bgr(c) | (c & 0xff000000); }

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
            ga[h >> 8 & 0xfff].assign(p.begin() + 1, p.end());
            return;
        }
        if (!blk) return ga_packet(p);
        if (op == 0x54) return void(units = h & 0xffffff);
        if (op == 0x51 || op == 0x52 || op == 0x53 || op == 0x5a || op == 0x5b) return;
        if (op >= 0x55 && op <= 0x59) return fail("bring-up packet " + hex(h) + " with the board running");
        if (!ucode_words) return fail("rasteriser packet " + hex(h) + " before the microcode");
        if (uint32_t* g = group(op)) {
            size_t i = 1;
            for (uint32_t b = 0; b < 24; ++b)
                if (h >> b & 1) g[b] = p[i++];
            if (op == 0x63 && (g3[14] >> 16 & 0xff) % 0x11) fail("logic op " + hex(g3[14]));
            binds += op == 0x62 && (h & 0x7ffff8);
            return;
        }
        if (op == 0x67) return void(std::copy(p.begin() + 1, p.end(), stipple));
        if (op == 0x36) return upload(p);
        if (op == 0x42) {
            if (units == 0xff00ff) return fail("texture read under the GL unit select: unit stall, bus error");
            return tex_read(p);
        }
        uint32_t w = 0, r = 0;
        switch (h) {
            case 0x11000000:
                if (g4[9] == 0x18 && units == 0xff0101) return frame_clear(p);
                if (g4[1]) return fail("fill with the GL origin of g4[0]");
                if (!target(w, r) || !inside(p[1], p[2])) return;
                for (uint32_t y = 0; y < p[2] >> 16; ++y)
                    for (uint32_t x = 0; x < (p[2] & 0xffff); ++x) {
                        const uint32_t sx = (p[1] & 0xffff) + x, sy = (p[1] >> 16) + y;
                        const uint32_t m = from_abgr(g3[15]);
                        if (uint32_t* q = px(w, sx, sy)) *q = (*q & ~m) | (from_abgr(g1[19]) & m);
                        // the GL clear: depth under the write enable of g3[7], stencil under the mask of g3[9]
                        const uint32_t sm = g3[9] >> 8 & 0xff;
                        if (!(g3[7] >> 31) && !sm) continue;
                        if (uint32_t* z = zpx(sx, sy)) {
                            if (g3[7] >> 31) *z = (*z & 0xff) | (g1[12] & 0xffffff00);
                            *z = (*z & ~sm) | (g3[9] & sm);
                        }
                    }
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

    // --- 3D ---

    uint32_t stipple[32] = {};

    // the depth window: as far behind screen B as B is behind A
    uint32_t* zpx(uint32_t x, uint32_t y) {
        const uint64_t a = screen_base(0), b = screen_base(1), at = b + (b - a) + (uint64_t{y} * pitch() + x) * 4;
        if (!aperture || b <= a || at + 4 > aperture->size()) return fail("depth outside the aperture"), nullptr;
        return reinterpret_cast<uint32_t*>(aperture->data() + at);
    }

    // texture word of a level at a word address (bank in bit 31): 2 KiB pages of 16x32 tiles, 1D 512 texels
    int64_t tex_word(uint32_t addr, bool one_d, uint32_t lw, uint32_t lh, uint32_t x, uint32_t y) {
        const uint64_t bank = texmem.size() / 2, pages = one_d ? (lw + 511) / 512 : uint64_t{(lw + 15) / 16} * ((lh + 31) / 32);
        const uint64_t base = (addr & 0x7fffffff) + (addr >> 31) * bank;
        if ((addr & 0x7fffffff) + pages * 512 > bank) return fail("texture level beyond its bank " + hex(addr)), -1;
        const uint64_t page = one_d ? x / 512 : uint64_t{y / 32} * ((lw + 15) / 16) + x / 16, word = one_d ? x % 512 : (y % 32) * 16 + x % 16;
        return static_cast<int64_t>(base + page * 512 + word);
    }
    // layout words of a level: g2[0] with the log2 sizes and the stored format, g2[23] its dimensions
    bool level_layout(uint32_t g2_0, uint32_t dims, uint32_t w, uint32_t h, uint32_t d, bool& one_d) {
        one_d = !(dims & 0x1000);
        if (g2_0 >> 28) return fail("stored format " + hex(g2_0 >> 28) + " not modelled"), false;
        if (dims & 0x2000) return fail("3D textures not modelled"), false;
        if (w != 1u << (g2_0 & 15) || h != (one_d ? 1u : 1u << (g2_0 >> 4 & 15)) || d != 1) return fail("partial level " + hex(g2_0)), false;
        return true;
    }
    // the display driver's upload: RGBA8 words of a whole level to g2[3]
    void upload(const std::vector<uint32_t>& p) {
        bool one_d = false;
        const uint32_t w = p[1] >> 16, h = p[2] >> 16;
        if ((p[0] & 0xffffff) != 0xf08000) return fail("texture source " + hex(p[0]));
        if (g1[0] || !level_layout(g2[0], g2[23], w, h, p[3] >> 16, one_d)) return;
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                const int64_t at = tex_word(g2[3], one_d, w, h, x, y);
                if (at < 0) return;
                texmem[static_cast<size_t>(at)] = p[4 + size_t{y} * w + x];
            }
        ++uploads;
    }
    void tex_read(const std::vector<uint32_t>& p) {
        bool one_d = false;
        const uint32_t w = p[1] >> 16, h = p[2] >> 16;
        if ((p[0] & 0xffffff) != 0xf08000) return fail("texture destination " + hex(p[0]));
        if (!level_layout(g2[0], g2[23], w, h, p[3] >> 16, one_d)) return;
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                const int64_t at = tex_word(g2[3], one_d, w, h, x, y);
                readback.push_back(at < 0 ? 0 : texmem[static_cast<size_t>(at)]);
            }
        ++tex_reads;
    }

    static float fl(uint32_t v) {
        float f;
        memcpy(&f, &v, 4);
        return f;
    }
    bool identity(uint32_t addr) {
        static const uint32_t kId[16] = {0x3f800000, 0, 0, 0, 0, 0x3f800000, 0, 0, 0, 0, 0x3f800000, 0, 0, 0, 0, 0x3f800000};
        return ga.count(addr) && ga[addr].size() == 16 && std::equal(kId, kId + 16, ga[addr].begin());
    }

    // GA stream: context, parameters, attributes, begin, vertices, end
    void ga_packet(const std::vector<uint32_t>& p) {
        const uint32_t h = p[0], op = h >> 24;
        if (!ucode_words) return fail("GA packet " + hex(h) + " before the microcode");
        if (h == 0x48000000) return void(ga_ctx.assign(p.begin() + 1, p.end()));
        if (h == 0x51000000) return;
        if (op == 0x1c || op == 0x1d) return void(ga[h >> 8 & 0xfff].assign(p.begin() + 1, p.end()));
        if (op == 0x30) {
            if (h == 0x30004801) return void(color = p[1]);
            if (h == 0x30002002 || h == 0x30002004) {
                tc[0] = fl(p[1]), tc[1] = fl(p[2]), tc[2] = h & 4 ? fl(p[3]) : 0, tc[3] = h & 4 ? fl(p[4]) : 1;
                return;
            }
            return fail("GA attribute " + hex(h));
        }
        if (op == 0x62) {
            if (h != 0x6201433a) return fail("begin " + hex(h) + ": only triangles are modelled");
            if (in_prim) return fail("begin inside a primitive");
            if (ga_ctx.size() != 203) return fail("begin without the GA context");
            in_prim = true, prim.clear();
            return;
        }
        if (h == 0x61c00000) {
            if (!in_prim) return fail("end outside a primitive");
            if (prim.size() % 3) fail("end after a partial triangle");
            in_prim = false;
            return;
        }
        if (op == 0x74) {
            if ((h & ~0x1ffu) != 0x74000600 || !(h & 0x1ff)) return fail("vertex header " + hex(h));
            if (!in_prim) return fail("vertices outside a primitive");
            for (uint32_t i = 0; i < (h & 0x1ff); ++i) {
                Vtx v;
                for (int k = 0; k < 4; ++k) v.p[k] = fl(p[1 + 4 * i + k]), v.tc[k] = tc[k];
                v.abgr = color;
                prim.push_back(v);
                if (prim.size() % 3 == 0) triangle(&prim[prim.size() - 3]);
            }
            return;
        }
        fail("GA packet " + hex(h));
    }

    struct C4 {
        float c[4]; // r, g, b, a in 0..1
    };
    static C4 abgr_c(uint32_t v) { return {{(v & 255) / 255.0f, (v >> 8 & 255) / 255.0f, (v >> 16 & 255) / 255.0f, (v >> 24) / 255.0f}}; }
    static uint32_t q8(float v) { return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); }

    // a texel of level k with the wrap modes; outside: the border colour
    C4 texel(int k, int x, int y, bool one_d, uint32_t lw, uint32_t lh) {
        auto wrap = [&](int i, uint32_t n, uint32_t mode, bool& border) {
            if (mode == 0) return ((i % static_cast<int>(n)) + static_cast<int>(n)) % static_cast<int>(n);
            if (mode == 2) return std::clamp(i, 0, static_cast<int>(n) - 1);
            border |= i < 0 || i >= static_cast<int>(n);
            return i;
        };
        bool border = false;
        x = wrap(x, lw, g2[0] >> 16 & 7, border), y = one_d ? 0 : wrap(y, lh, g2[0] >> 19 & 7, border);
        if (border) return abgr_c(g2[1]);
        const int64_t at = tex_word(g2[3 + k], one_d, lw, lh, static_cast<uint32_t>(x), static_cast<uint32_t>(y));
        return at < 0 ? C4{} : abgr_c(texmem[static_cast<size_t>(at)]);
    }
    C4 sample_level(int k, float s, float t, bool linear, bool one_d) {
        const uint32_t W = 1u << (g2[0] & 15), H = one_d ? 1u : 1u << (g2[0] >> 4 & 15);
        const uint32_t lw = std::max(W >> k, 1u), lh = std::max(H >> k, 1u);
        // GL_CLAMP: the coordinate ends at 0 and 1
        if ((g2[0] >> 16 & 7) == 1) s = std::clamp(s, 0.0f, 1.0f);
        if ((g2[0] >> 19 & 7) == 1) t = std::clamp(t, 0.0f, 1.0f);
        const float u = s * lw, v = one_d ? 0.5f : t * lh;
        if (!linear) { // GL_CLAMP: the nearest texel of 1.0 is the last
            const int i = static_cast<int>(std::floor(u)), j = static_cast<int>(std::floor(v));
            const bool cs = (g2[0] >> 16 & 7) == 1, ct = (g2[0] >> 19 & 7) == 1;
            return texel(k, cs ? std::min(i, static_cast<int>(lw) - 1) : i, ct ? std::min(j, static_cast<int>(lh) - 1) : j, one_d, lw, lh);
        }
        const float a = u - 0.5f, b = v - 0.5f;
        const int i0 = static_cast<int>(std::floor(a)), j0 = static_cast<int>(std::floor(b));
        const float fa = a - i0, fb = one_d ? 0 : b - j0;
        C4 r{};
        for (int n = 0; n < 4; ++n) {
            const float wgt = (n & 1 ? fa : 1 - fa) * (n & 2 ? fb : 1 - fb);
            if (wgt == 0) continue;
            const C4 c = texel(k, i0 + (n & 1), j0 + (n >> 1), one_d, lw, lh);
            for (int i = 0; i < 4; ++i) r.c[i] += wgt * c.c[i];
        }
        return r;
    }
    // the unit: level of detail from the derivatives in texels, the clamps of g2[2], filters of g2[23]
    C4 sample(float s, float t, float lambda) {
        const uint32_t f = g2[23], base = f & 15, last = f >> 4 & 15, minf = f & 0x700;
        const bool one_d = !(f & 0x1000);
        auto lod = [](uint32_t v) { return static_cast<float>(static_cast<int16_t>(v & 0xffff)) / 1024.0f; };
        const float bias = static_cast<float>(static_cast<int8_t>(f >> 16 & 0xff)) / 16.0f;
        // lambda of the level 0 sizes in g2[0]: a level number already, clamped by the absolute LODs of g2[2]
        float level = std::clamp(lambda + bias, lod(g2[2]), lod(g2[2] >> 16));
        const float rel = level - static_cast<float>(base);
        if (rel <= 0 || !(minf & 0x400)) {
            const bool linear = rel <= 0 ? (f & 0x800) != 0 : (minf & 0x100) != 0;
            return sample_level(static_cast<int>(base), s, t, linear, one_d);
        }
        level = std::min(level, static_cast<float>(last));
        const bool linear = minf & 0x100;
        if (!(minf & 0x200)) {
            const int k = std::clamp(static_cast<int>(std::ceil(level + 0.5f)) - 1, static_cast<int>(base), static_cast<int>(last));
            return sample_level(k, s, t, linear, one_d);
        }
        const int k0 = std::clamp(static_cast<int>(std::floor(level)), static_cast<int>(base), static_cast<int>(last));
        const int k1 = std::min(k0 + 1, static_cast<int>(last));
        const float fr = level - std::floor(level);
        const C4 a = sample_level(k0, s, t, linear, one_d), b = sample_level(k1, s, t, linear, one_d);
        C4 r;
        for (int i = 0; i < 4; ++i) r.c[i] = a.c[i] * (1 - fr) + b.c[i] * fr;
        return r;
    }
    // g3[0]: RGB modes 1 replace, 2 modulate, 3 decal, 4 blend; alpha 8 replace, 0x10 modulate, 0x20 blend
    C4 environment(const C4& f, C4 t) {
        for (float& v : t.c) v = q8(v) / 255.0f;
        const C4 e = abgr_c(g3[1]);
        C4 o = f;
        switch (g3[0] & 7) {
            case 0: break;
            case 1: for (int i = 0; i < 3; ++i) o.c[i] = t.c[i]; break;
            case 2: for (int i = 0; i < 3; ++i) o.c[i] = f.c[i] * t.c[i]; break;
            case 3: for (int i = 0; i < 3; ++i) o.c[i] = f.c[i] * (1 - t.c[3]) + t.c[i] * t.c[3]; break;
            case 4: for (int i = 0; i < 3; ++i) o.c[i] = f.c[i] * (1 - t.c[i]) + e.c[i] * t.c[i]; break;
            default: fail("texture environment " + hex(g3[0]));
        }
        switch (g3[0] & 0x38) {
            case 0: break;
            case 8: o.c[3] = t.c[3]; break;
            case 0x10: o.c[3] = f.c[3] * t.c[3]; break;
            case 0x20: o.c[3] = f.c[3] * (1 - t.c[3]) + e.c[3] * t.c[3]; break;
            default: fail("texture environment " + hex(g3[0]));
        }
        return o;
    }
    static bool compare(uint32_t func, uint32_t a, uint32_t b) {
        switch (func & 7) {
            case 0: return false;
            case 1: return a < b;
            case 2: return a == b;
            case 3: return a <= b;
            case 4: return a > b;
            case 5: return a != b;
            case 6: return a >= b;
            default: return true;
        }
    }
    static uint32_t stencil_op(uint32_t op, uint32_t s, uint32_t ref) {
        switch (op) {
            case 0: return s;
            case 1: return 0;
            case 2: return ref;
            case 3: return s < 255 ? s + 1 : 255;
            case 4: return s ? s - 1 : 0;
            case 5: return ~s & 0xff;
        }
        return s;
    }
    // GL blend factors 0..14 of g3[10]
    static float factor(uint32_t f, int i, const C4& s, const C4& d, const C4& k) {
        switch (f) {
            case 0: return 0;
            case 1: return 1;
            case 2: return s.c[i];
            case 3: return 1 - s.c[i];
            case 4: return d.c[i];
            case 5: return 1 - d.c[i];
            case 6: return s.c[3];
            case 7: return 1 - s.c[3];
            case 8: return d.c[3];
            case 9: return 1 - d.c[3];
            case 10: return k.c[i];
            case 11: return 1 - k.c[i];
            case 12: return k.c[3];
            case 13: return 1 - k.c[3];
            case 14: return i == 3 ? 1 : std::min(s.c[3], 1 - d.c[3]);
        }
        return 0;
    }
    C4 blend(const C4& s, const C4& d) {
        const C4 k = abgr_c(g3[11]);
        C4 o;
        for (int i = 0; i < 4; ++i) {
            const uint32_t sf = g3[10] >> (i == 3 ? 4 : 0) & 15, df = g3[10] >> (i == 3 ? 12 : 8) & 15, eq = g3[10] >> (i == 3 ? 28 : 20) & 7;
            const float a = s.c[i] * factor(sf, i, s, d, k), b = d.c[i] * factor(df, i, s, d, k);
            o.c[i] = eq == 0 ? a + b : eq == 1 ? a - b : eq == 2 ? b - a : eq == 3 ? std::min(s.c[i], d.c[i]) : std::max(s.c[i], d.c[i]);
        }
        return o;
    }

    // one clip-space triangle through the GA (divide, viewport with its 4226 bias) and the rasteriser
    void triangle(const Vtx* v) {
        uint32_t w = 0, r = 0;
        if (!target(w, r)) return;
        if (!identity(0x000) || !identity(0x2f0)) return fail("GA matrices other than the identity");
        const std::vector<uint32_t>& vp = ga[0x080];
        if (vp.size() != 6) return fail("no viewport");
        if (!(g1[0] & 0x00201000)) return fail("g1[0] without the GL bits");
        if (g1[7] & 0x90000000) return fail("smooth polygons not modelled");
        const float ox = static_cast<float>(static_cast<int32_t>(g1[1])) / 2048.0f + 130.5f - 4226.0f;
        const float oy = static_cast<float>(static_cast<int32_t>(g1[2])) / 2048.0f + 130.5f - 4226.0f;
        const float org_x = static_cast<float>(g4[0] & 0xffff), org_y = static_cast<float>(g4[0] >> 16) + 1;
        if (g4[1] != 1) return fail("draw without the GL origin");
        float sx[3], sy[3], sz[3], rw[3];
        for (int i = 0; i < 3; ++i) {
            if (!(v[i].p[3] > 0)) return fail("vertex behind the eye");
            rw[i] = 1 / v[i].p[3];
            sx[i] = org_x + v[i].p[0] * rw[i] * fl(vp[0]) + fl(vp[1]) + ox;
            sy[i] = org_y - (v[i].p[1] * rw[i] * fl(vp[2]) + fl(vp[3]) + oy);
            sz[i] = v[i].p[2] * rw[i] * fl(vp[4]) + fl(vp[5]);
        }
        const float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
        if (area == 0) return;
        ++triangles;
        const bool tex = g1[0] & (1u << 17);
        const int x0 = std::max(0, static_cast<int>(std::floor(std::min({sx[0], sx[1], sx[2]})))), x1 = std::min(static_cast<int>(width()) - 1, static_cast<int>(std::ceil(std::max({sx[0], sx[1], sx[2]}))));
        const int y0 = std::max(0, static_cast<int>(std::floor(std::min({sy[0], sy[1], sy[2]})))), y1 = std::min(static_cast<int>(height()) - 1, static_cast<int>(std::ceil(std::max({sy[0], sy[1], sy[2]}))));
        // top-left rule in screen coordinates
        auto edge = [&](int a, int b, float px, float py) { return (sx[b] - sx[a]) * (py - sy[a]) - (sy[b] - sy[a]) * (px - sx[a]); };
        auto owns = [&](int a, int b, float e) {
            if (e != 0) return (e > 0) == (area > 0);
            const float dx = sx[b] - sx[a], dy = sy[b] - sy[a];
            return area > 0 ? (dy < 0 || (dy == 0 && dx > 0)) : (dy > 0 || (dy == 0 && dx < 0));
        };
        auto bary = [&](float px, float py, float* l) {
            l[0] = edge(1, 2, px, py) / area, l[1] = edge(2, 0, px, py) / area, l[2] = edge(0, 1, px, py) / area;
        };
        // perspective-correct coordinates at a point, with q
        auto coords = [&](float px, float py, float* o) {
            float l[3];
            bary(px, py, l);
            float den = 0;
            for (int i = 0; i < 3; ++i) den += l[i] * rw[i];
            for (int k = 0; k < 4; ++k) {
                float n = 0;
                for (int i = 0; i < 3; ++i) n += l[i] * rw[i] * v[i].tc[k];
                o[k] = n / den;
            }
        };
        const uint32_t W = 1u << (g2[0] & 15), H = g2[23] & 0x1000 ? 1u << (g2[0] >> 4 & 15) : 1u;
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                const float fx = x + 0.5f, fy = y + 0.5f;
                if (!owns(1, 2, edge(1, 2, fx, fy)) || !owns(2, 0, edge(2, 0, fx, fy)) || !owns(0, 1, edge(0, 1, fx, fy))) continue;
                const int gx = x - static_cast<int>(org_x), gy = static_cast<int>(org_y) - 1 - y; // GL window coordinates
                if (g1[0] & (1u << 20)) {
                    if (gx < static_cast<int>(g3[3] & 0xffff) || gy < static_cast<int>(g3[3] >> 16) || gx > static_cast<int>(g3[4] & 0xffff) || gy > static_cast<int>(g3[4] >> 16)) continue;
                }
                if (x < static_cast<int>(g4[2] & 0xffff) || y < static_cast<int>(g4[2] >> 16) || x > static_cast<int>(g4[3] & 0xffff) || y > static_cast<int>(g4[3] >> 16)) continue;
                if ((g1[7] & 0x40000000) && !(stipple[gy & 31] >> (gx & 31) & 1)) continue;
                float l[3];
                bary(fx, fy, l);
                float den = 0;
                for (int i = 0; i < 3; ++i) den += l[i] * rw[i];
                C4 col{};
                for (int i = 0; i < 3; ++i) {
                    const C4 c = abgr_c(v[i].abgr);
                    for (int k = 0; k < 4; ++k) col.c[k] += l[i] * rw[i] * c.c[k] / den;
                }
                if (tex) {
                    // one level of detail for 2x2 pixels from their first row and column, as the software pipe has it: the card's
                    // per pixel formula is not known
                    float c0[4], q0[4], cx[4], cy[4];
                    const float qx = (x & ~1) + 0.5f, qy = (y & ~1) + 0.5f;
                    coords(fx, fy, c0), coords(qx, qy, q0), coords(qx + 1, qy, cx), coords(qx, qy + 1, cy);
                    const float s = c0[0] / c0[3], t = c0[1] / c0[3], s0 = q0[0] / q0[3], t0 = q0[1] / q0[3];
                    const float dsx = (cx[0] / cx[3] - s0) * W, dtx = (cx[1] / cx[3] - t0) * H, dsy = (cy[0] / cy[3] - s0) * W, dty = (cy[1] / cy[3] - t0) * H;
                    const float rho = std::max(std::sqrt(dsx * dsx + dtx * dtx), std::sqrt(dsy * dsy + dty * dty));
                    const C4 tx = sample(s, t, rho > 0 ? std::log2(rho) : -32.0f);
                    col = environment(col, tx);
                }
                const uint32_t a8 = q8(col.c[3]);
                if ((g1[0] & (1u << 23)) && !compare(g3[7] >> 8, a8, g3[7] & 0xff)) continue;
                uint32_t* zp = (g1[0] & (3u << 24)) ? zpx(static_cast<uint32_t>(x), static_cast<uint32_t>(y)) : nullptr;
                if ((g1[0] & (3u << 24)) && !zp) return;
                const uint32_t z = static_cast<uint32_t>(std::clamp(sz[0] * l[0] + sz[1] * l[1] + sz[2] * l[2], 0.0f, 4294967040.0f) / 256.0f);
                bool zpass = true;
                if (g1[0] & (1u << 25)) zpass = compare(g3[7] >> 16, std::min(z, 0xffffffu), *zp >> 8);
                if (g1[0] & (1u << 24)) {
                    const uint32_t ref = g3[8] & 0xff, mask = g3[8] >> 8 & 0xff, wm = g3[9] >> 8 & 0xff, s8 = *zp & 0xff;
                    const bool spass = compare(g3[8] >> 25, ref & mask, s8 & mask);
                    const uint32_t ns = stencil_op(!spass ? g3[8] >> 16 & 7 : !zpass ? g3[8] >> 19 & 7 : g3[8] >> 22 & 7, s8, ref);
                    *zp = (*zp & ~wm) | (ns & wm);
                    if (!spass) continue;
                }
                if (!zpass) continue;
                if ((g1[0] & (1u << 25)) && (g3[7] >> 31)) *zp = std::min(z, 0xffffffu) << 8 | (*zp & 0xff);
                uint32_t* q = px(w, static_cast<uint32_t>(x), static_cast<uint32_t>(y));
                if (!q) return;
                const uint32_t old = *q;
                C4 d = abgr_c((old >> 16 & 0xff) | (old & 0xff00) | (old & 0xff) << 16 | (old & 0xff000000));
                if (g4[9] >> 31) d.c[3] = 1;
                if ((g1[0] & (3u << 26)) == (3u << 26)) col = blend(col, d);
                uint32_t out = q8(col.c[0]) << 16 | q8(col.c[1]) << 8 | q8(col.c[2]) | q8(col.c[3]) << 24;
                const uint32_t op = g3[14] >> 16 & 15;
                if (op != 3) {
                    static const uint8_t kRop[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15}; // GL op to the truth table of s, d
                    uint32_t res = 0;
                    for (int bit = 0; bit < 32; ++bit) {
                        const uint32_t sb = out >> bit & 1, db = old >> bit & 1;
                        res |= static_cast<uint32_t>(kRop[op] >> (2 * sb + db) & 1) << bit;
                    }
                    out = res;
                }
                const uint32_t m = from_abgr(g3[15]);
                *q = (old & ~m) | (out & m);
                ++pixels;
            }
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
