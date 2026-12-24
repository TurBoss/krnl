// Model of 3dfx Voodoo Graphics (SST-1) and Voodoo2 (CVG) for host tests: the emu::Card pixel pipeline behind their
// register map, PCI initEnable, DACs, frame buffer and texture memory
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// From the Voodoo2 specification r1.16: the address map (section 4), the 3D engine's 32x32 tiles with the video buffer
// offset (5.96), the LFB (9), the texture port and level sizes (10), the triangle registers and the sorted vertices of
// triangleCMD (5.3 to 5.16), status (5.1), the command FIFO packets with the setup unit of packet 3 (11). The DACs as
// linux sstfb drives them. Rejected: writes the chip ignores (fbiInit without initEnable, the PCI FIFO before it is
// enabled), reads of write only memory, unsorted triangles, tLOD and textureMode bits of Banshee.
// Modelled where the documents say nothing: absent memory reads the last value of the memory bus, the TMUs send their
// configuration in place of their output, the texels of a level lie in rows, the 4x4 dither is a Bayer matrix.

#pragma once

#include "drivers/3dfx-voodoo/test/emu.h"
#include <array>

namespace emu {

struct SstCard : Card {
    enum Dac { kNoDac, kIcs, kAtt, kTi } dac = kIcs;
    uint32_t fb_size = 4u << 20;                // installed frame buffer memory, of the 4 MiB the chip addresses
    uint32_t tmu_size[2] = {2u << 20, 2u << 20}; // installed texture memory
    uint32_t tmu_rev = 2;                        // revisions the TMUs report
    std::vector<uint8_t> tmem[2];
    uint16_t bus = 0; // last value on the frame buffer memory bus

    // PCI configuration
    uint32_t init_enable = 0;
    bool vclk = false;
    // DACs
    uint8_t dac_latch = 0;
    uint32_t rmr_reads = 0;
    uint8_t cr0 = 0, dac_index = 0, ind[256] = {};
    uint8_t pll[16][2] = {}, rma = 0, wma = 0, rbyte = 0, wbyte = 0, ics_cmd = 0;
    uint32_t video_khz = 0, gfx_khz = 0;
    uint32_t gamma[33] = {};
    uint32_t front = 0; // colour buffer in the front role
    uint64_t lfb_reads = 0, lfb_writes = 0, tex_writes = 0, swaps = 0;

    // The CPU's view of the LFB in rows of 2048 bytes, FbDev::pixels of the test: CPU writes go to the write buffer of
    // lfbMode before the card touches memory, the read buffer refreshes it once the CPU may look (a status read)
    std::vector<uint8_t> view, last;
    bool viewing = false, stale = true;

    bool cvg() const { return chip == kCvg; }
    void power_on() {
        vram.assign(4u << 20, 0), bus = 0;
        for (uint32_t t = 0; t < 2; ++t) tmem[t].assign(tmu_size[t], 0);
        memset(r3d, 0, sizeof(r3d));
        reg(0x214) = 1u << 1 | 1u << 8; // PCI write wait state, video timing reset
        pll[1][0] = 0x55, pll[7][0] = 0x71, pll[0xb][0] = 0x79;
        view.assign(2048u * 1024u, 0), last = view;
    }
    uint32_t& reg(uint32_t off) { return r3d[0][off / 4]; }

    // --- PCI configuration ---
    uint32_t cfg_read(uint16_t off) {
        if (off == 0x40) return init_enable;
        return fail("configuration read of %x", off), 0;
    }
    void cfg_write(uint16_t off, uint32_t v) {
        if (off == 0x40) init_enable = v & 7;
        else if (off == 0xc0) vclk = true;
        else if (off == 0xe0) vclk = false;
        else if (off != 0x44 && off != 0x48) fail("configuration write of %x", off);
    }
    // fbiInit0 bit 0 switches the relay, fbiInit1 bit 8 resets the video timing and bit 12 blanks
    bool shown() const { return vclk && (reg(0x210) & 1) && !(reg(0x214) & (1u << 8 | 1u << 12)); }
    uint32_t reg(uint32_t off) const { return r3d[0][off / 4]; }

    // --- DACs through dacData ---
    static uint32_t pll_khz(uint32_t m, uint32_t n, uint32_t p) { return 14318u * (m + 2) / ((1u << p) * (n + 2)); }
    void dac_access(uint32_t v) {
        const uint32_t r = v >> 8 & 7;
        const bool rd = v & 1u << 11;
        const uint8_t val = static_cast<uint8_t>(v);
        if (dac == kIcs) {
            if (rd) {
                if (r == 5) {
                    dac_latch = rma == 0xe ? pll[0xe][0] : pll[rma & 15][rbyte];
                    if (rma != 0xe && (rbyte ^= 1) == 0) ++rma;
                } else {
                    dac_latch = r == 6 ? ics_cmd : 0;
                }
                return;
            }
            if (r == 7) rma = val, rbyte = 0;
            else if (r == 4) wma = val, wbyte = 0;
            else if (r == 6) ics_cmd = val;
            else if (r == 5) {
                if (wma == 0xe) {
                    pll[0xe][0] = val;
                } else {
                    pll[wma & 15][wbyte] = val;
                    if ((wbyte ^= 1) == 0) {
                        if (wma == 0) video_khz = pll_khz(pll[0][0], pll[0][1] & 31, pll[0][1] >> 5);
                        if (wma == 0xa) gfx_khz = pll_khz(pll[0xa][0], pll[0xa][1] & 31, pll[0xa][1] >> 5);
                        ++wma;
                    }
                }
            }
            return;
        }
        if (dac == kNoDac) return void(dac_latch = 0);
        const bool indexed = cr0 & 1;
        if (rd) {
            if (r != 2) return void(dac_latch = 0);
            if (indexed) return void(dac_latch = dac_index == 1 ? cr0 : ind[dac_index]);
            ++rmr_reads;
            dac_latch = rmr_reads == 5 ? cr0 : rmr_reads == 6 ? (dac == kAtt ? 0x84 : 0x97) : rmr_reads == 7 ? 0x09 : 0xff;
            return;
        }
        if (r == 0) {
            if (indexed) dac_index = val;
            else rmr_reads = 0;
        } else if (r == 2) {
            if (indexed) {
                if (dac_index == 1) cr0 = val;
                else ind[dac_index] = val;
                video_khz = pll_khz(ind[0x48], ind[0x49] & 63, ind[0x49] >> 6);
                gfx_khz = pll_khz(ind[0x6c], ind[0x6d] & 63, ind[0x6d] >> 6);
            } else if (rmr_reads == 4) {
                cr0 = val, rmr_reads = 0;
            } else {
                rmr_reads = 0;
            }
        }
    }

    // --- frame buffer memory: the 3D engine's 32x32 tiles (spec 5.96), buffer b at b times the video buffer offset ---
    uint32_t tiles_x() const {
        const uint32_t i1 = reg(0x214);
        if (!cvg()) return (i1 >> 4 & 15) << 1;
        return (i1 >> 24 & 1) << 5 | (i1 >> 4 & 15) << 1 | (r3d[0][0x248 / 4] >> 30 & 1);
    }
    // Byte address of pixel x, y of tiles starting at page row0, t tiles across; inv inverts ramSelect bit 1 (aux)
    uint32_t tiled_at(uint32_t row0, uint32_t t, uint32_t x, uint32_t y, bool inv) {
        if (x >= 2048 || y >= 1024) fail("pixel %u,%u outside of the frame buffer", x, y);
        const uint32_t start = ((y >> 5) * t) >> 1;
        const uint32_t off = (!(y & 0x20) || !(t & 1)) ? x >> 6 : (x > 31 ? ((x - 32) >> 6) + 1 : 0);
        const uint32_t row = row0 + start + off, col = (y % 32) << 4 | (x % 32) >> 1;
        const uint32_t sel1 = (!(t & 1) ? (x & 0x20) != 0 : ((x & 0x20) ^ (y & 0x20)) != 0) ^ inv;
        return (row << 12 | col << 3 | sel1 << 2 | (x & 1) << 1) & ((4u << 20) - 1u);
    }
    uint32_t buf_offset() const { return reg(0x218) >> 11 & 0x1ff; }
    uint32_t phys(uint32_t buf, uint32_t x, uint32_t y) {
        if (x >= 1024) fail("pixel %u,%u outside of the frame buffer", x, y);
        return tiled_at(buf * buf_offset(), tiles_x(), x, y, buf == 2);
    }
    uint16_t mem_get(uint32_t a) {
        if (a + 2 > fb_size) return bus;
        return bus = static_cast<uint16_t>(vram[a] | vram[a + 1] << 8);
    }
    void mem_set(uint32_t a, uint16_t v) {
        bus = v, stale = true;
        if (a + 2 > fb_size) return;
        vram[a] = static_cast<uint8_t>(v), vram[a + 1] = static_cast<uint8_t>(v >> 8);
    }
    uint32_t phys_buf(uint32_t role) const { return role == 2 ? 2 : role ? front ^ 1 : front; }
    uint32_t pixel(uint32_t role, uint32_t x, uint32_t y) { return mem_get(phys(phys_buf(role), x, y)); }

    uint32_t draw_role() {
        const uint32_t b = reg(0x110) >> 14 & 3;
        if (b > 1) fail("fbzMode draw buffer %u", b);
        return b & 1;
    }
    uint32_t color_cpp() const override { return 2; }
    uint32_t channel_masks() const override { return 15; }
    void target_check() override {}
    bool persp_only() const override { return false; }
    // tLOD bits 24 and up (mirror and tBig on Banshee, direct writes, swizzles) and split levels are not drawn with
    void combine_check() override {
        for (uint32_t t = 0; t < tmus; ++t) {
            const uint32_t lod = r3d[1 + t][0xc1], mode = r3d[1 + t][0xc0];
            if (lod & (0xffu << 24 | 3u << 18)) fail("tLOD %x of TMU %u", lod, t);
            if (mode >> 31) fail("textureMode %x with seq_8_downld in a draw", mode);
        }
    }
    uint32_t color_get(uint32_t x, uint32_t y, uint32_t) override { return pixel(draw_role(), x, y); }
    void color_set(uint32_t x, uint32_t y, uint32_t v, uint32_t) override { mem_set(phys(phys_buf(draw_role()), x, y), static_cast<uint16_t>(v)); }
    uint32_t aux_get(uint32_t x, uint32_t y, uint32_t) override { return mem_get(phys(2, x, y)); }
    void aux_set(uint32_t x, uint32_t y, uint32_t v, uint32_t) override { mem_set(phys(2, x, y), static_cast<uint16_t>(v)); }
    uint32_t fbz_rejected() const override { return 1u << 3 | 1u << 16 | 1u << 17 | 1u << 18 | 1u << 19 | 1u << 20 | 0xffe00000u | 1u << 1 | 1u << 13; }
    // fbzMode bit 8 dithers, bit 11 with the 2x2 matrix
    uint32_t to_buffer(int x, int y, const Color& c, uint32_t cpp) override {
        if (!(reg(0x110) & 1u << 8)) return Card::to_buffer(x, y, c, cpp);
        static constexpr uint8_t kBayer4[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
        static constexpr uint8_t kBayer2[2][2] = {{0, 2}, {3, 1}};
        const bool two = reg(0x110) & 1u << 11;
        const double m = two ? (kBayer2[y & 1][x & 1] + 0.5) / 4 : (kBayer4[y & 3][x & 3] + 0.5) / 16;
        auto q = [m](double v, int bits) {
            const double n = (1 << bits) - 1, e = std::floor(v * 255 + 0.5) * n / 255;
            return std::min(static_cast<uint32_t>(std::floor(e + m)), static_cast<uint32_t>(n));
        };
        return q(c.c[0], 5) << 11 | q(c.c[1], 6) << 5 | q(c.c[2], 5);
    }

    // The CPU's view and memory: rows of 16-bit pixels, the depth of aux in the ZZ format
    uint32_t lfb_wbuf() const { return (reg(0x114) & 15) == 15 ? 2 : phys_buf(reg(0x114) >> 4 & 3); }
    uint32_t lfb_rbuf() const { return phys_buf(reg(0x114) >> 6 & 3); }
    void view_in() {
        if (!viewing) return;
        for (uint32_t y = 0; y < 1024; ++y) {
            if (!memcmp(&view[y * 2048], &last[y * 2048], 2048)) continue;
            for (uint32_t x = 0; x < 1024; ++x) {
                const uint32_t o = y * 2048 + x * 2;
                if (view[o] == last[o] && view[o + 1] == last[o + 1]) continue;
                const uint32_t lm = reg(0x114);
                lfb_check(lm);
                if (lfb_wbuf() != lfb_rbuf()) fail("CPU write with lfbMode %x: other buffers for reads and writes", lm);
                const bool keep = stale;
                mem_set(phys(lfb_wbuf(), x, y), static_cast<uint16_t>(view[o] | view[o + 1] << 8));
                stale = keep, ++lfb_writes;
                last[o] = view[o], last[o + 1] = view[o + 1];
            }
        }
    }
    void view_out() {
        if (!viewing || !tiles_x() || !stale) return;
        stale = false;
        const uint32_t w = std::min(tiles_x() * 32u, 1024u), h = std::min((reg(0x20c) >> 16 & 0x3ff) ? (reg(0x20c) >> 16 & 0x3ff) : 1024u, 1024u);
        const uint16_t keep = bus;
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                const uint32_t a = phys(lfb_rbuf(), x, y), o = y * 2048 + x * 2;
                const uint16_t v = a + 2 > fb_size ? 0 : static_cast<uint16_t>(vram[a] | vram[a + 1] << 8);
                view[o] = last[o] = static_cast<uint8_t>(v), view[o + 1] = last[o + 1] = static_cast<uint8_t>(v >> 8);
            }
        bus = keep;
    }

    // --- linear frame buffer (spec 9): lfbMode format 565 or ZZ, write and read buffers, no pixel pipeline ---
    void lfb_check(uint32_t lm) {
        const uint32_t fmt = lm & 15;
        if ((fmt != 0 && fmt != 15) || (lm & (1u << 8 | 1u << 13 | 3u << 9 | 1u << 11 | 1u << 12 | 1u << 15 | 1u << 16)) || (lm >> 4 & 3) > 1 || (lm >> 6 & 3) > 2)
            fail("lfbMode %x", lm);
    }
    uint16_t lfb_get(uint32_t x, uint32_t y) {
        const uint32_t lm = reg(0x114);
        lfb_check(lm);
        if (!(reg(0x214) & 1u << 3)) fail("LFB read without fbiInit1 bit 3");
        ++lfb_reads;
        return static_cast<uint16_t>(pixel(lm >> 6 & 3, x, y));
    }
    void lfb_put(uint32_t x, uint32_t y, uint16_t v) {
        const uint32_t lm = reg(0x114);
        lfb_check(lm);
        ++lfb_writes;
        mem_set(phys((lm & 15) == 15 ? 2 : phys_buf(lm >> 4 & 3), x, y), v);
    }
    uint32_t lfb_read32(uint32_t o) {
        if (o & 3) fail("LFB read at %x", o);
        view_in();
        const uint32_t y = o / 2048, x = o % 2048 / 2;
        return lfb_get(x, y) | uint32_t{lfb_get(x + 1, y)} << 16;
    }
    void lfb_write32(uint32_t o, uint32_t v) {
        if (o & 3) fail("LFB write at %x", o);
        view_in();
        const uint32_t y = o / 2048, x = o % 2048 / 2;
        lfb_put(x, y, static_cast<uint16_t>(v)), lfb_put(x + 1, y, static_cast<uint16_t>(v >> 16));
        view_out();
    }
    uint16_t read16(uint32_t off) {
        if (off < 0x400000 || off >= 0x800000 || (off & 1)) return fail("16-bit read at %x", off), 0;
        view_in();
        const uint32_t o = off - 0x400000;
        return lfb_get(o % 2048 / 2, o / 2048);
    }
    void write16(uint32_t off, uint16_t v) {
        if (off < 0x400000 || off >= 0x800000 || (off & 1)) return fail("16-bit write at %x", off);
        view_in();
        const uint32_t o = off - 0x400000;
        lfb_put(o % 2048 / 2, o / 2048, v);
        view_out();
    }

    // --- texture memory (spec 10): level sizes in 8 byte units, texBaseAddr where LOD 0 would start ---
    static uint32_t level_units16(uint32_t lod, uint32_t aspect) {
        static constexpr uint16_t kSize[9][4] = {{1u << 14, 1u << 13, 1u << 12, 1u << 11}, {1u << 12, 1u << 11, 1u << 10, 1u << 9},
                                                 {1u << 10, 1u << 9, 1u << 8, 1u << 7},    {1u << 8, 1u << 7, 1u << 6, 1u << 5},
                                                 {1u << 6, 1u << 5, 1u << 4, 1u << 3},     {1u << 4, 1u << 3, 1u << 2, 1u << 2},
                                                 {1u << 2, 1u << 1, 1u << 1, 1u << 1},     {1, 1, 1, 1}, {1, 1, 1, 1}};
        return kSize[lod][aspect];
    }
    // Byte offset of LOD lod from LOD 0; 8 bit levels take half, a half left over goes to the next level
    static uint32_t level_offset(uint32_t lod, uint32_t aspect, bool bits8) {
        uint32_t halves = 0;
        for (uint32_t i = 0; i < lod; ++i) halves += bits8 ? level_units16(i, aspect) : 2 * level_units16(i, aspect);
        return halves * 4;
    }
    uint32_t tex_addr(uint32_t t, uint32_t lod, uint32_t x, uint32_t y, uint32_t w, uint32_t cpp) {
        const uint32_t* R = r3d[1 + t];
        const uint32_t tlod = R[0xc1];
        if (tlod & (1u << 18 | 1u << 19)) fail("tLOD %x: split levels", tlod);
        const uint32_t base = (R[0xc3] & 0x7ffff) * 8u;
        return (base + level_offset(lod, tlod >> 21 & 3, cpp == 1) + (y * w + x) * cpp) & (tmu_size[t] - 1u);
    }
    uint32_t texel_raw(uint32_t t, uint32_t l, int64_t, uint32_t x, uint32_t y, uint32_t w, uint32_t cpp) override {
        const uint32_t a = tex_addr(t, 8 - l, x, y, w, cpp);
        uint32_t px = 0;
        for (uint32_t i = 0; i < cpp; ++i) px |= uint32_t{tmem[t][(a + i) & (tmu_size[t] - 1u)]} << 8 * i;
        return px;
    }
    // A 32-bit write of the texture port: TMU [22:21], LOD [20:17], T [16:9], S[7:1] [8:2] of 16-bit texels and of 8-bit
    // ones with S[1] 0, S[7:2] [7:2] of 8-bit texels with seq_8_downld (Voodoo2); disabled bytes (packet 5) are kept,
    // texels beyond the level's width too
    void tex_write(uint32_t o, uint32_t v, uint32_t off = 0) {
        const uint32_t t = o >> 21 & 3, lod = o >> 17 & 15, tt = o >> 9 & 255;
        if (o & 3) return fail("texture write at %x", o);
        if (t >= tmus) return; // no such TMU
        const uint32_t* R = r3d[1 + t];
        const uint32_t mode = R[0xc0], tlod = R[0xc1], fmt = mode >> 8 & 15, aspect = tlod >> 21 & 3, wide = tlod >> 20 & 1;
        if (lod > 8) return fail("texture write of LOD %u", lod);
        if (fmt == 15 || (fmt >= 5 && fmt <= 7) || fmt == 14) return fail("texture write of format %u", fmt);
        const uint32_t cpp = fmt < 8 ? 1 : 2;
        const bool seq8 = mode >> 31;
        if (seq8 && (cpp == 2 || chip != kCvg)) return fail("texture write with seq_8_downld: %u-bit texels on chip %d", cpp * 8, static_cast<int>(chip));
        if (cpp == 1 && (seq8 ? (o & 1u << 8) : (o & 1u << 2))) return fail("8-bit texture write at %x", o);
        const uint32_t s = cpp == 1 && seq8 ? (o >> 2 & 63) << 2 : (o >> 2 & 127) << 1;
        const uint32_t l = 8 - lod, lw = wide ? l : (l > aspect ? l - aspect : 0), lh = wide ? (l > aspect ? l - aspect : 0) : l;
        const uint32_t w = 1u << lw, h = 1u << lh;
        if (tt >= h || s >= w) return fail("texel %u,%u outside of the level", s, tt);
        ++tex_writes;
        for (uint32_t i = 0; i < 4 / cpp && s + i < w; ++i) {
            const uint32_t lanes = (cpp == 2 ? 3u : 1u) << (i * cpp);
            if ((off & lanes) == lanes) continue;
            if (off & lanes) return fail("byte disables %x within a texel", off);
            const uint32_t a = tex_addr(t, lod, s + i, tt, w, cpp);
            for (uint32_t b = 0; b < cpp; ++b) tmem[t][(a + b) & (tmu_size[t] - 1u)] = static_cast<uint8_t>(v >> 8 * (i * cpp + b));
        }
    }

    // --- registers ---
    uint32_t read(uint32_t off) override {
        if (off >= 0x800000) return fail("read of write only texture memory at %x", off), 0;
        if (off >= 0x400000) return lfb_read32(off - 0x400000);
        const uint32_t r = off & 0x3fc;
        if (off & 0x200000) return fail("read of %x in the alternate map", off), 0;
        if (r == 0) return view_out(), 0x3fu | 1u << 6 | (hang ? 1u << 7 | 1u << 9 : 0u) | front << 10 | 0xffffu << 12;
        if (r == 0x1e8 && cvg()) return fifo_rd;
        if (r == 0x1f4 && cvg()) return (fifo_wr - fifo_rd) / 4u;
        if ((r == 0x1ec || r == 0x1f0) && cvg()) return fifo_wr - 4u;
        if (r == 0x1f8 && cvg()) return 0;
        if (r == 0x218 && (init_enable & 4)) return dac_latch;
        if (r == 0x21c && (init_enable & 4)) return fail("videoChecksum read"), 0;
        if (r == 0x248) return 0xdeadbeef; // fbiInit6 is write only
        if (r >= 0x1e0 && r <= 0x1f8 && !cvg()) return fail("command FIFO register %x of SST-1", r), 0;
        return r3d[0][r / 4];
    }

    bool init_reg(uint32_t r) const { return (r >= 0x200 && r <= 0x22c && r != 0x204) || (r >= 0x244 && r <= 0x24c); }
    bool fifo_reg(uint32_t r) const { return r >= 0x1e0 && r <= 0x1f8; }
    bool cmdfifo() const { return cvg() && (reg(0x24c) & 1u << 8); }
    // Spec 11.2: with the command FIFO on, the register map takes these alone, other writes are dropped
    bool direct_ok(uint32_t r) const { return fifo_reg(r) || r == 0x200 || (r >= 0x208 && r <= 0x224) || r == 0x22c || (r >= 0x244 && r <= 0x24c); }
    void write(uint32_t off, uint32_t v) override {
        if (off >= 0x800000) return tex_write(off - 0x800000, v);
        if (off >= 0x400000) return lfb_write32(off - 0x400000, v);
        if (off & 0x200000) {
            if (cmdfifo()) return fifo_write(off & 0x1fffff, v);
            return fail("write to %x in the alternate map", off);
        }
        if (cmdfifo() && !direct_ok(off & 0x3fc)) return fail("register %x written directly with the command FIFO on: dropped", off & 0x3fc);
        write_reg(off, v, false);
    }
    void write_reg(uint32_t off, uint32_t v, bool from_fifo) {
        const uint32_t r = off & 0x3fc, chip = off >> 10 & 15;
        if (from_fifo && (init_reg(r) || fifo_reg(r))) return fail("register %x through the command FIFO", r);
        if (fifo_reg(r)) { // written at once like the fbiInit registers
            if (!cvg()) return fail("command FIFO register %x of SST-1", r);
            if (!(init_enable & 1)) return fail("command FIFO register %x written without initEnable", r);
            if (r == 0x1e8) fifo_rd = fifo_wr = v;
            return void(reg(r) = v);
        }
        if (init_reg(r)) {
            if (chip > 1) return fail("init register %x of chip %u", r, chip);
            if (r == 0x22c) return dac_access(v);
            if (r == 0x228) {
                if ((v >> 24 & 63) >= 33) return fail("clutData entry %u", v >> 24 & 63);
                return void(gamma[v >> 24 & 63] = v & 0xffffff);
            }
            if (!(init_enable & 1)) return fail("fbiInit register %x written without initEnable", r);
            if (r >= 0x244 && !cvg()) return fail("fbiInit register %x of SST-1", r);
            if (r == 0x210 && (v & 2) && !hang_forever) hang = false, fifo_rd = fifo_wr; // graphics reset
            reg(r) = v;
            return;
        }
        if (!(init_enable & 2)) return fail("register %x written with the PCI FIFO off", r);
        if (r >= 0x2c0 && r < 0x300 && !cvg()) return fail("blitter register %x of SST-1", r);
        const uint32_t chips = chip ? chip : 7;
        if (chips & 8) return fail("register %x of chip %u", r, chip);
        if (chips & 1) {
            if (command(r, v)) return;
            if (r == 0x114) view_in(), stale = true;
            reg(r) = v;
        }
        for (uint32_t t = 0; t < tmus; ++t)
            if (chips & 2u << t) r3d[1 + t][r / 4] = v;
    }

    // The float registers into the fixed point the chip converts them to
    static double fbits(uint32_t u) {
        float f;
        memcpy(&f, &u, 4);
        return f;
    }
    bool command(uint32_t r, uint32_t v) {
        if (r == 0x080 || r == 0x100) return view_in(), triangle_grad(v, r == 0x100), view_out(), true;
        if (r == 0x120) return true;
        if (r == 0x124) return view_in(), fill(), view_out(), true;
        if (r == 0x128) {
            if (v & ~1u) fail("swapbufferCMD %x", v);
            return view_in(), ++swaps, front ^= 1, stale = true;
        }
        if (r == 0x2f8 && (v & 1u << 31)) return reg(r) = v, view_in(), blit(v), view_out(), true;
        return false;
    }

    // --- fastfillCMD: colour1 into the draw buffer, the depth of zaColor into aux, in the clip rectangle ---
    void fill() {
        ++fastfills;
        const uint32_t fbz = reg(0x110), c = reg(0x148);
        const uint32_t x0 = reg(0x118) >> 16 & 0x3ff, x1 = reg(0x118) & 0x3ff, y0 = reg(0x11c) >> 16 & 0x3ff, y1 = reg(0x11c) & 0x3ff;
        for (uint32_t y = y0; y < y1; ++y)
            for (uint32_t x = x0; x < x1; ++x) {
                if (fbz & 1u << 9) put_color(x, y, to_buffer(static_cast<int>(x), static_cast<int>(y), unpack(c), 2), 2);
                if (fbz & 1u << 10) aux_set(x, y, reg(0x130) & 0xffff, 2);
            }
    }

    // --- blitter (CVG, spec 5.93 to 5.104) ---
    // Address of pixel x, y of the source (src) or destination by bltCommand bits 14/15, bltXYStrides and the bases
    uint32_t blt_at(bool src, uint32_t x, uint32_t y) {
        const uint32_t cmd = reg(0x2f8), strides = reg(0x2c8) >> (src ? 0 : 16), base = reg(src ? 0x2c0 : 0x2c4);
        if (cmd & (src ? 1u << 14 : 1u << 15)) return tiled_at(base & 0x3ff, strides & 0x3f, x, y, strides >> 6 & 1);
        return ((base & 0x3ffff8) + y * (strides & 0xff8) + x * 2) & ((4u << 20) - 1u);
    }
    void blit(uint32_t cmd) {
        ++blits;
        const uint32_t op = cmd & 7, size = reg(0x2e8), c = reg(0x2f0) & 0xffff;
        if (op == 3) { // SGRAM fill of whole pages: starting row and column, rows and columns, one bank
            const uint32_t dst = reg(0x2e4), row0 = dst >> 16 & 0x1ff, col0 = dst & 0x1ff, rows = size >> 16 & 0x1ff, cols = size & 0x1ff;
            for (uint32_t row = row0; row <= row0 + rows; ++row)
                for (uint32_t col = col0; col <= col0 + cols; ++col)
                    for (uint32_t i = 0; i < 4; ++i) mem_set(row << 12 | col << 3 | i << 1, static_cast<uint16_t>(c));
            return;
        }
        if ((op != 0 && op != 2) || (cmd & (0x3fu << 3 | 0xfu << 8 | 1u << 12 | 1u << 16 | 1u << 17))) return fail("bltCommand %x", cmd);
        if (reg(0x2ec) != 0xcccc) return fail("bltRop %x", reg(0x2ec));
        // sizes of 12 bits with sign: |size| + 1 pixels from the start, negative ones toward the left or the top
        auto sext = [](uint32_t v) { return static_cast<int32_t>(v << 20) >> 20; };
        const int32_t sw = sext(size & 0xfff), sh = sext(size >> 16 & 0xfff), w = std::abs(sw) + 1, h = std::abs(sh) + 1;
        const int32_t stepx = sw < 0 ? -1 : 1, stepy = sh < 0 ? -1 : 1;
        if (op == 2 && (sw < 0 || sh < 0)) return fail("rectangle fill of negative size");
        const int32_t dx = reg(0x2e4) & 0x7ff, dy = reg(0x2e4) >> 16 & 0x7ff, sx = reg(0x2e0) & 0x7ff, sy = reg(0x2e0) >> 16 & 0x7ff;
        if (dx + (w - 1) * stepx < 0 || dy + (h - 1) * stepy < 0 || (op == 0 && (sx + (w - 1) * stepx < 0 || sy + (h - 1) * stepy < 0)))
            return fail("blit outside of the frame buffer");
        for (int32_t j = 0; j < h; ++j)
            for (int32_t i = 0; i < w; ++i) {
                const uint32_t v = op == 2 ? c : mem_get(blt_at(true, static_cast<uint32_t>(sx + i * stepx), static_cast<uint32_t>(sy + j * stepy)));
                mem_set(blt_at(false, static_cast<uint32_t>(dx + i * stepx), static_cast<uint32_t>(dy + j * stepy)), static_cast<uint16_t>(v));
            }
    }

    // --- command FIFO (CVG, spec 11): hole counting in frame buffer memory, the words run as written ---
    bool hang = false, hang_forever = false; // the engine stops: busy, the read pointer stands still
    uint32_t fifo_rd = 0, fifo_wr = 0;
    uint64_t fifo_words = 0, jumps = 0;
    uint32_t fifo_base() const { return (reg(0x1e0) & 0x3ff) << 12; }
    uint32_t fifo_end() const { return (reg(0x1e0) >> 16 & 0x3ff) << 12 | 0xfff; }
    uint32_t word(uint32_t a) const { return uint32_t{vram[a]} | uint32_t{vram[a + 1]} << 8 | uint32_t{vram[a + 2]} << 16 | uint32_t{vram[a + 3]} << 24; }
    void fifo_write(uint32_t o, uint32_t v) {
        if (o & 3 || o >= 0x40000) return fail("command FIFO window write at %x", o);
        const uint32_t a = fifo_base() + o;
        if (a > fifo_end() || a + 4 > fb_size) return fail("command FIFO write at %x beyond its end %x", a, fifo_end());
        if (a < 3u * buf_offset() * 4096u) return fail("command FIFO at %x over the colour and aux buffers", a);
        if (a != fifo_wr) return fail("command FIFO write at %x, the next word is %x", a, fifo_wr);
        for (uint32_t i = 0; i < 4; ++i) vram[a + i] = static_cast<uint8_t>(v >> 8 * i);
        fifo_wr = a + 4, ++fifo_words;
        if (!hang) run();
    }
    // The packets that are complete
    void run() {
        while (fifo_rd != fifo_wr) {
            const uint32_t have = (fifo_wr - fifo_rd) / 4, h = word(fifo_rd);
            uint32_t n = 0;
            switch (h & 7) {
            case 0: n = 1; break;
            case 1: n = 1 + (h >> 16); break;
            case 4: n = 1 + static_cast<uint32_t>(__builtin_popcount(h >> 15 & 0x3fff)) + (h >> 29); break;
            case 3: n = 1 + (h >> 6 & 15) * vertex_words(h >> 10 & 0xfff) + (h >> 29); break;
            case 5: n = 2 + (h >> 3 & 0x7ffff); break;
            default: fail("command FIFO packet %x", h); fifo_rd = fifo_wr; return;
            }
            if (have < n) return;
            const uint32_t at = fifo_rd;
            fifo_rd += n * 4;
            packet(at, h);
        }
    }
    void packet(uint32_t at, uint32_t h) {
        auto data = [&](uint32_t i) { return word(at + 4 * (i + 1)); };
        switch (h & 7) {
        case 0:
            if ((h >> 3 & 7) == 3) {
                const uint32_t to = (h >> 6 & 0x7fffff) << 2;
                if (to < fifo_base() || to > fifo_end()) return fail("command FIFO jump to %x", to);
                fifo_rd = fifo_wr = to, ++jumps;
            } else if (h >> 3 & 7) {
                fail("command FIFO packet 0 function %u", h >> 3 & 7);
            }
            return;
        case 1: {
            const uint32_t n = h >> 16, base = (h >> 3 & 0xff) << 2 | (h >> 11 & 15) << 10;
            if (!n) return fail("packet 1 without words");
            for (uint32_t i = 0; i < n; ++i) write_reg(base + (h & 1u << 15 ? 4 * i : 0), data(i), true);
            return;
        }
        case 4: {
            const uint32_t base = (h >> 3 & 0xff) << 2 | (h >> 11 & 15) << 10, mask = h >> 15 & 0x3fff;
            if (!mask) return fail("packet 4 without registers");
            for (uint32_t k = 0, i = 0; k < 14; ++k)
                if (mask >> k & 1) write_reg(base + 4 * k, data(i++), true);
            return;
        }
        case 3: {
            if (h >> 29) return fail("packet 3 with pad words");
            std::vector<uint32_t> w(1 + (h >> 6 & 15) * vertex_words(h >> 10 & 0xfff));
            for (size_t i = 0; i < w.size(); ++i) w[i] = word(at + 4 * static_cast<uint32_t>(i));
            view_in(), draw(w);
            return;
        }
        case 5: {
            const uint32_t n = h >> 3 & 0x7ffff, base = data(0) & 0x1ffffff, space = h >> 30;
            if (!n) return fail("packet 5 without data");
            for (uint32_t i = 0; i < n; ++i) {
                const uint32_t off = (i == 0 ? h >> 26 & 15 : 0) | (i == n - 1 ? h >> 22 & 15 : 0);
                if (space == 2 && !off) lfb_write32(base + 4 * i, data(i + 1));
                else if (space == 3) tex_write(base + 4 * i, data(i + 1), off);
                else return fail("packet 5 space %u, byte disables %x", space, off);
            }
            return;
        }
        }
    }

    // --- triangles of the start and gradient registers ---
    struct Grad {
        double start, dx, dy;
    };
    // Parameter p (r, g, b, z, a, s, t, w) of chip c in units: colours of 12.12, z 20.12, s and t 14.18, w 2.30
    Grad grad(uint32_t c, uint32_t p, bool f) {
        static constexpr double kScale[8] = {4096, 4096, 4096, 4096, 4096, 262144, 262144, 1073741824.0};
        const uint32_t* R = r3d[c];
        auto fixed = [&](uint32_t u) {
            if (p < 3 || p == 4) return static_cast<double>(static_cast<int32_t>(u << 8) >> 8) / kScale[p];
            return static_cast<double>(static_cast<int32_t>(u)) / kScale[p];
        };
        if (f) return {fbits(R[(0xa0 / 4) + p]), fbits(R[(0xc0 / 4) + p]), fbits(R[(0xe0 / 4) + p])};
        return {fixed(R[8 + p]), fixed(R[16 + p]), fixed(R[24 + p])};
    }
    void triangle_grad(uint32_t cmd, bool f) {
        ++triangles, target_check(), combine_check();
        double vx[3], vy[3];
        for (int i = 0; i < 3; ++i) {
            if (f) vx[i] = fbits(reg(0x88 + 8u * i)), vy[i] = fbits(reg(0x8c + 8u * i));
            else vx[i] = static_cast<int16_t>(reg(0x08 + 8u * i)) / 16.0, vy[i] = static_cast<int16_t>(reg(0x0c + 8u * i)) / 16.0;
            vx[i] = std::floor(vx[i] * 16 + 0.5) / 16, vy[i] = std::floor(vy[i] * 16 + 0.5) / 16;
        }
        if (!(vy[0] <= vy[1] && vy[1] <= vy[2])) return fail("triangle vertices not sorted by y");
        const double area = ((vx[0] - vx[1]) * (vy[1] - vy[2]) - (vx[1] - vx[2]) * (vy[0] - vy[1])) / 2;
        if (area == 0) return;
        if ((area < 0) != ((cmd >> 31) != 0)) return fail("triangleCMD sign %x against the area of the vertices", cmd);
        const uint32_t fbz = reg(0x110);
        const bool clip = fbz & 1;
        const int cx0 = clip ? static_cast<int>(reg(0x118) >> 16 & 0x3ff) : 0, cx1 = clip ? static_cast<int>(reg(0x118) & 0x3ff) : 1024;
        const int cy0 = clip ? static_cast<int>(reg(0x11c) >> 16 & 0x3ff) : 0, cy1 = clip ? static_cast<int>(reg(0x11c) & 0x3ff) : 1024;
        const int x0 = std::max(static_cast<int>(std::floor(std::min({vx[0], vx[1], vx[2]}))), cx0);
        const int x1 = std::min(static_cast<int>(std::ceil(std::max({vx[0], vx[1], vx[2]}))), cx1 - 1);
        const int y0 = std::max(static_cast<int>(std::floor(vy[0])), cy0), y1 = std::min(static_cast<int>(std::ceil(vy[2])), cy1 - 1);
        auto edge = [&](int a, int b, double x, double y) { return (vx[b] - vx[a]) * (y - vy[a]) - (vy[b] - vy[a]) * (x - vx[a]); };
        const double sgn = edge(0, 1, vx[2], vy[2]) > 0 ? 1 : -1;
        Grad g[8], tg[2][3];
        for (uint32_t p = 0; p < 8; ++p) g[p] = grad(0, p, f);
        for (uint32_t t = 0; t < tmus; ++t)
            for (uint32_t k = 0; k < 3; ++k) tg[t][k] = grad(1 + t, 5 + k, f);
        const double ax = vx[0], ay = vy[0];
        auto at = [&](const Grad& q, double x, double y) { return q.start + (x - ax) * q.dx + (y - ay) * q.dy; };
        // s and t of TMU t over its w at a point, in texels of the 256 map
        auto coord = [&](uint32_t t, double x, double y, double* o) {
            const double w = r3d[1 + t][0xc0] & 1 ? at(tg[t][2], x, y) : 1.0;
            o[0] = at(tg[t][0], x, y) / w, o[1] = at(tg[t][1], x, y) / w;
        };
        const bool textured = reg(0x104) & 1u << 27;
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                const double px = x + 0.5, py = y + 0.5;
                bool in = true;
                for (int i = 0; i < 3 && in; ++i) {
                    const int a = (i + 1) % 3, b = (i + 2) % 3;
                    const double e = edge(a, b, px, py) * sgn, ex = (vx[b] - vx[a]) * sgn, ey = (vy[b] - vy[a]) * sgn;
                    in = e > 0 || (e == 0 && (ey < 0 || (ey == 0 && ex > 0)));
                }
                if (!in) continue;
                auto col = [&](uint32_t p) { return std::clamp(at(g[p], px, py), 0.0, 255.0) / 255.0; };
                const Color iter{{col(0), col(1), col(2), col(4)}};
                Color tex{};
                if (textured) {
                    Color up{};
                    for (int t = static_cast<int>(tmus) - 1; t >= 0; --t) {
                        const auto u = static_cast<uint32_t>(t);
                        if (r3d[1 + u][0x320 / 4] & 1u << 18) { // the TMU sends its configuration (Glide getTmuConfigData)
                            const uint32_t sel = r3d[1 + u][0x320 / 4] >> 23 & 7;
                            const uint32_t v = sel == 5 ? tmu_rev | tmu_rev << 8 : sel == 0 ? tmu_rev | (tmus > 1 ? 1u << 6 | tmu_rev << 7 : 0u) : 0u;
                            if (u == 0) up = unpack(v);
                            continue;
                        }
                        // one level of detail for 2x2 pixels, as Card::triangle has it
                        double c[2], q[2][2], p[2][2];
                        const int qx = x & ~1, qy = y & ~1;
                        coord(u, px, py, c);
                        coord(u, qx + 0.5, qy + 0.5, q[0]), coord(u, qx + 1.5, qy + 0.5, q[1]);
                        coord(u, qx + 0.5, qy + 0.5, p[0]), coord(u, qx + 0.5, qy + 1.5, p[1]);
                        const double rho = std::max(std::hypot(q[1][0] - q[0][0], q[1][1] - q[0][1]), std::hypot(p[1][0] - p[0][0], p[1][1] - p[0][1]));
                        up = tmu(u, c, rho, up);
                    }
                    tex = up;
                }
                shade(x, y, nullptr, at(g[3], px, py), at(g[7], px, py), iter, tex);
            }
    }
};

} // namespace emu
