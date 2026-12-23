// Model of an IMPACT board for host tests: HQ4 command and kernel FIFOs, DMA translation tables, the RSS rectangle,
// 1 bpp and transfer engines on two frame buffers, VC3, XMAP, DAC and colour map. It rejects what the PROM-microcode
// sequences of the fbdev, Linux and X drivers never do.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "drivers/sgi-impact/test/ge_emu.h"

namespace emu {

struct Impact {
    using R = uint32_t;
    std::function<void(const std::string&)> error;
    // Board: config byte (GEs 1:0, product ID 6:5), clock byte, monitor ID, the mode's size
    uint8_t cfg = 0x62, clk = 0x00, monitor = 0x10;
    uint32_t W = 1280, H = 1024, rss_count = 2;
    std::vector<uint32_t> fb[2]; // rows top down, 0x00BBGGRR

    // Memory the board reaches: physical address ranges of the host
    struct Region {
        uint64_t pa;
        uint8_t* p;
        uint64_t n;
    };
    std::vector<Region> mem;
    void map(uint64_t pa, uint8_t* p, uint64_t n) { mem.push_back({pa, p, n}); }
    void unmap(const uint8_t* p, uint64_t n) { // pages given back: no DMA reaches them any more
        std::erase_if(mem, [&](const Region& r) { return r.p >= p && r.p < p + n; });
    }

    // Registers
    uint32_t rss[0x200] = {}, hq[8][0x40] = {};
    uint32_t flags = 0, dmactrl = 0;
    bool armed = false;
    struct Table {
        uint64_t base = 0;
        uint32_t max = 0, pgbits = 0;
    } tbl[5];
    uint32_t alpha = 0; // ALPHA writes since the last board->host transfer
    struct Stream {
        uint32_t hdr = 0, need = 0;
        std::vector<uint32_t> pay;
    } user, kern;
    // 1 bpp strip
    bool strip = false;
    int32_t sx0 = 0, sw = 0, srow = 0, sstep = 1, sleft = 0;
    // Display
    uint16_t vc3[0x20] = {}, sram_addr = 0;
    std::vector<uint16_t> sram = std::vector<uint16_t>(0x8000);
    uint8_t xmap_idx = 0, dac_idx = 0, dac[256] = {};
    std::map<uint64_t, uint32_t> xmap, other;
    uint32_t buf_select = 0;
    std::vector<uint32_t> cmap = std::vector<uint32_t>(0x2000);
    uint16_t cmap_addr = 0;
    uint8_t dispen = 0;
    std::function<uint8_t(bool)> ddc_read;
    std::function<void(bool, uint8_t)> ddc_write;
    // Geometry engine
    Ge ge;
    // Counters
    uint64_t fills = 0, monos = 0, uploads = 0, readbacks = 0, words = 0, pixels_in = 0, pixels_out = 0;

    void reset(uint32_t w, uint32_t h) {
        W = w, H = h;
        for (auto& b : fb) b.assign(size_t{w} * h, 0);
        ge.reset(w, h, fb, rss);
        ge.error = [this](const std::string& m) { fail(m); };
        ge.flags = &flags;
    }
    void fail(const std::string& s) {
        if (error) error(s);
    }
    uint32_t shown() const { return buf_select & 1; }

    uint8_t* phys(uint64_t pa, uint64_t n) {
        for (const Region& r : mem)
            if (pa >= r.pa && pa + n <= r.pa + r.n) return r.p + (pa - r.pa);
        fail("DMA to memory outside the host's ranges: " + hex(pa));
        return nullptr;
    }
    static std::string hex(uint64_t v) {
        char b[24];
        snprintf(b, sizeof(b), "0x%llx", static_cast<unsigned long long>(v));
        return b;
    }
    static uint32_t be32(const uint8_t* p) { return uint32_t{p[0]} << 24 | uint32_t{p[1]} << 16 | uint32_t{p[2]} << 8 | p[3]; }
    static void put_be32(uint8_t* p, uint32_t v) { p[0] = static_cast<uint8_t>(v >> 24), p[1] = static_cast<uint8_t>(v >> 16), p[2] = static_cast<uint8_t>(v >> 8), p[3] = static_cast<uint8_t>(v); }

    // A byte address of selector s through its table
    uint8_t* xlate(uint32_t s, uint64_t a, bool write) {
        const Table& t = tbl[s];
        if (t.base <= 9 || !t.max) return fail("DMA through selector " + std::to_string(s) + " without a table"), nullptr;
        // under the IRIX microcode bit 0 of a table base marks the command pool (selector 4), not the direction [S]
        if (!ge.hq_written && !write != (t.base & 1)) return fail("DMA direction against table bit 0 of selector " + std::to_string(s)), nullptr;
        const uint64_t page = a >> 12;
        if (page >= t.max || page >= (uint64_t{1} << t.pgbits)) return fail("DMA past the table of selector " + std::to_string(s) + " at " + hex(a)), nullptr;
        const uint8_t* e = phys((t.base & ~uint64_t{7}) + page * 4, 4);
        return e ? phys(uint64_t{be32(e)} << 12 | (a & 0xfff), 4) : nullptr;
    }

    // Window and flip: CONFIG bit 3 counts rows down from XYWIN's y
    int32_t top(uint32_t y) const {
        const int32_t wy = static_cast<int32_t>(rss[0x115] >> 16), row = rss[0x112] & 8 ? wy - static_cast<int32_t>(y) : wy + static_cast<int32_t>(y);
        return static_cast<int32_t>(H) - 1 - row;
    }
    bool rect(int32_t& x0, int32_t& x1, int32_t& t0, int32_t& t1) {
        x0 = static_cast<int32_t>(rss[0x046] >> 16), x1 = static_cast<int32_t>(rss[0x047] >> 16);
        t0 = top(rss[0x046] & 0xffff), t1 = top(rss[0x047] & 0xffff);
        const int32_t lo = t0 < t1 ? t0 : t1, hi = t0 < t1 ? t1 : t0;
        if (x0 > x1 || x0 < 0 || x1 >= static_cast<int32_t>(W) || lo < 0 || hi >= static_cast<int32_t>(H)) return fail("rectangle outside the frame buffer"), false;
        return true;
    }
    int bank_written() {
        const uint32_t b = rss[0x161] & 0x14000;
        if (b == 0x4000) return 0;
        if (b == 0x10000) return 1;
        fail("PP1 selects no single buffer: " + hex(rss[0x161]));
        return -1;
    }
    void put(int bank, int32_t x, int32_t t, uint32_t v) {
        uint32_t& p = fb[bank][size_t(t) * W + size_t(x)];
        const uint32_t m = rss[0x163] & 0xffffff;
        p = (p & ~m) | (v & m);
    }

    void fill() {
        int32_t x0, x1, t0, t1;
        const int bank = bank_written();
        if (bank < 0 || !rect(x0, x1, t0, t1)) return;
        if (rss[0x161] >> 26 != 3) return fail("fill with a raster op other than copy");
        const int32_t step = t0 <= t1 ? 1 : -1;
        for (int32_t t = t0;; t += step) {
            for (int32_t x = x0; x <= x1; ++x) put(bank, x, t, rss[0x05b]);
            if (t == t1) break;
        }
        ++fills;
    }

    void strip_start() {
        int32_t x0, x1, t0, t1;
        if (bank_written() < 0 || !rect(x0, x1, t0, t1)) return;
        if (x1 - x0 + 1 > 32) return fail("1 bpp strip wider than 32 pixels");
        strip = true, sx0 = x0, sw = x1 - x0 + 1, srow = t0, sstep = t0 <= t1 ? 1 : -1, sleft = (t1 - t0) * sstep + 1;
        ++monos;
    }
    void strip_row(uint32_t bits) {
        if (!strip || sleft <= 0) return fail("CHAR_H outside a 1 bpp strip");
        const int bank = bank_written();
        const uint32_t bg = (rss[0x140] >> 4 & 0xff) | (rss[0x140] >> 16 & 0xff) << 8 | (rss[0x141] >> 4 & 0xff) << 16;
        for (int32_t k = 0; k < sw && bank >= 0; ++k) {
            const bool on = bits >> (31 - k) & 1;
            if (on || rss[0x110] == 0x10400018) put(bank, sx0 + k, srow, on ? rss[0x05b] : bg);
        }
        srow += sstep, --sleft;
    }

    // Host -> RSS after DMA_START: the PROM form of fbdev impact_upload_chunk
    void upload() {
        int32_t x0, x1, t0, t1;
        const int bank = bank_written();
        if (bank < 0 || !rect(x0, x1, t0, t1)) return;
        const uint32_t w = static_cast<uint32_t>(x1 - x0 + 1), h = static_cast<uint32_t>((t1 - t0) * (t0 <= t1 ? 1 : -1) + 1);
        if (rss[0x160] != 3 || (rss[0x159] & 0x3fff) != 0x80 || hq[6][0] != 0x600 || hq[5][6] != 0xc || !(rss[0x102] & 1))
            return fail("host->RSS transfer without its pixel set-up");
        if (rss[0x153] != (h << 16 | w) || rss[0x158] != (h << 16 | w) || hq[4][7] != h || hq[4][8] != w * 4)
            return fail("host->RSS transfer size differs from the rectangle");
        if (alpha < 33) return fail("host->RSS transfer without the 33 ALPHA writes after a read");
        if (!armed || (dmactrl & 0xf1) != 0xb1) return fail("DMA_START without DMACTRL to the RSS");
        const uint32_t s = dmactrl >> 1 & 7;
        const uint64_t start = uint64_t{hq[4][6]} + hq[4][5];
        for (uint32_t r = 0; r < h; ++r)
            for (uint32_t i = 0; i < w; ++i) {
                const uint8_t* p = xlate(s, start + uint64_t{r} * hq[4][4] + i * 4, false);
                if (!p) return;
                put(bank, x0 + static_cast<int32_t>(i), t0 + static_cast<int32_t>(r) * (t0 <= t1 ? 1 : -1), be32(p) & 0xffffff);
            }
        armed = false, flags |= 0x10000, ++uploads, pixels_in += uint64_t{w} * h;
    }

    // Host -> GE after DMA_START with DMACTRL 0xa1 | s << 1: the texels of a pixel transfer, through selector 3 as
    // libGLcore loads textures (Mesa impact_emit_dma_write [T])
    void dma_ge() {
        armed = false;
        const uint32_t s = dmactrl >> 1 & 7;
        if (s != 3) return fail("host->GE DMA through selector " + std::to_string(s) + " (libGLcore: 3; 1 hung the board [T])");
        if (hq[4][0] != 0x80000000u || hq[4][5]) return fail("host->GE DMA without its mode and offset words [T]");
        const uint32_t rows = hq[4][7], bytes = hq[4][8], pitch = hq[4][4];
        // row starts of 8 bytes as those of host->RSS transfers [I]
        if (!rows || !bytes || bytes % 4 || hq[4][6] % 8) return fail("host->GE DMA of " + std::to_string(rows) + " rows of " + std::to_string(bytes) + " bytes");
        std::vector<uint8_t> data(size_t{rows} * bytes);
        for (uint32_t r = 0; r < rows; ++r)
            for (uint32_t i = 0; i < bytes; i += 4) {
                const uint8_t* p = xlate(s, uint64_t{hq[4][6]} + uint64_t{r} * pitch + i, false);
                if (!p) return;
                memcpy(&data[size_t{r} * bytes + i], p, 4);
            }
        ge.tex_dma(data, rows, bytes, pitch);
        flags |= 0x10000;
    }

    // RSS -> host at DMACTRL: X §6, rows bottom up with the flip off, CONFIG naming the RSS of the last row
    void readback() {
        int32_t x0, x1, t0, t1;
        if (!rect(x0, x1, t0, t1)) return;
        const int bank = rss[0x161] & 0x400000 ? 1 : 0;
        const uint32_t w = static_cast<uint32_t>(x1 - x0 + 1), h = static_cast<uint32_t>((t1 - t0) * (t0 <= t1 ? 1 : -1) + 1);
        if ((rss[0x159] & 0x30ff) != 0x0080 || !(rss[0x159] & 0x40000) || hq[6][0] != 0x200 || hq[5][6] != 0xa || rss[0x102] != 8)
            return fail("RSS->host transfer without its pixel set-up");
        if (rss[0x112] & 8 || rss[0x115]) return fail("RSS->host transfer with the flip or a window offset");
        const uint32_t last = static_cast<uint32_t>(H - 1 - t1), sel = rss_count >= 4 ? 3 : rss_count == 2 ? 1 : 0;
        if ((rss[0x112] & 3) != (last & sel)) return fail("CONFIG names another RSS than that of the last row");
        if (w >= 42 && (w + 7) % 24) return fail("RSS->host chunk of " + std::to_string(w) + " pixels");
        if (rss[0x153] != (h << 16 | w) || rss[0x158] != (h << 16 | w) || hq[4][7] != h || hq[4][8] != w * 4)
            return fail("RSS->host transfer size differs from the rectangle");
        const uint32_t s = dmactrl >> 1 & 3;
        const uint64_t start = uint64_t{hq[4][6]} + hq[4][5];
        for (uint32_t r = 0; r < h; ++r)
            for (uint32_t i = 0; i < w; ++i) {
                uint8_t* p = xlate(s, start + uint64_t{r} * hq[4][4] + i * 4, true);
                if (!p) return;
                put_be32(p, fb[bank][size_t(t0 + static_cast<int32_t>(r) * (t0 <= t1 ? 1 : -1)) * W + size_t(x0) + i]);
            }
        alpha = 0, ++readbacks, pixels_out += uint64_t{w} * h;
    }

    void exec_rss(uint32_t reg, uint32_t v, bool exec) {
        rss[reg] = v;
        if (reg == 0x05f) ++alpha;
        if (reg == 0x00c && !v && strip) {
            if (sleft) fail("1 bpp strip ended early");
            strip = false;
        }
        if (!exec) return;
        if (reg == 0x070) return strip_row(v);
        if (reg != 0x045 && reg != 0x047) return fail("execute of RSS register " + hex(reg));
        if (reg == 0x045 && v != 0x18) return fail("primitive " + hex(v));
        if (rss[0x160] == 3) return;        // the transfer waits for its DMA
        if (rss[0x160] == 2) return;        // DMACTRL starts the read
        if ((rss[0x110] & 0xfffffff7) == 0x10400010 || rss[0x110] == 0x10400008) return strip_start();
        if (rss[0x110] == 0) return fill();
        fail("execute with fill mode " + hex(rss[0x110]));
    }

    void unit_hq(uint32_t unit, uint32_t op, const std::vector<uint32_t>& p) {
        const uint32_t v = p.empty() ? 0 : p[0];
        if (unit == 7) {
            if (op == 4 && armed && (dmactrl & 0xf1) == 0xa1) return dma_ge();
            if (op == 4) upload();
            return;
        }
        if (unit < 8 && op < 0x40) hq[unit][op] = v;
        if (unit == 4 && op == 0xb) {
            dmactrl = v;
            if (rss[0x160] == 2) readback();
            else armed = true;
        }
    }

    void command(Stream& st, uint32_t word, bool kernel) {
        ++words;
        if (st.need) {
            st.pay.push_back(word);
            if (--st.need) return;
        } else {
            // the GE's words: context restore, its tokens and their payloads, raw blocks, vertex attributes (prefix)
            if (!kernel && (ge.busy() || (word & 0x80000000u && ge.raw_ok()) || (!(word & 0x80000000u) && (word >> 24 || !(word >> 16)))))
                return ge.word(word);
            st.hdr = word, st.pay.clear();
            if (word & 0x80000000u) return fail("raw block in the FIFO");
            st.need = (word & 0xff) / 4;
            if (st.need) return;
        }
        const uint32_t h = st.hdr, unit = h >> 17 & 0x7f, op = h >> 8 & 0x1ff;
        if (kernel) return ktable(unit, op, st.pay);
        if ((unit == 0x0c || unit == 0x0e) && ge.texmode_due) return fail("RSS write after the manager's first switch-in before its texmode1 list [S]");
        if (unit == 0x0c || unit == 0x0e) return exec_rss(op, st.pay.empty() ? 0 : st.pay[0], unit == 0x0e);
        if (unit >= 4 && unit <= 7) return unit_hq(unit, op, st.pay);
        fail("FIFO header " + hex(h));
    }

    void ktable(uint32_t unit, uint32_t op, const std::vector<uint32_t>& p) {
        if (unit == 7) return;
        if (unit != 0x24) return fail("kernel port header unit " + hex(unit));
        const uint32_t v = p.empty() ? 0 : p.back();
        if (op >= 0x20 && op <= 0x28 && !(op & 1) && p.size() == 2) {
            tbl[(op - 0x20) / 2].base = uint64_t{p[0]} << 32 | p[1];
        } else if (op >= 0x30 && op < 0x35) {
            tbl[op - 0x30].max = v;
        } else if (op >= 0x2b && op < 0x30) {
            tbl[op - 0x2b].pgbits = v;
        } else if (op != 0x2a && op != 0x3a && op != 0x4a && !(op >= 0x4b && op < 0x50)) {
            fail("kernel port register " + hex(op));
        }
    }

    // MMIO
    uint32_t r32(uint32_t off) {
        switch (off) {
        case 0x020000: return 3; // RE sync, RSS idle
        case 0x020008: case 0x020100: case 0x020200: return 0;
        case 0x020010: return ge.flags_read(flags), flags;
        case 0x011020: return ge.intr;
        case 0x011008: return other.count(off) ? other[off] & 0xffff : 0; // the companion reads back 0x0000900f [T]
        }
        if (off >= 0x050000 && off < 0x050000 + 5120 * 4) return ge.hq[(off - 0x050000) / 4] & 0xffffff;
        return other.count(off) ? other[off] : 0;
    }
    void w32(uint32_t off, uint32_t v) {
        if (off == 0x020400 || off == 0x020404 || off == 0x120400 || off == 0x120404) return command(user, v, false);
        if (off == 0x020010 && v == 0x00100000) ge.flush_write();
        if (off == 0x130500) return ge.save_request(v);
        if (off == 0x011028) return void(ge.intr &= ~v);
        if (off == 0x011070) ge.vectors = v != 0;
        if (off == 0x011000) ge.cfg0 = v;
        if (off >= 0x050000 && off < 0x050000 + 5120 * 4) return ge.hq_write((off - 0x050000) / 4, v);
        if (off >= 0x058040 && off < 0x058050) return ge.ge_port((off - 0x058040) / 8, off & 4, v);
        if (off == 0x130400 || off == 0x130404) return command(kern, v, true);
        if (off == 0x020018) return void(flags &= ~v);
        if (off == 0x072000 + 0x038) {
            const uint8_t reg = static_cast<uint8_t>(v >> 24);
            if (reg < 0x20) vc3[reg] = static_cast<uint16_t>(v >> 8);
            if (reg == 0x07) sram_addr = static_cast<uint16_t>(v >> 8);
            return;
        }
        if (off >= 0x071c00 && off < 0x071c00 + 0x400) {
            xmap[uint64_t{off - 0x071c00} << 8 | xmap_idx] = v;
            if (off == 0x071c00 + 0x180 && xmap_idx == 0) buf_select = v;
            return;
        }
        if (off == 0x070d18) return void(cmap[cmap_addr++ & 0x1fff] = v);
        other[off] = v;
    }
    void w64(uint32_t off, uint64_t v) {
        w32(off, static_cast<uint32_t>(v >> 32));
        w32(off + 4, static_cast<uint32_t>(v));
    }
    uint8_t r8(uint32_t off) {
        if (off == 0x072000 + 0x488) return cfg;
        if (off == 0x072000 + 0x408) return clk;
        if (off == 0x071308) return monitor;
        if (off == 0x071208) return 8;
        if ((off == 0x073c08 || off == 0x073c88) && ddc_read) return ddc_read(off == 0x073c88);
        return 0;
    }
    void w8(uint32_t off, uint8_t v) {
        if (off == 0x071c00 + 0x088) return void(xmap_idx = v);
        if (off == 0x071811) return void(dac_idx = v);
        if (off == 0x071910) return void(dac[dac_idx] = v);
        if (off == 0x070d88) return void(dispen = v);
        if ((off == 0x073c08 || off == 0x073c88) && ddc_write) return ddc_write(off == 0x073c88, v);
        other[off] = v;
    }
    uint16_t r16(uint32_t off) {
        if (off == 0x072000 + 0x190) return sram[sram_addr++ & 0x7fff];
        return 0;
    }
    void w16(uint32_t off, uint16_t v) {
        if (off == 0x072000 + 0x190) return void(sram[sram_addr++ & 0x7fff] = v);
        if (off == 0x070c30) return void(cmap_addr = static_cast<uint16_t>(v >> 8 | v << 8));
        other[off] = v;
    }
};

} // namespace emu
