// Model of the DEC 21030 TGA and 21130 TGA2 for the host test: registers, the copy, block fill and span engine, the
// RAMDACs and clock chips as the vendor drives them; rejects what the mesa-remeber kernel validator and the vendor
// code never do (docs/TGA.md "What the model checks")
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace tgaemu {

constexpr uint8_t kBayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

struct Card {
    // Board
    bool tga2 = false;
    uint32_t board = 0, vram = 0, cpp = 1, revision = 0; // board: 0 8-plane, 1 24-plane, 3 24-plane and Z
    uint32_t rom_word = 0;                               // TGA: the board type in bits 15:12
    uint32_t srm_deep = 0;                               // TGA2: DEEP as the console left it, 0 without one
    std::vector<uint8_t> mem;
    std::function<void(const std::string&)> error;
    bool stuck = false; // the engine never goes idle

    uint32_t reg[0x400] = {};
    bool deep_written = false;
    // Engine
    bool copy_src_next = true;
    uint32_t copy_src = 0, copy_smask = 0;
    uint8_t copy_buf[128] = {};
    uint32_t block_addr = 0;
    bool span_on = false, span_masked = false;
    uint32_t span_n = 0, span_done = 0, span_chunk = 0, span_addr = 0, span_zaddr = 0;
    uint64_t span_z = 0;
    uint32_t span_rgb[3] = {}, span_dy = 0, span_dx = 0;
    // Clocks and RAMDACs
    std::vector<uint32_t> ics_bits;
    uint32_t ics_khz = 0, av_word = 0, av_count = 0, av_khz = 0, ibm_khz = 0;
    uint32_t bt[16] = {}, bt_addr = 0, bt_sub = 0, bt_cmd3 = 0, palette[256] = {};
    uint32_t bt463_addr = 0, bt463_sub = 0, bt463_regs[0x400] = {}, bt463_wt[16] = {}, bt463_pal[528] = {};
    uint32_t ibm_addr = 0, ibm_sub = 0, ibm_acc = 0;
    std::vector<uint32_t> ibm; // by address: bytes or assembled entries
    // Counters
    uint64_t spans = 0, masked_spans = 0, fills = 0, copies = 0, simple_stores = 0, mode_sets = 0, flips = 0;

    void init() {
        mem.assign(vram, 0);
        ibm.assign(0x5000, 0);
        cpp = board ? 4 : 1;
        if (!tga2) {
            static constexpr uint32_t kDeep[4] = {0x4000, 0x440d, 0, 0x441d};
            reg[0x50 / 4] = kDeep[board];
        } else {
            reg[0x50 / 4] = srm_deep;
        }
    }
    void fail(const char* fmt, ...) __attribute__((format(printf, 2, 3))) {
        char s[256];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(s, sizeof(s), fmt, ap);
        va_end(ap);
        if (error) error(s);
    }
    uint32_t R(uint32_t r) const { return reg[r / 4]; }
    uint32_t mode() const { return R(0x30); }
    uint32_t mode7() const { return mode() & 0x7f; }
    bool span_mode() const {
        static constexpr uint8_t kModes[] = {0x02, 0x06, 0x0e, 0x12, 0x16, 0x1a, 0x1e, 0x2e, 0x3a, 0x3e, 0x4e, 0x5a, 0x5e};
        for (uint8_t m : kModes)
            if (mode7() == m) return true;
        return false;
    }

    // --- video memory as the engine writes it ---
    uint32_t load(uint32_t addr, uint32_t n) const {
        uint32_t v = 0;
        for (uint32_t i = 0; i < n; ++i) v |= uint32_t{mem[addr + i]} << (8 * i);
        return v;
    }
    void store(uint32_t addr, uint32_t n, uint32_t v) {
        for (uint32_t i = 0; i < n; ++i) mem[addr + i] = static_cast<uint8_t>(v >> (8 * i));
    }
    static uint32_t rop(uint32_t op, uint32_t s, uint32_t d) {
        uint32_t r = 0;
        for (uint32_t b = 0; b < 4; ++b) // GX order: bit 3 - (2 s + d) of the code
            if (op >> (3 - b) & 1u) r |= (b & 2 ? s : ~s) & (b & 1 ? d : ~d);
        return r;
    }
    bool in_vram(uint32_t addr, uint32_t n) const { return uint64_t{addr} + n <= vram; }
    // A pixel through the plane mask and the raster operation
    void put_pixel(uint32_t addr, uint32_t v) {
        if (!in_vram(addr, cpp) || addr % cpp) return fail("pixel at 0x%x outside video memory or unaligned", addr);
        const uint32_t pm = cpp == 4 ? R(0x28) : R(0x28) >> (8 * (addr & 3)) & 0xffu, mask = cpp == 4 ? ~0u : 0xffu;
        const uint32_t d = load(addr, cpp), r = rop(R(0x34) & 15u, v, d) & mask;
        store(addr, cpp, (d & ~pm) | (r & pm));
    }

    // --- registers ---
    uint32_t read(uint32_t off) {
        if (off == 0x1f8) return stuck ? 1u : 0u;
        if (off == 0x7c) return R(0x7c) | 1u; // a frame ends whenever asked
        if (off == 0x54 && tga2) return revision | (vram == 2u << 20 ? 3u : vram == 4u << 20 ? 2u : vram == 8u << 20 ? 1u : 0u) << 21;
        if (off == 0x50 && tga2 && !deep_written) return srm_deep;
        if (off >= 0x400) return fail("read of register 0x%x", off), 0u;
        return R(off);
    }
    void write(uint32_t off, uint32_t v) {
        if (off >= 0x400) return fail("write of register 0x%x", off);
        if (span_on && off != 0x4c) return fail("register 0x%x written inside a span of %u with %u left", off, span_n, span_n - span_done);
        switch (off) {
        case 0x30: return set_mode(v);
        case 0x34:
            if ((v & 0x300u) != (cpp == 4 ? 0x300u : 0u) || (v & ~0x30fu)) fail("RASTEROP 0x%x", v);
            break;
        case 0x38:
            if (v > 7 || v % cpp) fail("PIXELSHIFT %u at %u bytes per pixel", v, cpp);
            break;
        case 0x3c:
            if (mode7() == 0x2d) block_addr = v;
            else if (mode7() == 0x07 && !tga2) block_addr = v;
            else fail("ADDRESS in mode 0x%x", mode());
            break;
        case 0x4c: reg[off / 4] = v; return cont(v);
        case 0x50:
            deep_written = true;
            if (tga2 && board && (v & 1u) != (srm_deep & 1u)) fail("DEEP 0x%x changes the depth the console set (0x%x)", v, srm_deep);
            break;
        case 0x70:
            if (tga2 && v && v != 0x41) fail("VALID 0x%x on TGA2: the picture needs bits 0 and 6", v);
            break;
        case 0x7c: reg[off / 4] &= ~(v & 1u); return;
        case 0xbc: reg[off / 4] = v; return span_start(v, false);
        case 0xc0: break;
        case 0x1e8: return clock_bit(v);
        case 0x1f0: return ramdac_tga(v);
        default:
            if (off >= 0x100 && off < 0x120) {
                if (off != 0x11c) return fail("NOSLOPE octant %u", (off - 0x100) / 4);
                reg[off / 4] = v;
                return span_start(v, true);
            }
            break;
        }
        reg[off / 4] = v;
    }
    void set_mode(uint32_t v) {
        const uint32_t m = v & 0x7f, bpp = v & 0x300u;
        if (bpp != (cpp == 4 ? 0x300u : 0u)) fail("MODE 0x%x: pixel size bits of another board", v);
        const bool span = (v & ~0x23ffu) == 0 && [&] {
            static constexpr uint8_t kModes[] = {0x02, 0x06, 0x0e, 0x12, 0x16, 0x1a, 0x1e, 0x2e, 0x3a, 0x3e, 0x4e, 0x5a, 0x5e};
            for (uint8_t k : kModes)
                if (m == k) return true;
            return false;
        }();
        if ((v & ~0x337fu) || (!span && (v & 0x2000u)) || (!span && m != 0 && m != 0x07 && m != 0x2d)) fail("MODE 0x%x", v);
        if ((m & 0x10) && board != 3) fail("Z mode 0x%x on a board without Z planes", v);
        reg[0x30 / 4] = v;
        copy_src_next = true;
    }

    // --- the frame buffer half of the card space ---
    void fb_write(uint32_t addr, uint32_t v) {
        if (span_on) return fail("frame buffer store inside a span");
        if (mode7() == 0) {
            if (!in_vram(addr & ~3u, 4)) return fail("store at 0x%x outside video memory", addr);
            if (R(0x28) != ~0u || (R(0x34) & 15u) != 3) fail("CPU store with plane mask 0x%x raster operation %u", R(0x28), R(0x34) & 15u);
            ++simple_stores;
            return store(addr & ~3u, 4, v);
        }
        if (mode7() == 0x07 && tga2) return copy_store(addr, v);
        fail("frame buffer store at 0x%x in mode 0x%x: an engine command", addr, mode());
    }
    uint32_t fb_read(uint32_t addr) {
        if (mode7() != 0) fail("frame buffer read in mode 0x%x", mode());
        if (!in_vram(addr & ~3u, 4)) return fail("read at 0x%x outside video memory", addr), 0u;
        return load(addr & ~3u, 4);
    }

    // Copy: a source store reads the masked pixels from an 8 byte aligned address, the destination store writes its
    // masked pixels from them shifted by PIXELSHIFT bytes
    void copy_store(uint32_t addr, uint32_t mask) {
        const uint32_t cando = cpp == 4 && (!tga2 || revision < 0x21) ? 16 : 32, bytes = cando * cpp;
        if (cando == 16 && (mask >> 16)) fail("copy mask 0x%x beyond 16 pixels", mask);
        if (addr & 7) return fail("copy %s at 0x%x not 8 byte aligned", copy_src_next ? "source" : "destination", addr);
        if (!in_vram(addr, bytes)) return fail("copy %s at 0x%x outside video memory", copy_src_next ? "source" : "destination", addr);
        if (copy_src_next) {
            copy_src = addr, copy_smask = mask, copy_src_next = false;
            for (uint32_t i = 0; i < bytes; ++i) copy_buf[i] = mem[addr + i];
            return;
        }
        copy_src_next = true;
        const uint32_t shift = R(0x38);
        for (uint32_t p = 0; p < cando; ++p) {
            if (!(mask >> p & 1u)) continue;
            for (uint32_t b = 0; b < cpp; ++b) {
                const int32_t s = static_cast<int32_t>(p * cpp + b) - static_cast<int32_t>(shift);
                if (s < 0 || !(copy_smask >> (static_cast<uint32_t>(s) / cpp) & 1u))
                    return fail("copy destination pixel %u at 0x%x from source byte %d that was not read (shift %u, masks 0x%x 0x%x)", p, addr, s, shift,
                                copy_smask, mask);
                mem[addr + p * cpp + b] = copy_buf[s];
            }
        }
        ++copies;
    }

    // CONTINUE: a block fill row, a copy mask on TGA, or the next chunk of a span
    void cont(uint32_t v) {
        if (mode7() == 0x2d) {
            const uint32_t n = (v & 0x7ffu) + 1;
            if (v > 0x7ff) fail("block fill of 0x%x pixels", v);
            if (R(0x80) != ~0u) fail("block fill with DATA 0x%x", R(0x80));
            if (!in_vram(block_addr, n * cpp)) return fail("block fill at 0x%x of %u pixels outside video memory", block_addr, n);
            for (uint32_t i = 0; i < n; ++i) {
                const uint32_t a = block_addr + i * cpp;
                const uint32_t c = cpp == 4 ? R(0x140 + 4 * (a >> 2 & 7u)) : R(0x140 + 4 * (a >> 2 & 1u)) >> (8 * (a & 3)) & 0xffu;
                put_pixel(a, c);
            }
            ++fills;
            return;
        }
        if (mode7() == 0x07 && !tga2) return copy_store(block_addr, v);
        if (!span_on) return fail("CONTINUE 0x%x in mode 0x%x without a span", v, mode());
        if (!span_masked) {
            if (v != ~0u) fail("CONTINUE 0x%x in an unmasked span", v);
            return span_pixels(0xffffu);
        }
        if ((v >> 16) != 0xffffu) fail("masked span CONTINUE 0x%x", v);
        if ((v & 0xffffu) >> span_chunk) fail("mask 0x%x beyond a chunk of %u pixels", v & 0xffffu, span_chunk);
        span_pixels(v & 0xffffu);
    }

    void span_start(uint32_t n, bool masked) {
        if (!span_mode()) return fail("span in mode 0x%x", mode());
        if (!n || n > 2048) return fail("span of %u pixels", n);
        if (masked && (mode7() & 0x10)) return fail("masked span in Z mode 0x%x", mode());
        span_on = true, span_masked = masked, span_n = n, span_done = 0, span_chunk = ((n - 1) & 15u) + 1;
        span_addr = R(0xac), span_zaddr = R(0xa8);
        span_z = uint64_t{R(0xa0)} | uint64_t{R(0xa4) & 0xfu} << 32;
        for (uint32_t k = 0; k < 3; ++k) span_rgb[k] = R(0xb0 + 4 * k) & 0x07ffffffu;
        span_dy = R(0xb0) >> 27, span_dx = R(0xb4) >> 27;
        ++spans;
        if (masked) ++masked_spans;
        if (!masked) span_pixels(0xffffu);
    }
    int64_t sx36(uint64_t v) const { return static_cast<int64_t>(v << 28) >> 28; }

    void span_pixels(uint32_t mask) {
        const uint32_t m = mode7();
        const bool cinter = m & 0x08, zmode = m & 0x10, dither = m & 0x20;
        const int64_t zinc = sx36(uint64_t{R(0x90)} | uint64_t{R(0x94) & 0xfu} << 32);
        for (uint32_t i = 0; i < span_chunk; ++i) {
            const uint32_t k = span_done + i;
            if (!(mask >> i & 1u)) continue;
            uint32_t pix;
            if (cinter) {
                uint32_t c8[3];
                for (uint32_t q = 0; q < 3; ++q) {
                    const int64_t v = int64_t{span_rgb[q]} + int64_t{static_cast<int32_t>(R(0x84 + 4 * q))} * k;
                    if (v < 0 || v > 0xfffff) return fail("colour %u of span pixel %u leaves 8.12: 0x%llx", q, k, static_cast<long long>(v));
                    c8[q] = static_cast<uint32_t>(v >> 12);
                }
                if (cpp == 4) {
                    pix = c8[0] << 16 | c8[1] << 8 | c8[2];
                } else {
                    auto ch = [&](uint32_t v8, uint32_t bits) {
                        const uint32_t top = (1u << bits) - 1;
                        if (!dither) return v8 >> (8 - bits);
                        const double t = (kBayer[span_dy & 3][(span_dx + k) & 3] + 0.5) / 16.0;
                        const uint32_t q = static_cast<uint32_t>(v8 * top / 255.0 + t);
                        return q > top ? top : q;
                    };
                    pix = ch(c8[0], 3) << 5 | ch(c8[1], 3) << 2 | ch(c8[2], 2);
                }
            } else {
                pix = cpp == 4 ? R(0x20) : R(0x20) >> (8 * ((span_addr + k) & 3)) & 0xffu;
            }
            if (zmode && !z_test(k, zinc)) continue;
            put_pixel(span_addr + k * cpp, pix);
        }
        span_done += span_chunk, span_chunk = 16;
        if (span_done >= span_n) span_on = false;
        else if (span_n - span_done < 16) span_chunk = span_n - span_done;
    }

    static bool cmp(uint32_t code, uint32_t a, uint32_t b) { // a func b, codes the GL order rotated by two
        switch ((code + 6) & 7u) {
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
    static uint32_t sop(uint32_t op, uint32_t s, uint32_t ref) {
        switch (op) {
        case 0: return s;
        case 1: return 0;
        case 2: return ref;
        case 3: return s < 255 ? s + 1 : 255;
        case 4: return s ? s - 1 : 0;
        case 5: return ~s & 255u;
        default: return s;
        }
    }
    // Z and stencil of a span pixel; true: the colour is written
    bool z_test(uint32_t k, int64_t zinc) {
        const int64_t z = static_cast<int64_t>(span_z) + zinc * k;
        if (z < 0 || z > (int64_t{0xffffff} << 12)) return fail("Z of span pixel %u leaves 24.12: 0x%llx", k, static_cast<long long>(z)), false;
        const uint32_t za = span_zaddr + 4 * k;
        if (!in_vram(za, 4) || (za & 3)) return fail("Z address 0x%x", za), false;
        const uint32_t g = R(0x58), word = load(za, 4), zv = static_cast<uint32_t>(z >> 12), zold = word & 0xffffff, s = word >> 24;
        const uint32_t ref = R(0xa4) >> 24, vmask = g & 0xffu, wmask = g >> 8 & 0xffu;
        const bool spass = cmp(g >> 16 & 7u, ref & vmask, s & vmask), zpass = cmp(g >> 28 & 7u, zv, zold);
        const uint32_t op = !spass ? g >> 19 & 7u : !zpass ? g >> 22 & 7u : g >> 25 & 7u;
        const uint32_t ns = (s & ~wmask) | (sop(op, s, ref) & wmask);
        store(za, 4, (spass && zpass ? zv : zold) | ns << 24);
        return spass && zpass;
    }

    // --- clocks ---
    void clock_bit(uint32_t v) {
        if (tga2) return fail("ICS1562 clock register on TGA2");
        ics_bits.push_back(v & 1u);
        if (!(v & 2u)) return;
        if (ics_bits.size() != 56) {
            fail("ICS1562: %zu bits", ics_bits.size());
        } else {
            auto field = [&](uint32_t at, uint32_t n) {
                uint32_t r = 0;
                for (uint32_t i = 0; i < n; ++i) r |= ics_bits[at + i] << i;
                return r;
            };
            const uint32_t shift = field(12, 2), m = field(32, 8), a = field(40, 8), r = field(48, 8) + 1;
            const uint32_t x = a ? (m + 1) * 6 + a : (m + 1) * 7;
            ics_khz = static_cast<uint32_t>(14318.0 * x / (r << shift) + 0.5);
        }
        ics_bits.clear();
    }
    void av9110(uint32_t off, uint32_t v) {
        if (off == 0xf000) {
            av_count = 0, av_word = 0;
        } else if (off == 0xf800) {
        } else if (off == 0) {
            if (av_count >= 6) return fail("AV9110: a seventh data store");
            for (uint32_t j = 0; j < 4; ++j) {
                const uint32_t b = v >> (8 * j) & 0xffu;
                if (b > 1) fail("AV9110 data byte 0x%x", b);
                av_word |= (b & 1u) << (4 * av_count + j);
            }
            if (++av_count == 6) {
                const uint32_t n = av_word & 0x7f, m = av_word >> 7 & 0x7f, vv = av_word >> 14 & 1u, r = av_word >> 17 & 3u;
                if (!m || !n || !r) return fail("AV9110 word 0x%x", av_word);
                const double vco = 14.31818 * n / m * (vv ? 8 : 1);
                if (vco < 50 || vco > 220) fail("AV9110 VCO %.2f MHz", vco);
                if (m > 65) fail("AV9110 M %u", m);
                av_khz = static_cast<uint32_t>(vco * 1000 / (1u << (r - 1)) + 0.5);
            }
        } else {
            fail("AV9110 store at 0x%x", off);
        }
    }

    // --- RAMDACs ---
    void bt485(uint32_t r, uint32_t v) { // r: register select 0..15
        switch (r) {
        case 0: bt_addr = v & 0xffu, bt_sub = 0; break;
        case 1:
            palette[bt_addr] = (palette[bt_addr] & ~(0xffu << (16 - 8 * bt_sub))) | (v & 0xffu) << (16 - 8 * bt_sub);
            if (++bt_sub == 3) bt_sub = 0, bt_addr = (bt_addr + 1) & 0xffu;
            break;
        case 0xa:
            if (!(bt[6] & 0x80u) || bt_addr != 1) return fail("Bt485 status register written");
            bt_cmd3 = v;
            break;
        default: bt[r] = v & 0xffu; break;
        }
    }
    void bt463(uint32_t m, uint32_t v) {
        const uint32_t b = v & 0xffu;
        if (m == 0) bt463_addr = (bt463_addr & 0xff00u) | b, bt463_sub = 0;
        else if (m == 1) bt463_addr = (bt463_addr & 0xffu) | b << 8, bt463_sub = 0;
        else if (m == 2 && bt463_addr >= 0x300 && bt463_addr < 0x310) {
            uint32_t& w = bt463_wt[bt463_addr - 0x300];
            w = (w & ~(0xffu << (8 * bt463_sub))) | b << (8 * bt463_sub);
            if (++bt463_sub == 3) bt463_sub = 0, ++bt463_addr;
        } else if (m == 2 && bt463_addr < 0x400) {
            bt463_regs[bt463_addr++] = b;
        } else if (m == 3 && bt463_addr < 528) {
            uint32_t& w = bt463_pal[bt463_addr];
            w = (w & ~(0xffu << (16 - 8 * bt463_sub))) | b << (16 - 8 * bt463_sub);
            if (++bt463_sub == 3) bt463_sub = 0, ++bt463_addr;
        } else {
            fail("Bt463 access %u at 0x%x", m, bt463_addr);
        }
    }
    void ramdac_tga(uint32_t v) {
        if (tga2) return fail("RAMDAC register on TGA2");
        const uint32_t setup = R(0xc0);
        if (board == 0) {
            if ((v >> 8 & 0xffu) != setup || (setup & 1u)) return fail("Bt485 data 0x%x with setup 0x%x", v, setup);
            return bt485(setup >> 1, v);
        }
        // single writes carry the select in bits 11:10, palette and window type streams the bare bytes
        if (((v >> 10) != (setup >> 2) && v > 0xffu) || (setup & 3u)) return fail("Bt463 data 0x%x with setup 0x%x", v, setup);
        bt463(setup >> 2, v & 0xffu);
    }
    void ibm561(uint32_t cmd, uint32_t v) {
        v &= 0xffu;
        if (cmd == 0x000) return (void)(ibm_addr = (ibm_addr & 0xff00u) | v, ibm_sub = 0, ibm_acc = 0);
        if (cmd == 0x100) return (void)(ibm_addr = (ibm_addr & 0xffu) | v << 8, ibm_sub = 0, ibm_acc = 0);
        if (ibm_addr >= ibm.size()) return fail("IBM561 address 0x%x", ibm_addr);
        uint32_t per = 1;
        if (cmd == 0x300) per = ibm_addr >= 0x4000 ? 3 : 2; // colour table entries of three bytes, gamma and window tags of two
        else if (cmd != 0x200) return fail("IBM561 command 0x%x", cmd);
        ibm_acc = ibm_acc << 8 | v;
        if (++ibm_sub < per) return;
        ibm[ibm_addr++] = ibm_acc, ibm_sub = 0, ibm_acc = 0;
        if (ibm_addr == 0x23) { // after the reference divider: the clock
            const uint32_t vd = ibm[0x21], n = ibm[0x22], m = vd & 0x3f, pfr = vd >> 6;
            if (n) ibm_khz = static_cast<uint32_t>(28636.36 * (m + 65) / n / (1u << (4 - pfr)) + 0.5);
        }
    }
    void dac_tga2(uint32_t off, uint32_t v) {
        if ((off & 0xe000u) != 0xe000u || (off & 0xffu)) return fail("TGA2 RAMDAC store at 0x%x", off);
        const uint32_t sel = off - 0xe000u;
        if (board == 0) return bt485(sel >> 8, v);
        ibm561(sel, v);
    }
    // TGA2 window tags: two bytes per entry
    uint32_t ibm_wat(uint32_t base, uint32_t i) const {
        const uint32_t e = ibm[base + i], hi = e >> 8, lo = e & 0xffu;
        return (hi & 0x3fu) << 2 | (lo >> 6) | (hi >> 6) << 8;
    }
};

} // namespace tgaemu
