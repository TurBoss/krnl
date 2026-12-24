// Model of the Number Nine Revolution IV (T2R4) for the host test: display lists, the 2D BITBLT, TEX_INV and TRIAN_3D
// commands of the drawing engine, the texture cache and what the hardware notes of mesa-remeber found; the Revolution 3D (T2R),
// Imagine 128 and Series 2 with what xf86-video-i128 does on them: 2D through the registers, BUSY before the next command, no
// right to left BITBLT on the T2R, the Imagine 128's BITBLT widths, no DDC on the Imagine 128
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/common/test/model.h"
#include "drivers/number9-i128/i128_regs.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace emu {

namespace R = fb::i128;

inline uint32_t mul8(uint32_t a, uint32_t b) { return (a * b + 128) >> 8; } // 255 * 255 = 254, as measured

struct Rgba8 {
    uint32_t c[4]; // r, g, b, a
};

struct Card {
    std::vector<uint8_t> vram;
    std::vector<uint32_t> reg = std::vector<uint32_t>(R::kRegsSize / 4); // the register BAR
    uint32_t dac[0x200] = {}, palette[256] = {}, pal_at = 0;
    std::function<void(const std::string&)> error;
    std::function<bool(int, int)> dbg;
    // Display lists run when DL_CNTRL is written; the CPU may touch memory again once it saw the engine idle
    bool busy = false, prv = false;
    std::vector<uint8_t> after; // memory when the list ended
    uint32_t list_lo = 0, list_hi = 0;
    // Texture cache: what memory held at TEX_INV
    std::vector<uint8_t> cache;
    uint32_t cache_at = 0;
    bool cache_stale = true; // origins or pitch changed since
    bool uv_after_w[3] = {true, true, true};
    uint64_t triangles = 0, lists = 0, words = 0, fills = 0, blits = 0, invalidates = 0;
    // series 1-3: no display lists or 3D (undocumented); T2R: WRAM or SGRAM; pipe: a command was triggered and the CPU has
    // not seen BUSY clear since
    uint8_t series = 4;
    bool wram = false, sgram = true, ti_dac = false, pipe = false;
    uint32_t ti_index = 0, sgram_writes = 0;
    bool direct() const { return series < 4; }

    void fail(const char* f, uint32_t a = 0, uint32_t b = 0) {
        char s[200];
        snprintf(s, sizeof(s), f, a, b);
        if (error) error(s);
    }
    uint32_t& D(uint32_t off) { return reg[(R::kRbaseD + off) / 4]; }
    uint32_t& G(uint32_t off) { return reg[(R::kRbaseG + off) / 4]; }

    uint32_t load(uint32_t at, uint32_t n) {
        if (uint64_t{at} + n > vram.size()) return fail("read beyond memory at %x", at), 0;
        uint32_t v = 0;
        for (uint32_t i = 0; i < n; ++i) v |= uint32_t{vram[at + i]} << 8 * i;
        return v;
    }
    void store(uint32_t at, uint32_t v, uint32_t n) {
        if (uint64_t{at} + n > vram.size()) return fail("write beyond memory at %x", at);
        if (at < list_hi && at + n > list_lo && busy) fail("drawing into the list that runs at %x", at);
        for (uint32_t i = 0; i < n; ++i) vram[at + i] = static_cast<uint8_t>(v >> 8 * i);
        if (direct() && busy)
            for (uint32_t i = 0; i < n; ++i) after[at + i] = static_cast<uint8_t>(v >> 8 * i);
    }

    // --- host side ---
    uint32_t read(uint32_t off) {
        if (off >= R::kRegsSize || off & 3) return fail("read of %x", off), 0;
        if (direct() && (off == R::kRbaseD + R::kDlCntrl || off == R::kRbaseD + R::kDlAdr)) return fail("display list register %x read before the T2R4", off), 0;
        if (off == R::kRbaseD + R::kDlCntrl) return D(R::kDlCntrl) | R::kDlStop;
        if (off == R::kRbaseD + R::kBusy) return pipe ? (pipe = false, 1u) : 0u; // busy once after each trigger
        if (off == R::kRbaseD + R::kFlow) {
            if (!prv && busy) { // the CPU knows the engine is idle
                if (memcmp(after.data(), vram.data(), vram.size())) fail("memory written while the engine ran");
                busy = false;
            }
            return prv ? R::kFlowPrv : 0;
        }
        if (off == R::kRbaseW + R::kMw0Ctrl) return reg[off / 4] | R::kMwIdle;
        if (off == R::kRbaseG + R::kDbAdr) return G(R::kDbAdr) & ~R::kDbAs;
        if (ti_dac && off == R::kRbaseG + R::kTiData) return ti_index == R::kTiId ? R::kTiTvp3025 : 0;
        if (off == R::kRbaseG + R::kDataI) return ti_dac ? 0 : dac[(G(R::kIdxH) & 1) << 8 | (G(R::kIdxL) & 0xff)];
        return reg[off / 4];
    }
    void write(uint32_t off, uint32_t v) {
        if (off >= R::kRegsSize || off & 3) return fail("write of %x", off);
        if (off >= R::kRbaseD && off < R::kRbaseD + R::kEngineRegs) {
            if (direct() && pipe) fail("engine register %x written before BUSY was seen clear", off - R::kRbaseD);
            else if (!direct() && busy && off != R::kRbaseD + R::kDlCntrl) fail("engine register %x written while a list runs", off - R::kRbaseD);
            return engine_write(off - R::kRbaseD, v, false);
        }
        constexpr uint32_t kIo = R::kRbaseI + R::kIoMirror;
        if (off == kIo + R::kIoSgram && (++sgram_writes, !sgram)) fail("SGRAM setup %x on a board without SGRAM", v);
        if (direct() && off == R::kRbaseW + R::kMwcFlush) fail("memory window cache flush before the T2R4");
        if (series == 1 && (off == kIo + R::kIoDdc || off == kIo + R::kIoSoftSw)) fail("DDC register %x on the Imagine 128", off - kIo);
        if (series <= 2 && off == kIo + R::kIoVgaCtl && !(reg[(kIo + R::kIoId) / 4] & 7u)) fail("VGA_CTL %x of a revision 0 Imagine 128", v);
        if (ti_dac && off == R::kRbaseG + R::kTiIndex) ti_index = v & 0xff;
        if (off == R::kRbaseG + R::kDataI) dac[(G(R::kIdxH) & 1) << 8 | (G(R::kIdxL) & 0xff)] = v & 0xff;
        if (off == R::kRbaseG + R::kWrAdr) pal_at = (v & 0xff) * 3;
        if (off == R::kRbaseG + R::kPalDat && pal_at < 768) {
            const uint32_t i = pal_at / 3, k = pal_at % 3;
            palette[i] = (palette[i] & ~(0xffu << (16 - 8 * k))) | (v & 0xff) << (16 - 8 * k), ++pal_at;
        }
        reg[off / 4] = v;
    }

    // --- display lists ---
    void start_list() {
        const uint32_t from = D(R::kDlAdr), to = D(R::kDlCntrl);
        if (busy) fail("list started at %x while the engine runs", from);
        if (from & 15 || from > R::kDlAddrMask || to & 15 || to <= from || to > vram.size()) return fail("display list %x to %x", from, to);
        list_lo = from, list_hi = to, busy = true, ++lists;
        for (uint32_t at = from; at < to; at += R::kDlWord) {
            const uint32_t ctl = load(at, 4), n = (ctl >> 26 & 3) ? ctl >> 26 & 3 : 3;
            ++words;
            if (ctl & 0x83000000u || (ctl >> 28 & 7) >> n) fail("list word control %x at %x", ctl, at);
            for (uint32_t i = 0; i < n; ++i) {
                const uint32_t r = (ctl >> 8 * i & 0xfc) | (ctl >> (28 + i) & 1) << 8;
                if (trigger(r) && i + 1 < n) fail("trigger %x before the end of its list word", r);
                if (r == R::kDlAdr || r == R::kDlCntrl) fail("list writes its own control register %x", r);
                engine_write(r, load(at + 4 + 4 * i, 4), true);
            }
        }
        after = vram;
    }
    static bool trigger(uint32_t r) { return r == R::kXy1 || r == R::k3dTrig; }

    bool known(uint32_t r) const {
        if (direct()) { // the 2D registers of xf86-video-i128 (i128reg.h:198-360); ACNTRL on the T2R only (i128accel.c:518)
            if (r == R::kAcntrl) return series == 3;
            switch (r) {
            case R::kIntp: case R::kIntm: case R::kBufCtrl: case R::kDePge: case R::kDeSorg: case R::kDeDorg: case R::kDeMsrc:
            case R::kDeWkey: case R::kDeSptch: case R::kDeDptch: case R::kCmd: case R::kFore: case R::kBack: case R::kMask:
            case R::kRmsk: case R::kClptl: case R::kClpbr: case R::kXy0: case R::kXy1: case R::kXy2: case R::kXy3: case R::kXy4:
                return true;
            default: return false;
            }
        }
        switch (r) {
        case R::kIntp: case R::kIntm: case R::kBufCtrl: case R::kDeSorg: case R::kDeDorg: case R::kDeTptch: case R::kDeZptch:
        case R::kDeSptch: case R::kDeDptch: case R::kCmd: case R::kFore: case R::kBack: case R::kMask: case R::kClptl:
        case R::kClpbr: case R::kXy0: case R::kXy1: case R::kXy2: case R::kXy3: case R::kDlAdr: case R::kDlCntrl:
        case R::kDeZorg: case R::kHith: case R::kYon: case R::kFogCol: case R::kAlpha: case R::kTexBorder: case R::kKey3dLow:
        case R::kKey3dHi: case R::kAcntrl: case R::k3dCtrl: case R::kTexCntrl: case R::k3dTrig: return true;
        default: return (r >= R::lod_org(0) && r <= R::lod_org(R::kMaxLevels - 1)) || (r >= R::cp(0) && r <= R::cp(24));
        }
    }

    void engine_write(uint32_t r, uint32_t v, bool listed) {
        if (!known(r) || r & 3) return fail("engine register %x", r);
        if ((r == R::kDeTptch || (r >= R::lod_org(0) && r <= R::lod_org(R::kMaxLevels - 1))) && D(r) != v) cache_stale = true;
        if (r >= R::vertex_reg(0, 0) && r < R::k3dTrig) {
            const uint32_t k = (r - R::vertex_reg(0, 0)) / 4 % 8, vtx = (r - R::vertex_reg(0, 0)) / 32;
            if (k == R::kVcW && D(r) != v) uv_after_w[vtx] = false;
            if (k == R::kVcV) uv_after_w[vtx] = true;
        }
        if (direct() && r == R::kXy1) { // the CPU must not touch memory until it saw the engine idle
            if (!busy) after = vram;
            busy = pipe = true;
        }
        D(r) = v;
        if (r == R::kDlCntrl) {
            if (listed || (v & R::kDlStop)) return;
            return start_list();
        }
        if (r == R::kXy1) command();
        if (r == R::k3dTrig) triangle_cmd();
        (void)listed;
    }

    // --- commands ---
    uint32_t cpp() {
        const uint32_t ds = D(R::kBufCtrl) >> R::kDsizeShift & 3;
        return ds == R::kDsize8888 ? 4 : ds == R::kDsize332 ? 1 : 2;
    }
    bool clipped(int x, int y) {
        const uint32_t clp = D(R::kCmd) >> 21 & 7, tl = D(R::kClptl), br = D(R::kClpbr);
        if (clp == 0) return false;
        if (clp != 2) return fail("clip mode %u", clp), true;
        return x < static_cast<int>(tl >> 16) || y < static_cast<int>(tl & 0xffff) || x > static_cast<int>(br >> 16) || y > static_cast<int>(br & 0xffff);
    }
    static uint32_t rop(uint32_t op, uint32_t s, uint32_t d) {
        uint32_t r = 0;
        for (uint32_t i = 0; i < 4; ++i) {
            const uint32_t sm = i & 2 ? s : ~s, dm = i & 1 ? d : ~d;
            if (op >> i & 1) r |= sm & dm;
        }
        return r;
    }
    void command() {
        const uint32_t cmd = D(R::kCmd), opc = cmd & 15;
        prv = false;
        if (direct() && opc != R::kOpcBitblt) return fail("command %x before the T2R4", cmd);
        if (opc == R::kOpcTexInv) return invalidate();
        if (opc == R::kOpcBitblt) return bitblt();
        fail("command %x", cmd);
    }
    void invalidate() {
        ++invalidates;
        cache.clear(), cache_stale = false;
        const uint32_t tc = D(R::kTexCntrl);
        if (!(tc & R::kTxTm)) return;
        const uint32_t lw = tc >> R::kTxSizeXShift & 15, lh = tc >> R::kTxSizeYShift & 15, n = (tc >> R::kTxMmnShift & 15) + 1;
        uint32_t lo = ~0u, hi = 0;
        for (uint32_t l = 0; l < std::min(n, R::kMaxLevels); ++l) {
            const uint32_t at = D(R::lod_org(l)), rows = std::max(1u << lh >> l, 1u), pitch = (D(R::kDeTptch) >> 4 >> l) << 4;
            const uint32_t bytes = std::max(pitch, (std::max(1u << lw >> l, 1u) * tex_cpp(tc))) * rows;
            lo = std::min(lo, at), hi = std::max(hi, at + bytes);
        }
        if (hi > vram.size()) return fail("texture cache fill beyond memory, to %x", hi);
        cache_at = lo, cache.assign(vram.begin() + lo, vram.begin() + hi);
    }
    // FORE is replicated to the data path by DSIZE; MASK has no effect on this chip; the blender is part of 2D too
    void bitblt() {
        const uint32_t cmd = D(R::kCmd), n = cpp(), dir = D(R::kXy3) & 3, style = cmd >> 16 & 31;
        const uint32_t w = D(R::kXy2) >> 16, h = D(R::kXy2) & 0xffff, op = cmd >> 8 & 15;
        if (D(R::kAcntrl) & R::kAcBe) fail("BITBLT with blending on, ACNTRL %x", D(R::kAcntrl));
        if (style & ~1u || cmd & 0x7f000000u || D(R::kXy3) & ~3u) fail("BITBLT command %x XY3 %x", cmd, D(R::kXy3));
        const uint32_t mode = series == 3 ? (wram ? R::kBcBlkEna : R::kBcMdmPln) : 0u;
        if ((D(R::kBufCtrl) & ~(3u << R::kDsizeShift)) != mode) fail("BUF_CTRL %x", D(R::kBufCtrl));
        if (direct() && (D(R::kDePge) || D(R::kDeMsrc) || D(R::kDeWkey) || D(R::kRmsk) || D(R::kXy4))) fail("BITBLT with DE_PGE, DE_MSRC, DE_WKEY, RMSK or XY4 set");
        if (series == 3 && (dir & 2)) fail("right to left BITBLT on the T2R, XY3 %x", dir);
        if (direct() && (D(R::kBufCtrl) >> R::kDsizeShift & 3) == 3) fail("pixel size 3 (BC_PSIZ_NOB of i128reg.h:240) before the T2R4");
        if (series == 1) { // i128accel.c:96-99, 134-176
            static constexpr uint32_t kMin[] = {0x62, 0x32, 0x1a}, kMax[] = {0x80, 0x40, 0x20};
            const uint32_t ps = D(R::kBufCtrl) >> R::kDsizeShift & 3;
            if (ps < 3 && w >= kMin[ps] && w <= kMax[ps]) fail("Imagine 128 BITBLT %u pixels wide at pixel size %u", w, ps);
        }
        const bool solid = style & 1;
        if (solid && dir) fail("solid fill with direction %u", dir);
        int dx = static_cast<int>(D(R::kXy1) >> 16), dy = static_cast<int>(D(R::kXy1) & 0xffff);
        int sx = static_cast<int>(D(R::kXy0) >> 16), sy = static_cast<int>(D(R::kXy0) & 0xffff);
        const int xs = dir & 2 ? -1 : 1, ys = dir & 1 ? -1 : 1;
        auto range = [&](int x, int y) {
            const int x0 = xs < 0 ? x - static_cast<int>(w) + 1 : x, y0 = ys < 0 ? y - static_cast<int>(h) + 1 : y;
            return x0 >= 0 && y0 >= 0 && x0 + w <= R::kMax2dX && y0 + h <= R::kMax2dY;
        };
        if (!w || !h || !range(dx, dy) || (!solid && !range(sx, sy))) return fail("BITBLT of %x at %x", D(R::kXy2), D(R::kXy1));
        solid ? ++fills : ++blits;
        uint32_t fore = D(R::kFore) & (n == 4 ? ~0u : (1u << 8 * n) - 1);
        const uint32_t dorg = D(R::kDeDorg) & 0x03fffff0u, dp = D(R::kDeDptch) & 0xfff0u, so = D(R::kDeSorg) & 0x03fffff0u, sp = D(R::kDeSptch) & 0xfff0u;
        for (uint32_t j = 0; j < h; ++j)
            for (uint32_t i = 0; i < w; ++i) {
                const int x = dx + xs * static_cast<int>(i), y = dy + ys * static_cast<int>(j);
                if (clipped(x, y)) continue;
                const uint32_t at = dorg + static_cast<uint32_t>(y) * dp + static_cast<uint32_t>(x) * n;
                const uint32_t s = solid ? fore : load(so + static_cast<uint32_t>(sy + ys * static_cast<int>(j)) * sp + static_cast<uint32_t>(sx + xs * static_cast<int>(i)) * n, n);
                store(at, rop(op, s, load(at, n)), n);
            }
    }

    // --- 3D ---
    static uint32_t tex_cpp(uint32_t tc) {
        const uint32_t f = tc >> R::kTxFmtShift & 0x3f;
        return f == R::kTf8888 ? 4 : f == R::kTf565 || f == R::kTf4444 || f == R::kTf1555 ? 2 : f == R::kTf332 ? 1 : 0;
    }
    static uint32_t widen(uint32_t v, uint32_t bits) { // the bits repeated
        uint32_t r = 0;
        for (int at = 8 - static_cast<int>(bits); at > -static_cast<int>(bits); at -= static_cast<int>(bits)) r |= at >= 0 ? v << at : v >> -at;
        return r & 255;
    }
    Rgba8 decode(uint32_t fmt, uint32_t v) {
        auto f = [v](int shift, uint32_t bits) { return widen(v >> shift & ((1u << bits) - 1), bits); };
        switch (fmt) {
        case R::kTf8888: return {{v >> 16 & 255, v >> 8 & 255, v & 255, v >> 24}};
        case R::kTf565: return {{f(11, 5), f(5, 6), f(0, 5), 255}};
        case R::kTf4444: return {{f(8, 4), f(4, 4), f(0, 4), f(12, 4)}};
        case R::kTf1555: return {{f(10, 5), f(5, 5), f(0, 5), f(15, 1)}};
        case R::kTf332: return {{f(5, 3), f(2, 3), f(0, 2), 255}};
        default: return fail("texel format %x", fmt), Rgba8{};
        }
    }
    Rgba8 texel(uint32_t level, int x, int y) {
        const uint32_t tc = D(R::kTexCntrl), lw = tc >> R::kTxSizeXShift & 15, lh = tc >> R::kTxSizeYShift & 15;
        const int w = static_cast<int>(std::max(1u << lw >> level, 1u)), h = static_cast<int>(std::max(1u << lh >> level, 1u));
        auto wrap = [&](int& v, int size, bool clamp) {
            if (!clamp) return v &= size - 1, true;
            if (tc & R::kTxCcs) return v >= 0 && v < size;
            return v = std::clamp(v, 0, size - 1), true;
        };
        const bool in_x = wrap(x, w, tc & R::kTxTcu), in_y = wrap(y, h, tc & R::kTxTcv);
        if (!in_x || !in_y) {
            const uint32_t b = D(R::kTexBorder);
            return {{b >> 16 & 255, b >> 8 & 255, b & 255, b >> 24}};
        }
        const uint32_t n = tex_cpp(tc), pitch = (D(R::kDeTptch) >> 4 >> level) << 4;
        const uint32_t at = D(R::lod_org(level)) + static_cast<uint32_t>(y) * pitch + static_cast<uint32_t>(x) * n;
        if (cache_stale) fail("texture origins or pitch changed without TEX_INV");
        if (at < cache_at || at + n > cache_at + cache.size()) return fail("texel at %x outside what TEX_INV cached", at), Rgba8{};
        uint32_t v = 0;
        for (uint32_t i = 0; i < n; ++i) v |= uint32_t{cache[at - cache_at + i]} << 8 * i;
        return decode(tc >> R::kTxFmtShift & 0x3f, v);
    }
    // Texel centres sit at integer coordinates of the level
    Rgba8 filter(uint32_t level, double u, double v, bool nearest) {
        const uint32_t tc = D(R::kTexCntrl);
        const double x = u * std::max(1u << (tc >> R::kTxSizeXShift & 15) >> level, 1u), y = v * std::max(1u << (tc >> R::kTxSizeYShift & 15) >> level, 1u);
        if (nearest) return texel(level, static_cast<int>(std::floor(x + 0.5)), static_cast<int>(std::floor(y + 0.5)));
        const int x0 = static_cast<int>(std::floor(x)), y0 = static_cast<int>(std::floor(y));
        const double fx = x - x0, fy = y - y0;
        double r[4] = {};
        for (int i = 0; i < 4; ++i) {
            const Rgba8 c = texel(level, x0 + (i & 1), y0 + (i >> 1));
            for (int k = 0; k < 4; ++k) r[k] += c.c[k] * (i & 1 ? fx : 1 - fx) * (i >> 1 ? fy : 1 - fy);
        }
        Rgba8 o;
        for (int k = 0; k < 4; ++k) o.c[k] = static_cast<uint32_t>(r[k] + 0.5);
        return o;
    }
    // The level of detail per pixel; trilinear filtering is two passes, the weight of the second linear in rho in its octave
    Rgba8 sample(double u, double v, double rho, uint32_t& weight) {
        const uint32_t tc = D(R::kTexCntrl), last = tc & R::kTxMm ? tc >> R::kTxMmnShift & 15 : 0;
        const double lambda = std::log2(std::max(rho, 1e-12));
        weight = 255;
        if (lambda <= 0 || !last) {
            if (tc & R::kTxMlp2) weight = 0;
            return filter(0, u, v, lambda <= 0 ? tc & R::kTxNmg : tc & R::kTxNmn);
        }
        if (!(tc & R::kTxMlm)) {
            const uint32_t l = lambda <= 0.5 ? 0 : std::min(static_cast<uint32_t>(std::ceil(lambda + 0.5) - 1), last);
            return filter(l, u, v, tc & R::kTxNmn);
        }
        const uint32_t a = std::min(static_cast<uint32_t>(std::floor(lambda)), last);
        const double f = a == last ? 0 : rho / std::exp2(std::floor(lambda)) - 1;
        const uint32_t w8 = static_cast<uint32_t>(f * 255 + 0.5);
        weight = tc & R::kTxMlp2 ? w8 : 255 - w8;
        return filter(tc & R::kTxMlp2 ? std::min(a + 1, last) : a, u, v, tc & R::kTxNmn);
    }
    static bool compare(uint32_t op, uint32_t a, uint32_t b) {
        switch (op) {
        case R::kCmpNever: return false;
        case R::kCmpAlways: return true;
        case R::kCmpLess: return a < b;
        case R::kCmpLequal: return a <= b;
        case R::kCmpEqual: return a == b;
        case R::kCmpGequal: return a >= b;
        case R::kCmpGreater: return a > b;
        default: return a != b;
        }
    }

    struct Fragment {
        double z, u, v, rho;
        uint32_t c[4], s[4]; // ARGB order unpacked to r, g, b, a
    };
    void shade(int x, int y, const Fragment& f) {
        if (clipped(x, y)) return;
        const uint32_t ctrl = D(R::k3dCtrl), ac = D(R::kAcntrl), tc = D(R::kTexCntrl), n = cpp();
        uint32_t c[4];
        const uint32_t* cf = f.c;
        if (!(ctrl & R::kTcRsl) || !(ac & R::kAcAsl)) {
            if (!(tc & R::kTxTm)) return fail("texel colour without a texture, 3D_CTRL %x", ctrl);
            uint32_t weight;
            const Rgba8 t = sample(f.u, f.v, f.rho, weight);
            if (dbg && dbg(x, y)) fprintf(stderr, "DBG %d,%d u %.5f v %.5f rho %.4f tex %u %u %u %u c %u %u %u %u tc %x\n", x, y, f.u, f.v, f.rho, t.c[0], t.c[1], t.c[2], t.c[3], cf[0], cf[1], cf[2], cf[3], tc);
            for (int k = 0; k < 3; ++k)
                c[k] = ctrl & R::kTcRsl ? cf[k] : tc & R::kTxRm ? mul8(t.c[k], cf[k]) : ac & R::kAcDab ? mul8(cf[k], 255 - t.c[3]) + mul8(t.c[k], t.c[3]) : t.c[k];
            c[3] = ac & R::kAcAsl ? cf[3] : ac & R::kAcAmd ? mul8(t.c[3], cf[3]) : t.c[3];
            if (tc & R::kTxMlm) {
                if (!(ctrl & R::kTcFen)) fail("trilinear filter without the composite mode (FEN)");
                for (int k = 0; k < 3; ++k) c[k] = mul8(c[k], weight + (weight >> 7));
            }
        } else {
            for (int k = 0; k < 4; ++k) c[k] = cf[k];
        }
        if (ctrl & R::kTcSpe)
            for (int k = 0; k < 3; ++k) c[k] = std::min(c[k] + f.s[k], 255u);
        if ((ctrl & R::kTcFen) && !(tc & R::kTxMlm)) {
            const uint32_t fog = D(R::kFogCol), fa = f.s[3] + (f.s[3] >> 7);
            for (int k = 0; k < 3; ++k) c[k] = mul8(c[k], fa) + mul8(fog >> (16 - 8 * k) & 255, 256 - fa);
        }
        if ((ac & R::kAcAen) && !compare(ac >> R::kAcAopShift & 7, c[3], D(R::kAlpha) >> 16 & 255)) return;
        if (ctrl & R::kTcZe) {
            if ((ctrl >> R::kTcYopShift & 7) != R::kCmpAlways || (ctrl >> R::kTcHopShift & 7) != R::kCmpAlways)
                return fail("hither and yon comparisons other than always, 3D_CTRL %x", ctrl); // none drawn on the card
            const uint32_t zn = n == 4 ? 4 : 2, bits = zn * 8 == 32 ? 24 : 16;
            const uint32_t at = (D(R::kDeZorg) & 0x03fffff0u) + static_cast<uint32_t>(y) * (D(R::kDeZptch) & 0xfff0u) + static_cast<uint32_t>(x) * zn;
            // ZS scales [0, 1] by 2^bits: 1.0 wraps to 0
            const uint32_t nz = static_cast<uint32_t>(f.z * std::exp2(bits) + 0.5) & ((1u << bits) - 1);
            if (!compare(ctrl >> R::kTcZopShift & 7, nz, load(at, zn))) return;
            if (!(ctrl & R::kTcZro)) store(at, nz, zn);
        }
        const uint32_t at = (D(R::kDeDorg) & 0x03fffff0u) + static_cast<uint32_t>(y) * (D(R::kDeDptch) & 0xfff0u) + static_cast<uint32_t>(x) * n;
        const uint32_t ds = D(R::kBufCtrl) >> R::kDsizeShift & 3, dv = load(at, n);
        uint32_t d[4];
        if (ds == R::kDsize8888) d[0] = dv >> 16 & 255, d[1] = dv >> 8 & 255, d[2] = dv & 255, d[3] = dv >> 24;
        else if (ds == R::kDsize565) d[0] = widen(dv >> 11, 5), d[1] = widen(dv >> 5 & 63, 6), d[2] = widen(dv & 31, 5), d[3] = widen(dv >> 12 & 15, 4);
        else if (ds == R::kDsize1555) d[0] = widen(dv >> 10 & 31, 5), d[1] = widen(dv >> 5 & 31, 5), d[2] = widen(dv & 31, 5), d[3] = widen(dv >> 15, 1);
        else return fail("3D target of 8 bits");
        if (ac & R::kAcDre) d[3] = D(R::kAlpha) >> 8 & 255;
        if (ac & R::kAcBe) { // ONE is 255 here
            const uint32_t sf = ac >> R::kAcSrcShift & 7, df = ac >> R::kAcDstShift & 7, o[4] = {c[0], c[1], c[2], c[3]};
            for (int k = 0; k < 4; ++k) {
                const uint32_t kS[8] = {0, 255, d[k], 255 - d[k], o[3], 255 - o[3], d[3], 255 - d[3]};
                const uint32_t kD[8] = {0, 255, o[k], 255 - o[k], o[3], 255 - o[3], d[3], 255 - d[3]};
                c[k] = std::min((o[k] * kS[sf] + d[k] * kD[df]) >> 8, 255u);
            }
        }
        auto q = [](uint32_t v, uint32_t bits) { return (v * ((1u << bits) - 1) + 127) / 255; };
        const uint32_t px = ds == R::kDsize8888 ? c[3] << 24 | c[0] << 16 | c[1] << 8 | c[2]
                            : ds == R::kDsize565 ? q(c[0], 5) << 11 | q(c[1], 6) << 5 | q(c[2], 5)
                                                 : q(c[3], 1) << 15 | q(c[0], 5) << 10 | q(c[1], 5) << 5 | q(c[2], 5);
        store(at, rop(D(R::kCmd) >> 8 & 15, px, dv) & (n == 4 ? ~0u : 0xffffu), n);
    }

    void triangle_cmd() {
        const uint32_t cmd = D(R::kCmd), ctrl = D(R::k3dCtrl);
        if ((cmd & 15) != R::kOpcTrian3d) return fail("3D trigger with command %x", cmd);
        if (D(R::kBufCtrl) & ~(3u << R::kDsizeShift)) fail("BUF_CTRL %x", D(R::kBufCtrl));
        if (!(ctrl & R::kTcSh) || !(ctrl & R::kTcZs) || ctrl & (R::kTcFsl | R::kTcFis | R::kTcKye | R::kTcBce | R::kTcDop | R::kTcCw))
            fail("3D_CTRL %x", ctrl);
        if (D(R::kAcntrl) & 0xf8f0f800u) fail("ACNTRL %x", D(R::kAcntrl));
        prv = true, ++triangles;
        for (uint32_t v = 0; v < 3; ++v)
            if (!uv_after_w[v] && (D(R::kTexCntrl) & R::kTxTm)) fail("vertex %u: W written after U and V", v);
        double p[3][8];
        uint32_t col[3][2];
        for (uint32_t v = 0; v < 3; ++v)
            for (uint32_t k = 0; k < 8; ++k) {
                const uint32_t bits = D(R::vertex_reg(v, k));
                float fv;
                memcpy(&fv, &bits, 4);
                p[v][k] = fv;
                if (k == R::kVcC || k == R::kVcS) col[v][k - R::kVcC] = bits;
            }
        const bool tex = D(R::kTexCntrl) & R::kTxTm;
        for (uint32_t v = 0; v < 3; ++v) {
            if (!(std::fabs(p[v][0]) <= R::kMaxVertexXY) || !(std::fabs(p[v][1]) <= R::kMaxVertexXY) || !(p[v][2] >= 0 && p[v][2] <= 1))
                return fail("vertex %u outside the setup range", v);
            if (tex && (!(p[v][3] >= 1.0 / 65536 && p[v][3] <= 65536) || !(std::fabs(p[v][6]) <= R::kMaxVertexUV) || !(std::fabs(p[v][7]) <= R::kMaxVertexUV)))
                return fail("vertex %u: W, U or V outside the setup range", v);
        }
        auto edge = [](const double* a, const double* b, double x, double y) { return (b[0] - a[0]) * (y - a[1]) - (b[1] - a[1]) * (x - a[0]); };
        const double area = edge(p[0], p[1], p[2][0], p[2][1]);
        if (area == 0) return;
        const uint32_t tc = D(R::kTexCntrl);
        const double tw = std::exp2(tc >> R::kTxSizeXShift & 15), th = std::exp2(tc >> R::kTxSizeYShift & 15);
        auto weights = [&](double x, double y, double* w) {
            for (int i = 0; i < 3; ++i) w[i] = edge(p[(i + 1) % 3], p[(i + 2) % 3], x, y) / area;
        };
        auto uv = [&](double x, double y, double& u, double& v) { // the engine divides the interpolated U W by W
            double w[3], nu = 0, nv = 0, d = 0;
            weights(x, y, w);
            for (int i = 0; i < 3; ++i) nu += w[i] * p[i][3] * p[i][6], nv += w[i] * p[i][3] * p[i][7], d += w[i] * p[i][3];
            u = nu / d, v = nv / d;
        };
        const int x0 = std::max(static_cast<int>(std::floor(std::min({p[0][0], p[1][0], p[2][0]}))), 0);
        const int y0 = std::max(static_cast<int>(std::floor(std::min({p[0][1], p[1][1], p[2][1]}))), 0);
        const int x1 = std::min(static_cast<int>(std::ceil(std::max({p[0][0], p[1][0], p[2][0]}))), 4095);
        const int y1 = std::min(static_cast<int>(std::ceil(std::max({p[0][1], p[1][1], p[2][1]}))), 4095);
        // pixels at their top left corner, inside the edges or on a top or left one
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                double w[3];
                weights(x, y, w);
                bool in = true;
                for (int i = 0; i < 3 && in; ++i) {
                    const double *a = p[(i + 1) % 3], *b = p[(i + 2) % 3];
                    const double ex = (b[0] - a[0]) * (area > 0 ? 1 : -1), ey = (b[1] - a[1]) * (area > 0 ? 1 : -1);
                    in = w[i] > 0 || (w[i] == 0 && (ey < 0 || (ey == 0 && ex > 0)));
                }
                if (!in) continue;
                Fragment f{};
                for (int i = 0; i < 3; ++i) f.z += w[i] * p[i][2];
                f.z = std::clamp(f.z, 0.0, 1.0);
                auto lin = [&](int which, int shift) {
                    double r = 0;
                    for (int i = 0; i < 3; ++i) r += w[i] * (col[i][which] >> shift & 255);
                    return static_cast<uint32_t>(std::clamp(r + 0.5, 0.0, 255.0));
                };
                for (int k = 0; k < 4; ++k) f.c[k] = lin(0, k == 3 ? 24 : 16 - 8 * k), f.s[k] = lin(1, k == 3 ? 24 : 16 - 8 * k);
                if (tex) {
                    // one level of detail for 2x2 pixels from their first row and column, as the software pipe has it: the card's
                    // per pixel formula is not known
                    double u0, v0, ux, vx, uy, vy;
                    const int qx = x & ~1, qy = y & ~1;
                    uv(x, y, f.u, f.v), uv(qx, qy, u0, v0), uv(qx + 1, qy, ux, vx), uv(qx, qy + 1, uy, vy);
                    f.rho = std::max(std::hypot((ux - u0) * tw, (vx - v0) * th), std::hypot((uy - u0) * tw, (vy - v0) * th));
                }
                shade(x, y, f);
            }
    }
};

} // namespace emu
