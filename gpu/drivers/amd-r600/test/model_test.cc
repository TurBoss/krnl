// Host test of the programmable-pipe paths of the R600/R700 card model (emu.h) with hand-built PM4 and shaders
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/amd-r600/test/emu.h"
#include "drivers/amd-r600/isa.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

namespace E = emu::r600;
namespace isa = fb::r600::isa;

static int g_checks, g_fails;
static void check(bool ok, const char* fmt, ...) {
    ++g_checks;
    if (ok) return;
    ++g_fails;
    va_list ap;
    va_start(ap, fmt);
    std::printf("FAIL: ");
    std::vprintf(fmt, ap);
    std::printf("\n");
    va_end(ap);
}

static uint32_t fu(float f) { return std::bit_cast<uint32_t>(f); }

constexpr uint64_t kMc = 0x10000000ull;
constexpr uint32_t kRing = 0x100000, kVs = 0x200000, kPs = 0x201000, kVb = 0x300000, kIb = 0x380000, kCb = 0x400000;
constexpr uint32_t kW = 64, kH = 64, kRingWords = 8192;

struct Rig {
    E::Card c;
    E::Chip chip;
    std::vector<std::string> errs;
    uint32_t wptr = 0;
    uint32_t ps_gprs = 2, vs_gprs = 4;

    explicit Rig(E::Chip ch) : chip(ch) {
        c.reset(ch, 64u << 20, kMc, 0);
        c.error = [this](const std::string& s) { errs.push_back(s); if (getenv("V")) std::printf("err: %s\n", s.c_str()); };
        const bool r7 = E::chip_info(ch).r700;
        c.write(E::mm::kCpMeRamWaddr, 0);
        for (uint32_t i = 0; i < (r7 ? 1360u : 1792u * 3); ++i) c.write(E::mm::kCpMeRamData, i);
        c.write(E::mm::kCpPfpUcodeAddr, 0);
        for (uint32_t i = 0; i < (r7 ? 848u : 576u); ++i) c.write(E::mm::kCpPfpUcodeData, i);
        c.write(E::mm::kCpRbCntl, 12u | 1u << 27);
        c.write(E::mm::kCpRbBase, static_cast<uint32_t>((kMc + kRing) >> 8));
        c.write(E::mm::kCpMeCntl, 0);
        pkt(0x44, {1, 0, 7, 0, 0, 0});
        kick();
    }
    void emit(uint32_t v) {
        abi::wr_le32(c.vram.data() + kRing + wptr * 4, v);
        wptr = (wptr + 1) & (kRingWords - 1);
    }
    void kick() { c.write(E::mm::kCpRbWptr, wptr); }
    void pkt(uint32_t op, const std::vector<uint32_t>& b) {
        emit(3u << 30 | static_cast<uint32_t>(b.size() - 1) << 16 | op << 8);
        for (uint32_t v : b) emit(v);
    }
    void ctx(uint32_t reg, std::vector<uint32_t> v) {
        v.insert(v.begin(), (reg - 0x28000) / 4);
        pkt(0x69, v);
    }
    void cfg(uint32_t reg, uint32_t v) { pkt(0x68, {(reg - 0x8000) / 4, v}); }
    void sync() { pkt(0x43, {1u << 23 | 1u << 24 | 1u << 25 | 1u << 26 | 1u << 27, 0xffffffffu, 0, 10}); }
    void put(uint32_t off, const std::vector<uint32_t>& w) {
        for (size_t i = 0; i < w.size(); ++i) abi::wr_le32(c.vram.data() + off + i * 4, w[i]);
    }
    void program(uint32_t off, isa::Program& p, uint32_t& gprs) {
        if (!p.finish()) std::printf("program assembly failed\n");
        put(off, std::vector<uint32_t>(p.data(), p.data() + p.size()));
        gprs = p.gprs() ? p.gprs() : 1;
    }
    const float* px(uint32_t x, uint32_t y) const { return reinterpret_cast<const float*>(c.vram.data() + kCb + (y * kW + x) * 16); }
    void clear() { std::memset(c.vram.data() + kCb, 0, kW * kH * 16); }
};

// VS: R1 = position, R2 = colour, R3 = extra vector; exports POS 60, optionally POS 61 (extra), PARAM 0 (colour)
static void build_vs(Rig& r, bool extra) {
    isa::Program p(E::chip_info(r.chip).r700 ? isa::Chip::kR700 : isa::Chip::kR600);
    for (uint32_t k = 0; k < 3; ++k) {
        isa::Fetch f;
        f.src = 0, f.dst = static_cast<uint8_t>(1 + k), f.resource = 0, f.format = 35, f.mega = 16;
        f.num_format = 2, f.signed_comp = true, f.offset = static_cast<uint16_t>(16 * k);
        p.fetch(f, true);
    }
    p.exp(isa::Export::kPos, 60, 1, 1, nullptr, !extra);
    if (extra) p.exp(isa::Export::kPos, 61, 3);
    p.exp(isa::Export::kParam, 0, 2);
    r.program(kVs, p, r.vs_gprs);
}

// PS: exports GPR g as colour 0
static void build_ps(Rig& r, uint32_t g) {
    isa::Program p(E::chip_info(r.chip).r700 ? isa::Chip::kR700 : isa::Chip::kR600);
    for (uint32_t c = 0; c < 4; ++c) p.mov(4, c, isa::gpr(g, c));
    p.exp(isa::Export::kPixel, 0, 4);
    r.program(kPs, p, r.ps_gprs);
}

struct V {
    float pos[4], col[4], extra[4];
};

static void state(Rig& r) {
    using namespace E::mm;
    r.cfg(kSqConfig, 1u << 2);
    r.cfg(kSqGprResourceMgmt1, 64u | 64u << 16);
    r.cfg(kSqStackResourceMgmt1, 16u | 16u << 16);
    r.ctx(kSqPgmStartVs, {static_cast<uint32_t>((kMc + kVs) >> 8)});
    r.ctx(kSqPgmResourcesVs, {r.vs_gprs | 1u << 8});
    r.ctx(kSqPgmStartPs, {static_cast<uint32_t>((kMc + kPs) >> 8)});
    r.ctx(kSqPgmResourcesPs, {r.ps_gprs | 1u << 8});
    r.ctx(kSqPgmExportsPs, {2});
    r.ctx(kSpiVsOutConfig, {0});
    r.ctx(kSpiVsOutId0, {0});
    r.ctx(kSpiPsInputCntl0, {0, 0});
    r.ctx(kSpiPsInControl0, {1u | 1u << 28, 0});
    r.ctx(kSpiInterpControl0, {0});
    r.ctx(kSpiInputZ, {0});
    r.ctx(kDbDepthInfo, {0});
    r.ctx(kDbDepthControl, {0});
    r.ctx(kDbShaderControl, {0});
    r.ctx(kCbColor0Base, {static_cast<uint32_t>((kMc + kCb) >> 8)});
    r.ctx(kCbColor0Size, {(kW / 8 - 1) | (kW * kH / 64 - 1) << 10});
    r.ctx(kCbColor0View, {0});
    r.ctx(kCbColor0Info, {35u << 2 | 1u << 8 | 7u << 12 | 1u << 23});
    r.ctx(kCbTargetMask, {0xf, 0xf});
    r.ctx(kCbColorControl, {0xccu << 16});
    r.ctx(kCbClrcmpControl, {0x01000000u});
    r.ctx(kScreenScissorTl, {0, kW | kH << 16});
    r.ctx(kWindowOffset, {0, 1u << 31, kW | kH << 16, 0xffff});
    r.ctx(kGenericScissorTl, {1u << 31, kW | kH << 16});
    r.ctx(kVportScissor0Tl, {1u << 31, kW | kH << 16});
    r.ctx(kPaScVportZmin0, {fu(0), fu(1)});
    r.ctx(kPaScAaMask, {0xffffffffu});
    r.ctx(kPaSuVtxCntl, {1u | 2u << 1 | 5u << 3});
    r.ctx(kPaClVportXscale, {fu(32), fu(32), fu(32), fu(32), fu(0.5f), fu(0.5f)});
    r.ctx(kPaClVteCntl, {0x3fu | 1u << 10});
    r.ctx(kPaClClipCntl, {0});
    r.ctx(kPaClGbVertClipAdj, {fu(1), fu(1), fu(1), fu(1)});
    r.ctx(kPaClVsOutCntl, {0});
    r.ctx(kPaSuScModeCntl, {0});
    r.ctx(kPaSuPointSize, {32u | 32u << 16, 0xffffu << 16, 8});
    r.ctx(kPaScLineCntl, {0});
    r.ctx(kVgtMaxVtxIndx, {~0u, 0, 0, 0});
    r.ctx(kVgtMultiPrimIbResetEn, {0});
}

static void vbuf(Rig& r, const std::vector<V>& v) {
    std::vector<uint32_t> w;
    for (const V& x : v)
        for (const float* a : {x.pos, x.col, x.extra})
            for (int k = 0; k < 4; ++k) w.push_back(fu(a[k]));
    r.put(kVb, w);
    const uint32_t bytes = static_cast<uint32_t>(w.size() * 4);
    std::vector<uint32_t> res = {160 * 7, static_cast<uint32_t>(kMc + kVb), bytes - 1,
                                 static_cast<uint32_t>((kMc + kVb) >> 32 & 0xff) | 48u << 8, 0, 0, 0, 3u << 30};
    r.pkt(0x6d, res);
}

static void draw_auto(Rig& r, uint32_t prim, uint32_t n) {
    r.sync();
    r.cfg(E::mm::kVgtPrimitiveType, prim);
    r.pkt(0x2a, {0});
    r.pkt(0x2f, {1});
    r.pkt(0x2d, {n, 2});
    r.kick();
}

static uint32_t covered(const Rig& r) {
    uint32_t n = 0;
    for (uint32_t y = 0; y < kH; ++y)
        for (uint32_t x = 0; x < kW; ++x) n += r.px(x, y)[3] != 0;
    return n;
}

static void no_errors(Rig& r, const char* what) {
    for (const auto& e : r.errs) check(false, "%s: model error %s", what, e.c_str());
    r.errs.clear();
}

static V vx(float x, float y, float z, float w) { return {{x, y, z, w}, {x, y, w, 1}, {0, 0, 0, 0}}; }

// Perspective interpolation identity c.x / c.z == ndc x of the pixel centre, c.z the interpolated w
static void check_identity(Rig& r, const char* what) {
    uint32_t bad = 0;
    for (uint32_t y = 0; y < kH; ++y)
        for (uint32_t x = 0; x < kW; ++x) {
            const float* c = r.px(x, y);
            if (c[3] == 0) continue;
            const double nx = (x + 0.5 - 32) / 32, ny = (y + 0.5 - 32) / 32;
            if (std::fabs(c[0] / c[2] - nx) > 1e-4 || std::fabs(c[1] / c[2] - ny) > 1e-4) ++bad;
        }
    check(!bad, "%s: %u pixels break the perspective identity", what, bad);
}

int main() {
    Rig r(E::Chip::kRv730);
    no_errors(r, "start");
    build_vs(r, false);
    build_ps(r, 0);
    state(r);

    // 1: a triangle beyond the viewport, clipped to it: every pixel once; with W 2 at one vertex
    for (float w : {1.0f, 2.0f, 0.5f}) {
        r.clear();
        vbuf(r, {vx(-1, -1, 0, 1), vx(3 * w, -1 * w, 0, w), vx(-1, 3, 0, 1)});
        draw_auto(r, 4, 3);
        no_errors(r, "clip");
        uint32_t n = covered(r);
        if (w == 1.0f) check(n == kW * kH, "clip w %g: %u pixels covered", w, n);
        check(n > kW * kH / 2, "clip w %g: %u pixels", w, n);
        check_identity(r, "clip");
    }
    // 2: near plane: z -3 at the apex; GL clips z < -w, ZCLIP_NEAR_DISABLE draws all; DX clips z < 0
    auto near_case = [&](uint32_t clip, double zlim, const char* what) {
        r.ctx(E::mm::kPaClClipCntl, {clip});
        r.clear();
        std::vector<V> v = {vx(-0.75f, -0.75f, 0.5f, 1), vx(0.75f, -0.75f, 0.5f, 1), vx(0, 0.75f, -3, 1)};
        for (V& x : v) x.col[3] = x.pos[2] + 10; // z + 10 in alpha
        vbuf(r, v);
        draw_auto(r, 4, 3);
        no_errors(r, what);
        uint32_t bad = 0, n = 0;
        for (uint32_t y = 0; y < kH; ++y)
            for (uint32_t x = 0; x < kW; ++x) {
                const double nx = (x + 0.5 - 32) / 32, ny = (y + 0.5 - 32) / 32;
                // screen barycentrics (all W 1): z linear in the triangle
                const double l2 = (ny + 0.75) / 1.5, l1 = (nx + 0.75) / 1.5 - l2 / 2, l0 = 1 - l1 - l2;
                const double z = 0.5 * (l0 + l1) - 3 * l2;
                const bool in = l0 > 0.02 && l1 > 0.02 && l2 > 0.02 && z > zlim + 0.05;
                const bool out = l0 < -0.02 || l1 < -0.02 || l2 < -0.02 || z < zlim - 0.05;
                const bool got = r.px(x, y)[3] != 0;
                n += got;
                if ((in && !got) || (out && got)) ++bad;
                if (got && std::fabs(r.px(x, y)[3] - 10 - z) > 1e-3) ++bad;
            }
        check(!bad && n, "%s: %u pixels wrong of %u", what, bad, n);
    };
    near_case(0, -1, "near GL");
    near_case(1u << 19, 0, "near DX");
    near_case(1u << 26, -1e9, "ZCLIP_NEAR_DISABLE");
    r.ctx(E::mm::kPaClClipCntl, {0});

    // 3: POSITION_ENA: x, y, z, W; polygon offset (fixed -24 bits) with slope
    {
        r.ctx(E::mm::kSpiPsInControl0, {2u | 1u << 8 | 1u << 10 | 1u << 28});
        r.ctx(E::mm::kSpiInputZ, {1});
        build_ps(r, 1);
        r.ctx(E::mm::kSqPgmResourcesPs, {r.ps_gprs | 1u << 8});
        r.clear();
        // z = x in NDC, W 1 and 2
        vbuf(r, {vx(-1, -1, -1, 1), vx(6, -2, 6, 2), vx(-1, 3, -1, 1)});
        draw_auto(r, 4, 3);
        no_errors(r, "position");
        const float* p = r.px(10, 10);
        check(p[0] == 10.5f && p[1] == 10.5f, "position xy %g %g", p[0], p[1]);
        const double nx = (10.5 - 32) / 32;
        check(std::fabs(p[2] - (0.5 + 0.5 * nx)) < 1e-5, "position z %g", p[2]);
        check(p[3] >= 1 && p[3] <= 2, "position w %g", p[3]);
        r.ctx(E::mm::kPaSuPolyOffsetDbFmtCntl, {static_cast<uint32_t>(-24) & 0xff, 0, fu(1), fu(1), fu(16), fu(1u << 20)});
        r.ctx(E::mm::kPaSuScModeCntl, {1u << 12}); // back facing: counter-clockwise on the screen
        r.clear();
        draw_auto(r, 4, 3);
        no_errors(r, "offset");
        p = r.px(10, 10);
        check(std::fabs(p[2] - (0.5 + 0.5 * nx + 1.0 / 64 + 1.0 / 16)) < 1e-5, "offset z %g", p[2]);
        r.ctx(E::mm::kPaSuScModeCntl, {0});
        r.ctx(E::mm::kSpiPsInControl0, {1u | 1u << 28});
        r.ctx(E::mm::kSpiInputZ, {0});
        build_ps(r, 0);
        r.ctx(E::mm::kSqPgmResourcesPs, {r.ps_gprs | 1u << 8});
    }

    // 4: clip distance 0 = x from POS 61 (packed after the position, no misc vector)
    {
        build_vs(r, true);
        r.ctx(E::mm::kSqPgmResourcesVs, {r.vs_gprs | 1u << 8});
        r.ctx(E::mm::kPaClVsOutCntl, {1u | 1u << 22});
        r.clear();
        std::vector<V> v = {vx(-1, -1, 0, 1), vx(3, -1, 0, 1), vx(-1, 3, 0, 1)};
        for (V& x : v) x.extra[0] = x.pos[0];
        vbuf(r, v);
        draw_auto(r, 4, 3);
        no_errors(r, "clip distance");
        check(covered(r) == kW * kH / 2 && r.px(40, 5)[3] && !r.px(20, 5)[3], "clip distance: %u pixels", covered(r));
        check_identity(r, "clip distance");
        // point size from the misc vector, MINMAX clamp
        r.ctx(E::mm::kPaClVsOutCntl, {1u << 16 | 1u << 21});
        r.clear();
        v = {vx(0, 0, 0, 1)};
        v[0].extra[0] = 6;
        vbuf(r, v);
        draw_auto(r, 1, 1);
        no_errors(r, "vertex point size");
        check(covered(r) == 36, "vertex point size 6: %u pixels", covered(r));
        r.ctx(E::mm::kPaSuPointMinmax, {16u << 16});
        r.clear();
        draw_auto(r, 1, 1);
        check(covered(r) == 4, "point size clamp: %u pixels", covered(r));
        r.ctx(E::mm::kPaSuPointMinmax, {0xffffu << 16});
        r.ctx(E::mm::kPaClVsOutCntl, {0});
        build_vs(r, false);
        r.ctx(E::mm::kSqPgmResourcesVs, {r.vs_gprs | 1u << 8});
    }

    // 5: points of PA_SU_POINT_SIZE half 2 pixels, sprite coordinates
    {
        r.ctx(E::mm::kPaSuPointSize, {32u | 32u << 16});
        r.clear();
        vbuf(r, {vx(0, 0, 0, 1), vx(-0.5f, -0.5f, 0, 1)});
        draw_auto(r, 1, 2);
        no_errors(r, "points");
        check(covered(r) == 32, "points: %u pixels", covered(r));
        r.ctx(E::mm::kSpiInterpControl0, {2u | 2u << 2 | 3u << 5 | 0u << 8 | 1u << 11});
        r.ctx(E::mm::kSpiPsInputCntl0, {1u << 17});
        r.clear();
        draw_auto(r, 1, 1);
        no_errors(r, "sprite");
        const float* p = r.px(30, 30);
        check(p[0] == 0.125f && p[1] == 0.125f && p[2] == 0 && p[3] == 1, "sprite %g %g %g %g", p[0], p[1], p[2], p[3]);
        r.ctx(E::mm::kSpiInterpControl0, {2u | 2u << 2 | 3u << 5 | 0u << 8 | 1u << 11 | 1u << 14});
        r.clear();
        draw_auto(r, 1, 1);
        p = r.px(30, 33);
        check(p[0] == 0.125f && p[1] == 0.125f, "sprite TOP_1 %g %g", p[0], p[1]);
        r.ctx(E::mm::kSpiInterpControl0, {0});
        r.ctx(E::mm::kSpiPsInputCntl0, {0});
    }

    // 6: lines, width 1 and 3, horizontal and expanded
    {
        const float y = (20.5f - 32) / 32;
        vbuf(r, {vx((10 - 32) / 32.0f, y, 0, 1), vx((50 - 32) / 32.0f, y, 0, 1)});
        r.clear();
        draw_auto(r, 2, 2);
        no_errors(r, "line");
        check(covered(r) == 40 && r.px(10, 20)[3] && !r.px(50, 20)[3], "line width 1: %u pixels", covered(r));
        r.ctx(E::mm::kPaSuLineCntl, {24});
        r.clear();
        draw_auto(r, 3, 2);
        check(covered(r) == 120, "line width 3: %u pixels", covered(r));
        r.ctx(E::mm::kPaScLineCntl, {1u << 9});
        r.clear();
        draw_auto(r, 18, 2); // loop of 2: both directions overwrite
        no_errors(r, "line loop");
        check(covered(r) == 120, "expanded line width 3: %u pixels", covered(r));
        r.ctx(E::mm::kPaScLineCntl, {0});
        r.ctx(E::mm::kPaSuLineCntl, {8});
    }

    // 7: every pixel exactly once: additive blending of 1 for quads, strips, fans, polygons
    {
        r.ctx(E::mm::kCbBlendControl, {1u | 1u << 8 | (1u | 1u << 8) << 16});
        r.ctx(E::mm::kCbColorControl, {0xccu << 16 | 1u << 8});
        std::vector<V> v;
        auto at = [&](float x, float y) {
            V a = vx(x, y, 0, 1);
            a.col[0] = 1, a.col[1] = a.col[2] = 0, a.col[3] = 1;
            v.push_back(a);
        };
        auto once = [&](uint32_t prim, const char* what) {
            r.clear();
            vbuf(r, v);
            draw_auto(r, prim, static_cast<uint32_t>(v.size()));
            no_errors(r, what);
            uint32_t bad = 0;
            for (uint32_t y = 0; y < kH; ++y)
                for (uint32_t x = 0; x < kW; ++x) bad += r.px(x, y)[0] != 1.0f;
            check(!bad, "%s: %u pixels not covered exactly once", what, bad);
        };
        v.clear(), at(-1, -1), at(0, -1), at(0, 1), at(-1, 1), at(0, -1), at(1, -1), at(1, 1), at(0, 1);
        once(19, "quad list");
        v.clear(), at(-1, -1), at(-1, 1), at(-0.3f, -1), at(-0.3f, 1), at(0.4f, -1), at(0.4f, 1), at(1, -1), at(1, 1);
        once(20, "quad strip");
        once(6, "triangle strip");
        v.clear(), at(-1, -1), at(1, -1), at(1, 0), at(1, 1), at(0, 1), at(-1, 1);
        once(5, "triangle fan");
        once(21, "polygon");
        // indexed: strip, restart, strip; 16-bit indices with SWAP_MODE 1; immediate indices
        v.clear(), at(-1, -1), at(-1, 1), at(0, -1), at(0, 1), at(0, -1), at(0, 1), at(1, -1), at(1, 1);
        vbuf(r, v);
        const uint16_t ix[9] = {0, 1, 2, 3, 0xffff, 4, 5, 6, 7};
        std::vector<uint32_t> ib(5, 0);
        for (int i = 0; i < 9; ++i) {
            const uint16_t s = static_cast<uint16_t>(ix[i] >> 8 | ix[i] << 8);
            ib[i / 2] |= uint32_t{s} << (16 * (i & 1));
        }
        r.put(kIb, ib);
        r.ctx(E::mm::kVgtMultiPrimIbResetIndx, {0xffff});
        r.ctx(E::mm::kVgtMultiPrimIbResetEn, {1});
        r.clear();
        r.sync();
        r.cfg(E::mm::kVgtPrimitiveType, 6);
        r.pkt(0x2a, {0u | 1u << 2});
        r.pkt(0x2f, {1});
        r.pkt(0x2b, {static_cast<uint32_t>(kMc + kIb), 0, 9, 0});
        r.kick();
        no_errors(r, "draw index");
        uint32_t bad = 0;
        for (uint32_t y = 0; y < kH; ++y)
            for (uint32_t x = 0; x < kW; ++x) bad += r.px(x, y)[0] != 1.0f;
        check(!bad, "DRAW_INDEX restart, swap: %u pixels wrong", bad);
        r.clear();
        r.sync();
        r.pkt(0x2a, {0});
        r.pkt(0x2e, {9, 1, 0 | 1u << 16, 2 | 3u << 16, 0xffff | 4u << 16, 5 | 6u << 16, 7});
        r.kick();
        no_errors(r, "draw index immd");
        bad = 0;
        for (uint32_t y = 0; y < kH; ++y)
            for (uint32_t x = 0; x < kW; ++x) bad += r.px(x, y)[0] != 1.0f;
        check(!bad, "DRAW_INDEX_IMMD restart: %u pixels wrong", bad);
        r.ctx(E::mm::kVgtMultiPrimIbResetEn, {0});
        // a CB write the index read does not see
        r.put(kIb, ib);
        r.ctx(E::mm::kCbColor0Base, {static_cast<uint32_t>((kMc + kIb) >> 8)});
        draw_auto(r, 4, 3);
        r.ctx(E::mm::kCbColor0Base, {static_cast<uint32_t>((kMc + kCb) >> 8)});
        r.cfg(E::mm::kVgtPrimitiveType, 6);
        r.pkt(0x2a, {0u | 1u << 2});
        r.pkt(0x2b, {static_cast<uint32_t>(kMc + kIb), 0, 9, 0});
        r.kick();
        bool seen = false;
        for (const auto& e : r.errs) seen |= e.find("VGT index read") != std::string::npos;
        check(seen, "unflushed CB data under the indices not reported");
        r.errs.clear();
        r.ctx(E::mm::kCbColorControl, {0xccu << 16});
    }

    // 8: polygon mode lines on a quad: the outline, no diagonal
    {
        r.ctx(E::mm::kPaSuScModeCntl, {1u << 3 | 1u << 5 | 1u << 8});
        const float a = (10 - 32) / 32.0f, b = (50 - 32) / 32.0f;
        vbuf(r, {vx(a, a, 0, 1), vx(b, a, 0, 1), vx(b, b, 0, 1), vx(a, b, 0, 1)});
        r.clear();
        draw_auto(r, 19, 4);
        no_errors(r, "polygon mode");
        check(!r.px(30, 30)[3] && r.px(30, 9)[3] && r.px(9, 30)[3], "polygon mode lines: %u pixels", covered(r));
        r.ctx(E::mm::kPaSuScModeCntl, {1u << 3 | 0u << 5 | 0u << 8});
        r.clear();
        draw_auto(r, 19, 4);
        check(covered(r) == 4 * 16, "polygon mode points: %u pixels", covered(r));
        r.ctx(E::mm::kPaSuScModeCntl, {0});
    }

    // 9: guard band: CLIP_ADJ 4 draws beyond the viewport when the viewport scissor is wider
    {
        r.ctx(E::mm::kPaClVportXscale, {fu(16), fu(32), fu(16), fu(32), fu(0.5f), fu(0.5f)});
        r.ctx(E::mm::kPaClGbVertClipAdj, {fu(4), fu(4), fu(4), fu(4)});
        r.clear();
        vbuf(r, {vx(-1, -1, 0, 1), vx(3, -1, 0, 1), vx(-1, 3, 0, 1)});
        draw_auto(r, 4, 3);
        no_errors(r, "guard band");
        check(covered(r) > 32 * 32 + 100, "guard band: %u pixels", covered(r));
        r.ctx(E::mm::kPaClGbVertClipAdj, {fu(1), fu(1), fu(1), fu(1)});
        r.clear();
        draw_auto(r, 4, 3);
        check(covered(r) == 32 * 32, "no guard band: %u pixels", covered(r));
        r.ctx(E::mm::kPaClVportXscale, {fu(32), fu(32), fu(32), fu(32), fu(0.5f), fu(0.5f)});
    }

    // 10: linear parameters of clipped vertices in screen space (DX_LINEAR_ATTR_CLIP_ENA), W 2 at one vertex
    {
        r.ctx(E::mm::kPaClClipCntl, {1u << 24});
        r.ctx(E::mm::kSpiPsInputCntl0, {1u << 12});
        r.ctx(E::mm::kSpiPsInControl0, {1u | 1u << 28 | 1u << 29});
        std::vector<V> v = {vx(-1, -1, 0, 1), vx(6, -2, 0, 2), vx(-1, 3, 0, 1)};
        for (V& x : v) x.col[0] = x.pos[0] / x.pos[3], x.col[1] = x.pos[1] / x.pos[3], x.col[2] = 0;
        r.clear();
        vbuf(r, v);
        draw_auto(r, 4, 3);
        no_errors(r, "linear clip");
        uint32_t bad = 0;
        for (uint32_t y = 0; y < kH; ++y)
            for (uint32_t x = 0; x < kW; ++x) {
                const float* c = r.px(x, y);
                if (c[3] == 0) continue;
                if (std::fabs(c[0] - (x + 0.5 - 32) / 32) > 1e-4 || std::fabs(c[1] - (y + 0.5 - 32) / 32) > 1e-4) ++bad;
            }
        check(!bad && covered(r) == kW * kH, "linear parameters after clipping: %u wrong", bad);
        r.ctx(E::mm::kPaClClipCntl, {0});
        r.ctx(E::mm::kSpiPsInputCntl0, {0});
        r.ctx(E::mm::kSpiPsInControl0, {1u | 1u << 28});
    }

    // 11: flat shading with the provoking vertex of lines and quads; FRONT_FACE of lines and points
    {
        r.ctx(E::mm::kSpiInterpControl0, {1});
        r.ctx(E::mm::kSpiPsInputCntl0, {1u << 10});
        const float y = (20.5f - 32) / 32;
        std::vector<V> v = {vx(-0.5f, y, 0, 1), vx(0.5f, y, 0, 1)};
        v[0].col[0] = 1, v[1].col[0] = 2;
        vbuf(r, v);
        for (uint32_t last : {0u, 1u}) {
            r.ctx(E::mm::kPaSuScModeCntl, {last << 19});
            r.clear();
            draw_auto(r, 3, 2);
            no_errors(r, "flat line");
            check(r.px(30, 20)[0] == 1.0f + last, "flat line, PROVOKING_VTX_LAST %u: %g", last, r.px(30, 20)[0]);
        }
        v = {vx(-1, -1, 0, 1), vx(1, -1, 0, 1), vx(1, 1, 0, 1), vx(-1, 1, 0, 1)};
        for (int i = 0; i < 4; ++i) v[i].col[0] = static_cast<float>(i);
        vbuf(r, v);
        for (uint32_t last : {0u, 1u}) {
            r.ctx(E::mm::kPaSuScModeCntl, {last << 19});
            r.clear();
            draw_auto(r, 19, 4);
            uint32_t bad = 0;
            for (uint32_t yy = 0; yy < kH; ++yy)
                for (uint32_t x = 0; x < kW; ++x) bad += r.px(x, yy)[0] != (last ? 3.0f : 0.0f);
            check(!bad, "flat quad, PROVOKING_VTX_LAST %u: %u wrong", last, bad);
        }
        r.ctx(E::mm::kPaSuScModeCntl, {0});
        r.ctx(E::mm::kSpiInterpControl0, {0});
        r.ctx(E::mm::kSpiPsInputCntl0, {0});
        // FRONT_FACE_ENA, channel Y, all bits, GPR 0: points and lines are front faces
        r.ctx(E::mm::kSpiPsInControl0, {1u | 1u << 28, 1u << 8 | 1u << 9 | 1u << 11});
        vbuf(r, {vx(0, 0, 0, 1), vx(0.5f, 0.5f, 0, 1)});
        r.clear();
        draw_auto(r, 2, 2);
        draw_auto(r, 1, 1);
        no_errors(r, "front face");
        check(std::bit_cast<uint32_t>(r.px(32, 32)[1]) == 1 && std::bit_cast<uint32_t>(r.px(40, 40)[1]) == 1,
              "FRONT_FACE of points and lines");
        r.ctx(E::mm::kSpiPsInControl0, {1u | 1u << 28, 0});
    }

    std::printf("pipe model test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails != 0;
}
