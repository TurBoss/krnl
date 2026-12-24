// Self-test of the TCL path of the R300 to R500 card model: vertex fetch, PVS upload and run, clipping, viewport
// transform, culling, primitives, points, lines, polygon mode and offset, two-sided colours, driven by register writes
// and CP packets encoded by hand from R5xx_Acceleration chapters 6.2.3, 7 and 10.7 and the register references, with
// hand-computed expectations.
// tcl_model_test
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/amd-r300/test/emu.h"
#include <array>
#include <cstdarg>

namespace {

int g_checks = 0, g_failed = 0;
std::string g_error; // the model's first error since the last reset

void check(bool ok, const char* f, ...) {
    ++g_checks;
    if (ok) return;
    ++g_failed;
    va_list ap;
    va_start(ap, f);
    printf("FAIL ");
    vprintf(f, ap);
    printf("\n");
    va_end(ap);
}
bool near(double a, double b, double e = 1e-5) { return std::fabs(a - b) <= e; }
bool failed_with(const char* what) { return g_error.find(what) != std::string::npos; }
uint32_t fb(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

using Vtx = emu::Card::Vtx;

// --- PVS instructions (7.5.9) ---
// opcode and destination: OPCODE 5:0, MATH 6, REG_TYPE 11:8, OFFSET 19:13, WE 23:20
// source: REG_TYPE 1:0, OFFSET 12:5, swizzles X 15:13 to W 24:22 (4 is 0.0, 5 is 1.0), negates 28:25
constexpr uint32_t kTemp = 0, kIn = 1, kConst = 2, kOut = 2;
constexpr uint32_t sw(uint32_t x, uint32_t y, uint32_t z, uint32_t w) { return x | y << 3 | z << 6 | w << 9; }
constexpr uint32_t kXyzw = sw(0, 1, 2, 3), kZero = sw(4, 4, 4, 4);
constexpr uint32_t pdst(uint32_t op, uint32_t type, uint32_t off, uint32_t we, bool math = false) {
    return op | (math ? 1u << 6 : 0u) | type << 8 | off << 13 | we << 20;
}
constexpr uint32_t psrc(uint32_t type, uint32_t off, uint32_t swz = kXyzw, uint32_t neg = 0) { return type | off << 5 | swz << 13 | neg << 25; }
constexpr uint32_t kNone = psrc(kTemp, 0, kZero);
void ins(std::vector<uint32_t>& c, uint32_t d, uint32_t a, uint32_t b = kNone, uint32_t s = kNone) { c.insert(c.end(), {d, a, b, s}); }
void mov(std::vector<uint32_t>& c, uint32_t type, uint32_t off, uint32_t src, uint32_t we = 15) { ins(c, pdst(pvssim::VE_ADD, type, off, we), src); }
// out0 = (c0 . in0, c1 . in0, c2 . in0, c3 . in0), out1 = in1
std::vector<uint32_t> transform() {
    std::vector<uint32_t> c;
    for (uint32_t k = 0; k < 4; ++k) ins(c, pdst(pvssim::VE_DOT_PRODUCT, kOut, 0, 1u << k), psrc(kIn, 0), psrc(kConst, k));
    mov(c, kOut, 1, psrc(kIn, 1));
    return c;
}

// --- vertex elements (VAP_PROG_STREAM_CNTL, _EXT) ---
enum : uint32_t { kF1 = 0, kF2, kF3, kF4, kByte, kD3d, kS2, kS4, kTtt, kEet, kF8, kH2, kH4 };
uint32_t el(uint32_t type, uint32_t dst, bool last = false, uint32_t skip = 0, bool sgn = false, bool norm = false) {
    return type | skip << 4 | dst << 8 | (last ? 1u << 13 : 0u) | (sgn ? 1u << 14 : 0u) | (norm ? 1u << 15 : 0u);
}
uint32_t ext(uint32_t swz = kXyzw, uint32_t we = 15) { return swz | we << 12; }

// A card in TCL mode whose triangles end at tcl_tap, after the VTE and culling
struct Rig {
    emu::Card card;
    std::vector<Vtx> tris, ga; // triangles at tcl_tap, point and line parallelograms at ga_tap
    std::vector<int> kinds;
    explicit Rig(emu::Card::Chip chip, bool tap = true) {
        card.chip = chip;
        card.base = 0x08000000;
        card.vram.resize(1 << 20);
        card.error = [](const std::string& s) {
            if (g_error.empty()) g_error = s;
        };
        if (tap)
            card.tcl_tap = [this](const Vtx* t) {
                tris.insert(tris.end(), t, t + 3);
                return false;
            };
        if (tap)
            card.ga_tap = [this](const Vtx* q, size_t n, int kind) {
                ga.insert(ga.end(), q, q + n), kinds.push_back(kind);
                return false;
            };
        g_error.clear();
        w(0x43d0, 0xffff), w(0x43e8, 0xffffff), w(0x42c0, 0x4b7fffff), w(0x4278, 0xaaaa | 2u << 16);
        if (card.r500()) w(0x4258, 0xaaaa); // GA_COLOR_CONTROL_PS3: Gouraud textures
        w(0x46a8, 15), w(0x46ac, 15), w(0x46b0, 15);
        w(0x2140, 0), w(0x2080, 10 | 5 << 4 | 4 << 8 | 12 << 18), w(0x20b0, 0x43f);
        wf(0x2098, 100), wf(0x209c, 100), wf(0x20a0, 100), wf(0x20a4, 100), wf(0x20a8, 0.5f), wf(0x20ac, 0.5f);
        for (uint32_t r = 0x2220; r <= 0x222c; r += 4) wf(r, 1.0f);
        w(0x2134, 0xffffff), w(0x2138, 0);
    }
    void w(uint32_t off, uint32_t v) { card.poke(off, v, true); }
    void wf(uint32_t off, float f) { w(off, fb(f)); }
    void reset() { g_error.clear(), tris.clear(), ga.clear(), kinds.clear(); }
    uint32_t cstart() const { return card.r500() ? 1024 : 512; }
    void upload(uint32_t at, const std::vector<uint32_t>& d, bool wide) {
        w(0x2200, at);
        for (const uint32_t v : d) w(wide ? 0x2208 : 0x2204, v);
    }
    void consts(uint32_t first, const std::vector<float>& c) {
        std::vector<uint32_t> d;
        for (const float f : c) d.push_back(fb(f));
        upload(cstart() + first, d, false);
    }
    void program(const std::vector<uint32_t>& code, uint32_t xyzw, uint32_t last_src, uint32_t maxc, uint32_t cbase = 0) {
        w(0x2284, 0), upload(0, code, true);
        w(0x22d0, xyzw << 10 | (static_cast<uint32_t>(code.size() / 4) - 1) << 20), w(0x22d8, last_src), w(0x22d4, cbase | maxc << 16), w(0x22dc, 0);
    }
    void elements(const std::vector<uint32_t>& e, const std::vector<uint32_t>& x) {
        for (uint32_t i = 0; i < 8; ++i) {
            auto at = [](const std::vector<uint32_t>& v, size_t k) { return k < v.size() ? v[k] : 0u; };
            w(0x2150 + 4 * i, at(e, 2 * i) | at(e, 2 * i + 1) << 16), w(0x21e0 + 4 * i, at(x, 2 * i) | at(x, 2 * i + 1) << 16);
        }
    }
    // the transform program with an identity or given matrix, FLOAT_4 position and colour, VTX_SIZE 8
    void setup_transform(const std::vector<float>& m = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}) {
        program(transform(), 3, 4, 3);
        consts(0, m);
        elements({el(kF4, 0), el(kF4, 1, true)}, {ext(), ext()});
        w(0x20b4, 8), w(0x2090, 3), w(0x2094, 0);
    }
    void imm(uint32_t prim, const std::vector<uint32_t>& data, uint32_t n) {
        std::vector<uint32_t> p{prim | 3u << 4 | n << 16};
        p.insert(p.end(), data.begin(), data.end());
        card.packet3(0x35, p.data(), static_cast<uint32_t>(p.size()));
    }
    // vertices of (x, y, z, w) and colours (r, g, b, a)
    void imm_pc(uint32_t prim, const std::vector<std::array<float, 8>>& v) {
        std::vector<uint32_t> d;
        for (const auto& a : v)
            for (const float f : a) d.push_back(fb(f));
        imm(prim, d, static_cast<uint32_t>(v.size()));
    }
    // vertices of any number of floats
    void imm_f(uint32_t prim, const std::vector<std::vector<float>>& v) {
        std::vector<uint32_t> d;
        for (const auto& a : v)
            for (const float f : a) d.push_back(fb(f));
        imm(prim, d, static_cast<uint32_t>(v.size()));
    }
    // out0 the transform of in0, the point size output from in2.x, colour 0 from in1; VTX_SIZE 9
    void setup_psize() {
        std::vector<uint32_t> c;
        for (uint32_t k = 0; k < 4; ++k) ins(c, pdst(pvssim::VE_DOT_PRODUCT, kOut, 0, 1u << k), psrc(kIn, 0), psrc(kConst, k));
        mov(c, kOut, 1, psrc(kIn, 2)), mov(c, kOut, 2, psrc(kIn, 1));
        program(c, 3, 5, 3);
        consts(0, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1});
        elements({el(kF4, 0), el(kF4, 1), el(kF1, 2, true)}, {ext(), ext(), ext(sw(0, 4, 4, 5))});
        w(0x20b4, 9), w(0x2090, 3 | 1u << 16), w(0x2094, 0);
    }
    // out0 the identity transform of in0, colours 0 to n-1 from in1 to in n; VTX_SIZE 4 (n + 1)
    void setup_colors(uint32_t n) {
        std::vector<uint32_t> c;
        for (uint32_t k = 0; k < 4; ++k) ins(c, pdst(pvssim::VE_DOT_PRODUCT, kOut, 0, 1u << k), psrc(kIn, 0), psrc(kConst, k));
        std::vector<uint32_t> e{el(kF4, 0, n == 0)}, x{ext()};
        for (uint32_t k = 1; k <= n; ++k) mov(c, kOut, k, psrc(kIn, k)), e.push_back(el(kF4, k, k == n)), x.push_back(ext());
        program(c, 3, static_cast<uint32_t>(c.size() / 4) - 1, 3);
        consts(0, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1});
        elements(e, x);
        w(0x20b4, 4 * (n + 1)), w(0x2090, 1 | ((1u << n) - 1) << 1), w(0x2094, 0);
    }
    void put(uint64_t at, const std::vector<uint32_t>& d) { memcpy(&card.vram[at - card.base], d.data(), d.size() * 4); }
    struct Array {
        uint32_t addr, count, stride;
    };
    void arrays(const std::vector<Array>& a) {
        std::vector<uint32_t> p{static_cast<uint32_t>(a.size())};
        for (size_t i = 0; i < a.size(); i += 2) {
            const bool two = i + 1 < a.size();
            p.push_back((a[i].count | a[i].stride << 8) | (two ? (a[i + 1].count | a[i + 1].stride << 8) << 16 : 0u));
            p.push_back(a[i].addr);
            if (two) p.push_back(a[i + 1].addr);
        }
        card.packet3(0x2f, p.data(), static_cast<uint32_t>(p.size()));
    }
    void vbuf(uint32_t prim, uint32_t n) {
        const uint32_t p = prim | 2u << 4 | n << 16;
        card.packet3(0x34, &p, 1);
    }
    void indx(uint32_t prim, const std::vector<uint32_t>& idx, bool i32) {
        std::vector<uint32_t> p{prim | 1u << 4 | (i32 ? 1u << 11 : 0u) | static_cast<uint32_t>(idx.size()) << 16};
        for (size_t i = 0; i < idx.size(); ++i) {
            if (i32) p.push_back(idx[i]);
            else if (i & 1) p.back() |= idx[i] << 16;
            else p.push_back(idx[i]);
        }
        card.packet3(0x36, p.data(), static_cast<uint32_t>(p.size()));
    }
};
double area(const Vtx* t) { return (t[1].x - t[0].x) * (t[2].y - t[0].y) - (t[1].y - t[0].y) * (t[2].x - t[0].x); }
bool at(const Vtx& v, double x, double y) { return near(v.x, x) && near(v.y, y); }
bool col(const Vtx& v, double r, double g, double b, double a) { return near(v.col[0].v[0], r) && near(v.col[0].v[1], g) && near(v.col[0].v[2], b) && near(v.col[0].v[3], a); }

// --- tests ---

// VECTOR_INDX/DATA (7.4.10): 128-bit and dword uploads, auto increment, the memory map, flush rules
void test_upload(emu::Card::Chip chip, const char* name) {
    Rig r(chip);
    const std::vector<uint32_t> code = transform();
    r.upload(0, code, true);
    bool same = true;
    for (size_t i = 0; i < code.size(); ++i) same &= r.card.pvs_code[i] == code[i];
    check(same && r.card.pvs_code_loaded[0] == 15 && r.card.pvs_code_loaded[4] == 15 && !r.card.pvs_code_loaded[5] && g_error.empty(),
          "%s upload: code through DATA_REG_128 %s", name, g_error.c_str());
    r.consts(3, {1, 2, 3, 4, 5, 6});
    check(r.card.pvs_const[12] == 1 && r.card.pvs_const[17] == 6 && r.card.pvs_const_loaded[3] == 15 && r.card.pvs_const_loaded[4] == 3 && g_error.empty(),
          "%s upload: constants through DATA_REG, auto increment per dword", name);
    r.upload(r.card.pvs_clip_start(), {fb(-1), fb(0), fb(0), fb(0.5f)}, false);
    check(r.card.pvs_clip[0] == -1 && r.card.pvs_clip_loaded[0] == 15 && g_error.empty(), "%s upload: user clip plane %s", name, g_error.c_str());
    // a 128-bit octword cut off by the index
    r.reset(), r.w(0x2200, 7), r.w(0x2208, 1), r.w(0x2208, 2), r.w(0x2200, 7);
    check(failed_with("after 2 words"), "%s upload: cut 128-bit octword: %s", name, g_error.c_str());
    r.reset(), r.w(0x2200, 7), r.w(0x2204, 1), r.w(0x2208, 2);
    check(failed_with("middle of an octword"), "%s upload: DATA_REG_128 after DATA_REG: %s", name, g_error.c_str());
    // off the end of the code memory, and between the memories
    r.reset(), r.upload(r.card.pvs_insts() - 1, std::vector<uint32_t>(8, 0), true);
    check(failed_with("runs off the end"), "%s upload: past the code: %s", name, g_error.c_str());
    r.reset(), r.upload(r.cstart() + 255, std::vector<uint32_t>(8, 0), false);
    check(failed_with("runs off the end"), "%s upload: past the constants: %s", name, g_error.c_str());
    r.reset(), r.upload(r.cstart() - 1, {0}, false);
    check(chip >= emu::Card::kRv515 ? g_error.empty() : failed_with("outside of the code"), "%s upload: between code and constants: %s", name, g_error.c_str());
    r.reset(), r.upload(r.cstart() + 256, {0}, false);
    check(failed_with("outside of the code"), "%s upload: beyond the constants: %s", name, g_error.c_str());
    // after a draw, its code, constants, slots and guard band change only after VAP_PVS_STATE_FLUSH_REG
    Rig d(chip);
    d.setup_transform();
    d.imm_pc(4, {{{0, 0, 0, 1, 1, 0, 0, 1}}, {{0.5f, 0, 0, 1, 0, 1, 0, 1}}, {{0, 0.5f, 0, 1, 0, 0, 1, 1}}});
    check(g_error.empty() && d.tris.size() == 3, "%s flush: draw %s", name, g_error.c_str());
    d.reset(), d.upload(2, std::vector<uint32_t>(4, 0), true);
    check(failed_with("replaced under the last draw"), "%s flush: code: %s", name, g_error.c_str());
    d.reset(), d.consts(1, {0, 0, 0, 0});
    check(failed_with("replaced under the last draw"), "%s flush: constant: %s", name, g_error.c_str());
    d.reset(), d.consts(4, {0, 0, 0, 0}), d.upload(d.card.pvs_clip_start(), {0, 0, 0, 0}, false);
    check(g_error.empty(), "%s flush: constant outside the program's range, user clip plane: %s", name, g_error.c_str());
    d.reset(), d.wf(0x2220, 2.0f);
    check(failed_with("without VAP_PVS_STATE_FLUSH_REG"), "%s flush: guard band: %s", name, g_error.c_str());
    d.reset(), d.w(0x2080, 9 | 5 << 4 | 4 << 8 | 12 << 18);
    check(failed_with("without VAP_PVS_STATE_FLUSH_REG"), "%s flush: VAP_CNTL slots: %s", name, g_error.c_str());
    d.reset(), d.w(0x2284, 0), d.upload(0, transform(), true), d.consts(0, {1, 0, 0, 0}), d.wf(0x2220, 1.0f), d.w(0x2080, 10 | 5 << 4 | 4 << 8 | 12 << 18);
    check(g_error.empty(), "%s flush: after VAP_PVS_STATE_FLUSH_REG: %s", name, g_error.c_str());
}

// A DP4 transform with perspective divide and viewport, colours to the GA's colour 0
void test_transform(emu::Card::Chip chip, const char* name) {
    Rig r(chip);
    r.setup_transform({2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1});
    r.imm_pc(4, {{{0.125f, 0.25f, 0.5f, 1, 1, 0, 0, 1}}, {{0.5f, -0.25f, 0, 2, 0, 1, 0, 1}}, {{-0.375f, 0.125f, -1, 1, 0, 0, 1, 0.5f}}});
    check(g_error.empty() && r.tris.size() == 3, "%s transform: %s, %zu vertices", name, g_error.c_str(), r.tris.size());
    if (r.tris.size() != 3) return;
    const Vtx* t = r.tris.data();
    // (2x, 2y, z, w) / w * 100 + 100, z * 0.5 + 0.5, 1/w
    check(at(t[0], 125, 150) && near(t[0].z, 0.75) && near(t[0].w, 1), "%s transform: vertex 0 %g %g %g %g", name, t[0].x, t[0].y, t[0].z, t[0].w);
    check(at(t[1], 150, 75) && near(t[1].z, 0.5) && near(t[1].w, 0.5), "%s transform: vertex 1 %g %g %g %g", name, t[1].x, t[1].y, t[1].z, t[1].w);
    check(at(t[2], 25, 125) && near(t[2].z, 0) && near(t[2].w, 1), "%s transform: vertex 2 %g %g %g %g", name, t[2].x, t[2].y, t[2].z, t[2].w);
    check(col(t[0], 1, 0, 0, 1) && col(t[1], 0, 1, 0, 1) && col(t[2], 0, 0, 1, 0.5), "%s transform: colours", name);
    check(r.card.ncol == 1 && r.card.ntex == 0 && r.card.tcl_vertices == 3, "%s transform: GA format %u colours, %u textures", name, r.card.ncol, r.card.ntex);
    // subpixels: 12 per pixel, rounded down without GA_ROUND_MODE
    r.reset(), r.setup_transform({0.37f, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1});
    r.imm_pc(4, {{{0.1f, 0, 0, 1, 1, 0, 0, 1}}, {{0.5f, 0, 0, 1, 1, 0, 0, 1}}, {{0, 0.5f, 0, 1, 1, 0, 0, 1}}});
    check(r.tris.size() == 3 && near(r.tris[0].x, 1244 / 12.0), "%s transform: subpixel snap of 103.7 %g", name,
          r.tris.empty() ? 0.0 : r.tris[0].x);
    // VTE without divide: x, y, z taken as divided, w as 1/W0
    r.reset(), r.setup_transform(), r.w(0x20b0, 0x33f), r.w(0x221c, 1u << 16);
    r.imm_pc(4, {{{0.5f, 0, 0, 4, 1, 0, 0, 1}}, {{0, 0.5f, 0, 4, 1, 0, 0, 1}}, {{0, 0, 0, 4, 1, 0, 0, 1}}});
    check(g_error.empty() && r.tris.size() == 3 && at(r.tris[0], 150, 100) && near(r.tris[0].w, 4), "%s transform: VTX_XY_FMT, Z_FMT, W0 as 1/W0: %s", name,
          g_error.c_str());
}

// Data types of the PSC (VAP_PROG_STREAM_CNTL DATA_TYPE, SIGNED, NORMALIZE, VAP_PSC_SGN_NORM_CNTL, the EXT swizzles and
// write enables, SKIP_DWORDS) from two arrays through 3D_LOAD_VBPNTR and 3D_DRAW_VBUF_2
void test_fetch(emu::Card::Chip chip, const char* name) {
    Rig r(chip);
    std::vector<uint32_t> code;
    for (uint32_t k = 0; k < 7; ++k) mov(code, kOut, k, psrc(kIn, k));
    r.program(code, 0, 6, 0);
    r.w(0x2090, 1), r.w(0x2094, 0x24924); // texture coordinates 0-5 of four components
    // in0 FLOAT_3 (x y z 1); in1 BYTE unsigned normalized, one dword skipped; in2 D3DCOLOR; in3 SHORT_2 signed
    // normalized, method 0; in4 SHORT_4 signed; in5 VECTOR_3_TTT signed normalized, method 1; in6 = FLOAT_2 as
    // (y, x, 0) and FLOAT_1 to w
    r.elements({el(kF3, 0), el(kByte, 1, false, 1, false, true), el(kD3d, 2, false, 0, false, true), el(kS2, 3, false, 0, true, true), el(kS4, 4, false, 0, true),
                el(kTtt, 5, false, 0, true, true), el(kF2, 6), el(kF1, 6, true)},
               {ext(sw(0, 1, 2, 5)), ext(), ext(), ext(), ext(), ext(), ext(sw(1, 0, 4, 0), 7), ext(sw(0, 0, 0, 0), 8)});
    r.w(0x21dc, 0u << 6 | 1u << 10);
    const uint32_t a0 = r.card.base + 0x1000, a1 = r.card.base + 0x2000;
    r.put(a0, {fb(-0.5f), fb(-0.5f), fb(0.25f), fb(0.5f), fb(-0.5f), fb(0.25f), fb(-0.5f), fb(0.5f), fb(0.25f)});
    const std::vector<uint32_t> attr = {0x80ff4000u, 0xdeadbeefu, 0x11223344u, 0x40008000u, 0xfffe0003u, 0x80007fffu, 0x200u | 0x1ffu << 10 | 5u << 20,
                                        fb(1.5f), fb(-2.5f), fb(7)};
    for (uint32_t v = 0; v < 3; ++v) r.put(a1 + v * 40, attr);
    r.arrays({{a0, 3, 3}, {a1, 10, 10}});
    r.w(0x2134, 2);
    r.vbuf(4, 3);
    check(g_error.empty() && r.tris.size() == 3, "%s fetch: %s", name, g_error.c_str());
    if (r.tris.size() != 3) return;
    const double want[6][4] = {{0, 0x40 / 255.0, 1, 0x80 / 255.0},
                               {0x22 / 255.0, 0x33 / 255.0, 0x44 / 255.0, 0x11 / 255.0},
                               {-32768 / 32767.0, 16384 / 32767.0, 0, 1},
                               {3, -2, 32767, -32768},
                               {-1, 1, 5 / 511.0, 1},
                               {-2.5, 1.5, 0, 7}};
    for (uint32_t k = 0; k < 6; ++k)
        for (uint32_t c = 0; c < 4; ++c)
            check(near(r.tris[1].tex[k].v[c], want[k][c], 1e-6), "%s fetch: input %u component %u %.9g, want %.9g", name, k + 1, c, r.tris[1].tex[k].v[c], want[k][c]);
    check(at(r.tris[1], 150, 50) && near(r.tris[1].z, 0.625), "%s fetch: position of vertex 1 %g %g %g", name, r.tris[1].x, r.tris[1].y, r.tris[1].z);
    // SGN_NORM_NO_ZERO: (2v + 1) / (2^n - 1) by the doc's example
    r.reset(), r.w(0x21dc, 2u << 6), r.vbuf(4, 3);
    check(near(r.tris[0].tex[2].v[0], -1.0, 1e-6) && near(r.tris[0].tex[2].v[1], 32769 / 65535.0, 1e-6), "%s fetch: SGN_NORM_NO_ZERO %.9g %.9g", name,
          r.tris.empty() ? 0.0 : r.tris[0].tex[2].v[0], r.tris.empty() ? 0.0 : r.tris[0].tex[2].v[1]);
    // a swizzle that selects a component FLOAT_2 does not define
    r.reset(), r.w(0x21e0 + 12, ext(sw(1, 0, 2, 0), 7) | ext(sw(0, 0, 0, 0), 8) << 16), r.vbuf(4, 3);
    check(failed_with("undefined for its data type"), "%s fetch: undefined component: %s", name, g_error.c_str());
    if (chip < emu::Card::kRv515) return;
    // FLT16_2 of the R500: 1.0, -2.0; FLT16_4: the smallest denormal, 65504, 0.5, -1
    Rig h(chip);
    code.clear(), mov(code, kOut, 0, psrc(kIn, 0)), mov(code, kOut, 1, psrc(kIn, 1)), mov(code, kOut, 2, psrc(kIn, 2));
    h.program(code, 0, 2, 0), h.w(0x2090, 1), h.w(0x2094, 4 | 4 << 3), h.w(0x20b4, 6);
    h.elements({el(kF3, 0), el(kH2, 1), el(kH4, 2, true)}, {ext(sw(0, 1, 2, 5)), ext(), ext()});
    std::vector<uint32_t> d;
    for (int v = 0; v < 3; ++v) d.insert(d.end(), {fb(v == 1 ? 0.5f : 0), fb(v == 2 ? 0.5f : 0), 0, 0x3c00u | 0xc000u << 16, 0x0001u | 0x7bffu << 16, 0x3800u | 0xbc00u << 16});
    h.imm(4, d, 3);
    check(g_error.empty() && h.tris.size() == 3, "%s fetch: half floats %s", name, g_error.c_str());
    if (h.tris.size() != 3) return;
    const emu::Vec4 &t1 = h.tris[0].tex[0], &t2 = h.tris[0].tex[1];
    check(t1.v[0] == 1 && t1.v[1] == -2 && t1.v[2] == 0 && t1.v[3] == 1, "%s fetch: FLT16_2 %g %g %g %g", name, t1.v[0], t1.v[1], t1.v[2], t1.v[3]);
    check(t2.v[0] == std::ldexp(1.0, -24) && t2.v[1] == 65504 && t2.v[2] == 0.5 && t2.v[3] == -1, "%s fetch: FLT16_4 %g %g %g %g", name, t2.v[0],
          t2.v[1], t2.v[2], t2.v[3]);
}

// 3D_DRAW_INDX_2 with 16- and 32-bit indices, INDX_BUFFER, the index clamps, INDEX_OFFSET, buffer bounds
void test_indexed(emu::Card::Chip chip, const char* name) {
    Rig r(chip);
    r.setup_transform();
    r.elements({el(kF4, 0), el(kD3d, 1, true, 0, false, true)}, {ext(), ext()});
    const uint32_t pa = r.card.base + 0x1000, ca = r.card.base + 0x3000;
    // a quad of four vertices, colours 0xff0000ff, 0xff00ff00 ...
    const float pos[4][2] = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {-0.5f, 0.5f}, {0.5f, 0.5f}};
    for (uint32_t v = 0; v < 4; ++v) r.put(pa + v * 16, {fb(pos[v][0]), fb(pos[v][1]), fb(0), fb(1)}), r.put(ca + v * 4, {0xff000000u | 0xffu << (8 * v)});
    r.arrays({{pa, 4, 4}, {ca, 1, 1}});
    r.w(0x2134, 3);
    r.indx(4, {0, 1, 2, 2, 1, 3}, false);
    check(g_error.empty() && r.tris.size() == 6, "%s indexed: 16-bit %s", name, g_error.c_str());
    if (r.tris.size() == 6)
        check(at(r.tris[0], 50, 50) && at(r.tris[1], 150, 50) && at(r.tris[5], 150, 150) && col(r.tris[5], 0, 0, 0, 1) && near(r.tris[1].col[0].v[1], 1),
              "%s indexed: vertices of the indices", name);
    r.reset(), r.indx(6, {0, 1, 2, 3, 0}, false);
    check(g_error.empty() && r.tris.size() == 9, "%s indexed: strip of 5 16-bit indices %s", name, g_error.c_str());
    r.reset(), r.indx(5, {3, 2, 0, 1}, true);
    check(g_error.empty() && r.tris.size() == 6 && r.tris.size() == 6 && at(r.tris[0], 150, 150) && at(r.tris[3], 150, 150), "%s indexed: 32-bit fan %s", name,
          g_error.c_str());
    // INDX_BUFFER after a 3D_DRAW_INDX_2 of the VAP_VF_CNTL alone
    const uint32_t ib = r.card.base + 0x5000;
    r.put(ib, {0xffffffffu, 3 | 1u << 16, 2});
    r.reset();
    const uint32_t vf = 4 | 1u << 4 | 3u << 16, ibuf[3] = {1u << 31 | 1u << 16 | 0x2040 / 4, ib, 3};
    r.card.packet3(0x36, &vf, 1);
    check(r.tris.empty() && r.card.indx_wait.on, "%s indexed: the draw waits for INDX_BUFFER", name);
    r.card.packet3(0x33, ibuf, 3);
    check(g_error.empty() && r.tris.size() == 3 && at(r.tris[0], 150, 150) && at(r.tris[2], 50, 150), "%s indexed: INDX_BUFFER, one dword skipped: %s", name,
          g_error.c_str());
    r.reset(), r.card.packet3(0x36, &vf, 1), r.card.packet3(0x10, &vf, 1);
    check(failed_with("waits for INDX_BUFFER"), "%s indexed: another packet before INDX_BUFFER: %s", name, g_error.c_str());
    r.reset(), r.card.packet3(0x33, ibuf, 3);
    check(failed_with("without a 3D_DRAW_INDX_2"), "%s indexed: INDX_BUFFER alone: %s", name, g_error.c_str());
    // the clamps of VAP_VF_MAX_VTX_INDX, a buffer the test knows, memory bounds
    r.reset(), r.w(0x2134, 2), r.indx(4, {0, 1, 3}, false);
    check(failed_with("outside of VAP_VF_MIN_VTX_INDX"), "%s indexed: index beyond MAX_INDX: %s", name, g_error.c_str());
    r.reset(), r.w(0x2134, 3), r.card.fetch_ok = [&](uint64_t a, uint64_t n) { return a >= ca ? a + n <= ca + 12 : true; };
    r.indx(4, {0, 1, 3}, false);
    check(failed_with("outside of its buffer"), "%s indexed: fetch beyond the colour buffer: %s", name, g_error.c_str());
    r.card.fetch_ok = nullptr;
    r.reset(), r.arrays({{pa, 4, 4}, {r.card.base + (1u << 20) - 8, 1, 1}}), r.indx(4, {0, 1, 3}, false);
    check(failed_with("outside of the memory"), "%s indexed: fetch beyond the memory: %s", name, g_error.c_str());
    // an element across two arrays, and elements that take less than the arrays give
    r.reset(), r.arrays({{pa, 2, 4}, {pa + 8, 2, 4}, {ca, 1, 1}}), r.indx(4, {0, 1, 2}, false);
    check(failed_with("runs past its array"), "%s indexed: element across arrays: %s", name, g_error.c_str());
    r.reset(), r.arrays({{pa, 4, 4}, {ca, 2, 1}}), r.indx(4, {0, 1, 2}, false);
    check(failed_with("vertex elements take 5 dwords, the vertex has 6"), "%s indexed: dwords left over: %s", name, g_error.c_str());
    if (chip < emu::Card::kRv515) return;
    // INDEX_OFFSET (25-bit signed) after the clamps
    r.reset(), r.arrays({{pa, 4, 4}, {ca, 1, 1}}), r.w(0x2134, 2), r.w(0x208c, 1), r.indx(4, {0, 1, 2}, false);
    check(g_error.empty() && r.tris.size() == 3 && at(r.tris[0], 150, 50) && at(r.tris[2], 150, 150), "%s indexed: INDEX_OFFSET 1 %s", name, g_error.c_str());
    r.reset(), r.w(0x208c, 0x1ffffff), r.indx(4, {0, 1, 2}, false);
    check(failed_with("below 0"), "%s indexed: INDEX_OFFSET -1 below index 0: %s", name, g_error.c_str());
}

// Frustum and guard band clipping in clip space, DX and GL depth, user planes, CLIP_DISABLE, discard
void test_clip(emu::Card::Chip chip, const char* name) {
    Rig r(chip);
    r.setup_transform();
    using V = std::array<float, 8>;
    const V a{{0, 0, 0, 1, 1, 0, 0, 1}}, b{{2, 0, 0, 1, 0, 1, 0, 1}}, c{{0, 1, 0, 1, 0, 0, 1, 1}};
    r.imm_pc(4, {a, b, c});
    // x <= w cuts A-B at (1, 0) and B-C at (1, 0.5): two triangles A P1 P2, A P2 C
    check(g_error.empty() && r.tris.size() == 6 && r.card.tcl_clipped == 1, "%s clip: x = w %s, %zu vertices", name, g_error.c_str(), r.tris.size());
    if (r.tris.size() == 6) {
        const Vtx* t = r.tris.data();
        check(at(t[0], 100, 100) && at(t[1], 200, 100) && at(t[2], 200, 150) && at(t[3], 100, 100) && at(t[4], 200, 150) && at(t[5], 100, 200),
              "%s clip: polygon %g,%g %g,%g %g,%g %g,%g", name, t[0].x, t[0].y, t[1].x, t[1].y, t[2].x, t[2].y, t[5].x, t[5].y);
        check(col(t[1], 0.5, 0.5, 0, 1) && col(t[2], 0, 0.5, 0.5, 1), "%s clip: interpolated colours", name);
    }
    // perspective: B (4, 0, 0, 2) meets x = w at a third of A-B, where w is 4/3
    r.reset(), r.imm_pc(4, {a, {{4, 0, 0, 2, 0, 1, 0, 1}}, c});
    check(r.tris.size() == 6 && at(r.tris[1], 200, 100) && near(r.tris[1].w, 0.75) && col(r.tris[1], 2 / 3.0, 1 / 3.0, 0, 1), "%s clip: in clip space %g %g %g",
          name, r.tris.size() == 6 ? r.tris[1].x : 0, r.tris.size() == 6 ? r.tris[1].w : 0, r.tris.size() == 6 ? r.tris[1].col[0].v[0] : 0);
    // a guard band of 3 takes B as it is
    r.reset(), r.w(0x2284, 0), r.wf(0x2228, 3), r.wf(0x222c, 3), r.imm_pc(4, {a, b, c});
    check(g_error.empty() && r.tris.size() == 3 && at(r.tris[1], 300, 100), "%s clip: guard band %s", name, g_error.c_str());
    // discard: all three beyond the discard band, or only beyond the viewport
    const V d0{{1.5f, 0, 0, 1, 1, 1, 1, 1}}, d1{{1.9f, 0, 0, 1, 1, 1, 1, 1}}, d2{{1.7f, 0.5f, 0, 1, 1, 1, 1, 1}};
    const uint64_t culled = r.card.tcl_culled;
    r.reset(), r.w(0x2284, 0), r.wf(0x222c, 1.2f), r.imm_pc(4, {d0, d1, d2});
    check(g_error.empty() && r.tris.empty() && r.card.tcl_culled == culled + 1, "%s clip: discard band %s", name, g_error.c_str());
    r.reset(), r.w(0x2284, 0), r.wf(0x222c, 2), r.imm_pc(4, {d0, d1, d2});
    check(g_error.empty() && r.tris.size() == 3, "%s clip: inside the discard and guard bands %s", name, g_error.c_str());
    r.w(0x2284, 0), r.wf(0x2228, 1), r.wf(0x222c, 1);
    // depth: z = -0.5 is inside OpenGL's -w <= z, DX_CLIP_SPACE_DEF clips it at 0
    const V z0{{0, 0, -0.5f, 1, 1, 0, 0, 1}}, z1{{0.5f, 0, 0.5f, 1, 1, 0, 0, 1}}, z2{{0, 0.5f, 0.5f, 1, 1, 0, 0, 1}};
    r.reset(), r.imm_pc(4, {z0, z1, z2});
    check(g_error.empty() && r.tris.size() == 3 && near(r.tris[0].z, 0.25), "%s clip: GL depth %s", name, g_error.c_str());
    r.reset(), r.w(0x2284, 0), r.w(0x2080, r.card.R(0x2080) | 1u << 22), r.imm_pc(4, {z0, z1, z2});
    check(g_error.empty() && r.tris.size() == 6 && near(r.tris[0].z, 0.5) && at(r.tris[0], 125, 100), "%s clip: DX depth %s, %zu", name, g_error.c_str(),
          r.tris.size());
    r.w(0x2284, 0), r.w(0x2080, r.card.R(0x2080) & ~(1u << 22));
    // CLIP_DISABLE
    r.reset(), r.w(0x221c, 1u << 16), r.imm_pc(4, {a, b, c});
    check(g_error.empty() && r.tris.size() == 3 && at(r.tris[1], 300, 100), "%s clip: CLIP_DISABLE %s", name, g_error.c_str());
    // user plane x <= 0.5 w, clipped and, with UCP_CULL_ONLY_ENA, culled only
    r.upload(r.card.pvs_clip_start() + 2, {fb(-1), fb(0), fb(0), fb(0.5f)}, false);
    const V u0{{0, 0, 0, 1, 1, 0, 0, 1}}, u1{{1, 0, 0, 1, 1, 0, 0, 1}}, u2{{0, 0.75f, 0, 1, 1, 0, 0, 1}};
    r.reset(), r.w(0x221c, 4), r.imm_pc(4, {u0, u1, u2});
    check(g_error.empty() && r.tris.size() == 6 && at(r.tris[1], 150, 100) && at(r.tris[2], 150, 137.5), "%s clip: user plane %s %g,%g %g,%g", name, g_error.c_str(),
          r.tris.size() == 6 ? r.tris[1].x : 0, r.tris.size() == 6 ? r.tris[1].y : 0, r.tris.size() == 6 ? r.tris[2].x : 0, r.tris.size() == 6 ? r.tris[2].y : 0);
    r.reset(), r.w(0x221c, 4 | 1u << 17), r.imm_pc(4, {u0, u1, u2});
    check(g_error.empty() && r.tris.size() == 3, "%s clip: user plane, cull only %s", name, g_error.c_str());
    r.reset(), r.imm_pc(4, {{{0.6f, 0, 0, 1, 1, 0, 0, 1}}, {{0.9f, 0, 0, 1, 1, 0, 0, 1}}, {{0.7f, 0.5f, 0, 1, 1, 0, 0, 1}}});
    check(g_error.empty() && r.tris.empty(), "%s clip: user plane, all outside %s", name, g_error.c_str());
    r.reset(), r.w(0x221c, 8), r.imm_pc(4, {u0, u1, u2});
    check(failed_with("user clip plane 3 enabled"), "%s clip: plane not uploaded: %s", name, g_error.c_str());
}

// SU_CULL_MODE, strips and fans, flat shading with the provoking vertex of GA_COLOR_CONTROL
void test_primitives(emu::Card::Chip chip, const char* name) {
    Rig r(chip);
    r.setup_transform();
    using V = std::array<float, 8>;
    // window area of A B C below 0 (y grows downwards with the positive viewport scale)
    const V a{{0, 0, 0, 1, 1, 0, 0, 1}}, b{{0, 0.5f, 0, 1, 0, 1, 0, 1}}, c{{0.5f, 0, 0, 1, 0, 0, 1, 1}};
    for (uint32_t m = 0; m < 8; ++m) {
        r.reset(), r.w(0x42b8, m), r.imm_pc(4, {a, b, c});
        const bool front = m & 4, drawn = !(front ? m & 1 : m & 2);
        check(g_error.empty() && r.tris.size() == (drawn ? 3u : 0u), "%s cull: SU_CULL_MODE %u, %zu vertices", name, m, r.tris.size());
    }
    r.w(0x42b8, 0);
    // a strip of five: the winding of all three triangles agrees
    std::vector<V> s;
    for (int i = 0; i < 5; ++i) s.push_back({{0.2f * static_cast<float>(i / 2) + (i & 1 ? 0.1f : 0), i & 1 ? 0.3f : 0, 0, 1, float(i) / 4, 0, 0, 1}});
    r.reset(), r.imm_pc(6, s);
    check(g_error.empty() && r.tris.size() == 9, "%s strip: %s", name, g_error.c_str());
    if (r.tris.size() == 9) {
        const double a0 = area(&r.tris[0]);
        check(a0 != 0 && area(&r.tris[3]) * a0 > 0 && area(&r.tris[6]) * a0 > 0, "%s strip: windings %g %g %g", name, a0, area(&r.tris[3]), area(&r.tris[6]));
        check(near(r.tris[3].col[0].v[0], 0.5) && near(r.tris[4].col[0].v[0], 0.25) && near(r.tris[5].col[0].v[0], 0.75), "%s strip: odd triangle 2 1 3", name);
    }
    // a fan of five around the first
    std::vector<V> f{{{0, 0, 0, 1, 0, 0, 0, 1}}};
    for (int i = 0; i < 4; ++i) f.push_back({{0.5f * std::cos(0.5f * i), 0.5f * std::sin(0.5f * i), 0, 1, float(i + 1) / 4, 0, 0, 1}});
    r.reset(), r.imm_pc(5, f);
    check(g_error.empty() && r.tris.size() == 9 && r.tris[3].x == 100 && near(r.tris[7].col[0].v[0], 0.75) && area(&r.tris[0]) * area(&r.tris[6]) > 0,
          "%s fan: %s", name, g_error.c_str());
    // flat RGB of colour 0, Gouraud alpha: lists by the first, strips by the last, fans by the second vertex
    r.reset(), r.w(0x4278, 0xaaa9), r.imm_pc(4, {a, b, c});
    check(r.tris.size() == 3 && col(r.tris[1], 1, 0, 0, 1) && col(r.tris[2], 1, 0, 0, 1), "%s flat: list, first vertex", name);
    r.reset(), r.w(0x4278, 0xaaa9 | 3u << 16), r.imm_pc(6, s);
    check(r.tris.size() == 9 && near(r.tris[3].col[0].v[0], 0.75) && near(r.tris[4].col[0].v[0], 0.75) && near(r.tris[6].col[0].v[0], 1),
          "%s flat: strip, last vertex", name);
    r.reset(), r.w(0x4278, 0xaaa9 | 1u << 16), r.imm_pc(5, f);
    check(r.tris.size() == 9 && near(r.tris[0].col[0].v[0], 0.25) && near(r.tris[8].col[0].v[0], 0.75), "%s flat: fan, second vertex", name);
    r.reset(), r.w(0x4278, 0xaaa8), r.imm_pc(4, {a, b, c});
    check(failed_with("GA_COLOR_CONTROL"), "%s flat: solid fill is not modelled: %s", name, g_error.c_str());
}

// The model's errors for the draw state
void test_errors(emu::Card::Chip chip, const char* name) {
    using V = std::array<float, 8>;
    const std::vector<V> tri{{{0, 0, 0, 1, 1, 0, 0, 1}}, {{0.5f, 0, 0, 1, 1, 0, 0, 1}}, {{0, 0.5f, 0, 1, 1, 0, 0, 1}}};
    auto expect = [&](const char* what, const char* label, const std::function<void(Rig&)>& f) {
        Rig r(chip);
        r.setup_transform();
        f(r);
        r.reset(), r.imm_pc(4, tri);
        check(failed_with(what), "%s errors: %s: %s", name, label, g_error.c_str());
    };
    expect("which was not uploaded", "code beyond the upload", [](Rig& r) { r.w(0x22d0, 3 << 10 | 6 << 20); });
    expect("PVS_NUM_SLOTS 0", "no slots", [](Rig& r) { r.w(0x2080, 0 | 5 << 4 | 4 << 8); });
    expect("PVS_NUM_CNTLRS 6, at most 5", "six controllers", [](Rig& r) { r.w(0x2080, 10 | 6 << 4 | 4 << 8); });
    expect("PVS_NUM_FPUS 0", "no FPUs", [](Rig& r) { r.w(0x2080, 10 | 5 << 4); });
    expect("PVS_NUM_SLOTS 10, at most", "slots for 32 inputs", [](Rig& r) {
        r.elements({el(kF4, 0), el(kF2, 1), el(kF2, 31, true)}, {ext(), ext(sw(0, 1, 4, 5)), ext(sw(0, 1, 4, 5))});
    });
    expect("beyond PVS_MAX_CONST_ADDR 2", "constant beyond MAX_CONST_ADDR", [](Rig& r) { r.w(0x22d4, 2 << 16); });
    expect("which was not uploaded", "constant not uploaded", [](Rig& r) { r.w(0x22d4, 5 | 3 << 16); });
    expect("reads input 1, which no vertex element", "input without element", [](Rig& r) { r.elements({el(kF4, 0), el(kF4, 2, true)}, {ext(), ext()}); });
    expect("output vector 1, VAP_OUT_VTX_FMT_0/1 have 1", "output beyond the format", [](Rig& r) { r.w(0x2090, 1); });
    expect("position written after PVS_XYZW_VALID_INST", "XYZW_VALID_INST", [](Rig& r) { r.w(0x22d0, 1 << 10 | 4 << 20); });
    expect("colour 0 component 3 never written", "colour alpha never written", [](Rig& r) {
        std::vector<uint32_t> c = transform();
        c[16] = pdst(pvssim::VE_ADD, kOut, 1, 7);
        r.program(c, 3, 4, 3);
    });
    expect("VC_SWAP", "VC_SWAP", [](Rig& r) { r.w(0x2140, 2); });
    expect("below 1.0", "guard band 0", [](Rig& r) { r.w(0x2224, 0); });
    expect("clips homogeneous positions only", "clipping of divided positions", [](Rig& r) { r.w(0x20b0, 0x33f); });
    expect("VAP_VTE_CNTL", "VTE reserved bits", [](Rig& r) { r.w(0x221c, 1u << 16), r.w(0x20b0, 0x43f | 1u << 6); });
    expect("VAP_VTX_SIZE 7", "VTX_SIZE", [](Rig& r) { r.w(0x20b4, 7); });
    expect("data type 10 not modelled", "FLOAT_8", [](Rig& r) { r.elements({el(kF8, 0, true)}, {ext()}); });
    Rig r(chip);
    r.setup_transform();
    std::vector<uint32_t> d{4 | 2u << 4 | 3u << 16};
    r.card.packet3(0x35, d.data(), 1);
    check(failed_with("PRIM_WALK 2 in packet 35"), "%s errors: PRIM_WALK: %s", name, g_error.c_str());
    r.reset(), d[0] = 8 | 3u << 4 | 4u << 16, r.card.packet3(0x35, d.data(), 1);
    check(failed_with("primitive type 8 not modelled"), "%s errors: prim 8: %s", name, g_error.c_str());
    r.reset(), d[0] = 13 | 3u << 4 | 6u << 16, r.card.packet3(0x35, d.data(), 1);
    check(failed_with("6 vertices"), "%s errors: quad list of 6: %s", name, g_error.c_str());
    r.reset(), d[0] = 2 | 3u << 4 | 3u << 16, r.card.packet3(0x35, d.data(), 1);
    check(failed_with("3 vertices"), "%s errors: line list of 3: %s", name, g_error.c_str());
    r.reset(), d[0] = 4 | 3u << 4 | 4u << 16, r.card.packet3(0x35, d.data(), 1);
    check(failed_with("4 vertices"), "%s errors: list of 4: %s", name, g_error.c_str());
    r.reset(), r.card.packet3(0x2f, d.data(), 1);
    check(failed_with("3D_LOAD_VBPNTR"), "%s errors: LOAD_VBPNTR: %s", name, g_error.c_str());
    r.reset(), r.elements({el(kF3, 0, false, 1), el(kF4, 1, true)}, {ext(), ext()}), r.imm_pc(4, tri);
    check(failed_with("undefined for its data type"), "%s errors: FLOAT_3 with w selected: %s", name, g_error.c_str());
    r.reset(), r.card.tcl_strict_outputs = false, r.setup_transform();
    {
        std::vector<uint32_t> c = transform();
        c[16] = pdst(pvssim::VE_ADD, kOut, 1, 7);
        r.w(0x2284, 0), r.program(c, 3, 4, 3);
    }
    r.imm_pc(4, tri);
    check(g_error.empty() && r.tris.size() == 3 && std::isnan(r.tris[0].col[0].v[3]), "%s errors: unwritten alpha without the strict check: %s", name, g_error.c_str());
}

bool corner(const Vtx* q, int i, double x, double y) { return near(q[i].x, x) && near(q[i].y, y); }
bool tex(const Vtx& v, uint32_t k, double s, double t, double r) { return near(v.tex[k].v[0], s) && near(v.tex[k].v[1], t) && near(v.tex[k].v[2], r); }
constexpr double kZ24 = 16777215.0;

// GA points (10.7.1): GA_POINT_SIZE, the point size output clamped to GA_POINT_MINMAX, sprite coordinates of GB_ENABLE
// and GA_POINT_S0-T1, clipping of the centre, flat colours, offset of parallelograms
void test_points(emu::Card::Chip chip, const char* name) {
    Rig r(chip);
    r.setup_transform();
    using V = std::array<float, 8>;
    const V p0{{0, 0, 0, 1, 1, 0, 0, 1}};
    // half height 18, half width 30 subpixels of 1/12 around (100, 100); V0 lower left, V2 upper right
    r.w(0x421c, 18 | 30u << 16), r.imm_pc(1, {p0});
    check(g_error.empty() && r.ga.size() == 4 && r.kinds.size() == 1 && r.kinds[0] == 0 && r.tris.empty() && r.card.ga_points == 0, "%s point: %s", name, g_error.c_str());
    if (r.ga.size() == 4)
        check(corner(r.ga.data(), 0, 97.5, 101.5) && corner(r.ga.data(), 1, 102.5, 101.5) && corner(r.ga.data(), 2, 102.5, 98.5) && corner(r.ga.data(), 3, 97.5, 98.5) &&
                  col(r.ga[3], 1, 0, 0, 1) && near(r.ga[0].z, 0.5),
              "%s point: GA_POINT_SIZE corners %g,%g %g,%g", name, r.ga[0].x, r.ga[0].y, r.ga[2].x, r.ga[2].y);
    // a list of three
    r.reset(), r.imm_pc(1, {p0, {{0.5f, 0, 0, 1, 0, 1, 0, 1}}, {{0, 0.5f, 0, 1, 0, 0, 1, 1}}});
    check(g_error.empty() && r.ga.size() == 12 && corner(&r.ga[4], 0, 147.5, 101.5) && corner(&r.ga[8], 2, 102.5, 148.5) && col(r.ga[9], 0, 0, 1, 1),
          "%s point: list of three %s", name, g_error.c_str());
    // flat colours leave each point its own
    r.reset(), r.w(0x4278, 0xaaa9 | 3u << 16), r.imm_pc(1, {p0, {{0.5f, 0, 0, 1, 0, 1, 0, 1}}});
    check(r.ga.size() == 8 && col(r.ga[0], 1, 0, 0, 1) && col(r.ga[4], 0, 1, 0, 1), "%s point: flat colours", name);
    r.w(0x4278, 0xaaaa | 2u << 16);
    // sprite coordinates: (S, T) stuffed into set 0, S0/T0 at the lower left, S1/T1 at the upper right
    r.wf(0x4200, 0.25f), r.wf(0x4204, 0.75f), r.wf(0x4208, 0.5f), r.wf(0x420c, 0.125f);
    r.reset(), r.w(0x4008, 1 | 1u << 16), r.imm_pc(1, {p0});
    check(g_error.empty() && r.ga.size() == 4 && r.card.ntex == 1 && r.card.tex_comps[0] == 2, "%s sprite: (S,T) %s", name, g_error.c_str());
    if (r.ga.size() == 4)
        check(tex(r.ga[0], 0, 0.25, 0.75, 0) && tex(r.ga[1], 0, 0.5, 0.75, 0) && tex(r.ga[2], 0, 0.5, 0.125, 0) && tex(r.ga[3], 0, 0.25, 0.125, 0),
              "%s sprite: corners %g,%g %g,%g", name, r.ga[0].tex[0].v[0], r.ga[0].tex[0].v[1], r.ga[2].tex[0].v[0], r.ga[2].tex[0].v[1]);
    r.reset(), r.w(0x4008, 1 | 2u << 20), r.imm_pc(1, {p0});
    check(g_error.empty() && r.ga.size() == 4 && r.card.ntex == 3 && r.card.tex_comps[2] == 3 && tex(r.ga[2], 2, 0.5, 0.125, 0),
          "%s sprite: (S,T,R) in set 2 %s", name, g_error.c_str());
    r.reset(), r.w(0x4008, 2u << 16), r.imm_pc(1, {p0});
    check(g_error.empty() && r.ga.size() == 4 && tex(r.ga[2], 0, 0, 0, 0), "%s sprite: (S,T,R) without POINT_STUFF_ENABLE is 0 %s", name, g_error.c_str());
    r.reset(), r.w(0x4008, 1u << 16), r.imm_pc(1, {p0});
    check(failed_with("points without POINT_STUFF_ENABLE"), "%s sprite: (S,T) without POINT_STUFF_ENABLE: %s", name, g_error.c_str());
    r.reset(), r.w(0x4008, 1 | 1u << 16), r.imm_pc(4, {p0, {{0.5f, 0, 0, 1, 1, 0, 0, 1}}, {{0, 0.5f, 0, 1, 1, 0, 0, 1}}});
    check(failed_with("stuffed texture coordinates of triangles"), "%s sprite: on a triangle: %s", name, g_error.c_str());
    r.reset(), r.w(0x4008, 4), r.imm_pc(1, {p0});
    check(failed_with("triangle stuffing"), "%s sprite: TRIANGLE_STUFF_ENABLE: %s", name, g_error.c_str());
    r.reset(), r.w(0x4008, 1 | 3u << 16), r.imm_pc(1, {p0});
    check(failed_with("TEX0_SOURCE 3"), "%s sprite: source 3: %s", name, g_error.c_str());
    r.w(0x4008, 0);
    // clipping by the centre: outside x <= w and z >= -w culled, a wide point at the edge drawn whole
    r.reset(), r.w(0x421c, 600 | 600u << 16), r.imm_pc(1, {{{1.5f, 0, 0, 1, 1, 0, 0, 1}}, {{0.875f, 0, 0, 1, 1, 0, 0, 1}}, {{0, 0, -1.5f, 1, 1, 0, 0, 1}}});
    check(g_error.empty() && r.ga.size() == 4 && corner(r.ga.data(), 2, 237.5, 50), "%s point clip: centre %s, %zu corners", name, g_error.c_str(), r.ga.size());
    // user plane x <= 0.5 w in PS_UCP_MODE 0, also with UCP_CULL_ONLY_ENA; the radius modes are not modelled
    r.upload(r.card.pvs_clip_start() + 2, {fb(-1), fb(0), fb(0), fb(0.5f)}, false);
    const V in{{0.4f, 0, 0, 1, 1, 0, 0, 1}}, out{{0.6f, 0, 0, 1, 1, 0, 0, 1}};
    r.reset(), r.w(0x221c, 4), r.imm_pc(1, {in, out});
    check(g_error.empty() && r.ga.size() == 4 && near((r.ga[0].x + r.ga[2].x) / 2, 140), "%s point clip: user plane %s", name, g_error.c_str());
    r.reset(), r.w(0x221c, 4 | 1u << 17), r.imm_pc(1, {in, out});
    check(g_error.empty() && r.ga.size() == 4, "%s point clip: user plane, cull only %s", name, g_error.c_str());
    r.reset(), r.w(0x221c, 4 | 3u << 14), r.imm_pc(1, {in});
    check(failed_with("PS_UCP_MODE 3 not modelled"), "%s point clip: PS_UCP_MODE 3 with a user plane: %s", name, g_error.c_str());
    r.reset(), r.w(0x221c, 3u << 14), r.imm_pc(1, {out});
    check(g_error.empty() && r.ga.size() == 4, "%s point clip: PS_UCP_MODE 3 without user planes %s", name, g_error.c_str());
    r.w(0x221c, 0), r.w(0x421c, 18 | 30u << 16);
    // offset: parallelograms only with PARA_ENABLE and FRONT_ENABLE, the front offset
    r.wf(0x42a8, 1048576), r.wf(0x42b0, 2097152);
    for (uint32_t en = 0; en < 8; ++en) {
        r.reset(), r.w(0x42b4, en), r.imm_pc(1, {p0});
        const double want = 0.5 + ((en & 5) == 5 ? 1048576 / kZ24 : 0);
        check(g_error.empty() && r.ga.size() == 4 && near(r.ga[0].z, want, 1e-12) && near(r.ga[2].z, want, 1e-12), "%s point offset: SU_POLY_OFFSET_ENABLE %u z %.12g", name, en,
              r.ga.empty() ? 0.0 : r.ga[0].z);
    }
    r.w(0x42b4, 0);
    // the point size output: a diameter in pixels to a radius in subpixels, clamped to GA_POINT_MINMAX
    Rig s(chip);
    s.setup_psize();
    auto psz = [&](float size) {
        s.reset(), s.imm_f(1, {{0, 0, 0, 1, 1, 0, 0, 1, size}});
        return s.ga.size() == 4 ? s.ga[2].x - 100 : -1.0;
    };
    s.w(0x4230, 0xffffu << 16), s.w(0x421c, 0x10001);
    check(near(psz(3), 1.5) && g_error.empty() && near(s.ga[2].y, 98.5), "%s point size: 3 pixels, GA_POINT_SIZE ignored %s %g", name, g_error.c_str(), psz(3));
    check(near(psz(2.6f), 15 / 12.0), "%s point size: 2.6 truncated to 15 subpixels %g", name, psz(2.6f));
    s.w(0x428c, 1);
    check(near(psz(2.6f), 16 / 12.0), "%s point size: 2.6 rounded to 16 subpixels with GEOMETRY_ROUND %g", name, psz(2.6f));
    s.w(0x428c, 0), s.w(0x4230, 6 | 48u << 16);
    check(near(psz(10), 4) && near(psz(0.5f), 0.5) && near(psz(-3), 0.5) && near(psz(5), 2.5), "%s point size: MINMAX clamp %g %g %g", name, psz(10), psz(0.5f), psz(5));
    s.w(0x4230, 50 | 10u << 16), psz(3);
    check(failed_with("MIN_SIZE above MAX_SIZE"), "%s point size: MIN above MAX: %s", name, g_error.c_str());
    s.w(0x4230, 0xffffu << 16);
    {
        std::vector<uint32_t> c;
        for (uint32_t k = 0; k < 4; ++k) ins(c, pdst(pvssim::VE_DOT_PRODUCT, kOut, 0, 1u << k), psrc(kIn, 0), psrc(kConst, k));
        mov(c, kOut, 1, psrc(kIn, 2), 2), mov(c, kOut, 2, psrc(kIn, 1));
        s.w(0x2284, 0), s.program(c, 3, 5, 3);
    }
    psz(3);
    check(failed_with("point size output never written"), "%s point size: x never written: %s", name, g_error.c_str());
}

// GA lines: GA_LINE_CNTL width and END_TYPE, lists, strips, loops, stipple accumulation and line texture stuffing,
// clipping, flat colours, SORT, offset of parallelograms
void test_lines(emu::Card::Chip chip, const char* name) {
    Rig r(chip);
    r.setup_transform();
    using V = std::array<float, 8>;
    // A (50, 100) red, B (150, 125) green, C (75, 175) blue, D (110, 180)
    const V a{{-0.5f, 0, 0, 1, 1, 0, 0, 1}}, b{{0.5f, 0.25f, 0, 1, 0, 1, 0, 1}}, c{{-0.25f, 0.75f, 0, 1, 0, 0, 1, 1}}, d{{0.1f, 0.8f, 0, 1, 1, 1, 1, 1}};
    r.w(0x4234, 6 | 2u << 16), r.imm_pc(2, {a, b});
    check(g_error.empty() && r.ga.size() == 4 && r.kinds.size() == 1 && r.kinds[0] == 1, "%s line: %s", name, g_error.c_str());
    const Vtx* q = r.ga.data();
    if (r.ga.size() == 4)
        check(corner(q, 0, 50, 99.5) && corner(q, 1, 50, 100.5) && corner(q, 2, 150, 125.5) && corner(q, 3, 150, 124.5) && col(q[1], 1, 0, 0, 1) && col(q[3], 0, 1, 0, 1),
              "%s line: square ends, x major %g,%g %g,%g", name, q[0].x, q[0].y, q[2].x, q[2].y);
    r.reset(), r.w(0x4234, 6), r.imm_pc(2, {a, b}), q = r.ga.data();
    check(r.ga.size() == 4 && corner(q, 0, 49.5, 100) && corner(q, 1, 50.5, 100) && corner(q, 2, 150.5, 125) && corner(q, 3, 149.5, 125), "%s line: horizontal ends", name);
    r.reset(), r.w(0x4234, 18 | 1u << 16), r.imm_pc(2, {a, b}), q = r.ga.data();
    check(r.ga.size() == 4 && corner(q, 0, 50, 98.5) && corner(q, 2, 150, 126.5), "%s line: vertical ends, half width 1.5", name);
    r.reset(), r.w(0x4234, 6 | 2u << 16), r.imm_pc(2, {a, c}), q = r.ga.data();
    check(r.ga.size() == 4 && corner(q, 0, 49.5, 100) && corner(q, 2, 75.5, 175), "%s line: square ends, y major", name);
    r.reset(), r.w(0x4234, 6 | 3u << 16), r.imm_pc(2, {a, d}), q = r.ga.data();
    check(r.ga.size() == 4 && corner(q, 0, 50.4, 99.7) && corner(q, 1, 49.6, 100.3) && corner(q, 2, 109.6, 180.3) && corner(q, 3, 110.4, 179.7),
          "%s line: computed ends %g,%g", name, r.ga.empty() ? 0.0 : q[0].x, r.ga.empty() ? 0.0 : q[0].y);
    // strips, loops, lists
    r.w(0x4234, 6 | 2u << 16);
    r.reset(), r.imm_pc(3, {a, b, c}), q = r.ga.data();
    check(g_error.empty() && r.ga.size() == 8 && corner(q, 4, 150, 124.5) && corner(q, 6, 75, 175.5), "%s line: strip %s", name, g_error.c_str());
    r.reset(), r.imm_pc(12, {a, b, c}), q = r.ga.data();
    check(g_error.empty() && r.ga.size() == 12 && corner(q, 8, 74.5, 175) && corner(q, 10, 50.5, 100) && col(q[8], 0, 0, 1, 1) && col(q[10], 1, 0, 0, 1),
          "%s line: loop closes C to A %s", name, g_error.c_str());
    r.reset(), r.imm_pc(12, {a, b});
    check(g_error.empty() && r.ga.size() == 8 && corner(r.ga.data(), 6, 50, 100.5), "%s line: loop of two %s", name, g_error.c_str());
    r.reset(), r.imm_pc(2, {a, b, b, c});
    check(g_error.empty() && r.ga.size() == 8 && corner(r.ga.data(), 6, 75, 175.5), "%s line: list of four %s", name, g_error.c_str());
    r.reset(), r.imm_pc(3, {a});
    check(g_error.empty() && r.ga.empty(), "%s line: strip of one vertex draws nothing %s", name, g_error.c_str());
    // flat: FIRST takes the first end, the other modes the second
    r.reset(), r.w(0x4278, 0xaaa9), r.imm_pc(2, {a, b});
    check(r.ga.size() == 4 && col(r.ga[2], 1, 0, 0, 1), "%s line: flat, first end", name);
    r.reset(), r.w(0x4278, 0xaaa9 | 3u << 16), r.imm_pc(2, {a, b});
    check(r.ga.size() == 4 && col(r.ga[0], 0, 1, 0, 1), "%s line: flat, last end", name);
    r.reset(), r.w(0x4278, 0xaaa9 | 1u << 16), r.imm_pc(3, {a, b, c});
    check(r.ga.size() == 8 && col(r.ga[0], 0, 1, 0, 1) && col(r.ga[4], 0, 0, 1, 1), "%s line: flat strip, second end", name);
    r.w(0x4278, 0xaaaa | 2u << 16);
    // stipple: T counts subpixels along the major axis times STIPPLE_SCALE, S runs from GA_LINE_S0 to S1 across
    r.wf(0x4264, 0.125f), r.wf(0x4268, 0.875f), r.w(0x4008, 2 | 2u << 16), r.w(0x4260, 0);
    auto stipple = [&](float scale, uint32_t reset) { r.w(0x4238, (fb(scale) & ~3u) | reset); };
    stipple(0.25f, 1);
    r.reset(), r.imm_pc(2, {a, b}), q = r.ga.data();
    check(g_error.empty() && r.ga.size() == 4 && r.card.tex_comps[0] == 3 && r.card.ntex == 1, "%s stipple: %s", name, g_error.c_str());
    if (r.ga.size() == 4)
        check(tex(q[0], 0, 0.125, 0, 1) && tex(q[1], 0, 0.875, 0, 1) && tex(q[2], 0, 0.875, 300, 1) && tex(q[3], 0, 0.125, 300, 1) && r.card.R(0x4260) == 1200,
              "%s stipple: 1200 subpixels of scale 0.25: %g %g, value %u", name, q[2].tex[0].v[0], q[2].tex[0].v[1], r.card.R(0x4260));
    r.reset(), r.imm_pc(3, {a, b, c}), q = r.ga.data();
    check(r.ga.size() == 8 && tex(q[4], 0, 0.125, 0, 1) && tex(q[6], 0, 0.875, 225, 1) && r.card.R(0x4260) == 900, "%s stipple: reset per line", name);
    stipple(0.25f, 0), r.w(0x4260, 0);
    r.reset(), r.imm_pc(3, {a, b, c}), q = r.ga.data();
    check(r.ga.size() == 8 && near(q[4].tex[0].v[1], 300) && near(q[6].tex[0].v[1], 525) && r.card.R(0x4260) == 2100, "%s stipple: no reset in a strip", name);
    r.reset(), r.imm_pc(2, {a, b}), q = r.ga.data();
    check(r.ga.size() == 4 && near(q[0].tex[0].v[1], 525) && near(q[2].tex[0].v[1], 825), "%s stipple: no reset across packets", name);
    r.w(0x4260, 100), r.reset(), r.imm_pc(2, {a, b}), q = r.ga.data();
    check(r.ga.size() == 4 && near(q[0].tex[0].v[1], 25) && near(q[2].tex[0].v[1], 325), "%s stipple: STIPPLE_VALUE written by the driver", name);
    stipple(0.25f, 2), r.w(0x4260, 77);
    r.reset(), r.imm_pc(3, {a, b, c}), q = r.ga.data();
    check(r.ga.size() == 8 && near(q[0].tex[0].v[1], 0) && near(q[4].tex[0].v[1], 300) && near(q[6].tex[0].v[1], 525), "%s stipple: reset per packet", name);
    stipple(0.0625f, 1);
    r.reset(), r.imm_pc(2, {a, b});
    check(r.ga.size() == 4 && near(r.ga[2].tex[0].v[1], 75), "%s stipple: scale 1/16", name);
    r.w(0x4238, fb(1.0f + 0x1p-22f)); // the low bits of the float are LINE_RESET 2
    r.reset(), r.imm_pc(2, {a, b});
    check(r.ga.size() == 4 && near(r.ga[2].tex[0].v[1], 1200, 1e-9), "%s stipple: STIPPLE_SCALE truncated to 30 bits %.9g", name, r.ga.empty() ? 0.0 : r.ga[2].tex[0].v[1]);
    stipple(0.25f, 0), r.w(0x4260, 0xffffff - 99);
    r.reset(), r.imm_pc(2, {a, b});
    check(r.card.R(0x4260) == 1100, "%s stipple: 24-bit accumulator wraps, %u", name, r.card.R(0x4260));
    r.w(0x4008, 2u << 16), r.w(0x4260, 0);
    r.reset(), r.imm_pc(2, {a, b});
    check(g_error.empty() && r.ga.size() == 4 && tex(r.ga[2], 0, 0, 0, 1) && r.card.R(0x4260) == 1200, "%s stipple: without LINE_STUFF_ENABLE (0, 0, 1), accumulated %s", name,
          g_error.c_str());
    r.reset(), r.w(0x4008, 2 | 1u << 16), r.imm_pc(2, {a, b});
    check(failed_with("TEX0_SOURCE (S,T) on lines"), "%s stipple: (S,T) on lines: %s", name, g_error.c_str());
    r.reset(), r.w(0x4008, 2 | 2u << 16), r.w(0x2094, 2), r.imm_pc(2, {a, b});
    check(failed_with("stuffs a set VAP_OUT_VTX_FMT_1 has"), "%s stipple: stuffed set with a VAP output: %s", name, g_error.c_str());
    r.w(0x2094, 0), r.w(0x4008, 0), r.w(0x4238, 0), r.reset(), r.imm_pc(2, {a, b, a, b});
    check(g_error.empty() && r.ga.size() == 8, "%s stipple: off %s", name, g_error.c_str());
    r.reset(), r.w(0x4238, 3), r.imm_pc(2, {a, b});
    check(failed_with("LINE_RESET 3"), "%s stipple: LINE_RESET 3: %s", name, g_error.c_str());
    r.w(0x4238, 0);
    // clipping at x <= w with the colour of the cut, beyond the discard band, at a user plane, cull only
    r.reset(), r.imm_pc(2, {{{0, 0, 0, 1, 1, 0, 0, 1}}, {{2, 0, 0, 1, 0, 1, 0, 1}}}), q = r.ga.data();
    check(g_error.empty() && r.ga.size() == 4 && corner(q, 2, 200, 100.5) && col(q[2], 0.5, 0.5, 0, 1) && r.card.tcl_clipped > 0, "%s line clip: x = w %s", name, g_error.c_str());
    const uint64_t culled = r.card.tcl_culled;
    r.reset(), r.imm_pc(2, {{{1.5f, 0, 0, 1, 1, 0, 0, 1}}, {{2, 0.5f, 0, 1, 0, 1, 0, 1}}});
    check(g_error.empty() && r.ga.empty() && r.card.tcl_culled == culled + 1, "%s line clip: outside %s", name, g_error.c_str());
    r.upload(r.card.pvs_clip_start() + 2, {fb(-1), fb(0), fb(0), fb(0.5f)}, false);
    const V u0{{0, 0, 0, 1, 1, 0, 0, 1}}, u1{{1, 0, 0, 1, 1, 0, 0, 1}};
    r.reset(), r.w(0x221c, 4), r.imm_pc(2, {u0, u1});
    check(g_error.empty() && r.ga.size() == 4 && corner(r.ga.data(), 2, 150, 100.5), "%s line clip: user plane %s", name, g_error.c_str());
    r.reset(), r.w(0x221c, 4 | 1u << 17), r.imm_pc(2, {u0, u1});
    check(g_error.empty() && r.ga.size() == 4 && corner(r.ga.data(), 2, 200, 100.5), "%s line clip: user plane, cull only %s", name, g_error.c_str());
    r.reset(), r.imm_pc(2, {{{0.6f, 0, 0, 1, 1, 0, 0, 1}}, {{0.9f, 0, 0, 1, 1, 0, 0, 1}}});
    check(g_error.empty() && r.ga.empty(), "%s line clip: outside the user plane, cull only %s", name, g_error.c_str());
    r.w(0x221c, 0);
    // stipple of a clipped line counts from where it was cut
    r.w(0x4008, 2 | 2u << 16), stipple(0.25f, 1);
    r.reset(), r.imm_pc(2, {{{-2, 0, 0, 1, 1, 0, 0, 1}}, {{0, 0, 0, 1, 1, 0, 0, 1}}});
    check(r.ga.size() == 4 && near(r.ga[0].x, 0) && near(r.ga[2].tex[0].v[1], 300), "%s line clip: stipple of the clipped segment", name);
    r.w(0x4008, 0), r.w(0x4238, 0);
    // SORT (R520 and up): V0 is the end of smaller x
    r.reset(), r.w(0x4234, 6 | 2u << 16 | 1u << 18), r.imm_pc(2, {b, a});
    if (chip >= emu::Card::kRv515) check(g_error.empty() && r.ga.size() == 4 && corner(r.ga.data(), 0, 50, 99.5), "%s line: SORT %s", name, g_error.c_str());
    else check(failed_with("GA_LINE_CNTL"), "%s line: SORT before the R520: %s", name, g_error.c_str());
    r.w(0x4234, 6 | 2u << 16);
    r.reset(), r.imm_pc(2, {b, a});
    check(r.ga.size() == 4 && corner(r.ga.data(), 0, 150, 124.5), "%s line: unsorted keeps the order", name);
    // offset: PARA_ENABLE and FRONT_ENABLE, the slope of the parallelogram: dz/dx 0.005 a pixel
    const V z0{{-0.5f, 0, -0.5f, 1, 1, 0, 0, 1}}, z1{{0.5f, 0, 0.5f, 1, 1, 0, 0, 1}};
    r.wf(0x42a4, 2), r.wf(0x42a8, 0), r.wf(0x42ac, 7), r.wf(0x42b0, 0);
    r.reset(), r.w(0x42b4, 5), r.imm_pc(2, {z0, z1});
    check(r.ga.size() == 4 && near(r.ga[0].z, 0.25 + 2 * 0.005 / 12, 1e-12) && near(r.ga[2].z, 0.75 + 2 * 0.005 / 12, 1e-12), "%s line offset: PARA %.12g", name,
          r.ga.empty() ? 0.0 : r.ga[0].z);
    r.reset(), r.w(0x42b4, 3), r.imm_pc(2, {z0, z1});
    check(r.ga.size() == 4 && near(r.ga[0].z, 0.25, 1e-12), "%s line offset: none without PARA", name);
    r.w(0x42b4, 0);
}

// GA_POLY_MODE: front and back types after facing, culling, edge flags of clipped triangles, offset and flat colours
void test_polymode(emu::Card::Chip chip, const char* name) {
    Rig r(chip);
    r.setup_transform();
    using V = std::array<float, 8>;
    // A (100, 100) red, B (100, 150) green, C (150, 100) blue: negative area, back-facing with FACE 0
    const V a{{0, 0, 0, 1, 1, 0, 0, 1}}, b{{0, 0.5f, 0, 1, 0, 1, 0, 1}}, c{{0.5f, 0, 0, 1, 0, 0, 1, 1}};
    r.w(0x421c, 6 | 6u << 16), r.w(0x4234, 6 | 2u << 16);
    r.reset(), r.w(0x4288, 1 | 1u << 4 | 0u << 7), r.imm_pc(4, {a, b, c});
    check(g_error.empty() && r.ga.size() == 12 && r.tris.empty() && r.kinds.size() == 3 && r.kinds[0] == 0, "%s poly mode: back as points %s", name, g_error.c_str());
    if (r.ga.size() == 12)
        check(corner(r.ga.data(), 0, 99.5, 100.5) && corner(&r.ga[4], 0, 99.5, 150.5) && corner(&r.ga[8], 2, 150.5, 99.5) && col(r.ga[4], 0, 1, 0, 1),
              "%s poly mode: points at A, B, C", name);
    r.reset(), r.w(0x42b8, 4), r.imm_pc(4, {a, b, c});
    check(g_error.empty() && r.ga.size() == 12 && r.kinds.size() == 3 && r.kinds[2] == 1, "%s poly mode: front (FACE 1) as lines %s", name, g_error.c_str());
    if (r.ga.size() == 12)
        check(corner(r.ga.data(), 0, 99.5, 100) && corner(r.ga.data(), 2, 100.5, 150) && corner(&r.ga[4], 0, 100, 149.5) && corner(&r.ga[8], 2, 100, 100.5),
              "%s poly mode: lines A-B, B-C, C-A", name);
    r.reset(), r.w(0x42b8, 0), r.w(0x4288, 1 | 1u << 4 | 2u << 7), r.imm_pc(4, {a, b, c});
    check(g_error.empty() && r.ga.empty() && r.tris.size() == 3, "%s poly mode: back as triangles %s", name, g_error.c_str());
    r.reset(), r.w(0x4288, 0 | 1u << 4 | 0u << 7), r.imm_pc(4, {a, b, c});
    check(g_error.empty() && r.ga.empty() && r.tris.size() == 3, "%s poly mode: disabled draws triangles %s", name, g_error.c_str());
    // culling by the facing of the triangle
    r.w(0x4288, 1 | 1u << 4 | 0u << 7);
    r.reset(), r.w(0x42b8, 2), r.imm_pc(4, {a, b, c});
    check(g_error.empty() && r.ga.empty(), "%s poly mode: back culled %s", name, g_error.c_str());
    r.reset(), r.w(0x42b8, 1), r.imm_pc(4, {a, b, c});
    check(g_error.empty() && r.ga.size() == 12 && r.kinds[0] == 0, "%s poly mode: front culled, back drawn %s", name, g_error.c_str());
    r.reset(), r.w(0x42b8, 4 | 1), r.imm_pc(4, {a, b, c});
    check(g_error.empty() && r.ga.empty(), "%s poly mode: front culled with FACE 1 %s", name, g_error.c_str());
    r.w(0x42b8, 0);
    // flat: the provoking vertex's colour on all points
    r.reset(), r.w(0x4278, 0xaaa9), r.imm_pc(4, {a, b, c});
    check(r.ga.size() == 12 && col(r.ga[4], 1, 0, 0, 1) && col(r.ga[8], 1, 0, 0, 1), "%s poly mode: flat points", name);
    r.w(0x4278, 0xaaaa | 2u << 16);
    // a clipped front triangle A P1 P2 C: the edge along x = w and its first vertex only with BOUNDARY_EDGE_FLAG_ENA
    const V ca{{0, 0, 0, 1, 1, 0, 0, 1}}, cb{{2, 0, 0, 1, 0, 1, 0, 1}}, cc{{0, 1, 0, 1, 0, 0, 1, 1}};
    r.w(0x4288, 1 | 1u << 4 | 1u << 7);
    r.reset(), r.imm_pc(4, {ca, cb, cc});
    check(g_error.empty() && r.ga.size() == 12 && corner(r.ga.data(), 2, 200, 100.5) && corner(&r.ga[4], 0, 200, 149.5), "%s poly mode: clipped lines %s, %zu", name, g_error.c_str(),
          r.ga.size());
    r.reset(), r.w(0x221c, 1u << 18), r.imm_pc(4, {ca, cb, cc});
    check(g_error.empty() && r.ga.size() == 16 && corner(&r.ga[4], 0, 199.5, 100) && corner(&r.ga[4], 2, 200.5, 150), "%s poly mode: boundary edge %s, %zu", name,
          g_error.c_str(), r.ga.size());
    r.w(0x4288, 1 | 0u << 4 | 0u << 7);
    r.reset(), r.w(0x221c, 0), r.imm_pc(4, {ca, cb, cc});
    check(g_error.empty() && r.ga.size() == 12 && corner(&r.ga[4], 0, 199.5, 150.5), "%s poly mode: clipped points %s", name, g_error.c_str());
    r.reset(), r.w(0x221c, 1u << 18), r.imm_pc(4, {ca, cb, cc});
    check(g_error.empty() && r.ga.size() == 16 && corner(&r.ga[4], 0, 199.5, 100.5), "%s poly mode: boundary vertex %s", name, g_error.c_str());
    r.w(0x221c, 0);
    // offset: the triangle's facing; PARA_ENABLE makes the parallelograms front
    r.w(0x4288, 1 | 1u << 4 | 0u << 7), r.wf(0x42a8, 1048576), r.wf(0x42b0, 2097152);
    const double off_front = 1048576 / kZ24, off_back = 2097152 / kZ24;
    const struct {
        uint32_t en;
        double dz;
    } offs[] = {{2, off_back}, {1, 0}, {2 | 4, 0}, {1 | 4, off_front}, {3, off_back}};
    for (const auto& o : offs) {
        r.reset(), r.w(0x42b4, o.en), r.imm_pc(4, {a, b, c});
        check(r.ga.size() == 12 && near(r.ga[5].z, 0.5 + o.dz, 1e-12), "%s poly mode offset: SU_POLY_OFFSET_ENABLE %u z %.12g", name, o.en, r.ga.size() == 12 ? r.ga[5].z : 0.0);
    }
    r.w(0x42b4, 0);
    // reserved values
    r.reset(), r.w(0x4288, 2), r.imm_pc(4, {a, b, c});
    check(failed_with("GA_POLY_MODE"), "%s poly mode: POLY_MODE 2: %s", name, g_error.c_str());
    r.reset(), r.w(0x4288, 1 | 3u << 4), r.imm_pc(4, {a, b, c});
    check(failed_with("GA_POLY_MODE"), "%s poly mode: FRONT_PTYPE 3: %s", name, g_error.c_str());
}

// SU polygon offset of filled triangles: scale times the slope per subpixel plus offset, in the 24-bit depth range
void test_offset(emu::Card::Chip chip, const char* name) {
    Rig r(chip);
    r.setup_transform();
    using V = std::array<float, 8>;
    // A (100, 100, 0.25), B (150, 100, 0.75), C (100, 150, 0.25): front, dz/dx 0.01 a pixel, dz/dy 0
    const V a{{0, 0, -0.5f, 1, 1, 0, 0, 1}}, b{{0.5f, 0, 0.5f, 1, 1, 0, 0, 1}}, c{{0, 0.5f, -0.5f, 1, 1, 0, 0, 1}};
    auto dz = [&](const std::vector<V>& t, double z0) {
        r.reset(), r.imm_pc(4, t);
        return r.tris.size() == 3 ? r.tris[0].z - z0 : -1.0;
    };
    r.wf(0x42a4, 1), r.wf(0x42a8, 0), r.wf(0x42ac, 5), r.wf(0x42b0, 4096);
    check(near(dz({a, b, c}, 0.25), 0, 1e-15) && g_error.empty(), "%s offset: disabled %s", name, g_error.c_str());
    r.w(0x42b4, 1);
    check(near(dz({a, b, c}, 0.25), 0.01 / 12, 1e-12) && near(r.tris[1].z, 0.75 + 0.01 / 12, 1e-12), "%s offset: front slope, scale 1: %.12g", name, dz({a, b, c}, 0.25));
    r.wf(0x42a4, 2), r.wf(0x42a8, 256);
    check(near(dz({a, b, c}, 0.25), 0.02 / 12 + 256 / kZ24, 1e-12), "%s offset: scale 2, offset 256: %.12g", name, dz({a, b, c}, 0.25));
    const V ya{{0, 0, -0.5f, 1, 1, 0, 0, 1}}, yb{{0.5f, 0, -0.5f, 1, 1, 0, 0, 1}}, yc{{0, 0.5f, 0.5f, 1, 1, 0, 0, 1}};
    check(near(dz({ya, yb, yc}, 0.25), 0.02 / 12 + 256 / kZ24, 1e-12), "%s offset: dz/dy slope: %.12g", name, dz({ya, yb, yc}, 0.25));
    check(near(dz({a, c, b}, 0.25), 0, 1e-15), "%s offset: back-facing without BACK_ENABLE", name);
    r.w(0x42b4, 2);
    check(near(dz({a, c, b}, 0.25), 5 * 0.01 / 12 + 4096 / kZ24, 1e-12) && near(dz({a, b, c}, 0.25), 0, 1e-15), "%s offset: back values only on back faces %.12g", name,
          dz({a, c, b}, 0.25));
    r.w(0x42b4, 4);
    check(near(dz({a, b, c}, 0.25), 0, 1e-15), "%s offset: PARA_ENABLE alone leaves triangles", name);
    // 1/16 subpixels: the slope per subpixel shrinks
    r.w(0x42b4, 1), r.wf(0x42a4, 1), r.wf(0x42a8, 0), r.w(0x4018, 1u << 16);
    check(near(dz({a, b, c}, 0.25), 0.01 / 16, 1e-12), "%s offset: 1/16 subpixels %.12g", name, dz({a, b, c}, 0.25));
    r.w(0x4018, 0), r.w(0x42b4, 8), r.reset(), r.imm_pc(4, {a, b, c});
    check(failed_with("SU_POLY_OFFSET_ENABLE"), "%s offset: reserved bits: %s", name, g_error.c_str());
}

// Two-sided colours: back-facing triangles take colours 2 and 3 for 0 and 1; points, lines and fronts colours 0 and 1
void test_two_sided(emu::Card::Chip chip, const char* name) {
    Rig r(chip);
    r.setup_colors(4);
    auto v = [](float x, float y, float k) {
        return std::vector<float>{x, y, 0, 1, 1, 0, 0, k, 0, 1, 0, 1, 0, 0, 1, k, 1, 1, 0, 1};
    };
    // A (100, 100), C (150, 100), B (100, 150): positive area, front with FACE 0
    const auto a = v(0, 0, 1), b = v(0, 0.5f, 0.5f), c = v(0.5f, 0, 0.25f);
    r.imm_f(4, {a, c, b});
    check(g_error.empty() && r.tris.size() == 3 && r.card.ncol == 2 && r.card.ga_vcol == 4, "%s two-sided: %s, %u colours to the RS", name, g_error.c_str(), r.card.ncol);
    if (r.tris.size() == 3)
        check(col(r.tris[0], 1, 0, 0, 1) && near(r.tris[0].col[1].v[1], 1) && near(r.tris[2].col[0].v[3], 0.5), "%s two-sided: front takes colours 0 and 1", name);
    r.reset(), r.imm_f(4, {a, b, c});
    check(r.tris.size() == 3 && col(r.tris[0], 0, 0, 1, 1) && near(r.tris[0].col[1].v[0], 1) && near(r.tris[0].col[1].v[1], 1) && near(r.tris[1].col[0].v[3], 0.5),
          "%s two-sided: back takes colours 2 and 3", name);
    r.reset(), r.w(0x42b8, 4), r.imm_f(4, {a, c, b});
    check(r.tris.size() == 3 && col(r.tris[0], 0, 0, 1, 1), "%s two-sided: back with FACE 1", name);
    r.w(0x42b8, 0);
    // flat: the selected colour follows the shading field of colour 2
    r.reset(), r.w(0x4278, 0x5555), r.imm_f(4, {a, b, c});
    check(r.tris.size() == 3 && near(r.tris[1].col[0].v[3], 1) && near(r.tris[2].col[0].v[3], 1), "%s two-sided: flat back colour of the provoking vertex", name);
    r.reset(), r.w(0x4278, 0xaaa5), r.imm_f(4, {a, b, c});
    check(r.tris.size() == 3 && near(r.tris[1].col[0].v[3], 0.5), "%s two-sided: flat colour 0, Gouraud colour 2 on a back face", name);
    r.w(0x4278, 0xaaaa | 2u << 16);
    // points and lines are front; poly-mode lines of a back triangle back
    r.reset(), r.imm_f(1, {a}), r.imm_f(2, {a, b});
    check(g_error.empty() && r.ga.size() == 8 && col(r.ga[0], 1, 0, 0, 1) && col(r.ga[4], 1, 0, 0, 1), "%s two-sided: points and lines front %s", name, g_error.c_str());
    r.reset(), r.w(0x4288, 1 | 2u << 4 | 1u << 7), r.imm_f(4, {a, b, c});
    check(r.ga.size() == 12 && col(r.ga[0], 0, 0, 1, 1) && near(r.ga[0].col[1].v[0], 1), "%s two-sided: poly-mode lines of a back face", name);
    r.w(0x4288, 0);
    // three colours: colour 2 is the back of colour 0, colour 1 has none
    Rig t(chip);
    t.setup_colors(3);
    auto v3 = [](float x, float y) { return std::vector<float>{x, y, 0, 1, 1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1}; };
    t.imm_f(4, {v3(0, 0), v3(0, 0.5f), v3(0.5f, 0)});
    check(g_error.empty() && t.tris.size() == 3 && t.card.ncol == 2 && col(t.tris[0], 0, 0, 1, 1) && near(t.tris[0].col[1].v[1], 1), "%s two-sided: three colours %s", name,
          g_error.c_str());
}

// One triangle through the rasterizer into a colour buffer: the TCL vertices as the RS and US take them (RV350)
void test_raster() {
    Rig r(emu::Card::kRv350, false);
    r.setup_transform();
    r.wf(0x2098, 32), r.wf(0x209c, 32), r.wf(0x20a0, 32), r.wf(0x20a4, 32);
    r.w(0x4300, 1u << 7 | 1u << 18), r.w(0x4304, 0), r.w(0x4310, 0), r.w(0x4330, 1u << 14);
    r.w(0x4600, 0), r.w(0x4604, 0), r.w(0x4608, 0), r.w(0x461c, 1u << 22);
    // t0 to all components of render target A: RGB t0.rgb * 1 + 0, alpha t0.a * 1 + 0
    r.w(0x46c0, 7u << 26), r.w(0x47c0, 1u << 24), r.w(0x48c0, 0 | 21u << 7 | 20u << 14), r.w(0x49c0, 9 | 17u << 7 | 16u << 14);
    r.w(0x46a4, 3u << 8 | 2u << 10 | 1u << 12), r.w(0x46b4, 0);
    const uint32_t cb = r.card.base + 0x10000;
    r.w(0x4e28, cb), r.w(0x4e38, 64 | 6u << 21), r.w(0x4e0c, 15);
    r.w(0x43e0, 1440 | 1440u << 13), r.w(0x43e4, (1440 + 63) | (1440u + 63) << 13);
    r.imm_pc(4, {{{-1, -1, 0, 1, 1, 0, 0, 1}}, {{1, -1, 0, 1, 1, 0, 0, 1}}, {{-1, 1, 0, 1, 1, 0, 0, 1}}});
    auto pixel = [&](int x, int y) { return r.card.load(cb + uint64_t(y) * 256 + uint64_t(x) * 4, 4); };
    check(g_error.empty() && r.card.triangles == 1, "raster: %s", g_error.c_str());
    check(pixel(5, 5) == 0xffff0000u && pixel(60, 60) == 0, "raster: pixels %08x %08x", pixel(5, 5), pixel(60, 60));
}

// Points, lines and offset through the rasterizer (RV350): a colour buffer of 64 x 64 at 32 + 32 x, depth below it
struct RasterRig : Rig {
    uint32_t cb;
    RasterRig() : Rig(emu::Card::kRv350, false), cb(card.base + 0x10000) {
        setup_transform();
        wf(0x2098, 32), wf(0x209c, 32), wf(0x20a0, 32), wf(0x20a4, 32);
        w(0x4300, 1u << 7 | 1u << 18), w(0x4304, 0), w(0x4310, 0), w(0x4330, 1u << 14);
        w(0x4600, 0), w(0x4604, 0), w(0x4608, 0), w(0x461c, 1u << 22);
        // t0 to all components of render target A
        w(0x46c0, 7u << 26), w(0x47c0, 1u << 24), w(0x48c0, 0 | 21u << 7 | 20u << 14), w(0x49c0, 9 | 17u << 7 | 16u << 14);
        w(0x46a4, 3u << 8 | 2u << 10 | 1u << 12), w(0x46b4, 0);
        w(0x4e28, cb), w(0x4e38, 64 | 6u << 21), w(0x4e0c, 15);
        w(0x43e0, 1440 | 1440u << 13), w(0x43e4, (1440 + 63) | (1440u + 63) << 13);
    }
    uint32_t pixel(int x, int y) { return card.load(cb + uint64_t(y) * 256 + uint64_t(x) * 4, 4); }
    static float cx(double x) { return static_cast<float>((x - 32) / 32); }
};

void test_raster_prims() {
    // a sprite of half size 8 around (16, 16), S 0 to 1 left to right, T 1 at the bottom to 0 at the top, to t0
    {
        RasterRig r;
        r.w(0x4300, 2 | 1u << 7 | 1u << 18), r.w(0x4310, 0 | 1u << 16 | 4u << 19 | 5u << 22), r.w(0x4330, 1u << 3);
        r.w(0x4008, 1 | 1u << 16), r.w(0x421c, 96 | 96u << 16), r.wf(0x4200, 0), r.wf(0x4204, 1), r.wf(0x4208, 1), r.wf(0x420c, 0);
        r.imm_pc(1, {{{RasterRig::cx(16), RasterRig::cx(16), 0, 1, 1, 1, 1, 1}}});
        check(g_error.empty() && r.card.ga_points == 1, "raster sprite: %s", g_error.c_str());
        check(r.pixel(12, 20) == 0xff3fbf00u && r.pixel(20, 10) == 0xffbf1f00u && r.pixel(7, 16) == 0 && r.pixel(16, 25) == 0, "raster sprite: %08x %08x %08x %08x",
              r.pixel(12, 20), r.pixel(20, 10), r.pixel(7, 16), r.pixel(16, 25));
    }
    // a horizontal line at y 10 from x 4 to 20: half width 0.5 covers row 10, 1.5 rows 9 to 11
    for (const uint32_t hw : {6u, 18u}) {
        RasterRig r;
        r.w(0x4234, hw | 2u << 16);
        r.imm_pc(2, {{{RasterRig::cx(4), RasterRig::cx(10), 0, 1, 1, 0, 0, 1}}, {{RasterRig::cx(20), RasterRig::cx(10), 0, 1, 1, 0, 0, 1}}});
        const bool wide = hw == 18;
        check(g_error.empty() && r.card.ga_lines == 1 && r.pixel(10, 10) == 0xffff0000u && (r.pixel(10, 9) == 0xffff0000u) == wide &&
                  (r.pixel(10, 11) == 0xffff0000u) == wide && r.pixel(10, 8) == 0 && r.pixel(10, 12) == 0 && r.pixel(22, 10) == 0,
              "raster line: half width %u: %s %08x %08x %08x", hw, g_error.c_str(), r.pixel(10, 9), r.pixel(10, 10), r.pixel(10, 11));
    }
    // offset in the depth buffer: (0, 0, 0.25) (64, 0, 0.75) (0, 64, 0.25), at (8, 8) 0.3125, scale 12 adds the slope of
    // a pixel 0.0078125, offset 256 of the 24-bit range; Z16 rounds 0.3203125 + 256/(2^24-1) to 20993, Z24 to 5374208
    for (const bool z24 : {false, true}) {
        for (const bool on : {false, true}) {
            RasterRig r;
            const uint32_t zb = r.card.base + 0x40000, zn = z24 ? 4 : 2;
            r.w(0x4f00, 6), r.w(0x4f04, 7), r.w(0x4f10, z24 ? 2 : 0), r.w(0x4f20, zb), r.w(0x4f24, 64);
            r.wf(0x42a4, 12), r.wf(0x42a8, 256), r.w(0x42b4, on ? 1 : 0);
            r.imm_pc(4, {{{-1, -1, -0.5f, 1, 1, 0, 0, 1}}, {{1, -1, 0.5f, 1, 1, 0, 0, 1}}, {{-1, 1, -0.5f, 1, 1, 0, 0, 1}}});
            const uint32_t z = r.card.load(zb + 8 * 64 * zn + 8 * zn, zn) & (z24 ? 0xffffff : 0xffff);
            const uint32_t want = z24 ? (on ? 5374208u : 5242880u) : (on ? 20993u : 20480u);
            check(g_error.empty() && z == want, "raster offset: Z%u %s: %u, want %u %s", z24 ? 24 : 16, on ? "on" : "off", z, want, g_error.c_str());
        }
    }
}

} // namespace

int main() {
    const struct {
        emu::Card::Chip chip;
        const char* name;
    } chips[] = {{emu::Card::kR300, "R300"}, {emu::Card::kRv515, "RV515"}};
    for (const auto& c : chips) {
        test_upload(c.chip, c.name);
        test_transform(c.chip, c.name);
        test_fetch(c.chip, c.name);
        test_indexed(c.chip, c.name);
        test_clip(c.chip, c.name);
        test_primitives(c.chip, c.name);
        test_errors(c.chip, c.name);
        test_points(c.chip, c.name);
        test_lines(c.chip, c.name);
        test_polymode(c.chip, c.name);
        test_offset(c.chip, c.name);
        test_two_sided(c.chip, c.name);
    }
    test_raster();
    test_raster_prims();
    printf("tcl_model_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
