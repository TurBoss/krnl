// Model of the KYRO II ISP and TSP for the host test: region array and tile lists, objects of three and four vertices,
// the opaque set before the translucent and punch-through objects, D28S4 depth and stencil per tile, twiddled and linear
// textures with mipmaps and DXT1, the combiners, the offset colour, blending and the pack modes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Words as René Rebe's kyro_state.h encodes them (KYRO-Architecture-Notes §§18-20, 43, 47, 58). Where the notes leave the
// silicon open the model takes GL's: top-left fill rule at pixel centres, colours linear on the screen, texels at their
// centres with nearest as floor, 8 bits between stages and in the blend, packing by truncation, PREVIOUS of the first
// stage the primary colour, the alpha test on the combined alpha.

#pragma once

#include "drivers/powervr-kyro/kyro_regs.h"
#include "drivers/powervr-kyro/kyro_state.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace emu {

namespace KI = fb::kyro;

struct Rgba {
    float c[4] = {}; // r g b a
};

inline float q8(float v) { return std::round(std::clamp(v, 0.0f, 1.0f) * 255.0f) / 255.0f; }
inline Rgba argb_of(uint32_t v) {
    Rgba o;
    o.c[0] = static_cast<float>(v >> 16 & 255) / 255, o.c[1] = static_cast<float>(v >> 8 & 255) / 255;
    o.c[2] = static_cast<float>(v & 255) / 255, o.c[3] = static_cast<float>(v >> 24) / 255;
    return o;
}
inline uint32_t u8_of(float v) { return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); }
inline uint32_t argb_to(const Rgba& c) { return u8_of(c.c[3]) << 24 | u8_of(c.c[0]) << 16 | u8_of(c.c[1]) << 8 | u8_of(c.c[2]); }
inline float f32(uint32_t b) {
    float f;
    memcpy(&f, &b, 4);
    return f;
}
inline uint32_t b32(float f) {
    uint32_t b;
    memcpy(&b, &f, 4);
    return b;
}
// The 16-bit texture coordinate of kyro_uv_half: 0.1m x 2^e, a field of zero holding 0.m below one half
inline float uv_half(uint32_t h) {
    const uint32_t e = h >> 11 & 15, m = h & 0x7ff;
    const float v = e ? std::ldexp(static_cast<float>(2048 + m), static_cast<int>(e) - 12) : static_cast<float>(m) / 2048.0f;
    return h & 0x8000 ? -v : v;
}
inline uint32_t expand5(uint32_t v) { return v << 3 | v >> 2; }
inline uint32_t expand6(uint32_t v) { return v << 2 | v >> 4; }

// One combine half: c0(S0) * c1(S1) + c2(S2) * c3(S3), less a half with the bias, then x1, x2, x4 or one minus it
inline float combine_half(uint32_t w, bool rgb, int ch, const Rgba& prim, const Rgba& prev, const Rgba& tex, const Rgba& cst,
                          bool textured, std::string& err, bool exact) {
    const uint32_t s[4] = {rgb ? w >> 22 & 7 : w >> 7 & 3, rgb ? w >> 25 & 3 : w >> 9 & 3, rgb ? w >> 27 & 7 : w >> 11 & 3, rgb ? w >> 30 & 3 : w >> 13 & 3};
    const uint32_t comp = rgb ? w >> 18 & 15 : w >> 3 & 15, bias = rgb ? w >> 17 & 1 : w >> 2 & 1, mode = rgb ? w >> 15 & 3 : w & 3;
    float v[4];
    for (int k = 0; k < 4; ++k) {
        const uint32_t base = s[k] & 3;
        const Rgba* src;
        if (k == 0 || k == 2) src = base == 0 ? &prim : base == 1 ? &prev : base == 2 ? &tex : &cst;
        else if (k == 1) src = base == 0 ? &prim : base == 1 ? &prev : base == 2 ? &tex : nullptr;
        else src = base == 0 ? &cst : base == 1 ? &prev : base == 2 ? &tex : nullptr;
        if (src == &tex && !textured && err.empty()) err = "combine word " + std::to_string(w) + " of an untextured object reads the texture";
        const float val = src ? src->c[!rgb || s[k] >= 4 ? 3 : ch] : 1.0f;
        v[k] = comp >> k & 1 ? 1.0f - val : val;
    }
    const float r = v[0] * v[1] + v[2] * v[3] - (bias ? 0.5f : 0.0f);
    const float o = mode == 3 ? 1.0f - std::clamp(r, 0.0f, 1.0f) : r * static_cast<float>(1 << mode);
    return exact ? std::clamp(o, 0.0f, 1.0f) : q8(o);
}
// exact: without the 8 bits between the stages
inline Rgba combine(uint32_t w, const Rgba& prim, const Rgba& prev, const Rgba& tex, const Rgba& cst, bool textured, std::string& err, bool exact = false) {
    Rgba o;
    for (int ch = 0; ch < 4; ++ch) o.c[ch] = combine_half(w, ch < 3, ch, prim, prev, tex, cst, textured, err, exact);
    return o;
}
// The A6R5G5B5 constant of state word 0
inline Rgba constant_of(uint32_t w0) {
    Rgba c;
    c.c[3] = static_cast<float>(expand6(w0 >> 15 & 63)) / 255, c.c[0] = static_cast<float>(expand5(w0 >> 10 & 31)) / 255;
    c.c[1] = static_cast<float>(expand5(w0 >> 5 & 31)) / 255, c.c[2] = static_cast<float>(expand5(w0 & 31)) / 255;
    return c;
}

inline bool compare(uint32_t f, float a, float b) {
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
inline uint32_t stencil_op(uint32_t op, uint32_t s, uint32_t ref) {
    switch (op & 7) {
    case 0: return s;
    case 1: return 0;
    case 2: return ref;
    case 3: return s < 15 ? s + 1 : 15;
    case 4: return s ? s - 1 : 0;
    case 5: return ~s & 15;
    case 6: return (s + 1) & 15;
    default: return (s - 1) & 15;
    }
}

struct Isp {
    uint8_t* vram = nullptr;
    size_t vram_bytes = 0;
    std::string err;
    uint64_t renders = 0, objects = 0, tiles = 0, linear = 0, twiddled = 0, mipmapped = 0, dxt = 0, quads = 0, two_stage = 0, punch = 0,
             translucent = 0, offset = 0, ds_loads = 0, ds_stores = 0, loaded = 0;

    void fail(const std::string& s) {
        if (err.empty()) err = s;
    }
    uint32_t rd32(uint64_t off) {
        if (off + 4 > vram_bytes) return fail("read beyond video memory"), 0;
        uint32_t v;
        memcpy(&v, vram + off, 4);
        return v;
    }
    void wr(uint64_t off, uint32_t v, uint32_t bytes) {
        if (off + bytes > vram_bytes) return fail("write beyond video memory");
        memcpy(vram + off, &v, bytes);
    }

    // --- textures ---
    struct Tex {
        uint32_t wrap[2] = {}, w = 0, h = 0, nibble = 0, cpp = 0, stride = 0, levels = 0;
        bool filter = false, mip_lin = false, mip_near = false, twiddled = false;
        float bias = 0;
        uint64_t addr = 0;
    };
    bool tex_of(uint32_t a, uint32_t b, Tex& t) {
        t.wrap[0] = a >> 30, t.wrap[1] = a >> 28 & 3, t.w = 8u << (a >> 25 & 7), t.h = 8u << (a >> 22 & 7), t.nibble = a >> 16 & 15;
        if (t.wrap[0] == 3 || t.wrap[1] == 3) return fail("wrap code 3"), false;
        if (a & 0x0020ffffu) return fail("texture word A low bits or anisotropy"), false;
        if (t.nibble != 6 && t.nibble != 1 && t.nibble != 0 && t.nibble != 2 && t.nibble != 13) return fail("texture format nibble " + std::to_string(t.nibble)), false;
        t.cpp = t.nibble == 6 ? 4 : t.nibble == 13 ? 8 : 2;
        t.filter = b >> 31, t.mip_lin = b >> 30 & 1, t.mip_near = b >> 29 & 1, t.addr = uint64_t{b & 0x7ffff} << 7;
        if (t.mip_lin && t.mip_near) return fail("both mipmap filters"), false;
        if (t.mip_lin || t.mip_near) {
            if (b & 0x01f80000u) return fail("mipmapped word B bits 24:19"), false;
            t.bias = static_cast<float>(b >> 25 & 15) * 0.25f - 1.75f, t.stride = 0, t.twiddled = true, t.levels = 0;
            for (uint32_t m = std::max(t.w, t.h); m; m >>= 1) ++t.levels;
            ++mipmapped;
        } else {
            if ((b >> 25 & 7) != 7) return fail("word B without mipmaps lacks 0x0e000000"), false;
            t.stride = b >> 19 & 63, t.twiddled = !t.stride, t.levels = 1;
            if (t.nibble == 13 && t.stride) return fail("DXT1 with a stride"), false;
        }
        twiddled += t.twiddled, linear += !t.twiddled, dxt += t.nibble == 13;
        return true;
    }
    static uint32_t lw(const Tex& t, uint32_t l) { return std::max(t.w >> l, 1u); }
    static uint32_t lh(const Tex& t, uint32_t l) { return std::max(t.h >> l, 1u); }
    static uint64_t level_off(const Tex& t, uint32_t l) {
        uint64_t o = 0;
        for (uint32_t i = 0; i < l; ++i)
            o += t.nibble == 13 ? uint64_t{std::max(lw(t, i) / 4, 1u)} * std::max(lh(t, i) / 4, 1u) * 8 : uint64_t{lw(t, i)} * lh(t, i) * t.cpp;
        return o;
    }
    Rgba texel(const Tex& t, uint32_t l, uint32_t x, uint32_t y) {
        const uint32_t w = lw(t, l), h = lh(t, l);
        if (t.nibble == 13) {
            const uint32_t bw = std::max(w / 4, 1u), bh = std::max(h / 4, 1u);
            const uint64_t at = t.addr + level_off(t, l) + uint64_t{KI::kyro_twiddle_index(x / 4, y / 4, bw, bh)} * 8;
            const uint32_t c01 = rd32(at), idx = rd32(at + 4), c0 = c01 & 0xffff, c1 = c01 >> 16;
            float p[4][4] = {};
            auto rgb = [](uint32_t c, float* o) {
                o[0] = static_cast<float>(expand5(c >> 11)), o[1] = static_cast<float>(expand6(c >> 5 & 63)), o[2] = static_cast<float>(expand5(c & 31)), o[3] = 255;
            };
            rgb(c0, p[0]), rgb(c1, p[1]);
            for (int k = 0; k < 3; ++k) {
                if (c0 > c1) p[2][k] = (2 * p[0][k] + p[1][k]) / 3, p[3][k] = (p[0][k] + 2 * p[1][k]) / 3;
                else p[2][k] = (p[0][k] + p[1][k]) / 2, p[3][k] = 0;
            }
            p[2][3] = 255, p[3][3] = c0 > c1 ? 255 : 0;
            const uint32_t i = idx >> 2 * ((y & 3) * 4 + (x & 3)) & 3;
            Rgba o;
            for (int k = 0; k < 4; ++k) o.c[k] = std::round(p[i][k]) / 255;
            return o;
        }
        const uint64_t at = t.addr + (t.twiddled ? level_off(t, l) + uint64_t{KI::kyro_twiddle_index(x, y, w, h)} * t.cpp
                                                 : uint64_t{y} * t.stride * 32 * t.cpp + uint64_t{x} * t.cpp);
        const uint32_t v = t.cpp == 4 ? rd32(at) : rd32(at & ~3ull) >> 8 * (at & 2) & 0xffff;
        // short channels by replication when twiddled, by shifting when linear (HANDOVER.md)
        const bool rep = t.twiddled;
        auto e5 = [&](uint32_t c) { return rep ? expand5(c) : c << 3; };
        auto e4 = [&](uint32_t c) { return rep ? c * 17 : c << 4; };
        uint32_t a = 255, r, g, b;
        switch (t.nibble) {
        case 6: return argb_of(v);
        case 1: r = e5(v >> 11), g = rep ? expand6(v >> 5 & 63) : (v >> 5 & 63) << 2, b = e5(v & 31); break;
        case 0: a = v >> 15 ? 255 : 0, r = e5(v >> 10 & 31), g = e5(v >> 5 & 31), b = e5(v & 31); break;
        default: a = e4(v >> 12), r = e4(v >> 8 & 15), g = e4(v >> 4 & 15), b = e4(v & 15); break;
        }
        return argb_of(a << 24 | r << 16 | g << 8 | b);
    }
    static int wrap(int i, uint32_t n, uint32_t mode) {
        const int m = static_cast<int>(n);
        if (mode == 0) return ((i % m) + m) % m;
        if (mode == 1) {
            const int k = ((i % (2 * m)) + 2 * m) % (2 * m);
            return k < m ? k : 2 * m - 1 - k;
        }
        return std::clamp(i, 0, m - 1);
    }
    Rgba sample_level(const Tex& t, uint32_t l, float u, float v) {
        const uint32_t w = lw(t, l), h = lh(t, l);
        const float x = u * static_cast<float>(w), y = v * static_cast<float>(h);
        if (!t.filter) return texel(t, l, wrap(static_cast<int>(std::floor(x)), w, t.wrap[0]), wrap(static_cast<int>(std::floor(y)), h, t.wrap[1]));
        const float xs = x - 0.5f, ys = y - 0.5f, fx = xs - std::floor(xs), fy = ys - std::floor(ys);
        const int x0 = static_cast<int>(std::floor(xs)), y0 = static_cast<int>(std::floor(ys));
        const Rgba a = texel(t, l, wrap(x0, w, t.wrap[0]), wrap(y0, h, t.wrap[1])), b = texel(t, l, wrap(x0 + 1, w, t.wrap[0]), wrap(y0, h, t.wrap[1]));
        const Rgba c = texel(t, l, wrap(x0, w, t.wrap[0]), wrap(y0 + 1, h, t.wrap[1])), d = texel(t, l, wrap(x0 + 1, w, t.wrap[0]), wrap(y0 + 1, h, t.wrap[1]));
        Rgba o;
        for (int k = 0; k < 4; ++k) o.c[k] = (a.c[k] * (1 - fx) + b.c[k] * fx) * (1 - fy) + (c.c[k] * (1 - fx) + d.c[k] * fx) * fy;
        return o;
    }
    // At (u, v) with the screen derivatives of the coordinates
    Rgba sample(const Tex& t, float u, float v, float dudx, float dvdx, float dudy, float dvdy) {
        Rgba o;
        if (t.levels == 1) {
            o = sample_level(t, 0, u, v);
        } else {
            const float w = static_cast<float>(t.w), h = static_cast<float>(t.h);
            const float rx = std::hypot(dudx * w, dvdx * h), ry = std::hypot(dudy * w, dvdy * h);
            const float lod = std::log2(std::max(std::max(rx, ry), 1e-30f)) + t.bias, last = static_cast<float>(t.levels - 1);
            if (t.mip_near) {
                o = sample_level(t, static_cast<uint32_t>(std::clamp(std::floor(lod), 0.0f, last)), u, v);
            } else {
                const float lc = std::clamp(lod, 0.0f, last), l0 = std::floor(lc), f = lc - l0;
                const Rgba a = sample_level(t, static_cast<uint32_t>(l0), u, v), b = sample_level(t, static_cast<uint32_t>(std::min(l0 + 1, last)), u, v);
                for (int k = 0; k < 4; ++k) o.c[k] = a.c[k] * (1 - f) + b.c[k] * f;
            }
        }
        for (float& c : o.c) c = q8(c);
        return o;
    }

    // --- objects ---
    struct Vtx {
        float x = 0, y = 0, z = 0, rhw = 0;
        uint32_t diffuse = 0, spec = 0, uv[2] = {};
    };
    struct Obj {
        uint32_t control = 0, isp = 0, cls = 0, state[7] = {}, stages = 0, nv = 3;
        bool spec = false;
        Vtx v[4];
        Tex tex[2];
    };
    bool object(uint64_t pb, uint32_t off, bool four, uint32_t ext_x, uint32_t ext_y, Obj& o) {
        const uint64_t at = pb + uint64_t{off} * 4;
        o.control = rd32(at), o.isp = rd32(at + 4), o.cls = o.isp >> 30, o.nv = four ? 4 : 3;
        if (o.cls == 3) return fail("class 11 object"), false;
        const uint32_t state = off / KYRO_MERGE_WINDOW * KYRO_MERGE_WINDOW + (o.control & 0x7ff);
        const uint32_t passes = o.control >> 14 & 31, stage_field = o.control >> 11 & 7;
        if ((o.control >> 24 & 3) != 2) return fail("object with fog"), false;
        if (o.control >> 23 & 1) return fail("control bit 23"), false;
        o.spec = o.control >> 22 & 1, o.stages = passes ? stage_field + 1 : 0;
        if (!passes && stage_field) return fail("stages without passes"), false;
        if (o.stages > 2) return fail("more than two stages"), false;
        if (o.spec && o.stages == 2) return fail("offset colour with two stages"), false;
        const uint32_t words = o.stages == 2 ? 7 : 4;
        if (state + words > off) return fail("state block after its object"), false;
        for (uint32_t i = 0; i < words; ++i) o.state[i] = rd32(pb + uint64_t{state + i} * 4);
        uint32_t want = 0;
        for (uint32_t s = 0; s < o.stages; ++s) {
            if (!tex_of(o.state[1 + 3 * s], o.state[2 + 3 * s], o.tex[s])) return false;
            want += 1 + o.tex[s].mip_lin;
        }
        if (passes != want) return fail("pass count " + std::to_string(passes) + " for " + std::to_string(want)), false;
        uint64_t p = at + 8;
        for (uint32_t j = 0; j < o.nv; ++j, p += 16) {
            Vtx& v = o.v[j];
            const uint32_t w = rd32(p + 12);
            v.x = f32(rd32(p)), v.y = f32(rd32(p + 4)), v.z = f32(rd32(p + 8)), v.rhw = f32(w);
            if (!(v.x >= 0 && v.y >= 0 && v.x <= static_cast<float>(ext_x) && v.y <= static_cast<float>(ext_y))) return fail("vertex outside the render extent"), false;
            if (!(v.z >= 0 && v.z <= 1)) return fail("vertex depth outside [0, 1]"), false;
            if (w < 0x33800000u || w > 0x47800000u) return fail("vertex 1/w out of range"), false;
        }
        for (uint32_t j = 0; j < o.nv; ++j) {
            Vtx& v = o.v[j];
            v.diffuse = rd32(p), p += 4;
            if (o.spec) v.spec = rd32(p), p += 4;
            for (uint32_t s = 0; s < o.stages; ++s) v.uv[s] = rd32(p), p += 4;
        }
        ++objects, quads += four, two_stage += o.stages == 2, offset += o.spec, punch += o.cls == 2, translucent += o.cls == 1;
        return true;
    }

    // Barycentric weights at a point; with test, false outside under the top-left rule
    static bool weights(const Vtx& a, const Vtx& b, const Vtx& c, float px, float py, float w[3], bool test) {
        auto edge = [](const Vtx& p, const Vtx& q, float x, float y) { return (q.x - p.x) * (y - p.y) - (q.y - p.y) * (x - p.x); };
        const float area = edge(a, b, c.x, c.y);
        if (area == 0) return false;
        const float s = area > 0 ? 1.0f : -1.0f;
        const Vtx* v[3] = {&a, &b, &c};
        for (int i = 0; i < 3; ++i) {
            const Vtx& p = *v[(i + 1) % 3];
            const Vtx& q = *v[(i + 2) % 3];
            const float e = s * edge(p, q, px, py);
            w[i] = e / (s * area);
            if (!test) continue;
            if (e < 0) return false;
            if (e == 0) { // on the edge: kept for top and left edges
                const float dx = s * (q.x - p.x), dy = s * (q.y - p.y);
                if (!(dy < 0 || (dy == 0 && dx > 0))) return false;
            }
        }
        return true;
    }

    Rgba shade(const Obj& o, uint32_t half, float px, float py) {
        const Vtx* t[3] = {&o.v[half], &o.v[half + 1], &o.v[half + 2]};
        float w[3];
        weights(*t[0], *t[1], *t[2], px, py, w, false);
        Rgba prim, off;
        for (int k = 0; k < 4; ++k) {
            const int sh = k == 3 ? 24 : 16 - 8 * k;
            float a = 0, b = 0;
            for (int j = 0; j < 3; ++j) a += static_cast<float>(t[j]->diffuse >> sh & 255) * w[j], b += static_cast<float>(t[j]->spec >> sh & 255) * w[j];
            prim.c[k] = q8(a / 255), off.c[k] = q8(b / 255);
        }
        const Rgba cst = constant_of(o.state[0]);
        Rgba c;
        if (!o.stages) {
            const Rgba none;
            c = combine(o.state[3], prim, prim, none, cst, false, err);
        } else {
            const Vtx &a = *t[0], &b = *t[1], &d = *t[2];
            const float det = (b.x - a.x) * (d.y - a.y) - (d.x - a.x) * (b.y - a.y);
            auto plane = [&](float fa, float fb, float fd, float& dx, float& dy) {
                dx = ((fb - fa) * (d.y - a.y) - (fd - fa) * (b.y - a.y)) / det;
                dy = ((fd - fa) * (b.x - a.x) - (fb - fa) * (d.x - a.x)) / det;
            };
            Rgba prev = prim;
            for (uint32_t s = 0; s < o.stages; ++s) {
                float uw[3], vw[3];
                for (int j = 0; j < 3; ++j) uw[j] = uv_half(t[j]->uv[s] >> 16) * t[j]->rhw, vw[j] = uv_half(t[j]->uv[s] & 0xffff) * t[j]->rhw;
                float qx, qy, ux, uy, vx, vy;
                plane(a.rhw, b.rhw, d.rhw, qx, qy), plane(uw[0], uw[1], uw[2], ux, uy), plane(vw[0], vw[1], vw[2], vx, vy);
                const float q = a.rhw + qx * (px - a.x) + qy * (py - a.y);
                const float U = uw[0] + ux * (px - a.x) + uy * (py - a.y), V = vw[0] + vx * (px - a.x) + vy * (py - a.y);
                const float u = U / q, v = V / q;
                const Rgba tx = sample(o.tex[s], u, v, (ux - u * qx) / q, (vx - v * qx) / q, (uy - u * qy) / q, (vy - v * qy) / q);
                prev = combine(o.state[3 + 3 * s], prim, prev, tx, cst, true, err);
            }
            c = prev;
        }
        if (o.spec)
            for (int k = 0; k < 3; ++k) c.c[k] = q8(c.c[k] + off.c[k]);
        return c;
    }
    float blend_factor(uint32_t code, bool src, const Rgba& s, const Rgba& d, int k) {
        switch (code) {
        case 0: return 0;
        case 1: return 1;
        case 2: return src ? d.c[k] : s.c[k];
        case 3: return 1 - (src ? d.c[k] : s.c[k]);
        case 4: return s.c[3];
        case 5: return 1 - s.c[3];
        default: fail("blend factor code " + std::to_string(code)); return 0;
        }
    }

    // --- one tile ---
    std::vector<uint32_t> col, sten;
    std::vector<float> depth;
    // One depth plane z0 + a dx + b dy of the first three vertices, for both halves of a strip (kyro_quad_depth_safe)
    static float depth_at(const Obj& o, float px, float py) {
        const Vtx &p = o.v[0], &q = o.v[1], &r = o.v[2];
        const double x1 = q.x - p.x, y1 = q.y - p.y, x2 = r.x - p.x, y2 = r.y - p.y, z1 = q.z - p.z, z2 = r.z - p.z, det = x1 * y2 - x2 * y1;
        if (det == 0) return p.z;
        const double a = (z1 * y2 - z2 * y1) / det, b = (z2 * x1 - z1 * x2) / det;
        return std::clamp(static_cast<float>(p.z + a * (px - p.x) + b * (py - p.y)), 0.0f, 1.0f);
    }
    std::vector<uint8_t> defined;
    std::vector<int> tag;
    std::vector<Obj> objs;
    bool zs_on = false;

    // The ISP's stencil and depth test of a fragment with their writes; false: the fragment ends
    bool test(const Obj& o, uint32_t p, float z) {
        const uint32_t isp = o.isp, zf = isp >> 27 & 7, sf = isp >> 21 & 7, cmask = isp >> 8 & 15, wmask = isp >> 4 & 15, ref = isp & 15;
        const bool zwrite = !(isp >> 24 & 1), ops = (isp >> 12 & 0x1ff) && wmask, reads = zf != 7 || (sf != 7 && cmask);
        if ((reads || zwrite || ops) && !zs_on) fail("depth or stencil without a depth buffer");
        if (reads && !defined[p]) fail("depth or stencil read before a load or clear");
        auto op = [&](uint32_t sh) { sten[p] = (sten[p] & ~wmask) | (stencil_op(isp >> sh, sten[p], ref) & wmask); };
        if (!compare(sf, static_cast<float>(ref & cmask), static_cast<float>(sten[p] & cmask))) return op(18), false;
        const float zq = f32(KI::kyro_depth_unpack(KI::kyro_depth_pack(b32(z), 0)));
        if (!compare(zf, zq, depth[p])) return op(15), false;
        op(12);
        if (zwrite) depth[p] = zq;
        if (zwrite) defined[p] = 1;
        return true;
    }

    void render_tile(uint64_t pb, uint64_t list, uint32_t tx, uint32_t ty, uint32_t ext_x, uint32_t ext_y) {
        objs.clear();
        for (uint32_t i = 0;; ++i) {
            const uint32_t e = rd32(list + uint64_t{i} * 4);
            if (!err.empty()) return;
            if (e >> 28 == 0xf) break;
            if (e != (0x40400000u | (e & 0x1fffff)) && e != (0x60600000u | (e & 0x1fffff))) return fail("tile list entry " + std::to_string(e));
            if (i > (1u << 20)) return fail("tile list without an end");
            Obj o;
            if (!object(pb, e & 0x1fffff, e & 0x20000000u, ext_x, ext_y, o)) return;
            objs.push_back(o);
        }
        if (objs.empty() || objs[0].cls || objs[0].nv != 4) return fail("tile list without the background first");
        const uint32_t x0 = tx * KI::kTileW, y0 = ty * KI::kTileH;
        std::fill(tag.begin(), tag.end(), -1);
        auto each = [&](const Obj& o, auto fn) {
            for (uint32_t h = 0; h + 2 < o.nv; ++h)
                for (uint32_t y = 0; y < KI::kTileH; ++y)
                    for (uint32_t x = 0; x < KI::kTileW; ++x) {
                        const float px = static_cast<float>(x0 + x) + 0.5f, py = static_cast<float>(y0 + y) + 0.5f;
                        float w[3];
                        if (x0 + x >= ext_x || y0 + y >= ext_y || !weights(o.v[h], o.v[h + 1], o.v[h + 2], px, py, w, true)) continue;
                        fn(h, y * KI::kTileW + x, px, py, depth_at(o, px, py));
                    }
        };
        // the opaque set resolves first: the last visible object of each pixel is shaded once
        for (size_t i = 0; i < objs.size(); ++i) {
            const Obj& o = objs[i];
            if (o.cls) continue;
            each(o, [&](uint32_t h, uint32_t p, float, float, float z) {
                if (test(o, p, z) && !(o.isp >> 25 & 1)) tag[p] = static_cast<int>(i * 2 + h);
            });
        }
        for (uint32_t p = 0; p < KI::kTileW * KI::kTileH; ++p)
            if (tag[p] >= 0)
                col[p] = argb_to(shade(objs[static_cast<size_t>(tag[p]) / 2], static_cast<uint32_t>(tag[p]) & 1, static_cast<float>(x0 + p % KI::kTileW) + 0.5f,
                                       static_cast<float>(y0 + p / KI::kTileW) + 0.5f));
        // then the translucent and punch-through objects in order
        for (const Obj& o : objs) {
            if (!o.cls) continue;
            each(o, [&](uint32_t h, uint32_t p, float px, float py, float z) {
                Rgba c;
                if (o.cls == 2 || !(o.isp >> 25 & 1)) c = shade(o, h, px, py);
                if (o.cls == 2 && !compare(o.state[0] >> 29, static_cast<float>(u8_of(c.c[3])), static_cast<float>(o.state[0] >> 21 & 255))) return;
                if (!test(o, p, z) || (o.isp >> 25 & 1)) return;
                const Rgba d = argb_of(col[p]);
                const uint32_t bs = o.control >> 29, bd = o.control >> 26 & 7;
                Rgba r;
                for (int k = 0; k < 4; ++k) r.c[k] = q8(c.c[k] * blend_factor(bs, true, c, d, k) + d.c[k] * blend_factor(bd, false, c, d, k));
                col[p] = argb_to(r);
            });
        }
        loaded += objs[0].stages != 0;
        ++tiles;
    }

    // A render as 0x680 starts it: the region array, each tile's list, depth and stencil loaded and stored per 0x610
    void render(const std::vector<uint32_t>& reg) {
        ++renders;
        auto r = [&](uint32_t off) { return reg[off / 4]; };
        const uint64_t ra = r(KI::kRegionBase), pb = r(KI::kParamBase), zs = r(KI::kZsAddr), target = r(KI::kTarget);
        const uint32_t ctl = r(KI::kZsCtl), pack = r(KI::kPackMode), stride = r(KI::kTargetStride) * 16;
        const uint32_t ext_x = (r(KI::kExtentX) >> 16) + 1, ext_y = (r(KI::kExtentY) >> 16) + 1, xt = (ctl >> 7 & 63) + 1;
        if ((ra & 0xffff) || (pb & 3) || (target & 15)) return fail("render base alignment");
        if (pack != KI::kPackArgb8888 && pack != KI::kPackRgb565 && pack != KI::kPackArgb1555 && pack != KI::kPackArgb4444) return fail("pack mode " + std::to_string(pack));
        if (xt != (ext_x + KI::kTileW - 1) / KI::kTileW) return fail("0x610 tiles other than the extent's");
        const uint32_t cpp = pack == KI::kPackArgb8888 ? 4 : 2;
        if (stride < ext_x * cpp) return fail("target stride below the extent");
        const bool load_d = ctl & KI::kZsLoadDepth, load_s = ctl & KI::kZsLoadStencil, store_d = ctl & KI::kZsStoreDepth, store_s = ctl & KI::kZsStoreStencil;
        zs_on = zs && store_d && store_s;
        if ((load_d || load_s) && !zs_on) return fail("depth load without an address or store");
        if (ctl & ~(0x3fu << 7 | KI::kZsLoadDepth | KI::kZsLoadStencil | KI::kZsStoreDepth | KI::kZsStoreStencil)) return fail("0x610 bits " + std::to_string(ctl));
        if (r(0x614) != 0x1e3ce508u || r(0x618) != 0x1e3ce508u || r(0x61c) != 0x10000u || r(0x634) != 1 || r(0x648) != 1) return fail("render register constants");
        col.assign(KI::kTileW * KI::kTileH, 0), sten.assign(col.size(), 0), depth.assign(col.size(), 0), defined.assign(col.size(), 0);
        tag.assign(col.size(), -1);
        const uint32_t cols = xt, rows = (ext_y + KI::kTileH - 1) / KI::kTileH;
        std::vector<uint8_t> seen(size_t{cols} * rows);
        for (uint32_t i = 0;; ++i) {
            if (i >= 63u * 127u) return fail("region array without its last entry");
            const uint32_t e0 = rd32(ra + 8ull * i), e1 = rd32(ra + 8ull * i + 4);
            const uint32_t tx = e0 & 63, ty = e0 >> 6 & 127;
            if ((e0 & 0x7fffe000u) || tx >= cols || ty >= rows) return fail("region entry " + std::to_string(e0));
            if (seen[ty * cols + tx]++) return fail("tile listed twice");
            if (uint64_t{e1} * 4 < pb) return fail("tile list below the parameter block");
            for (uint32_t p = 0; p < col.size(); ++p) {
                const uint64_t at = zs + ((uint64_t{ty} * KI::kTileH + p / KI::kTileW) * xt * KI::kTileW + tx * KI::kTileW + p % KI::kTileW) * 4;
                const uint32_t w = load_d || load_s ? rd32(at) : 0;
                depth[p] = load_d ? f32(KI::kyro_depth_unpack(w)) : 0.0f, sten[p] = load_s ? w & 15 : 0, defined[p] = load_d;
            }
            ds_loads += load_d || load_s;
            render_tile(pb, uint64_t{e1} * 4, tx, ty, ext_x, ext_y);
            if (!err.empty()) return;
            for (uint32_t p = 0; p < col.size(); ++p) {
                const uint32_t x = tx * KI::kTileW + p % KI::kTileW, y = ty * KI::kTileH + p / KI::kTileW;
                if (zs_on) wr(zs + (uint64_t{y} * xt * KI::kTileW + x) * 4, (KI::kyro_depth_pack(b32(depth[p]), 0) & ~15u) | sten[p], 4);
                if (x >= ext_x || y >= ext_y) continue;
                const uint32_t c = col[p];
                uint32_t v = c;
                if (pack == KI::kPackRgb565) v = (c >> 8 & 0xf800) | (c >> 5 & 0x7e0) | (c >> 3 & 0x1f);
                else if (pack == KI::kPackArgb1555) v = (c >> 16 & 0x8000) | (c >> 9 & 0x7c00) | (c >> 6 & 0x3e0) | (c >> 3 & 0x1f);
                else if (pack == KI::kPackArgb4444) v = (c >> 16 & 0xf000) | (c >> 12 & 0xf00) | (c >> 8 & 0xf0) | (c >> 4 & 0xf);
                wr(target + uint64_t{y} * stride + uint64_t{x} * cpp, v, cpp);
            }
            ds_stores += zs_on;
            if (e0 & 0x80000000u) break;
        }
        for (size_t i = 0; i < seen.size(); ++i)
            if (!seen[i]) return fail("tile missing in the region array");
    }
};

} // namespace emu
