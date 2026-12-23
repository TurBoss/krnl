// Model of the VIA UniChrome for host tests, from the register definitions of mesa-remeber's via_3d_reg.h, Mesa's
// unichrome driver, the DRM command checker and openchrome: the 2D engine (fills, copies, mono expansion), the 3D
// transmission window with its sections, the triangle engine with two texture stages, blending, depth, stencil, the
// alpha test and fog, a texture cache that has to be cleared, the VGA registers and the hardware icon.
// It stands for the documented behaviour, not for a real chip: sample positions, level of detail and precision are
// ideal, and what the sources leave open is rejected.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/test/model.h"
#include "drivers/via-common/test/vga_model.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace emu {

struct Card {
    enum : uint32_t {
        kGeCmd = 0x000, kGeMode = 0x004, kSrcPos = 0x008, kDstPos = 0x00c, kDimension = 0x010, kFgColor = 0x018, kBgColor = 0x01c,
        kKeyControl = 0x02c, kSrcBase = 0x030, kDstBase = 0x034, kPitch = 0x038, kStatus = 0x400, kTranset = 0x43c, kTranspace = 0x440,
        kBlt = 0x200000, kBltEnd = 0x400000,
    };

    std::vector<uint8_t> vram;
    std::function<void(const std::string&)> error;
    bool trace = false;
    ViaVga vga;

    uint32_t reg[0x400 / 4] = {};
    uint64_t triangles = 0, pixels = 0, fills = 0, blits = 0, expands = 0, sections = 0, prims = 0, cache_clears = 0;

    void fail(const char* f, uint32_t a = 0, uint32_t b = 0) {
        char t[200];
        snprintf(t, sizeof(t), f, a, b);
        error(t);
    }
    uint32_t R(uint32_t off) const { return reg[off / 4]; }

    // --- memory ---
    uint32_t load(uint64_t at, uint32_t n) {
        if (at + n > vram.size()) return fail("read beyond the memory at %x", static_cast<uint32_t>(at)), 0;
        uint32_t v = 0;
        memcpy(&v, &vram[at], n);
        return v;
    }
    void store(uint64_t at, uint32_t v, uint32_t n) {
        if (at + n > vram.size()) return fail("write beyond the memory at %x", static_cast<uint32_t>(at));
        memcpy(&vram[at], &v, n);
    }

    // --- registers ---
    uint32_t read(uint32_t off) {
        if (off == kStatus) return 0x20000; // the model runs every command at once: idle, virtual queue empty
        if (off < 0x400 && !(off & 3)) return R(off);
        return fail("read of register %x", off), 0;
    }
    void write(uint32_t off, uint32_t v) {
        if (off & 3) return fail("unaligned write of register %x", off);
        if (off >= kBlt && off < kBltEnd) return host_data(v);
        if (mono.left) return fail("register %x written during a mono expansion", off);
        if (off == kTranset) return transet(v);
        if (off >= kTranspace && off < kTranspace + 64) return transpace(off, v);
        if (off >= 0x400) return fail("write of register %x", off);
        reg[off / 4] = v;
        if (off == kGeCmd) operation(v);
    }

    // --- 2D ---
    struct Mono {
        uint64_t base = 0;
        uint32_t pitch = 0, bytes = 0, x = 0, w = 0, h = 0, at = 0, left = 0;
    } mono;
    uint32_t bpp_bytes() {
        const uint32_t m = R(kGeMode) >> 8 & 3;
        if (R(kGeMode) & ~0x300u) fail("GEMODE %x", R(kGeMode));
        return m == 0 ? 1 : m == 1 ? 2 : m == 3 ? 4 : (fail("GEMODE %x", R(kGeMode)), 4);
    }
    void put2d(uint64_t base, uint32_t pitch, uint32_t bytes, uint32_t x, uint32_t y, uint32_t v) {
        const uint64_t at = base + uint64_t{y} * pitch + uint64_t{x} * bytes;
        const uint32_t key = R(kKeyControl);
        if (bytes != 4 && key) return fail("KEYCONTROL %x at %u bytes per pixel", key, bytes);
        if (key & 0x0fffffffu) return fail("KEYCONTROL %x", key);
        uint32_t old = load(at, bytes), m = bytes == 4 ? 0 : ~0u;
        for (uint32_t i = 0; i < 4 && bytes == 4; ++i)
            if (!(key >> (28 + i) & 1)) m |= 0xffu << (8 * i);
        store(at, (v & m) | (old & ~m), bytes);
        ++pixels;
    }
    void operation(uint32_t cmd) {
        const uint32_t bytes = bpp_bytes(), w = (R(kDimension) & 0xfff) + 1, h = (R(kDimension) >> 16 & 0xfff) + 1;
        const uint32_t p = R(kPitch), spitch = (p & 0x3fff) * 8, dpitch = (p >> 16 & 0x3fff) * 8;
        const uint64_t dbase = uint64_t{R(kDstBase)} * 8, sbase = uint64_t{R(kSrcBase)} * 8;
        const uint32_t dx = R(kDstPos) & 0xfff, dy = R(kDstPos) >> 16 & 0xfff, sx = R(kSrcPos) & 0xfff, sy = R(kSrcPos) >> 16 & 0xfff;
        if (!(p & 0x80000000u) || (p & 0x7000c000u) || !dpitch) return fail("PITCH %x", p);
        if (R(kDstBase) >= (512u << 20) / 8) return fail("destination base %x", R(kDstBase));
        if (w > 2048) return fail("operation %u pixels wide", w);
        const uint32_t right = cmd & 0x8000u ? dx + 1 : dx + w;
        if (right * bytes > dpitch + 32) return fail("operation to %u past the pitch %u", right, dpitch);
        if (cmd == (0x1u | 0x2000u | 0xf0u << 24)) { // fill with the foreground colour
            for (uint32_t j = 0; j < h; ++j)
                for (uint32_t i = 0; i < w; ++i) put2d(dbase, dpitch, bytes, dx + i, dy + j, R(kFgColor));
            ++fills;
            return;
        }
        if ((cmd & ~0xc000u) == (0x1u | 0xccu << 24)) { // copy, backwards with DECX and DECY
            const bool decx = cmd & 0x8000u, decy = cmd & 0x4000u;
            if (R(kKeyControl)) return fail("copy with KEYCONTROL %x", R(kKeyControl));
            if (!spitch) return fail("copy without a source pitch");
            if ((decx && (dx + 1 < w || sx + 1 < w)) || (decy && (dy + 1 < h || sy + 1 < h))) return fail("backward copy from %u", decx ? sx : sy);
            for (uint32_t jj = 0; jj < h; ++jj)
                for (uint32_t ii = 0; ii < w; ++ii) {
                    const uint32_t ox = decx ? dx - ii : dx + ii, oy = decy ? dy - jj : dy + jj, ix = decx ? sx - ii : sx + ii, iy = decy ? sy - jj : sy + jj;
                    put2d(dbase, dpitch, bytes, ox, oy, load(sbase + uint64_t{iy} * spitch + uint64_t{ix} * bytes, bytes));
                }
            ++blits;
            return;
        }
        if (cmd == (0xccu << 24 | 0x40u | 0x2u | 0x100u | 0x20000u)) { // packed mono host data, MSB first
            if (R(kKeyControl) || R(kSrcPos) || R(kSrcBase) || dy) return fail("mono expansion with KEYCONTROL %x, source %x", R(kKeyControl), R(kSrcPos));
            mono = {dbase, dpitch, bytes, dx, w, h, 0, (w * h + 31) / 32};
            ++expands;
            return;
        }
        fail("GECMD %x", cmd);
    }
    void host_data(uint32_t v) {
        if (!mono.left) return fail("host data %x without an operation", v);
        for (uint32_t k = 0; k < 32 && mono.at < mono.w * mono.h; ++k, ++mono.at) {
            const uint32_t byte = v >> (k / 8 * 8) & 255, bit = byte >> (7 - k % 8) & 1;
            put2d(mono.base, mono.pitch, mono.bytes, mono.x + mono.at % mono.w, mono.at / mono.w, bit ? R(kFgColor) : R(kBgColor));
        }
        --mono.left;
    }

    // --- 3D transmission ---
    uint32_t paratype = 0, words = 0;
    uint32_t nt[256] = {}, tx[2][256] = {}, gen[256] = {};
    std::unordered_map<uint64_t, std::array<uint8_t, 32>> cache; // texture lines read since the last clear
    // vertex stream of the open CmdVdata section
    uint32_t cmdb = 0, vwords = 0;
    bool open = false, have_b = false;
    std::vector<uint32_t> verts;
    std::vector<uint32_t> cur;

    uint32_t para() const { return paratype >> 16 & 0xff; }
    void transet(uint32_t v) {
        if (para() <= 2 && words & 1) fail("section of %u dwords for TRANSET %x", words, paratype);
        if (para() == 0 && words && (open || !cur.empty())) fail("vertex section ends inside a primitive");
        paratype = v, words = 0, open = have_b = false, verts.clear(), cur.clear();
        ++sections;
    }
    void transpace(uint32_t, uint32_t v) {
        ++words;
        const uint32_t p = para(), sub = v >> 24, val = v & 0xffffff, unit = paratype >> 24;
        if (paratype & 0xffffu) return fail("TRANSET %x", paratype);
        if (p == 1) {
            if (v == 0xccccccccu || v == 0xddddddddu) return;
            nt[sub] = val;
        } else if (p == 2) {
            if (v == 0xccccccccu) return;
            if (unit == 0xfe) {
                gen[sub] = val;
                if (sub == 0 && (val & 1)) cache.clear(), ++cache_clears;
            } else if (unit < 2) {
                tx[unit][sub] = val;
            } else {
                fail("texture unit %u", unit);
            }
        } else if (p == 0) {
            vertex_word(v);
        }
    }

    // CmdB gives the attributes, CmdA starts a primitive; commands at vertex boundaries, the end with Fire draws it
    uint32_t vertex_size() const {
        const uint32_t pairs = (cmdb & 0x180) ? (gen[0] & 8 ? 2 : 1) : 0;
        return 3 + (cmdb >> 11 & 1) + (cmdb >> 10 & 1) + (cmdb >> 9 & 1) + 2 * pairs;
    }
    void vertex_word(uint32_t v) {
        if (words * 4 > 32768) return fail("vertex section of %u bytes", words * 4);
        if (!have_b) {
            if ((v & 0xfe000000u) != 0xec000000u) return fail("vertex section without CmdB: %x", v);
            cmdb = v, have_b = true;
            if ((cmdb & 0x7000) != 0x7000 || !(cmdb & 0x400) || (cmdb & 0x180) == 0x100 || (cmdb & 0x180) == 0x80 || (cmdb & 0x01ff807fu))
                return fail("CmdB %x", cmdb);
            return;
        }
        if (cur.empty() && (v & 0xfe000000u) == 0xee000000u) {
            const uint32_t prim = v & 0xf0000, shade = v & 0x1c00;
            if (prim != 0x20000 || shade != 0x1000) return fail("CmdA %x", v);
            if (!(v & 0x100000)) {
                if (open || (v & 0x300)) return fail("CmdA %x inside a primitive", v);
                open = true, verts.clear();
                return;
            }
            if ((v & 0x300) != 0x300) return fail("CmdA %x", v);
            if (!open) { // the end again pads the section
                if (prims == 0 || !verts.empty()) fail("end of a primitive that was not started");
                return;
            }
            const uint32_t n = vertex_size();
            if (verts.size() % (3 * n)) return fail("%u dwords of vertices for a triangle list of %u-dword vertices", static_cast<uint32_t>(verts.size()), n);
            for (size_t i = 0; i + 3 * n <= verts.size(); i += 3 * n) triangle(&verts[i], n);
            open = false, verts.clear(), ++prims;
            return;
        }
        if (!open) return fail("vertex data %x outside a primitive", v);
        cur.push_back(v);
        if (cur.size() == vertex_size()) verts.insert(verts.end(), cur.begin(), cur.end()), cur.clear();
    }

    // --- texture stages ---
    struct Tex {
        uint32_t fm = 0, levels = 0, base[10] = {}, pitch[10] = {}, lw[10] = {}, lh[10] = {}, wrap_s = 0, wrap_t = 0, mip = 0;
        bool min_lin = false, mag_lin = false;
    };
    static uint32_t cpp(uint32_t fm) { return fm == 0x990000 || fm == 0xd80000 ? 4 : 2; }
    static Color unpack_px(uint32_t fm, uint32_t v) {
        auto f = [v](int shift, int bits) { return (v >> shift & ((1u << bits) - 1)) / static_cast<double>((1u << bits) - 1); };
        switch (fm) {
        case 0x890000: return {{f(11, 5), f(5, 6), f(0, 5), 1}};
        case 0x8a0000: return {{f(10, 5), f(5, 5), f(0, 5), f(15, 1)}};
        case 0x8b0000: return {{f(8, 4), f(4, 4), f(0, 4), f(12, 4)}};
        case 0xd80000: return {{f(24, 8), f(16, 8), f(8, 8), 1}};
        default: return unpack(v);
        }
    }
    bool texture(uint32_t u, Tex& t) {
        const uint32_t* r = tx[u];
        t.fm = r[0x7b];
        if (t.fm != 0x890000 && t.fm != 0x8a0000 && t.fm != 0x8b0000 && t.fm != 0x990000 && t.fm != 0xd80000) return fail("texture format %x", t.fm), false;
        if (r[0x77] & ~0x3c0u) return fail("HTXnL0OS %x", r[0x77]), false;
        t.levels = (r[0x77] >> 6 & 15) + 1;
        if (t.levels > 10) return fail("%u levels", t.levels), false;
        for (uint32_t i = 0; i < t.levels; ++i) {
            t.base[i] = (r[0x20 + i / 3] >> (i % 3 * 8) & 0xff) << 24 | r[0x00 + i];
            if (r[0x2b + i] & ~0xf00000u) return fail("HTXnL%uPit %x", i, r[0x2b + i]), false;
            t.pitch[i] = 1u << (r[0x2b + i] >> 20);
            t.lw[i] = r[0x4b + i / 6] >> (i % 6 * 4) & 15, t.lh[i] = r[0x51 + i / 6] >> (i % 6 * 4) & 15;
            if (t.pitch[i] < 32 || t.lw[i] > 11 || t.lh[i] > 11 || (t.base[i] & 31) || t.pitch[i] < (cpp(t.fm) << t.lw[i]))
                return fail("level %u: pitch %u", i, t.pitch[i]), false;
            if (i && (t.lw[i] != (t.lw[0] > i ? t.lw[0] - i : 0) || t.lh[i] != (t.lh[0] > i ? t.lh[0] - i : 0))) return fail("size of level %u", i), false;
        }
        const uint32_t tb = r[0x78], mp = r[0x79];
        if ((tb & 0x410) != 0 && (tb & 0x410) != 0x410) return fail("minification filter %x", tb), false;
        if ((tb & 0x2080) != 0 && (tb & 0x2080) != 0x2080) return fail("magnification filter %x", tb), false;
        if (tb & ~0x2493u || (tb & 3) == 3) return fail("HTXnTB %x", tb), false;
        t.min_lin = tb & 0x410, t.mag_lin = tb & 0x2080, t.mip = tb & 3;
        t.wrap_s = mp >> 16 & 7, t.wrap_t = mp >> 19 & 7;
        if (mp & ~0x3f0000u || t.wrap_s < 1 || t.wrap_s > 3 || t.wrap_t < 1 || t.wrap_t > 3) return fail("HTXnMPMD %x", mp), false;
        if (t.mip && t.levels < 2) return fail("mipmaps of one level"), false;
        return true;
    }
    // a texel through the texture cache: lines the engine read before must not have changed since the last clear
    uint32_t fetch(uint64_t at, uint32_t n) {
        const uint64_t line = at >> 5;
        if (at + n > vram.size()) return fail("texture read beyond the memory at %x", static_cast<uint32_t>(at)), 0;
        auto it = cache.find(line);
        if (it == cache.end()) {
            std::array<uint8_t, 32> c;
            memcpy(c.data(), &vram[line << 5], 32);
            it = cache.emplace(line, c).first;
        } else if (memcmp(it->second.data(), &vram[line << 5], 32)) {
            fail("texture read of memory at %x written since the cache was cleared", static_cast<uint32_t>(at));
            memcpy(it->second.data(), &vram[line << 5], 32);
        }
        return load(at, n);
    }
    static int wrap(uint32_t mode, int i, int n) {
        if (mode == 1) return std::clamp(i, 0, n - 1);
        if (mode == 2) return i & (n - 1);
        const int p = i & (2 * n - 1);
        return p < n ? p : 2 * n - 1 - p;
    }
    Color texel(const Tex& t, uint32_t l, int x, int y) {
        const int w = 1 << t.lw[l], h = 1 << t.lh[l];
        x = wrap(t.wrap_s, x, w), y = wrap(t.wrap_t, y, h);
        const uint32_t n = cpp(t.fm);
        return unpack_px(t.fm, fetch(t.base[l] + uint64_t{static_cast<uint32_t>(y)} * t.pitch[l] + static_cast<uint32_t>(x) * n, n));
    }
    Color filtered(const Tex& t, uint32_t l, double s, double v, bool lin) {
        const double x = s * (1 << t.lw[l]), y = v * (1 << t.lh[l]);
        if (!lin) return texel(t, l, static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)));
        const int x0 = static_cast<int>(std::floor(x - 0.5)), y0 = static_cast<int>(std::floor(y - 0.5));
        const double fx = x - 0.5 - x0, fy = y - 0.5 - y0;
        Color r{};
        for (int i = 0; i < 4; ++i) {
            const Color c = texel(t, l, x0 + (i & 1), y0 + (i >> 1));
            for (int k = 0; k < 4; ++k) r.c[k] += c.c[k] * (i & 1 ? fx : 1 - fx) * (i >> 1 ? fy : 1 - fy);
        }
        return r;
    }
    Color sample(const Tex& t, double s, double v, double rho) {
        const double lod = std::log2(std::max(rho, 1e-9));
        if (lod <= 0) return filtered(t, 0, s, v, t.mag_lin);
        if (!t.mip) return filtered(t, 0, s, v, t.min_lin);
        const double top = t.levels - 1, l = std::min(lod, top);
        if (t.mip == 1) {
            const uint32_t lv = l <= 0.5 ? 0 : static_cast<uint32_t>(std::min(std::ceil(l + 0.5) - 1, top));
            return filtered(t, lv, s, v, t.min_lin);
        }
        const auto a = static_cast<uint32_t>(std::floor(l)), b = std::min(a + 1, t.levels - 1);
        const Color p = filtered(t, a, s, v, t.min_lin), q = filtered(t, b, s, v, t.min_lin);
        Color r;
        for (int k = 0; k < 4; ++k) r.c[k] = p.c[k] + (q.c[k] - p.c[k]) * (l - a);
        return r;
    }

    // One stage: (A * (B op C) + bias) << shift for colour and alpha (Mesa via_texcombine.c); biased: a constant bias
    // register was read, whose scale of 2 loses the lowest bit
    struct Inputs {
        Color dif, spec, tex, cur;
        double fog;
        bool first;
    };
    static double signed_reg(uint32_t b) { return static_cast<int8_t>(b) * 2 / 255.0; }
    static Color stage(const uint32_t* r, const Inputs& in, bool& bad, bool& biased) {
        const uint32_t csat = r[0x80], cop = r[0x81], asat = r[0x83];
        auto reg_c = [&](uint32_t which, int k) { return (r[which] >> (16 - 8 * k) & 255) / 255.0; };
        auto cin = [&](uint32_t sel, int k, uint32_t reg) {
            const uint32_t s = sel & 0xf;
            double v = 0;
            if (sel & ~0x1fu) bad = true;
            if (in.first && (s == 4 || s == 8)) bad = true; // Mesa takes the diffuse colour for the first stage
            switch (s) {
            case 0: v = 0; break;
            case 1: v = in.dif.c[k]; break;
            case 2: v = in.spec.c[k]; break;
            case 3: v = in.tex.c[k]; break;
            case 4: v = in.cur.c[k]; break;
            case 5: v = in.dif.c[3]; break;
            case 7: v = in.tex.c[3]; break;
            case 8: v = in.cur.c[3]; break;
            case 9: v = reg_c(reg, k); break;
            default: bad = true;
            }
            return sel & 0x10 ? 1 - v : v;
        };
        const uint32_t cbias = cop >> 14 & 0x1f, cshift = cop & 0x1800;
        if ((csat & ~0x7fffffu) != 0x800000u || cshift == 0x1800) bad = true;
        if ((cbias & 0xf) == 9) biased = true;
        const double cscale = cshift == 0x1000 ? 1 : cshift == 0 ? 2 : 4;
        Color o;
        for (int k = 0; k < 3; ++k) {
            const double a = cin(csat >> 14 & 0x3f, k, 0x85), b = cin(csat >> 7 & 0x3f, k, 0x86), c = cin(csat & 0x3f, k, 0x87);
            const double bias = (cbias & 0xf) == 9 ? signed_reg(r[0x88] >> (16 - 8 * k) & 255) : cin(cbias, k, 0x88);
            o.c[k] = sat((a * (cop & 0x80000 ? b - c : b + c) + bias) * cscale);
        }
        auto ain = [&](uint32_t sel, int shift) {
            double v = 0;
            if (sel & ~0xfu) bad = true;
            if (in.first && (sel & 7) == 2) bad = true;
            switch (sel & 7) {
            case 0: v = in.dif.c[3]; break;
            case 1: v = in.fog; break;
            case 2: v = in.cur.c[3]; break;
            case 3: v = (r[0x89] >> shift & 255) / 255.0; break;
            case 4: v = in.tex.c[3]; break;
            default: bad = true;
            }
            return sel & 8 ? 1 - v : v;
        };
        const uint32_t abias = cop >> 3 & 15, ashift = cop & 3;
        if ((asat & ~0x7fffffu) != 0x800000u || ashift == 3 || (cop & ~0xfd8fbu)) bad = true;
        double ab;
        if ((abias & 7) == 3) {
            ab = signed_reg(r[0x8a] & 255), biased = true;
            if (abias & 8) bad = true;
        } else {
            ab = ain(abias, 0);
        }
        const double a = ain(asat >> 14 & 0x3f, 16), b = ain(asat >> 7 & 0x3f, 8), c = ain(asat & 0x3f, 0);
        o.c[3] = sat((a * (cop & 0x80 ? b - c : b + c) + ab) * (ashift == 2 ? 1 : ashift == 0 ? 2 : 4));
        return o;
    }

    // --- triangles ---
    struct Vtx {
        double x, y, z, w, st[2][2];
        uint32_t cd, cs;
    };
    Vtx vertex(const uint32_t* p) {
        auto f = [](uint32_t v) {
            float r;
            memcpy(&r, &v, 4);
            return double{r};
        };
        Vtx v{};
        uint32_t i = 0;
        v.x = f(p[i++]), v.y = f(p[i++]), v.z = f(p[i++]), v.w = 1;
        if (cmdb & 0x800) v.w = f(p[i++]);
        v.cd = p[i++];
        if (cmdb & 0x200) v.cs = p[i++];
        for (uint32_t s = 0; s < ((cmdb & 0x180) ? (gen[0] & 8 ? 2u : 1u) : 0u); ++s) v.st[s][0] = f(p[i++]), v.st[s][1] = f(p[i++]);
        return v;
    }
    static bool compare(uint32_t f, double a, double b) {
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
    uint32_t en() const { return nt[0x00]; }

    void triangle(const uint32_t* p, uint32_t n) {
        const uint32_t e = en();
        if (e & ~0x17ceeu) return fail("HEnable %x", e);
        const uint32_t texbits = e & 0xe0;
        if (texbits && texbits != 0xe0) return fail("HEnable %x: part of the texture bits", e);
        if (!texbits != !(cmdb & 0x180)) return fail("texture coordinates %x for HEnable %x", cmdb, e);
        if (((e & 0x4) || texbits) != static_cast<bool>(cmdb & 0x800)) return fail("W %x for HEnable %x", cmdb, e);
        if ((e & 0xc) && !(cmdb & 0x200)) return fail("Cs %x for HEnable %x", cmdb, e);
        const Vtx v[3] = {vertex(p), vertex(p + n), vertex(p + 2 * n)};
        for (const Vtx& q : v)
            if (!(q.x >= 0 && q.y >= 0 && q.x <= 2048 && q.y <= 2048)) return fail("vertex at %d, %d", static_cast<uint32_t>(q.x), static_cast<uint32_t>(q.y));
        // the surfaces (DRM via_check_surface)
        const uint64_t db = uint64_t{nt[0x41] & 0xff} << 24 | nt[0x40], zb = uint64_t{nt[0x11] & 0xff} << 24 | nt[0x10];
        const uint32_t dfm = nt[0x42] & 0x7f0000, dpitch = nt[0x42] & 0x3fff, zt = nt[0x12], zfmt = zt & 0x30000, zpitch = zt & 0x3fff;
        if ((db & 63) || (dpitch & 15) || (zb & 63) || (zpitch & 15) || (nt[0x42] & ~0x7f3fffu) || (zt & ~0x233fffu)) return fail("surface %x, depth %x", nt[0x42], zt);
        if (dfm != 0x10000 && dfm != 0x20000 && dfm != 0x30000 && dfm != 0x90000) return fail("colour format %x", dfm);
        if ((e & 0x7000) && zfmt != 0 && zfmt != 0x30000) return fail("depth format %x", zt);
        if ((e & 0x4000) && zfmt != 0x30000) return fail("stencil without Z24S8");
        const uint32_t tb = nt[0x70], lr = nt[0x71];
        const int ct = static_cast<int>(tb >> 12 & 0xfff), cb = static_cast<int>(tb & 0xfff), cl = static_cast<int>(lr >> 12 & 0xfff), cr = static_cast<int>(lr & 0xfff);
        if (cb > 2047 || cr > 2047) return fail("clip %x %x", tb, lr);
        const uint32_t smd = gen[0];
        if (smd & ~0x8u) return fail("HTXSMD %x", smd);
        const uint32_t stages = texbits ? (smd & 8 ? 2 : 1) : 0;
        Tex t[2];
        for (uint32_t s = 0; s < stages; ++s)
            if (!texture(s, t[s])) return;
        ++triangles;
        if (trace) {
            printf("tri EN %06x DB %06x ZW %06x ST %06x %06x AT %06x BL %06x %06x %06x %06x ROP %06x clip %06x %06x\n", e, nt[0x42], zt, nt[0x23], nt[0x24], nt[0x33],
                   nt[0x34], nt[0x35], nt[0x36], nt[0x37], nt[0x44], tb, lr);
            for (const Vtx& q : v) printf("  %.3f %.3f z %.5f w %.4f cd %08x cs %08x\n", q.x, q.y, q.z, q.w, q.cd, q.cs);
        }
        auto edge = [](const Vtx& a, const Vtx& b, double x, double y) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); };
        const double ar = edge(v[0], v[1], v[2].x, v[2].y);
        if (ar == 0) return;
        auto weights = [&](double x, double y, double* w) {
            for (int i = 0; i < 3; ++i) w[i] = edge(v[(i + 1) % 3], v[(i + 2) % 3], x, y) / ar;
        };
        auto byte = [&](const double* w, uint32_t Vtx::*m, int shift) {
            double r = 0;
            for (int i = 0; i < 3; ++i) r += w[i] * ((v[i].*m) >> shift & 255) / 255.0;
            return sat(r);
        };
        // S * W and W linear on the screen
        auto st = [&](double x, double y, uint32_t s, double& os, double& ot) {
            double w[3], q = 0, a = 0, b = 0;
            weights(x, y, w);
            for (int i = 0; i < 3; ++i) q += w[i] * v[i].w, a += w[i] * v[i].st[s][0] * v[i].w, b += w[i] * v[i].st[s][1] * v[i].w;
            os = a / q, ot = b / q;
        };
        auto rho = [&](int x, int y, uint32_t s) { // one level of detail for 2x2 pixels
            const int qx = x & ~1, qy = y & ~1;
            double s0, t0, sx, tx_, sy, ty;
            st(qx + 0.5, qy + 0.5, s, s0, t0), st(qx + 1.5, qy + 0.5, s, sx, tx_), st(qx + 0.5, qy + 1.5, s, sy, ty);
            const double sw = 1 << t[s].lw[0], sh = 1 << t[s].lh[0];
            return std::max(std::hypot((sx - s0) * sw, (tx_ - t0) * sh), std::hypot((sy - s0) * sw, (ty - t0) * sh));
        };
        const int x0 = std::max(cl, static_cast<int>(std::floor(std::min({v[0].x, v[1].x, v[2].x})))), x1 = std::min(cr - 1, static_cast<int>(std::ceil(std::max({v[0].x, v[1].x, v[2].x}))));
        const int y0 = std::max(ct, static_cast<int>(std::floor(std::min({v[0].y, v[1].y, v[2].y})))), y1 = std::min(cb - 1, static_cast<int>(std::ceil(std::max({v[0].y, v[1].y, v[2].y}))));
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                double w[3];
                weights(x + 0.5, y + 0.5, w);
                bool in = true;
                for (int i = 0; i < 3 && in; ++i) { // top-left rule
                    const Vtx &a = v[(i + 1) % 3], &b = v[(i + 2) % 3];
                    const double ex = (b.x - a.x) * (ar > 0 ? 1 : -1), ey = (b.y - a.y) * (ar > 0 ? 1 : -1);
                    in = w[i] > 0 || (w[i] == 0 && (ey < 0 || (ey == 0 && ex > 0)));
                }
                if (!in) continue;
                Inputs ins{};
                for (int k = 0; k < 4; ++k) ins.dif.c[k] = byte(w, &Vtx::cd, k == 3 ? 24 : 16 - 8 * k);
                for (int k = 0; k < 3; ++k) ins.spec.c[k] = byte(w, &Vtx::cs, 16 - 8 * k);
                ins.fog = byte(w, &Vtx::cs, 24);
                Color c = ins.dif;
                for (uint32_t s = 0; s < stages; ++s) {
                    double ss, tt;
                    st(x + 0.5, y + 0.5, s, ss, tt);
                    ins.tex = sample(t[s], ss, tt, rho(x, y, s)), ins.cur = c, ins.first = s == 0;
                    bool bad = false, biased = false;
                    c = stage(tx[s], ins, bad, biased);
                    if (bad) return fail("texture stage %u: %x", s, tx[s][0x80]);
                }
                double z = 0;
                for (int i = 0; i < 3; ++i) z += w[i] * v[i].z;
                shade(x, y, c, ins.spec, ins.fog, z, db, dfm, dpitch, zb, zfmt, zpitch);
            }
    }

    static uint32_t pack_px(uint32_t fm, const Color& c) {
        auto u = [&](double v, int m) { return static_cast<uint32_t>(std::floor(sat(v) * m + 0.5)); };
        switch (fm) {
        case 0x10000: return u(c.c[0], 31) << 11 | u(c.c[1], 63) << 5 | u(c.c[2], 31);
        case 0x30000: return u(c.c[3], 1) << 15 | u(c.c[0], 31) << 10 | u(c.c[1], 31) << 5 | u(c.c[2], 31);
        case 0x20000: return u(c.c[3], 15) << 12 | u(c.c[0], 15) << 8 | u(c.c[1], 15) << 4 | u(c.c[2], 15);
        default: return u(c.c[3], 255) << 24 | u(c.c[0], 255) << 16 | u(c.c[1], 255) << 8 | u(c.c[2], 255);
        }
    }
    static Color unpack_dst(uint32_t fm, uint32_t v) {
        switch (fm) {
        case 0x10000: return unpack_px(0x890000, v);
        case 0x30000: return unpack_px(0x8a0000, v);
        case 0x20000: return unpack_px(0x8b0000, v);
        default: return unpack(v);
        }
    }
    // Bits of a pixel of channel k (3: alpha)
    static uint32_t channel_bits(uint32_t fm, int k) {
        static constexpr uint32_t k565[4] = {0xf800, 0x7e0, 0x1f, 0}, k1555[4] = {0x7c00, 0x3e0, 0x1f, 0x8000}, k4444[4] = {0xf00, 0xf0, 0xf, 0xf000};
        static constexpr uint32_t k8888[4] = {0xff0000, 0xff00, 0xff, 0xff000000u};
        return fm == 0x10000 ? k565[k] : fm == 0x30000 ? k1555[k] : fm == 0x20000 ? k4444[k] : k8888[k];
    }
    static uint32_t stencil_op(uint32_t op, uint32_t s, uint32_t ref) {
        switch (op) {
        case 0: return s;
        case 1: return 0;
        case 2: return ref;
        case 3: return s < 255 ? s + 1 : 255;
        case 4: return s ? s - 1 : 0;
        case 5: return ~s & 255;
        case 6: return (s + 1) & 255;
        default: return (s - 1) & 255;
        }
    }

    void shade(int x, int y, Color c, const Color& spec, double fog, double z, uint64_t db, uint32_t dfm, uint32_t dpitch, uint64_t zb, uint32_t zfmt, uint32_t zpitch) {
        const uint32_t e = en();
        if (e & 0x8)
            for (int k = 0; k < 3; ++k) c.c[k] = sat(c.c[k] + spec.c[k]);
        if (e & 0x4) {
            if (nt[0x50]) return fail("HFogLF %x", nt[0x50]);
            const Color fc = unpack(nt[0x51]);
            for (int k = 0; k < 3; ++k) c.c[k] = c.c[k] * fog + fc.c[k] * (1 - fog);
        }
        if (nt[0x33] & ~0x7ffu) return fail("HATMD %x", nt[0x33]);
        if ((e & 0x800) && !compare(nt[0x33] >> 8, std::floor(sat(c.c[3]) * 255 + 0.5), nt[0x33] & 255)) return;
        // stencil and depth on the depth buffer, Z24 above the stencil byte
        const uint32_t zn = zfmt == 0 ? 2 : 4;
        const uint64_t za = zb + uint64_t{static_cast<uint32_t>(y)} * zpitch + static_cast<uint32_t>(x) * zn;
        if (e & 0x7000) {
            const uint32_t old = load(za, zn), ref = nt[0x23] >> 16 & 255, vmask = nt[0x23] & 255;
            const uint32_t nz = zfmt == 0 ? static_cast<uint32_t>(std::clamp(std::floor(z * 65535 + 0.5), 0.0, 65535.0))
                                          : static_cast<uint32_t>(std::clamp(std::floor(z * 16777215 + 0.5), 0.0, 16777215.0));
            const uint32_t oz = zfmt == 0 ? old : old >> 8;
            uint32_t s = old & 255, nv = old;
            const bool zpass = !(e & 0x2000) || compare(nt[0x15] >> 16, nz, oz);
            if (nt[0x15] & ~0x70000u) return fail("HZWTMD %x", nt[0x15]);
            bool keep = true;
            if (e & 0x4000) {
                const uint32_t md = nt[0x24];
                if ((nt[0x23] >> 8 & 255) != 255 || (md & ~0x701ffu)) return fail("HSTREF %x, HSTMD %x", nt[0x23], md);
                if (!compare(md >> 16, ref & vmask, s & vmask)) s = stencil_op(md >> 6 & 7, s, ref), keep = false;
                else if (!zpass) s = stencil_op(md >> 3 & 7, s, ref), keep = false;
                else s = stencil_op(md & 7, s, ref);
                nv = (nv & ~255u) | s;
            } else if (!zpass) {
                keep = false;
            }
            if (keep && (e & 0x1000)) nv = zfmt == 0 ? nz : nz << 8 | (nv & 255);
            if (nv != old) store(za, nv, zn);
            if (!keep) return;
        }
        if (!(e & 0x10000)) return;
        const uint32_t n = dfm == 0x90000 ? 4 : 2;
        const uint64_t pa = db + uint64_t{static_cast<uint32_t>(y)} * dpitch + static_cast<uint32_t>(x) * n;
        const uint32_t dv = load(pa, n);
        const Color d = unpack_dst(dfm, dv);
        const bool has_alpha = dfm != 0x10000;
        Color o = c;
        if (e & 0x2) {
            bool bad = false;
            blend(c, d, has_alpha, fog, o, bad);
            if (bad) return fail("blend %x %x", nt[0x34], nt[0x35]);
        }
        uint32_t pv = pack_px(dfm, o);
        const uint32_t rop = nt[0x44] >> 8 & 15;
        if (nt[0x44] & ~0xfffu) return fail("HROP %x", nt[0x44]);
        if (rop != 0xc) {
            uint32_t r = 0;
            for (uint32_t b = 0; b < 32; ++b) r |= (rop >> ((pv >> b & 1) * 2 + (dv >> b & 1)) & 1) << b;
            pv = r;
        }
        uint32_t m = 0;
        const uint32_t bm = nt[0x43];
        if (bm & ~0xffffffu) return fail("HFBBMSKL %x", bm);
        for (int k = 0; k < 3; ++k) {
            const uint32_t b = bm >> (16 - 8 * k) & 255;
            if (b != 0 && b != 255) return fail("byte mask %x", bm);
            if (b) m |= channel_bits(dfm, k);
        }
        const uint32_t am = nt[0x44] & 255;
        if (am != 0 && am != 255) return fail("alpha mask %x", am);
        if ((e & 0x400) && am) m |= channel_bits(dfm, 3);
        if (n == 2) m &= 0xffff, pv &= 0xffff;
        store(pa, (pv & m) | (dv & ~m), n);
        ++pixels;
    }

    // (Ca * FCa + bias) op (Cb * FCb) per channel, the alpha alike (HABLCsat, HABLCop, HABLAsat, HABLAop)
    void blend(const Color& s, const Color& d, bool has_alpha, double fog, Color& o, bool& bad) {
        const double da = has_alpha ? d.c[3] : 1;
        const uint32_t csat = nt[0x34], cop = nt[0x35], asat = nt[0x36], aop = nt[0x37];
        auto reg = [&](uint32_t sub, int k) { return (nt[sub] >> (16 - 8 * k) & 255) / 255.0; };
        auto cval = [&](uint32_t sel, int k, uint32_t regsub) {
            double v = 0;
            if (sel & 0x20) bad = true;
            switch (sel & 0xf) {
            case 0: v = s.c[k]; break;
            case 1: v = d.c[k]; break;
            case 2: v = s.c[3]; break;
            case 3: v = da; break;
            case 4: v = fog; break;
            case 5: v = reg(regsub, k); break;
            case 6: v = std::min(s.c[k], d.c[k]); break;
            case 7: v = std::max(s.c[k], d.c[k]); break;
            case 8: v = std::min(s.c[3], 1 - da); break;
            default: bad = true;
            }
            return sel & 0x10 ? 1 - v : v;
        };
        if ((csat & ~0x1fff0u) != 0 || (cop & ~0x7ffcu) || (csat & 0xf) || !(csat & 0x10000)) bad = true;
        for (int k = 0; k < 3; ++k) {
            const double a = cval(csat >> 10 & 0x3f, k, 0x38) * cval(csat >> 4 & 0x3f, k, 0x39), b = cval(cop >> 8 & 0x3f, k, 0x3b) * cval(cop >> 2 & 0x3f, k, 0x3c);
            o.c[k] = sat(cop & 0x4000 ? a - b : a + b);
        }
        auto aval = [&](uint32_t sel, bool factor, uint32_t regv) {
            double v = 0;
            if (sel & 0x20) bad = true;
            switch (sel & 0xf) {
            case 0: v = 0; break;
            case 1: v = s.c[3]; break;
            case 2: v = da; break;
            case 3: v = fog; break;
            case 4: v = std::min(s.c[3], fog); break;
            case 5: v = std::min(s.c[3], da); break;
            case 6: v = std::max(s.c[3], fog); break;
            case 7: v = std::max(s.c[3], da); break;
            case 8: v = factor ? std::min(s.c[3], 1 - da) : regv / 255.0; break;
            case 9: v = factor ? regv / 255.0 : (bad = true, 0); break;
            default: bad = true;
            }
            return sel & 0x10 ? 1 - v : v;
        };
        if ((asat & ~0x1fff0u) != 0 || (aop & ~0x7ffcu) || (asat & 0xf) || !(asat & 0x10000)) bad = true;
        const uint32_t raa = nt[0x3d], rab = nt[0x3e];
        const double a = aval(asat >> 10 & 0x3f, false, raa >> 16 & 255) * aval(asat >> 4 & 0x3f, true, raa >> 8 & 255);
        const double b = aval(aop >> 8 & 0x3f, false, rab >> 8 & 255) * aval(aop >> 2 & 0x3f, true, rab & 255);
        o.c[3] = sat(aop & 0x4000 ? a - b : a + b);
    }
};

} // namespace emu
