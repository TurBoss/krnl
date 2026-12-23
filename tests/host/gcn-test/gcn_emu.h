// GFX8 wave64 emulator for the instructions the amd-gcn compiler emits, to check compiled code against the IR
// interpreter on the host
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

struct GcnEmu {
    static constexpr int kLanes = 64;
    uint32_t s[128]{};
    uint64_t vcc = 0, exec = ~0ull;
    uint32_t m0 = 0;
    struct Msg {
        uint32_t simm, m0;
        uint64_t exec;
    };
    std::vector<Msg> msgs; // s_sendmsg in order
    bool scc = false;
    std::vector<uint32_t> v = std::vector<uint32_t>(256 * kLanes);
    std::vector<uint8_t> mem;        // flat memory, addresses are byte offsets
    std::vector<uint8_t>* memp = &mem; // memory the wave accesses (shared by the waves of a dispatch)
    uint64_t mc_base = 0; // GPU address of memp[0]
    static inline void (*on_write)(uint64_t mc, uint32_t n) = nullptr; // every memory write, GPU address
    std::vector<uint8_t>* lds = nullptr; // workgroup LDS: accesses must stay inside
    bool done = false, at_barrier = false;
    std::vector<uint32_t> code;
    float interp[64][4][kLanes]{};   // v_interp results per attribute, channel and lane
    // planes: v_interp from P0, P10, P20 per attribute and channel instead (p1: P10 * S + P0, p2: P20 * S + D)
    bool planes = false;
    float plane[64][4][3]{};
    struct Export {
        uint32_t target, en;
        bool done, compr = false;
        uint64_t exec;
        uint32_t val[4][kLanes];
    };
    std::vector<Export> exports;
    // MIMG: the address registers per lane; results follow from the first address dword
    struct Mimg {
        uint32_t op, dmask;
        bool da, unrm;
        uint32_t t[8]; // T#
        uint32_t smp[4]; // S#
        uint32_t addr[16][kLanes];
    };
    std::vector<Mimg> mimgs;
    std::string err;
    // Typed buffer texels (buffer_load/store_format_*): unpack to or pack from the components in R, G, B, A order
    // per BUF_DATA_FORMAT / BUF_NUM_FORMAT; unset, load_format_xyzw reads 4 dwords
    bool (*fmt_io)(uint32_t dfmt, uint32_t nfmt, bool store, uint8_t* p, uint32_t c[4]) = nullptr;
    // Storage image MIMG (image_load, image_store, GFX8 image_atomic_*) on memp through the T#, texels by fmt_io;
    // unset, MIMG results follow from the first address dword
    bool images = false;
    // Sampled-texture MIMG (image_sample*, image_gather4*, image_get_resinfo, image_load(_mip) without images)
    // through the T# and S# (sample_op); texels by fmt_io
    bool sampling = false;
    // byte offset of element (x, y) of slice z in ARRAY_1D_TILED_THIN1 (13) or 2D_TILED_THIN1 (14) slices of pitch
    // elements and rows (before the tile mode's alignment)
    bool (*tile_off)(uint32_t tile, uint32_t bpe, uint32_t x, uint32_t y, uint32_t z, uint32_t pitch, uint32_t rows,
                     uint64_t& off) = nullptr;
    uint64_t steps = 0, movs = 0; // executed instructions, register to register moves
    bool trace = false; // VALU results of trace_lane
    int trace_lane = 0;

    uint32_t& V(uint32_t r, int l) { return v[r * kLanes + l]; }
    static float f(uint32_t u) { float x; std::memcpy(&x, &u, 4); return x; }
    static uint32_t u(float x) { uint32_t r; std::memcpy(&r, &x, 4); return r; }
    uint32_t rd32(uint64_t a) const {
        uint32_t x = 0;
        if (a >= mc_base && a - mc_base + 4 <= memp->size()) std::memcpy(&x, &(*memp)[a - mc_base], 4);
        return x;
    }
    void wr32(uint64_t a, uint32_t x) {
        if (on_write) on_write(a, 4);
        if (a >= mc_base && a - mc_base + 4 <= memp->size()) std::memcpy(&(*memp)[a - mc_base], &x, 4);
    }
    static uint32_t atom(uint32_t op, uint32_t old, uint32_t v, uint32_t cmp) { // AtomOp order
        switch (op) {
            case 0: return old + v;
            case 1: return static_cast<int32_t>(v) < static_cast<int32_t>(old) ? v : old;
            case 2: return static_cast<int32_t>(v) > static_cast<int32_t>(old) ? v : old;
            case 3: return v < old ? v : old;
            case 4: return v > old ? v : old;
            case 5: return old & v;
            case 6: return old | v;
            case 7: return old ^ v;
            case 8: return v;
            default: return old == cmp ? v : old;
        }
    }
    bool fail(const char* m, uint32_t w = 0) {
        char b[96];
        std::snprintf(b, sizeof b, "%s %08x at %zu", m, w, static_cast<size_t>(pc));
        err = b;
        return false;
    }
    size_t pc = 0;

    uint64_t sreg64(uint32_t c) const {
        if (c == 106) return vcc;
        if (c == 126) return exec;
        if (c < 128) return s[c] | static_cast<uint64_t>(s[c + 1]) << 32;
        return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(konst(c, 0))));
    }
    void wsreg64(uint32_t c, uint64_t x) {
        if (c == 106) vcc = x;
        else if (c == 126) exec = x;
        else s[c] = static_cast<uint32_t>(x), s[c + 1] = static_cast<uint32_t>(x >> 32);
    }
    static uint32_t konst(uint32_t c, uint32_t lit) {
        if (c >= 128 && c <= 192) return c - 128;
        if (c >= 193 && c <= 208) return static_cast<uint32_t>(192 - static_cast<int32_t>(c));
        switch (c) {
            case 240: return 0x3F000000u;
            case 241: return 0xBF000000u;
            case 242: return 0x3F800000u;
            case 243: return 0xBF800000u;
            case 244: return 0x40000000u;
            case 245: return 0xC0000000u;
            case 246: return 0x40800000u;
            case 247: return 0xC0800000u;
            case 255: return lit;
            default:  return 0;
        }
    }
    uint32_t sval(uint32_t c, uint32_t lit) const {
        if (c < 104) return s[c];
        if (c == 106) return static_cast<uint32_t>(vcc);
        if (c == 107) return static_cast<uint32_t>(vcc >> 32);
        if (c == 124) return m0;
        if (c == 126) return static_cast<uint32_t>(exec);
        if (c == 127) return static_cast<uint32_t>(exec >> 32);
        return konst(c, lit);
    }
    uint32_t src(uint32_t c, int l, uint32_t lit) { return c >= 256 ? V(c - 256, l) : sval(c, lit); }
    void wsreg(uint32_t c, uint32_t x) {
        if (c < 104) s[c] = x;
        else if (c == 106) vcc = (vcc & ~0xFFFFFFFFull) | x;
        else if (c == 107) vcc = (vcc & 0xFFFFFFFFull) | static_cast<uint64_t>(x) << 32;
        else if (c == 124) m0 = x;
        else if (c == 126) exec = (exec & ~0xFFFFFFFFull) | x;
        else if (c == 127) exec = (exec & 0xFFFFFFFFull) | static_cast<uint64_t>(x) << 32;
    }
    bool on(int l) const { return (exec >> l) & 1; }

    // Texel address of a storage image MIMG lane: one-level LINEAR_GENERAL / LINEAR_ALIGNED T#s of 1D, 2D and
    // arrays (rows of PITCH, slices of PITCH times the rows, POW2_PAD to a power of two); the layer from BASE_ARRAY;
    // lanes outside the level fail (the driver masks them)
    bool image_addr(const Mimg& mi, int l, uint32_t el, uint64_t& a) {
        const uint32_t* t = mi.t;
        const uint64_t base = (t[0] | uint64_t{t[1] & 0xFFu} << 32) << 8;
        const uint32_t w = (t[2] & 0x3FFF) + 1, h = (t[2] >> 14 & 0x3FFF) + 1;
        const uint32_t tile = t[3] >> 20 & 0x1F, pow2 = t[3] >> 25 & 1, type = t[3] >> 28;
        const uint32_t depth = (t[4] & 0x1FFF) + 1, pitch = (t[4] >> 13 & 0x3FFF) + 1;
        const uint32_t barr = t[5] & 0x1FFF, larr = t[5] >> 13 & 0x1FFF;
        const bool arr1 = type == 12, arr2 = type == 13;
        if (!(type == 8 || type == 9 || arr1 || arr2)) return fail("image type", t[3]);
        if (t[3] >> 12 & 0xFF) return fail("image levels", t[3]);
        if ((arr1 || arr2) != mi.da) return fail("image DA", t[3]);
        if (tile != 8 && tile != 9 && !((tile == 13 || tile == 14) && tile_off)) return fail("image tile mode", t[3]);
        if (tile == 9 && pow2) return fail("LINEAR_GENERAL POW2_PAD", t[3]);
        // rows at least 64 texels apart (Kabini read 8-byte texels' rows 32 apart as 64)
        if (tile == 9 && !(type == 8 || arr1) && pitch % (el >= 4 ? 64u : 256u / el)) return fail("LINEAR_GENERAL pitch", pitch);
        const uint32_t x = mi.addr[0][l], y = type == 8 || arr1 ? 0 : mi.addr[1][l];
        const uint32_t z = (arr1 ? mi.addr[1][l] : arr2 ? mi.addr[2][l] : 0) + barr;
        if (x >= w || y >= h || z > larr || larr >= depth) return fail("image access out of range", x);
        uint32_t rows = type == 8 || arr1 ? 1 : h;
        if (pow2)
            while (rows & (rows - 1)) rows += rows & -rows;
        if (tile == 13 || tile == 14) {
            uint64_t off = 0;
            if (!tile_off(tile, el, x, y, z, pitch, rows, off)) return fail("image tiling", t[3]);
            a = base + off;
            return true;
        }
        a = base + ((uint64_t{z} * rows + y) * pitch + x) * el;
        return true;
    }
    static uint64_t& image_lanes() { static uint64_t n = 0; return n; } // lanes of storage image MIMG so far
    bool image_op(const Mimg& mi, uint32_t vd, bool glc) {
        static const uint32_t kEl[64] = {0, 1, 2, 2, 4, 4, 4, 4, 4, 4, 4, 8, 8, 12, 16};
        const uint32_t df = mi.t[1] >> 20 & 0x3F, nf = mi.t[1] >> 26 & 0xF, el = kEl[df];
        if (!exec) return true; // the lanes of the other descriptor kind
        image_lanes() += static_cast<uint64_t>(__builtin_popcountll(exec));
        if (!el || !fmt_io) return fail("image data format", mi.t[1]);
        // GFX8 atomics in AtomOp order: swap, cmpswap, add, -, smin, umin, smax, umax, and, or, xor
        static const int kAt[] = {8, 9, 0, -1, 1, 3, 2, 4, 5, 6, 7};
        for (int l = 0; l < kLanes; ++l) {
            if (!on(l)) continue;
            uint64_t a = 0;
            if (!image_addr(mi, l, el, a)) return false;
            if (on_write && mi.op != 0x00) on_write(a, el);
            if (a < mc_base || a - mc_base + el > memp->size()) return fail("image texel out of memory", static_cast<uint32_t>(a));
            a -= mc_base;
            uint32_t c[4] = {0, 0, 0, 0};
            if (mi.op >= 0x10) {
                // 32 UINT and SINT; 32 FLOAT takes swaps (radeonsi's float imageAtomicExchange)
                if (el != 4 || (nf != 4 && nf != 5 && !(nf == 7 && mi.op == 0x10)) || (a & 3)) return fail("image atomic format", mi.t[1]);
                const int at = kAt[mi.op - 0x10];
                const uint32_t old = rd32(a);
                wr32(a, atom(static_cast<uint32_t>(at), old, V(vd, l), at == 9 ? V(vd + 1, l) : 0));
                if (glc) V(vd, l) = old;
                continue;
            }
            if (mi.op == 0x08) {
                for (uint32_t i = 0, k = 0; i < 4; ++i)
                    if (mi.dmask >> i & 1) c[i] = V(vd + k++, l);
                if (!fmt_io(df, nf, true, &(*memp)[a], c)) return fail("image store format", mi.t[1]);
                continue;
            }
            if (!fmt_io(df, nf, false, &(*memp)[a], c)) return fail("image load format", mi.t[1]);
            const uint32_t one = nf == 4 || nf == 5 ? 1u : 0x3F800000u;
            for (uint32_t i = 0, k = 0; i < 4; ++i) {
                if (!(mi.dmask >> i & 1)) continue;
                const uint32_t sel = (mi.t[3] >> (3 * i)) & 7;
                V(vd + k++, l) = sel >= 4 ? c[sel - 4] : sel == 1 ? one : 0u;
            }
        }
        return true;
    }

    // Sampled texture of a T# and S# (GFX8): image_get_resinfo, image_load(_mip) of sampled textures, image_sample*
    // and image_gather4* with their address VGPRs in the ISA's order (offsets, bias, z-compare, derivatives,
    // coordinates, LOD or clamp). 1D, 2D, 3D, cube and array types, mip chains (tex_addr), point and bilinear
    // filtering per level, point and linear mip filters, every wrap mode with the three constant border colours and
    // the border table (bc_base), depth compares per texel before filtering. The LOD: implicit from the quad's first
    // lanes (coarse) or the derivatives, plus bias and LOD_BIAS, minification decided before the MIN_LOD / MAX_LOD
    // clamp (GL's rule, c = 0.5 for linear magnification with point mips), point mips rounded as GL. What it does
    // not model sets unmodelled (anisotropy, block-compressed and multisampled data, filtering across cube faces).
    std::string unmodelled;
    // byte offset from the T# base of element (x, y) of slice z of a level (the chain layout the T# describes)
    bool (*tex_addr)(const uint32_t* t, uint32_t el, uint32_t level, uint32_t x, uint32_t y, uint32_t z, uint64_t& off) = nullptr;
    uint64_t bc_base = 0; // TA_BC_BASE_ADDR << 8: the border colour table, 16 bytes per entry
    // with images and sampling: true for T#s of sampled textures, whose image_load goes to sample_op
    bool (*sampled_tsharp)(const uint32_t* t) = nullptr;
    bool unmod(const char* w) {
        if (unmodelled.empty()) unmodelled = w;
        return true;
    }
    struct TexDesc {
        uint64_t base;
        uint32_t df, nf, el, w, h, d, pitch, base_lvl, last_lvl, tile, pow2, type, barr, larr, dims;
        float min_lod;
        bool arr, cube, intf;
    };
    bool tex_desc(const uint32_t* t, TexDesc& x) {
        static const uint32_t kEl[64] = {0, 1, 2, 2, 4, 4, 4, 4, 4, 4, 4, 8, 8, 12, 16, 0, 2, 2, 2, 2, 4, 4, 8};
        x.base = (t[0] | uint64_t{t[1] & 0xFFu} << 32) << 8;
        x.df = t[1] >> 20 & 0x3F, x.nf = t[1] >> 26 & 0xF, x.el = kEl[x.df], x.min_lod = float(t[1] >> 8 & 0xFFF) / 256.0f;
        x.w = (t[2] & 0x3FFF) + 1, x.h = (t[2] >> 14 & 0x3FFF) + 1;
        x.base_lvl = t[3] >> 12 & 0xF, x.last_lvl = t[3] >> 16 & 0xF, x.tile = t[3] >> 20 & 0x1F, x.pow2 = t[3] >> 25 & 1;
        x.type = t[3] >> 28, x.d = (t[4] & 0x1FFF) + 1, x.pitch = (t[4] >> 13 & 0x3FFF) + 1;
        x.barr = t[5] & 0x1FFF, x.larr = t[5] >> 13 & 0x1FFF;
        x.arr = x.type == 12 || x.type == 13, x.cube = x.type == 11;
        x.dims = x.type == 8 || x.type == 12 ? 1u : x.type == 10 ? 3u : 2u;
        x.intf = x.nf == 4 || x.nf == 5;
        if (x.type < 8 || x.type > 13) return fail("sampled image type", t[3]);
        if (x.type == 10 && x.d > 2048u) return fail("3D depth", t[4]);
        if (x.df >= 35 && x.df <= 41) return unmod("block-compressed texture"), false;
        if (!x.el || !fmt_io) return unmod("texture data format"), false;
        if (x.last_lvl < x.base_lvl) return fail("LAST_LEVEL below BASE_LEVEL", t[3]);
        if (x.last_lvl && !tex_addr) return fail("sampled mip chain", t[3]);
        if (!tex_addr && x.tile != 8 && x.tile != 9) return fail("sampled tile mode", t[3]);
        return true;
    }
    static uint32_t lvl_n(uint32_t n, uint32_t l) { return n >> l ? n >> l : 1u; }
    // The raw components of a texel (float bits or integers) after DST_SEL; false: outside memory
    bool tex_texel(const uint32_t* t, const TexDesc& x, uint32_t lvl, uint32_t i, uint32_t j, uint32_t k, uint32_t out[4]) {
        uint64_t ad = 0;
        if (tex_addr) {
            uint64_t off = 0;
            if (!tex_addr(t, x.el, lvl, i, j, k, off)) return fail("texel address", t[3]);
            ad = x.base + off;
        } else {
            const uint32_t rows = x.dims == 1 ? 1u : x.h;
            ad = x.base + ((uint64_t{k} * rows + j) * x.pitch + i) * x.el;
        }
        if (ad < mc_base || ad - mc_base + x.el > memp->size()) return fail("sampled texel out of memory", uint32_t(ad));
        uint32_t cc[4] = {0, 0, 0, 0};
        if (!fmt_io(x.df, x.nf, false, &(*memp)[ad - mc_base], cc)) return unmod("texture data format"), false;
        const uint32_t onev = x.intf ? 1u : 0x3F800000u;
        for (uint32_t c = 0; c < 4; ++c) {
            const uint32_t sel = (t[3] >> (3 * c)) & 7;
            out[c] = sel >= 4 ? cc[sel - 4] : sel == 1 ? onev : 0u;
        }
        return true;
    }
    // Border colour of the S# (BORDER_COLOR_TYPE: transparent black, opaque black, opaque white, the table entry)
    bool border(const uint32_t* sm, uint32_t out[4], bool intf) {
        const uint32_t ty = sm[3] >> 30, ptr = sm[3] & 0xFFF;
        const uint32_t one = intf ? 1u : 0x3F800000u;
        if (ty < 3) {
            out[0] = out[1] = out[2] = ty == 2 ? one : 0u, out[3] = ty ? one : 0u;
            return true;
        }
        if (!bc_base) return unmod("border colour table"), true;
        for (uint32_t c = 0; c < 4; ++c) out[c] = rd32(bc_base + ptr * 16u + c * 4u);
        return true;
    }
    // Texel index of a tap for a CLAMP mode; -1: the border colour
    static int32_t wrap_i(int32_t i, int32_t n, uint32_t md) {
        switch (md) {
            case 0: { const int32_t r = i % n; return r < 0 ? r + n : r; }
            case 1: { // mirrored repeat
                int32_t r = i % (2 * n);
                if (r < 0) r += 2 * n;
                return r < n ? r : 2 * n - 1 - r;
            }
            case 2: case 3: return i < 0 ? 0 : i >= n ? n - 1 : i;
            default: return i < 0 || i >= n ? -1 : i;
        }
    }
    // Coordinate in texels before the taps: mirrored once (3, 5, 7), clamped to [0, n] for the half-border modes
    static float wrap_c(float u, float n, uint32_t md) {
        if (md == 3 || md == 5 || md == 7) u = std::fabs(u);
        if (md == 4 || md == 5) u = u < 0.0f ? 0.0f : u > n ? n : u;
        return u;
    }
    struct TapCtx {
        const uint32_t* t;
        const uint32_t* sm;
        const TexDesc* x;
        uint32_t wrap[3], cmpf;
        float ref;
        bool cmp;
    };
    static bool compare_f(uint32_t f_, float ref, float d) {
        switch (f_) {
            case 0: return false;
            case 1: return ref < d;
            case 2: return ref == d;
            case 3: return ref <= d;
            case 4: return ref > d;
            case 5: return ref != d;
            case 6: return ref >= d;
            default: return true;
        }
    }
    // One tap of a level: texel (i, j, k) after the wrap modes, the border colour outside; compares give 0 or 1 in r
    bool tap(const TapCtx& c, uint32_t lvl, int32_t i, int32_t j, int32_t k, uint32_t slice, uint32_t out[4]) {
        const TexDesc& x = *c.x;
        const int32_t n[3] = {int32_t(lvl_n(x.w, lvl)), int32_t(x.dims > 1 ? lvl_n(x.h, lvl) : 1u), int32_t(lvl_n(x.d, lvl))};
        int32_t ix[3] = {i, j, k};
        bool bord = false;
        for (uint32_t a = 0; a < x.dims; ++a) {
            ix[a] = x.cube ? (ix[a] < 0 ? 0 : ix[a] >= n[a] ? n[a] - 1 : ix[a]) : wrap_i(ix[a], n[a], c.wrap[a]);
            bord |= ix[a] < 0;
        }
        if (bord) {
            if (!border(c.sm, out, x.intf)) return false;
        } else if (!tex_texel(c.t, x, lvl, uint32_t(ix[0]), x.dims > 1 ? uint32_t(ix[1]) : 0u, x.dims == 3 ? uint32_t(ix[2]) : slice, out)) {
            return false;
        }
        if (c.cmp) out[0] = out[1] = out[2] = out[3] = compare_f(c.cmpf, c.ref, f(out[0])) ? 0x3F800000u : 0u;
        return true;
    }
    // A level, point or (bi/tri)linear in the coordinate's dimensions; u in texels of that level
    bool filt(const TapCtx& c, uint32_t lvl, const float* uc, const int32_t* off, bool lin, uint32_t slice, float out[4], uint32_t raw[4]) {
        const TexDesc& x = *c.x;
        const float n[3] = {float(lvl_n(x.w, lvl)), float(x.dims > 1 ? lvl_n(x.h, lvl) : 1u), float(lvl_n(x.d, lvl))};
        float uu[3] = {0, 0, 0};
        for (uint32_t a = 0; a < x.dims; ++a) uu[a] = x.cube ? uc[a] : wrap_c(uc[a], n[a], c.wrap[a]);
        if (!lin) {
            int32_t i[3] = {0, 0, 0};
            for (uint32_t a = 0; a < x.dims; ++a) i[a] = int32_t(std::floor(uu[a])) + off[a];
            uint32_t r[4];
            if (!tap(c, lvl, i[0], i[1], i[2], slice, r)) return false;
            for (int k = 0; k < 4; ++k) out[k] = f(r[k]), raw[k] = r[k];
            return true;
        }
        int32_t i0[3] = {0, 0, 0};
        float fr[3] = {0, 0, 0};
        for (uint32_t a = 0; a < x.dims; ++a) {
            const float v = uu[a] - 0.5f, fl = std::floor(v);
            i0[a] = int32_t(fl) + off[a], fr[a] = v - fl;
        }
        if (x.cube)
            for (uint32_t a = 0; a < 2; ++a)
                if (i0[a] < 0 || i0[a] + 1 >= int32_t(n[a])) {
                    if (!(c.sm[0] >> 28 & 1)) return unmod("filtering across cube faces"), false;
                }
        for (int k = 0; k < 4; ++k) out[k] = 0.0f;
        const uint32_t taps = 1u << x.dims;
        for (uint32_t q = 0; q < taps; ++q) {
            float wgt = 1.0f;
            int32_t i[3] = {0, 0, 0};
            for (uint32_t a = 0; a < x.dims; ++a) {
                const bool hi = q >> a & 1;
                i[a] = i0[a] + (hi ? 1 : 0), wgt *= hi ? fr[a] : 1.0f - fr[a];
            }
            uint32_t r[4];
            if (!tap(c, lvl, i[0], i[1], i[2], slice, r)) return false;
            for (int k = 0; k < 4; ++k) out[k] += wgt * f(r[k]);
        }
        for (int k = 0; k < 4; ++k) raw[k] = u(out[k]);
        return true;
    }
    bool sample_op(const Mimg& mi, uint32_t vd) {
        const uint32_t* t = mi.t;
        if (!exec) return true;
        TexDesc x;
        if (!tex_desc(t, x)) return unmodelled.empty() ? false : true;
        if (x.arr != mi.da && !(x.cube && mi.da)) return fail("sampled image DA", t[3]);
        const uint32_t nlv = x.last_lvl - x.base_lvl + 1;
        auto put = [&](int l, const uint32_t r[4]) {
            for (uint32_t i = 0, k = 0; i < 4; ++i)
                if (mi.dmask >> i & 1) V(vd + k++, l) = r[i];
        };
        if (mi.op == 0x0E) { // get_resinfo: width, height (1D arrays: layers), depth or layers, levels
            for (int l = 0; l < kLanes; ++l) {
                if (!on(l)) continue;
                const uint32_t lod = mi.addr[0][l], lay = x.larr - x.barr + 1, lv = x.base_lvl + lod;
                if (lod >= nlv) {
                    unmod("resinfo past the last level");
                    continue;
                }
                const uint32_t r[4] = {lvl_n(x.w, lv), x.dims == 1 ? (x.arr ? lay : 0) : lvl_n(x.h, lv),
                                       x.type == 10 ? lvl_n(x.d, lv) : x.arr && x.dims == 2 ? lay : x.cube ? lay : 0, nlv};
                put(l, r);
            }
            return true;
        }
        if (mi.op == 0x00 || mi.op == 0x01) { // image_load(_mip): texel (x, y, slice) of a level, 0 outside
            const uint32_t nc = x.dims + (x.arr || x.cube ? 1u : 0u);
            for (int l = 0; l < kLanes; ++l) {
                if (!on(l)) continue;
                const uint32_t lod = mi.op == 0x01 ? mi.addr[nc][l] : 0u, lv = x.base_lvl + lod;
                uint32_t r[4] = {0, 0, 0, 0};
                const uint32_t i = mi.addr[0][l], j = x.dims > 1 ? mi.addr[1][l] : 0u;
                const uint32_t z = x.dims == 3 ? mi.addr[2][l] : (x.arr || x.cube) ? mi.addr[x.dims][l] + x.barr : x.barr;
                const bool in = lod < nlv && i < lvl_n(x.w, lv) && (x.dims < 2 || j < lvl_n(x.h, lv)) &&
                                (x.dims == 3 ? z < lvl_n(x.d, lv) : z <= x.larr);
                if (in && !tex_texel(t, x, lv, i, j, z, r)) return unmodelled.empty() ? false : true;
                put(l, r);
            }
            return true;
        }
        const uint32_t* sm = mi.smp;
        const uint32_t mag_f = sm[2] >> 20 & 3, min_f = sm[2] >> 22 & 3, mip_f = sm[2] >> 26 & 3;
        if (mag_f > 1 || min_f > 1 || ((sm[0] >> 9 & 7) && !(sm[2] >> 31 && x.last_lvl == 0))) return unmod("anisotropic filtering");
        const bool unrm = mi.unrm || (sm[0] >> 15 & 1);
        const bool gather = mi.op >= 0x40;
        const uint32_t v = mi.op & 7, o = mi.op & 0x10, c = mi.op & 8;
        if (gather && (v == 2 || v == 3)) return fail("gather4 op", mi.op);
        // address dword positions
        const uint32_t nd = x.dims == 3 ? 3u : x.dims, ncoord = (x.cube ? 3u : x.dims) + (x.arr ? 1u : 0u);
        uint32_t a = 0;
        const uint32_t a_off = o ? a++ : ~0u;
        const uint32_t a_bias = v == 5 || v == 6 ? a++ : ~0u;
        const uint32_t a_cmp = c ? a++ : ~0u;
        const uint32_t a_der = v == 2 || v == 3 ? a : ~0u;
        if (v == 2 || v == 3) a += 2u * nd;
        const uint32_t a_crd = a;
        a += ncoord;
        const uint32_t a_lod = v == 1 || v == 3 || v == 4 || v == 6 ? a++ : ~0u; // CL or L
        if (a > 16) return fail("MIMG address", mi.op);
        const uint32_t size0[3] = {lvl_n(x.w, x.base_lvl), x.dims > 1 ? lvl_n(x.h, x.base_lvl) : 1u, x.dims == 3 ? lvl_n(x.d, x.base_lvl) : 1u};
        // normalized coordinates of the face or texture per lane, the slice
        float crd[kLanes][3] = {};
        uint32_t slice[kLanes] = {};
        for (int l = 0; l < kLanes; ++l) {
            if (x.cube) {
                const float zf = f(mi.addr[a_crd + 2][l]);
                const float lay = std::floor(zf / 8.0f);
                const float face = zf - 8.0f * lay;
                crd[l][0] = f(mi.addr[a_crd][l]) - 1.0f, crd[l][1] = f(mi.addr[a_crd + 1][l]) - 1.0f;
                const float fc = face < 0.0f ? 0.0f : face > 5.0f ? 5.0f : std::floor(face);
                uint32_t z = x.barr + uint32_t(lay > 0.0f ? lay : 0.0f) * 6u + uint32_t(fc);
                slice[l] = z > x.larr ? x.larr - (5u - uint32_t(fc)) : z;
                continue;
            }
            for (uint32_t k = 0; k < x.dims; ++k) crd[l][k] = f(mi.addr[a_crd + k][l]);
            slice[l] = x.barr;
            if (x.arr) { // GFX6-8 truncate the layer (the compiler rounds it)
                const float r = std::trunc(f(mi.addr[a_crd + x.dims][l]));
                const float mx = float(x.larr - x.barr);
                slice[l] += static_cast<uint32_t>(!(r > 0.0f) ? 0.0f : r > mx ? mx : r);
            }
        }
        const float bias_s = float(static_cast<int32_t>(sm[2] << 18) >> 18) / 256.0f;
        const float min_lod = float(sm[1] & 0xFFF) / 256.0f, max_lod = float(sm[1] >> 12 & 0xFFF) / 256.0f;
        TapCtx tc{t, sm, &x, {sm[0] & 7, sm[0] >> 3 & 7, sm[0] >> 6 & 7}, sm[0] >> 12 & 7, 0.0f, c != 0};
        for (int l = 0; l < kLanes; ++l) {
            if (!on(l)) continue;
            int32_t off[3] = {0, 0, 0};
            if (o)
                for (uint32_t k = 0; k < 3; ++k) off[k] = static_cast<int32_t>(mi.addr[a_off][l] >> (8 * k) << 26) >> 26;
            // LOD
            float lam = 0.0f;
            bool have = true;
            if (v == 4) lam = f(mi.addr[a_lod][l]);
            else if (v == 7) lam = 0.0f;
            else if (unrm) lam = 0.0f, have = false;
            else {
                float dx[3] = {0, 0, 0}, dy[3] = {0, 0, 0};
                if (a_der != ~0u) {
                    for (uint32_t k = 0; k < nd; ++k)
                        dx[k] = f(mi.addr[a_der + k][l]) * float(size0[k]), dy[k] = f(mi.addr[a_der + nd + k][l]) * float(size0[k]);
                } else {
                    const int q = l & ~3;
                    for (uint32_t k = 0; k < nd; ++k)
                        dx[k] = (crd[q + 1][k] - crd[q][k]) * float(size0[k]), dy[k] = (crd[q + 2][k] - crd[q][k]) * float(size0[k]);
                }
                float sx = 0.0f, sy = 0.0f;
                for (uint32_t k = 0; k < nd; ++k) sx += dx[k] * dx[k], sy += dy[k] * dy[k];
                lam = 0.5f * std::log2(sx > sy ? sx : sy);
            }
            if (a_bias != ~0u) lam += f(mi.addr[a_bias][l]);
            if (have) lam += bias_s;
            // minification before the clamps
            const float cthr = mag_f == 1 && min_f == 0 && mip_f != 0 ? 0.5f : 0.0f;
            const bool minify = have && lam > cthr;
            float lc = lam;
            if ((v == 1 || v == 3 || v == 6) && a_lod != ~0u) { const float cl = f(mi.addr[a_lod][l]); lc = lc > cl ? lc : cl; }
            lc = lc < min_lod ? min_lod : lc > max_lod ? max_lod : lc;
            lc = lc < x.min_lod ? x.min_lod : lc;
            uint32_t l0 = x.base_lvl, l1 = l0;
            float fr = 0.0f;
            if (have && mip_f && !gather) {
                const float m = lc < 64.0f ? lc : 64.0f;
                if (mip_f == 1) {
                    const uint32_t dd = m <= 0.5f ? 0u : uint32_t(std::ceil(m + 0.5f)) - 1u;
                    l0 = l1 = x.base_lvl + dd < x.last_lvl ? x.base_lvl + dd : x.last_lvl;
                } else {
                    const float fl = m > 0.0f ? std::floor(m) : 0.0f;
                    const uint32_t dd = uint32_t(fl);
                    if (x.base_lvl + dd >= x.last_lvl) l0 = l1 = x.last_lvl;
                    else l0 = x.base_lvl + dd, l1 = l0 + 1, fr = m > 0.0f ? m - fl : 0.0f;
                }
            } else if (gather && have && mip_f && v != 7) {
                const float m = lc < 64.0f ? lc : 64.0f;
                const uint32_t dd = m <= 0.5f ? 0u : uint32_t(std::ceil(m + 0.5f)) - 1u;
                l0 = l1 = x.base_lvl + dd < x.last_lvl ? x.base_lvl + dd : x.last_lvl;
            }
            const bool lin = !x.intf && (minify ? min_f : mag_f) == 1;
            tc.ref = c ? f(mi.addr[a_cmp][l]) : 0.0f;
            auto texels = [&](uint32_t lvl, float* uo) {
                const float n[3] = {float(lvl_n(x.w, lvl)), float(x.dims > 1 ? lvl_n(x.h, lvl) : 1u), float(lvl_n(x.d, lvl))};
                for (uint32_t k = 0; k < x.dims; ++k) uo[k] = crd[l][k] * (unrm ? 1.0f : n[k]);
            };
            uint32_t res[4];
            if (gather) {
                // texels (i0, j1), (i1, j1), (i1, j0), (i0, j0) of the footprint, the dmask component; GFX6-8 take integer
                // texels' footprint half a texel up and right (ACO tg4_integer_workarounds)
                if (__builtin_popcount(mi.dmask) != 1) return fail("gather4 dmask", mi.dmask);
                if (x.dims != 2) return fail("gather4 type", t[3]);
                const uint32_t comp = static_cast<uint32_t>(__builtin_ctz(mi.dmask));
                float uo[3];
                texels(l0, uo);
                const float half = x.intf ? 0.0f : 0.5f;
                int32_t i0[2];
                const float gn[2] = {float(lvl_n(x.w, l0)), float(lvl_n(x.h, l0))};
                for (uint32_t k = 0; k < 2; ++k)
                    i0[k] = static_cast<int32_t>(std::floor((x.cube ? uo[k] : wrap_c(uo[k], gn[k], tc.wrap[k])) - half)) + off[k];
                static const int32_t kD[4][2] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}};
                for (uint32_t q = 0; q < 4; ++q) {
                    uint32_t tx[4];
                    if (!tap(tc, l0, i0[0] + kD[q][0], i0[1] + kD[q][1], 0, slice[l], tx)) return unmodelled.empty() ? false : true;
                    res[q] = tx[c ? 0 : comp];
                }
                for (uint32_t q = 0; q < 4; ++q) V(vd + q, l) = res[q];
                continue;
            }
            float uo[3], r0[4], r1[4];
            uint32_t raw[4];
            texels(l0, uo);
            if (!filt(tc, l0, uo, off, lin, slice[l], r0, raw)) return unmodelled.empty() ? false : true;
            if (l1 != l0 && fr > 0.0f && !x.intf) {
                uint32_t raw1[4];
                texels(l1, uo);
                if (!filt(tc, l1, uo, off, lin, slice[l], r1, raw1)) return unmodelled.empty() ? false : true;
                for (int k = 0; k < 4; ++k) raw[k] = u(r0[k] + (r1[k] - r0[k]) * fr);
            }
            put(l, raw);
        }
        return true;
    }

    static uint32_t ftz(uint32_t b) { return (b & 0x7F800000u) ? b : (b & 0x80000000u); }
    static float fmin_nn(float a, float b) { return std::isnan(a) ? b : std::isnan(b) ? a : (a < b ? a : b); }
    static float fmax_nn(float a, float b) { return std::isnan(a) ? b : std::isnan(b) ? a : (a > b ? a : b); }
    static uint32_t cvt_i32(float x) {
        if (std::isnan(x)) return 0;
        if (x >= 2147483647.0f) return 0x7FFFFFFF;
        if (x <= -2147483648.0f) return 0x80000000u;
        return static_cast<uint32_t>(static_cast<int32_t>(x));
    }
    static uint32_t cvt_u32(float x) {
        if (std::isnan(x) || x <= 0.0f) return 0;
        if (x >= 4294967295.0f) return 0xFFFFFFFFu;
        return static_cast<uint32_t>(x);
    }

    // binary16 of x rounded toward zero (denormal results flushed)
    static uint32_t f16_rtz(float x) {
        const uint32_t b = u(x), sg = b >> 16 & 0x8000u;
        const int32_t e = static_cast<int32_t>(b >> 23 & 0xFF) - 127 + 15;
        if ((b & 0x7FFFFFFFu) > 0x7F800000u) return sg | 0x7E00u;
        if ((b >> 23 & 0xFF) == 0xFF) return sg | 0x7C00u;
        if (e >= 31) return sg | 0x7BFFu; // RTZ saturates to the largest finite
        if (e <= 0) return sg;
        return sg | static_cast<uint32_t>(e) << 10 | (b >> 13 & 0x3FFu);
    }
    // Doubles (GFX8 opcodes): register pairs, f64 denormals kept (FLOAT_MODE 0xC0), clamp to [0, 1] with NaN and -0 as +0
    static bool f64_op(uint32_t op3) {
        switch (op3) {
            case 0x61: case 0x62: case 0x66: case 0x6D: case 0x143: case 0x144: case 0x14F: case 0x150: case 0x155:
            case 0x156: case 0x157: case 0x158: case 0x159: case 0x15A: case 0x1CC: case 0x280: case 0x281: case 0x282:
            case 0x283: return true;
            default: return false;
        }
    }
    static double d(uint64_t b) { double x; std::memcpy(&x, &b, 8); return x; }
    static uint64_t db(double x) { uint64_t b; std::memcpy(&b, &x, 8); return b; }
    bool valu64(uint32_t op3, uint32_t dst, const uint32_t* sc, uint8_t abs, uint8_t neg, bool clamp, bool e64) {
        const bool src64[3] = {op3 != 0x144 && op3 != 0x150 && op3 != 0x156, op3 < 0x100 || op3 >= 0x1CC, op3 == 0x1CC};
        const bool res64 = op3 == 0x144 || op3 == 0x150 || op3 == 0x156 || (op3 >= 0x157 && op3 <= 0x15A) || op3 >= 0x1CC;
        const int nsrc = op3 == 0x1CC ? 3 : (op3 < 0x100 || op3 >= 0x280) ? 2 : 1;
        for (int i = 0; i < nsrc; ++i)
            if (src64[i] && !(sc[i] >= 256 || sc[i] == 128 || (sc[i] < 104 && !(sc[i] & 1)))) return fail("f64 operand", sc[i]);
        uint64_t mask = 0;
        for (int l = 0; l < kLanes; ++l) {
            if (!on(l)) continue;
            uint64_t a[3] = {};
            for (int i = 0; i < nsrc; ++i) {
                a[i] = src(sc[i], l, 0);
                if (src64[i]) {
                    if (sc[i] != 128) a[i] |= static_cast<uint64_t>(src(sc[i] + 1, l, 0)) << 32; // inline 0: 0.0
                    if (abs >> i & 1) a[i] &= ~(1ull << 63);
                    if (neg >> i & 1) a[i] ^= 1ull << 63;
                }
            }
            const double x = d(a[0]), y = d(a[1]), z = d(a[2]);
            double r = 0;
            uint32_t r32 = 0;
            auto sat_i = [](double v, double lo, double hi) { return std::isnan(v) ? 0.0 : v < lo ? lo : v > hi ? hi : std::trunc(v); };
            switch (op3) {
                case 0x61: if (x < y) mask |= 1ull << l; continue;
                case 0x62: if (x == y) mask |= 1ull << l; continue;
                case 0x66: if (x >= y) mask |= 1ull << l; continue;
                case 0x6D: if (!(x == y)) mask |= 1ull << l; continue;
                case 0x143: r32 = static_cast<uint32_t>(static_cast<int32_t>(sat_i(x, -2147483648.0, 2147483647.0))); break;
                case 0x155: r32 = static_cast<uint32_t>(sat_i(x, 0.0, 4294967295.0)); break;
                case 0x14F: r32 = ftz(u(static_cast<float>(x))); break;
                case 0x144: r = static_cast<int32_t>(a[0]); break;
                case 0x156: r = static_cast<double>(static_cast<uint32_t>(a[0])); break;
                case 0x150: r = f(ftz(static_cast<uint32_t>(a[0]))); break;
                case 0x157: r = std::trunc(x); break;
                case 0x158: r = std::ceil(x); break;
                case 0x159: r = std::nearbyint(x); break;
                case 0x15A: r = std::floor(x); break;
                case 0x1CC: r = std::fma(x, y, z); break;
                case 0x280: r = x + y; break;
                case 0x281: r = x * y; break;
                case 0x282: r = std::fmin(x, y); break;
                case 0x283: r = std::fmax(x, y); break;
            }
            if (!res64) {
                V(dst, l) = r32;
                continue;
            }
            if (clamp) r = std::isnan(r) ? 0.0 : r <= 0.0 ? 0.0 : r > 1.0 ? 1.0 : r; // -0 too gives +0 (Kabini)
            const uint64_t rb = db(r);
            V(dst, l) = static_cast<uint32_t>(rb), V(dst + 1, l) = static_cast<uint32_t>(rb >> 32);
        }
        if (op3 < 0x100) wsreg64(e64 ? dst : 106, mask);
        return true;
    }
    // op3: VOP3 opcode space of GFX8; returns false for unknown ops
    bool valu(uint32_t op3, uint32_t dst, const uint32_t* sc, uint32_t lit, uint32_t k, uint8_t abs, uint8_t neg,
              bool clamp, bool e64) {
        if (f64_op(op3)) return valu64(op3, dst, sc, abs, neg, clamp, e64);
        const bool cmp = op3 < 0x100;
        uint64_t mask = 0;
        uint64_t carry = 0;
        for (int l = 0; l < kLanes; ++l) {
            if (!on(l)) continue;
            uint32_t a[3];
            for (int i = 0; i < 3; ++i) {
                a[i] = src(sc[i], l, lit);
                if (abs >> i & 1) a[i] &= 0x7FFFFFFFu;
                if (neg >> i & 1) a[i] ^= 0x80000000u;
            }
            // MODE.FP_DENORM of our RSRC1 FLOAT_MODE 0xC0: f32 denormals flushed on input and output
            const float x = f(ftz(a[0])), y = f(ftz(a[1])), z = f(ftz(a[2]));
            const int32_t ia = static_cast<int32_t>(a[0]), ib = static_cast<int32_t>(a[1]);
            uint32_t r = 0;
            bool fl = false;
            float rf = 0;
            if (cmp) {
                bool c = false;
                switch (op3) {
                    case 0x41: c = x < y; break;
                    case 0x42: c = x == y; break;
                    case 0x43: c = x <= y; break;
                    case 0x44: c = x > y; break;
                    case 0x4D: c = !(x == y); break;
                    case 0x46: c = x >= y; break;
                    case 0xC1: c = ia < ib; break;
                    case 0xC2: c = ia == ib; break;
                    case 0xC3: c = ia <= ib; break;
                    case 0xC4: c = ia > ib; break;
                    case 0xC5: c = ia != ib; break;
                    case 0xC6: c = ia >= ib; break;
                    case 0xC9: c = a[0] < a[1]; break;
                    case 0xCA: c = a[0] == a[1]; break;
                    case 0xCB: c = a[0] <= a[1]; break;
                    case 0xCC: c = a[0] > a[1]; break;
                    case 0xCD: c = a[0] != a[1]; break;
                    case 0xCE: c = a[0] >= a[1]; break;
                    default: return false;
                }
                if (c) mask |= 1ull << l;
                continue;
            }
            switch (op3) {
                case 0x100: {
                    const uint64_t cm = e64 ? sreg64(sc[2]) : vcc;
                    r = (cm >> l & 1) ? a[1] : a[0];
                    break;
                }
                case 0x101: rf = x + y, fl = true; break;
                case 0x102: rf = x - y, fl = true; break;
                case 0x103: rf = y - x, fl = true; break;
                case 0x105: rf = x * y, fl = true; break;
                case 0x10A: rf = fmin_nn(x, y), fl = true; break;
                case 0x10B: rf = fmax_nn(x, y), fl = true; break;
                case 0x10C: r = static_cast<uint32_t>(ia < ib ? ia : ib); break;
                case 0x10D: r = static_cast<uint32_t>(ia > ib ? ia : ib); break;
                case 0x10E: r = a[0] < a[1] ? a[0] : a[1]; break;
                case 0x10F: r = a[0] > a[1] ? a[0] : a[1]; break;
                case 0x110: r = a[1] >> (a[0] & 31); break;
                case 0x111: r = static_cast<uint32_t>(ib >> (a[0] & 31)); break;
                case 0x112: r = a[1] << (a[0] & 31); break;
                case 0x113: r = a[0] & a[1]; break;
                case 0x114: r = a[0] | a[1]; break;
                case 0x115: r = a[0] ^ a[1]; break;
                case 0x117: rf = x * f(k) + y, fl = true; break;
                case 0x118: rf = x * y + f(k), fl = true; break;
                case 0x119: {
                    const uint64_t t = static_cast<uint64_t>(a[0]) + a[1];
                    r = static_cast<uint32_t>(t);
                    if (t >> 32) carry |= 1ull << l;
                    break;
                }
                case 0x11A: r = a[0] - a[1]; if (a[1] > a[0]) carry |= 1ull << l; break;
                case 0x11B: r = a[1] - a[0]; if (a[0] > a[1]) carry |= 1ull << l; break;
                case 0x141: r = a[0]; break;
                case 0x145: rf = static_cast<float>(ia), fl = true; break;
                case 0x146: rf = static_cast<float>(a[0]), fl = true; break;
                case 0x147: r = cvt_u32(x); break;
                case 0x148: r = cvt_i32(x); break;
                case 0x15B: rf = std::fmin(x - std::floor(x), f(0x3F7FFFFFu)), fl = true; break;
                case 0x15C: rf = std::trunc(x), fl = true; break;
                case 0x15D: rf = std::ceil(x), fl = true; break;
                case 0x15E: rf = std::nearbyint(x), fl = true; break;
                case 0x15F: rf = std::floor(x), fl = true; break;
                case 0x160: rf = std::exp2(x), fl = true; break;
                case 0x161: rf = std::log2(x), fl = true; break;
                case 0x162: rf = 1.0f / x, fl = true; break;
                case 0x164: rf = 1.0f / std::sqrt(x), fl = true; break;
                case 0x167: rf = std::sqrt(x), fl = true; break;
                case 0x169: rf = std::sin(x * 6.2831853071795864f), fl = true; break;
                case 0x16A: rf = std::cos(x * 6.2831853071795864f), fl = true; break;
                case 0x16B: r = ~a[0]; break;
                case 0x1C1: rf = x * y + z, fl = true; break;
                case 0x1C4: case 0x1C5: case 0x1C6: case 0x1C7: { // v_cubeid / sc / tc / ma (nir cube_amd)
                    float c[4];
                    cube(x, y, z, c);
                    rf = c[op3 == 0x1C4 ? 3 : op3 == 0x1C5 ? 1 : op3 == 0x1C6 ? 0 : 2], fl = true;
                    break;
                }
                case 0x1C8: {
                    const uint32_t off = a[1] & 31, w = a[2] & 31;
                    r = w ? (a[0] >> off) & (w == 32 ? ~0u : ((1u << w) - 1)) : 0;
                    break;
                }
                case 0x294: case 0x295: { // v_cvt_pknorm_i16_f32, _u16_f32: round to nearest
                    auto nm = [&](float v) {
                        if (op3 == 0x295) return static_cast<uint32_t>(std::lrint((std::isnan(v) ? 0.0f : std::fmin(std::fmax(v, 0.0f), 1.0f)) * 65535.0f));
                        return static_cast<uint32_t>(std::lrint((std::isnan(v) ? 0.0f : std::fmin(std::fmax(v, -1.0f), 1.0f)) * 32767.0f)) & 0xFFFFu;
                    };
                    r = nm(x) | nm(y) << 16;
                    break;
                }
                case 0x296: r = f16_rtz(x) | f16_rtz(y) << 16; break; // v_cvt_pkrtz_f16_f32
                case 0x297: r = std::min(a[0], 0xFFFFu) | std::min(a[1], 0xFFFFu) << 16; break;
                case 0x298: {
                    auto c16 = [](int32_t v) { return static_cast<uint32_t>(std::min(std::max(v, -32768), 32767)) & 0xFFFFu; };
                    r = c16(static_cast<int32_t>(a[0])) | c16(static_cast<int32_t>(a[1])) << 16;
                    break;
                }
                case 0x285: r = a[0] * a[1]; break;
                case 0x28C: r = static_cast<uint32_t>(__builtin_popcount(a[0] & ((1ull << (l < 32 ? l : 32)) - 1u))) + a[1]; break;
                case 0x28D: r = static_cast<uint32_t>(__builtin_popcount(a[0] & ((1ull << (l > 32 ? l - 32 : 0)) - 1u))) + a[1]; break;
                case 0x286: r = static_cast<uint32_t>((static_cast<uint64_t>(a[0]) * a[1]) >> 32); break;
                default: return false;
            }
            if (fl) {
                if (clamp) rf = std::isnan(rf) ? 0.0f : rf < 0.0f ? 0.0f : rf > 1.0f ? 1.0f : rf;
                r = ftz(u(rf));
            }
            V(dst, l) = r;
        }
        if (cmp) wsreg64(e64 ? dst : 106, mask);
        if (op3 >= 0x119 && op3 <= 0x11B) vcc = carry;
        return true;
    }

    // Face coordinates of a direction: tc, sc, 2 * major axis, face id; later faces win ties
    static void cube(float x, float y, float z, float* o) {
        const float ax = std::fabs(x), ay = std::fabs(y), az = std::fabs(z);
        const bool mx = ax >= ay && ax >= az, my = ay >= ax && ay >= az, mz = az >= ax && az >= ay;
        o[0] = o[1] = o[2] = o[3] = 0.0f;
        if (mx) o[2] = 2 * x, o[0] = -y, o[1] = x >= 0 ? -z : z, o[3] = x >= 0 ? 0.0f : 1.0f;
        if (my) o[2] = 2 * y, o[0] = y >= 0 ? z : -z, o[1] = x, o[3] = y >= 0 ? 2.0f : 3.0f;
        if (mz) o[2] = 2 * z, o[0] = -y, o[1] = z >= 0 ? x : -x, o[3] = z >= 0 ? 4.0f : 5.0f;
    }

    // Buffer address of a lane (swizzled scratch included)
    uint64_t buf_addr(const uint32_t* d, uint32_t soff, uint32_t off, uint32_t vidx, uint32_t voff, int lane, bool idxen,
                      bool offen, bool& oob) {
        const uint64_t base = d[0] | static_cast<uint64_t>(d[1] & 0xFFFF) << 32;
        const uint32_t stride = (d[1] >> 16) & 0x3FFF, num = d[2];
        const bool swz = d[1] >> 31, tid = (d[3] >> 23) & 1;
        const uint32_t esize = 2u << ((d[3] >> 19) & 3), istride = 8u << ((d[3] >> 21) & 3);
        uint32_t index = idxen ? vidx : 0;
        if (tid) index += static_cast<uint32_t>(lane);
        const uint32_t offset = off + (offen ? voff : 0);
        oob = false;
        if (!swz) {
            if (stride == 0 ? offset >= num : index >= num) oob = true;
            return base + soff + static_cast<uint64_t>(index) * stride + offset;
        }
        const uint32_t imsb = index / istride, ilsb = index % istride, omsb = offset / esize, olsb = offset % esize;
        return base + soff + (static_cast<uint64_t>(imsb) * stride + omsb * esize) * istride + ilsb * esize + olsb;
    }

    bool run(uint64_t max_steps = 50000000) {
        pc = 0, done = false;
        return cont(max_steps);
    }
    // Runs to s_endpgm (done) or the next s_barrier (at_barrier)
    bool cont(uint64_t max_steps = 50000000) {
        at_barrier = false;
        while (pc < code.size()) {
            if (++steps > max_steps) return fail("step limit");
            const uint32_t w = code[pc];
            const uint32_t w1 = pc + 1 < code.size() ? code[pc + 1] : 0;
            if ((w >> 23) == 0x17D) { // SOP1
                const uint32_t op = (w >> 8) & 0xFF, d = (w >> 16) & 0x7F, s0 = w & 0xFF;
                const uint32_t lit = w1;
                size_t len = s0 == 255 ? 2 : 1;
                switch (op) {
                    case 0x00: movs += s0 < 104; wsreg(d, sval(s0, lit)); break;
                    case 0x01: wsreg64(d, s0 == 255 ? lit : sreg64(s0)); break;
                    case 0x07: { // s_wqm_b64
                        const uint64_t x = sreg64(s0);
                        uint64_t r = 0;
                        for (int q = 0; q < 16; ++q)
                            if ((x >> (4 * q)) & 0xF) r |= 0xFull << (4 * q);
                        wsreg64(d, r), scc = r != 0;
                        break;
                    }
                    case 0x1C: wsreg64(d, (pc + 1) * 4); break;
                    case 0x1D: pc = static_cast<size_t>(sreg64(s0) / 4); continue;
                    default: return fail("sop1", w);
                }
                pc += len;
                continue;
            }
            if ((w >> 23) == 0x17F) { // SOPP
                const uint32_t op = (w >> 16) & 0x7F;
                const int16_t rel = static_cast<int16_t>(w & 0xFFFF);
                switch (op) {
                    case 0: case 12: break;
                    case 1: done = true; return true;
                    case 2: pc = pc + 1 + rel; continue;
                    case 10: ++pc, at_barrier = true; return true;
                    case 8: if (exec == 0) { pc = pc + 1 + rel; continue; } break;
                    case 9: if (exec != 0) { pc = pc + 1 + rel; continue; } break;
                    case 16: // s_sendmsg; with EXEC 0 it may lock up the SQ (LLVM hasUnwantedEffectsWhenEXECEmpty)
                        if (exec == 0) return fail("s_sendmsg with EXEC 0", w);
                        msgs.push_back({w & 0xFFFFu, m0, exec});
                        break;
                    default: return fail("sopp", w);
                }
                ++pc;
                continue;
            }
            if ((w >> 30) == 2 && (w >> 28) != 0xB) { // SOP2
                const uint32_t op = (w >> 23) & 0x7F, d = (w >> 16) & 0x7F, s0 = w & 0xFF, s1 = (w >> 8) & 0xFF;
                const uint32_t lit = w1;
                const size_t len = (s0 == 255 || s1 == 255) ? 2 : 1;
                switch (op) {
                    case 0x00: { const uint64_t t = static_cast<uint64_t>(sval(s0, lit)) + sval(s1, lit); wsreg(d, static_cast<uint32_t>(t)); scc = t >> 32; break; }
                    case 0x04: { const uint64_t t = static_cast<uint64_t>(sval(s0, lit)) + sval(s1, lit) + scc; wsreg(d, static_cast<uint32_t>(t)); scc = t >> 32; break; }
                    case 0x0D: { const uint64_t r = sreg64(s0) & sreg64(s1); wsreg64(d, r); scc = r != 0; break; }
                    case 0x0F: { const uint64_t r = sreg64(s0) | sreg64(s1); wsreg64(d, r); scc = r != 0; break; }
                    case 0x11: { const uint64_t r = sreg64(s0) ^ sreg64(s1); wsreg64(d, r); scc = r != 0; break; }
                    case 0x13: { const uint64_t r = sreg64(s0) & ~sreg64(s1); wsreg64(d, r); scc = r != 0; break; }
                    case 0x24: wsreg(d, sval(s0, lit) * sval(s1, lit)); break;
                    case 0x1C: { const uint32_t r = sval(s0, lit) << (sval(s1, lit) & 31); wsreg(d, r); scc = r != 0; break; }
                    default: return fail("sop2", w);
                }
                pc += len;
                continue;
            }
            const uint32_t top6 = w >> 26;
            if (top6 == 0x30) { // SMEM
                const uint32_t op = (w >> 18) & 0xFF, sd = (w >> 6) & 0x7F, sb = (w & 0x3F) * 2;
                const bool imm = (w >> 17) & 1;
                const uint32_t off = imm ? w1 : s[w1 & 0x7F];
                uint32_t n = 1;
                bool buf = false;
                switch (op) {
                    case 0: n = 1; break;
                    case 1: n = 2; break;
                    case 2: n = 4; break;
                    case 3: n = 8; break;
                    case 8: n = 1, buf = true; break;
                    case 10: n = 4, buf = true; break;
                    default: return fail("smem", w);
                }
                uint64_t base = s[sb] | static_cast<uint64_t>(s[sb + 1] & (buf ? 0xFFFFu : 0xFFFFFFFFu)) << 32;
                const uint32_t num = s[sb + 2];
                uint32_t t[8];
                for (uint32_t i = 0; i < n; ++i) {
                    const uint32_t o = off + 4 * i;
                    t[i] = (buf && o >= num) ? 0 : rd32(base + o);
                }
                for (uint32_t i = 0; i < n; ++i) s[sd + i] = t[i];
                pc += 2;
                continue;
            }
            if ((w >> 31) == 0 || (w >> 25) == 0x3F || (w >> 25) == 0x3E || top6 == 0x34) { // VALU
                uint32_t op3 = 0, dst = 0, sc[3] = {128, 128, 128}, k = 0;
                uint8_t abs = 0, neg = 0;
                bool clamp = false, e64 = false;
                size_t len = 1;
                uint32_t lit = w1;
                if (top6 == 0x34) {
                    op3 = (w >> 16) & 0x3FF, dst = w & 0xFF, abs = (w >> 8) & 7, clamp = (w >> 15) & 1, e64 = true;
                    sc[0] = w1 & 0x1FF, sc[1] = (w1 >> 9) & 0x1FF, sc[2] = (w1 >> 18) & 0x1FF, neg = (w1 >> 29) & 7;
                    if ((w1 >> 27) & 3) return fail("omod", w);
                    len = 2;
                    for (uint32_t c : sc)
                        if (c == 255) return fail("vop3 literal", w);
                    if (op3 == 0x289) { // v_readlane_b32
                        wsreg(dst, V(sc[0] - 256, static_cast<int>(sval(sc[1], 0) & 63)));
                        pc += 2;
                        continue;
                    }
                    if (op3 == 0x28A) { // v_writelane_b32
                        V(dst, static_cast<int>(sval(sc[1], 0) & 63)) = sval(sc[0], 0);
                        pc += 2;
                        continue;
                    }
                    lit = 0;
                } else if ((w >> 25) == 0x3F) {
                    const uint32_t op = (w >> 9) & 0xFF;
                    dst = (w >> 17) & 0xFF, sc[0] = w & 0x1FF, op3 = 0x140 + op;
                    movs += op == 1 && (sc[0] >= 256 || sc[0] < 104);
                    if (op == 2) { // v_readfirstlane_b32
                        int l = 0;
                        while (l < 63 && !on(l)) ++l;
                        wsreg(dst, src(sc[0], l, lit));
                        pc += sc[0] == 255 ? 2 : 1;
                        continue;
                    }
                } else if ((w >> 25) == 0x3E) {
                    op3 = (w >> 17) & 0xFF, sc[0] = w & 0x1FF, sc[1] = 256 + ((w >> 9) & 0xFF), dst = 106;
                } else {
                    const uint32_t op = (w >> 25) & 0x3F;
                    dst = (w >> 17) & 0xFF, sc[0] = w & 0x1FF, sc[1] = 256 + ((w >> 9) & 0xFF), op3 = 0x100 + op;
                    if (op == 0x17 || op == 0x18) k = w1, len = 2;
                }
                if (!e64 && sc[0] == 255) len = 2;
                if (!valu(op3, dst, sc, lit, k, abs, neg, clamp, e64)) return fail("valu", op3);
                if (trace && op3 >= 0x100) std::printf("  %4zu v%u = %08x (%g) exec %016llx\n", pc, dst, V(dst, trace_lane), f(V(dst, trace_lane)), static_cast<unsigned long long>(exec));
                pc += len;
                continue;
            }
            if (top6 == 0x35) { // VINTRP
                const uint32_t d = (w >> 18) & 0xFF, attr = (w >> 10) & 0x3F, chan = (w >> 8) & 3;
                const uint32_t op = (w >> 16) & 3, vs = w & 0xFF;
                const float* pl = plane[attr][chan];
                for (int l = 0; l < kLanes; ++l) {
                    if (!on(l)) continue;
                    if (!planes) V(d, l) = u(interp[attr][chan][l]);
                    else if (op == 0) V(d, l) = u(pl[1] * f(V(vs, l)) + pl[0]);
                    else if (op == 1) V(d, l) = u(pl[2] * f(V(vs, l)) + f(V(d, l)));
                    else V(d, l) = u(vs == 2 ? pl[0] : vs == 0 ? pl[1] : pl[2]);
                }
                ++pc;
                continue;
            }
            if (top6 == 0x3C) { // MIMG
                Mimg mi{};
                mi.op = (w >> 18) & 0x7F, mi.dmask = (w >> 8) & 0xF, mi.da = (w >> 14) & 1, mi.unrm = (w >> 12) & 1;
                const uint32_t va = w1 & 0xFF, vd = (w1 >> 8) & 0xFF;
                for (uint32_t i = 0; i < 8; ++i) mi.t[i] = s[((w1 >> 16) & 0x1F) * 4 + i];
                for (uint32_t i = 0; i < 4; ++i) mi.smp[i] = s[((w1 >> 21) & 0x1F) * 4 + i];
                for (uint32_t i = 0; i < 16 && va + i < 256; ++i)
                    for (int l = 0; l < kLanes; ++l) mi.addr[i][l] = V(va + i, l);
                if (images && !(sampling && sampled_tsharp && sampled_tsharp(mi.t)) && (mi.op == 0x00 || mi.op == 0x08 || (mi.op >= 0x10 && mi.op <= 0x1A && mi.op != 0x13))) {
                    if (!image_op(mi, vd, (w >> 13) & 1)) return false;
                    pc += 2;
                    continue;
                }
                if (sampling && (mi.op == 0x0E || mi.op == 0x00 || mi.op == 0x01 || (mi.op >= 0x20 && mi.op < 0x60))) {
                    if (!sample_op(mi, vd)) return false;
                    pc += 2;
                    continue;
                }
                const bool gather = mi.op >= 0x40 && mi.op < 0x60;
                const uint32_t n = gather ? 4 : static_cast<uint32_t>(__builtin_popcount(mi.dmask));
                // result i: the first address dword as a float + i + 16 * (number of the MIMG)
                for (uint32_t i = 0; i < n; ++i)
                    for (int l = 0; l < kLanes; ++l)
                        if (on(l)) V(vd + i, l) = u(f(mi.addr[0][l]) + static_cast<float>(i + 16u * mimgs.size()));
                mimgs.push_back(mi);
                pc += 2;
                continue;
            }
            if (top6 == 0x36 && ((w >> 17) & 0xFF) != 0x3D) { // DS on the workgroup LDS
                const uint32_t op = (w >> 17) & 0xFF, off = w & 0xFFFF;
                const uint32_t a = w1 & 0xFF, d0 = (w1 >> 8) & 0xFF, d1 = (w1 >> 16) & 0xFF, vd = w1 >> 24;
                static const uint32_t kAt[] = {0x20, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x2B, 0x2D, 0x30};
                int at = -1;
                for (int i = 0; i < 10; ++i)
                    if (kAt[i] == op) at = i;
                if (!lds || (op != 0x36 && op != 0x0D && at < 0)) return fail("ds", w);
                for (int l = 0; l < kLanes; ++l) {
                    if (!on(l)) continue;
                    const uint64_t ad = static_cast<uint64_t>(V(a, l)) + off;
                    if (ad + 4 > lds->size() || (ad & 3)) return fail("lds address", static_cast<uint32_t>(ad));
                    uint32_t x;
                    std::memcpy(&x, &(*lds)[ad], 4);
                    if (op == 0x36) {
                        V(vd, l) = x;
                        continue;
                    }
                    const uint32_t nv = op == 0x0D ? V(d0, l) : at == 9 ? atom(9, x, V(d1, l), V(d0, l)) : atom(at, x, V(d0, l), 0);
                    std::memcpy(&(*lds)[ad], &nv, 4);
                    if (op != 0x0D) V(vd, l) = x;
                }
                pc += 2;
                continue;
            }
            if (top6 == 0x36) { // DS: ds_swizzle_b32 quad permute
                const uint32_t op = (w >> 17) & 0xFF, off = w & 0xFFFF;
                if (op != 0x3D || !(off & 0x8000)) return fail("ds", w);
                const uint32_t d = w1 >> 24, a = w1 & 0xFF;
                std::vector<uint32_t> t(kLanes);
                for (int l = 0; l < kLanes; ++l) t[l] = V(a, (l & ~3) + ((off >> (2 * (l & 3))) & 3));
                for (int l = 0; l < kLanes; ++l)
                    if (on(l)) V(d, l) = t[l];
                pc += 2;
                continue;
            }
            if (top6 == 0x38) { // MUBUF
                const uint32_t op = (w >> 18) & 0x7F, off = w & 0xFFF;
                const bool idxen = (w >> 13) & 1, offen = (w >> 12) & 1;
                const uint32_t va = w1 & 0xFF, vd = (w1 >> 8) & 0xFF, rs = ((w1 >> 16) & 0x1F) * 4,
                               so = sval(w1 >> 24, 0);
                const uint32_t* d = &s[rs];
                uint32_t n = 0;
                bool store = false;
                if (op == 0x3F) { // buffer_wbinvl1_vol
                    pc += 2;
                    continue;
                }
                if (op >= 0x40 && op <= 0x4A && op != 0x43) { // atomics in AtomOp order; out of range: no access
                    static const int kAt[] = {8, 9, 0, -1, 1, 3, 2, 4, 5, 6, 7};
                    const int at = kAt[op - 0x40];
                    const bool glc = (w >> 14) & 1;
                    for (int l = 0; l < kLanes; ++l) {
                        if (!on(l)) continue;
                        bool oob = false;
                        const uint64_t ad = buf_addr(d, so, off, idxen ? V(va, l) : 0, offen ? V(idxen ? va + 1 : va, l) : 0,
                                                     l, idxen, offen, oob);
                        // what an out-of-range atomic returns is not relied on
                        if (!oob && (ad & 3)) return fail("unaligned buffer atomic", static_cast<uint32_t>(ad));
                        const uint32_t old = oob ? 0xDEADBEEFu : rd32(ad);
                        if (!oob) wr32(ad, atom(static_cast<uint32_t>(at), old, V(vd, l), at == 9 ? V(vd + 1, l) : 0));
                        if (glc) V(vd, l) = old;
                    }
                    pc += 2;
                    continue;
                }
                if (op <= 0x07 && fmt_io) { // typed: whole texels in range, DST_SEL on loads
                    static const uint32_t kEl[16] = {0, 1, 2, 2, 4, 4, 4, 4, 4, 4, 4, 8, 8, 12, 16, 0};
                    const uint32_t df = (d[3] >> 15) & 0xF, nf = (d[3] >> 12) & 7, el = kEl[df], nc = (op & 3) + 1;
                    const bool st = op >= 4;
                    for (int l = 0; l < kLanes; ++l) {
                        if (!on(l)) continue;
                        if (!el) return fail("buffer data format", d[3]);
                        bool oob = false;
                        const uint64_t a = buf_addr(d, so, off, idxen ? V(va, l) : 0, offen ? V(idxen ? va + 1 : va, l) : 0,
                                                    l, idxen, offen, oob);
                        const uint32_t start = static_cast<uint32_t>(a - (d[0] | uint64_t(d[1] & 0xFFFF) << 32));
                        if (!oob && uint64_t{start} + el > d[2]) oob = true;
                        if (!oob && a % (el >= 4 && df != 13 ? 4 : el)) return fail("unaligned typed texel", uint32_t(a));
                        if (oob || a < mc_base || a - mc_base + el > memp->size()) return fail("typed texel out of range", uint32_t(a));
                        if (st && on_write) on_write(a, el);
                        uint8_t* const tp = &(*memp)[a - mc_base];
                        uint32_t c[4] = {0, 0, 0, 0};
                        if (st) {
                            for (uint32_t i = 0; i < nc; ++i) c[i] = V(vd + i, l);
                            if (!fmt_io(df, nf, true, tp, c)) return fail("store format", d[3]);
                            continue;
                        }
                        if (!fmt_io(df, nf, false, tp, c)) return fail("load format", d[3]);
                        const uint32_t one = nf == 4 || nf == 5 ? 1u : 0x3F800000u;
                        for (uint32_t i = 0; i < nc; ++i) {
                            const uint32_t sel = (d[3] >> (3 * i)) & 7;
                            V(vd + i, l) = sel >= 4 ? c[sel - 4] : sel == 1 ? one : 0u;
                        }
                    }
                    pc += 2;
                    continue;
                }
                switch (op) {
                    case 0x03: n = 4; break;
                    case 0x14: n = 1; break;
                    case 0x17: n = 4; break;
                    case 0x1C: n = 1, store = true; break;
                    default: return fail("mubuf", w);
                }
                for (int l = 0; l < kLanes; ++l) {
                    if (!on(l)) continue;
                    const uint32_t vidx = idxen ? V(va, l) : 0, voff = offen ? V(idxen ? va + 1 : va, l) : 0;
                    for (uint32_t i = 0; i < n; ++i) {
                        bool oob = false;
                        const uint64_t a = buf_addr(d, so, off + 4 * i, vidx, voff, l, idxen, offen, oob);
                        if (!oob && (a & 3)) return fail("unaligned buffer dword", static_cast<uint32_t>(a));
                        if (store) { if (!oob) wr32(a, V(vd + i, l)); }
                        else V(vd + i, l) = oob ? 0 : rd32(a);
                    }
                }
                pc += 2;
                continue;
            }
            if (top6 == 0x31) { // EXP
                Export e{};
                e.target = (w >> 4) & 0x3F, e.en = w & 0xF, e.done = (w >> 11) & 1, e.exec = exec, e.compr = (w >> 10) & 1;
                // EXEC 0: the hardware skips exports without DONE and VM; a PS may end with DONE (LLVM's "exp null
                // off, done, vm" for a wave without lanes), the last position export of a VS-type stage may not
                if (exec == 0 && e.done && e.target >= 12u) return fail("exp done of a position or parameter with EXEC 0", w);
                for (int i = 0; i < 4; ++i)
                    for (int l = 0; l < kLanes; ++l) e.val[i][l] = V((w1 >> (8 * i)) & 0xFF, l);
                exports.push_back(e);
                pc += 2;
                continue;
            }
            return fail("unknown", w);
        }
        return fail("ran off the end");
    }
};
