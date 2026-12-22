// Model of the Intel i810 and i815 for host tests, from the register and instruction definitions of Mesa's i810 driver,
// the i810 DRM and X driver of mesa-remeber and Linux i810fb: GTT, fences, the LP ring with the status page, the
// blitter, the 3D engine with two maps and three combiner stages, the VGA registers, VCLK2, DAC, cursor and GPIOA DDC.
// It stands for the documented behaviour, not for a real chip: sample positions, level of detail and precision are
// ideal, the commands run when the driver looks at the ring head, and what the sources leave open is rejected.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/test/ddc_eeprom.h"
#include "drivers/common/test/model.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace emu {

struct Card {
    enum : uint32_t {
        kFence = 0x2000, kPgetbl = 0x2020, kTail = 0x2030, kHead = 0x2034, kStart = 0x2038, kCtl = 0x203c, kHwsPga = 0x2080,
        kGpioA = 0x5010, kVclkM = 0x6008, kVclkN = 0x600a, kVclkDiv = 0x6012, kPte = 0x10000, kPixConf0 = 0x70009,
        kPixConf1 = 0x7000a, kBltCntl = 0x7000c, kCurCntl = 0x70080, kCurBase = 0x70084, kCurPos = 0x70088,
    };
    static constexpr uint32_t kTileW = 128, kTileH = 16; // fence tiles: a choice of the model, the driver must not depend on it

    bool i815 = false;
    std::vector<uint8_t> mem; // GTT space as the CPU sees it through the aperture and the fences
    uint64_t pool_pa = 0;     // bus address of the page behind GTT page 0, the pool pages follow in order
    uint32_t pool_pages = 0;
    uint8_t* hws = nullptr;   // the status page at bus address hws_pa
    uint64_t hws_pa = 0, scratch_pa = 0, gtt_pa = 0;
    std::function<void(const std::string&)> error;
    bool trace = false;
    DdcSlave ddc;

    std::vector<uint8_t> regs = std::vector<uint8_t>(0x80000);
    uint32_t head = 0;
    uint32_t front = 0, front_pitch = 0; // display base and pitch of FRONT_BUFFER_INFO
    bool flipped = false;
    // VGA
    uint8_t sr[256] = {}, cr[256] = {}, gr[256] = {}, ar[32] = {}, dac[256][3] = {}, cursor_dac[8][3] = {}, misc = 0;
    uint8_t sr_i = 0, cr_i = 0, gr_i = 0, ar_i = 0, dac_i = 0, dac_c = 0;
    bool ar_flip = false, retrace = false;
    uint32_t gpio_dir = 0, gpio_val = 0;
    // caches of the engines
    bool render_dirty = false, blit_dirty = false;
    struct Range {
        uint64_t from, to;
    };
    std::vector<Range> drawn;            // written since the last flush of the map cache
    std::map<uint64_t, uint64_t> cached; // content of a map by address and size, since then
    uint64_t dithers = 0, triangles = 0, pixels = 0, fills = 0, blits = 0, expands = 0, kicks = 0, flushes = 0, flips = 0, fence_moves = 0, seqs = 0;

    void fail(const char* f, uint32_t a = 0, uint32_t b = 0) {
        char t[200];
        snprintf(t, sizeof(t), f, a, b);
        error(t);
    }
    uint32_t R(uint32_t off) const { uint32_t v; memcpy(&v, &regs[off], 4); return v; }
    void W(uint32_t off, uint32_t v) { memcpy(&regs[off], &v, 4); }

    // --- registers ---
    uint32_t read32(uint32_t off) {
        if (off + 4 > regs.size() || (off & 3)) return fail("read of register %x", off), 0;
        if (off == kHead) return run(), head;
        if (off == kGpioA) return gpio_read();
        return R(off);
    }
    void write32(uint32_t off, uint32_t v) {
        if (off + 4 > regs.size() || (off & 3)) return fail("write of register %x", off);
        if (off >= kFence && off < kFence + 32) return fence_write((off - kFence) / 4, v);
        if (off >= kPte && off < kPte + 0x10000 && (v & 0xffe)) return fail("page table entry %x", v);
        if (off == kGpioA) return gpio_write(v);
        if (off == kHead) head = v & 0x001ffffc;
        if (off == kCtl && (v & 1) && ((v & 0x1ff000) + 4096) & ((v & 0x1ff000) + 4095)) fail("ring length %x", v);
        W(off, v);
    }
    uint16_t read16(uint32_t off) { return static_cast<uint16_t>(regs[off] | regs[off + 1] << 8); }
    void write16(uint32_t off, uint16_t v) { regs[off] = static_cast<uint8_t>(v), regs[off + 1] = static_cast<uint8_t>(v >> 8); }
    uint8_t read8(uint32_t off) {
        if (off >= 0x3c0 && off < 0x3e0) return vga_in(off);
        return regs[off];
    }
    void write8(uint32_t off, uint8_t v) {
        if (off >= 0x3c0 && off < 0x3e0) return vga_out(off, v);
        if (off >= 0x2000 && off < 0x2100) return fail("byte write of register %x", off);
        regs[off] = v;
    }

    // --- VGA ---
    uint8_t vga_in(uint32_t a) {
        switch (a) {
        case 0x3c1: return ar[ar_i & 31];
        case 0x3c5: return sr[sr_i];
        case 0x3c6: return regs[0x3c6];
        case 0x3cc: return misc;
        case 0x3cf: return gr[gr_i];
        case 0x3d5: return cr[cr_i];
        case 0x3da: ar_flip = false, retrace = !retrace; return retrace ? 8 : 0;
        default: return regs[a];
        }
    }
    void vga_out(uint32_t a, uint8_t v) {
        switch (a) {
        case 0x3c0:
            if (!ar_flip) ar_i = v;
            else ar[ar_i & 31] = v;
            ar_flip = !ar_flip;
            break;
        case 0x3c2: misc = v; break;
        case 0x3c4: sr_i = v; break;
        case 0x3c5: sr[sr_i] = v; break;
        case 0x3c8: dac_i = v, dac_c = 0; break;
        case 0x3c9: // the extended palette holds the cursor colours (i810fb i810_load_cursor_colors)
            if (regs[kPixConf0] & 1) {
                if (dac_i >= 8) fail("extended palette entry %u", dac_i);
                else cursor_dac[dac_i][dac_c] = v;
            } else {
                dac[dac_i][dac_c] = v;
            }
            if (++dac_c == 3) dac_c = 0, ++dac_i;
            break;
        case 0x3ce: gr_i = v; break;
        case 0x3cf: gr[gr_i] = v; break;
        case 0x3d4: cr_i = v; break;
        case 0x3d5:
            if (cr_i <= 7 && (cr[0x11] & 0x80)) break;
            cr[cr_i] = v;
            break;
        default: regs[a] = v;
        }
    }

    // --- GPIOA: direction and value bits with their write masks, the monitor on the lines ---
    bool scl_line() const { return !(gpio_dir & 2) || (gpio_val & 8); }
    bool sda_out() const { return !(gpio_dir & 0x200) || (gpio_val & 0x800); }
    uint32_t gpio_read() const { return gpio_dir | gpio_val | (scl_line() ? 0x10u : 0u) | (sda_out() && ddc.line_sda() ? 0x1000u : 0u); }
    void gpio_write(uint32_t v) {
        if (v & 1) gpio_dir = (gpio_dir & ~2u) | (v & 2);
        if (v & 4) gpio_val = (gpio_val & ~8u) | (v & 8);
        if (v & 0x100) gpio_dir = (gpio_dir & ~0x200u) | (v & 0x200);
        if (v & 0x400) gpio_val = (gpio_val & ~0x800u) | (v & 0x800);
        ddc.update(scl_line(), sda_out());
    }

    // --- memory ---
    // A page the GTT maps: valid, not the scratch page; pool pages where the driver put them
    bool page_ok(uint64_t at) {
        const uint64_t page = at / 4096;
        if (!(R(kPgetbl) & 1) || (R(kPgetbl) & ~0xfffu) != gtt_pa) return fail("GTT %x not enabled", R(kPgetbl)), false;
        if (page >= 16384 || at >= mem.size()) return fail("access beyond the GTT at %x", static_cast<uint32_t>(at)), false;
        const uint32_t pte = R(kPte + static_cast<uint32_t>(page) * 4);
        if (!(pte & 1) || (pte & ~0xfffu) == scratch_pa) return fail("access of unmapped GTT page %x (%x)", static_cast<uint32_t>(page), pte), false;
        if (page < pool_pages && (pte & ~0xfffu) != pool_pa + page * 4096) return fail("pool page %x at %x", static_cast<uint32_t>(page), pte), false;
        return true;
    }
    uint32_t load(uint64_t at, uint32_t n) {
        uint32_t v = 0;
        if (!page_ok(at) || !page_ok(at + n - 1)) return 0;
        memcpy(&v, &mem[at], n);
        return v;
    }
    void store(uint64_t at, uint32_t v, uint32_t n) {
        if (!page_ok(at) || !page_ok(at + n - 1)) return;
        memcpy(&mem[at], &v, n);
    }

    // --- fences: the CPU and the engines see linear rows through them, the pages hold tiles ---
    static uint64_t tiled_at(uint64_t l, uint32_t pitch) { // offset in the pages of linear offset l
        const uint64_t y = l / pitch, x = l % pitch;
        return ((y / kTileH) * (pitch / kTileW) + x / kTileW) * kTileW * kTileH + (y % kTileH) * kTileW + x % kTileW;
    }
    static uint64_t linear_at(uint64_t t, uint32_t pitch) {
        const uint64_t tile = t / (kTileW * kTileH), in = t % (kTileW * kTileH), per = pitch / kTileW;
        return ((tile / per) * kTileH + in / kTileW) * pitch + (tile % per) * kTileW + in % kTileW;
    }
    struct FenceInfo {
        uint64_t start = 0, bytes = 0;
        uint32_t pitch = 0;
    };
    static FenceInfo fence_info(uint32_t v) {
        if (!(v & 1)) return {};
        return {v & 0x03f80000u, uint64_t{512u << 10} << (v >> 8 & 7), 128u << (v >> 4 & 7)};
    }
    void fence_write(uint32_t i, uint32_t v) {
        const uint32_t old = R(kFence + 4 * i);
        if (old == v) return;
        if (v & ~(0x03f80000u | 0x770u | 1u)) return fail("fence %x", v);
        const FenceInfo o = fence_info(old), n = fence_info(v);
        if (v & 1) {
            if (n.start % n.bytes || n.start + n.bytes > mem.size() || (v >> 8 & 7) > 6 || (v >> 4 & 7) > 5) return fail("fence %x", v);
            for (uint32_t k = 0; k < 8; ++k) {
                const FenceInfo f = fence_info(R(kFence + 4 * k));
                if (k != i && f.bytes && f.start < n.start + n.bytes && n.start < f.start + f.bytes) return fail("fences %x and %x overlap", v, R(kFence + 4 * k));
            }
        }
        auto permute = [&](const FenceInfo& f, bool to_tiles) {
            std::vector<uint8_t> was(mem.begin() + static_cast<ptrdiff_t>(f.start), mem.begin() + static_cast<ptrdiff_t>(f.start + f.bytes));
            for (uint64_t l = 0; l < f.bytes; ++l) {
                const uint64_t t = tiled_at(l, f.pitch);
                if (to_tiles) mem[f.start + t] = was[l];
                else mem[f.start + l] = was[t];
            }
        };
        if (o.bytes) permute(o, true);
        W(kFence + 4 * i, v);
        if (n.bytes) permute(n, false);
        ++fence_moves;
    }
    // What the pages hold at at, for the readers that bypass the fences
    uint32_t physical(uint64_t at, uint32_t n) {
        uint32_t v = 0;
        for (uint32_t b = 0; b < n; ++b) {
            uint64_t a = at + b;
            for (uint32_t k = 0; k < 8; ++k)
                if (const FenceInfo f = fence_info(R(kFence + 4 * k)); f.bytes && a >= f.start && a < f.start + f.bytes) a = f.start + linear_at(a - f.start, f.pitch);
            if (!page_ok(a)) return 0;
            v |= uint32_t{mem[a]} << 8 * b;
        }
        return v;
    }
    bool fenced(uint64_t from, uint64_t to) const {
        for (uint32_t k = 0; k < 8; ++k)
            if (const FenceInfo f = fence_info(R(kFence + 4 * k)); f.bytes && from < f.start + f.bytes && f.start < to) return true;
        return false;
    }

    // --- the display: what the CRTC shows ---
    uint32_t pitch_of_crtc() const { return (cr[0x13] | (cr[0x41] & 15) << 8) * 8u; }
    uint32_t start_of_crtc() const { return (cr[0x0d] | cr[0x0c] << 8 | (cr[0x40] & 0x3f) << 16 | cr[0x42] << 22) * 4u; }
    uint32_t base() const { return flipped ? front : start_of_crtc(); }
    uint32_t shown(uint32_t x, uint32_t y, uint32_t cpp) { return physical(base() + uint64_t{y} * pitch_of_crtc() + x * cpp, cpp); }
    uint32_t vclk_khz() {
        const uint32_t m = (read16(kVclkM) & 0x3ff) + 2, n = (read16(kVclkN) & 0x3ff) + 2, p = regs[kVclkDiv] >> 4 & 7;
        return static_cast<uint32_t>(uint64_t{m} * 4 * 24000 / (uint64_t{n} << p));
    }

    // --- ring ---
    void run() {
        const uint32_t ctl = R(kCtl);
        if (!(ctl & 1)) return;
        const uint32_t size = (ctl & 0x1ff000) + 4096, start = R(kStart) & 0x03fffff8, tail = R(kTail) & 0x000ffff8;
        if (R(kTail) & 7 || tail >= size) return fail("ring tail %x", R(kTail));
        if (head == tail) return;
        ++kicks;
        std::vector<uint32_t> dw;
        for (uint32_t h = head; h != tail; h = (h + 4) & (size - 1)) dw.push_back(load(start + h, 4));
        head = tail;
        for (size_t i = 0; i < dw.size();) {
            const uint32_t n = length(dw[i]);
            if (!n) return fail("command %x", dw[i]);
            if (i + n > dw.size()) return fail("command %x of %u dwords past the tail", dw[i], n);
            execute(&dw[i], n);
            i += n;
        }
    }
    static uint32_t length(uint32_t c) {
        switch (c >> 29) {
        case 0: {
            const uint32_t op = c >> 23 & 63;
            if (op == 0x21) return (c & 63) + 2;
            if (op == 0x14 || op == 0x15 || op == 0x16) return 2;
            return op == 0 || op == 2 || op == 3 || op == 4 ? 1 : 0;
        }
        case 2: return (c & 255) + 2;
        case 3: break;
        default: return 0;
        }
        const uint32_t op = c >> 24 & 31;
        if (op <= 0x1c) return 1;
        if (op == 0x1d) return (c & 255) + 2;
        if (op == 0x1f) return (c & 0x3ffff) + 2;
        return 0;
    }
    void execute(const uint32_t* p, uint32_t n) {
        const uint32_t c = p[0];
        if (c >> 29 == 2) return blit(p, n);
        if (c >> 29 == 3) return gfx(p, n);
        switch (c >> 23 & 63) {
        case 0: if (c) fail("instruction %x", c); break;
        case 3: // the flip took place at the retrace
            if ((c & 0x7fffff) != 4) fail("wait for event %x", c);
            break;
        case 4:
            ++flushes;
            render_dirty = blit_dirty = false;
            if (c & 1) drawn.clear(), cached.clear();
            break;
        case 0x14:
            if (p[1] & ~0x03fffff8u || (c & 0x7f) || !(c >> 8 & 0x7fff)) return fail("front buffer %x at %x", c, p[1]);
            front = p[1], front_pitch = (c >> 8 & 0x7fff) * 8, flipped = true, ++flips;
            if (fenced(front, front + 1)) fail("display of a buffer in tiles at %x", front);
            break;
        case 0x15:
        case 0x16: {
            if (p[1] & ~(0x03fff000u | 3u)) return fail("buffer %x", p[1]);
            (c >> 23 & 1 ? dest : zbuf) = p[1], seen |= c >> 23 & 1 ? 1u : 2u;
            break;
        }
        case 0x21:
            if (R(kHwsPga) != hws_pa || (p[1] & ~0xffcu) || n != 3) return fail("status page %x, offset %x", R(kHwsPga), p[1]);
            memcpy(hws + p[1], &p[2], 4), ++seqs;
            break;
        default: fail("instruction %x", c);
        }
    }

    // --- 2D: BR13 rop, depth and pitch; BR14 rows and bytes; BR09 the first destination byte ---
    void blit(const uint32_t* p, uint32_t n) {
        const uint32_t op = p[0] >> 22 & 127, br13 = p[1], rop = br13 >> 16 & 255;
        const uint32_t depth = br13 & 1u << 26 ? br13 >> 24 & 3 : regs[kBltCntl] >> 4 & 3, cpp = depth + 1;
        const uint32_t w = p[2] & 0xffff, h = p[2] >> 16 & 0xffff;
        const int32_t dp = static_cast<int16_t>(br13 & 0xffff);
        const bool rtl = br13 & 1u << 30;
        if (render_dirty) fail("2D operation while the 3D engine writes");
        if (depth > 2 || !w || !h || w > 8192 || h > 4096 || w % cpp) return fail("2D operation %x of %x", br13, p[2]);
        auto dst_at = [&](uint32_t row, uint32_t byte) { return static_cast<uint64_t>(int64_t{p[3]} + int64_t{row} * dp + (rtl ? -int64_t{byte} : int64_t{byte})); };
        auto record = [&] {
            const uint64_t a = dst_at(0, 0), b = dst_at(h - 1, w - 1);
            drawn.push_back({std::min(a, b), std::max(a, b) + 1});
        };
        blit_dirty = true;
        if (op == 0x40 && n == 5) {
            if (rop != 0xf0 || !(br13 >> 31) || rtl || dp <= 0) return fail("colour blit %x", br13);
            ++fills;
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x) store(dst_at(y, x), p[4] >> 8 * (x % cpp) & 255, 1);
            record();
        } else if (op == 0x43 && n == 6) {
            if (rop != 0xcc || br13 >> 31) return fail("source copy %x", br13);
            const int32_t sp = static_cast<int16_t>(p[4] & 0xffff);
            if ((sp < 0) != (dp < 0)) return fail("copy with pitches %x and %x", br13, p[4]);
            ++blits;
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x) // in the order of the engine: overlapping copies see what it wrote
                    store(dst_at(y, x), load(static_cast<uint64_t>(int64_t{p[5]} + int64_t{y} * sp + (rtl ? -int64_t{x} : int64_t{x})), 1), 1);
            record();
        } else if (op == 0x61) {
            const uint32_t px = w / cpp, row = ((px + 7) / 8 + 1) & ~1u, bytes = (row * h + 7) / 8 * 8;
            if (rop != 0xcc || rtl || dp <= 0 || (br13 >> 31)) return fail("immediate colour expansion %x", br13);
            if ((n - 6) * 4 != bytes) return fail("%u dwords of colour expansion for %u bytes", n - 6, bytes);
            const auto* bits = reinterpret_cast<const uint8_t*>(p + 6);
            ++expands;
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < px; ++x) {
                    const uint32_t v = bits[y * row + x / 8] >> (7 - x % 8) & 1 ? p[5] : p[4];
                    for (uint32_t b = 0; b < cpp; ++b) store(dst_at(y, x * cpp + b), v >> 8 * b & 255, 1);
                }
            record();
        } else {
            fail("2D command %x %x", p[0], br13);
        }
    }

    // --- 3D state ---
    uint32_t seen = 0; // DEST, Z, DESTVARS, DRAWRECT, VF, LCS, B1, B2, SDM, ZA, MT, stages, maps
    uint32_t dest = 0, zbuf = 0, dv = 0, dr[4] = {}, sc_en = 0, sc[2] = {}, lcs = 0, b1 = 0, b2 = 0, vf = 0, sdm = 0, za = 0, fog = 0;
    uint32_t mt = 0, mcs[2] = {}, mf[2] = {}, mll[2] = {}, mlc[2] = {}, mi[2][3] = {}, cstage[3] = {}, astage[3] = {}, factor = 0;
    uint32_t stipple = 0, aa = 0;
    static void modify(uint32_t& to, uint32_t v, uint32_t update, uint32_t field) {
        if (v & update) to = (to & ~field) | (v & field);
    }
    static void pairs(uint32_t& to, uint32_t v, std::initializer_list<uint32_t> enables) {
        for (const uint32_t e : enables) modify(to, v, e << 1, e);
    }
    void gfx(const uint32_t* p, uint32_t n) {
        const uint32_t c = p[0], op = c >> 24 & 31;
        switch (op) {
        case 0x00: case 0x01: {
            const uint32_t s = c >> 20 & 3;
            if (s > 2) return fail("stage %x", c);
            if (op == 0) {
                uint32_t& t = cstage[s];
                modify(t, c, 1u << 19, 1u << 18), modify(t, c, 1u << 17, 0x1fu << 12), modify(t, c, 1u << 11, 0x1fu << 6), modify(t, c, 1u << 5, 0x1f);
            } else {
                uint32_t& t = astage[s];
                modify(t, c, 1u << 18, 0x1fu << 13), modify(t, c, 1u << 12, 0x3fu << 6), modify(t, c, 1u << 5, 0x1f);
            }
            seen |= 0x100u << (op * 3 + s);
            return;
        }
        case 0x02:
            modify(lcs, c, 1u << 20, 0xfu << 16), modify(lcs, c, 1u << 15, 7u << 12), modify(lcs, c, 1u << 11, 1u << 10);
            modify(lcs, c, 1u << 9, 1u << 8), modify(lcs, c, 1u << 7, 1u << 6), modify(lcs, c, 1u << 5, 1u << 4), modify(lcs, c, 1u << 3, 7);
            seen |= 1u << 4;
            return;
        case 0x03: pairs(b1, c, {1u << 18, 1u << 16, 1u << 14, 1u << 12, 1u << 10, 1u << 8, 1u << 6, 1u << 4, 1u << 2, 1u}), seen |= 1u << 5; return;
        case 0x04: pairs(b2, c, {1u << 16, 1u << 14, 1u << 12, 1u << 10, 1u << 8, 1u << 2, 1u}), seen |= 1u << 6; return;
        case 0x05: vf = c & 0xffffff, seen |= 1u << 7; return;
        case 0x06: pairs(aa, c, {1u << 12, 1u}); return;
        case 0x07: return;
        case 0x08: modify(sdm, c, 1u << 13, 1u << 12), modify(sdm, c, 1u << 11, 0xfu << 6), modify(sdm, c, 1u << 5, 0xf), seen |= 1u << 14; return;
        case 0x14: modify(za, c, 1u << 22, 0xffu << 14), modify(za, c, 1u << 13, 0xfu << 9), modify(za, c, 1u << 8, 0xff), seen |= 1u << 15; return;
        case 0x15: fog = c & 0xffffff; return;
        case 0x1c: {
            const uint32_t sub = c >> 19 & 31, m = c >> 16 & 1;
            switch (sub) {
            case 0: modify(mt, c, 1u << 15, 0x7fu << 8), modify(mt, c, 1u << 7, 0x7f), seen |= 1u << 16; break;
            case 1: modify(mcs[m], c, 1u << 15, 1u << 14), modify(mcs[m], c, 1u << 7, 3u << 4), modify(mcs[m], c, 1u << 3, 3); break;
            case 2: modify(mf[m], c, 1u << 12, 1u << 10), modify(mf[m], c, 1u << 9, 3u << 6), modify(mf[m], c, 1u << 5, 1u << 3), modify(mf[m], c, 1u << 2, 1); break;
            case 3: modify(mll[m], c, 1u << 13, 0xffu << 5), modify(mll[m], c, 1u << 4, 0xf); break;
            case 4: modify(mlc[m], c, 1u << 10, 3u << 8), modify(mlc[m], c, 1u << 7, 0x7f); break;
            case 0x10: modify(sc_en, c, 2, 1); break;
            default: fail("state %x", c);
            }
            return;
        }
        case 0x1d: break;
        case 0x1f: return draw(c, p + 1, n - 1);
        default: return fail("state %x", c);
        }
        switch (c >> 16 & 255) {
        case 0x00: {
            if (n != 4) return fail("map info of %u dwords", n);
            const uint32_t m = p[1] >> 28;
            if (m > 1) return fail("map %x", p[1]);
            memcpy(mi[m], p + 1, 12), seen |= 1u << (17 + m);
            return;
        }
        case 0x01: factor = p[1]; return;
        case 0x80: memcpy(dr, p + 1, 16), seen |= 1u << 3; return;
        case 0x81: sc[0] = p[1], sc[1] = p[2]; return;
        case 0x83: stipple = p[1]; return;
        case 0x85: dv = p[1], seen |= 1u << 2; return;
        default: return fail("state %x", c);
        }
    }

    // --- textures ---
    struct Map {
        uint64_t base = 0;
        uint32_t pf = 0, pitch = 0, w = 0, h = 0, levels = 1, lod_min = 0;
        bool norm = true, exact = false, fences = false, mag_lin = false, min_lin = false;
        uint32_t wrap_u = 0, wrap_v = 0, mip = 0;
        int32_t bias = 0;
    } map[2];
    static int dim(uint32_t v, uint32_t l) { return std::max(static_cast<int>(v >> l), 1); }
    uint64_t level_at(const Map& t, uint32_t l) const {
        uint64_t o = t.base;
        for (uint32_t i = 0; i < l; ++i) o += uint64_t{t.pitch} * static_cast<uint32_t>(dim(t.h, i));
        return o;
    }
    bool latch(uint32_t m) {
        Map& t = map[m];
        const uint32_t* r = mi[m];
        if (!(seen >> (17 + m) & 1)) return fail("map %u without MAP_INFO", m), false;
        // bit 9 with an X walk only as XvMC uses it, behind fences; bit 10 (Mesa MI1_ENABLE_FENCE_REGS) is not known in use
        if ((r[0] >> 24 & 7) != 2 || (r[0] & (0xfu << 16 | 1u << 10 | 1u << 8 | 0x1f0u))) return fail("map format %x", r[0]), false;
        t.pf = r[0] >> 21 & 3, t.pitch = 8u << (r[0] & 15), t.fences = r[0] >> 9 & 1, t.base = r[2] & ~0xfu;
        t.exact = !(r[1] >> 31), t.norm = mcs[m] >> 14 & 1;
        if (t.exact) t.w = (r[1] & 0x1ff) + 1, t.h = (r[1] >> 16 & 0x1ff) + 1;
        else t.w = 1u << (r[1] & 15), t.h = 1u << (r[1] >> 16 & 15);
        if (t.exact == t.norm || (!t.exact && ((r[1] & 15) > 10 || (r[1] >> 16 & 15) > 10))) return fail("map size %x, coordinates %x", r[1], mcs[m]), false;
        t.wrap_u = mcs[m] & 3, t.wrap_v = mcs[m] >> 4 & 3, t.mip = mf[m] >> 6 & 3, t.mag_lin = mf[m] >> 3 & 1, t.min_lin = mf[m] & 1;
        t.levels = (mll[m] & 15) + 1, t.lod_min = mll[m] >> 5 & 0xff;
        t.bias = static_cast<int32_t>((mlc[m] & 0x7f) << 25) >> 25;
        if (t.wrap_u == 3 || t.wrap_v == 3 || (mf[m] & 1u << 10)) return fail("map %u filter %x", m, mf[m]), false;
        if (t.exact && (t.levels > 1 || t.wrap_u != 2 || t.wrap_v != 2)) return fail("rectangle map with levels or wraps %x", mcs[m]), false;
        if (t.w * 2 > t.pitch) return fail("map pitch %u for %u texels", t.pitch, t.w), false;
        uint64_t hash = 1469598103934665603ull;
        for (uint32_t l = 0; l < t.levels; ++l)
            for (int y = 0; y < dim(t.h, l); ++y)
                for (int x = 0; x < dim(t.w, l); ++x) hash = (hash ^ texel_bits(t, l, x, y, true)) * 1099511628211ull;
        const uint64_t key = t.base | uint64_t{t.levels} << 32 | uint64_t{t.w} << 36 | uint64_t{t.h} << 48 | uint64_t{t.pf} << 60;
        auto [it, fresh] = cached.emplace(key, hash);
        if (!fresh && it->second != hash) return fail("map %u at %x holds older texels in the map cache", m, static_cast<uint32_t>(t.base)), false;
        return true;
    }
    uint32_t texel_bits(const Map& t, uint32_t l, int x, int y, bool cache = false) {
        const uint64_t at = level_at(t, l) + static_cast<uint64_t>(y) * t.pitch + static_cast<uint64_t>(x) * 2;
        for (size_t i = 0; cache && i < drawn.size(); ++i)
            if (at >= drawn[i].from && at < drawn[i].to) return fail("map at %x written without a flush of the map cache", static_cast<uint32_t>(t.base)), 0;
        if (t.fences && !fenced(at, at + 2)) return fail("tiled map at %x outside a fence", static_cast<uint32_t>(at)), 0;
        return t.fences ? load(at, 2) : physical(at, 2);
    }
    Color texel(const Map& t, uint32_t l, int x, int y) {
        const int n[2] = {dim(t.w, l), dim(t.h, l)};
        int v[2] = {x, y};
        for (int i = 0; i < 2; ++i) {
            int& c = v[i];
            const int m = n[i];
            switch (i ? t.wrap_v : t.wrap_u) {
            case 0: c = ((c % m) + m) % m; break;
            case 1: c = ((c % (2 * m)) + 2 * m) % (2 * m), c = c < m ? c : 2 * m - 1 - c; break;
            default: c = std::clamp(c, 0, m - 1); break;
            }
        }
        const uint32_t p = texel_bits(t, l, v[0], v[1]);
        auto f = [p](int shift, int bits) { return (p >> shift & ((1u << bits) - 1)) / static_cast<double>((1u << bits) - 1); };
        switch (t.pf) {
        case 0: return {{f(11, 5), f(5, 6), f(0, 5), 1}};
        case 1: return {{f(10, 5), f(5, 5), f(0, 5), f(15, 1)}};
        case 2: return {{f(8, 4), f(4, 4), f(0, 4), f(12, 4)}};
        default: return {{f(0, 8), f(0, 8), f(0, 8), f(8, 8)}};
        }
    }
    Color filtered(const Map& t, uint32_t l, double s, double u, bool lin) {
        const double x = t.norm ? s * dim(t.w, l) : s, y = t.norm ? u * dim(t.h, l) : u;
        if (!lin) return texel(t, l, static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)));
        const int x0 = static_cast<int>(std::floor(x - 0.5)), y0 = static_cast<int>(std::floor(y - 0.5));
        const double fx = x - 0.5 - x0, fy = y - 0.5 - y0;
        Color r{};
        for (int i = 0; i < 4; ++i) {
            const double wgt = (i & 1 ? fx : 1 - fx) * (i >> 1 ? fy : 1 - fy);
            if (wgt == 0) continue;
            const Color c = texel(t, l, x0 + (i & 1), y0 + (i >> 1));
            for (int k = 0; k < 4; ++k) r.c[k] += c.c[k] * wgt;
        }
        return r;
    }
    // The bias field holds the GL bias plus 0.75 (Mesa i810ComputeLodBias): the model takes that as the hardware's offset
    Color sample(const Map& t, double s, double u, double rho) {
        double lod = std::log2(std::max(rho, 1e-9)) + t.bias / 16.0 - 0.75;
        lod = std::min(std::max(lod, t.lod_min / 16.0), static_cast<double>(t.levels - 1));
        if (lod <= 0 || !t.mip) return filtered(t, 0, s, u, lod <= 0 ? t.mag_lin : t.min_lin);
        if (t.mip == 2) ++dithers; // between two levels in a pattern the sources do not give: the nearest one here
        if (t.mip == 1 || t.mip == 2) return filtered(t, std::min(static_cast<uint32_t>(std::ceil(lod + 0.5) - 1), t.levels - 1), s, u, t.min_lin);
        if (!i815) return fail("linear mipmaps on the i810"), Color{};
        const auto a = static_cast<uint32_t>(std::floor(lod)), b = std::min(a + 1, t.levels - 1);
        const Color p = filtered(t, a, s, u, t.min_lin), q = filtered(t, b, s, u, t.min_lin);
        Color r;
        for (int k = 0; k < 4; ++k) r.c[k] = p.c[k] + (q.c[k] - p.c[k]) * (lod - a);
        return r;
    }

    // --- combiner ---
    Color arg_color(uint32_t a, const Color* src, bool alpha_stage) {
        const uint32_t s = a >> 2 & 7;
        if (s == 2 || (alpha_stage && (s == 4 || (a & 2)))) return fail("argument %x", a), Color{};
        Color v = src[s];
        if (a & 2) v.c[0] = v.c[1] = v.c[2] = v.c[3];
        if (a & 1)
            for (double& k : v.c) k = 1 - k;
        return v;
    }
    double combine(uint32_t op, double a, double b, int k, const Color* src, bool alpha_stage) {
        auto blend = [&](double f) { return a * f + b * (1 - f); };
        switch (op) {
        case 1: return a;
        case 2: return b;
        case 3: return a * b;
        case 4: return 2 * a * b;
        case 5: return 4 * a * b;
        case 6: return a + b;
        case 7: return a + b - 0.5;
        case 8: return blend(src[3].c[3]);
        case 0xa: return blend(src[1].c[3]);
        case 0x10: return blend(src[6].c[3]);
        case 0x11: return blend(src[7].c[3]);
        case 0x12: if (!alpha_stage) return blend(src[6].c[k]); break;
        case 0x13: if (!alpha_stage) return blend(src[7].c[k]); break;
        case 0x14: return a - b;
        default: break;
        }
        fail("combiner operation %x", op);
        return 0;
    }
    // src: one, factor, (accumulator), iterated, specular, current, texel 0, texel 1
    Color stages(Color* src) {
        Color acc{};
        for (uint32_t s = 0; s < 3; ++s) {
            const uint32_t cs = cstage[s], as = astage[s], cop = cs & 0x1f, aop = as & 0x1f;
            if (!cop) { // the stages end; the alpha stage passes what it has
                if (aop != 1 || (as >> 13 & 0x1f) != 0x14) fail("alpha stage %x after the colour stages ended", as);
                break;
            }
            const Color a1 = arg_color(cs >> 12 & 0x1f, src, false), a2 = arg_color(cs >> 6 & 0x1f, src, false);
            const Color b1 = arg_color(as >> 13 & 0x1f, src, true), b2 = arg_color(as >> 6 & 0x1f, src, true);
            Color r;
            for (int k = 0; k < 3; ++k) r.c[k] = sat(combine(cop, a1.c[k], a2.c[k], k, src, false));
            r.c[3] = sat(combine(aop, b1.c[3], b2.c[3], 3, src, true));
            if (cs >> 18 & 1) acc = r;
            else src[5] = r;
        }
        return src[5];
    }

    // --- triangles ---
    struct Vtx {
        double x, y, z, w, u[2], v[2];
        uint32_t argb, spec;
    };
    static double f32(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
    void draw(uint32_t c, const uint32_t* p, uint32_t dwords) {
        if ((seen & 0xff) != 0xff || (seen & 0x1ff00) != 0x1ff00) return fail("triangles before all of the state, %x", seen);
        if (c >> 18 & 31) return fail("primitive %x", c);
        if (blit_dirty) fail("triangles while the blitter writes");
        if ((vf >> 1 & 7) != 2 || !(vf & 1u << 6) || (vf & 1u << 5) || (vf >> 8 & 3) > 2 || (vf & ~0x3feu)) return fail("vertex format %x", vf);
        if (dv != 0x200) return fail("destination variables %x", dv);
        if (aa & 1 || (lcs & 7) != 1 || (lcs & 0x550)) return fail("antialiasing, culling or flat shading, %x", lcs);
        if (b2 & (1u << 14 | 1u << 12 | 1u << 10 | 1u << 8)) return fail("dithering %x", b2);
        if ((b1 & 1u << 8) && !i815) return fail("separate specular on the i810");
        if (b1 & (1u << 14 | 1u << 12 | 1u << 10)) return fail("colour keys or depth bias, %x", b1);
        const uint32_t coords = vf >> 8 & 3, size = 5 + (vf >> 7 & 1) + 2 * coords;
        if (!dwords || dwords % (3 * size)) return fail("%u dwords of triangles with %u per vertex", dwords, size);
        bool tex[2] = {};
        uint32_t tmap[2] = {}, tcoord[2] = {};
        for (uint32_t k = 0; k < 2; ++k) {
            const uint32_t e = mt >> (8 * k) & 0x7f;
            tex[k] = e >> 6 & 1, tmap[k] = e & 7, tcoord[k] = e >> 3 & 7;
            if (tex[k] && (tmap[k] > 1 || tcoord[k] >= coords)) return fail("texel %u of map or coordinates %x", k, tmap[k] | tcoord[k] << 4);
            if (tex[k] && !latch(tmap[k])) return;
        }
        for (uint32_t s = 0; s < 3; ++s)
            for (const uint32_t a : {cstage[s] >> 12 & 0x1f, cstage[s] >> 6 & 0x1f, astage[s] >> 13 & 0x1f, astage[s] >> 6 & 0x1f})
                if ((a >> 2 == 6 && !tex[0]) || (a >> 2 == 7 && !tex[1])) return fail("stage %u reads a texel that is off", s);
        const bool zread = (b1 & 1) || (b2 & 1);
        const uint32_t cw = b2 >> 2 & 1, h = (dr[2] >> 16 & 0xffff) + 1;
        if (cw) drawn.push_back({dest & 0x03fff000u, (dest & 0x03fff000u) + (512ull << (dest & 3)) * h});
        if (b2 & 1) drawn.push_back({zbuf & 0x03fff000u, (zbuf & 0x03fff000u) + (512ull << (zbuf & 3)) * h});
        if (cw || zread) render_dirty = true;
        std::vector<Vtx> v(dwords / size);
        for (Vtx& o : v) {
            o = {};
            o.x = f32(*p++), o.y = f32(*p++), o.z = f32(*p++), o.w = f32(*p++), o.argb = *p++, o.spec = 0xff000000u;
            if (vf >> 7 & 1) o.spec = *p++;
            for (uint32_t i = 0; i < coords; ++i) o.u[i] = f32(*p++), o.v[i] = f32(*p++);
        }
        for (size_t i = 0; i < v.size(); i += 3) triangle(&v[i], tex, tmap, tcoord);
    }
    void triangle(const Vtx* v, const bool* tex, const uint32_t* tmap, const uint32_t* tcoord) {
        ++triangles;
        for (int i = 0; i < 3; ++i)
            if (!(v[i].x >= -1 && v[i].x <= 4096 && v[i].y >= -1 && v[i].y <= 4096 && v[i].w > 0)) return fail("vertex outside of the range");
        auto edge = [](const Vtx& a, const Vtx& b, double x, double y) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); };
        const double area = edge(v[0], v[1], v[2].x, v[2].y);
        if (area == 0) return;
        const int xo = static_cast<int>(dr[3] & 0x7ff), yo = static_cast<int>(dr[3] >> 16 & 0x3ff);
        int lo[2] = {0, 0}, hi[2] = {4095, 4095};
        if (!(dr[0] >> 31))
            for (int i = 0; i < 2; ++i) lo[i] = static_cast<int>(dr[1] >> 16 * i & 0xffff), hi[i] = static_cast<int>(dr[2] >> 16 * i & 0xffff);
        if (sc_en)
            for (int i = 0; i < 2; ++i) lo[i] = std::max(lo[i], static_cast<int>(sc[0] >> 16 * i & 0xffff)), hi[i] = std::min(hi[i], static_cast<int>(sc[1] >> 16 * i & 0xffff));
        lo[0] = std::max(lo[0], static_cast<int>(std::floor(std::min({v[0].x, v[1].x, v[2].x}))) + xo);
        hi[0] = std::min(hi[0], static_cast<int>(std::ceil(std::max({v[0].x, v[1].x, v[2].x}))) + xo);
        lo[1] = std::max(lo[1], static_cast<int>(std::floor(std::min({v[0].y, v[1].y, v[2].y}))) + yo);
        hi[1] = std::min(hi[1], static_cast<int>(std::ceil(std::max({v[0].y, v[1].y, v[2].y}))) + yo);
        auto weights = [&](double x, double y, double* w) {
            for (int i = 0; i < 3; ++i) w[i] = edge(v[(i + 1) % 3], v[(i + 2) % 3], x, y) / area;
        };
        // coordinates with perspective: u * w and w on the screen
        auto coord = [&](double x, double y, uint32_t set, double& s, double& t) {
            double w[3], q = 0;
            weights(x, y, w);
            s = t = 0;
            for (int i = 0; i < 3; ++i) q += w[i] * v[i].w, s += w[i] * v[i].w * v[i].u[set], t += w[i] * v[i].w * v[i].v[set];
            s /= q, t /= q;
        };
        for (int y = lo[1]; y <= hi[1]; ++y)
            for (int x = lo[0]; x <= hi[0]; ++x) {
                const double px = x - xo, py = y - yo; // samples at the integer positions
                double w[3];
                weights(px, py, w);
                bool in = true;
                for (int i = 0; i < 3 && in; ++i) {
                    const Vtx &a = v[(i + 1) % 3], &b = v[(i + 2) % 3];
                    const double ex = (b.x - a.x) * (area > 0 ? 1 : -1), ey = (b.y - a.y) * (area > 0 ? 1 : -1);
                    in = w[i] > 0 || (w[i] == 0 && (ey < 0 || (ey == 0 && ex > 0))); // left and top edges
                }
                if (!in) continue;
                if ((stipple & 1u << 16) && !(stipple >> (4 * (y & 3) + 3 - (x & 3)) & 1)) continue;
                auto byte = [&](uint32_t Vtx::*m, int shift) {
                    double r = 0;
                    for (int i = 0; i < 3; ++i) r += w[i] * ((v[i].*m) >> shift & 255) / 255.0;
                    return sat(r);
                };
                Color src[8] = {};
                src[0] = {{1, 1, 1, 1}}, src[1] = unpack(factor);
                for (int k = 0; k < 4; ++k) src[3].c[k] = byte(&Vtx::argb, k == 3 ? 24 : 16 - 8 * k);
                for (int k = 0; k < 3; ++k) src[4].c[k] = byte(&Vtx::spec, 16 - 8 * k);
                src[5] = src[3];
                const double f = byte(&Vtx::spec, 24);
                for (uint32_t k = 0; k < 2; ++k) {
                    if (!tex[k]) continue;
                    const Map& t = map[tmap[k]];
                    const int qx = x & ~1, qy = y & ~1;
                    double s0, t0, sx, tx, sy, ty, s, u;
                    coord(qx - xo, qy - yo, tcoord[k], s0, t0), coord(qx + 1 - xo, qy - yo, tcoord[k], sx, tx), coord(qx - xo, qy + 1 - yo, tcoord[k], sy, ty);
                    const double kw = t.norm ? t.w : 1, kh = t.norm ? t.h : 1;
                    const double rho = std::max(std::hypot((sx - s0) * kw, (tx - t0) * kh), std::hypot((sy - s0) * kw, (ty - t0) * kh));
                    coord(px, py, tcoord[k], s, u);
                    src[6 + k] = sample(t, s, u, rho);
                }
                Color c = stages(src);
                if (b1 & 1u << 8)
                    for (int k = 0; k < 3; ++k) c.c[k] = sat(c.c[k] + src[4].c[k]);
                if (b1 & 1u << 6) {
                    const Color fc = unpack(fog);
                    if (fog & 0x070303) fail("fog colour %x", fog);
                    for (int k = 0; k < 3; ++k) c.c[k] = c.c[k] * f + fc.c[k] * (1 - f);
                }
                shade(x, y, w[0] * v[0].z + w[1] * v[1].z + w[2] * v[2].z, c);
            }
    }
    static bool compare(uint32_t f, double a, double b) {
        switch (f) {
        case 1: return false;
        case 2: return a < b;
        case 3: return a == b;
        case 4: return a <= b;
        case 5: return a > b;
        case 6: return a != b;
        case 7: return a >= b;
        default: return true;
        }
    }
    void shade(int x, int y, double z, Color c) {
        if (b1 & 1u << 4) {
            if (za & 7) fail("alpha reference %x", za);
            if (!compare(za >> 9 & 15, std::floor(sat(c.c[3]) * 255 + 0.5), za & 0xff)) return;
        }
        const uint32_t zf = lcs >> 16 & 15;
        if (zf < 1 || zf > 8) return fail("depth function %x", lcs);
        if ((b1 & 1) || (b2 & 1)) {
            const uint64_t at = (zbuf & 0x03fff000u) + static_cast<uint64_t>(y) * (512u << (zbuf & 3)) + static_cast<uint64_t>(x) * 2;
            const uint32_t old = load(at, 2), nz = static_cast<uint32_t>(std::floor(sat(z) * 65535 + 0.5));
            if ((b1 & 1) && !compare(zf, nz, old)) return;
            if (b2 & 1) store(at, nz, 2);
        }
        if (!(b2 & 4)) return;
        const uint64_t at = (dest & 0x03fff000u) + static_cast<uint64_t>(y) * (512u << (dest & 3)) + static_cast<uint64_t>(x) * 2;
        const uint32_t dv16 = load(at, 2);
        const Color d{{(dv16 >> 11) / 31.0, (dv16 >> 5 & 63) / 63.0, (dv16 & 31) / 31.0, 1}};
        if (b1 & 1u << 2) {
            const uint32_t sf = sdm >> 6 & 15, df = sdm & 15;
            const double sa = sat(c.c[3]);
            auto factor_of = [&](uint32_t code, int k, bool src_side) -> double {
                switch (code) {
                case 1: return 0;
                case 2: return 1;
                case 3: return c.c[k];
                case 4: return 1 - c.c[k];
                case 5: return sa;
                case 6: return 1 - sa;
                case 9: return d.c[k];
                case 0xa: return 1 - d.c[k];
                case 0xc: return src_side ? sa : 1 - sa;
                case 0xd: return src_side ? 1 - sa : sa;
                default: fail("blend factor %x", code); return 0;
                }
            };
            if (sdm & 1u << 12) fail("monochrome blending %x", sdm);
            for (int k = 0; k < 3; ++k) c.c[k] = sat(c.c[k] * factor_of(sf, k, true) + d.c[k] * factor_of(df, k, false));
        }
        auto q = [](double v, int m) { return static_cast<uint32_t>(std::floor(sat(v) * m + 0.5)); };
        store(at, q(c.c[0], 31) << 11 | q(c.c[1], 63) << 5 | q(c.c[2], 31), 2);
        ++pixels;
    }
};

} // namespace emu
