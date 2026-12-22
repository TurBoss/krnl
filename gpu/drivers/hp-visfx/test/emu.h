// Model of the HP VISUALIZE-FX for the host test of hp-visfx: the register file with the 0x400000 engine alias, the
// FIFO flow control and window with the packet checks of the Linux validator, the 2D engine on tiled card memory with
// the clip plane gate, host data ports, DMA read back, PLL, DDC, cursor, LUT, and the window coordinate 3D path as
// Mesa's driver programs it (hp-visualize docs; what they leave open is decided as the driver assumes and noted there)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/test/ddc_eeprom.h"
#include "drivers/common/test/model.h"
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace visfxemu {

using emu::Color;
using emu::sat;

constexpr uint32_t kWindow = 0x380000, kWindowSize = 0x8000, kWindowSlack = 0x100, kCommit = 0xe43038;
constexpr uint32_t kStatus = 0x641400, kFree = 0x641440, kBusy = 0x01000000, kFault = 0x08000000;

// The engine blocks below 0xc00000 are aliases of those 0x400000 above (the X ROP word is GL's blend word)
constexpr uint32_t N(uint32_t r) { return r >= 0x8e0000 && r < 0xc00000 ? r + 0x400000 : r; }

// Register ranges of client packets and the kernel holes in them (Linux visfx_submit.c)
struct Range {
    uint32_t s, e;
};
constexpr Range kClient[] = {{0x8e0000, 0x9c3000}, {0x9c3120, 0xa41000}, {0xa4303c, 0xa43040}, {0xa60000, 0xa70000}, {0xa78000, 0xa80000},
                             {0xaa0408, 0xaa040c}, {0xac0000, 0xad0000}, {0xb00000, 0xb40000}, {0xc80000, 0xe40000}, {0xe50000, 0xef0000}};
constexpr Range kHoles[] = {{0x9c2000 + 9 * 0x38, 0x9c3000}, {0x9211f0, 0x921200}, {0x922000, 0x922010}, {0xa41000, 0xa4303c}, {0xa43040, 0xa60000},
                            {0xaa0000, 0xaa0408}, {0xaa040c, 0xab0000}, {0xca8000, 0xca8010}, {0xcb4030, 0xcb4040}};
inline bool client_range(uint32_t reg, uint32_t count) {
    const uint32_t last = reg + 4 * (count - 1);
    if (reg & 3) return false;
    if ((reg >= 0xc80000 && last < 0xca8000) || (reg >= 0xec0000 && last < 0xef0000)) return true;
    for (const Range& h : kHoles) {
        const uint32_t as = h.s >= 0xc00000 ? h.s - 0x400000 : h.s + 0x400000;
        if ((reg < h.e && last >= h.s) || (h.s >= 0x800000 && reg < as + (h.e - h.s) && last >= as)) return false;
    }
    for (const Range& r : kClient)
        if (reg >= r.s && last < r.e) return true;
    return false;
}

inline float f32(uint32_t v) {
    float f;
    memcpy(&f, &v, 4);
    return f;
}
inline uint32_t lane(uint32_t v, uint32_t l) { // byte k (0: highest) from byte field k of the lane word
    uint32_t o = 0;
    for (uint32_t k = 0; k < 4; ++k) o |= (v >> (24 - 8 * ((l >> (6 - 2 * k)) & 3)) & 255) << (24 - 8 * k);
    return o;
}
inline bool compare(uint32_t f, double a, double b) {
    switch (f & 7) {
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

struct Card {
    // configuration
    uint32_t mem_bytes = 64u << 20;
    uint32_t boot_size = 0; // 0x80005c as the firmware left it
    bool wide = true;       // the driver's store width
    bool stuck = false, fault = false, pll_fail = false;
    std::vector<uint8_t> flash = std::vector<uint8_t>(0x80000, 0xff);
    emu::DdcSlave ddc;
    std::function<uint8_t*(uint64_t pa, uint32_t bytes)> dma_mem;
    std::function<void(const std::string&)> error;

    // state
    std::vector<uint8_t> mem;
    std::vector<uint32_t> regs = std::vector<uint32_t>(0x1000000 / 4); // the 16 MB register space
    std::vector<uint32_t> win = std::vector<uint32_t>((kWindowSize + kWindowSlack) / 4);
    std::vector<bool> win_set = std::vector<bool>(win.size());
    uint32_t win_hi = 0;
    int64_t credit = 0;
    uint32_t free_seq = 0;
    uint32_t host_x = 0, host_y = 0, host_col = 0, read_y = 0, read_col = 0;
    bool read_armed = false;
    uint32_t pll_seq[3] = {}, pll_n = 0, pll_khz = 0;
    bool pll_locked = false;
    uint32_t lut[4][256] = {};
    uint32_t cursor[2][128] = {}, cursor_at = 0;
    uint32_t dma_words = 0, dma_off = 0;
    bool interlock = false, rctl_latched = true, tex_committed = true, in_prim = false;
    uint32_t prim = 0;
    struct Vtx {
        double x, y, z, iw;
        Color c;
        double t[4];
    };
    std::vector<Vtx> verts;
    // counters
    uint64_t fills = 0, copies = 0, host_words = 0, reads = 0, dma_blocks = 0, packets = 0, commits = 0, tris = 0, frags = 0, written = 0;

    void init() { mem.assign(mem_bytes, 0), std::fill(regs.begin(), regs.end(), 0u), R(0x2491a0) = mem_bytes >> 25, R(0x80005c) = boot_size; }
    void fail(const char* fmt, ...) __attribute__((format(printf, 2, 3))) {
        char s[300];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(s, sizeof(s), fmt, ap);
        va_end(ap);
        if (error) error(s);
    }
    uint32_t& R(uint32_t reg) { return regs[(N(reg) & 0xfffffc) / 4]; }
    uint32_t Rv(uint32_t reg) { return regs[(N(reg) & 0xfffffc) / 4]; }
    float F(uint32_t reg) { return f32(Rv(reg)); }

    // --- the bus ---
    void charge(int64_t n) {
        if ((credit -= n) < 0) fail("FIFO overrun: %lld entries more than the free count allowed", static_cast<long long>(-credit)), credit = 0;
    }
    void w32(uint32_t off, uint32_t v) {
        if (off >= kWindow && off < kWindow + kWindowSize + kWindowSlack) {
            if (wide) fail("32-bit store to the window at 0x%x with 64-bit stores", off);
            return charge(2), win_word(off - kWindow, v);
        }
        if (off == kCommit) return commit(v);
        if (off >= 0x8e0000 && off < 0xf00000) charge(2);
        write(off, v, true);
    }
    void w64(uint32_t off, uint32_t a, uint32_t b) {
        if (off & 7) fail("doubleword store at 0x%x", off);
        if (off >= kWindow && off < kWindow + kWindowSize + kWindowSlack) {
            if (!wide) fail("64-bit store to the window at 0x%x with 32-bit stores", off);
            return charge(4), win_word(off - kWindow, a), win_word(off - kWindow + 4, b);
        }
        if (off >= 0x8e0000 && off < 0xf00000) charge(4);
        write(off, a, true), write(off + 4, b, true);
    }
    void win_word(uint32_t at, uint32_t v) {
        if (at >= win.size() * 4) return fail("window store at 0x%x", at);
        if (win_set[at / 4]) fail("window word 0x%x stored twice before a commit", at);
        win[at / 4] = v, win_set[at / 4] = true, win_hi = std::max(win_hi, at / 4 + 1);
    }
    uint32_t r32(uint32_t off) {
        switch (off) {
        case kStatus: // idle: the FIFO is empty, as the ROM's sti_reg_write relies on
            if (!stuck && !fault) credit = std::max<int64_t>(credit, 1070);
            return (stuck ? kBusy : 0u) | (fault ? kFault : 0u);
        case kFree: {
            if (stuck) return credit = 0, 0u;
            static constexpr uint32_t kSteps[] = {1100, 4000, 1500, 2600, 1070, 3300};
            credit = kSteps[free_seq++ % 6];
            return static_cast<uint32_t>(credit);
        }
        case 0x8000a0: return Rv(off) | (pll_locked ? 0x01000000u : 0u);
        case 0x8000d4: {
            const uint32_t v = Rv(off);
            const bool scl = v & 2, sda = (v & 1) && ddc.line_sda();
            return (v & 3) | (scl ? 8u : 0u) | (sda ? 4u : 0u);
        }
        default: break;
        }
        if (N(off) >= N(0xa60000) && N(off) < N(0xa68000)) return host_read();
        return Rv(off);
    }
    uint8_t r8(uint32_t off) {
        if (off < flash.size()) return flash[off];
        fail("byte load at 0x%x", off);
        return 0xff;
    }

    // The window's packets as the card takes them; client packets pass the Linux validator
    void commit(uint32_t v) {
        if (v != 0x04000000) fail("window commit word 0x%x", v);
        ++commits;
        bool lead = false;
        for (uint32_t i = 0; i < win_hi;) {
            if (!win_set[i]) {
                fail("window word %u not stored", i);
                break;
            }
            const uint32_t h = win[i];
            if (!h) { // a zero word leads odd packets of 64-bit stores
                if (!wide || (i & 1)) fail("zero word at window word %u", i);
                ++i, lead = true;
                continue;
            }
            const uint32_t count = h >> 27, flags = h >> 24 & 7, reg = h & 0xffffff;
            if (wide && ((i & 1) != lead || ((1 + count) & 1) != lead)) fail("packet 0x%08x at window word %u shares a doubleword", h, i);
            lead = false;
            if (!count || (flags && flags != 2) || i + 1 + count > win_hi || !client_range(reg, count)) {
                fail("packet 0x%08x at window word %u rejected", h, i);
                break;
            }
            ++packets;
            for (uint32_t k = 0; k < count; ++k) write(flags ? reg : reg + 4 * k, win[i + 1 + k], false);
            i += 1 + count;
        }
        std::fill(win_set.begin(), win_set.end(), false), win_hi = 0;
    }

    // --- surfaces in tiles of 64 bytes x 32 rows, n per row ---
    struct Surf {
        uint64_t base;
        uint32_t n, fmt, kind, cpp;
        bool nibbles; // the attribute planes: 4 bits a pixel
    };
    Surf surf(uint32_t bmap) {
        Surf s{uint64_t{bmap >> 17} << 12, bmap >> 5 & 0xfff, bmap >> 2 & 7, bmap & 3, 0, false};
        s.cpp = s.kind == 2 ? 4 : s.kind == 1 ? 2 : 1;
        s.nibbles = bmap == Rv(0x800244);
        if (!s.n) fail("descriptor 0x%08x without a pitch", bmap);
        return s;
    }
    uint8_t* at(const Surf& s, uint32_t x, uint32_t y) {
        const uint32_t bx = s.nibbles ? x / 2 : x * s.cpp;
        const uint64_t a = s.base + (uint64_t{y / 32} * s.n + bx / 64) * 0x800 + (y % 32) * 64 + bx % 64;
        if (bx >= s.n * 64u || a + s.cpp > mem.size()) {
            fail("pixel %u,%u beyond the surface at 0x%llx (%u tiles a row)", x, y, static_cast<unsigned long long>(s.base), s.n);
            return nullptr;
        }
        return &mem[a];
    }
    uint32_t get(const Surf& s, uint32_t x, uint32_t y) {
        const uint8_t* p = at(s, x, y);
        if (!p) return 0;
        if (s.nibbles) return *p >> (x & 1) * 4 & 15;
        uint32_t v = 0;
        memcpy(&v, p, s.cpp);
        return v;
    }
    void put(const Surf& s, uint32_t x, uint32_t y, uint32_t v) {
        uint8_t* p = at(s, x, y);
        if (!p) return;
        ++written;
        if (s.nibbles) *p = static_cast<uint8_t>((*p & ~(15 << (x & 1) * 4)) | (v & 15) << (x & 1) * 4);
        else memcpy(p, &v, s.cpp);
    }
    // The 2D clip rectangle (exclusive maximum) and the clip plane gate of the image buffers, per operation
    struct Clip2d {
        uint32_t x0, y0, x1, y1;
        bool gated;
        Surf plane;
    };
    Clip2d clip2d() {
        const uint32_t a = Rv(0xac1050), b = Rv(0xac1054);
        Clip2d c{a >> 16, a & 0xffff, b >> 16, b & 0xffff, Rv(0x921114) == 0x80000001u, {}};
        if (c.gated) c.plane = surf(Rv(0x92113c));
        return c;
    }
    bool pass(const Clip2d& c, uint32_t x, uint32_t y) {
        return x >= c.x0 && y >= c.y0 && x < c.x1 && y < c.y1 && (!c.gated || (get(c.plane, x, y) & 0x80));
    }
    void check2d(const char* what) {
        if (Rv(0xa00858)) fail("%s with the 3D fragment source 0x%x", what, Rv(0xa00858));
        if (Rv(0x921110)) fail("%s with ROP / blend word 0x%x", what, Rv(0x921110));
        if (Rv(0x8e5800)) fail("%s with texturing on", what);
    }
    uint32_t pix_x() { return Rv(0xa00818) & 0xffff; }
    uint32_t pix_y() { return Rv(0xa00818) >> 16; }

    void fill(uint32_t pos, uint32_t size, bool box) {
        check2d("fill");
        const uint32_t cmd = Rv(0xa00808), x0 = pos >> 16, y0 = pos & 0xffff, w = size >> 16, h = size & 0xffff;
        if (cmd != 0x05000880 && cmd != 0x05020880) return fail("fill with command 0x%x", cmd);
        if (box && h > 0x5f) fail("box of %u rows", h);
        if (Rv(0xb08000)) fail("fill with engine control 0x%x", Rv(0xb08000));
        const Surf d = surf(Rv(0xa008a4));
        const uint32_t pm = Rv(0xa0084c), fg = Rv(0xa0083c), ox = pix_x(), oy = pix_y(), m = d.nibbles ? pm & 15 : pm;
        const Clip2d c = clip2d();
        ++fills;
        for (uint32_t y = y0 + oy; y < y0 + oy + h; ++y)
            for (uint32_t x = x0 + ox; x < x0 + ox + w; ++x)
                if (pass(c, x, y)) put(d, x, y, m == ~0u ? fg : (get(d, x, y) & ~m) | (fg & m));
    }
    void copy(uint32_t size) {
        check2d("copy");
        const uint32_t s = Rv(0xb3c010), t = Rv(0xb3c000), w = size >> 16, h = size & 0xffff;
        const uint32_t sb = Rv(0xa008a8), db = Rv(0xa008a4);
        const Surf src = surf(sb), dst = surf(db);
        if ((Rv(0xa00808) >> 24 & 7) != dst.fmt || (Rv(0xa0080c) >> 24 & 7) != src.fmt) fail("copy formats 0x%x 0x%x", Rv(0xa00808), Rv(0xa0080c));
        if (Rv(0xa0082c) != ~0u) fail("copy mask 0x%x", Rv(0xa0082c));
        const uint32_t sx = s >> 16, sy = s & 0xffff, dx = t >> 16, dy = t & 0xffff;
        if (sb == db && sx < dx + w && dx < sx + w && sy < dy + h && dy < sy + h) fail("overlapping copy: the engine's order is open");
        const uint32_t pm = Rv(0xa0084c);
        const Clip2d c = clip2d();
        ++copies;
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x)
                if (pass(c, dx + x, dy + y)) put(dst, dx + x, dy + y, (get(dst, dx + x, dy + y) & ~pm) | (get(src, sx + x, sy + y) & pm));
    }
    void host_word(uint32_t v) {
        check2d("host data");
        const uint32_t cmd = Rv(0xa00808);
        const Surf d = surf(Rv(0xa008a4));
        if (cmd != 0x40000000u && cmd != d.fmt << 24) fail("host data with command 0x%x", cmd);
        if (d.cpp != 4) fail("host data to a surface of %u bytes a pixel", d.cpp);
        const uint32_t x = pix_x() + host_x + host_col++, y = pix_y() + host_y;
        ++host_words;
        if (!pass(clip2d(), x, y)) return;
        const uint32_t pm = Rv(0xa0084c);
        put(d, x, y, (get(d, x, y) & ~pm) | (lane(v, Rv(0xa4303c)) & pm));
    }
    uint32_t host_read() {
        if (!read_armed) return fail("host data load without a read"), 0u;
        const Surf s = surf(Rv(0xa008a8));
        ++reads;
        return lane(get(s, pix_x() + read_col++, pix_y() + read_y), Rv(0xaa0408));
    }
    void dma_read(uint32_t pos) {
        const uint32_t size = Rv(0xb3c008), w = size >> 16, h = size & 0xffff, x0 = pos >> 16, y0 = pos & 0xffff;
        const uint32_t lo = Rv(0x2d4074), end = Rv(0x2d4078);
        if (!(lo & 1) || !(end & 1) || Rv(0x254874) != lo || Rv(0x254870) != Rv(0x2d4070)) return fail("DMA window off");
        if (w * h + 3 != dma_words || dma_off + 4 * dma_words > 0x8000) return fail("DMA block of %u words for %ux%u", dma_words, w, h);
        const uint64_t pa = uint64_t{Rv(0x2d4070)} << 32 | (lo & ~0xfffu);
        if (pa + dma_off + 4 * dma_words > (uint64_t{Rv(0x2d4070)} << 32 | (end & ~0xfffu)) + 0x1000) return fail("DMA beyond the window");
        uint8_t* p = dma_mem ? dma_mem(pa + dma_off, 4 * dma_words) : nullptr;
        if (!p) return fail("DMA to 0x%llx", static_cast<unsigned long long>(pa + dma_off));
        const Surf s = surf(Rv(0xa008a8));
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                const uint32_t v = get(s, x0 + x, y0 + y);
                const uint8_t be[4] = {static_cast<uint8_t>(v >> 24), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v)};
                memcpy(p + 4 * (y * w + x), be, 4);
            }
        ++dma_blocks;
    }
    void dma_done() {
        uint8_t* p = dma_mem ? dma_mem(uint64_t{Rv(0x2d4070)} << 32 | (Rv(0x2d4074) & ~0xfffu), 0x8000) : nullptr;
        if (!p) return;
        for (uint32_t k = dma_words - 3; k < dma_words; ++k) {
            const uint8_t be[4] = {0, 0, 0, 2};
            memcpy(p + dma_off + 4 * k, be, 4);
        }
        dma_words = 0;
    }

    // --- registers ---
    static bool bracketed(uint32_t r) {
        return r == 0x800040 || r == 0x800244 || r == 0x800320 || r == 0x800270 || r == 0x800324 || r == 0x800240 || r == 0x800268 || r == 0x800260;
    }
    static bool timing(uint32_t r) { return r == 0x800048 || r == 0x800058 || r == 0x80005c || r == 0x800060 || r == 0x800068 || r == 0x8000a0; }
    void write(uint32_t reg, uint32_t v, bool direct) {
        const uint32_t r = N(reg);
        const bool latched = Rv(0x800040) & 0x02000000;
        if (bracketed(r) && !latched && Rv(0x24b00c) != 0x02000000) fail("0x%x written without the video bracket", r);
        if (timing(r) && !latched) fail("timing register 0x%x written while the timing generator runs", r);
        if (r >= N(0xa60000) && r < N(0xa68000)) return host_word(v);
        if (r >= 0xce5000 && r < 0xce6000 && r != 0xce5860) tex_committed = false;
        if (r == 0xd20420 || r == 0xd21140) tex_committed = false;
        R(r) = v;
        switch (r) {
        case N(0xb2c804): return fill(Rv(0xb2c800), v, true);
        case N(0xb24800): return fill(Rv(0xb3c000), v, false);
        case N(0xb3cc08): return copy(v);
        case N(0xb3cc10):
            if ((Rv(0xa00808) >> 16 & 0x30) != 0x30) return fail("rectangle start at the source alias without a DMA read");
            return dma_read(v);
        case N(0xac1000): host_x = v & 0xffff, host_y = v >> 16, host_col = 0; return;
        case N(0xac1004): read_y = v >> 16, read_col = 0, read_armed = false; return;
        case N(0xa0085c): read_armed = true; return;
        case N(0xaa007c): dma_words = v >> 18, dma_off = v & 0x3fffc; return;
        case N(0xaa0080):
            if (v == 4) dma_done();
            return;
        case 0x8000a0: return pll(v);
        case 0x8000d4:
            if (!(Rv(0x800044) & 1u << 9)) fail("DDC lines without VMS in B2_CFG");
            return ddc.update(v & 2, v & 1);
        case 0x800024: lut[Rv(0x800020) >> 12 & 3][Rv(0x800020) & 255] = v; return;
        case 0x400004: cursor_at = v; return;
        case 0x400008:
            if (cursor_at + 1 > 256) return fail("cursor data beyond the planes");
            cursor[cursor_at / 128][cursor_at % 128] = v, ++cursor_at;
            return;
        case 0xcb0020:
            if (!interlock) fail("primitive without the interlock");
            if (!rctl_latched) fail("primitive without the rasterizer control latch");
            if (in_prim) fail("primitive inside a primitive");
            interlock = false, in_prim = true, prim = v, verts.clear();
            return;
        case 0xca0800:
            if (v != 0xdeadbeef) fail("primitive end word 0x%x", v);
            if (verts.size() % 3) fail("%zu vertices left at the end", verts.size());
            in_prim = false;
            return;
        case 0xee231c: interlock = true; return;
        case 0xe0040c: rctl_latched = false; return;
        case 0xe00120: rctl_latched = v == 2; return;
        case 0xe00850:
            if (v == 1 && Rv(0xce5860) == 0) tex_committed = true;
            return;
        case 0xca2208:
        case 0xca320c: return vertex(r == 0xca320c);
        default: break;
        }
        (void)direct;
    }
    void pll(uint32_t v) {
        pll_seq[pll_n++ % 3] = v;
        if (pll_n % 3) return void(pll_locked = false);
        const uint32_t p0 = pll_seq[0], p1 = pll_seq[1];
        if (v != (p0 | 0x10000) || (p1 & 0xffff0000u) != 0x00520000u || (p0 & 0xffff0000u) != 0x00520000u) return fail("PLL sequence %x %x %x", p0, p1, v);
        const uint32_t m = (p1 >> 8 & 0xff) + 1, n = (p1 & 0xff) + 1;
        pll_khz = 20250 * m / n, pll_locked = !pll_fail && pll_khz >= 20000 && pll_khz <= 220000;
    }

    // --- 3D, window coordinates ---
    void vertex(bool four) {
        if (!in_prim) return fail("vertex outside a primitive");
        const uint32_t p = four ? 0xca3200 : 0xca2200;
        const double in[4] = {F(p), F(p + 4), F(p + 8), four ? F(p + 12) : 1.0};
        double o[4];
        for (int i = 0; i < 4; ++i) {
            o[i] = 0;
            for (int k = 0; k < 4; ++k) o[i] += F(0xc80340 + 4 * (4 * k + i)) * in[k];
        }
        if (o[3] <= 0) return fail("vertex with w %g", o[3]);
        Vtx v{o[0] / o[3], o[1] / o[3], o[2] / o[3], 1 / o[3], {{F(0xca3100), F(0xca3104), F(0xca3108), F(0xca310c)}}, {}};
        for (int k = 0; k < 4; ++k) v.t[k] = F(0xca3040 + 4 * k);
        verts.push_back(v);
        if (prim != 4) return fail("primitive %u", prim);
        if (verts.size() % 3 == 0) triangle(&verts[verts.size() - 3]);
    }
    struct Tex {
        uint32_t lw, lh, k0, levels, min, wrap_s, wrap_t, border;
        bool mag_lin;
        float scale[2];
    };
    bool tex_on() { return Rv(0xe00404) & 1u << 28; }
    void check3d(Tex& t) {
        if (Rv(0xa00808) != 0x80070000u) fail("3D with command 0x%x", Rv(0xa00808));
        if (Rv(0xa008a4) != (Rv(0xa008a0) & ~3u)) fail("destination 0x%x for descriptor 0x%x", Rv(0xa008a4), Rv(0xa008a0));
        if (Rv(0xac1050) != 0 || Rv(0xac1054) != 0x7fff7fffu) fail("3D with a 2D clip");
        if (Rv(0x920818) != Rv(0xa00818)) fail("ORIGIN3D 0x%x for the pixel offset 0x%x", Rv(0x920818), Rv(0xa00818));
        if (Rv(0xe00404) & 1u << 22) fail("card fog in the window path");
        const uint32_t zm = Rv(0xd0120c);
        if (zm != 0xffffff00u && zm != 0x100) fail("ZMAX 0x%x", zm);
        if (zm == 0x100 && Rv(0x921108) != 0x100) fail("clear word 0x%x without depth", Rv(0x921108));
        if (zm != 0x100 && surf(Rv(0x92113c)).n != surf(Rv(0xa008a0)).n) fail("depth pitch %u for colour %u", surf(Rv(0x92113c)).n, surf(Rv(0xa008a0)).n);
        const uint32_t d = Rv(0xd21120), f = d >> 28 & 7;
        if (!(Rv(0xd21110) & 1u << 28)) {
            const bool dw = d & 1u << 20, b9 = dw ? f != 2 : (f == 0 || f == 7), b8 = f != 5;
            if (!(d & 1u << 9) != !b9 || !(d & 1u << 8) != !b8) fail("depth word 0x%x: bits 9 / 8", d);
        }
        if (Rv(0xcb0008) & (3u << 25)) fail("culling on the card");
        if (!tex_on()) {
            if (Rv(0xa00858) != 0x94) fail("fragment source 0x%x untextured", Rv(0xa00858));
            return;
        }
        if (!tex_committed) fail("texture state without the closing commit pair");
        const uint32_t p = Rv(0xce5810), fr = Rv(0xce5850);
        if (Rv(0xa00858) != fr) fail("fragment source 0x%x for texture word 0x%x", Rv(0xa00858), fr);
        if ((p >> 23 & 3) != 1 || !(p & 1u << 22) || (fr >> 28 & 3) != 2 || !(Rv(0xce5800) & 1) || !(Rv(0xe0040c) & 1u << 23)) fail("texture words %x %x", p, fr);
        t.lw = fr >> 8 & 15, t.lh = fr >> 4 & 15, t.k0 = std::max(t.lw, t.lh), t.levels = (Rv(0xce5060) >> 24 & 31) + 1;
        if ((fr >> 24 & 15) && (fr >> 24 & 15) != t.k0) fail("texture word 0x%x: largest size", fr);
        if (!(fr & 1u << 30) != (1u << t.lw < 1024)) fail("texture word 0x%x: wide bit", fr);
        if (t.levels > t.k0 + 1) fail("%u levels of a texture of 2^%u", t.levels, t.k0);
        t.min = p >> 19 & 7, t.mag_lin = p & 1u << 18, t.wrap_s = p >> 8 & 7, t.wrap_t = p >> 5 & 7, t.border = Rv(0xce5650);
        t.scale[0] = F(0xc803b4), t.scale[1] = F(0xc803b8);
        if (t.min > 5) fail("minification filter %u", t.min);
    }
    void triangle(const Vtx* v) {
        Tex t{};
        check3d(t);
        ++tris;
        const double ox = Rv(0xa00818) & 0xffff, oy = Rv(0xa00818) >> 16;
        double X[3], Y[3];
        for (int i = 0; i < 3; ++i) X[i] = std::round(v[i].x * 16) / 16 + ox, Y[i] = std::round(v[i].y * 16) / 16 + oy;
        const double area = (X[1] - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (Y[1] - Y[0]);
        if (area == 0) return;
        const double box[4] = {F(0xc803c8), F(0xc803cc), F(0xc803d0), F(0xc803d4)};
        const uint32_t s0 = Rv(0xe00900), s1 = Rv(0xe00904);
        const int x0 = std::max<int>(static_cast<int>(std::floor(std::min({X[0], X[1], X[2]}))), static_cast<int>(s0 >> 16));
        const int x1 = std::min<int>(static_cast<int>(std::ceil(std::max({X[0], X[1], X[2]}))), static_cast<int>(s1 >> 16) - 1);
        const int y0 = std::max<int>(static_cast<int>(std::floor(std::min({Y[0], Y[1], Y[2]}))), static_cast<int>(s0 & 0xffff));
        const int y1 = std::min<int>(static_cast<int>(std::ceil(std::max({Y[0], Y[1], Y[2]}))), static_cast<int>(s1 & 0xffff) - 1);
        auto edge = [&](int a, int b, double px, double py) { return (X[b] - X[a]) * (py - Y[a]) - (Y[b] - Y[a]) * (px - X[a]); };
        auto top_left = [&](int a, int b) { // y down: top edges run left, left edges run up (for area > 0)
            const double dx = X[b] - X[a], dy = Y[b] - Y[a];
            return area > 0 ? (dy < 0 || (dy == 0 && dx > 0)) : (dy > 0 || (dy == 0 && dx < 0));
        };
        auto bary = [&](double px, double py, double* l) {
            l[0] = edge(1, 2, px, py) / area, l[1] = edge(2, 0, px, py) / area, l[2] = edge(0, 1, px, py) / area;
        };
        auto uv = [&](double px, double py, double* o) { // texel coordinates of level 0, perspective
            double l[3], q = 0, s[4] = {};
            bary(px, py, l);
            for (int i = 0; i < 3; ++i) {
                q += l[i] * v[i].iw;
                for (int k = 0; k < 4; ++k) s[k] += l[i] * v[i].iw * v[i].t[k];
            }
            const double w = s[3] != 0 ? 1 / s[3] : 0, mx = std::ldexp(1.0, static_cast<int>(t.k0));
            (void)q;
            o[0] = s[0] * w * t.scale[0] * mx, o[1] = s[1] * w * t.scale[1] * mx;
        };
        const bool flat = Rv(0xcb0018) & 1u << 20;
        for (int py = y0; py <= y1; ++py)
            for (int px = x0; px <= x1; ++px) {
                const double cx = px, cy = py;
                bool in = true;
                for (int e = 0; e < 3 && in; ++e) {
                    const int a = e, b = (e + 1) % 3;
                    const double ev = edge(a, b, cx, cy) * (area > 0 ? 1 : -1);
                    in = ev > 0 || (ev == 0 && top_left(a, b));
                }
                if (!in || cx - ox < box[0] || cx - ox > box[1] || cy - oy < box[2] || cy - oy > box[3] || px < 0 || py < 0) continue;
                double l[3];
                bary(cx, cy, l);
                Color c;
                for (int k = 0; k < 4; ++k) c.c[k] = sat(flat ? v[2].c.c[k] : l[0] * v[0].c.c[k] + l[1] * v[1].c.c[k] + l[2] * v[2].c.c[k]);
                const double z = l[0] * v[0].z + l[1] * v[1].z + l[2] * v[2].z;
                if (tex_on()) {
                    double u[2], dx[2], dy[2];
                    const double qx = px & ~1, qy = py & ~1;
                    uv(cx, cy, u), uv(qx, qy, dx), uv(qx + 1, qy, dy);
                    double e1[2];
                    uv(qx, qy + 1, e1);
                    const double dux = dy[0] - dx[0], dvx = dy[1] - dx[1], duy = e1[0] - dx[0], dvy = e1[1] - dx[1];
                    const double r2 = std::max(dux * dux + dvx * dvx, duy * duy + dvy * dvy);
                    c = texenv(c, sample(t, u[0], u[1], r2 > 0 ? 0.5 * std::log2(r2) : -128));
                }
                shade(static_cast<uint32_t>(px), static_cast<uint32_t>(py), c, z);
            }
    }
    Color texel(const Tex& t, uint32_t level, int x, int y) {
        const int w = std::max(1 << t.lw >> level, 1), h = std::max(1 << t.lh >> level, 1);
        auto wrap = [](int c, int n, uint32_t mode) {
            switch (mode) {
            case 2: return ((c % n) + n) % n;
            case 6: return std::clamp(c, 0, n - 1);
            case 4:
            case 5: return c; // outside: the border
            default: return c;
            }
        };
        if (t.wrap_s != 2 && t.wrap_s != 4 && t.wrap_s != 5 && t.wrap_s != 6) fail("wrap mode %u", t.wrap_s);
        x = wrap(x, w, t.wrap_s), y = wrap(y, h, t.wrap_t);
        if (x < 0 || y < 0 || x >= w || y >= h) return emu::unpack(t.border);
        const uint32_t k = t.k0 - level;
        return emu::unpack(get(surf(Rv(0xce5300 + 4 * k)), static_cast<uint32_t>(x), static_cast<uint32_t>(y)));
    }
    Color filter(const Tex& t, uint32_t level, double u, double v, bool lin) {
        const double w = std::max(1 << t.lw >> level, 1), h = std::max(1 << t.lh >> level, 1);
        double x = u / std::ldexp(1.0, static_cast<int>(level)), y = v / std::ldexp(1.0, static_cast<int>(level));
        if (t.wrap_s == 5) x = std::clamp(x, 0.0, w);
        if (t.wrap_t == 5) y = std::clamp(y, 0.0, h);
        if (!lin) return texel(t, level, static_cast<int>(std::floor(x)) - (t.wrap_s == 5 && x == w), static_cast<int>(std::floor(y)) - (t.wrap_t == 5 && y == h));
        const int i0 = static_cast<int>(std::floor(x - 0.5)), j0 = static_cast<int>(std::floor(y - 0.5));
        const double fx = x - 0.5 - i0, fy = y - 0.5 - j0;
        Color r{};
        for (int i = 0; i < 4; ++i) {
            const Color c = texel(t, level, i0 + (i & 1), j0 + (i >> 1));
            for (int k = 0; k < 4; ++k) r.c[k] += c.c[k] * (i & 1 ? fx : 1 - fx) * (i >> 1 ? fy : 1 - fy);
        }
        return r;
    }
    Color sample(const Tex& t, double u, double v, double lod) {
        if (lod <= 0 || t.min <= 1) return filter(t, 0, u, v, lod <= 0 ? t.mag_lin : t.min == 1);
        const double top = t.levels - 1.0, l = std::min(lod, top);
        const bool lin = t.min == 3 || t.min == 5;
        if (t.min == 2 || t.min == 3) return filter(t, static_cast<uint32_t>(l <= 0.5 ? 0 : std::min(std::ceil(l + 0.5) - 1, top)), u, v, lin);
        const auto a = static_cast<uint32_t>(std::floor(l)), b = std::min(a + 1, t.levels - 1);
        const Color p = filter(t, a, u, v, lin), q = filter(t, b, u, v, lin);
        Color r;
        for (int k = 0; k < 4; ++k) r.c[k] = p.c[k] + (q.c[k] - p.c[k]) * (l - a);
        return r;
    }
    // The four environments of format code 1 (visfx_env_tables.h), found by their fields
    Color texenv(const Color& f, const Color& t) {
        static constexpr uint32_t kMask[4] = {0x33003300, 0x33303370, 0x33303370, 0x33003370}, kVal[4] = {0x01000100, 0x13101310, 0x13103210, 0x00003150};
        const uint32_t e = Rv(0xd20420);
        int mode = -1;
        for (int m = 0; m < 4; ++m)
            if ((e & kMask[m]) == kVal[m]) {
                if (mode >= 0) fail("texture environment 0x%x of two modes", e);
                mode = m;
            }
        const Color cc = emu::unpack(Rv(0xd21140));
        Color r = f;
        for (int k = 0; k < 4; ++k) switch (mode) {
            case 0: r.c[k] = t.c[k]; break;
            case 1: r.c[k] = f.c[k] * t.c[k]; break;
            case 2: r.c[k] = k == 3 ? f.c[3] * t.c[3] : f.c[k] * (1 - t.c[k]) + cc.c[k] * t.c[k]; break;
            case 3: r.c[k] = k == 3 ? f.c[3] : f.c[k] * (1 - t.c[3]) + t.c[k] * t.c[3]; break;
            default: return fail("texture environment 0x%x", e), f;
            }
        return r;
    }
    static uint32_t pack(const Color& c) {
        auto u = [](double v) { return static_cast<uint32_t>(sat(v) * 255 + 0.5); };
        return u(c.c[3]) << 24 | u(c.c[0]) << 16 | u(c.c[1]) << 8 | u(c.c[2]);
    }
    void shade(uint32_t x, uint32_t y, Color c, double z) {
        const Surf gs = surf(Rv(0x92113c));
        const uint32_t gw = get(gs, x, y);
        if (!(gw & 0x80)) return;
        const uint32_t rena = Rv(0xe00404), oy = Rv(0xa00818) >> 16;
        if ((rena & 1u << 10) && !(Rv(0xd20480 + 4 * ((oy - y) & 31)) >> (31 - (x & 31)) & 1)) return;
        ++frags;
        if (rena & 1u << 16) {
            const uint32_t a = Rv(0xd21128), a8 = static_cast<uint32_t>(sat(c.c[3]) * 255 + 0.5);
            if (!compare(a >> 16 & 7, a8 * 256.0, a & 0xffff)) return;
        }
        const uint32_t bw = Rv(0xd21110), dw = Rv(0xd21120), sw = Rv(0xd21124);
        if (Rv(0xd0120c) == 0xffffff00u) {
            uint32_t word = gw;
            if (Rv(0x9211d8) == 0xff0a0000u && (word & 0x70) != (Rv(0x921108) & 0x70)) word = Rv(0x921108);
            const double r0 = F(0xc803c0), r1 = F(0xc803c4);
            const uint32_t oz = word >> 8, os = word & 15;
            const uint32_t nz = static_cast<uint32_t>(std::clamp(std::round(std::clamp(z, std::min(r0, r1), std::max(r0, r1))), 0.0, 16777215.0));
            const bool st = bw & 1u << 28, sp = !st || compare(sw >> 16, (sw & 15) & (sw >> 8 & 15), os & (sw >> 8 & 15));
            const bool zp = !(bw & 1u << 27) || compare(dw >> 28, nz, oz);
            uint32_t ns = os;
            if (st) {
                const uint32_t op = !sp ? sw >> 28 : !zp ? sw >> 24 & 15 : sw >> 20 & 15;
                switch (op) {
                case 0: ns = 0; break;
                case 1: break;
                case 2: ns = sw & 15; break;
                case 3: ns = std::min(os + 1, 15u); break;
                case 4: ns = os ? os - 1 : 0; break;
                case 5: ns = ~os & 15; break;
                default: fail("stencil operation %u", op);
                }
                ns = (ns & dw & 15) | (os & ~dw & 15);
            }
            const uint32_t wz = sp && zp && (dw & 1u << 20) ? nz : oz;
            put(gs, x, y, wz << 8 | 0x80 | (word & 0x70) | ns);
            if (!sp || !zp) return;
        }
        const Surf cs = surf(Rv(0xa008a0));
        const uint32_t old = get(cs, x, y);
        uint32_t out;
        if ((bw & 1u << 25) && (bw >> 8 & 3) == 2) {
            const Color d = emu::unpack(old);
            const uint32_t sf = bw >> 4 & 15, df = bw & 15;
            Color o;
            for (int k = 0; k < 4; ++k) {
                const double sa = c.c[3], da = d.c[3];
                auto factor = [&](uint32_t code, bool src) -> double {
                    switch (code) {
                    case 0: return 0;
                    case 1: return 1;
                    case 2: return src ? 0 : c.c[k];
                    case 3: return src ? 0 : 1 - c.c[k];
                    case 4: return sa;
                    case 5: return 1 - sa;
                    case 6: return da;
                    case 7: return 1 - da;
                    case 8: return src ? d.c[k] : 0;
                    case 9: return src ? 1 - d.c[k] : 0;
                    case 10: return src ? (k == 3 ? 1 : std::min(sa, 1 - da)) : 0;
                    default: return fail("blend factor %u", code), 0;
                    }
                };
                o.c[k] = sat(c.c[k] * factor(sf, true) + d.c[k] * factor(df, false));
            }
            out = pack(o);
        } else {
            const uint32_t s = pack(c), op = bw & 15; // the logic op field applies without the enable bit too
            out = 0;
            if (op & 1) out |= ~s & ~old;
            if (op & 2) out |= ~s & old;
            if (op & 4) out |= s & ~old;
            if (op & 8) out |= s & old;
            const uint32_t gl[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15}; // GL_CLEAR + n to the minterm bits
            const uint32_t mt = gl[op];
            out = 0;
            if (mt & 8) out |= s & old;
            if (mt & 4) out |= s & ~old;
            if (mt & 2) out |= ~s & old;
            if (mt & 1) out |= ~s & ~old;
        }
        const uint32_t cm = Rv(0xe0084c);
        put(cs, x, y, (out & cm) | (old & ~cm));
    }
};

} // namespace visfxemu
