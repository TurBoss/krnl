// Model of the RIVA 128 / 128ZX (NV03) for the host test: instance memory and RAMHT, PIO submission into CACHE1 with
// its FREE count, the 2D objects and the D3D triangle the driver uses, with the vertex slots as nv03-3dtest found them
// on hardware; VGA and DDC as emu::Card has them
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nv-riva/riva_nv3_regs.h"
#include "drivers/nv-riva/test/emu.h"

namespace emu {

namespace N = fb::riva::nv3;

struct Nv3Card {
    static constexpr uint32_t kBar1 = 16u << 20; // the aperture behind the registers in the test's address space
    static constexpr uint32_t kFifoEntries = N::kFifoBytes / 4;
    std::vector<uint8_t> vram;
    std::vector<uint32_t> reg = std::vector<uint32_t>((16u << 20) / 4);
    Card vga; // VGA and DDC
    std::function<void(const std::string&)> error;
    std::function<bool(int, int)> dbg;
    uint32_t bar1_bus = 0xe0000000; // bus address of the aperture
    struct Entry {
        uint32_t subc, mthd, data;
    };
    std::vector<Entry> fifo; // CACHE1
    uint32_t free_reads = 0;
    // between the first method and the CPU seeing the engine idle no memory but the engine's may change
    bool busy = false, expect_trap = false;
    std::vector<uint8_t> after;
    uint32_t sub_ctx[8] = {}, ctx_now = 0;
    bool y16[4] = {};
    uint32_t clip[4] = {}; // x, y, width, height: a new channel clips everything
    uint32_t rop = 0, pat_shape = 0, pat_c[2] = {}, pat_bits[2] = {}, gdi_c1 = 0, gdi_pt = 0, blit_in = 0, blit_out = 0, rect_c = 0, rect_pt = 0;
    uint32_t d3d[6] = {};
    uint32_t rec[5][N::kD3dVertexWords] = {}, rec_mask[5] = {};
    uint32_t slot[N::kD3dSlots][N::kD3dVertexWords] = {};
    uint64_t triangles = 0, words = 0, fills = 0, blits = 0, traps = 0, dropped = 0, sys_fetches = 0, drawn = 0;

    void fail(const char* f, uint32_t a = 0, uint32_t b = 0) {
        char s[200];
        snprintf(s, sizeof(s), f, a, b);
        if (error) error(s);
    }
    uint32_t load(uint32_t at, uint32_t n) {
        if (uint64_t{at} + n > vram.size()) return fail("read beyond memory at %x", at), 0;
        uint32_t v = 0;
        for (uint32_t i = 0; i < n; ++i) v |= uint32_t{vram[at + i]} << 8 * i;
        return v;
    }
    void store(uint32_t at, uint32_t v, uint32_t n) {
        if (uint64_t{at} + n > vram.size()) return fail("write beyond memory at %x", at);
        if (at + n > vram.size() - N::kRaminReserve) return fail("drawing into instance memory at %x", at);
        for (uint32_t i = 0; i < n; ++i) {
            vram[at + i] = static_cast<uint8_t>(v >> 8 * i);
            if (busy) after[at + i] = vram[at + i];
        }
    }
    // Instance memory: 16 byte units from the end of video memory down
    uint32_t pramin_at(uint32_t o) const { return static_cast<uint32_t>(vram.size()) - 16 - (o & ~15u) + (o & 15u); }
    uint32_t inst(uint32_t o) { return load(pramin_at(o), 4); }

    // --- host side ---
    uint32_t read(uint32_t off) {
        if (off & 3) return fail("read of %x", off), 0;
        if (off >= kBar1) {
            const uint32_t o = off - kBar1 - N::kPraminBar1;
            if (off < kBar1 + N::kPraminBar1 || o >= 0x8000) return fail("aperture read at %x", off - kBar1), 0;
            return inst(o);
        }
        if (off >= N::kUser && off < N::kUser + 0x10000) {
            if (off != N::kUser + N::kUserFree) return fail("read of the method address %x", off), 0;
            return free_bytes();
        }
        if (off == N::kCache1Status) return drain(0), N::kCache1Empty;
        if (off == N::kGrStatus) {
            drain(0);
            if (busy) idle();
            return 0;
        }
        if (off >= reg.size() * 4) return fail("read of %x", off), 0;
        return reg[off / 4];
    }
    // FREE as the FIFO drains: now and then a few entries still wait
    uint32_t free_bytes() {
        const uint32_t keep = std::min(static_cast<uint32_t>(fifo.size()), ++free_reads % 3);
        drain(keep);
        return (kFifoEntries - keep) * 4;
    }
    void idle() {
        for (size_t i = 0; i < vram.size(); ++i)
            if (vram[i] != after[i]) {
                fail("memory written while the engine ran, at %x: %x", static_cast<uint32_t>(i), vram[i] | after[i] << 8);
                break;
            }
        busy = false;
    }
    void write(uint32_t off, uint32_t v) {
        if (off & 3) return fail("write of %x", off);
        if (off >= kBar1) {
            const uint32_t o = off - kBar1 - N::kPraminBar1;
            if (off < kBar1 + N::kPraminBar1 || o >= 0x8000) return fail("aperture write at %x", off - kBar1);
            if (busy) fail("instance memory written while the engine runs, at %x", o);
            const uint32_t at = pramin_at(o);
            for (uint32_t i = 0; i < 4; ++i) vram[at + i] = static_cast<uint8_t>(v >> 8 * i);
            return;
        }
        if (off >= N::kUser && off < N::kUser + 0x10000) return push((off - N::kUser) / N::kSubcStride, off & (N::kSubcStride - 1), v);
        if (off >= reg.size() * 4) return fail("write of %x", off);
        if (off >= 0x400000 && off < 0x402000 && busy) fail("PGRAPH register %x written while the engine runs", off);
        if (off == N::kGrSurfFormat)
            for (uint32_t s = 0; s < 4; ++s)
                if ((v ^ reg[off / 4]) >> 4 * s & 15u) y16[s] = false;
        reg[off / 4] = v;
    }
    uint8_t read8(uint32_t off) { return vga.read8(off); }
    void write8(uint32_t off, uint8_t v) { vga.write8(off, v); }

    // --- PIO ---
    void push(uint32_t subc, uint32_t m, uint32_t v) {
        if (subc >= 8) return fail("channel %x written", subc);
        if (reg[N::kFifoCaches / 4] != 1 || reg[N::kCache1Push0 / 4] != 1 || reg[N::kCache1Pull0 / 4] != 1) return fail("method %x with the FIFO off", m);
        if (fifo.size() >= kFifoEntries) return fail("PIO FIFO overrun by method %x", m);
        if (!busy) after = vram, busy = true;
        fifo.push_back({subc, m, v}), ++words;
    }
    void drain(uint32_t keep) {
        size_t n = 0;
        while (fifo.size() - n > keep) {
            const Entry e = fifo[n++];
            method(e.subc, e.mthd, e.data);
        }
        fifo.erase(fifo.begin(), fifo.begin() + static_cast<ptrdiff_t>(n));
    }
    uint32_t lookup(uint32_t handle) {
        const uint32_t bucket = N::ramht_bucket(handle);
        for (uint32_t w = 0; w < N::kRamhtWays; ++w) {
            const uint32_t at = N::kRamht + (bucket * N::kRamhtWays + w) * 8;
            if (inst(at) == handle && (inst(at + 4) & N::kCtxValid) && !(inst(at + 4) >> 24)) return inst(at + 4);
        }
        return fail("handle %x not in RAMHT", handle), 0;
    }
    // Software methods of the vendor's driver (nvkm nv03_fifo_sw_mthd): the hardware traps them
    static bool soft(uint32_t cls, uint32_t m) {
        if (m == 0x100 || m == 0x104 || (m >= 0x200 && m < 0x300)) return true;
        if (m == 0x300) return cls != 0x42 && cls != 0x45 && cls != 0x50 && cls != 0x5c && cls != 0x41 && cls != 0x43;
        if (m == 0x304) return cls == 0x46 || cls == 0x4c || cls == 0x4d || cls == 0x4e || cls == 0x52 || cls == 0x54 || cls == 0x5c;
        return m == 0x308 && (cls == 0x4d || cls == 0x5c);
    }
    uint32_t dest_slot(uint32_t cw) {
        const uint32_t m = cw >> 20 & 15;
        if (m != 1 && m != 2 && m != 4 && m != 8) return fail("context %x: destination slots", cw), 0;
        return static_cast<uint32_t>(__builtin_ctz(m));
    }
    // Pixel size of a slot, 0 for none; y16: raw 16 bit words
    uint32_t slot_cpp(uint32_t s, bool& raw) {
        const uint32_t nib = reg[N::kGrSurfFormat / 4] >> 4 * s & 15;
        raw = y16[s];
        if (!(nib & N::kSfValid)) return 0;
        return y16[s] || (nib & 3) == N::kSf16 ? 2 : (nib & 3) == N::kSf32 ? 4 : 0;
    }
    uint32_t surf_off(uint32_t s) const { return reg[(N::kGrSurfOffset + 4 * s) / 4]; }
    uint32_t surf_pitch(uint32_t s) const { return reg[(N::kGrSurfPitch + 4 * s) / 4]; }
    bool clipped(int x, int y) const {
        return x < static_cast<int>(clip[0]) || y < static_cast<int>(clip[1]) || x >= static_cast<int>(clip[0] + clip[2]) || y >= static_cast<int>(clip[1] + clip[3]);
    }

    void method(uint32_t subc, uint32_t m, uint32_t v) {
        if (m == N::kMthdObject) return void(sub_ctx[subc] = lookup(v));
        const uint32_t ctx = sub_ctx[subc], cls = ctx >> 16 & 0x7f, cw = inst((ctx & 0xffff) << 4);
        if (!ctx) return fail("method %x without an object", m);
        if (soft(cls, m)) return fail("software method %x of class %x", m, cls);
        ctx_now = ctx;
        switch (cls) {
        case N::kHwRop:
            if (m != N::kRopRop) break;
            return void(rop = v & 0xff);
        case N::kHwClip:
            if (m == N::kClipPoint) return void((clip[0] = v & 0xffff, clip[1] = v >> 16));
            if (m == N::kClipSize) return void((clip[2] = v & 0xffff, clip[3] = v >> 16));
            break;
        case N::kHwPattern:
            if (m == N::kPatShape) return void(pat_shape = v);
            if (m == N::kPatColor0 || m == N::kPatColor0 + 4) return void(pat_c[(m - N::kPatColor0) / 4] = v);
            if (m == N::kPatBits0 || m == N::kPatBits0 + 4) return void(pat_bits[(m - N::kPatBits0) / 4] = v);
            break;
        case N::kHwSurf: {
            const uint32_t s = dest_slot(cw);
            if (m == N::kSurfFormat) {
                if (v != N::kSurfX1R5G5B5 && v != N::kSurfY16) return fail("surface format %x", v);
                uint32_t& f = reg[N::kGrSurfFormat / 4];
                f = (f & ~(15u << 4 * s)) | (N::kSfValid | (v == N::kSurfY16 ? 0u : N::kSf16)) << 4 * s, y16[s] = v == N::kSurfY16;
                return;
            }
            if (m == N::kSurfOffset) {
                if ((v & 15) || v >= vram.size()) return fail("surface offset %x", v);
                return void(reg[(N::kGrSurfOffset + 4 * s) / 4] = v);
            }
            break;
        }
        case N::kHwGdi:
            if (m == N::kGdiColor1) return void(gdi_c1 = v);
            if (m == N::kGdiRect) return void(gdi_pt = v);
            if (m == N::kGdiRect + 4) return fill(cw, gdi_pt >> 16, gdi_pt & 0xffff, v >> 16, v & 0xffff, gdi_c1);
            break;
        case N::kHwRect:
            if (m == N::kRectColor) return void(rect_c = v);
            if (m == N::kRectPoint) return void(rect_pt = v);
            if (m == N::kRectSize) return fill(cw, rect_pt & 0xffff, rect_pt >> 16, v & 0xffff, v >> 16, rect_c);
            break;
        case N::kHwBlit:
            if (m == N::kBlitPointIn) return void(blit_in = v);
            if (m == N::kBlitPointOut) return void(blit_out = v);
            if (m == N::kBlitSize) return blit(cw, v & 0xffff, v >> 16);
            break;
        case N::kHwD3d:
            if (m >= N::kD3dTexOffset && m <= N::kD3dAlpha) return void(d3d[(m - N::kD3dTexOffset) / 4] = v);
            if (m >= N::kD3dVertex && m < 0x2000) return vertex(cw, m - N::kD3dVertex, v);
            break;
        default: return fail("object of class %x", cls);
        }
        fail("method %x of class %x", m, cls);
    }

    // --- 2D ---
    bool raster_op(uint32_t cw) {
        const uint32_t op = cw >> 24 & 0x1f;
        if (op == 0x17) return true;
        if (op != 0x10 || rop != N::kRopCopy) return fail("operation %x raster operation %x", op, rop), false;
        return true;
    }
    // The colour format of the object and the pixels of the destination agree
    bool pixel_of(uint32_t cw, uint32_t s, uint32_t c, uint32_t& cpp, uint32_t& px) {
        bool raw = false;
        cpp = slot_cpp(s, raw);
        const uint32_t f = cw & 15;
        if (f == N::kFmtX1R5G5B5 && cpp == 2 && !raw) return px = (c & 0x7fff) | 0x8000, true;
        if (f == N::kFmtX8R8G8B8 && cpp == 4) return px = c & 0xffffff, true;
        if (f == N::kFmtY16 && cpp == 2 && raw) return px = c & 0xffff, true;
        return fail("colour format %x on surface slot %x", f, s), false;
    }
    void fill(uint32_t cw, uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, uint32_t c) {
        const uint32_t s = dest_slot(cw);
        uint32_t cpp = 0, px = 0;
        if (!raster_op(cw) || !pixel_of(cw, s, c, cpp, px)) return;
        ++fills;
        for (uint32_t y = y0; y < y0 + h; ++y)
            for (uint32_t x = x0; x < x0 + w; ++x)
                if (!clipped(static_cast<int>(x), static_cast<int>(y))) store(surf_off(s) + y * surf_pitch(s) + x * cpp, px, cpp);
    }
    // Overlapping copies come out as from a copy of the source
    void blit(uint32_t cw, uint32_t w, uint32_t h) {
        const uint32_t d = dest_slot(cw), s = cw >> 16 & 3;
        bool rd = false, rs = false;
        const uint32_t cpp = slot_cpp(d, rd), scpp = slot_cpp(s, rs);
        uint32_t ccpp = 0, px = 0;
        if (!raster_op(cw) || !pixel_of(cw, d, 0, ccpp, px)) return;
        if (cpp != scpp || rd != rs) return fail("blit between slots of %x and %x bytes", cpp, scpp);
        ++blits;
        const uint32_t sx = blit_in & 0xffff, sy = blit_in >> 16, dx = blit_out & 0xffff, dy = blit_out >> 16;
        std::vector<uint32_t> px_in(size_t{w} * h);
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) px_in[y * w + x] = load(surf_off(s) + (sy + y) * surf_pitch(s) + (sx + x) * cpp, cpp);
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x)
                if (!clipped(static_cast<int>(dx + x), static_cast<int>(dy + y))) store(surf_off(d) + (dy + y) * surf_pitch(d) + (dx + x) * cpp, px_in[y * w + x], cpp);
    }

    // --- D3D triangle: a record goes to the slot of its word; a word that names three slots draws them ---
    void vertex(uint32_t cw, uint32_t at, uint32_t v) {
        const uint32_t k = at / 0x20, i = (at & 0x1f) / 4;
        if (k >= 5) return void(++dropped); // records from 0x10a0 on
        rec[k][i] = v, rec_mask[k] |= 1u << i;
        if (i != N::kD3dVertexWords - 1) return;
        if (rec_mask[k] != 0xff) fail("record %x incomplete: %x", k, rec_mask[k]);
        rec_mask[k] = 0;
        const uint32_t w = rec[k][0], a = w & 15, b = w >> 4 & 15, c = w >> 8 & 15;
        memcpy(slot[a], rec[k], sizeof(slot[a]));
        if (a != b && b != c && a != c) triangle(cw, a, b, c);
    }
    static uint32_t morton(uint32_t x, uint32_t y) {
        uint32_t m = 0;
        for (uint32_t i = 0; i < 11; ++i) m |= (x >> i & 1u) << 2 * i | (y >> i & 1u) << (2 * i + 1);
        return m;
    }
    struct Rgba {
        uint32_t c[4]; // r, g, b, a
    };
    static Rgba argb(uint32_t v) { return {{v >> 16 & 255, v >> 8 & 255, v & 255, v >> 24}}; }
    // Address of a texture byte through the DMA object of the triangle; ~0: system memory
    uint32_t tex_addr(uint32_t dma, uint32_t o) {
        const uint32_t dw0 = inst(dma), limit = inst(dma + 4), target = dw0 >> 24 & 3;
        if (!(dw0 & 0x00010000) || o > limit || target == 1) return fail("texture DMA object %x offset %x", dw0, o), 0;
        const uint32_t pte = inst(dma + 8 + 4 * (o >> 12));
        if ((pte & 3) != 3) return fail("texture page %x not present", o), 0;
        const uint32_t a = (pte & ~0xfffu) | (o & 0xfff);
        if (!target) return a;
        return a - bar1_bus < vram.size() ? a - bar1_bus : ~0u;
    }
    Rgba texel(uint32_t dma, uint32_t base, uint32_t fmt, uint32_t x, uint32_t y) {
        const uint32_t a = tex_addr(dma, base + 2 * morton(x, y));
        if (a == ~0u) return ++sys_fetches, Rgba{{0, 0, 0, 0}};
        const uint32_t v = load(a, 2);
        switch (fmt) {
        case N::kTfA1R5G5B5: return {{Card::widen(v >> 10 & 31, 5), Card::widen(v >> 5 & 31, 5), Card::widen(v & 31, 5), v & 0x8000 ? 255u : 0u}};
        case N::kTfX1R5G5B5: return {{Card::widen(v >> 10 & 31, 5), Card::widen(v >> 5 & 31, 5), Card::widen(v & 31, 5), 255}};
        case N::kTfA4R4G4B4: return {{(v >> 8 & 15) * 17, (v >> 4 & 15) * 17, (v & 15) * 17, (v >> 12) * 17}};
        default: return {{Card::widen(v >> 11, 5), Card::widen(v >> 5 & 63, 6), Card::widen(v & 31, 5), 255}};
        }
    }
    // Nearest and bilinear with the texel origin at the corner (the vendor moves filtered coordinates by 7/16 texel)
    Rgba sample(uint32_t dma, double s, double t, bool linear, uint32_t wu, uint32_t wv) {
        const uint32_t lg = d3d[1] >> N::kTfMaxShift, size = 1u << lg, fmt = d3d[1] >> N::kTfFormatShift & 3;
        auto wrap = [&](int64_t i, uint32_t mode) {
            return static_cast<uint32_t>(mode == 1 ? ((i % size) + size) % size : std::clamp<int64_t>(i, 0, size - 1));
        };
        const double u = s * size, v = t * size;
        if (!linear) return texel(dma, d3d[0], fmt, wrap(static_cast<int64_t>(std::floor(u)), wu), wrap(static_cast<int64_t>(std::floor(v)), wv));
        const int64_t x0 = static_cast<int64_t>(std::floor(u)), y0 = static_cast<int64_t>(std::floor(v));
        const double fx = u - static_cast<double>(x0), fy = v - static_cast<double>(y0);
        double r[4] = {};
        for (int i = 0; i < 4; ++i) {
            const Rgba c = texel(dma, d3d[0], fmt, wrap(x0 + (i & 1), wu), wrap(y0 + (i >> 1), wv));
            for (int k = 0; k < 4; ++k) r[k] += c.c[k] * (i & 1 ? fx : 1 - fx) * (i >> 1 ? fy : 1 - fy);
        }
        Rgba o;
        for (int k = 0; k < 4; ++k) o.c[k] = static_cast<uint32_t>(r[k] + 0.5);
        return o;
    }
    static bool pass(uint32_t cond, bool a, bool z) { return cond == 4 || (cond == 3 && z) || (cond == 2 && a && z) || (cond == 1 && a); }

    void triangle(uint32_t cw, uint32_t i0, uint32_t i1, uint32_t i2) {
        const uint32_t idx[3] = {i0, i1, i2}, ctl = d3d[4], tf = d3d[1];
        if ((cw >> 24 & 0x1f) != 0x17 || !(cw & 0x1000)) return fail("D3D context %x", cw);
        const uint32_t cs = dest_slot(cw), zs = N::kSlotZeta;
        bool raw = false;
        if (slot_cpp(cs, raw) != 2 || raw) return fail("D3D colour slot %x", cs);
        double p[3][8];
        for (int v = 0; v < 3; ++v)
            for (uint32_t k = 2; k < N::kD3dVertexWords; ++k) {
                float f;
                memcpy(&f, &slot[idx[v]][k], 4);
                p[v][k] = f;
            }
        for (int v = 0; v < 3; ++v)
            if (!(std::fabs(p[v][2]) <= 2048) || !(std::fabs(p[v][3]) <= 2048) || !(p[v][4] >= 0 && p[v][4] <= 1) || !(p[v][5] > 0))
                return fail("vertex in slot %u outside the setup range", idx[v]);
        auto edge = [&](int a, int b, double x, double y) { return (p[b][2] - p[a][2]) * (y - p[a][3]) - (p[b][3] - p[a][3]) * (x - p[a][2]); };
        const double area = edge(0, 1, p[2][2], p[2][3]);
        if (area == 0) {
            ++traps, reg[N::kGrIntr / 4] |= 1, reg[N::kGrIntr1 / 4] |= 1; // setup trap: the vendor never sends them
            if (!expect_trap) fail("zero area triangle in slots %x", i0 | i1 << 4 | i2 << 8);
            return;
        }
        const uint32_t interp = ctl & 15, wu = ctl >> 4 & 3, wv = ctl >> 6 & 3, cull = ctl >> 12 & 7, zf = ctl >> 16 & 15, zw = ctl >> 20 & 7, cwc = ctl >> 24 & 7;
        const uint32_t ab = ctl >> 10 & 3, bl = ctl >> 28, af = d3d[5] >> 8 & 15, aref = d3d[5] & 255;
        if ((interp != 0 && interp != 2) || (wu != 1 && wu != 3) || (wv != 1 && wv != 3) || cull != 1 || !zf || zf > 8 || zw > 4 || cwc > 4 || ab == 1 ||
            (bl & 2) || ((bl & 1) && (bl != 1 || ab)) || !af || af > 8 || d3d[2] != N::kD3dFilterDefault)
            return fail("control %x alpha %x", ctl, d3d[5]);
        const uint32_t lg = tf >> N::kTfMaxShift;
        if (lg != (tf >> N::kTfMinShift & 15) || lg < N::kTexMinLog2 || lg > N::kTexMaxLog2 || (tf & 0x00cfffff) || (d3d[0] & (N::kTexAlign - 1)))
            return fail("texture format %x at %x: one level", tf, d3d[0]);
        const bool zeta = zf != 8 || zw;
        if (zeta && (slot_cpp(zs, raw) != 2 || !raw)) return fail("D3D zeta slot");
        ++triangles;
        const uint32_t dma = (inst(((ctx_now & 0xffff) << 4) + 4) & 0xffff) << 4;
        const Rgba fog = argb(d3d[3]);
        auto lin = [&](const double* w, uint32_t word, int shift) {
            double r = 0;
            for (int i = 0; i < 3; ++i) r += w[i] * (slot[idx[i]][word] >> shift & 255);
            return static_cast<uint32_t>(std::clamp(r, 0.0, 255.0) + 0.5);
        };
        const int x0 = std::max(static_cast<int>(std::floor(std::min({p[0][2], p[1][2], p[2][2]}))), static_cast<int>(clip[0]));
        const int y0 = std::max(static_cast<int>(std::floor(std::min({p[0][3], p[1][3], p[2][3]}))), static_cast<int>(clip[1]));
        const int x1 = std::min(static_cast<int>(std::ceil(std::max({p[0][2], p[1][2], p[2][2]}))), static_cast<int>(clip[0] + clip[2]) - 1);
        const int y1 = std::min(static_cast<int>(std::ceil(std::max({p[0][3], p[1][3], p[2][3]}))), static_cast<int>(clip[1] + clip[3]) - 1);
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                // pixel centres, the top and left edges in
                const double cx = x + 0.5, cy = y + 0.5;
                double w[3];
                bool in = true;
                for (int i = 0; i < 3 && in; ++i) {
                    const int a = (i + 1) % 3, b = (i + 2) % 3;
                    w[i] = edge(a, b, cx, cy) / area;
                    const double ex = (p[b][2] - p[a][2]) * (area > 0 ? 1 : -1), ey = (p[b][3] - p[a][3]) * (area > 0 ? 1 : -1);
                    in = w[i] > 0 || (w[i] == 0 && (ey < 0 || (ey == 0 && ex > 0)));
                }
                if (!in) continue;
                double z = 0, d = 0, s = 0, t = 0;
                for (int i = 0; i < 3; ++i) z += w[i] * p[i][4], d += w[i] * p[i][5], s += w[i] * p[i][5] * p[i][6], t += w[i] * p[i][5] * p[i][7];
                const Rgba tex = sample(dma, s / d, t / d, interp == 2, wu, wv);
                Rgba c;
                for (int k = 0; k < 4; ++k) c.c[k] = (tex.c[k] * lin(w, 1, k == 3 ? 24 : 16 - 8 * k) + 127) / 255;
                if (const uint32_t fb = lin(w, 0, 24))
                    for (int k = 0; k < 3; ++k) c.c[k] = (c.c[k] * (255 - fb) + fog.c[k] * fb + 127) / 255;
                const bool apass = Card::compare(af, c.c[3], aref);
                const uint32_t za = surf_off(zs) + static_cast<uint32_t>(y) * surf_pitch(zs) + static_cast<uint32_t>(x) * 2;
                const uint32_t nz = static_cast<uint32_t>(std::llround(std::clamp(z, 0.0, 1.0) * 65535));
                const bool zpass = !zeta || Card::compare(zf, nz, load(za, 2));
                if (dbg && dbg(x, y)) fprintf(stderr, "DBG %d,%d s %.5f t %.5f z %.5f c %u %u %u %u tex %u %u %u %u\n", x, y, s / d, t / d, z, c.c[0], c.c[1], c.c[2], c.c[3], tex.c[0], tex.c[1], tex.c[2], tex.c[3]);
                if (pass(zw, apass, zpass)) store(za, nz, 2);
                if (!pass(cwc, apass, zpass)) continue;
                const uint32_t ca = surf_off(cs) + static_cast<uint32_t>(y) * surf_pitch(cs) + static_cast<uint32_t>(x) * 2, dv = load(ca, 2);
                const uint32_t dst[3] = {Card::widen(dv >> 10 & 31, 5), Card::widen(dv >> 5 & 31, 5), Card::widen(dv & 31, 5)};
                const uint32_t a = ab == 0 ? c.c[3] : ab == 2 ? 255 - c.c[3] : 255, sf = bl & 8 ? 0 : a, df = bl & 4 ? 0 : 255 - a;
                uint32_t px = 0x8000;
                for (int k = 0; k < 3; ++k) {
                    const uint32_t o = bl & 1 ? std::min(c.c[k] + dst[k], 255u) : std::min((c.c[k] * sf + dst[k] * df + 127) / 255, 255u);
                    px |= ((o * 31 + 127) / 255) << (10 - 5 * k);
                }
                store(ca, px, 2), ++drawn;
            }
    }
};

} // namespace emu
