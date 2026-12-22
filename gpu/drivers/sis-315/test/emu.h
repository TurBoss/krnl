// Model of the SiS 315PRO for host tests: the video memory command queue with the packet framing and register checks
// of the sis315 kernel validator, fences, the 2D engine, and the 3D engine with vertex bursts, two texture stages,
// (A + B) * C + D combiners, Z16 / Z24S8 (E7M17) depth, stencil, fog, blending and ROPs. The VGA ports are the
// sis-common port model. From mesa-remeber docs/sis315 and linux/drivers/gpu/drm/sis315; level of detail and
// precision are ideal.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/test/model.h"
#include "drivers/sis-common/test/ports.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace emu {

// One combiner stage; src: half, one, constant, primary, specular, previous, texture 0, texture 1
inline Color combine(uint32_t cw, uint32_t aw, const Color* src, bool* bad = nullptr) {
    auto carg = [&](uint32_t a, int k) {
        const uint32_t s = a >> 2, op = a & 3;
        const double v = s > 7 ? 0 : src[s].c[op >= 2 ? 3 : k];
        return op & 1 ? 1 - v : v;
    };
    auto aarg = [&](uint32_t a) {
        const uint32_t s = a >> 1;
        const double v = s > 7 ? 0 : src[s].c[3];
        return a & 1 ? 1 - v : v;
    };
    const uint32_t mode = cw & 3, cscale = cw >> 3 & 3, ascale = aw >> 3 & 3;
    if (bad) *bad = mode == 2 || cscale == 3 || ascale == 3;
    Color o;
    double dot = 0;
    for (int k = 0; k < 3; ++k) dot += 4 * (carg(cw >> 26 & 63, k) - 0.5) * (carg(cw >> 20 & 63, k) - 0.5);
    for (int k = 0; k < 3; ++k) {
        const double a = carg(cw >> 26 & 63, k), b = carg(cw >> 20 & 63, k), c = carg(cw >> 14 & 63, k), d = carg(cw >> 8 & 63, k);
        const double ab = mode == 3 ? dot : mode == 1 ? a - b : a + b;
        o.c[k] = sat((ab * c + d) * (1 << cscale));
    }
    // DOT3_RGBA: the ICD's alpha word 0x1002d1c0 has [8:6] set (INFERRED: alpha takes the dot product)
    if (mode == 3 && (aw >> 6 & 7) == 7) return o.c[3] = o.c[0], o;
    const double a = aarg(aw >> 27 & 31), b = aarg(aw >> 22 & 31), c = aarg(aw >> 17 & 31), d = aarg(aw >> 12 & 31);
    o.c[3] = sat(((aw & 1 ? a - b : a + b) * c + d) * (1 << ascale));
    return o;
}

// Unsigned float with 7 exponent and 17 mantissa bits of the Z24S8 format, the mantissa truncated
inline uint32_t e7m17(double z) {
    if (!(z > 0)) return 0;
    if (z >= 1) return 64u << 17;
    int e;
    const double m = std::frexp(z, &e); // z = m * 2^e, m in [0.5, 1)
    const int be = e - 1 + 64;
    if (be <= 0) return 0;
    return static_cast<uint32_t>(be) << 17 | static_cast<uint32_t>(std::floor((m * 2 - 1) * (1 << 17)));
}

struct Card;
inline Card* g_ports_owner = nullptr; // the card whose ports see sequencer writes

struct Card {
    std::vector<uint8_t> vram;
    std::function<void(const std::string&)> error;
    fb::sis::test::Ports ports;

    // Queue
    uint32_t qbase = 0, rp = 0, wp = 0, busy = 0;
    std::vector<uint32_t> reg = std::vector<uint32_t>(0x10000 / 4);
    uint32_t fence[3] = {};
    // Stream state: a primitive word since the end of the last list, 2D work not yet ended by a list and a cache clear,
    // 3D results in the caches, texture contents the stages have cached, targets drawn since the last cache clear
    bool prim_set = false, after_2d = false, ended_2d = false, dirty = false;
    std::map<uint32_t, uint64_t> cached;
    std::set<uint32_t> targets;
    uint64_t triangles = 0, packets = 0, fills = 0, blits = 0, bursts = 0, kicks = 0, clears = 0;
    std::vector<std::pair<uint32_t, uint32_t>> log; // 3D register writes, while logging
    bool logging = false;

    void attach() {
        g_ports_owner = this;
        ports.on_sr = [](fb::sis::test::Ports&, uint8_t i, uint8_t v) {
            if (i == 0x26 && (v & 1)) g_ports_owner->rp = g_ports_owner->wp = 0; // the reset of the queue
        };
    }
    uint32_t R(uint32_t off) const { return reg[(off & 0xfffc) / 4]; }
    void fail(const char* f, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0) {
        char t[200];
        snprintf(t, sizeof(t), f, a, b, c);
        error(t);
    }
    bool clean() const { return !dirty; }
    const uint8_t* sr() const { return ports.sr; }
    uint32_t qsize() const { return 512u << 10 << (sr()[0x26] >> 2 & 3); }
    bool queue_on() const { return (sr()[0x26] & 0x41) == 0x40 && (sr()[0x1e] & 0xda) == 0xda && (sr()[0x20] & 0xa1) == 0xa1; }

    // --- MMIO ---
    uint32_t read(uint32_t off) {
        if (off == 0x85c8) return rp;
        if (off == 0x85cc) return busy ? --busy, 0 : 0xe4000000u;
        if (off >= 0x8b70 && off <= 0x8b78) return fence[(off - 0x8b70) / 4];
        return R(off);
    }
    void write(uint32_t off, uint32_t v) {
        if (off == 0x85c4) return kick(v);
        if (off == 0x85c0) {
            if (v & 0xffff || v + qsize() > vram.size()) fail("queue base %x", v);
            qbase = v;
            return;
        }
        fail("MMIO write %x = %x", off, v);
    }

    // --- queue ---
    uint32_t at(uint32_t pos) const {
        uint32_t v;
        memcpy(&v, &vram[qbase + (pos & (qsize() - 1))], 4);
        return v;
    }
    void kick(uint32_t v) {
        if (v == 0 && (sr()[0x26] & 1)) return (void)(wp = 0); // the setup sequence while the queue is in reset
        if (!queue_on()) return fail("write pointer %x while the queue is off", v);
        if (v & 15 || v >= qsize()) return fail("write pointer %x", v);
        wp = v, ++kicks, busy = 2;
        while (rp != wp) {
            const uint32_t n = packet(rp, (wp - rp) & (qsize() - 1));
            if (!n) return;
            rp = (rp + n * 4) & (qsize() - 1);
        }
    }
    static bool nil(uint32_t h) { return h == 0x168f0000u || h == 0x368f0000u; }
    // Dwords of the packet at pos, 0 when it is not all there yet or was refused
    uint32_t packet(uint32_t pos, uint32_t left) {
        const uint32_t h = at(pos), dw = left / 4;
        ++packets;
        if (nil(h)) return 1;
        if (pos & 4) return fail("packet %x on an odd dword", h), 0;
        if (dw < 2) return 0;
        const uint32_t v = at(pos + 4);
        if ((h & 0xffff0000u) == 0x36800000u) return reg3d(h & 0xffff, v), 2;
        if ((h & 0xffff0000u) == 0x16800000u) return reg2d(h & 0xffff, v), 2;
        const bool burst = (h & 0xffff0000u) == 0x768a0000u;
        if (!burst && h != 0xb68a0000u) return fail("packet %x", h), 0;
        const uint32_t n = v & 0xfffff;
        if ((v & ~0xfffffu) != 0x62100000u || !n) return fail("burst length %x", v), 0;
        if (n + 2 > dw) return 0;
        std::vector<uint32_t> data(n);
        for (uint32_t i = 0; i < n; ++i) data[i] = at(pos + 8 + 4 * i);
        if (burst)
            for (uint32_t i = 0; i < n; ++i) reg3d((h & 0xffff) + 4 * i, data[i]);
        else
            vertices(data);
        return n + 2;
    }

    // Registers of the 315PRO the validator takes (sis315_chip.c FAM_325); coarse Z and the buffer mode are not modelled
    static bool known(uint32_t r) {
        static constexpr uint32_t kRanges[][2] = {{0x8a84, 0x8a8c}, {0x8aa4, 0x8ab4}, {0x8adc, 0x8b08}, {0x8b0c, 0x8b0c}, {0x8b14, 0x8b14},
                                                 {0x8b18, 0x8b18}, {0x8b20, 0x8b28}, {0x8b38, 0x8b48}, {0x8b50, 0x8b54}, {0x8b5c, 0x8b68},
                                                 {0x8b70, 0x8b78}, {0x8b90, 0x8b98}, {0x8ba0, 0x8d1c}, {0x8d30, 0x8d50}, {0x8d60, 0x8d64},
                                                 {0x9400, 0x941c}, {0x95a0, 0x9630}, {0x9900, 0x9930}, {0x9a00, 0x9aac}, {0x9b00, 0x9ef0}};
        if (r & 3) return false;
        for (const auto& k : kRanges)
            if (r >= k[0] && r <= k[1]) return true;
        return false;
    }
    void reg3d(uint32_t r, uint32_t v) {
        if (!known(r)) return fail("3D register %x = %x", r, v);
        if (logging) log.emplace_back(r, v);
        if (r >= 0x8ba0 && r < 0x8ba0 + 0x60 * 4) {
            const uint32_t o = (r - 0x8ba0) % 0x60;
            if (o == 4 && (v & 0xfff00000u)) return fail("AGP texture level %x", v);
            if (o >= 0x18 && o < 0x48 && (v & 15 || v >= vram.size())) return fail("texture address %x", v);
        }
        switch (r) {
        case 0x8a84:
            if (v & 0x58000000u) return fail("coarse Z mode %x", v);
            break;
        case 0x8b14:
            if (v >> 26 || (v << 2) >= vram.size()) return fail("Z address %x", v);
            break;
        case 0x8b28:
            if (v >> 26 || (v << 1) >= vram.size()) return fail("colour address %x", v);
            break;
        case 0x8d60:
        case 0x8d64:
            if (v != 2) return fail("end of list %x", v);
            prim_set = false, ended_2d |= after_2d;
            break;
        case 0x8ae8: prim_set = true; break;
        case 0x8b04:
            if ((v & 0x00208000u) == 0x00208000u) { // the cache clear pulse
                dirty = false, targets.clear(), cached.clear();
                if (ended_2d) after_2d = ended_2d = false;
            }
            break;
        default: break;
        }
        if (r >= 0x8b70 && r <= 0x8b78) fence[(r - 0x8b70) / 4] = v;
        reg[r / 4] = v;
    }

    // --- memory ---
    size_t place(uint64_t at, uint32_t n) {
        if (at + n > vram.size()) return fail("access outside of the memory, %x", static_cast<uint32_t>(at)), 0;
        return static_cast<size_t>(at);
    }
    uint32_t load(uint64_t at, uint32_t n) {
        uint32_t v = 0;
        memcpy(&v, &vram[place(at, n)], n);
        return v;
    }
    void store(uint64_t at, uint32_t v, uint32_t n) { memcpy(&vram[place(at, n)], &v, n); }

    // --- 2D engine (xf86-video-sis sis310_accel.h, sis315_parse.c sis315_check_2d) ---
    void reg2d(uint32_t r, uint32_t v) {
        if (r < 0x8200 || r > 0x823c || (r & 3)) return fail("2D register %x", r);
        reg[r / 4] = v;
        if (r == 0x823c) engine_2d(v);
    }
    void engine_2d(uint32_t cmd) {
        if (dirty) fail("2D operation while 3D results are in the caches");
        const uint32_t cpp = cmd & 0x20000 ? 4 : cmd & 0x10000 ? 2 : 1, rop = cmd >> 8 & 0xff, mask = cpp == 4 ? ~0u : (1u << 8 * cpp) - 1;
        const uint32_t da = R(0x8210), dp = R(0x8214) & 0xffff, dh = R(0x8214) >> 16, w = R(0x8218) & 0xffff, h = R(0x8218) >> 16;
        const uint32_t dx = R(0x820c) >> 16, dy = R(0x820c) & 0xffff;
        if ((cmd & ~0x3ff00u) || (rop != 0xf0 && rop != 0xcc)) return fail("2D command %x", cmd);
        if (da & 15 || dp & 3 || !dp || !w || !h || dx + w > 4096 || h > 2048 || dy + h > dh || dh > 0xfff)
            return fail("2D destination %x, rectangle %x", da, R(0x8218));
        after_2d = true, ended_2d = false;
        if (rop == 0xf0) {
            ++fills;
            for (uint32_t j = 0; j < h; ++j)
                for (uint32_t i = 0; i < w; ++i) store(da + uint64_t{dy + j} * dp + uint64_t{dx + i} * cpp, R(0x821c) & mask, cpp);
            return;
        }
        ++blits;
        const uint32_t sa = R(0x8200), sp = R(0x8204) & 0xffff, sx = R(0x8208) >> 16, sy = R(0x8208) & 0xffff;
        if (sa & 15 || sp & 3 || !sp || sx + w > 4096) return fail("2D source %x pitch %x", sa, sp);
        // The engine takes the order that suits an overlap in one surface (sis315_kpkt_blit); others run forward
        std::vector<uint32_t> px;
        const bool same = sa == da && sp == dp;
        for (uint32_t j = 0; j < h; ++j)
            for (uint32_t i = 0; i < w; ++i) {
                const uint32_t v = load(sa + uint64_t{sy + j} * sp + uint64_t{sx + i} * cpp, cpp);
                if (same) px.push_back(v);
                else store(da + uint64_t{dy + j} * dp + uint64_t{dx + i} * cpp, v, cpp);
            }
        if (same)
            for (uint32_t j = 0; j < h; ++j)
                for (uint32_t i = 0; i < w; ++i) store(da + uint64_t{dy + j} * dp + uint64_t{dx + i} * cpp, px[j * w + i], cpp);
    }

    // --- 3D: vertices ---
    struct Vtx {
        double x, y, z, w;
        uint32_t argb, spec;
        double st[4][2];
        bool has_spec;
    };
    struct Tex {
        uint32_t fmt, wrap, levels, filter, w, h, border, addr[12], pitch[12];
        uint32_t texel_bytes() const { return fmt >= 0x73 ? 4 : fmt == 0x19 ? 8 : fmt == 0x1a || fmt == 0x1b ? 16 : 2; }
        bool dxt() const { return fmt >= 0x19 && fmt <= 0x1b; }
    } tex[4];
    uint32_t stages = 0;

    static double f32(uint32_t b) {
        float f;
        memcpy(&f, &b, 4);
        return f;
    }
    uint64_t content(const Tex& t) {
        uint64_t h = 1469598103934665603ull;
        const uint32_t rows = t.dxt() ? (t.h + 3) / 4 : t.h, n = rows * t.pitch[0];
        for (uint32_t i = 0; i < n; i += 4) h = (h ^ load(t.addr[0] + i, 4)) * 1099511628211ull;
        return h | 1;
    }
    // The texture checks of sis315_check_textures and the stage registers
    bool latch() {
        const uint32_t en0 = R(0x8b00);
        stages = 0;
        if (!(en0 & 0x7600)) return true;
        const uint32_t n = std::max(en0 >> 12 & 7, 1u);
        if (n > 2) return fail("8b00 %x: %u texture stages", en0, n), false;
        stages = n;
        for (uint32_t s = 0; s < n; ++s) {
            const uint32_t b = 0x8ba0 + 0x60 * s, ctl = R(b), sel = ctl & 15;
            Tex& t = tex[s];
            t.fmt = ctl >> 24, t.wrap = ctl >> 16 & 0xff, t.levels = (ctl >> 8 & 15) + 1, t.filter = R(b + 4);
            t.w = R(b + 8) >> 12 & 0xfff, t.h = R(b + 8) & 0xfff, t.border = R(b + 0x14);
            if (t.levels > 12 || !t.h || !t.w || (ctl & 0xf000)) return fail("stage %u: %x", s, ctl), false;
            if (sel != (n == 1 ? 4u : s ? 0u : 1u)) return fail("stage %u: unit select %u", s, sel), false;
            if (t.fmt != 0x73 && t.fmt != 0x74 && (t.fmt < 0x60 || t.fmt > 0x63 || t.fmt == 0x61) && !t.dxt()) return fail("stage %u: format %x", s, t.fmt), false;
            for (const uint32_t m : {t.wrap & 0x55u, t.wrap >> 1 & 0x55u})
                if (m != 0x01 && m != 0x04 && m != 0x10 && m != 0x44) return fail("stage %u: wrap bits %x", s, t.wrap), false;
            for (uint32_t l = 0; l < t.levels; ++l) {
                const uint32_t word = R(b + 0x48 + 4 * (l / 2)), code = l & 1 ? word & 0xffff : word >> 16;
                if (code & 0xe000) return fail("stage %u level %u pitch code %x", s, l, code), false;
                t.pitch[l] = (code & 0x1ff) << (code >> 9 & 15), t.addr[l] = R(b + 0x18 + 4 * l);
                const uint32_t lw = std::max(t.w >> l, 1u), lh = std::max(t.h >> l, 1u), rows = t.dxt() ? (lh + 3) / 4 : lh;
                const uint32_t row = t.dxt() ? (lw + 3) / 4 * t.texel_bytes() : lw * t.texel_bytes();
                if ((t.pitch[l] && t.pitch[l] < row) || uint64_t{t.addr[l]} + uint64_t{rows - 1} * t.pitch[l] + row > vram.size()) // code 0 repeats one row
                    return fail("stage %u level %u: pitch %u", s, l, t.pitch[l]), false;
            }
            if (targets.count(t.addr[0])) return fail("stage %u samples %x, which was drawn to and is in the cache", s, t.addr[0]), false;
            const uint64_t now = content(t);
            if (cached.count(t.addr[0]) && cached[t.addr[0]] != now) return fail("stage %u has an older content of %x in its cache", s, t.addr[0]), false;
            cached[t.addr[0]] = now;
        }
        return true;
    }
    // The draw checks of sis315_check_draw
    bool targets_ok() {
        const uint32_t x = R(0x8b68), y = R(0x8b64);
        if ((x | y) & 0xfc000000u || (x >> 13 & 0x1fff) > (x & 0x1fff) || (y >> 13 & 0x1fff) > (y & 0x1fff)) return fail("clip %x %x", x, y), false;
        const uint32_t xmax = x & 0x1fff, ymax = y & 0x1fff, fmt = R(0x8b20) >> 16 & 0xff, pitch = (R(0x8b20) & 0xfff) * 4;
        if ((fmt != 0x11 && fmt != 0x33) || !pitch) return fail("colour format %x pitch %u", fmt, pitch), false;
        if (uint64_t{R(0x8b28)} * 2 + uint64_t{ymax} * pitch + (xmax + 1) * (fmt == 0x33 ? 4 : 2) > vram.size()) return fail("colour buffer"), false;
        if (R(0x8b00) & 0x00580000u) {
            const uint32_t zf = R(0x8b08) >> 20 & 0x7f, zp = (R(0x8b08) & 0xfff) * 4;
            if (zf == 0x08) return fail("not modelled: Z32 as E7M19"), false;
            if ((zf != 0 && zf != 0x0b) || !zp) return fail("Z format %x pitch %u", zf, zp), false;
            if ((R(0x8b00) & 0x00400000u) && zf != 0x0b) return fail("stencil without a stencil buffer"), false;
            if (uint64_t{R(0x8b14)} * 4 + uint64_t{ymax} * zp + (xmax + 1) * (zf ? 4 : 2) > vram.size()) return fail("Z buffer"), false;
        }
        return true;
    }
    void vertices(const std::vector<uint32_t>& data) {
        const uint32_t stride = R(0x8ae0) >> 20 & 0x3f, n = static_cast<uint32_t>(data.size()), prim = R(0x8ae8);
        ++bursts;
        if (!stride || n % stride) return fail("%u vertex dwords of %u", n, stride);
        if (!prim_set) return fail("vertices without a primitive word after the end of a list");
        if (after_2d) return fail("3D work after 2D without an end of list and a cache clear");
        // 0x8ae8 (TRACE-NOTES): [30:28] 4 Gouraud, 1 to 3 flat from that vertex, bit 31 cull orientation, bit 13 T&L input
        const uint32_t shade = prim >> 28 & 7, kind = prim & 0x0fffdffcu;
        if (prim & 3) return fail("not modelled: strips and fans, %x", prim);
        if (prim & 0x2000) return fail("not modelled: vertices of the hardware T&L, %x", prim);
        if (kind == 0x00000a24u || kind == 0x00000020u) return fail("not modelled: lines and points, %x", prim);
        if ((kind != 0x01b04088u && kind != 0x000000a8u) || !shade || shade > 4) return fail("primitive %x", prim);
        if (R(0x8b00) & 1u << 11) return fail("not modelled: culling");
        if (R(0x8aac) != (1u << stride) - 1) return fail("vertex mask %x of %u dwords", R(0x8aac), stride);
        if (n / stride % 3) return fail("%u vertices: not whole triangles", n / stride);
        if (!targets_ok() || !latch()) return;
        std::vector<Vtx> v(n / stride);
        for (uint32_t i = 0; i < v.size(); ++i) {
            Vtx& o = v[i];
            o = {}, o.w = 1, o.argb = ~0u;
            for (uint32_t k = 0; k < stride; ++k) {
                const uint32_t id = (k < 8 ? R(0x8ab0) >> 4 * k : R(0x8ab4) >> 4 * (k - 8)) & 15, d = data[i * stride + k];
                switch (id) {
                case 0: o.x = f32(d); break;
                case 1: o.y = f32(d); break;
                case 2: o.z = f32(d); break;
                case 3: o.w = f32(d); break;
                case 6: o.argb = d; break;
                case 7: o.spec = d, o.has_spec = true; break;
                default:
                    if (id < 8) return fail("vertex component %u", id);
                    o.st[(id - 8) / 2][id & 1] = f32(d);
                }
            }
        }
        const uint32_t en0 = R(0x8b00), en1 = R(0x8b04);
        if (((en0 & 8) || (en1 & 1u << 18)) && !v[0].has_spec) return fail("fog or colour sum without a specular colour");
        if ((en0 & 8) && (R(0x8b3c) >> 24) != 4) return fail("fog source %x", R(0x8b3c));
        for (size_t i = 0; i < v.size(); i += 3) {
            if (shade < 4)
                for (int k = 0; k < 3; ++k) v[i + k].argb = v[i + shade - 1].argb, v[i + k].spec = v[i + shade - 1].spec;
            triangle(&v[i]);
        }
        if (kind == 0x000000a8u) ++clears;
        dirty = true;
        targets.insert(R(0x8b28) * 2);
        if (en0 & 0x00500000u) targets.insert(R(0x8b14) * 4);
    }

    // --- 3D: raster; pixel centres at integer coordinates (the driver subtracts 0.5) ---
    void triangle(const Vtx* v) {
        ++triangles;
        auto edge = [](const Vtx& a, const Vtx& b, double x, double y) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); };
        const double area = edge(v[0], v[1], v[2].x, v[2].y);
        for (int i = 0; i < 3; ++i)
            if (std::min(v[i].x, v[i].y) < -1100 || std::max(v[i].x, v[i].y) > 3200) return fail("vertex outside of the T&L guard band (range open)");
        if (area == 0) return;
        const uint32_t cx = R(0x8b68), cy = R(0x8b64);
        const int x0 = std::max(static_cast<int>(std::floor(std::min({v[0].x, v[1].x, v[2].x}))), static_cast<int>(cx >> 13 & 0x1fff));
        const int y0 = std::max(static_cast<int>(std::floor(std::min({v[0].y, v[1].y, v[2].y}))), static_cast<int>(cy >> 13 & 0x1fff));
        const int x1 = std::min(static_cast<int>(std::ceil(std::max({v[0].x, v[1].x, v[2].x}))), static_cast<int>(cx & 0x1fff));
        const int y1 = std::min(static_cast<int>(std::ceil(std::max({v[0].y, v[1].y, v[2].y}))), static_cast<int>(cy & 0x1fff));
        auto weights = [&](double x, double y, double* w) {
            for (int i = 0; i < 3; ++i) w[i] = edge(v[(i + 1) % 3], v[(i + 2) % 3], x, y) / area;
        };
        // the mask stage of stipples interpolates without the perspective divide (3D-NOTES, VERIFIED)
        auto coord = [&](double x, double y, uint32_t s, double* o) {
            double w[3], d = 0, k[2] = {};
            weights(x, y, w);
            const bool mask = R(0x8b04) >> (28 + s) & 1;
            for (int i = 0; i < 3; ++i) {
                const double p = w[i] * (mask ? 1 : v[i].w);
                k[0] += p * v[i].st[s][0], k[1] += p * v[i].st[s][1], d += p;
            }
            o[0] = k[0] / d, o[1] = k[1] / d;
        };
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                double w[3];
                weights(x, y, w);
                bool in = true;
                for (int i = 0; i < 3 && in; ++i) {
                    const Vtx &a = v[(i + 1) % 3], &b = v[(i + 2) % 3];
                    const double ex = (b.x - a.x) * (area > 0 ? 1 : -1), ey = (b.y - a.y) * (area > 0 ? 1 : -1);
                    in = w[i] > 0 || (w[i] == 0 && (ey < 0 || (ey == 0 && ex > 0))); // left and top edges
                }
                if (!in) continue;
                auto lin = [&](uint32_t Vtx::*m, int shift) {
                    double r = 0;
                    for (int i = 0; i < 3; ++i) r += w[i] * (v[i].*m >> shift & 255) / 255.0;
                    return sat(r);
                };
                Color diffuse, spec;
                for (int k = 0; k < 4; ++k) diffuse.c[k] = lin(&Vtx::argb, k == 3 ? 24 : 16 - 8 * k), spec.c[k] = lin(&Vtx::spec, k == 3 ? 24 : 16 - 8 * k);
                Color texel[4] = {};
                for (uint32_t s = 0; s < stages; ++s) {
                    double c[2], dx[2][2], dy[2][2];
                    coord(x, y, s, c);
                    const int qx = x & ~1, qy = y & ~1; // one level of detail for 2x2 pixels, as the software pipe has it
                    for (int i = 0; i < 2; ++i) coord(qx + i, qy, s, dx[i]), coord(qx, qy + i, s, dy[i]);
                    const double tw = tex[s].w, th = tex[s].h;
                    const double rho = std::max(std::hypot((dx[1][0] - dx[0][0]) * tw, (dx[1][1] - dx[0][1]) * th),
                                                std::hypot((dy[1][0] - dy[0][0]) * tw, (dy[1][1] - dy[0][1]) * th));
                    texel[s] = sample(s, c, rho);
                }
                shade(x, y, w[0] * v[0].z + w[1] * v[1].z + w[2] * v[2].z, diffuse, spec, texel);
            }
    }

    Color texel(uint32_t s, uint32_t level, int x, int y) {
        const Tex& t = tex[s];
        const int w = static_cast<int>(std::max(t.w >> level, 1u)), h = static_cast<int>(std::max(t.h >> level, 1u));
        auto wrap = [](int c, int n, uint32_t m) { // repeat 0x01, mirror 0x04, clamp to edge 0x10, border 0x44
            if (m == 0x44) return c;
            if (m == 0x10) return std::clamp(c, 0, n - 1);
            if (m == 0x04) {
                c = ((c % (2 * n)) + 2 * n) % (2 * n);
                return c < n ? c : 2 * n - 1 - c;
            }
            return ((c % n) + n) % n;
        };
        x = wrap(x, w, t.wrap & 0x55), y = wrap(y, h, t.wrap >> 1 & 0x55);
        if (x < 0 || y < 0 || x >= w || y >= h) return unpack(t.border);
        const uint32_t n = t.texel_bytes(), a = t.addr[level], p = t.pitch[level];
        if (t.dxt()) return dxt_texel(&vram[place(a + uint64_t(y / 4) * p + uint64_t(x / 4) * n, n)], t.fmt == 0x19 ? 1 : t.fmt == 0x1a ? 3 : 5, (y & 3) * 4 + (x & 3));
        const uint32_t v = load(a + uint64_t(y) * p + uint64_t(x) * n, n);
        auto f = [v](int shift, int bits) { return (v >> shift & ((1u << bits) - 1)) / static_cast<double>((1u << bits) - 1); };
        switch (t.fmt) {
        case 0x73: return unpack(v);
        case 0x74: return unpack(v | 0xff000000u);
        case 0x63: return {{f(8, 4), f(4, 4), f(0, 4), f(12, 4)}};
        case 0x62: return {{f(10, 5), f(5, 5), f(0, 5), f(15, 1)}};
        default: return {{f(10, 5), f(5, 5), f(0, 5), 1}}; // 0x60 X1R5G5B5
        }
    }
    Color plane(uint32_t s, uint32_t level, double u, double v, bool lin) {
        const Tex& t = tex[s];
        const double x = u * std::max(t.w >> level, 1u), y = v * std::max(t.h >> level, 1u);
        if (!lin) return texel(s, level, static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)));
        const int x0 = static_cast<int>(std::floor(x - 0.5)), y0 = static_cast<int>(std::floor(y - 0.5));
        const double fx = x - 0.5 - x0, fy = y - 0.5 - y0;
        Color r{};
        for (int i = 0; i < 4; ++i) {
            const Color c = texel(s, level, x0 + (i & 1), y0 + (i >> 1));
            for (int k = 0; k < 4; ++k) r.c[k] += c.c[k] * (i & 1 ? fx : 1 - fx) * (i >> 1 ? fy : 1 - fy);
        }
        return r;
    }
    Color sample(uint32_t s, const double* c, double rho) {
        const Tex& t = tex[s];
        const bool mag = t.filter & 1u << 18, min = t.filter & 1u << 15;
        const uint32_t mip = t.filter & 1u << 17 ? 2 : t.filter & 1u << 16 ? 1 : 0, last = t.levels - 1;
        const int32_t raw = static_cast<int32_t>(t.filter << 17) >> 22; // s4.5 in [14:5]
        // magnified at LOD <= 0 as in D3D, not GL 1.x's 0.5 for linear / nearest mipmap (open)
        const double lod = std::log2(std::max(rho, 1e-9)) + (mip ? raw / 32.0 : 0);
        if (lod <= 0) return plane(s, 0, c[0], c[1], mag);
        if (!mip || !last) return plane(s, 0, c[0], c[1], min);
        const double l = std::min(lod, double(last));
        if (mip == 1) return plane(s, static_cast<uint32_t>(std::min(std::ceil(l + 0.5) - 1, double(last))), c[0], c[1], min);
        const auto a = static_cast<uint32_t>(std::floor(l)), b = std::min(a + 1, last);
        const Color p = plane(s, a, c[0], c[1], min), q = plane(s, b, c[0], c[1], min);
        Color r;
        for (int k = 0; k < 4; ++k) r.c[k] = p.c[k] + (q.c[k] - p.c[k]) * (l - a);
        return r;
    }

    // --- 3D: fragments ---
    static bool compare(uint32_t f, double a, double b) { // GL order: never, less, equal, lequal, greater, notequal, gequal, always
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
    static uint32_t stencil_op(uint32_t op, uint32_t s, uint32_t ref) {
        switch (op & 7) {
        case 1: return 0;
        case 2: return ref;
        case 3: return std::min(s + 1, 255u);
        case 4: return s ? s - 1 : 0;
        case 5: return ~s & 255;
        case 6: return (s + 1) & 255;
        case 7: return (s - 1) & 255;
        default: return s;
        }
    }
    void shade(int x, int y, double z, const Color& diffuse, const Color& spec, const Color* texel) {
        const uint32_t en0 = R(0x8b00), en1 = R(0x8b04);
        Color c = diffuse;
        if (stages) {
            Color src[8] = {{{0.5, 0.5, 0.5, 0.5}}, {{1, 1, 1, 1}}, unpack(R(0x8d30)), diffuse, spec, diffuse, texel[0], texel[1]};
            for (uint32_t s = 0; s < stages; ++s) {
                bool bad;
                src[5] = combine(R(0x8d34 + 4 * s), R(0x8d44 + 4 * s), src, &bad);
                if (bad) return fail("combiner %x %x", R(0x8d34 + 4 * s), R(0x8d44 + 4 * s));
                if ((en1 >> (28 + s) & 1) && texel[s].c[3] == 0) return; // the mask stage of stipples
            }
            c = src[5];
        }
        if (en1 & 1u << 18)
            for (int k = 0; k < 3; ++k) c.c[k] = sat(c.c[k] + spec.c[k]);
        if (en0 & 8) {
            const Color fog = unpack(R(0x8b3c) & 0xffffff);
            for (int k = 0; k < 3; ++k) c.c[k] = fog.c[k] + (c.c[k] - fog.c[k]) * spec.c[3];
        }
        if ((en0 & 1u << 17) && !compare(R(0x8b18) >> 24, std::floor(c.c[3] * 255 + 0.5), R(0x8b18) >> 16 & 255)) return;

        if (en0 & 0x00580000u) {
            const uint32_t zs = R(0x8b08), zp = (zs & 0xfff) * 4, zn = (zs >> 20 & 0x7f) == 0x0b ? 4 : 2;
            const bool z24 = zn == 4, stencil = en0 & 1u << 22, ztest = en0 & 1u << 19;
            const uint64_t at = uint64_t{R(0x8b14)} * 4 + uint64_t(y) * zp + uint64_t(x) * zn;
            const uint32_t old = load(at, zn), old_z = old & (z24 ? 0xffffffu : 0xffffu), old_s = z24 ? old >> 24 : 0;
            const uint32_t nz = z24 ? e7m17(sat(z)) : static_cast<uint32_t>(std::floor(sat(z) * 65535 + 0.5));
            const uint32_t st = R(0x8b50), ops = R(0x8b54), ref = st >> 8 & 255, mask = st & 255;
            // 0x8b0c decides what reaches memory, its top byte the stencil planes (TRACE-NOTES, INFERRED)
            const uint32_t planes = en1 & 1u << 11 ? R(0x8b0c) : ~0u, wm = planes >> 24;
            const bool sp = !stencil || compare(st >> 24, ref & mask, old_s & mask), zpass = !ztest || compare(zs >> 16, nz, old_z);
            uint32_t s = old_s;
            if (stencil) s = stencil_op(!sp ? ops >> 20 : !zpass ? ops >> 16 : ops >> 12, old_s, ref), s = (s & wm) | (old_s & ~wm & 255);
            if (en0 & 1u << 20) {
                const uint32_t zv = sp && zpass ? nz : old_z, word = z24 ? zv | s << 24 : zv;
                store(at, (word & planes) | (old & ~planes), zn);
            }
            if (!sp || !zpass) return;
        }

        const uint32_t ds = R(0x8b20), n = (ds >> 16 & 0xff) == 0x33 ? 4 : 2, planes = en1 & 1u << 14 ? R(0x8b24) : ~0u;
        const uint64_t at = uint64_t{R(0x8b28)} * 2 + uint64_t(y) * ((ds & 0xfff) * 4) + uint64_t(x) * n;
        const uint32_t dv = load(at, n);
        const Color d = n == 4 ? unpack(dv) : Color{{(dv >> 11) / 31.0, (dv >> 5 & 63) / 63.0, (dv & 31) / 31.0, 1}};
        if (en0 & 2) {
            const uint32_t b = R(0x8b5c), sf = b >> 4 & 31, df = b & 15, eq = b >> 24 & 15;
            if (!(b & 1u << 20) || sf > 0x10 || eq > 3) return fail("blend %x", b);
            const Color k = unpack(R(0x8b60) >> 8 | R(0x8b60) << 24); // r g b a from the top byte down (role unproven)
            const Color s = c;
            for (int i = 0; i < 4; ++i) {
                const double sa = s.c[3], da = d.c[3];
                auto f = [&](uint32_t code, bool dst) {
                    if (dst && code >= 0xb) code += 2;
                    const double kF[17] = {0, 1, s.c[i], 1 - s.c[i], sa, 1 - sa, da, 1 - da, d.c[i], 1 - d.c[i], i == 3 ? 1 : std::min(sa, 1 - da), 0, 0,
                                           k.c[i], 1 - k.c[i], k.c[3], 1 - k.c[3]};
                    return code < 17 ? kF[code] : 0.0;
                };
                const double p = s.c[i] * f(sf, false), q = d.c[i] * f(df, true);
                c.c[i] = sat(eq == 0 ? p + q : eq == 1 ? p - q : eq == 2 ? std::max(s.c[i], d.c[i]) : std::min(s.c[i], d.c[i]));
            }
        }
        auto q = [](double v, int m) { return static_cast<uint32_t>(sat(v) * m + 0.5); };
        uint32_t v = n == 4 ? q(c.c[3], 255) << 24 | q(c.c[0], 255) << 16 | q(c.c[1], 255) << 8 | q(c.c[2], 255) : q(c.c[0], 31) << 11 | q(c.c[1], 63) << 5 | q(c.c[2], 31);
        const uint32_t rop = ds >> 24 & 15; // S = 1100, D = 1010
        v = (rop & 1 ? ~v & ~dv : 0) | (rop & 2 ? ~v & dv : 0) | (rop & 4 ? v & ~dv : 0) | (rop & 8 ? v & dv : 0);
        store(at, (v & planes) | (dv & ~planes), n);
    }
};

} // namespace emu
