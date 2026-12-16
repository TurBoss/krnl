// Host test of the Radeon driver's fixed-function hooks: the packets and registers it sends to an emulated card give the
// picture the software pipe draws from the same state and triangles
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define main fixed_main
#include "gpu-srv/test/fixed_test.cc"
#undef main
#include "drivers/ati-radeon/driver.cc"
#include "drivers/ati-radeon/test/emu.h"
#include <set>

extern "C" {
char __user_image_end[16]; // for the probe, which is not part of this test
}
using namespace soft;
namespace i2c {
void udelay(uint32_t) {}
} // namespace i2c

static emu::Card g_emu;
static std::string g_where;

namespace fb::radeon {
uint32_t r32(uintptr_t, uintptr_t off) { return g_emu.read(static_cast<uint32_t>(off)); }
void w32(uintptr_t, uintptr_t off, uint32_t v) { g_emu.write(static_cast<uint32_t>(off), v); }
} // namespace fb::radeon

namespace {

using abi::PipeCompare;
using abi::PipeEnvOp;
using abi::PipeEnvOperand;
using abi::PipeEnvSrc;
using abi::PipeTexTarget;
using fb::g_radeon;

enum CardKind { kR100Cp, kRv100Cp, kRv200Cp, kRv100Mmio, kRv200Mmio, kCards };
const char* const kName[kCards] = {"R100, ring", "RV100, ring", "RV200, ring", "RV100, registers", "RV200, registers"};
bool has_ring(CardKind k) { return k <= kRv200Cp; }

std::set<std::string> g_notes;
void on_missing(const fb::FbDev*, const char* mode) { g_notes.insert(mode); }

constexpr uint32_t kW = 320, kH = 200, kColorAt = 1 << 20, kDepthAt = 2 << 20, kTexAt = 4 << 20, kMcBase = 0xd0000000;
alignas(4096) uint32_t g_ring_mem[4096];

fb::FbDev* dev() { return &g_radeon.base; }

void open_card(CardKind k) {
    g_emu = emu::Card{};
    g_emu.chip = k == kR100Cp ? emu::Card::kR100 : k == kRv200Cp || k == kRv200Mmio ? emu::Card::kRv200 : emu::Card::kRv100;
    g_emu.vram.assign(16u << 20, 0), std::fill(g_vram.begin(), g_vram.end(), 0), std::fill(std::begin(g_ring_mem), std::end(g_ring_mem), 0);
    g_emu.base = kMcBase, g_emu.ring = reinterpret_cast<uint8_t*>(g_ring_mem), g_emu.ring_pa = 0x01000000, g_emu.ring_dwords = fb::kCpRingDwords;
    g_emu.error = [](const std::string& s) { check(false, "card: %s (%s)", s.c_str(), g_where.c_str()); };
    fb::RadeonDev& r = g_radeon;
    r = fb::RadeonDev{};
    r.mmio = 0x1000, r.mc_fb_base = kMcBase;
    r.chipset = g_emu.chip == emu::Card::kR100 ? fb::RadeonChipset::kR100 : g_emu.chip == emu::Card::kRv200 ? fb::RadeonChipset::kRv200 : fb::RadeonChipset::kRv100;
    r.base.pixels = reinterpret_cast<volatile uint32_t*>(g_emu.vram.data()), r.base.vram_bytes = g_emu.vram.size();
    r.base.width = kW, r.base.height = kH, r.base.pitch = kW * 4, r.base.mode_missing = on_missing;
    r.cp_dma_va = reinterpret_cast<uintptr_t>(g_ring_mem), r.cp_dma_pa = g_emu.ring_pa, r.cp_enabled = has_ring(k);
    fb::radeon_init_2d(&r), fb::radeon_init_pipe(r.base);
}

// What the CPU reads after this is what was drawn
void finish() {
    fb::radeon_wait_idle(dev());
    check(g_emu.clean(), "%s: caches not written back", g_where.c_str());
}

// --- texture environments against the GL formulas ---

double env_gl(const abi::PipeTexEnv& e, int k, const emu::Color* src) { // src: texture, constant, primary, previous, 8: unit 0
    auto arg = [&](int i, int c) {
        const uint32_t s = c == 3 ? e.src_a[i] : e.src_rgb[i], o = c == 3 ? e.operand_a[i] : e.operand_rgb[i];
        const double v = src[s].c[c == 3 || o >= 2 ? 3 : c];
        return o & 1 ? 1 - v : v;
    };
    const auto op = static_cast<PipeEnvOp>(k == 3 && static_cast<PipeEnvOp>(e.op_rgb) != PipeEnvOp::kDot3Rgba ? e.op_a : e.op_rgb);
    if (op == PipeEnvOp::kDot3Rgb || op == PipeEnvOp::kDot3Rgba) {
        double d = 0;
        for (int i = 0; i < 3; ++i) d += 4 * (arg(0, i) - 0.5) * (arg(1, i) - 0.5);
        return emu::sat(d * (1 << e.shift_rgb));
    }
    const double a = arg(0, k), b = arg(1, k), c = arg(2, k);
    double r = 0;
    switch (op) {
    case PipeEnvOp::kReplace: r = a; break;
    case PipeEnvOp::kModulate: r = a * b; break;
    case PipeEnvOp::kAdd: r = a + b; break;
    case PipeEnvOp::kAddSigned: r = a + b - 0.5; break;
    case PipeEnvOp::kInterpolate: r = a * c + b * (1 - c); break;
    case PipeEnvOp::kSubtract: r = a - b; break;
    default: break;
    }
    return emu::sat(r * (1 << (k == 3 ? e.shift_a : e.shift_rgb)));
}

emu::Color random_color() {
    emu::Color c;
    for (double& v : c.c) v = rnd(256) / 255.0;
    return c;
}
// A colour in steps of 1/255, which the registers hold
void rand_reg(float* o) {
    for (int i = 0; i < 4; ++i) o[i] = static_cast<float>(rnd(256)) / 255;
}
P::State* new_state(P::Fixed& f) {
    auto* s = new P::State;
    s->ff = &f;
    return s;
}
void plain_env(abi::PipeTexEnv& e) { // GL_MODULATE
    e = {};
    e.op_rgb = e.op_a = static_cast<uint32_t>(PipeEnvOp::kModulate);
    e.src_rgb[1] = e.src_a[1] = static_cast<uint32_t>(PipeEnvSrc::kPrevious);
    for (uint32_t& o : e.operand_a) o = static_cast<uint32_t>(PipeEnvOperand::kAlpha);
    rand_reg(e.constant);
}
uint32_t rand_src(uint32_t units) { // of an argument: a texture of the units in use too
    const uint32_t s = rnd(7);
    return s >= 4 && units >> (s - 4) & 1 ? 8 + s - 4 : s & 3;
}

// Every mode with every source and operand on each of the units
void test_env(uint32_t rounds) {
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    fb::FbDev d;
    d.mode_missing = on_missing;
    uint32_t all = 0;
    double worst = 0;
    auto run = [&](uint32_t units, uint32_t stage) {
        const abi::PipeTexEnv& e = f->unit[stage].env;
        g_notes.clear(), ++all;
        fb::radeon::Regs r;
        fb::radeon::combiner_regs(&d, *st, units, r);
        check(g_notes.empty() && (r[fb::radeon::kPpCntl] & 0x70) == units << 4, "environment of unit %u", stage);
        for (uint32_t i = 0; i < rounds; ++i) {
            emu::Color src[11] = {{}, {}, random_color(), {}, {}, {}, {}, {}, random_color(), random_color(), random_color()}, want = src[2];
            emu::Color hw[8] = {{}, src[2], src[2], random_color(), {}, src[8], src[9], src[10]};
            for (uint32_t s = 0; s < 3; ++s) {
                if (r[fb::radeon::kPpCntl] & 0x1000u << s)
                    hw[4] = emu::unpack(r.unit(s, fb::radeon::kTxFactor)), hw[1] = emu::combine(r.unit(s, fb::radeon::kTxColorBlend), r.unit(s, fb::radeon::kTxAlphaBlend), hw);
                if (!(units >> s & 1)) continue;
                src[0] = src[8 + s], src[1] = emu::unpack(fb::radeon::pack_constant(f->unit[s].env.constant)), src[3] = want;
                emu::Color o;
                for (int k = 0; k < 4; ++k) o.c[k] = env_gl(f->unit[s].env, k, src);
                want = o;
            }
            double err = 0;
            for (int k = 0; k < 4; ++k) err = std::max(err, std::fabs(hw[1].c[k] - want.c[k]));
            worst = std::max(worst, err);
            if (err > 1e-6) {
                check(false, "unit %u of %u: rgb op %u src %u %u %u operand %u %u %u shift %u, alpha op %u src %u %u %u operand %u %u %u shift %u: %08x %08x, error %g", stage,
                      units, e.op_rgb, e.src_rgb[0], e.src_rgb[1], e.src_rgb[2], e.operand_rgb[0], e.operand_rgb[1], e.operand_rgb[2], e.shift_rgb, e.op_a, e.src_a[0],
                      e.src_a[1], e.src_a[2], e.operand_a[0], e.operand_a[1], e.operand_a[2], e.shift_a, r.unit(stage, fb::radeon::kTxColorBlend),
                      r.unit(stage, fb::radeon::kTxAlphaBlend), err);
                return;
            }
        }
        ++g_pass;
    };
    for (uint32_t stage = 0; stage < 3; ++stage)
        for (uint32_t op = 0; op < 8; ++op) {
            const uint32_t n = op == 0 ? 1 : op == static_cast<uint32_t>(PipeEnvOp::kInterpolate) ? 3 : 2, shifts = op < 6 ? 3 : 1;
            for (uint32_t shift = 0; shift < shifts; ++shift)
                for (uint32_t i = 0; i < 1u << 4 * n; ++i) { // 2 bits of source and of operand for each argument
                    const uint32_t units = rnd(8) | 1u << stage;
                    for (uint32_t u = 0; u < 3; ++u) plain_env(f->unit[u].env);
                    abi::PipeTexEnv& e = f->unit[stage].env;
                    e.op_rgb = op, e.shift_rgb = shift;
                    for (uint32_t k = 0; k < n; ++k) e.src_rgb[k] = i >> 4 * k & 3, e.operand_rgb[k] = i >> (4 * k + 2) & 3;
                    if (rnd(2)) e.src_rgb[rnd(n)] = rand_src(units); // a texture of another unit
                    run(units, stage);
                    if (op >= 6) continue;
                    plain_env(e), e.op_a = op, e.shift_a = shift, e.op_rgb = one_in(4) ? 6 : 1;
                    for (uint32_t k = 0; k < n; ++k) e.src_a[k] = i >> 4 * k & 3, e.operand_a[k] = 2 + (i >> (4 * k + 2) & 1);
                    if (rnd(2)) e.src_a[rnd(n)] = rand_src(units);
                    run(units, stage);
                }
        }
    printf("%u environments, largest error %.3g\n", all, worst);
}

// --- pictures ---

enum Classic { kModulateEnv, kReplaceEnv, kDecal, kBlendEnv, kAddEnv, kCombine, kClassics };
// What libGL makes of glTexEnv for an RGBA texture (GL 2.1 table 3.22)
void classic_env(abi::PipeTexEnv& e, Classic c, uint32_t units) {
    constexpr auto S = [](PipeEnvSrc s) { return static_cast<uint32_t>(s); };
    plain_env(e);
    switch (c) {
    case kReplaceEnv: e.op_rgb = e.op_a = static_cast<uint32_t>(PipeEnvOp::kReplace); break;
    case kDecal:
        e.op_rgb = static_cast<uint32_t>(PipeEnvOp::kInterpolate), e.operand_rgb[2] = static_cast<uint32_t>(PipeEnvOperand::kAlpha);
        e.op_a = static_cast<uint32_t>(PipeEnvOp::kReplace), e.src_a[0] = S(PipeEnvSrc::kPrevious);
        break;
    case kBlendEnv: e.op_rgb = static_cast<uint32_t>(PipeEnvOp::kInterpolate), e.src_rgb[0] = S(PipeEnvSrc::kConstant); break;
    case kAddEnv: e.op_rgb = static_cast<uint32_t>(PipeEnvOp::kAdd); break;
    case kCombine:
        e.op_rgb = rnd(8), e.op_a = rnd(6), e.shift_rgb = e.op_rgb < 6 && one_in(3), e.shift_a = one_in(3);
        for (int i = 0; i < 3; ++i) e.src_rgb[i] = rand_src(units), e.src_a[i] = rand_src(units), e.operand_rgb[i] = rnd(4), e.operand_a[i] = 2 + rnd(2);
        break;
    default: break;
    }
}

const uint8_t* ref_bytes() { return reinterpret_cast<const uint8_t*>(g_vram.data()); }

P::Texture make_texture(PipeTexTarget target, uint32_t w, uint32_t h, PipeFmt fmt, uint32_t levels, uint32_t at) {
    P::Texture t;
    const bool cube = target == PipeTexTarget::kCube;
    t.fmt = fmt, t.target = target, t.width = w, t.height = h, t.depth = cube ? 6 : 1, t.levels = levels, t.driver_layout = true;
    const P::FmtInfo& fi = P::fmt_info(fmt);
    const uint32_t n = fi.bytes, block = fi.compressed ? 4 : 1;
    const uint64_t size = fb::radeon_pipe_tex_size(dev(), t);
    check(size && size >= P::linear_size(fmt, target, w, h, 1, levels, 1) && size <= 0x40000, "texture %ux%u format %u: %lu bytes", w, h, static_cast<uint32_t>(fmt), static_cast<unsigned long>(size));
    t.mem = {at, std::max(size, P::linear_size(fmt, target, w, h, t.depth, levels, 1))};
    for (uint32_t layer = 0; layer < t.depth; ++layer)
        for (uint32_t l = 0; l < levels; ++l) {
            const uint32_t lw = std::max(w >> l, 1u), lh = std::max(h >> l, 1u), bw = (lw + block - 1) / block, bh = (lh + block - 1) / block;
            std::vector<uint8_t> px(size_t{bw} * bh * n);
            for (uint32_t y = 0; y < bh; ++y)
                for (uint32_t x = 0; x < bw; ++x) {
                    auto wave = [&](uint32_t v, uint32_t m) { return static_cast<uint32_t>(127.5 + 127.5 * std::sin(6.2831853 * v / m)); };
                    const uint32_t r = wave(x + layer * bw / 6, bw), g = wave(y, bh), b = 128 + 20 * layer, a = fmt == PipeFmt::kB5G5R5A1Unorm ? 255 : 255 - wave(x + y, bw) / 2;
                    const uint32_t c565 = (r >> 3) << 11 | (g >> 2) << 5 | b >> 3;
                    uint8_t* o = &px[(size_t{y} * bw + x) * n];
                    if (block > 1) { // ends close to each other, every index, either order
                        const uint32_t c2 = c565 ^ 0x0841;
                        const uint32_t ends = rnd(2) ? c565 | c2 << 16 : c2 | c565 << 16, pick = rnd(0x10000) | rnd(0x10000) << 16;
                        memcpy(o + n - 8, &ends, 4), memcpy(o + n - 4, &pick, 4);
                        if (n == 16) {
                            for (int i = 0; i < 8; ++i) o[i] = static_cast<uint8_t>(fmt == PipeFmt::kBc2Unorm ? (a >> 4) * 17 : rnd(256));
                            if (fmt == PipeFmt::kBc3Unorm) o[0] = static_cast<uint8_t>(a), o[1] = static_cast<uint8_t>(a > 12 && rnd(2) ? a - 12 : std::min(a + 12, 255u));
                        }
                        continue;
                    }
                    const uint32_t v = n == 4 ? a << 24 | r << 16 | g << 8 | b : fmt == PipeFmt::kB5G6R5Unorm ? c565
                                       : fmt == PipeFmt::kB4G4R4A4Unorm ? (a >> 4) << 12 | (r >> 4) << 8 | (g >> 4) << 4 | b >> 4
                                                                        : (a >> 7) << 15 | (r >> 3) << 10 | (g >> 3) << 5 | b >> 3;
                    memcpy(o, &v, n);
                }
            const uint32_t cut = bh > 1 ? 1 + rnd(bh - 1) : bh; // in pieces, as glTexSubImage2D does
            bool ok = fb::radeon_pipe_tex_write(dev(), t, l, layer, 0, 0, lw, std::min(cut * block, lh), px.data());
            if (cut < bh) ok &= fb::radeon_pipe_tex_write(dev(), t, l, layer, 0, cut * block, lw, lh - cut * block, &px[size_t{cut} * bw * n]);
            std::vector<uint8_t> back(px.size());
            ok &= fb::radeon_pipe_tex_read(dev(), t, l, layer, 0, 0, lw, lh, back.data());
            memcpy(g_mem + t.mem.vram + P::linear_offset(t, l, layer), px.data(), px.size());
            check(ok && back == px, "texture %ux%u format %u level %u read back", w, h, static_cast<uint32_t>(fmt), l);
        }
    return t;
}

// A window's buffer, with its depth in tiles where the card wants that
P::Surface window(PipeFmt fmt, uint32_t at) {
    P::Surface s;
    s.fmt = fmt, s.width = s.tex_width = kW, s.height = s.tex_height = kH, s.pitch = kW * P::fmt_info(fmt).bytes;
    const uint64_t tiled = P::fmt_info(fmt).kind == P::kDepth ? fb::radeon_pipe_zs_size(dev(), fmt, kW, kH, s.pitch) : 0;
    s.driver_zs = tiled, s.mem = {at, std::max(tiled, uint64_t{s.pitch} * kH)};
    return s;
}
// A level of a texture, as gpu-srv describes it to a driver with a layout of its own
P::Surface level_of(const P::Texture& t, uint32_t level, uint32_t layer) {
    P::Surface s;
    s.fmt = t.fmt, s.target = t.target, s.width = std::max(t.width >> level, 1u), s.height = std::max(t.height >> level, 1u), s.level = level, s.layer = layer;
    s.tex_width = t.width, s.tex_height = t.height, s.depth = t.depth, s.levels = t.levels, s.mem = t.mem;
    return s;
}

// All pixels of a surface: of the card through the driver's hook for reading, of the software linear
std::vector<uint32_t> pixels(const P::Surface& s, bool card) {
    const uint32_t n = P::fmt_info(s.fmt).bytes;
    std::vector<uint8_t> raw(size_t{s.width} * s.height * n);
    if (card) {
        P::Texture t;
        t.fmt = s.fmt, t.target = s.target, t.width = s.tex_width, t.height = s.tex_height, t.depth = s.depth, t.levels = s.levels, t.mem = s.mem;
        t.pitch = s.pitch, t.driver_zs = s.driver_zs, t.driver_layout = !s.pitch;
        check(fb::radeon_pipe_tex_read(dev(), t, s.level, s.layer, 0, 0, s.width, s.height, raw.data()), "reading a surface");
    } else {
        const P::Surface l = tight(s);
        for (uint32_t y = 0; y < s.height; ++y) memcpy(&raw[size_t{y} * s.width * n], ref_bytes() + l.mem.vram + y * l.pitch, s.width * n);
    }
    std::vector<uint32_t> v(size_t{s.width} * s.height);
    for (size_t i = 0; i < v.size(); ++i) memcpy(&v[i], &raw[i * n], n);
    return v;
}
uint32_t distance(PipeFmt f, uint32_t a, uint32_t b) { // largest difference of a component in 255ths
    uint32_t d = 0;
    auto part = [&](int shift, int bits) {
        const int m = (1 << bits) - 1, x = static_cast<int>(a >> shift & m), y = static_cast<int>(b >> shift & m);
        d = std::max(d, static_cast<uint32_t>(std::abs(x - y) * 255 / m));
    };
    if (f == PipeFmt::kB5G6R5Unorm) part(11, 5), part(5, 6), part(0, 5);
    else if (f == PipeFmt::kZ16Unorm) return static_cast<uint32_t>(std::abs(static_cast<int>(a) - static_cast<int>(b)));
    else if (f == PipeFmt::kZ24UnormS8Uint) return a >> 24 != b >> 24 ? 1u << 24 : static_cast<uint32_t>(std::abs(static_cast<int>(a & 0xffffff) - static_cast<int>(b & 0xffffff)));
    else part(24, 8), part(16, 8), part(8, 8), part(0, 8);
    return d;
}

struct Triangles {
    std::vector<float> data;
    fb::tnl::Batch b;
};
float grid(float lo, float hi) { return std::floor(frnd(lo, hi) * 8) / 8; } // the steps of the card
void random_triangles(Triangles& t, uint32_t n, uint32_t units, const P::State& st, bool extreme, bool sum, bool flat_color) {
    t.b = {}, t.b.units = units ? 32 - static_cast<uint32_t>(__builtin_clz(units)) : 0, t.b.stride = 6 + 4 * t.b.units, t.b.verts = n * 3;
    t.data.assign(size_t{t.b.verts} * t.b.stride, 0);
    for (uint32_t i = 0; i < n; ++i) {
        const bool persp = t.b.units && rnd(2);
        const float cx = frnd(0, kW), cy = frnd(0, kH), size = n > 100 ? frnd(3, 30) : one_in(8) ? 900 : frnd(5, 120);
        const uint32_t flat[2] = {rnd(~0u), rnd(~0u)};
        const float zc = frnd(0.1f, 0.9f), q = one_in(2) ? 1.0f : frnd(0.5f, 2);
        for (uint32_t k = 0; k < 3; ++k) {
            fb::tnl::Vertex v;
            v.x = grid(cx - size, cx + size), v.y = grid(cy - size, cy + size);
            v.z = std::clamp(zc + frnd(-0.1f, 0.1f), 0.0f, 1.0f), v.rhw = persp ? frnd(0.3f, 1.5f) : 1.0f;
            const bool one = persp || flat_color; // the card has colours linear on the screen, the software pipe with perspective
            v.argb = one ? flat[0] : rnd(~0u) ^ rnd(~0u) << 9, v.spec = one ? flat[1] : rnd(~0u) ^ rnd(~0u) << 9;
            if (!sum) v.spec &= 0xff000000u;
            if (extreme) v.argb = (flat[0] & 1 ? 255u << 24 : 0) | (flat[0] & 2 ? 255u << 16 : 0) | (flat[0] & 4 ? 255u << 8 : 0) | (flat[0] & 8 ? 255u : 0);
            float* o = &t.data[size_t{i * 3 + k} * t.b.stride];
            memcpy(o, &v, sizeof(v));
            for (uint32_t u = 0; u < t.b.units; ++u) {
                const P::Texture& tex = st.tex[1][u].tex;
                const float at = u ? 0.9f : 0.6f, so = static_cast<float>(static_cast<int>(flat[0] >> 8 & 15)) - 8;
                float c[4] = {((v.x - cx) / 64 * at + so) * q, ((v.y - cy) / 64 * at - so) * q, 0, q};
                if (tex.target == PipeTexTarget::kRect) {
                    c[0] = (c[0] / q - so) * static_cast<float>(tex.width) * q, c[1] = (c[1] / q + so) * static_cast<float>(tex.height) * q;
                } else if (tex.target == PipeTexTarget::kCube) { // directions around one, away from the zero vector
                    const uint32_t dir = flat[1] >> 8;
                    for (int a = 0; a < 3; ++a) c[a] = (dir >> a & 1 ? 1.0f : -1.0f) * (dir >> 3 & 3) * 0.5f + frnd(-0.9f, 0.9f) + (dir >> 5 & 3) * (a == 1 ? 0.9f : 0.2f);
                    c[3] = 1;
                }
                memcpy(o + 6 + 4 * u, c, 16);
            }
        }
    }
    t.b.data = t.data.data();
}

// The software pipe addresses its depth buffer in rows
void on_reference(P::State& st, const P::Clear* c, const fb::tnl::Batch* b) {
    const bool tiled = st.zs.driver_zs;
    st.zs.driver_zs = false;
    if (c) card_clear(nullptr, st, *c);
    if (b) card_draw(nullptr, st, *b);
    st.zs.driver_zs = tiled;
}
bool clear_both(P::State& st, const P::Clear& c) {
    const bool ok = fb::radeon_pipe_clear(dev(), st, c);
    on_reference(st, &c, nullptr);
    return ok;
}

// Draws with the hooks of today's libGL in between, which have to work from any state
uint64_t old_hooks() {
    uint32_t tex[32 * 32];
    for (uint32_t i = 0; i < 1024; ++i) tex[i] = 0xff000000u | i * 0x3779b1u;
    constexpr uint32_t kAt = 12 << 20, kZ = 13 << 20, kT = 14 << 20;
    memcpy(&g_emu.vram[kT], tex, sizeof(tex));
    fb::radeon_hw_set_3d_state(dev(), 0, 0, 0, 0, 0), fb::radeon_hw_set_tex_meta(dev(), 0, 0, 1, nullptr);
    fb::radeon_hw_fill_rect(dev(), kAt, kW, 0, 0, kW, kH, 0x102030), fb::radeon_hw_clear_z16(dev(), kZ, kW, kW, kH, 0xffff);
    fb::radeon_hw_draw_gouraud_tri(dev(), kAt, kW, kZ, true, 10, 10, 20000, 0xffff0000, 300, 50, 30000, 0xff00ff00, 120, 190, 10000, 0xff0000ff);
    abi::GpuWarpVtx1F v[3] = {};
    for (int i = 0; i < 3; ++i) {
        const float f[4] = {i == 1 ? 310.0f : 20.0f, i == 2 ? 180.0f : 5.0f, 0.3f, 1.0f}, uv[2] = {i == 1 ? 3.0f : 0.0f, i == 2 ? 3.0f : 0.0f};
        const uint32_t c[2] = {0xff80c0ff, 0xff000000};
        auto* o = reinterpret_cast<uint8_t*>(&v[i]);
        memcpy(o, f, 16), memcpy(o + 16, c, 8), memcpy(o + 24, uv, 8);
    }
    static_assert(sizeof(abi::GpuWarpVtx1F) == 32);
    const uint64_t before = g_emu.triangles;
    fb::radeon_hw_draw_tex_tris_f(dev(), kAt, kW, kZ, true, kT, 32, 32, v, 1), fb::radeon_wait_idle(dev());
    check(g_emu.triangles > before, "the old hooks draw");
    uint64_t h = 1469598103934665603ull;
    for (const uint32_t at : {kAt, kZ})
        for (uint32_t i = 0; i < kW * kH * (at == kAt ? 4 : 2); ++i) h = (h ^ g_emu.vram[at + i]) * 1099511628211ull;
    return h;
}

// Old and new draws in turn with nothing in between, against the same ones with all registers sent again
void test_mixed(CardKind kind) {
    std::vector<uint8_t> seen[2];
    const uint64_t seed = g_seed;
    for (const bool apart : {true, false}) {
        g_seed = seed, open_card(kind);
        g_where = std::string(kName[kind]) + ", old and new draws";
        auto f = std::make_unique<P::Fixed>();
        std::unique_ptr<P::State> st(new_state(*f));
        st->ncolor = 1, st->color[0] = window(PipeFmt::kB5G6R5Unorm, kColorAt), st->zs = window(PipeFmt::kZ24UnormS8Uint, kDepthAt);
        st->ds.depth_test = st->ds.depth_write = true, st->ds.depth_func = PipeCompare::kGreaterEqual, st->blend[0].color_mask = 5;
        f->fog = abi::PipeFog::kLinear, f->fog_color[0] = 1, f->alpha_func = PipeCompare::kGreater, f->alpha_ref = 0.25f;
        fb::radeon_hw_set_3d_state(dev(), abi::k3dStateAlphaTest, 0, 0, 0, 0), fb::radeon_hw_set_tex_meta(dev(), 0, 0, 1, nullptr);
        for (uint32_t i = 0; i < 6; ++i) {
            auto at = [] { return static_cast<int32_t>(rnd(kH)); };
            fb::radeon_hw_draw_gouraud_tri(dev(), 12 << 20, kW, 13 << 20, true, at(), at(), 20000, 0xffff0000, at(), at(), 30000, 0xff00ff00, at(), at(), 10000, 0xff0000ff);
            if (apart) fb::radeon_invalidate_cache(&g_radeon);
            Triangles tri;
            random_triangles(tri, 2, 0, *st, false, false, false);
            fb::radeon_draw_tris(dev(), *st, tri.b);
            if (apart) fb::radeon_invalidate_cache(&g_radeon);
        }
        finish();
        seen[apart] = g_emu.vram;
    }
    check(seen[0] == seen[1], "%s: registers of one are left for the other", g_where.c_str());
}

// A texture written between two draws that have the rest of the state in common
void test_upload(CardKind kind) {
    open_card(kind);
    g_where = std::string(kName[kind]) + ", upload";
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    st->ncolor = 1, st->color[0] = window(PipeFmt::kB8G8R8A8Unorm, kColorAt);
    f->unit[0].flags = abi::kPipeEnvEnable;
    plain_env(f->unit[0].env), f->unit[0].env.op_rgb = f->unit[0].env.op_a = static_cast<uint32_t>(PipeEnvOp::kReplace);
    P::TexBinding& b = st->tex[1][0];
    b.tex = make_texture(PipeTexTarget::k2D, 8, 8, PipeFmt::kB8G8R8A8Unorm, 1, kTexAt), b.samp.mip = abi::PipeMipFilter::kNone;
    Triangles tri;
    random_triangles(tri, 1, 1, *st, false, false, false);
    const float at[3][2] = {{-1, -1}, {3 * kW, -1}, {-1, 3 * kH}};
    for (uint32_t i = 0; i < 3; ++i) memcpy(&tri.data[i * tri.b.stride], at[i], 8);
    for (uint32_t i = 0; i < 4; ++i) {
        const std::vector<uint32_t> px(64, rnd(~0u));
        const bool ok = fb::radeon_pipe_tex_write(dev(), b.tex, 0, 0, 0, 0, 8, 8, px.data()) && fb::radeon_draw_tris(dev(), *st, tri.b);
        finish();
        check(ok && pixels(st->color[0], true) == std::vector<uint32_t>(size_t{kW} * kH, px[0]), "%s %u", g_where.c_str(), i);
    }
}

// A copy in one surface, overlapping or not, or to another one: every byte of the card's memory
void test_blit(const P::Surface& from) {
    P::Surface to = from;
    if (rnd(2)) to.mem.vram = 8 << 20;
    const uint32_t n = P::fmt_info(from.fmt).bytes, w = 1 + rnd(200), h = 1 + rnd(120);
    const P::Rect sr{rnd(kW - w), rnd(kH - h), w, h};
    P::Rect dr{rnd(kW - w), rnd(kH - h), w, h};
    if (rnd(2)) dr.x = std::min(sr.x + rnd(8), kW - w), dr.y = std::min(sr.y + rnd(3), kH - h);
    for (uint32_t i = 0; i < kW * kH * n; ++i) g_emu.vram[from.mem.vram + i] = static_cast<uint8_t>(rnd(256));
    std::vector<uint8_t> want = g_emu.vram;
    for (uint32_t y = 0; y < h; ++y)
        memcpy(&want[to.mem.vram + (dr.y + y) * to.pitch + dr.x * n], &g_emu.vram[from.mem.vram + (sr.y + y) * from.pitch + sr.x * n], w * n);
    const bool ok = fb::radeon_pipe_blit(dev(), to, dr, from, sr, abi::PipeFilter::kNearest, false, false);
    finish();
    if (from.driver_zs) return (void)check(!ok, "%s: blit of tiled depth", g_where.c_str());
    check(ok && want == g_emu.vram, "%s: blit of %ux%u from %u,%u to %u,%u", g_where.c_str(), w, h, sr.x, sr.y, dr.x, dr.y);
}

// The hooks of the 2D commands: every byte of the card's memory after each
void test_2d(CardKind kind, uint32_t rounds) {
    open_card(kind);
    std::vector<uint8_t> want = g_emu.vram;
    for (uint32_t round = 0; round < rounds; ++round) {
        const uint32_t op = rnd(5), cpp = op == 3 ? 2 : 4, pitch = 32 * (2 + rnd(9)), at = 4 * (1 + rnd(800000)), from = one_in(2) ? at : 4 * (1 + rnd(800000));
        const uint32_t w = op == 2 ? 8 * (1 + rnd(pitch / 8 - 1)) : 4 + rnd(pitch - 4), h = 4 + rnd(150), c = rnd(0x1000000), c2 = rnd(0x1000000);
        const uint32_t x = op >= 3 ? 0 : rnd(pitch - w + 1), y = op >= 3 ? 0 : rnd(50), sx = rnd(pitch - w + 1), sy = rnd(50);
        auto row = [&](std::vector<uint8_t>& v, uint32_t base, uint32_t l) { return &v[base + l * pitch * cpp]; };
        std::vector<uint32_t> px(w * h, c);
        bool ok = false;
        g_where = std::string(kName[kind]) + ", 2D hook " + std::to_string(op);
        if (op == 0) {
            ok = fb::radeon_hw_fill_rect(dev(), at, pitch, x, y, w, h, c);
        } else if (op == 1) {
            if (at != from && at < from + (sy + h) * pitch * 4 && from < at + (y + h) * pitch * 4) continue; // the hook takes whole surfaces
            for (uint32_t i = 0; i < 4096; ++i) want[from + rnd((sy + h) * pitch * 4)] = static_cast<uint8_t>(rnd(256));
            g_emu.vram = want;
            for (uint32_t l = 0; l < h; ++l) memcpy(&px[l * w], row(want, from, sy + l) + sx * 4, w * 4);
            ok = fb::radeon_hw_blit_2d(dev(), at, from, pitch, x, y, sx, sy, w, h);
        } else if (op == 2) {
            std::vector<uint8_t> bits(w / 8 * h);
            for (uint32_t i = 0; i < w * h; ++i) {
                if (!(i & 7)) bits[i / 8] = static_cast<uint8_t>(rnd(256));
                px[i] = bits[i / 8] >> (7 - (i & 7)) & 1 ? c : c2;
            }
            ok = fb::radeon_hw_blit_mono1bpp(dev(), at, pitch, x, y, w, h, c, c2, bits.data(), bits.size());
        } else if (op == 3) {
            ok = fb::radeon_hw_clear_z16(dev(), at, pitch, w, h, static_cast<uint16_t>(c));
        } else {
            const uint32_t which = 1 + rnd(3), mask = (which & 1 ? 0xffffffu : 0u) | (which & 2 ? 0xff000000u : 0u);
            ok = fb::radeon_hw_clear_z24s8(dev(), at, pitch, w, h, c << 8, which);
            for (uint32_t l = 0; l < h; ++l) memcpy(&px[l * w], row(want, at, l), w * 4);
            for (uint32_t& p : px) p = (p & ~mask) | (c << 8 & mask);
        }
        for (uint32_t l = 0; l < h; ++l)
            for (uint32_t i = 0; i < w; ++i) memcpy(row(want, at, y + l) + (x + i) * cpp, &px[l * w + i], cpp);
        finish();
        check(ok && want == g_emu.vram, "%s, %ux%u at %u,%u of %x, pitch %u", g_where.c_str(), w, h, x, y, at, pitch);
        want = g_emu.vram;
    }
}

struct Totals {
    uint64_t scenes = 0, drawn = 0, differ = 0;
};

void random_sampler(P::Sampler& s, P::Texture& t) {
    s = {};
    const bool rect = t.target == PipeTexTarget::kRect, cube = t.target == PipeTexTarget::kCube;
    constexpr abi::PipeWrap kClamps[3] = {abi::PipeWrap::kClampToEdge, abi::PipeWrap::kClamp, abi::PipeWrap::kClampToBorder};
    for (int i = 0; i < 2; ++i) s.wrap[i] = rect || cube ? kClamps[rnd(3)] : static_cast<abi::PipeWrap>(rnd(6));
    // the two clamps that see the border need different modes of it for the whole unit
    for (int i = 0; i < 2; ++i)
        if (s.wrap[i] == abi::PipeWrap::kClamp && s.wrap[1 - i] == abi::PipeWrap::kClampToBorder) s.wrap[i] = abi::PipeWrap::kClampToBorder;
    s.min = rnd(4) ? abi::PipeFilter::kLinear : abi::PipeFilter::kNearest, s.mag = rnd(4) ? abi::PipeFilter::kLinear : abi::PipeFilter::kNearest;
    s.mip = rect || cube ? abi::PipeMipFilter::kNone : static_cast<abi::PipeMipFilter>(rnd(3));
    if (cube) s.min = s.mag, s.cube_faces = true;
    for (const abi::PipeWrap w : s.wrap)
        if (w == abi::PipeWrap::kClamp) s.min = s.mag; // the coordinate of GL_CLAMP ends at the edge for both or none
    rand_reg(s.border);
    if (one_in(3) && s.mip != abi::PipeMipFilter::kNone) { // in the steps of the card, off their ends
        const int k = static_cast<int>(rnd(180)) - 60;
        s.lod_bias = (static_cast<float>(k) + 0.01f) / (k < 0 ? 127.5f : 31.875f);
    }
    if (t.levels <= 3 || s.mip == abi::PipeMipFilter::kNone) return;
    if (one_in(5)) t.base_level = 1, t.max_level = 2;
    else if (one_in(5)) s.min = s.mag, s.min_lod = static_cast<float>(rnd(2)), s.max_lod = s.min_lod + static_cast<float>(rnd(3));
}

void test_pictures(CardKind kind, uint32_t rounds) {
    open_card(kind);
    g_where = std::string(kName[kind]) + ", old hooks";
    const uint64_t old = old_hooks();
    const bool r100 = kind == kR100Cp;
    std::vector<P::Texture> tex;
    auto add = [&](PipeTexTarget target, uint32_t w, uint32_t h, PipeFmt f, uint32_t levels) { tex.push_back(make_texture(target, w, h, f, levels, kTexAt + static_cast<uint32_t>(tex.size()) * 0x40000)); };
    add(PipeTexTarget::k2D, 64, 64, PipeFmt::kB8G8R8A8Unorm, 7), add(PipeTexTarget::k2D, 128, 32, PipeFmt::kB5G6R5Unorm, 8);
    add(PipeTexTarget::k2D, 32, 64, PipeFmt::kB4G4R4A4Unorm, 7), add(PipeTexTarget::k2D, 16, 16, PipeFmt::kB5G5R5A1Unorm, 5);
    add(PipeTexTarget::k2D, 64, 32, PipeFmt::kBc1Unorm, 7), add(PipeTexTarget::k2D, 32, 32, PipeFmt::kBc2Unorm, 6), add(PipeTexTarget::k2D, 64, 64, PipeFmt::kBc3Unorm, 7);
    add(PipeTexTarget::kRect, 75, 51, PipeFmt::kB8G8R8A8Unorm, 1), add(PipeTexTarget::kRect, 64, 33, PipeFmt::kB5G6R5Unorm, 1);
    add(PipeTexTarget::kCube, 32, 32, PipeFmt::kB8G8R8A8Unorm, 1), add(PipeTexTarget::kCube, 64, 64, PipeFmt::kB5G6R5Unorm, 1);
    add(PipeTexTarget::k1D, 64, 1, PipeFmt::kB8G8R8A8Unorm, 7);
    abi::PipeCaps caps{};
    g_radeon.base.pipe_caps(dev(), caps);
    Totals t;
    auto f = std::make_unique<P::Fixed>();
    for (uint32_t round = 0; round < rounds; ++round) {
        g_where = std::string(kName[kind]) + ", scene " + std::to_string(round);
        std::unique_ptr<P::State> st(new_state(*f));
        *f = {};
        const bool c565 = one_in(3);
        const PipeFmt zf = rnd(2) ? PipeFmt::kZ24UnormS8Uint : PipeFmt::kZ16Unorm;
        st->ncolor = 1, st->color[0] = window(c565 ? PipeFmt::kB5G6R5Unorm : PipeFmt::kB8G8R8A8Unorm, kColorAt), st->zs = window(zf, kDepthAt);

        // clears, with the masks they honour
        P::Clear c;
        c.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks;
        rand4(c.color, 0, 1), c.depth = frnd(0.4f, 1), c.stencil = static_cast<uint8_t>(rnd(256));
        bool ok = clear_both(*st, c);
        if (one_in(3)) {
            c.mask &= ~abi::kPipeClearNoMasks, c.color[0] = frnd(0, 1), c.depth = frnd(0.4f, 1), c.stencil = static_cast<uint8_t>(rnd(256));
            st->scissor_en = true, st->scissor = {rnd(kW - 20), rnd(kH - 20), 20 + rnd(200), 20 + rnd(150)};
            st->blend[0].color_mask = static_cast<uint8_t>(rnd(16)), st->ds.depth_write = rnd(2), st->ds.front.writemask = static_cast<uint8_t>(rnd(256));
            ok &= clear_both(*st, c);
            st->blend[0].color_mask = 15, st->ds.front.writemask = 255, st->scissor_en = false;
        }

        const uint32_t units = one_in(4) ? 0 : 1 + rnd(7);
        double scale = 1;
        for (uint32_t u = 0; u < 3; ++u) {
            if (!(units >> u & 1)) continue;
            f->unit[u].flags = abi::kPipeEnvEnable;
            abi::PipeTexEnv& e = f->unit[u].env;
            classic_env(e, static_cast<Classic>(rnd(kClassics)), units);
            scale *= e.op_rgb >= 6 ? 4 : 1 << std::max(e.shift_rgb, e.shift_a);
            P::TexBinding& b = st->tex[1][u];
            b.tex = tex[rnd(static_cast<uint32_t>(tex.size()))];
            random_sampler(b.samp, b.tex);
        }
        if (rnd(2)) f->fog = abi::PipeFog::kLinear, rand_reg(f->fog_color);
        if (rnd(2)) f->frag_flags = abi::kPipeFragColorSum;
        if (one_in(3)) f->alpha_func = static_cast<PipeCompare>(rnd(8));
        const uint32_t ref = f->alpha_func == PipeCompare::kEqual || f->alpha_func == PipeCompare::kNotEqual ? rnd(2) * 255 : rnd(256);
        f->alpha_ref = static_cast<float>(ref) / 255;

        P::Blend& b = st->blend[0];
        const bool logic = !units && one_in(4) && f->fog == abi::PipeFog::kOff;
        if (logic) {
            b.logic = true, b.logic_op = static_cast<abi::PipeLogicOp>(rnd(16)), b.enable = false;
        } else if (rnd(2)) {
            auto pick = [](uint32_t mask) {
                uint32_t i;
                do i = rnd(15);
                while (!(mask >> i & 1));
                return static_cast<abi::PipeBlendFactor>(i);
            };
            b.enable = true, b.src_rgb = b.src_a = pick(caps.blend_src), b.dst_rgb = b.dst_a = pick(caps.blend_dst);
            if (one_in(4)) b.eq_rgb = b.eq_a = abi::PipeBlendEq::kSubtract;
        }
        if (one_in(4)) b.color_mask = static_cast<uint8_t>(rnd(16));
        st->ds.depth_test = rnd(4), st->ds.depth_write = rnd(3), st->ds.depth_func = rnd(2) ? PipeCompare::kLessEqual : static_cast<PipeCompare>(rnd(8));
        bool inexact = false;
        if (zf == PipeFmt::kZ24UnormS8Uint && rnd(2) && st->ds.depth_func != PipeCompare::kNever) {
            auto op = [&] {
                const auto o = static_cast<abi::PipeStencilOp>(rnd(8));
                inexact |= !(caps.stencil_ops >> static_cast<uint32_t>(o) & 1);
                return o;
            };
            P::Stencil& s = st->ds.front;
            st->ds.stencil = true, s.func = static_cast<PipeCompare>(rnd(8)), s.fail = op(), s.zfail = op(), s.zpass = op();
            s.ref = static_cast<uint8_t>(rnd(256)), s.mask = static_cast<uint8_t>(rnd(256)), s.writemask = static_cast<uint8_t>(rnd(256));
            st->ds.back = s;
        }
        if (one_in(3)) st->scissor_en = true, st->scissor = {rnd(kW), rnd(kH), 1 + rnd(kW), 1 + rnd(kH)};
        const bool stipple = one_in(4);
        if (stipple) {
            st->rs.flags = abi::kPipeRsPolyStipple | (rnd(2) ? abi::kPipeRsFragCoordLowerLeft : 0u);
            for (uint32_t& r : st->rs.poly_stipple) r = rnd(0x10000) | rnd(0x10000) << 16;
        }

        Triangles tri;
        const bool sum = f->frag_flags & abi::kPipeFragColorSum;
        random_triangles(tri, one_in(6) ? 512 : 1 + rnd(12), units, *st, logic && c565, sum, false);
        tri.b.fill = stipple;
        // the software has no stipple in this path: what it leaves out comes back from a copy
        const std::vector<uint32_t> before[2] = {pixels(st->color[0], false), pixels(st->zs, false)};
        g_notes.clear();
        const bool twice = st->ds.depth_func == PipeCompare::kEqual;
        if (twice) st->ds.depth_func = PipeCompare::kAlways;
        ok &= g_radeon.base.draw_tris(dev(), *st, tri.b);
        if (twice) st->ds.depth_func = PipeCompare::kEqual;
        if (twice) ok &= g_radeon.base.draw_tris(dev(), *st, tri.b); // equal depth: the same triangles again
        check(ok, "%s: draw: %s", g_where.c_str(), g_radeon.base.pipe_reason ? g_radeon.base.pipe_reason : "");
        if (r100 && st->ds.stencil) check(g_notes.count("stencil operation") == inexact, "%s: stencil operation of the R100", g_where.c_str());
        g_notes.erase("stencil operation");
        for (const std::string& n : g_notes) check(false, "%s: %s reported missing", g_where.c_str(), n.c_str());
        // the card compares alpha in 8 bits: thresholds between two steps make the software do the same
        if (f->alpha_func != PipeCompare::kAlways && f->alpha_func != PipeCompare::kNever) {
            if (f->alpha_func == PipeCompare::kEqual) f->alpha_func = ref ? PipeCompare::kGreaterEqual : PipeCompare::kLessEqual;
            if (f->alpha_func == PipeCompare::kNotEqual) f->alpha_func = ref ? PipeCompare::kLess : PipeCompare::kGreater;
            const bool below = f->alpha_func == PipeCompare::kLess || f->alpha_func == PipeCompare::kGreaterEqual;
            f->alpha_ref = (static_cast<float>(ref) + (below ? -0.5f : 0.5f)) / 255;
        }
        if (twice) st->ds.depth_func = PipeCompare::kAlways;
        on_reference(*st, nullptr, &tri.b);
        if (twice) st->ds.depth_func = PipeCompare::kEqual, on_reference(*st, nullptr, &tri.b);
        finish();

        const P::Surface& col = st->color[0];
        const std::vector<uint32_t> hw = pixels(col, true), hz = pixels(st->zs, true);
        std::vector<uint32_t> sw = pixels(col, false), sz = pixels(st->zs, false);
        uint64_t differ = 0, drawn = 0;
        uint32_t worst = 0, at = 0;
        const uint32_t tol = static_cast<uint32_t>((c565 ? 18 : 3) * (logic ? 1 : scale) + (units ? 2 : 0)) * (b.enable && tri.b.verts > 40 ? 3 : b.enable ? 2 : 1);
        for (uint32_t i = 0; i < kW * kH; ++i) {
            const uint32_t y = i / kW, row = st->rs.flags & abi::kPipeRsFragCoordLowerLeft ? kH - 1 - y : y;
            if (stipple && !(st->rs.poly_stipple[row & 31] >> (31 - (i % kW & 31)) & 1)) sw[i] = before[0][i], sz[i] = before[1][i];
            drawn += sw[i] != before[0][i] || sz[i] != before[1][i];
            const uint32_t d = distance(col.fmt, hw[i], sw[i]);
            if (d > tol || (!inexact && distance(st->zs.fmt, hz[i], sz[i]) > (zf == PipeFmt::kZ16Unorm ? 2u : 8u))) ++differ, worst = std::max(worst, d), at = i;
        }
        ++t.scenes;
        if (inexact && twice) continue; // the first drawing left another stencil value for the second
        t.drawn += drawn, t.differ += differ;
        if (!check(differ <= 12 + drawn / 200, "%s: %lu of %lu pixels differ, by up to %u (%u, %u), tolerance %u", g_where.c_str(), static_cast<unsigned long>(differ),
                   static_cast<unsigned long>(drawn), worst, at % kW, at / kW, tol) && g_fail < 12) {
            printf("  card %08x software %08x, depth %08x %08x; format %u units %u fog %u sum %u alpha %u blend %d %u %u %u logic %d %u mask %x depth %d %d %u stencil %d stipple %d tris %u\n",
                   hw[at], sw[at], hz[at], sz[at], static_cast<uint32_t>(col.fmt), units, static_cast<uint32_t>(f->fog), f->frag_flags, static_cast<uint32_t>(f->alpha_func), b.enable,
                   static_cast<uint32_t>(b.src_rgb), static_cast<uint32_t>(b.dst_rgb), static_cast<uint32_t>(b.eq_rgb), b.logic, static_cast<uint32_t>(b.logic_op), b.color_mask,
                   st->ds.depth_test, st->ds.depth_write, static_cast<uint32_t>(st->ds.depth_func), st->ds.stencil, stipple, tri.b.verts / 3);
            for (uint32_t u = 0; u < 3; ++u)
                if (units >> u & 1) {
                    const P::TexBinding& q = st->tex[1][u];
                    printf("  unit %u: target %u %ux%u format %u min %u mag %u mip %u wrap %u %u levels %u to %u lod %g to %g bias %g\n", u, static_cast<uint32_t>(q.tex.target), q.tex.width,
                           q.tex.height, static_cast<uint32_t>(q.tex.fmt), static_cast<uint32_t>(q.samp.min), static_cast<uint32_t>(q.samp.mag), static_cast<uint32_t>(q.samp.mip),
                           static_cast<uint32_t>(q.samp.wrap[0]), static_cast<uint32_t>(q.samp.wrap[1]), q.tex.base_level, q.tex.max_level, q.samp.min_lod, q.samp.max_lod, q.samp.lod_bias);
                }
            if (units) printf("%s", fragment_glsl(*f, units).c_str());
        }
        if (one_in(3)) test_blit(rnd(3) ? st->color[0] : st->zs);
        if (one_in(5)) check(old_hooks() == old, "%s: the old hooks draw something else", g_where.c_str());
    }
    printf("%-18s %lu scenes, %lu pixels drawn, %lu differ; %lu triangles, %lu packets, %lu ring writes, %lu fills, %lu blits\n", kName[kind], static_cast<unsigned long>(t.scenes),
           static_cast<unsigned long>(t.drawn), static_cast<unsigned long>(t.differ), static_cast<unsigned long>(g_emu.triangles), static_cast<unsigned long>(g_emu.packets),
           static_cast<unsigned long>(g_emu.kicks), static_cast<unsigned long>(g_emu.fills), static_cast<unsigned long>(g_emu.blits));
}

// Drawing to a level or face of a texture and sampling it in the next draw, with no wait in between
void test_render_to_texture(CardKind kind, uint32_t rounds) {
    open_card(kind);
    auto f = std::make_unique<P::Fixed>();
    const P::Texture tex[4] = {make_texture(PipeTexTarget::k2D, 128, 64, PipeFmt::kB8G8R8A8Unorm, 8, kTexAt), make_texture(PipeTexTarget::k2D, 64, 64, PipeFmt::kB5G6R5Unorm, 7, kTexAt + 0x40000),
                               make_texture(PipeTexTarget::kRect, 100, 60, PipeFmt::kB8G8R8A8Unorm, 1, kTexAt + 0x80000), make_texture(PipeTexTarget::kCube, 64, 64, PipeFmt::kB8G8R8A8Unorm, 1, kTexAt + 0xc0000)};
    for (uint32_t round = 0; round < rounds; ++round) {
        g_where = std::string(kName[kind]) + ", render to texture " + std::to_string(round);
        std::unique_ptr<P::State> st(new_state(*f));
        *f = {};
        const P::Texture& t = tex[rnd(4)];
        const bool cube = t.target == PipeTexTarget::kCube, rect = t.target == PipeTexTarget::kRect;
        const uint32_t level = t.levels > 1 ? rnd(2) : 0, face = cube ? rnd(6) : 0;
        st->ncolor = 1, st->color[0] = level_of(t, level, face);
        P::Texture z;
        z.fmt = rnd(2) ? PipeFmt::kZ16Unorm : PipeFmt::kZ24UnormS8Uint, z.width = st->color[0].width, z.height = st->color[0].height, z.driver_layout = true;
        z.mem = {kDepthAt, fb::radeon_pipe_tex_size(dev(), z)}, st->zs = level_of(z, 0, 0);
        check(z.mem.size, "depth texture");
        P::Clear c;
        c.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearNoMasks, c.depth = 0.5f;
        uint32_t want[2];
        auto color = [&](float* o, uint32_t& px) { // one both formats have
            const uint32_t bits = rnd(16);
            for (int i = 0; i < 4; ++i) o[i] = static_cast<float>(i == 3 && t.fmt == PipeFmt::kB5G6R5Unorm ? 1 : bits >> i & 1);
            px = fb::radeon::pack_constant(o);
        };
        color(c.color, want[0]);
        const bool ok = fb::radeon_pipe_clear(dev(), *st, c);
        // the left half in front of the depth buffer, the right half behind it
        float top[4];
        color(top, want[1]);
        auto quad = [](std::vector<float>& d, uint32_t units, float x0, float x1, float h, float zv, uint32_t argb, const float (*tc)[3]) {
            for (const int k : {0, 1, 2, 2, 1, 3}) {
                const fb::tnl::Vertex v = {k & 1 ? x1 : x0, k >> 1 ? h : 0, zv, 1.0f, argb, 0xff000000u};
                const size_t at = d.size();
                d.resize(at + 6 + units * 4), memcpy(&d[at], &v, sizeof(v));
                if (units) memcpy(&d[at + 6], tc[k], 12), d[at + 9] = 1;
            }
        };
        std::vector<float> data;
        const float w = static_cast<float>(st->color[0].width), h = static_cast<float>(st->color[0].height);
        quad(data, 0, 0, w / 2, h, 0.25f, want[1], nullptr), quad(data, 0, w / 2, w, h, 0.75f, want[1], nullptr);
        st->ds.depth_test = st->ds.depth_write = true, st->ds.depth_func = PipeCompare::kLess;
        fb::tnl::Batch b;
        b.data = data.data(), b.verts = 12, b.stride = 6;
        bool drawn = fb::radeon_draw_tris(dev(), *st, b);

        st->color[0] = window(PipeFmt::kB8G8R8A8Unorm, kColorAt), st->zs = {}, st->ds = {};
        f->unit[0].flags = abi::kPipeEnvEnable;
        plain_env(f->unit[0].env), f->unit[0].env.op_rgb = f->unit[0].env.op_a = static_cast<uint32_t>(PipeEnvOp::kReplace);
        P::TexBinding& tb = st->tex[1][0];
        tb.tex = t, tb.tex.base_level = level, tb.samp.cube_faces = true, tb.samp.mip = abi::PipeMipFilter::kNone, tb.samp.mag = tb.samp.min = abi::PipeFilter::kNearest;
        if (rect) tb.samp.wrap[0] = tb.samp.wrap[1] = abi::PipeWrap::kClampToEdge;
        // corners of the level in the coordinates of the face (GL 2.1 table 3.21)
        static constexpr float kMajor[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        static constexpr float kS[6][3] = {{0, 0, -1}, {0, 0, 1}, {1, 0, 0}, {1, 0, 0}, {1, 0, 0}, {-1, 0, 0}}, kT[6][3] = {{0, -1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}, {0, -1, 0}};
        float tc[4][3] = {};
        for (int k = 0; k < 4; ++k)
            for (int i = 0; i < 3; ++i)
                tc[k][i] = cube ? kMajor[face][i] + kS[face][i] * (k & 1 ? 1.0f : -1.0f) + kT[face][i] * (k >> 1 ? 1.0f : -1.0f) : i == 0 ? (k & 1 ? (rect ? w : 1) : 0) : i == 1 ? (k >> 1 ? (rect ? h : 1) : 0) : 0;
        std::vector<float> show;
        quad(show, 1, 0, w, h, 0, ~0u, tc);
        b.data = show.data(), b.verts = 6, b.stride = 10, b.units = 1;
        drawn &= fb::radeon_draw_tris(dev(), *st, b);
        finish();
        const std::vector<uint32_t> px = pixels(st->color[0], true);
        uint32_t bad = 0;
        for (uint32_t y = 0; y < static_cast<uint32_t>(h); ++y)
            for (uint32_t x = 0; x < static_cast<uint32_t>(w); ++x) bad += px[y * kW + x] != want[x < static_cast<uint32_t>(w) / 2];
        check(ok && drawn && !bad, "%s: target %u level %u face %u, %u wrong pixels", g_where.c_str(), static_cast<uint32_t>(t.target), level, face, bad);
    }
}

// The depth buffer of a window: gpu-srv sizes it and reads it back through the driver

void test_window_depth(CardKind kind) {
    open_card(kind);
    auto f = std::make_unique<P::Fixed>();
    std::unique_ptr<P::State> st(new_state(*f));
    gpusrv::PipeClient* pc = gpusrv::pipe_client_create();
    const bool fixed = gpusrv::pipe_set_fixed(dev(), *pc);
    check(fixed, "%s: fixed level", kName[kind]);
    for (const PipeFmt fmt : {PipeFmt::kZ16Unorm, PipeFmt::kZ24UnormS8Uint}) {
        const uint32_t cpp = P::fmt_info(fmt).bytes, pitch = kW * cpp;
        gpusrv::BoView v;
        v.in_vram = true, v.vram = kDepthAt, v.width = kW, v.height = kH, v.pitch = pitch, v.bpp = cpp * 8;
        v.flags = cpp == 2 ? abi::kGemFlagDepth : abi::kGemFlagDepth24S8;
        const uint64_t bytes = gpusrv::zs_layout_bytes(dev(), fmt, kW, kH, pitch, pc);
        v.size = std::max(bytes, uint64_t{pitch} * kH);
        check((bytes != 0) == (g_emu.chip != emu::Card::kRv100) && gpusrv::bo_driver_zs(dev(), v, pc) == (bytes != 0), "%s: depth of a window", kName[kind]);
        check(!gpusrv::bo_driver_zs(dev(), v), "%s: depth of a client of the old commands is linear", kName[kind]);
        if (!bytes) continue;
        st->zs = window(fmt, kDepthAt), st->scissor_en = true;
        P::Clear c;
        c.mask = abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks;
        std::vector<uint32_t> want(size_t{kW} * kH), got(want.size());
        for (uint32_t i = 0; i < 60; ++i) {
            st->scissor = {i ? rnd(kW) : 0, i ? rnd(kH) : 0, i ? 1 + rnd(150) : kW, i ? 1 + rnd(100) : kH};
            const uint32_t z = rnd(0x10000);
            c.depth = static_cast<float>(z) / 65535, c.stencil = static_cast<uint8_t>(i);
            fb::radeon_pipe_clear(dev(), *st, c);
            for (uint32_t y = st->scissor.y; y < std::min(kH, st->scissor.y + st->scissor.h); ++y)
                for (uint32_t x = st->scissor.x; x < std::min(kW, st->scissor.x + st->scissor.w); ++x) want[y * kW + x] = cpp == 2 ? z : z << 8 | z >> 8 | i << 24;
        }
        bool ok = gpusrv::bo_read_zs(dev(), v, {0, 0, kW, kH}, got.data());
        uint32_t bad = 0;
        for (size_t i = 0; i < want.size(); ++i) bad += distance(fmt, got[i], want[i]) > 1;
        check(ok && !bad, "%s: %u pixels of the depth of a window", kName[kind], bad);
        const P::Rect part{33, 17, 100, 50};
        ok = gpusrv::bo_read_zs(dev(), v, part, got.data());
        for (uint32_t y = 0; y < part.h; ++y)
            for (uint32_t x = 0; x < part.w; ++x) bad += distance(fmt, got[y * part.w + x], want[(part.y + y) * kW + part.x + x]) > 1;
        check(ok && !bad, "%s: part of the depth of a window", kName[kind]);
    }
}

// What the hardware has not is named and the triangles are drawn
void test_notes() {
    open_card(kRv100Cp);
    auto f = std::make_unique<P::Fixed>();
    const P::Texture cube = make_texture(PipeTexTarget::kCube, 32, 32, PipeFmt::kB8G8R8A8Unorm, 6, kTexAt);
    auto run = [&](const char* name, auto&& set) {
        std::unique_ptr<P::State> st(new_state(*f));
        *f = {};
        st->ncolor = 1, st->color[0] = window(PipeFmt::kB8G8R8A8Unorm, kColorAt), st->zs = window(PipeFmt::kZ24UnormS8Uint, kDepthAt);
        plain_env(f->unit[0].env), st->blend[0].enable = true;
        set(*st);
        Triangles tri;
        random_triangles(tri, 1, st->tex[1][0].bound() ? 1 : 0, *st, false, false, false);
        g_notes.clear(), g_where = name;
        const uint64_t before = g_emu.triangles;
        const bool ok = fb::radeon_draw_tris(dev(), *st, tri.b);
        finish();
        check(ok && g_notes.size() == 1 && g_notes.count(name) && g_emu.triangles == before + 1, "note \"%s\"", name);
    };
    run("blend factor", [](P::State& s) { s.blend[0].src_rgb = s.blend[0].src_a = abi::PipeBlendFactor::kConstColor; });
    run("blend equation", [](P::State& s) { s.blend[0].eq_rgb = s.blend[0].eq_a = abi::PipeBlendEq::kMin; });
    run("separate alpha blending", [](P::State& s) { s.blend[0].src_a = abi::PipeBlendFactor::kDstColor; });
    run("two-sided stencil", [](P::State& s) { s.ds.stencil = true, s.ds.back.ref = 3; });
    auto tex = [&](P::State& s) -> P::Sampler& {
        f->unit[0].flags = abi::kPipeEnvEnable, s.tex[1][0].tex = cube;
        P::Sampler& m = s.tex[1][0].samp;
        m = {}, m.cube_faces = true, m.mip = abi::PipeMipFilter::kNone, m.min = m.mag;
        return m;
    };
    run("cube map levels", [&](P::State& s) { tex(s).mip = abi::PipeMipFilter::kNearest; });
    run("filter across cube map edges", [&](P::State& s) { tex(s).cube_faces = false; });
    run("scale of a dot product", [&](P::State& s) { tex(s), f->unit[0].env.op_rgb = static_cast<uint32_t>(PipeEnvOp::kDot3Rgb), f->unit[0].env.shift_rgb = 1; });
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 300;
    g_seed = argc > 2 ? strtoull(argv[2], nullptr, 0) : 1;
    g_mem = reinterpret_cast<uint8_t*>(g_vram.data()), g_mem_size = g_vram.size() * sizeof(g_vram[0]);
    test_env(20);
    test_notes();
    for (int i = 0; i < kCards; ++i) {
        const auto k = static_cast<CardKind>(i);
        test_window_depth(k), test_upload(k), test_mixed(k), test_2d(k, rounds), test_render_to_texture(k, rounds), test_pictures(k, rounds);
    }
    printf("RADEON TEST %s (%d checks, %d failed)\n", g_fail ? "FAIL" : "PASS", g_pass + g_fail, g_fail);
    fflush(stdout);
    _Exit(g_fail ? 1 : 0); // the shader cache of card_draw stays
}
