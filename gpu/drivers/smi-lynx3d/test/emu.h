// Model of the Silicon Motion Lynx3DM / Lynx3D for the host test: the VGA and extended registers, the drawing engine
// and the 3D engine from its vertex registers
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// From docs/lynx3d of mesa-remeber. Where the documents leave the hardware open, the model takes GL's rules (docs/LYNX3D.md
// lists them): pixel centres at integer coordinates with the top-left rule, colours linear in the window, texture
// coordinates S / W and T / W per pixel, the level of detail per pixel, levels of at least 8 x 8 texels that repeat at
// their stored size, the 32 bpp fill of the drawing engine leaves the alpha byte.

#pragma once

#include "drivers/common/test/ddc_eeprom.h"
#include "drivers/common/test/model.h"
#include "drivers/smi-lynx3d/lynx3d_regs.h"
#include <cmath>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace emu {

namespace R = fb::lynx3d;

struct Card {
    std::vector<uint8_t> vram;
    bool c0720 = true;
    uint32_t dpr[0x400 / 4] = {};
    uint32_t vpr[0x40] = {};
    uint8_t sr[256] = {}, cr[256] = {}, gr[256] = {}, attr[32] = {}, misc = 0;
    uint8_t sr_idx = 0, cr_idx = 0, gr_idx = 0, attr_idx = 0, pel = 0xff;
    bool attr_ff = false, retrace = false;
    uint32_t palette[256] = {}, dac_at = 0;
    DdcSlave* ddc = nullptr;
    std::function<void(const std::string&)> error;
    std::function<bool(int, int)> dbg;
    uint64_t triangles = 0, pixels = 0, fills = 0, copies = 0, perspective = 0;

    void fail(const char* f, uint32_t a = 0, uint32_t b = 0) {
        char s[200];
        snprintf(s, sizeof(s), f, a, b);
        if (error) error(s);
    }
    uint32_t D(uintptr_t off) const { return dpr[off / 4]; }
    float Df(uintptr_t off) const {
        float f;
        memcpy(&f, &dpr[off / 4], 4);
        return f;
    }

    // --- VGA, by the offset from 0x3c0 ---
    uint8_t vga_in(uint32_t off) {
        switch (off) {
        case 0x01: return attr[attr_idx & 31];
        case 0x04: return sr_idx;
        case 0x05: return sr_in(sr_idx);
        case 0x06: return pel;
        case 0x0c: return misc;
        case 0x0e: return gr_idx;
        case 0x0f: return gr[gr_idx];
        case 0x14: return cr_idx;
        case 0x15: return cr[cr_idx];
        case 0x1a: attr_ff = false, retrace = !retrace; return retrace ? 8 : 0;
        default: return fail("VGA read of %x", off + 0x3c0), 0;
        }
    }
    uint8_t sr_in(uint8_t i) {
        if (i == R::kSrStatus) return R::kSr16FifoEmpty; // the model is done at once
        if (i == R::kSrDdc) {
            const uint8_t in = (ddc && ddc->scl ? R::kDdcSclIn : 0) | (ddc && ddc->line_sda() ? R::kDdcSdaIn : 0);
            return static_cast<uint8_t>((sr[i] & 0x33u) | in);
        }
        return sr[i];
    }
    void vga_out(uint32_t off, uint8_t v) {
        switch (off) {
        case 0x00:
            if (!attr_ff) attr_idx = v;
            else attr[attr_idx & 31] = v;
            attr_ff = !attr_ff;
            return;
        case 0x02: misc = v; return;
        case 0x04: sr_idx = v; return;
        case 0x05:
            sr[sr_idx] = v;
            if (sr_idx == R::kSrDdc && ddc) ddc->update(v & R::kDdcSclOut, v & R::kDdcSdaOut);
            return;
        case 0x06: pel = v; return;
        case 0x08: dac_at = v * 3u; return;
        case 0x09:
            if (dac_at < 768) {
                const uint32_t i = dac_at / 3, k = dac_at % 3;
                palette[i] = (palette[i] & ~(0xffu << (16 - 8 * k))) | uint32_t{v} << (16 - 8 * k), ++dac_at;
            }
            return;
        case 0x0e: gr_idx = v; return;
        case 0x0f: gr[gr_idx] = v; return;
        case 0x14: cr_idx = v; return;
        case 0x15:
            if (cr_idx < 8 && (cr[0x11] & 0x80)) return fail("CRTC register %x written while locked", cr_idx);
            cr[cr_idx] = v;
            return;
        default: return fail("VGA write of %x", off + 0x3c0);
        }
    }

    // --- registers of BAR 0 from the DPR on ---
    uint32_t read(uint32_t off) {
        if (off >= R::kVpr && off < R::kVpr + 0x100 && !(off & 3)) {
            const uint32_t v = vpr[(off - R::kVpr) / 4];
            if (off == R::kVprBase) vpr[(off - R::kVpr) / 4] &= c0720 ? 0x7fffffffu : ~0x00100000u; // latched at the retrace
            return v;
        }
        if (off < 0x400 && !(off & 3)) return dpr[off / 4];
        return fail("read of %x", off), 0;
    }
    void write(uint32_t off, uint32_t v, uint32_t n) {
        if (n == 2 && off == R::kDpr0e) {
            if (c0720) fail("DPR0E written on the 0720");
            dpr[3] = (dpr[3] & 0xffff) | v << 16;
            return;
        }
        if (n != 4 || (off & 3)) return fail("write of %x", off);
        if (off >= R::kVpr && off < R::kVpr + 0x100) {
            vpr[(off - R::kVpr) / 4] = v;
            return;
        }
        if (off >= 0x400) return fail("write of %x", off);
        if (off >= R::kZInit && off < 0x400) {
            if (sr[R::kSr3d] & R::kSr663dOff) return fail("3D register %x with the 3D engine off", off);
            if (!c0720 && (off == R::kAlphaRef || off == R::kTexBlend || off == R::kCmd2)) return fail("0720 register %x on the 0820", off);
            if (off > R::kFogColor && off < R::kVtx) return fail("3D register %x", off);
            if (off >= R::kVtx + 3 * R::kVtxStride && off < 0x300) return fail("vertex register %x", off);
        }
        dpr[off / 4] = v;
        if (off == R::kDprDim && (D(R::kDprCmd) & R::kCmdQuick)) blt();
        for (uint32_t s = 0; s < 3; ++s)
            if (off == R::vtx(s, R::kVgo)) {
                if (s != 2) fail("Go of vertex set %u", s);
                draw();
            }
    }

    uint8_t* at(uint64_t a, uint32_t n = 1) {
        static uint8_t dummy[4];
        if (a + n > vram.size()) return fail("access beyond memory at %x", static_cast<uint32_t>(a)), dummy;
        return &vram[a];
    }
    uint32_t ld(uint64_t a, uint32_t n) {
        uint32_t v = 0;
        memcpy(&v, at(a, n), n);
        return v;
    }
    void st(uint64_t a, uint32_t n, uint32_t v) { memcpy(at(a, n), &v, n); }

    // --- drawing engine ---
    void blt() {
        const uint32_t cmd = D(R::kDprCmd), fmt = D(R::kDprFmt) & 0x300000u, rop = cmd & 0xff;
        const uint32_t unit = fmt == R::kFmt16 ? 2 : fmt == R::kFmt32 ? 4 : 1;
        const uint32_t dp = D(R::kDprPitch) >> 16, sp = D(R::kDprPitch) & 0xffff, w = D(R::kDprDim) >> 16, h = D(R::kDprDim) & 0xffff;
        const uint64_t db = uint64_t{D(R::kDprDstBase)} << 3, sb = uint64_t{D(R::kDprSrcBase)} << 3;
        const uint32_t dx = D(R::kDprDst) >> 16, dy = D(R::kDprDst) & 0xffff;
        if (D(R::kDprWidth) != D(R::kDprPitch)) fail("window widths %x, pitches %x", D(R::kDprWidth), D(R::kDprPitch));
        if (!w || !h || !dp) return fail("drawing engine: %u x %u", w, h);
        const uint32_t plane = D(R::kDprPlane);
        if (unit != 2 && plane != ~0u) return fail("plane mask %x beyond 16 bpp", plane);
        if (rop == R::kRopPat) {
            if (cmd & R::kCmdRtl) return fail("fill from the right");
            if (D(R::kDprPatLo) != ~0u || D(R::kDprPatHi) != ~0u) return fail("fill with a pattern");
            ++fills;
            const uint32_t fg = D(R::kDprFg);
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x) {
                    const uint64_t a = db + uint64_t{dy + y} * dp * unit + uint64_t{dx + x} * unit;
                    if (fmt == R::kFmt24) st(a, 1, fg >> 8 * ((dx + x) % 3) & 0xff);
                    else if (unit == 2) st(a, 2, (ld(a, 2) & ~plane) | (fg & plane & 0xffff));
                    else if (unit == 4) st(a, 4, (ld(a, 4) & 0xff000000u) | (fg & 0xffffff));
                    else st(a, 1, fg & 0xff);
                }
            return;
        }
        if (rop != R::kRopCopy) return fail("ROP %x", rop);
        ++copies;
        const bool rtl = cmd & R::kCmdRtl;
        uint32_t sx = D(R::kDprSrc) >> 16, sy = D(R::kDprSrc) & 0xffff, tx = dx, ty = dy;
        if (rtl) {
            if (sx + 1 < w || sy + 1 < h || tx + 1 < w || ty + 1 < h) return fail("copy from the right at %u, %u", sx, sy);
            sx -= w - 1, sy -= h - 1, tx -= w - 1, ty -= h - 1;
        }
        for (uint32_t i = 0; i < h; ++i) {
            const uint32_t y = rtl ? h - 1 - i : i;
            for (uint32_t k = 0; k < w; ++k) {
                const uint32_t x = rtl ? w - 1 - k : k;
                const uint64_t to = db + uint64_t{ty + y} * dp * unit + uint64_t{tx + x} * unit, from = sb + uint64_t{sy + y} * sp * unit + uint64_t{sx + x} * unit;
                st(to, unit, ld(from, unit));
            }
        }
    }

    // --- texture unit ---
    struct Tex {
        uint64_t base;
        uint32_t fmt, lw, lh, wrap, filter, levels, last;
        bool mip;
    };
    Color texel(const Tex& t, uint32_t level, int x, int y) {
        const uint32_t sw = std::max(1u << t.lw >> level, 8u), sh = std::max(1u << t.lh >> level, 8u), bytes = t.fmt == R::kTex8888 ? 4 : 2;
        auto wrap = [&](int v, uint32_t n) -> uint32_t {
            const int m = static_cast<int>(n);
            switch (t.wrap) {
            case R::kWrapRepeat: return static_cast<uint32_t>(((v % m) + m) % m);
            case R::kWrapMirror: {
                const int p = ((v % (2 * m)) + 2 * m) % (2 * m);
                return static_cast<uint32_t>(p < m ? p : 2 * m - 1 - p);
            }
            case R::kWrapClamp: return static_cast<uint32_t>(v < 0 ? 0 : v >= m ? m - 1 : v);
            default: return fail("texture border mode"), 0;
            }
        };
        const uint32_t ux = wrap(x, sw), uy = wrap(y, sh);
        uint64_t off = t.base;
        for (uint32_t l = 0; l < level; ++l) off += uint64_t{std::max(1u << t.lw >> l, 8u)} * std::max(1u << t.lh >> l, 8u) * bytes;
        const uint32_t row = sw * bytes, bx = ux * bytes;
        const uint32_t v = ld(off + (uy / 8) * 8 * row + (bx / 16) * 128 + (uy % 8) * 16 + bx % 16, bytes);
        auto ch = [](uint32_t val, uint32_t bits) { return val / static_cast<double>((1u << bits) - 1); };
        switch (t.fmt) {
        case R::kTex8888: return unpack(v);
        case R::kTex4444: return {{ch(v >> 8 & 15, 4), ch(v >> 4 & 15, 4), ch(v & 15, 4), ch(v >> 12, 4)}};
        case R::kTex1555: return {{ch(v >> 10 & 31, 5), ch(v >> 5 & 31, 5), ch(v & 31, 5), static_cast<double>(v >> 15)}};
        case R::kTex565: return {{ch(v >> 11, 5), ch(v >> 5 & 63, 6), ch(v & 31, 5), 1}};
        default: return fail("texture format %u", t.fmt), Color{};
        }
    }
    Color sample_level(const Tex& t, uint32_t level, double u, double v, bool linear) {
        const double s = std::ldexp(1.0, -static_cast<int>(level)), x = u * s, y = v * s;
        if (!linear) return texel(t, level, static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)));
        // bilinear with texel centres at integers: the driver moved the coordinates by half a texel
        const double fx = std::floor(x), fy = std::floor(y), ax = x - fx, ay = y - fy;
        const int ix = static_cast<int>(fx), iy = static_cast<int>(fy);
        Color o{};
        const Color c00 = texel(t, level, ix, iy), c10 = texel(t, level, ix + 1, iy), c01 = texel(t, level, ix, iy + 1), c11 = texel(t, level, ix + 1, iy + 1);
        for (int k = 0; k < 4; ++k) o.c[k] = (c00.c[k] * (1 - ax) + c10.c[k] * ax) * (1 - ay) + (c01.c[k] * (1 - ax) + c11.c[k] * ax) * ay;
        return o;
    }
    Color sample(const Tex& t, double u, double v, double lambda, double off) {
        const bool linear = t.filter & 1;
        if (!t.mip || lambda <= 0) return sample_level(t, 0, u, v, linear);
        lambda = std::min(lambda, static_cast<double>(t.last));
        auto lvl = [&](uint32_t l) {
            const double s = std::ldexp(1.0, static_cast<int>(l));
            // texel x of level l at level-0 coordinate u (centres at integers after the move): (u + off) / s - off
            return sample_level(t, l, ((u + off) / s - off) * s, ((v + off) / s - off) * s, linear);
        };
        const bool between = t.filter == R::kFiltMipLinear || t.filter == R::kFiltTrilinear;
        if (!between) {
            const uint32_t l = lambda <= 0.5 ? 0u : std::min(static_cast<uint32_t>(std::ceil(lambda + 0.5)) - 1u, t.last);
            return lvl(l);
        }
        const uint32_t l0 = std::min(static_cast<uint32_t>(std::floor(lambda)), t.last), l1 = std::min(l0 + 1, t.last);
        const double f = lambda - std::floor(lambda);
        const Color a = lvl(l0), b = lvl(l1);
        Color o;
        for (int k = 0; k < 4; ++k) o.c[k] = a.c[k] * (1 - f) + b.c[k] * f;
        return o;
    }

    // --- texture blend unit ---
    static double clamp1(double v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
    Color blend_unit(uint32_t tb, const Color& dif, const Color& spec, const Color& tex, double factor) {
        auto arg = [&](uint32_t a, int ch, bool alpha) {
            const uint32_t sel = a >> 2;
            const Color& c = sel == 0 ? dif : sel == 1 ? spec : tex;
            double v = sel == 3 ? factor : (alpha || (a & R::kArgReplicate)) ? c.c[3] : c.c[ch];
            if (a & R::kArgComplement) v = 1 - v;
            return v;
        };
        auto op = [&](uint32_t o, uint32_t a1, uint32_t a2, int ch, bool alpha) {
            const double x = arg(a1, ch, alpha), y = arg(a2, ch, alpha);
            switch (o) {
            case R::kTopSelect1: return x;
            case R::kTopSelect2: return y;
            case R::kTopModulate: return x * y;
            case R::kTopModulate2x: return clamp1(2 * x * y);
            case R::kTopModulate4x: return clamp1(4 * x * y);
            case R::kTopAdd: return clamp1(x + y);
            case R::kTopAddSigned: return clamp1(x + y - 0.5);
            case R::kTopBlendDiffuse: return x * dif.c[3] + y * (1 - dif.c[3]);
            case R::kTopBlendTexture: return x * tex.c[3] + y * (1 - tex.c[3]);
            case R::kTopBlendFactor: return x * factor + y * (1 - factor);
            default: return fail("texture blend op %u", o), 0.0;
            }
        };
        Color o;
        for (int ch = 0; ch < 3; ++ch) o.c[ch] = op(tb >> 10 & 15, tb >> 5 & 31, tb & 31, ch, false);
        o.c[3] = op(tb >> 26 & 15, tb >> 21 & 31, tb >> 16 & 31, 3, true);
        return o;
    }
    Color combine_0820(uint32_t mode, const Color& d, const Color& t) {
        Color o = d;
        switch (mode) {
        case R::kC0820Decal: o = t; break;
        case R::kC0820Modulate: for (int k = 0; k < 3; ++k) o.c[k] = t.c[k] * d.c[k]; o.c[3] = t.c[3]; break;
        case R::kC0820DecalAlpha: for (int k = 0; k < 3; ++k) o.c[k] = t.c[k] * t.c[3] + d.c[k] * (1 - t.c[3]); break;
        case R::kC0820ModulateAlpha: for (int k = 0; k < 4; ++k) o.c[k] = t.c[k] * d.c[k]; break;
        case R::kC0820Untextured: break;
        default: fail("0820 combine %x", mode);
        }
        return o;
    }

    static bool compare(uint32_t f, double a, double b) { // never, >, =, >=, <, !=, <=, always
        switch (f) {
        case 0: return false;
        case 1: return a > b;
        case 2: return a == b;
        case 3: return a >= b;
        case 4: return a < b;
        case 5: return a != b;
        case 6: return a <= b;
        default: return true;
        }
    }

    // --- 3D engine: one triangle of the three vertex sets ---
    void draw() {
        const uint32_t cmd0 = D(R::kCmd0), cmd1 = D(R::kCmd1), cmd2 = c0720 ? D(R::kCmd2) : 0, go = D(R::vtx(2, R::kVgo));
        if (!(go & R::kGoAll) || (go & ~(R::kGoAll | R::kGoPerspOff))) return fail("Go %x", go);
        if (cmd1 & 7) return fail("draw command %u", cmd1 & 7);
        if (cmd1 & (R::kC1Dither | 1u << 30 | 1u << 31)) return fail("CMD1 %x", cmd1);
        ++triangles;
        if (!(go & R::kGoPerspOff)) ++perspective;
        const uint32_t fbf = cmd1 >> 21 & 3, cpp = fbf == R::kFb8888 ? 4 : 2;
        const uint64_t fb = uint64_t{D(R::kFbBase)} << 3, zb = uint64_t{D(R::kZBase)} << 3;
        const uint32_t cstride = D(R::kStrides) >> 16 & 0xfff, zstride = D(R::kStrides) & 0xfff;
        const uint32_t cpitch = cpp == 4 ? cstride : cstride * 2;
        const uint32_t cx0 = D(R::kClipTl) & 0xffff, cy0 = D(R::kClipTl) >> 16, cx1 = D(R::kClipBr) & 0xffff, cy1 = D(R::kClipBr) >> 16;
        struct V {
            double x, y, z, w, s, t;
            Color d, sp;
        } v[3];
        for (uint32_t i = 0; i < 3; ++i) {
            V& o = v[i];
            o.x = Df(R::vtx(i, R::kVx)), o.y = Df(R::vtx(i, R::kVy)), o.z = Df(R::vtx(i, R::kVz)), o.w = Df(R::vtx(i, R::kVrhw));
            o.s = Df(R::vtx(i, R::kVs)), o.t = Df(R::vtx(i, R::kVt));
            o.d = unpack(D(R::vtx(i, R::kVdiffuse))), o.sp = unpack(D(R::vtx(i, R::kVspecular)));
            if (!(o.x >= 0) || !(o.y >= 0) || o.x >= cx1 + 1 || o.y >= cy1 + 1) return fail("vertex at %d, %d beyond the target", static_cast<int>(o.x), static_cast<int>(o.y));
            if (!(o.z >= 0 && o.z <= 65535)) return fail("vertex depth");
            if ((go & R::kGoPerspOff) && o.w != R::kAffineW) return fail("1/W of an affine triangle");
            if (!(o.w > 0)) return fail("1/W");
        }
        const double area = (v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[2].x - v[0].x) * (v[1].y - v[0].y);
        if (area == 0) return;
        const bool tex_on = cmd0 & R::kC0Texture;
        Tex t{};
        if (tex_on) {
            t.base = uint64_t{D(R::kTexBase) & 0x3fffffffu} << (c0720 ? 4 : 3), t.fmt = cmd0 >> 8 & 7, t.lw = cmd0 >> 4 & 15, t.lh = cmd0 & 15;
            t.wrap = cmd0 >> 14 & 3, t.filter = cmd0 >> 11 & 7, t.mip = cmd0 & R::kC0Mipmap;
            if (t.lw < 3 || t.lh < 3 || t.lw > 8 || t.lh > 8) return fail("texture size %u x %u", t.lw, t.lh);
            if (t.mip != (t.filter >= R::kFiltMipNearest)) return fail("mipmap bit and filter %u", t.filter);
            t.levels = std::max(t.lw, t.lh) + 1;
            t.last = c0720 && (cmd2 & R::kC2LodClamp) ? std::min(cmd2 & 15, t.levels - 1) : t.levels - 1;
        }
        // edges: inside where all edge functions agree with the area, on an edge for top and left edges only
        auto edge = [&](int a, int b, double px, double py) { return (v[b].x - v[a].x) * (py - v[a].y) - (v[b].y - v[a].y) * (px - v[a].x); };
        auto top_left = [&](int a, int b) {
            const double dx = v[b].x - v[a].x, dy = v[b].y - v[a].y;
            return area > 0 ? (dy < 0 || (dy == 0 && dx > 0)) : (dy > 0 || (dy == 0 && dx < 0));
        };
        const int xmin = static_cast<int>(std::ceil(std::min({v[0].x, v[1].x, v[2].x}))), xmax = static_cast<int>(std::floor(std::max({v[0].x, v[1].x, v[2].x})));
        const int ymin = static_cast<int>(std::ceil(std::min({v[0].y, v[1].y, v[2].y}))), ymax = static_cast<int>(std::floor(std::max({v[0].y, v[1].y, v[2].y})));
        // plane equations of the attributes
        auto plane = [&](double a0, double a1, double a2, double& dx, double& dy) {
            dx = ((a1 - a0) * (v[2].y - v[0].y) - (a2 - a0) * (v[1].y - v[0].y)) / area;
            dy = ((a2 - a0) * (v[1].x - v[0].x) - (a1 - a0) * (v[2].x - v[0].x)) / area;
        };
        double sdx, sdy, tdx, tdy, wdx, wdy;
        plane(v[0].s, v[1].s, v[2].s, sdx, sdy), plane(v[0].t, v[1].t, v[2].t, tdx, tdy), plane(v[0].w, v[1].w, v[2].w, wdx, wdy);
        const double off = tex_on && (t.filter & 1) ? 0.5 : 0.0;
        for (int py = ymin; py <= ymax; ++py)
            for (int px = xmin; px <= xmax; ++px) {
                double e[3];
                bool in = true;
                const int ea[3] = {1, 2, 0}, eb[3] = {2, 0, 1};
                for (int k = 0; k < 3; ++k) {
                    e[k] = edge(ea[k], eb[k], px, py);
                    const double s = area > 0 ? e[k] : -e[k];
                    in &= s > 0 || (s == 0 && top_left(ea[k], eb[k]));
                }
                if (!in) continue;
                if (px < static_cast<int>(cx0) || py < static_cast<int>(cy0) || px > static_cast<int>(cx1) || py > static_cast<int>(cy1))
                    return fail("pixel %d, %d outside the clip rectangle", px, py);
                const double b0 = e[0] / area, b1 = e[1] / area, b2 = e[2] / area;
                auto lerp = [&](double a0, double a1, double a2) { return a0 * b0 + a1 * b1 + a2 * b2; };
                const bool show = dbg && dbg(px, py);
                ++pixels;
                Color dif, spec;
                for (int k = 0; k < 4; ++k) dif.c[k] = lerp(v[0].d.c[k], v[1].d.c[k], v[2].d.c[k]), spec.c[k] = lerp(v[0].sp.c[k], v[1].sp.c[k], v[2].sp.c[k]);
                Color c = dif;
                if (tex_on) {
                    const double s = lerp(v[0].s, v[1].s, v[2].s), tt = lerp(v[0].t, v[1].t, v[2].t), w = lerp(v[0].w, v[1].w, v[2].w);
                    const double u = s / w, vv = tt / w;
                    // the level of detail from the differences in the 2 x 2 pixel quad
                    const int qx = px & ~1, qy = py & ~1;
                    auto uv = [&](int x, int y, double& ou, double& ov) {
                        const double ddx = x - px, ddy = y - py, ww = w + wdx * ddx + wdy * ddy;
                        ou = (s + sdx * ddx + sdy * ddy) / ww, ov = (tt + tdx * ddx + tdy * ddy) / ww;
                    };
                    double u0, v0, u1, v1, u2, v2;
                    uv(qx, qy, u0, v0), uv(qx + 1, qy, u1, v1), uv(qx, qy + 1, u2, v2);
                    const double rho = std::max(std::hypot(u1 - u0, v1 - v0), std::hypot(u2 - u0, v2 - v0));
                    const double lambda = rho > 0 ? std::log2(rho) : -1e9;
                    const Color tc = sample(t, u, vv, lambda, off);
                    if (show) printf("    model %d,%d: u %f v %f lambda %f texel %f %f %f %f\n", px, py, u + off, vv + off, lambda, tc.c[0], tc.c[1], tc.c[2], tc.c[3]);
                    c = c0720 ? blend_unit(D(R::kTexBlend), dif, spec, tc, (D(R::kAlphaRef) & 0xff) / 255.0) : combine_0820(cmd0 & R::kC0820Mask, dif, tc);
                } else if (!c0720 && (cmd0 & R::kC0820Mask) != R::kC0820Untextured) {
                    return fail("0820 combine without a texture");
                }
                if (cmd1 & R::kC1Specular)
                    for (int k = 0; k < 3; ++k) c.c[k] = clamp1(c.c[k] + spec.c[k]);
                if ((cmd1 >> 15 & 3) == 2) {
                    const double f = clamp1(spec.c[3]);
                    const Color fc = unpack(D(R::kFogColor));
                    for (int k = 0; k < 3; ++k) c.c[k] = c.c[k] * f + fc.c[k] * (1 - f);
                } else if (cmd1 >> 15 & 3) {
                    return fail("fog mode %u", cmd1 >> 15 & 3);
                }
                if (show)
                    for (int k = 0; k < 3; ++k) printf("    vertex %f %f z %f w %f e %g\n", v[k].x, v[k].y, v[k].z, v[k].w, e[k]);
                if (show) printf("    model %d,%d: alpha %f ref %u func %u, z %f of %u func %u\n", px, py, c.c[3], D(R::kAlphaRef) >> 8 & 0xff, cmd2 >> 16 & 7,
                                 lerp(v[0].z, v[1].z, v[2].z), ld(zb + uint64_t{static_cast<uint32_t>(py)} * zstride * 2 + static_cast<uint32_t>(px) * 2u, 2), cmd0 >> 28 & 7);
                if (c0720 && !compare(alpha_inv(cmd2 >> 16 & 7), std::floor(clamp1(c.c[3]) * 255 + 0.5), D(R::kAlphaRef) >> 8 & 0xff)) continue;
                const uint64_t za = zb + uint64_t{static_cast<uint32_t>(py)} * zstride * 2 + static_cast<uint32_t>(px) * 2u;
                if (cmd0 & R::kC0ZEnable) {
                    const double z = std::floor(std::min(65535.0, std::max(0.0, lerp(v[0].z, v[1].z, v[2].z))) + 0.5);
                    if (!compare(cmd0 >> 28 & 7, z, ld(za, 2))) continue;
                    if (cmd0 & R::kC0ZUpdate) st(za, 2, static_cast<uint32_t>(z));
                } else if (cmd0 & R::kC0ZUpdate) {
                    return fail("Z update without Z");
                }
                const uint64_t ca = fb + uint64_t{static_cast<uint32_t>(py)} * cpitch + static_cast<uint32_t>(px) * cpp;
                const uint32_t old = ld(ca, cpp);
                Color dst = fbf == R::kFb565 ? Color{{(old >> 11) / 31.0, (old >> 5 & 63) / 63.0, (old & 31) / 31.0, 1}}
                          : fbf == R::kFb1555 ? Color{{(old >> 10 & 31) / 31.0, (old >> 5 & 31) / 31.0, (old & 31) / 31.0, static_cast<double>(old >> 15 & 1)}}
                                              : unpack(old);
                for (int k = 0; k < 4; ++k) c.c[k] = clamp1(c.c[k]);
                if (cmd1 & R::kC1Blend) {
                    Color o;
                    const uint32_t sf = cmd1 >> 5 & 15, df = cmd1 >> 9 & 15;
                    for (int k = 0; k < 4; ++k) o.c[k] = clamp1(c.c[k] * factor(sf, true, k, c, dst) + dst.c[k] * factor(df, false, k, c, dst));
                    c = o;
                }
                auto q = [&](int k, uint32_t max) { return static_cast<uint32_t>(std::floor(c.c[k] * max + 0.5)); };
                const uint32_t pix = fbf == R::kFb565 ? q(0, 31) << 11 | q(1, 63) << 5 | q(2, 31)
                                   : fbf == R::kFb1555 ? q(3, 1) << 15 | q(0, 31) << 10 | q(1, 31) << 5 | q(2, 31)
                                                       : q(3, 255) << 24 | q(0, 255) << 16 | q(1, 255) << 8 | q(2, 255);
                if (show) printf("    model %d,%d: colour %f %f %f %f -> %x\n", px, py, c.c[0], c.c[1], c.c[2], c.c[3], pix);
                st(ca, cpp, pix);
            }
    }
    static uint32_t alpha_inv(uint32_t a) { return a == 0 ? 7 : a == 7 ? 0 : a; } // CMD2 always 0, never 7
    double factor(uint32_t f, bool src, int k, const Color& s, const Color& d) {
        if (src) {
            switch (f) {
            case R::kSrcZero: return 0;
            case R::kSrcOne: return 1;
            case R::kSrcDstColor: return d.c[k];
            case R::kSrcInvDstColor: return 1 - d.c[k];
            case R::kSrcSrcAlpha: return s.c[3];
            case R::kSrcInvSrcAlpha: return 1 - s.c[3];
            case R::kSrcDstAlpha: return d.c[3];
            case R::kSrcInvDstAlpha: return 1 - d.c[3];
            case R::kSrcAlphaSat: return k == 3 ? 1 : std::min(s.c[3], 1 - d.c[3]);
            case R::kSrcSrcColor: return s.c[k];
            case R::kSrcInvSrcColor: return 1 - s.c[k];
            }
        } else {
            switch (f) {
            case R::kDstZero: return 0;
            case R::kDstOne: return 1;
            case R::kDstSrcColor: return s.c[k];
            case R::kDstInvSrcColor: return 1 - s.c[k];
            case R::kDstSrcAlpha: return s.c[3];
            case R::kDstInvSrcAlpha: return 1 - s.c[3];
            case R::kDstDstAlpha: return d.c[3];
            case R::kDstInvDstAlpha: return 1 - d.c[3];
            case R::kDstDstColor: return d.c[k];
            case R::kDstInvDstColor: return 1 - d.c[k];
            }
        }
        fail("blend factor %u", f);
        return 0;
    }
};

} // namespace emu
