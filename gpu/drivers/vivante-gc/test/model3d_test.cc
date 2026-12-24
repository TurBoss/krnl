// Host test of the Vivante GC 3D pipe model: directed scenes whose pictures follow from GL's rules
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// The command streams are built here from the rnndb numbers, not with the driver's encoders; shaders come from the
// compiler (tested on its own against the instruction simulator).
#include "drivers/vivante-gc/cg.h"
#include "drivers/vivante-gc/test/model.h"
#include <cstdio>
#include <cstdlib>
#include <random>

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

namespace S = gpu::shader;
using fb::viv::Shader;
using fb::viv::ShaderLimits;

namespace {

uint32_t g_checks = 0, g_fails = 0;

void check(bool ok, const char* what, uint64_t a = 0, uint64_t b = 0) {
    ++g_checks;
    if (!ok && ++g_fails < 40) std::printf("FAIL %s (0x%llx 0x%llx)\n", what, (unsigned long long)a, (unsigned long long)b);
}

uint32_t fbits(float f) { return std::bit_cast<uint32_t>(f); }

// A core as the tests set it up: shader limits for the compiler and the model's view of the same chip
struct Chip {
    const char* name;
    ShaderLimits lim;
    gcm::Core3d core;
    uint32_t pipes;
};

Chip gc2000() {
    Chip c{"GC2000", {}, {}, 2};
    c.lim.halti = 0, c.lim.temps = 64, c.lim.uniforms = 168, c.lim.instructions = 512, c.lim.varyings = 11;
    c.lim.sign_floor_ceil = c.lim.sqrt_trig = true;
    c.core.halti = 0, c.core.streams = 8, c.core.instructions = 512, c.core.pipe_addr = true;
    return c;
}
Chip gc880() {
    Chip c{"GC880", {}, {}, 1};
    c.lim.halti = -1, c.lim.temps = 64, c.lim.uniforms = 168, c.lim.instructions = 256, c.lim.varyings = 8;
    c.core.halti = -1, c.core.streams = 1, c.core.instructions = 256, c.core.pipe_addr = false;
    return c;
}

// LOAD_STATE and draw commands
struct Stream {
    std::vector<uint32_t> w;
    void pad() {
        if (w.size() & 1u) w.push_back(0);
    }
    void sts(uint32_t reg, const uint32_t* v, uint32_t n) {
        w.push_back(1u << 27 | (n & 0x3ffu) << 16 | reg >> 2);
        for (uint32_t i = 0; i < n; ++i) w.push_back(v[i]);
        pad();
    }
    void st(uint32_t reg, uint32_t v) { sts(reg, &v, 1); }
    // The commands count primitives: those of count vertices
    static uint32_t prims(uint32_t prim, uint32_t n) {
        return prim == 1 || prim == 7 ? n : prim == 2 ? n / 2 : prim == 3 ? n - 1 : prim == 4 ? n / 3 : n - 2;
    }
    void draw(uint32_t prim, uint32_t start, uint32_t count) { w.insert(w.end(), {5u << 27, prim, start, prims(prim, count)}); }
    void draw_indexed(uint32_t prim, uint32_t start, uint32_t count, uint32_t offset) {
        w.insert(w.end(), {6u << 27, prim, start, prims(prim, count), offset, 0});
    }
};

// Memory: command stream, vertices, indices, colour, depth and tile status
constexpr uint32_t kCmd = 0x100000, kVb = 0x200000, kIb = 0x280000, kColor = 0x400000, kDepth = 0x800000, kTs = 0xc00000;
constexpr uint32_t kW = 64, kH = 64;

struct Rig {
    Chip chip;
    gcm::Gpu g;
    Shader vs, ps;
    bool super = false, depth = false, d24 = true;
    uint32_t color_stride = kW * 4;

    explicit Rig(const Chip& c) : chip(c) {
        g.mmu_version = 2, g.pixel_pipes = c.pipes, g.core = c.core, g.ts_bits = 2;
        g.core.sh.halti = c.lim.halti, g.core.sh.sign_floor_ceil = c.lim.sign_floor_ceil, g.core.sh.sqrt_trig = c.lim.sqrt_trig;
        g.core.sh.temps = c.lim.temps, g.core.sh.uniforms = c.lim.uniforms;
    }
    bool multi() const { return chip.pipes > 1; }
    gcm::Layout color_layout() const {
        gcm::Layout l;
        l.tiled = true, l.super = super, l.multi = multi(), l.stride = color_stride, l.cpp = 4, l.base0 = kColor;
        l.base1 = kColor + color_stride * kH / 2;
        return l;
    }
    gcm::Layout depth_layout() const {
        gcm::Layout l = color_layout();
        l.cpp = d24 ? 4 : 2, l.stride = kW * l.cpp, l.base0 = kDepth, l.base1 = kDepth + l.stride * kH / 2;
        return l;
    }
    uint32_t pixel(uint32_t x, uint32_t y) { return g.mem.rd32(color_layout().addr(x, y)); }
    uint32_t zval(uint32_t x, uint32_t y) {
        const uint64_t a = depth_layout().addr(x, y);
        return d24 ? g.mem.rd32(a) : (*g.mem.at(a) | *g.mem.at(a + 1) << 8);
    }
    void fill_color(uint32_t v) {
        for (uint32_t y = 0; y < kH; ++y)
            for (uint32_t x = 0; x < kW; ++x) g.mem.wr32(color_layout().addr(x, y), v);
    }
    void fill_depth(uint32_t v) {
        for (uint32_t y = 0; y < kH; ++y)
            for (uint32_t x = 0; x < kW; ++x) {
                const uint64_t a = depth_layout().addr(x, y);
                for (uint32_t b = 0; b < (d24 ? 4u : 2u); ++b) *g.mem.at(a + b) = static_cast<uint8_t>(v >> 8 * b);
            }
    }

    // Shaders, varyings, viewport over the target, scissor, PE defaults: replace, all components, no depth
    void setup(Stream& s, uint32_t nvar, uint32_t attrib_bytes) {
        const bool unified = chip.core.instructions > 256;
        const uint32_t vn = vs.instructions(), pn = ps.instructions();
        if (unified) {
            s.sts(0xc000, vs.code.data(), vn * 4), s.sts(0xc000 + vn * 16, ps.code.data(), pn * 4);
            s.st(0x085c, (vn - 1) << 16), s.st(0x101c, (vn + pn - 1) << 16 | vn);
        } else {
            s.sts(0x4000, vs.code.data(), vn * 4), s.sts(0x6000, ps.code.data(), pn * 4);
        }
        if (!vs.imm.empty()) s.sts(0x5000 + vs.imm_base * 16, vs.imm.data(), static_cast<uint32_t>(vs.imm.size()));
        if (!ps.imm.empty()) s.sts(0x7000 + ps.imm_base * 16, ps.imm.data(), static_cast<uint32_t>(ps.imm.size()));
        s.st(0x0800, vn), s.st(0x0838, 0), s.st(0x1000, pn), s.st(0x1018, 0);
        s.st(0x080c, vs.temps), s.st(0x100c, std::max(ps.temps, nvar + 1));
        // One vertex element per VS input from one stream, consecutive
        const uint32_t nin = static_cast<uint32_t>(vs.in_reg.size());
        uint32_t in_regs[4] = {};
        for (uint32_t i = 0; i < nin; ++i) {
            const uint32_t last = i + 1 == nin ? 0x80u : 0u;
            s.st(0x0600 + 4 * i, 8u | last | 0u << 12 | (i * 16) << 16 | ((i + 1) * 16) << 24);
            in_regs[i / 4] |= uint32_t{vs.in_reg[i]} << (8 * (i % 4));
        }
        s.sts(0x0820, in_regs, 4);
        s.st(0x0808, nin | 1u << 8);
        if (chip.core.streams > 1) s.st(0x0680, kVb), s.st(0x06a0, attrib_bytes);
        else s.st(0x064c, kVb), s.st(0x0650, attrib_bytes);
        uint32_t out_regs[4] = {};
        for (uint32_t i = 0; i < vs.out_reg.size(); ++i) out_regs[i / 4] |= uint32_t{vs.out_reg[i]} << (8 * (i % 4));
        s.sts(0x0810, out_regs, 4);
        s.st(0x0804, static_cast<uint32_t>(vs.out_reg.size()));
        s.st(0x0a30, nvar << 8);
        for (uint32_t i = 0; i < nvar; ++i) s.st(0x0a40 + 4 * i, 0x2f1);
        s.st(0x3820, nvar ? 4u : 0u), s.st(0x381c, nvar * 4), s.st(0x3828, nvar ? 0x55u : 0u), s.st(0x0e00, 1);
        s.st(0x1008, (nvar + 1) | 31u << 8), s.st(0x1004, ps.out_reg[0]), s.st(0x1010, 2);
        // Viewport over the target: x' = (x + 1) * W / 2, y' = (y + 1) * H / 2, z' = z as the VS gives it
        s.st(0x0a00, kW / 2 << 16), s.st(0x0a04, kH / 2 << 16), s.st(0x0a08, fbits(1.0f));
        s.st(0x0a0c, kW / 2 << 16), s.st(0x0a10, kH / 2 << 16), s.st(0x0a14, 0);
        s.st(0x0a28, 0x10 | 1), s.st(0x0a2c, 0x34000001), s.st(0x0a34, 0x00012000);
        s.st(0x0c00, 0), s.st(0x0c04, 0), s.st(0x0c08, kW << 16 | 0x1119), s.st(0x0c0c, kH << 16 | 0x1111);
        s.st(0x0c20, kW << 16 | 0xffff), s.st(0x0c24, kH << 16 | 0xffff), s.st(0x0c10, 0), s.st(0x0c14, 0);
        s.st(0x142c, 0x06 | 0xfu << 8 | (super ? 0x00100000u : 0u));
        s.st(0x1434, color_stride), s.st(0x1428, 0), s.st(0x14a4, 0xc), s.st(0x14a8, ~0u), s.st(0x14ac, ~0u);
        if (chip.core.pipe_addr) s.st(0x1460, color_layout().base0), s.st(0x1464, color_layout().base1);
        else s.st(0x1430, kColor);
        if (depth) {
            const gcm::Layout d = depth_layout();
            s.st(0x1400, 1u | (d24 ? 0x10u : 0u) | 1u << 8 | 0x1000u | (super ? 0x04000000u : 0u));
            s.st(0x140c, fbits(d24 ? 16777215.0f : 65535.0f)), s.st(0x1414, d.stride);
            if (chip.core.pipe_addr) s.st(0x1480, d.base0), s.st(0x1484, d.base1);
            else s.st(0x1410, kDepth);
        } else {
            s.st(0x1400, 0);
        }
        s.st(0x141c, 0), s.st(0x1418, 0), s.st(0x1654, 0);
    }
    bool run(Stream& s) {
        s.w.insert(s.w.end(), {2u << 27, 0});
        g.mem.place(kCmd, s.w.data(), s.w.size() * 4);
        g.wr(0x0654, kCmd), g.wr(0x0658, 0x10000 | 8);
        for (auto& e : g.errors) std::printf("  %s: %s\n", chip.name, e.c_str());
        const bool ok = g.errors.empty();
        g.errors.clear();
        return ok;
    }
    // Vertices of 16-byte attributes: position, then one colour varying
    void vertices(const std::vector<std::array<float, 8>>& v) { g.mem.place(kVb, v.data(), v.size() * 32); }
};

bool compile(const ShaderLimits& lim, const S::Module& m, Shader& s, const char* what) {
    const char* why = fb::viv::cg_compile(lim, m, s);
    if (why) std::printf("compile %s: %s\n", what, why);
    return !why;
}

// VS: position and colour from attributes 0 and 1; FS: the colour, or a constant
void shaders(Rig& r, bool constant, const float k[4] = nullptr) {
    S::Module vs, fs;
    vs.stage = S::Stage::kVertex, fs.stage = S::Stage::kFragment;
    const uint32_t a0 = vs.input(S::Sem::kGeneric, 0), a1 = vs.input(S::Sem::kGeneric, 1);
    vs.emit(S::Op::kMov, S::odst(vs.output(S::Sem::kPosition)), S::isrc(a0));
    vs.emit(S::Op::kMov, S::odst(vs.output(S::Sem::kGeneric, 0)), S::isrc(a1));
    const uint32_t c = fs.input(S::Sem::kGeneric, 0), o = fs.output(S::Sem::kColor, 0);
    if (constant) {
        const uint32_t i = fs.imm_f(k[0], k[1], k[2], k[3]);
        fs.emit(S::Op::kMov, S::odst(o), S::msrc(i));
    } else {
        fs.emit(S::Op::kMov, S::odst(o), S::isrc(c));
    }
    check(compile(r.chip.lim, vs, r.vs, "vs") && compile(r.chip.lim, fs, r.ps, "fs"), "test shaders compile");
}

// Two triangles of every cell of a grid with jittered corners (on the 1/16 grid), additive blend of 1/255: every
// pixel is covered exactly once (top-left rule), also through strips, fans and indexed draws with restart
void test_fill_rule(const Chip& chip, std::mt19937& rng) {
    Rig r(chip);
    const float one[4] = {1 / 255.0f, 1 / 255.0f, 1 / 255.0f, 1 / 255.0f};
    shaders(r, true, one);
    constexpr uint32_t kN = 6;
    float px[kN + 1][kN + 1], py[kN + 1][kN + 1];
    for (uint32_t j = 0; j <= kN; ++j)
        for (uint32_t i = 0; i <= kN; ++i) {
            // jitter in half pixels: edges run through pixel centres
            const int jx = i && i < kN ? (static_cast<int>(rng() % 13) - 6) * 8 : 0;
            const int jy = j && j < kN ? (static_cast<int>(rng() % 13) - 6) * 8 : 0;
            px[j][i] = (static_cast<float>(i * kW * 16 / kN + jx) / 16.0f) / (kW / 2) - 1.0f;
            py[j][i] = (static_cast<float>(j * kH * 16 / kN + jy) / 16.0f) / (kH / 2) - 1.0f;
        }
    for (uint32_t form = 0; form < 3; ++form) {
        std::vector<std::array<float, 8>> v;
        std::vector<uint16_t> idx;
        auto at = [&](uint32_t i, uint32_t j) { return std::array<float, 8>{px[j][i], py[j][i], 0.5f, 1, 0, 0, 0, 0}; };
        if (form == 0) {
            for (uint32_t j = 0; j < kN; ++j)
                for (uint32_t i = 0; i < kN; ++i) {
                    // alternate diagonals, mixed windings
                    const bool d = (i + j) & 1u;
                    v.push_back(at(i, j)), v.push_back(at(i + 1, j)), v.push_back(at(d ? i + 1 : i, j + 1));
                    v.push_back(at(d ? i : i + 1, j)), v.push_back(at(i + 1, j + 1)), v.push_back(at(i, j + 1));
                }
        } else {
            // A strip per row, separated by restart indices (form 2) or drawn one by one (form 1)
            for (uint32_t j = 0; j <= kN; ++j)
                for (uint32_t i = 0; i <= kN; ++i) v.push_back(at(i, j));
            for (uint32_t j = 0; j < kN; ++j) {
                for (uint32_t i = 0; i <= kN; ++i)
                    idx.push_back(static_cast<uint16_t>(j * (kN + 1) + i)), idx.push_back(static_cast<uint16_t>((j + 1) * (kN + 1) + i));
                idx.push_back(0xffff);
            }
        }
        r.vertices(v);
        r.fill_color(0);
        Stream s;
        r.setup(s, 1, 32);
        s.st(0x1428, 1u | 1u << 4 | 1u << 8); // ONE, ONE, ADD
        if (form == 0) {
            s.draw(4, 0, static_cast<uint32_t>(v.size()));
        } else {
            r.g.mem.place(kIb, idx.data(), idx.size() * 2);
            s.st(0x0644, kIb);
            if (form == 1) {
                s.st(0x0648, 1);
                for (uint32_t j = 0; j < kN; ++j) s.draw_indexed(5, j * (2 * kN + 3), 2 * kN + 2, 0);
            } else {
                s.st(0x0648, 1 | 0x100), s.st(0x0674, 0xffff);
                s.draw_indexed(5, 0, static_cast<uint32_t>(idx.size()), 0);
            }
        }
        check(r.run(s), "fill rule scene runs", form);
        uint32_t bad = 0;
        for (uint32_t y = 0; y < kH; ++y)
            for (uint32_t x = 0; x < kW; ++x) bad += r.pixel(x, y) != 0x01010101u;
        check(!bad, "every pixel covered once", form, bad);
    }
}

// Rectangle from (2.0, 3.0) to (10.0, 7.0): pixel centres decide, a fan covers x 2..9, y 3..6
void test_rect(const Chip& chip) {
    Rig r(chip);
    const float white[4] = {1, 1, 1, 1};
    shaders(r, true, white);
    auto nx = [](float x) { return x / (kW / 2) - 1; };
    auto ny = [](float y) { return y / (kH / 2) - 1; };
    for (uint32_t pass = 0; pass < 3; ++pass) {
        // pass 2: edges through pixel centres, the top-left rule takes the left and top ones
        const float o = pass == 2 ? 0.5f : 0.0f;
        r.vertices({{nx(2 + o), ny(3 + o), 0, 1}, {nx(10 + o), ny(3 + o), 0, 1}, {nx(10 + o), ny(7 + o), 0, 1},
                    {nx(2 + o), ny(7 + o), 0, 1}});
        r.fill_color(0);
        Stream s;
        r.setup(s, 1, 32);
        if (pass == 1) s.st(0x0c00, 4 << 16), s.st(0x0c08, 6 << 16 | 0x1119); // scissor x 4..5
        s.draw(6, 0, 4);
        check(r.run(s), "rectangle runs");
        uint32_t bad = 0;
        for (uint32_t y = 0; y < kH; ++y)
            for (uint32_t x = 0; x < kW; ++x) {
                const bool in = x >= (pass == 1 ? 4u : 2u) && x < (pass == 1 ? 6u : 10u) && y >= 3 && y < 7;
                bad += r.pixel(x, y) != (in ? 0xffffffffu : 0u);
            }
        check(!bad, pass == 1 ? "scissored rectangle" : pass ? "rectangle on pixel centres" : "rectangle pixels", bad);
    }
    // Culling: CW (positive area with y down) and CCW
    for (uint32_t cull = 1; cull <= 2; ++cull) {
        r.fill_color(0);
        Stream s;
        r.setup(s, 1, 32);
        s.st(0x0a34, 0x00012000 | cull << 8);
        s.draw(6, 0, 4);
        r.run(s);
        // fan 0,1,2 runs right then down on screen: clockwise with y down
        check((r.pixel(5, 5) == 0) == (cull == 1), "cull mode", cull, r.pixel(5, 5));
    }
}

// Perspective-correct varyings: a quad with w from 1 to 4 carries u = its window x position at the vertices
void test_varyings(const Chip& chip) {
    Rig r(chip);
    shaders(r, false);
    const float w0 = 2, w1 = 8;
    r.vertices({{-w0, -w0, 0, w0, 0, 0, 1, 1}, {w1, -w1, 0, w1, 1, 0, 0, 1}, {w1, w1, 0, w1, 1, 1, 0, 1},
                {-w0, w0, 0, w0, 0, 1, 1, 1}});
    r.fill_color(0);
    Stream s;
    r.setup(s, 1, 32);
    s.draw(6, 0, 4);
    check(r.run(s), "varying quad runs");
    uint32_t bad = 0;
    for (uint32_t x = 0; x < kW; ++x) {
        // at screen position s in [0, 1] across, u = (s / w1) / ((1 - s) / w0 + s / w1)
        const double sx = (x + 0.5) / kW, u = (sx / w1) / ((1 - sx) / w0 + sx / w1);
        const uint32_t want = static_cast<uint32_t>(std::floor(u * 255 + 0.5));
        const uint32_t got = r.pixel(x, 20) >> 16 & 0xffu, blue = r.pixel(x, 50) & 0xffu;
        bad += got + 1 < want || got > want + 1 || blue + 1 < 255 - want || blue > 256 - want;
    }
    check(!bad, "perspective-correct varying", bad);
    // Flat shading of the last vertex when the varying does not bypass it
    r.fill_color(0);
    Stream f;
    r.setup(f, 1, 32);
    f.st(0x0a34, 0x00002000), f.st(0x0a40, 0x200);
    f.draw(4, 0, 3);
    check(r.run(f), "flat runs");
    check((r.pixel(40, 10) & 0x00ffffffu) == 0x00ffff00u, "flat colour of the provoking vertex", r.pixel(40, 10));
}

// Depth: LESS keeps the nearer of two quads in either order; stored values are z * (2^n - 1) rounded
void test_depth(const Chip& chip, bool d24, bool super) {
    Rig r(chip);
    r.depth = true, r.d24 = d24, r.super = super;
    shaders(r, false);
    auto quad = [](float z, float red) {
        return std::vector<std::array<float, 8>>{{-1, -1, z, 1, red, 0, 0, 1}, {1, -1, z, 1, red, 0, 0, 1},
                                                 {1, 1, z, 1, red, 0, 0, 1}, {-1, 1, z, 1, red, 0, 0, 1}};
    };
    for (uint32_t order = 0; order < 2; ++order) {
        r.fill_color(0), r.fill_depth(d24 ? 0xffffff00u : 0xffffu);
        for (uint32_t k = 0; k < 2; ++k) {
            const bool near = (k == 0) == (order == 0);
            r.vertices(quad(near ? 0.25f : 0.75f, near ? 1.0f : 0.5f));
            Stream s;
            r.setup(s, 1, 32);
            s.draw(6, 0, 4);
            check(r.run(s), "depth quad runs");
        }
        const uint32_t want_z = d24 ? static_cast<uint32_t>(std::floor(0.25 * 16777215 + 0.5)) << 8 : 16384;
        check((r.pixel(7, 9) >> 16 & 0xffu) == 0xff, "nearer quad wins", order, r.pixel(7, 9));
        check(r.zval(33, 50) == want_z, "stored depth", r.zval(33, 50), want_z);
    }
    if (!d24) return;
    // Two-sided stencil: CW triangles increment, CCW ones invert; the depth test fails, so the depth-fail op applies
    r.fill_color(0), r.fill_depth(0);
    r.vertices({{-1, -1, 0.5f, 1}, {0, -1, 0.5f, 1}, {0, 1, 0.5f, 1}, {0.2f, -1, 0.5f, 1}, {0.2f, 1, 0.5f, 1}, {1, 1, 0.5f, 1}});
    Stream s;
    r.setup(s, 1, 32);
    s.st(0x141c, 2u | 0x55u << 8 | 0xffu << 16 | 0xffu << 24);
    s.st(0x1418, 7u | 0u << 4 | 0u << 8 | 3u << 12 | 7u << 16 | 0u << 20 | 0u << 24 | 5u << 28);
    s.st(0x14a0, 0x33), s.st(0x14b8, 0xffffu);
    s.draw(4, 0, 6);
    check(r.run(s), "stencil runs");
    check((r.zval(28, 20) & 0xffu) == 1 && (r.zval(50, 50) & 0xffu) == 0xff, "two-sided stencil depth-fail ops",
          r.zval(28, 20), r.zval(50, 50));
    // A masked write keeps the guarded field
    r.g.load(0x1400 / 4, 0x08u | 0x2u);
    check((r.g.st(0x1400) & 3u) == 1, "masked state field kept", r.g.st(0x1400));
}

// Blending against GL's equations on a full-screen quad over a known destination
void test_blend(const Chip& chip, std::mt19937& rng) {
    Rig r(chip);
    for (uint32_t n = 0; n < 40; ++n) {
        const float src[4] = {(rng() % 256) / 255.0f, (rng() % 256) / 255.0f, (rng() % 256) / 255.0f, (rng() % 256) / 255.0f};
        shaders(r, true, src);
        const uint32_t dst = rng(), k = rng();
        const uint32_t sf = rng() % 15, df = rng() % 15, eq = rng() % 5, sfa = rng() % 15, dfa = rng() % 15, eqa = rng() % 5;
        r.fill_color(dst);
        r.vertices({{-1, -1, 0, 1}, {1, -1, 0, 1}, {1, 1, 0, 1}, {-1, 1, 0, 1}});
        Stream s;
        r.setup(s, 1, 32);
        s.st(0x1424, k);
        s.st(0x1428, 1u | sf << 4 | df << 8 | eq << 12 | 0x10000u | sfa << 20 | dfa << 24 | eqa << 28);
        s.draw(6, 0, 4);
        check(r.run(s), "blend runs");
        // R, G, B, A of the A8R8G8B8 words
        auto comp = [](uint32_t w, uint32_t c) { return (w >> (c == 3 ? 24 : 16 - 8 * c) & 0xffu) / 255.0; };
        double d[4], kc[4], sc[4];
        for (uint32_t c = 0; c < 4; ++c) d[c] = comp(dst, c), kc[c] = comp(k, c), sc[c] = src[c];
        auto fac = [&](uint32_t f, uint32_t c) {
            const double t[15] = {0, 1, sc[c], 1 - sc[c], sc[3], 1 - sc[3], d[3], 1 - d[3], d[c], 1 - d[c],
                                  c == 3 ? 1 : std::min(sc[3], 1 - d[3]), kc[3], 1 - kc[3], kc[c], 1 - kc[c]};
            return t[f];
        };
        uint32_t bad = 0;
        const uint32_t got = r.pixel(13, 17);
        for (uint32_t c = 0; c < 4; ++c) {
            const uint32_t f_s = c == 3 ? sfa : sf, f_d = c == 3 ? dfa : df, e = c == 3 ? eqa : eq;
            const double a = sc[c] * fac(f_s, c), b = d[c] * fac(f_d, c);
            double v = e == 0 ? a + b : e == 1 ? a - b : e == 2 ? b - a : e == 3 ? std::min(sc[c], d[c]) : std::max(sc[c], d[c]);
            v = std::clamp(v, 0.0, 1.0);
            const double g = comp(got, c);
            bad += std::fabs(g - v) > 1.01 / 255;
        }
        check(!bad, "blend equation", got, n);
    }
}

// Fast clear: TS marks every tile cleared; one triangle, then the RS resolves through the TS to linear rows
void test_ts(const Chip& chip) {
    Rig r(chip);
    if (r.multi()) return; // the RS model resolves split layouts per pipe: covered by the driver tests
    const float green[4] = {0, 1, 0, 1};
    shaders(r, true, green);
    r.fill_color(0x12345678);
    const uint32_t ts_bytes = kW * kH * 4 / 64 / 4;
    std::vector<uint8_t> ts(ts_bytes, 0x55);
    r.g.mem.place(kTs, ts.data(), ts.size());
    r.vertices({{-1, -1, 0, 1}, {0, -1, 0, 1}, {-1, 0, 0, 1}});
    Stream s;
    r.setup(s, 1, 32);
    s.st(0x1654, 2), s.st(0x1658, kTs), s.st(0x165c, kColor), s.st(0x1660, 0xff0000ffu), s.st(0x16bc, 0xff0000ffu);
    s.draw(4, 0, 3);
    // Resolve tiled to linear rows at kDepth, through the tile status
    s.st(0x1604, 0x06 | 0x80 | 0x06 << 8), s.st(0x160c, kW * 16), s.st(0x1614, kW * 4), s.st(0x1608, kColor);
    s.st(0x1610, kDepth), s.st(0x1620, kH << 16 | kW), s.st(0x163c, 0), s.st(0x16a0, 0), s.st(0x1600, 0xbeebbeeb);
    check(r.run(s), "fast clear scene runs");
    check(r.g.mem.rd32(kDepth + 4 * (2 * kW + 3)) == 0xff00ff00u, "drawn pixel resolved", r.g.mem.rd32(kDepth + 4 * (2 * kW + 3)));
    check(r.g.mem.rd32(kDepth + 4 * (50 * kW + 60)) == 0xff0000ffu, "cleared tile reads the clear value");
    // A drawn tile keeps the clear value in its pixels outside the triangle
    check(r.g.mem.rd32(kDepth + 4 * (31 * kW + 30)) == 0xff0000ffu, "rest of a drawn tile is the clear value",
          r.g.mem.rd32(kDepth + 4 * (31 * kW + 30)));
}

// The same scene into tiled, supertiled and split layouts gives the same picture
void test_layouts(const Chip& chip) {
    std::vector<uint32_t> first;
    for (uint32_t super = 0; super < 2; ++super) {
        Rig r(chip);
        r.super = super;
        shaders(r, false);
        r.fill_color(0);
        r.vertices({{-0.9f, -0.8f, 0, 1, 1, 0, 0, 1}, {0.7f, -0.3f, 0, 1, 0, 1, 0, 1}, {-0.2f, 0.95f, 0, 1, 0, 0, 1, 1}});
        Stream s;
        r.setup(s, 1, 32);
        s.draw(4, 0, 3);
        check(r.run(s), "layout scene runs", super);
        std::vector<uint32_t> img;
        for (uint32_t y = 0; y < kH; ++y)
            for (uint32_t x = 0; x < kW; ++x) img.push_back(r.pixel(x, y));
        if (super) check(img == first, "tiled and supertiled pictures agree");
        else first = img;
        check(r.g.fragments > 500, "triangle drew fragments", r.g.fragments);
    }
}

} // namespace

int main() {
    std::mt19937 rng(4242);
    for (const Chip& c : {gc2000(), gc880()}) {
        test_fill_rule(c, rng);
        test_rect(c);
        test_varyings(c);
        test_depth(c, true, false);
        test_depth(c, false, true);
        test_blend(c, rng);
        test_ts(c);
        test_layouts(c);
    }
    std::printf("vivante-gc 3D model: %u checks, %u failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
