// Model of the 3Dlabs Permedia 2 and Permedia 3 for the host test: command DMA with Sync fences, the rectangle,
// trapezoid and 2D unit operations, Delta unit triangles with textures in the native layouts, and what the hardware
// does not take (registers that locked it up, unsupported fills, coordinates out of range)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <functional>
#include <string>
#include <vector>

namespace emu {

namespace R = fb::pm;
namespace G = fb::glint;

struct Card {
    bool pm3 = false;
    std::vector<uint8_t> vram;
    std::vector<uint32_t> tag = std::vector<uint32_t>(0x800);
    std::vector<uint32_t> ctl = std::vector<uint32_t>(0x8000 / 4);
    std::deque<uint32_t> out;
    uint8_t* dma = nullptr; // the host memory behind bus address dma_pa
    uint32_t dma_pa = 0;
    size_t dma_bytes = 0;
    uint32_t palette[256] = {}, pal_index = 0, pal_step = 0, pal_rgb = 0;
    uint8_t tvp[0x40] = {}, rd[0x800] = {};
    std::function<void(const std::string&)> error;
    std::function<bool(int, int)> dbg;
    uint64_t triangles = 0, flips = 0, fills = 0, copies = 0, monos = 0, batches = 0, words = 0, pixels = 0;
    // a rectangle waiting for its bit mask words
    uint32_t mono_left = 0, mono_x = 0, mono_y = 0, mono_w = 0, mono_ox = 0, mono_oy = 0;

    void fail(const char* f, uint32_t a = 0, uint32_t b = 0) {
        char s[200];
        snprintf(s, sizeof(s), f, a, b);
        if (error) error(s);
    }
    uint32_t load(uint64_t at, uint32_t n) {
        if (at + n > vram.size()) return fail("read at %x", static_cast<uint32_t>(at)), 0;
        uint32_t v = 0;
        for (uint32_t i = 0; i < n; ++i) v |= uint32_t{vram[at + i]} << 8 * i;
        return v;
    }
    void store(uint64_t at, uint32_t v, uint32_t n) {
        if (at + n > vram.size()) return fail("write at %x", static_cast<uint32_t>(at));
        for (uint32_t i = 0; i < n; ++i) vram[at + i] = static_cast<uint8_t>(v >> 8 * i);
    }
    float f(uint32_t t) const {
        float v;
        memcpy(&v, &tag[t], 4);
        return v;
    }
    uint32_t max_coord() const { return pm3 ? R::kPm3MaxCoord : R::kPm2MaxCoord; }

    // --- host side ---
    uint32_t read(uint32_t off) {
        if (off == G::kInFifoSpace) return 256;
        if (off == G::kOutFifoWords) return static_cast<uint32_t>(out.size());
        if (off == G::kOutputFifo) {
            if (out.empty()) return fail("output FIFO read when empty"), 0;
            const uint32_t v = out.front();
            out.pop_front();
            return v;
        }
        if (off == G::kDmaCount) return 0;
        if (off == R::kRdData) return rd[(ctl[R::kRdIndexHigh / 4] << 8 | ctl[R::kRdIndexLow / 4]) & 0x7ff];
        if (off >= G::kTagBase) return tag[(off - G::kTagBase) / 8 & 0x7ff];
        return off / 4 < ctl.size() ? ctl[off / 4] : 0;
    }
    void write(uint32_t off, uint32_t v) {
        if (off >= G::kTagBase) return exec((off - G::kTagBase) / 8 & 0x7ff, v);
        if (off / 4 < ctl.size()) ctl[off / 4] = v;
        if (off == G::kDmaCount && v) return run(ctl[G::kDmaAddress / 4], v);
        if (off == R::kDacWriteAddr) pal_index = v & 255, pal_step = 0, pal_rgb = 0;
        if (off == R::kDacData) {
            pal_rgb = pal_rgb << 8 | (v & 255);
            if (++pal_step == 3) palette[pal_index] = pal_rgb & 0xffffff, pal_index = (pal_index + 1) & 255, pal_step = 0, pal_rgb = 0;
        }
        if (off == R::kDacIndexData) tvp[ctl[R::kDacWriteAddr / 4] & 0x3f] = static_cast<uint8_t>(v);
        if (off == R::kRdData && pm3) rd[(ctl[R::kRdIndexHigh / 4] << 8 | ctl[R::kRdIndexLow / 4]) & 0x7ff] = static_cast<uint8_t>(v);
    }

    // --- the command stream ---
    void run(uint32_t pa, uint32_t n) {
        if (pa < dma_pa || pa - dma_pa + uint64_t{n} * 4 > dma_bytes) return fail("DMA of %u words at %x", n, pa);
        const uint8_t* p = dma + (pa - dma_pa);
        auto word = [p](uint32_t i) {
            uint32_t v;
            memcpy(&v, p + i * 4, 4);
            return abi::le32_to_cpu(v);
        };
        ++batches, words += n;
        for (uint32_t i = 0; i < n;) {
            const uint32_t c = word(i++), t = G::cmd_tag(c);
            if (G::cmd_mode(c) == 2) {
                for (uint32_t m = G::cmd_count(c), k = 0; m; m >>= 1, ++k)
                    if (m & 1) {
                        if (i >= n) return fail("indexed command past the batch end");
                        exec((t & ~15u) | k, word(i++));
                    }
                continue;
            }
            if (G::cmd_mode(c) == 3) return fail("command mode 3: %x", c);
            const uint32_t count = G::cmd_count(c) + 1, step = G::cmd_mode(c) == 1;
            if (i + count > n) return fail("command %x past the batch end", c);
            for (uint32_t k = 0; k < count; ++k) exec(t + k * step, word(i++));
        }
        if (mono_left) fail("batch ended inside a bit mask rectangle");
    }

    void exec(uint32_t t, uint32_t v) {
        if (t == G::kBitMaskPattern && mono_left) return mono(v);
        if (mono_left) fail("tag %x inside a bit mask rectangle", t);
        tag[t] = v;
        switch (t) {
        case G::kRouterMode:
            if (!pm3) fail("RouterMode on a Permedia 2 (locked it up, Mesa permedia)");
            break;
        case G::kSync:
            if ((tag[G::kFilterMode] & G::kFilterSyncTagData) != G::kFilterSyncTagData) fail("Sync without FilterMode");
            out.push_back(G::kSync), out.push_back(v);
            break;
        case G::kRender: render(v); break;
        case R::kRender2D: render2d(v); break;
        case R::kDrawTriangle: triangle(v); break;
        case G::kSuspendUntilFrameBlank: ctl[R::kScreenBase / 4] = v, ++flips; break;
        default: break;
        }
    }

    // --- pixels ---
    uint32_t fb_cpp() const {
        if (pm3) {
            const uint32_t s = tag[R::kPixelSize] & 3;
            return s == 0 ? 4 : s == 1 ? 2 : 1;
        }
        const uint32_t s = tag[R::kFbReadPixel] & 3;
        return s == 0 ? 1 : s == 1 ? 2 : 4;
    }
    uint32_t pp_pitch(uint32_t mode) {
        const uint32_t code = mode & 0x1ff;
        for (const G::Pp& p : G::kPp)
            if (uint32_t(p.p0 | p.p1 << 3 | p.p2 << 6) == code) return p.width;
        return fail("partial products %x", code), 1;
    }
    uint64_t fb_at(uint32_t x, uint32_t y, uint32_t n) {
        if (pm3) return tag[R::kFbWriteBufferAddr0] + (uint64_t{y} * tag[R::kFbWriteBufferWidth0] + x) * n;
        return (uint64_t{tag[G::kFbWindowBase]} + uint64_t{y} * pp_pitch(tag[G::kFbReadMode]) + x) * n;
    }
    // FBBlockColor and the write masks are 32 bit patterns over memory: each byte takes the byte of its address
    static uint32_t pattern(uint32_t v, uint64_t at) {
        const uint32_t r = 8 * static_cast<uint32_t>(at & 3);
        return r ? v >> r | v << (32 - r) : v;
    }
    void put(uint32_t x, uint32_t y, uint32_t px, uint32_t n, uint32_t mask) {
        const uint64_t at = fb_at(x, y, n);
        px = pattern(px, at), mask = pattern(mask, at);
        const uint32_t old = load(at, n), m = mask & pattern(tag[G::kFbSoftwareWriteMask], at);
        store(at, (old & ~m) | (px & m), n);
        ++pixels;
    }
    // GL logic operation op on source and destination bits (GLINT LogicalOpMode codes are in GL order)
    static uint32_t rop(uint32_t op, uint32_t s, uint32_t d) {
        static const uint8_t kTable[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15}; // bit 2 s + d
        uint32_t r = 0;
        for (uint32_t k = 0; k < 4; ++k)
            if (kTable[op & 15] >> k & 1) r |= (k & 2 ? s : ~s) & (k & 1 ? d : ~d);
        return r;
    }

    // Render: rectangles of the 2D operations (fills, copies, bit masks) and the fast fill trapezoids of the Permedia 3
    void render(uint32_t cmd) {
        const uint32_t prim = cmd & (3u << 6), n = fb_cpp(), mask = tag[G::kFbHardwareWriteMask];
        if (prim == G::kRenderTrapezoid) {
            if (!(cmd & G::kRenderFastFill)) return fail("trapezoid without the Delta unit: %x", cmd);
            if (!pm3) return fail("Permedia 2 trapezoid fill");
            if (n == 4) return fail("block fill of 32 bit pixels: covers part of a span only (measured)");
            const uint32_t x0 = tag[G::kStartXDom] >> 16, x1 = tag[G::kStartXSub] >> 16, y0 = tag[G::kStartY] >> 16, h = tag[G::kCount];
            if (tag[G::kdXDom] || tag[G::kdXSub] || tag[G::kdY] != 1u << 16) return fail("fill trapezoid slopes");
            if (x1 > max_coord() + 1 || y0 + h > max_coord() + 1) return fail("fill to %u, %u", x1, y0 + h);
            ++fills;
            for (uint32_t y = y0; y < y0 + h; ++y)
                for (uint32_t x = x0; x < x1; ++x) put(x, y, tag[G::kFbBlockColor], n, mask);
            return;
        }
        if (prim != G::kRenderRectangle) return fail("render %x without the Delta unit", cmd);
        if (pm3) return fail("rectangle render on a Permedia 3");
        const uint32_t ox = tag[G::kRectangleOrigin] & 0xfff, oy = tag[G::kRectangleOrigin] >> 16 & 0xfff;
        const uint32_t w = tag[G::kRectangleSize] & 0xfff, h = tag[G::kRectangleSize] >> 16 & 0xfff;
        if (ox + w > max_coord() + 1 || oy + h > max_coord() + 1) return fail("rectangle to %u, %u", ox + w, oy + h);
        if (cmd & G::kRenderSyncOnBitMask) {
            if (!(cmd & G::kRenderFastFill)) return fail("bit mask without block fill");
            ++monos, mono_left = w * h, mono_x = mono_y = 0, mono_w = w, mono_ox = ox, mono_oy = oy;
            return;
        }
        if (cmd & G::kRenderFastFill) {
            ++fills;
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x) put(ox + x, oy + y, tag[G::kFbBlockColor], n, mask);
            return;
        }
        if (!(tag[G::kFbReadMode] & R::kFbReadSource)) return fail("rectangle without block fill or source read");
        if ((tag[G::kLogicalOpMode] & 0x1f) != (G::kLogicOpEnable | 3u << 1)) return fail("copy without the copy logic op");
        ++copies;
        const bool packed = tag[G::kFbReadMode] & R::kFbReadPacked;
        const int32_t delta = static_cast<int32_t>(tag[G::kFbSourceOffset] << 8) >> 8;
        const bool fx = cmd & G::kRenderIncreaseX, fy = cmd & G::kRenderIncreaseY;
        const uint32_t lim = tag[G::kPackedDataLimits], lx0 = lim >> 16 & 0xfff, lx1 = lim & 0xfff;
        const int32_t rel = static_cast<int32_t>(lim) >> 29;
        const int64_t base = tag[G::kFbWindowBase], pitch = pp_pitch(tag[G::kFbReadMode]);
        for (uint32_t j = 0; j < h; ++j)
            for (uint32_t i = 0; i < w; ++i) {
                const int64_t y = oy + (fy ? j : h - 1 - j), x = ox + (fx ? i : w - 1 - i);
                if (!packed) {
                    const int64_t to = base + y * pitch + x;
                    store(static_cast<uint64_t>(to) * n, load(static_cast<uint64_t>(to + delta) * n, n), n);
                    continue;
                }
                if (n != 2) return fail("packed copy of %u byte pixels", n);
                for (uint32_t k = 0; k < 2; ++k) { // the pixels of the word inside the limits
                    const int64_t px = 2 * x + (fx ? k : 1 - k);
                    if (px < lx0 || px >= lx1) continue;
                    const int64_t to = base + y * pitch + px;
                    store(static_cast<uint64_t>(to) * 2, load(static_cast<uint64_t>(to + delta - rel) * 2, 2), 2);
                }
            }
    }
    // each row starts with a new mask word; RasterizerMode bit 0 takes bit 31 first
    void mono(uint32_t v) {
        const bool msb = tag[G::kRasterizerMode] & 1;
        for (uint32_t b = 0; b < 32 && mono_left; ++b) {
            const bool on = msb ? v >> (31 - b) & 1 : v >> b & 1;
            if (on) put(mono_ox + mono_x, mono_oy + mono_y, tag[G::kFbBlockColor], fb_cpp(), tag[G::kFbHardwareWriteMask]);
            --mono_left;
            if (++mono_x == mono_w) {
                mono_x = 0, ++mono_y;
                break;
            }
        }
    }

    // Permedia 3 2D unit: span copies through the source read buffer, the user scissor clipping the widened rectangle
    void render2d(uint32_t cmd) {
        if (!pm3) return fail("Render2D on a Permedia 2");
        const uint32_t cfg = tag[R::kConfig2D];
        if (!(cfg & R::kPm3Config2DFbWriteEnable) || (cfg & R::pm3_config2d_rop(15)) != R::pm3_config2d_rop(3)) return fail("Config2D %x", cfg);
        if (!(cmd & R::kPm3Render2DSpan) || !(cmd & R::kPm3Render2DFbSourceRead)) return fail("Render2D %x", cmd);
        const uint32_t w = cmd & 0xfff, h = cmd >> 16 & 0xfff, py = tag[R::kRectanglePosition] >> 16;
        const int32_t x0 = static_cast<int16_t>(tag[R::kRectanglePosition] & 0xffff), sx = static_cast<int16_t>(tag[R::kFbSourceReadBufferOffset] & 0xffff),
                      sy = static_cast<int16_t>(tag[R::kFbSourceReadBufferOffset] >> 16);
        const uint32_t smin = tag[G::kScissorMinXY], smax = tag[G::kScissorMaxXY], n = fb_cpp();
        const bool fx = cmd & R::kPm3Render2DXPositive, fy = cmd & R::kPm3Render2DYPositive;
        if (!(cfg & R::kPm3Config2DUserScissor) || !(tag[G::kScissorMode] & G::kScissorUser)) return fail("2D copy without the user scissor");
        if ((x0 + sx) & 31) return fail("2D source column %u not 32 pixel aligned", static_cast<uint32_t>(x0 + sx));
        ++copies;
        for (uint32_t j = 0; j < h; ++j)
            for (uint32_t i = 0; i < w; ++i) {
                const int32_t y = static_cast<int32_t>(py + (fy ? j : h - 1 - j)), x = x0 + static_cast<int32_t>(fx ? i : w - 1 - i);
                if (x < static_cast<int32_t>(smin & 0xffff) || x >= static_cast<int32_t>(smax & 0xffff) || y < static_cast<int32_t>(smin >> 16) ||
                    y >= static_cast<int32_t>(smax >> 16))
                    continue;
                const uint64_t from = tag[R::kFbSourceReadBufferAddr] + (uint64_t(y + sy) * tag[R::kFbSourceReadBufferWidth] + uint64_t(x + sx)) * n;
                store(fb_at(static_cast<uint32_t>(x), static_cast<uint32_t>(y), n), load(from, n), n);
            }
    }

    // --- 3D ---
    struct Rgba {
        double c[4]; // r, g, b, a in [0, 1]
    };
    static double widen(uint32_t v, uint32_t bits) { return static_cast<double>(v) / ((1u << bits) - 1); }
    static Rgba decode(uint32_t fmt, uint32_t v, bool pm3) {
        auto f = [v](int shift, uint32_t bits) { return widen(v >> shift & ((1u << bits) - 1), bits); };
        if (fmt == (pm3 ? R::kPm3Tex8888 : R::kFmt8888)) return {{f(16, 8), f(8, 8), f(0, 8), f(24, 8)}};
        if (fmt == (pm3 ? R::kPm3Tex565 : R::kFmt565)) return {{f(11, 5), f(5, 6), f(0, 5), 1.0}};
        if (fmt == (pm3 ? R::kPm3Tex4444 : R::kFmt4444)) return {{f(8, 4), f(4, 4), f(0, 4), f(12, 4)}};
        if (fmt == (pm3 ? R::kPm3Tex5551 : R::kFmt5551)) return {{f(10, 5), f(5, 5), f(0, 5), f(15, 1)}};
        if (pm3 && fmt == R::kPm3TexB2G3R3) return {{f(5, 3), f(2, 3), f(0, 2), 1.0}};
        return {{0, 0, 0, 0}};
    }
    // Texel index on one axis: 0 clamp to the border, 1 repeat, 2 mirrored repeat, 3 clamp to the edge
    static int wrap(int v, int size, uint32_t mode, bool& border) {
        switch (mode) {
        case 1: return ((v % size) + size) % size;
        case 2: {
            const int p = ((v % (2 * size)) + 2 * size) % (2 * size);
            return p < size ? p : 2 * size - 1 - p;
        }
        case 3: return std::clamp(v, 0, size - 1);
        default:
            if (v < 0 || v >= size) border = true;
            return std::clamp(v, 0, size - 1);
        }
    }
    static uint32_t morton5(uint32_t v) { return (v & 1) | (v & 2) << 1 | (v & 4) << 2 | (v & 8) << 3 | (v & 16) << 4; }

    struct Unit {
        uint32_t fmt = 0, cpp = 4, wl = 0, hl = 0, levels = 1, swrap = 1, twrap = 1, min = 0, slot0 = 0, border = 0;
        bool mag_linear = false, no_alpha = false;
    };
    // Permedia 2: the bound level; Permedia 3: levels in slots
    Rgba texel(const Unit& u, uint32_t level, int x, int y) {
        bool border = false;
        uint64_t at;
        if (!pm3) {
            x = wrap(x, 1 << u.wl, u.swrap, border), y = wrap(y, 1 << u.hl, u.twrap, border);
            const uint32_t tmf = tag[R::kTextureMapFormat], pitch = pp_pitch(tmf);
            uint64_t idx = uint64_t(y) * pitch + uint32_t(x);
            if (tmf & R::kTmfSubpatch) idx = uint64_t(y >> 5) * 32 * pitch + (morton5(y & 31) << 1) + uint64_t(x >> 5) * 1024 + morton5(x & 31);
            at = (uint64_t{tag[R::kTextureBaseAddress]} + idx) * u.cpp;
        } else {
            // levels are read as at least 2 x 2 texels (Windows driver padding)
            const int w = std::max((1 << u.wl) >> level, 2), h = std::max((1 << u.hl) >> level, 2);
            x = wrap(x, w, u.swrap, border), y = wrap(y, h, u.twrap, border);
            if (border) return abgr(u.border);
            const uint32_t slot = u.slot0 + level, mw = tag[R::kTextureMapWidth0 + slot], pitch = mw & 0xfff, layout = mw >> 13 & 3;
            if (layout == 1 || layout == 2) fail("texture map width layout %x", mw);
            const uint64_t idx = layout == 3 ? uint64_t(y & ~1) * pitch + (y & 1) * 2 + uint64_t(x & ~1) * 2 + (x & 1) : uint64_t(y) * pitch + uint32_t(x);
            at = tag[R::kTextureBaseAddr0 + slot] + idx * u.cpp;
        }
        Rgba c = decode(u.fmt, load(at, u.cpp), pm3);
        if (u.no_alpha) c.c[3] = 1;
        return c;
    }
    // Texel centres at half integers of the level's texels
    Rgba filter(const Unit& u, uint32_t level, double s, double t, bool linear) {
        if (!linear) return texel(u, level, static_cast<int>(std::floor(s)), static_cast<int>(std::floor(t)));
        const double x = s - 0.5, y = t - 0.5;
        const int x0 = static_cast<int>(std::floor(x)), y0 = static_cast<int>(std::floor(y));
        const double fx = x - x0, fy = y - y0;
        Rgba r{};
        for (int i = 0; i < 4; ++i) {
            const Rgba c = texel(u, level, x0 + (i & 1), y0 + (i >> 1));
            for (int k = 0; k < 4; ++k) r.c[k] += c.c[k] * (i & 1 ? fx : 1 - fx) * (i >> 1 ? fy : 1 - fy);
        }
        return r;
    }

    struct Vtx {
        double x, y, z, c[4], f, s[2][3]; // s, t, q of each unit
    };
    Vtx vertex(uint32_t store) {
        Vtx v{};
        for (int k = 0; k < 4; ++k) v.c[k] = f(store + R::kVsR + k);
        v.f = f(store + R::kVsR + 4), v.x = f(store + R::kVsR + 5), v.y = f(store + R::kVsR + 6), v.z = f(store + R::kVsR + 7);
        for (int k = 0; k < 3; ++k) v.s[0][k] = f(store + R::kVsS + k), v.s[1][k] = f(store - R::kPm3VsS1Below + R::kVsS + k);
        return v;
    }
    Unit unit(uint32_t i) {
        Unit u;
        if (!pm3) {
            const uint32_t trm = tag[R::kTextureReadMode], tdf = tag[R::kTextureDataFormat], tmf = tag[R::kTextureMapFormat];
            u.fmt = (tdf & 0xf) | (tdf >> 6 & 1) << 4, u.no_alpha = tdf & R::kTdfNoAlpha;
            u.cpp = (tmf >> R::kTmfTexelShift & 3) == R::kTexel32 ? 4 : 2;
            u.wl = trm >> R::kTrmWidthShift & 15, u.hl = trm >> R::kTrmHeightShift & 15, u.mag_linear = trm & R::kTrmBilinear;
            // the Permedia 2 clamp is to the edge
            const uint32_t sw = trm >> R::kTrmSWrapShift & 3, tw = trm >> R::kTrmTWrapShift & 3;
            u.swrap = sw ? sw : 3, u.twrap = tw ? tw : 3;
            if (!(trm & R::kTrmEnable)) fail("texture read mode off with a textured primitive");
            if (u.wl > 11 || u.hl > 11) fail("texture map of 2^%u x 2^%u", u.wl, u.hl);
            if ((tmf & R::kTmfSubpatch) && (u.wl < 5 || u.hl < 5)) fail("subpatch texture below 32 texels");
            return u;
        }
        const uint32_t trm = tag[i ? R::kTextureReadMode1 : R::kTextureReadMode0], tim = tag[i ? R::kTextureIndexMode1 : R::kTextureIndexMode0];
        const uint32_t tcm = tag[R::kTextureCoordMode], tfm = tag[R::kTextureFilterMode];
        if (!(trm & R::kPm3TrmEnable) || !(tim & R::kPm3TimEnable) || !(tcm & R::kPm3TcmEnable) || !(tfm & R::kPm3TfmEnable))
            fail("texture unit %u off with a textured primitive", i);
        u.fmt = tfm >> (i ? R::kPm3TfmFormat1Shift : R::kPm3TfmFormat0Shift) & 15;
        const uint32_t ts = trm >> R::kPm3TrmTexelShift & 3;
        u.cpp = ts == 0 ? 1 : ts == 1 ? 2 : 4;
        u.wl = trm >> R::kPm3TrmWidthShift & 15, u.hl = trm >> R::kPm3TrmHeightShift & 15;
        u.slot0 = trm >> R::kPm3TrmBaseShift & 15, u.levels = (trm >> R::kPm3TrmMaxShift & 15) - u.slot0 + 1;
        const uint32_t cs = tcm >> (i ? R::kPm3TcmUnit1SWrapShift : R::kPm3TcmSWrapShift) & 3;
        const uint32_t ct = tcm >> (i ? R::kPm3TcmUnit1TWrapShift : R::kPm3TcmTWrapShift) & 3;
        const uint32_t is = tim >> R::kPm3TimSWrapShift & 3, it = tim >> R::kPm3TimTWrapShift & 3;
        // TextureCoordMode mirrors, TextureIndexMode repeats then (a mirror there too shifts linear filtering, measured)
        if ((cs == 2 && is != 1) || (ct == 2 && it != 1)) fail("mirrored repeat with index mode wraps %x", tim);
        if ((cs == 1 && is != 1) || (is == 1 && cs != 1 && cs != 2) || (ct == 1 && it != 1) || (it == 1 && ct != 1 && ct != 2)) fail("coordinate and index mode wraps differ: %x %x", tcm, tim);
        u.swrap = cs == 2 ? 2 : is, u.twrap = ct == 2 ? 2 : it;
        u.mag_linear = tim & R::kPm3TimMagLinear, u.min = tim >> R::kPm3TimMinShift & 7;
        u.border = tag[i ? R::kTextureBorderColor1 : R::kTextureBorderColor0];
        if ((tim >> R::kPm3TimWidthShift & 15) != u.wl || (tim >> R::kPm3TimHeightShift & 15) != u.hl) fail("index and read mode sizes differ");
        return u;
    }
    // Level and filter of a sample at level of detail lambda (log2 of texels of level 0 per pixel)
    Rgba sample(const Unit& u, uint32_t i, double s, double t, double lambda) {
        if (!pm3) return filter(u, 0, s, t, u.mag_linear);
        uint32_t min = u.min;
        if (!(tag[R::kTextureCoordMode] & R::kPm3TcmLod)) { // the level of the primitive from LOD, LOD1
            const uint32_t l = std::min(tag[i ? R::kLod1 : R::kLod] >> 8, u.levels - 1);
            const bool mip = min >= 2;
            if (mip) min = (min - 2) >> 1;
            const bool linear = (mip && l) || lambda > 0 ? min & 1 : u.mag_linear;
            return filter(u, l, s / (1 << l), t / (1 << l), linear);
        }
        const uint32_t bias = tag[R::kTextureLodBiasS], range = tag[R::kLodRange0];
        lambda += static_cast<int16_t>(bias & 0xffff) / 256.0;
        lambda = std::clamp(lambda, (range & 0xfff) / 256.0, (range >> 12 & 0xfff) / 256.0);
        if (lambda <= 0 || min < 2) return filter(u, 0, s, t, lambda <= 0 ? u.mag_linear : (min & 1));
        const bool linear = min == 4 || min == 5, mip_linear = min == 3 || min == 5;
        const uint32_t last = u.levels - 1, a = std::min(static_cast<uint32_t>(std::floor(lambda)), last);
        if (!mip_linear) return filter(u, a, s / (1 << a), t / (1 << a), linear); // the hardware truncates the level of detail
        const uint32_t b = std::min(a + 1, last);
        const double fr = a == last ? 0 : lambda - std::floor(lambda);
        const Rgba ca = filter(u, a, s / (1 << a), t / (1 << a), linear), cb = filter(u, b, s / (1 << b), t / (1 << b), linear);
        Rgba r;
        for (int k = 0; k < 4; ++k) r.c[k] = ca.c[k] * (1 - fr) + cb.c[k] * fr;
        return r;
    }

    static bool compare(uint32_t func, uint32_t a, uint32_t b) { // GL order: a passes against reference b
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
    static Rgba abgr(uint32_t v) { return {{(v & 255) / 255.0, (v >> 8 & 255) / 255.0, (v >> 16 & 255) / 255.0, (v >> 24) / 255.0}}; }
    // Permedia 3 composite stage word over previous, fragment, constant, texture 0 and texture 1 colours
    Rgba composite(uint32_t word, const Rgba* src, bool alpha_word) {
        const uint32_t a1 = word >> R::kPm3TcArg1Shift & 15, a2 = word >> R::kPm3TcArg2Shift & 15, iv = word >> R::kPm3TcIShift & 7;
        const uint32_t op = word >> R::kPm3TcOpShift & 15, scale = word >> R::kPm3TcScaleShift & 3;
        if (!(word & 1) || a1 > 9 || a2 > 9 || iv > 4 || op > 5 || !scale) fail("composite word %x", word);
        auto val = [&](uint32_t arg, int k) { return (arg & 1) || alpha_word ? src[arg >> 1].c[3] : src[arg >> 1].c[k]; };
        Rgba o{};
        for (int k = 0; k < 4; ++k) {
            double x = val(a1, k), y = val(a2, k), i = src[std::min(iv, 4u)].c[3];
            if (word & R::kPm3TcInvArg1) x = 1 - x;
            if (word & R::kPm3TcInvArg2) y = 1 - y;
            if (word & R::kPm3TcInvI) i = 1 - i;
            const double r = op == 0 ? (word & R::kPm3TcSelectArg2 ? y : x) : op == 1 ? x + y : op == 2 ? x + y - 0.5 : op == 3 ? x - y : op == 4 ? x * y : x * (1 - i) + y * i;
            o.c[k] = std::clamp(r * (1 << (scale - 1)), 0.0, 1.0);
        }
        return o;
    }

    void fragment(int x, int y, const Vtx& p, const double* lambda, const Unit* units, uint32_t nunits) {
        const uint32_t render = tag[R::kDrawTriangle];
        double c[4] = {p.c[0], p.c[1], p.c[2], p.c[3]};
        if (render & G::kRenderTexture) {
            Rgba t[2] = {};
            for (uint32_t i = 0; i < nunits; ++i) t[i] = sample(units[i], i, p.s[i][0], p.s[i][1], lambda[i]);
            if (dbg && dbg(x, y))
                fprintf(stderr, "DBG %d,%d st %.4f %.4f lambda %.3f tex %.3f %.3f %.3f %.3f c %.3f %.3f %.3f %.3f\n", x, y, p.s[0][0], p.s[0][1], lambda[0],
                        t[0].c[0], t[0].c[1], t[0].c[2], t[0].c[3], c[0], c[1], c[2], c[3]);
            if (!pm3) {
                if (const uint32_t yuv = tag[R::kYuvMode] >> 1 & 3) { // chroma test on the filtered texel alpha
                    const uint32_t a = static_cast<uint32_t>(t[0].c[3] * 255 + 0.5), lo = tag[R::kChromaLower] >> 24, hi = tag[R::kChromaUpper] >> 24;
                    const bool inside = a >= lo && a <= hi;
                    if (yuv == 1 ? !inside : inside) return;
                }
                const uint32_t tcm = tag[G::kTextureColorMode], op = tcm & 0xe;
                if (!(tcm & R::kTcmEnable)) fail("texture colour mode off");
                for (int k = 0; k < 3; ++k)
                    c[k] = op == R::kTcmModulate ? c[k] * t[0].c[k] : op == R::kTcmDecal ? c[k] * (1 - t[0].c[3]) + t[0].c[k] * t[0].c[3] : t[0].c[k];
                c[3] = op == R::kTcmModulate ? c[3] * t[0].c[3] : op == R::kTcmDecal ? c[3] : t[0].c[3];
            } else if (tag[R::kTextureApplicationMode] == R::kPm3TamComposite && tag[R::kTextureCompositeMode] == 1) {
                Rgba src[5] = {{{c[0], c[1], c[2], c[3]}}, {{c[0], c[1], c[2], c[3]}}, abgr(tag[R::kTextureCompositeFactor0]), t[0], t[1]};
                Rgba col = composite(tag[R::kTextureCompositeColor0], src, false), al = composite(tag[R::kTextureCompositeAlpha0], src, true);
                src[0] = {{col.c[0], col.c[1], col.c[2], al.c[3]}}, src[2] = abgr(tag[R::kTextureCompositeFactor1]);
                col = composite(tag[R::kTextureCompositeColor1], src, false), al = composite(tag[R::kTextureCompositeAlpha1], src, true);
                c[0] = col.c[0], c[1] = col.c[1], c[2] = col.c[2], c[3] = al.c[3];
            } else { // GL_BLEND by the application unit: C = Cf (1 - Ct) + Cc Ct
                const uint32_t tam = tag[R::kTextureApplicationMode], aop = tam >> R::kPm3TamAopShift & 7;
                const Rgba e = abgr(tag[R::kTextureEnvColor]);
                if (!(tam & 1) || (tam >> R::kPm3TamCopShift & 7) != R::kPm3TamOpLerp || tag[R::kTextureCompositeMode]) fail("application mode %x", tam);
                for (int k = 0; k < 3; ++k) c[k] = c[k] * (1 - t[0].c[k]) + e.c[k] * t[0].c[k];
                c[3] = aop == R::kPm3TamOpModulate ? c[3] * t[0].c[3] : aop == R::kPm3TamOpLerp ? c[3] * (1 - t[0].c[3]) + e.c[3] * t[0].c[3] : c[3];
            }
        }
        if ((render & G::kRenderFog) && (tag[G::kFogMode] & 1)) {
            const Rgba fc = abgr(tag[G::kFogColor]);
            const double fv = std::clamp(p.f, 0.0, 1.0);
            for (int k = 0; k < 3; ++k) c[k] = c[k] * fv + fc.c[k] * (1 - fv);
        }
        uint32_t c8[4];
        for (int k = 0; k < 4; ++k) c8[k] = static_cast<uint32_t>(std::clamp(c[k], 0.0, 1.0) * 255 + 0.5);
        if (pm3 && (tag[G::kAlphaTestMode] & 1) && !compare(tag[G::kAlphaTestMode] >> 1, c8[3], tag[G::kAlphaTestMode] >> 4 & 255)) return;
        if (!depth_stencil(p.z, x, y)) return;
        write_color(x, y, c8);
    }

    // Local buffer: depth test, stencil test and their writes (depth in bits 0-23 or 0-15, stencil in 24-31)
    bool depth_stencil(double z, int x, int y) {
        const uint32_t dm = tag[G::kDepthMode], sm = pm3 ? tag[G::kStencilMode] : 0;
        if (!(dm & 1) && !(sm & 1)) return true;
        uint64_t at;
        uint32_t n;
        bool reads, writes;
        if (!pm3) {
            n = 2, reads = tag[G::kLbReadMode] & R::kLbReadDest;
            writes = (tag[G::kLbWriteMode] & 1) && !(tag[G::kWindow] & G::kWindowDisableLbUpdate);
            at = uint64_t{tag[G::kLbWindowBase]} * 2 + (uint64_t(y) * pp_pitch(tag[G::kLbReadMode]) + uint32_t(x)) * 2;
        } else {
            const uint32_t rm = tag[R::kLbDestReadMode], wm = tag[G::kLbWriteMode];
            n = wm & R::kPm3LbmPacked16 ? 2 : 4, reads = rm & 1, writes = wm & 1;
            if ((rm >> R::kPm3LbmWidthShift & 0xfff) != (wm >> R::kPm3LbmWidthShift & 0xfff)) fail("local buffer read and write widths differ");
            at = tag[R::kLbWriteBufferAddr] + (uint64_t(y) * (wm >> R::kPm3LbmWidthShift & 0xfff) + uint32_t(x)) * n;
        }
        if (!reads) return fail("depth or stencil test without local buffer reads"), false;
        const uint32_t old = load(at, n), zmask = n == 2 ? 0xffffu : 0xffffffu;
        const uint32_t nz = static_cast<uint32_t>(std::clamp(z, 0.0, 1.0) * zmask + 0.5);
        const bool zpass = !(dm & 1) || compare(dm >> R::kDepthFuncShift, nz, old & zmask);
        uint32_t nv = old;
        bool spass = true;
        if (sm & 1) {
            if (n != 4) fail("stencil with 16 bit depth");
            const uint32_t sd = tag[G::kStencilData], ref = sd & 255, mask = sd >> 8 & 255, wmask = sd >> 16 & 255, s = old >> 24;
            spass = compare(sm >> R::kStencilFuncShift, ref & mask, s & mask);
            const uint32_t op = (spass ? (zpass ? sm >> R::kStencilPassShift : sm >> R::kStencilZFailShift) : sm >> R::kStencilFailShift) & 7;
            uint32_t ns = s;
            switch (op) {
            case 0: break;
            case 1: ns = 0; break;
            case 2: ns = ref; break;
            case 3: ns = s < 255 ? s + 1 : 255; break;
            case 4: ns = s ? s - 1 : 0; break;
            case 5: ns = ~s & 255; break;
            default: fail("stencil operation %u", op);
            }
            nv = (nv & 0xffffffu) | ((s & ~wmask) | (ns & wmask)) << 24;
        }
        // depth written where both tests pass (GL order: stencil, then depth)
        if ((dm & 1) && zpass && spass && (dm & R::kDepthWrite)) nv = (nv & ~zmask) | nz;
        if (writes && nv != old) store(at, nv, n);
        return zpass && spass;
    }

    uint32_t fb_fmt() const {
        const uint32_t dm = tag[G::kDitherMode];
        return pm3 ? (dm >> 2 & 15) : ((dm >> 2 & 15) | (dm >> 16 & 1) << 4);
    }
    void unpack_fb(uint32_t v, double* d) const {
        const uint32_t f = fb_fmt();
        if (pm3 ? f == R::kPm3Fmt565 : f == R::kFmt565) d[0] = widen(v >> 11, 5), d[1] = widen(v >> 5 & 63, 6), d[2] = widen(v & 31, 5), d[3] = 1;
        else if (!pm3 && f == R::kFmt5551) d[0] = widen(v >> 10 & 31, 5), d[1] = widen(v >> 5 & 31, 5), d[2] = widen(v & 31, 5), d[3] = v >> 15 & 1;
        else if (!pm3 && f == R::kFmt4444) d[0] = widen(v >> 8 & 15, 4), d[1] = widen(v >> 4 & 15, 4), d[2] = widen(v & 15, 4), d[3] = widen(v >> 12, 4);
        else d[0] = (v >> 16 & 255) / 255.0, d[1] = (v >> 8 & 255) / 255.0, d[2] = (v & 255) / 255.0, d[3] = (v >> 24) / 255.0;
    }
    uint32_t pack_fb(const double* c) const {
        const uint32_t f = fb_fmt();
        auto q = [](double v, uint32_t bits) { return static_cast<uint32_t>(std::clamp(v, 0.0, 1.0) * ((1u << bits) - 1) + 0.5); };
        if (pm3 ? f == R::kPm3Fmt565 : f == R::kFmt565) return q(c[0], 5) << 11 | q(c[1], 6) << 5 | q(c[2], 5);
        if (!pm3 && f == R::kFmt5551) return q(c[3], 1) << 15 | q(c[0], 5) << 10 | q(c[1], 5) << 5 | q(c[2], 5);
        if (!pm3 && f == R::kFmt4444) return q(c[3], 4) << 12 | q(c[0], 4) << 8 | q(c[1], 4) << 4 | q(c[2], 4);
        return q(c[3], 8) << 24 | q(c[0], 8) << 16 | q(c[1], 8) << 8 | q(c[2], 8);
    }
    void write_color(int x, int y, const uint32_t* c8) {
        constexpr uint32_t kPm3On = R::kPm3FbwmWriteEnable | R::kPm3FbwmEnable0;
        if (pm3 ? (tag[G::kFbWriteMode] & kPm3On) != kPm3On : !(tag[G::kFbWriteMode] & 1)) return;
        const uint32_t n = fb_cpp();
        const uint64_t at = fb_at(static_cast<uint32_t>(x), static_cast<uint32_t>(y), n);
        const uint32_t old = load(at, n);
        double s[4], d[4];
        for (int k = 0; k < 4; ++k) s[k] = c8[k] / 255.0;
        unpack_fb(old, d);
        const bool reads = pm3 ? (tag[R::kFbDestReadMode] & R::kPm3FbdrmRead) == R::kPm3FbdrmRead : tag[G::kFbReadMode] & R::kFbReadDest;
        const uint32_t lop = tag[G::kLogicalOpMode];
        if (!pm3 && (tag[G::kAlphaBlendMode] & 1)) {
            if (!reads) fail("blending without destination reads");
            const uint32_t abm = tag[G::kAlphaBlendMode], op = abm >> 1 & 0x7f;
            const bool ramp = abm & R::kAbmRamp;
            double fs, fd;
            if (op == 84 && !ramp) fs = s[3], fd = 1 - s[3];
            else if (op == 81 && ramp) fs = 1, fd = 1 - s[3];
            else if (op == 16 && !ramp) fs = 0, fd = 1;
            else return fail("alpha blend mode %x", abm);
            for (int k = 0; k < 4; ++k) s[k] = std::min(s[k] * fs + d[k] * fd, 1.0);
        } else if (pm3 && (tag[R::kAlphaBlendColorMode] & 1)) {
            if (!reads) fail("blending without destination reads");
            const uint32_t cm = tag[R::kAlphaBlendColorMode], am = tag[R::kAlphaBlendAlphaMode];
            if (am & R::kPm3AbamNoDstAlpha) d[3] = 1;
            const double o[4] = {s[0], s[1], s[2], s[3]};
            auto factor = [&](uint32_t code, bool src, int k) {
                switch (code) {
                case 0: return 0.0;
                case 1: return 1.0;
                case 2: return src ? d[k] : o[k];
                case 3: return src ? 1 - d[k] : 1 - o[k];
                case 4: return o[3];
                case 5: return 1 - o[3];
                case 6: return d[3];
                case 7: return 1 - d[3];
                default:
                    if (code == 8 && src) return k == 3 ? 1.0 : std::min(o[3], 1 - d[3]);
                    fail("blend factor %u", code);
                    return 0.0;
                }
            };
            for (int k = 0; k < 4; ++k) {
                const uint32_t m = k == 3 ? am : cm, eq = k == 3 ? am >> R::kPm3AbamEqShift & 7 : cm >> R::kPm3AbcmEqShift & 7;
                const double a = o[k] * factor(m >> R::kPm3AbmSrcShift & 15, true, k), b = d[k] * factor(m >> R::kPm3AbmDstShift & 15, false, k);
                const double r = eq == 0 ? a + b : eq == 1 ? a - b : eq == 2 ? b - a : eq == 3 ? std::min(o[k], d[k]) : std::max(o[k], d[k]);
                s[k] = std::clamp(r, 0.0, 1.0);
            }
        }
        uint32_t px = pack_fb(s);
        if (lop & 1) {
            if (!reads) fail("logic op without destination reads");
            px = rop(lop >> 1 & 15, px, old);
        }
        if (tag[G::kDitherMode] & R::kDitherEnable) fail("dithering on");
        const uint32_t mask = tag[G::kFbHardwareWriteMask] & tag[G::kFbSoftwareWriteMask] & (n == 4 ? ~0u : 0xffffu);
        store(at, (old & ~mask) | (px & mask), n);
        ++pixels;
    }

    void triangle(uint32_t cmd) {
        const uint32_t dm = tag[R::kDeltaMode];
        if ((cmd & (3u << 6)) != G::kRenderTrapezoid || !(cmd & G::kRenderSubPixel)) fail("DrawTriangle render %x", cmd);
        if (!(dm & R::kDeltaSubPixel) || !(dm & R::kDeltaSmooth)) fail("DeltaMode %x", dm);
        if (!!(cmd & G::kRenderTexture) != !!(dm & R::kDeltaTexture) || !!(cmd & G::kRenderFog) != !!(dm & R::kDeltaFog)) fail("Render %x and DeltaMode %x", cmd, dm);
        if (!pm3 && (cmd & G::kRenderTexture) && (dm & (3u << 14)) != R::kDeltaTexNormalize) fail("Permedia 2 texture without normalization");
        if (pm3 && (dm & (3u << 14))) fail("Permedia 3 texture normalization");
        if ((tag[G::kColorDdaMode] & 3) != 3) fail("ColorDDAMode %x", tag[G::kColorDdaMode]);
        ++triangles;
        Vtx v[3] = {vertex(R::kV0Float), vertex(R::kV1Float), vertex(R::kV2Float)};
        const bool tex = cmd & G::kRenderTexture, two = pm3 && (dm & R::kDeltaTexture1);
        const uint32_t nunits = tex ? (two ? 2 : 1) : 0;
        Unit units[2];
        for (uint32_t i = 0; i < nunits; ++i) units[i] = unit(i);
        const double lim = max_coord() + 1.0;
        for (int k = 0; k < 3; ++k) {
            if (!(std::fabs(v[k].x) <= R::kDeltaCoord && std::fabs(v[k].y) <= R::kDeltaCoord))
                fail("vertex at %d, %d outside the coordinate range", static_cast<uint32_t>(static_cast<int>(v[k].x)), static_cast<uint32_t>(static_cast<int>(v[k].y)));
            for (uint32_t i = 0; pm3 && i < nunits; ++i)
                for (int c = 0; c < 3; ++c)
                    if (std::fabs(v[k].s[i][c]) > R::kPm3StqMax * (1 + 1e-6))
                        fail("S, T, Q of %u/1000 beyond the Permedia 3 range", static_cast<uint32_t>(std::fabs(v[k].s[i][c]) * 1000));
        }
        // coordinates sampled right (Mesa, measured): Permedia 3 clamped axes in [-8, 8) map units, mirrored repeat spanning
        // less than 6; Permedia 2 within +-2048 texels
        for (uint32_t i = 0; i < nunits; ++i)
            for (int a = 0; a < 2; ++a) {
                double lo = 1e30, hi = -1e30;
                for (int k = 0; k < 3; ++k) {
                    const double c = v[k].s[i][2] != 0 ? v[k].s[i][a] / v[k].s[i][2] : 0;
                    lo = std::min(lo, c), hi = std::max(hi, c);
                }
                const uint32_t w = a ? units[i].twrap : units[i].swrap;
                bool bad;
                if (!pm3) bad = lo * 2048 < -2048.01 || hi * 2048 > 2048.01;
                else bad = w == 1 ? false : w == 2 ? hi - lo >= 6 : lo < -8.0001 || hi >= 7.875;
                if (bad) fail("texture coordinates %d to %d (1/1000) outside the sampled range", static_cast<uint32_t>(static_cast<int>(lo * 1000)), static_cast<uint32_t>(static_cast<int>(hi * 1000)));
            }
        if (!pm3) { // no alpha interpolation: the alpha of the vertex at the top
            int top = 0;
            for (int k = 1; k < 3; ++k)
                if (v[k].y < v[top].y || (v[k].y == v[top].y && v[k].x < v[top].x)) top = k;
            for (int k = 0; k < 3; ++k) v[k].c[3] = v[top].c[3];
        }
        auto edge = [](const Vtx& a, const Vtx& b, double x, double y) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); };
        const double area = edge(v[0], v[1], v[2].x, v[2].y);
        if (area == 0) return;
        const uint32_t sm = tag[G::kScissorMode], ss = tag[G::kScreenSize];
        int x0 = 0, y0 = 0, x1 = static_cast<int>(lim), y1 = x1;
        if (sm & G::kScissorScreen) x1 = std::min<int>(x1, ss & 0xffff), y1 = std::min<int>(y1, ss >> 16);
        if (sm & G::kScissorUser) {
            x0 = std::max<int>(x0, tag[G::kScissorMinXY] & 0xffff), y0 = std::max<int>(y0, tag[G::kScissorMinXY] >> 16);
            x1 = std::min<int>(x1, tag[G::kScissorMaxXY] & 0xffff), y1 = std::min<int>(y1, tag[G::kScissorMaxXY] >> 16);
        }
        x0 = std::max(x0, static_cast<int>(std::floor(std::min({v[0].x, v[1].x, v[2].x}))));
        y0 = std::max(y0, static_cast<int>(std::floor(std::min({v[0].y, v[1].y, v[2].y}))));
        x1 = std::min(x1, static_cast<int>(std::ceil(std::max({v[0].x, v[1].x, v[2].x}))) + 1);
        y1 = std::min(y1, static_cast<int>(std::ceil(std::max({v[0].y, v[1].y, v[2].y}))) + 1);
        auto at = [&](double x, double y) {
            double w[3];
            for (int i = 0; i < 3; ++i) w[i] = edge(v[(i + 1) % 3], v[(i + 2) % 3], x, y) / area;
            Vtx p{};
            p.x = x, p.y = y;
            for (int i = 0; i < 3; ++i) {
                p.z += w[i] * v[i].z, p.f += w[i] * v[i].f;
                for (int k = 0; k < 4; ++k) p.c[k] += w[i] * v[i].c[k];
                for (int u = 0; u < 2; ++u)
                    for (int k = 0; k < 3; ++k) p.s[u][k] += w[i] * v[i].s[u][k];
            }
            for (uint32_t u = 0; u < nunits; ++u) { // texels of the bound level (Permedia 2) or of level 0 (Permedia 3)
                const double q = p.s[u][2], sx = pm3 ? (1 << units[u].wl) : 2048.0, sy = pm3 ? (1 << units[u].hl) : 2048.0;
                p.s[u][0] = q != 0 ? p.s[u][0] / q * sx : 0, p.s[u][1] = q != 0 ? p.s[u][1] / q * sy : 0;
            }
            return p;
        };
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x) {
                const double cx = x + 0.5, cy = y + 0.5;
                bool in = true;
                for (int i = 0; i < 3 && in; ++i) {
                    const Vtx &a = v[(i + 1) % 3], &b = v[(i + 2) % 3];
                    const double w = edge(a, b, cx, cy) / area;
                    const double ex = (b.x - a.x) * (area > 0 ? 1 : -1), ey = (b.y - a.y) * (area > 0 ? 1 : -1);
                    in = w > 0 || (w == 0 && (ey < 0 || (ey == 0 && ex > 0)));
                }
                if (!in) continue;
                const Vtx p = at(cx, cy);
                double lambda[2] = {0, 0};
                for (uint32_t u = 0; u < nunits; ++u) {
                    const Vtx px = at(cx + 1, cy), py = at(cx, cy + 1);
                    const double dx = std::hypot(px.s[u][0] - p.s[u][0], px.s[u][1] - p.s[u][1]);
                    const double dy = std::hypot(py.s[u][0] - p.s[u][0], py.s[u][1] - p.s[u][1]);
                    lambda[u] = std::log2(std::max(std::max(dx, dy), 1e-12));
                }
                fragment(x, y, p, lambda, units, nunits);
            }
    }
};

} // namespace emu
