// Host test of AGX blending, logic ops, colour masks and sample coverage in the fragment shader: compiled programs on
// the interpreter against the software pipeline's results for the same state
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/apple-agx/compiler.h"
#include "drivers/apple-agx/encode.h"
#include "drivers/apple-agx/format.h"
#include "drivers/apple-agx/layout.h"
#include "core/util/sw_fmt.h"
#include "core/util/sw_pipe.h"
#include "agx_sim.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

using namespace fb::apple_agx;
namespace sh = gpu::shader;
namespace pp = gpu::pipe;
namespace sw = gpu::sw;
using abi::PipeBlendEq;
using abi::PipeBlendFactor;
using abi::PipeFmt;
using abi::PipeLogicOp;
using agxsim::f;
using agxsim::u;
using sh::Op;

namespace {

constexpr uint32_t kW = 8, kH = 4, kLanes = kW * kH;
int failures = 0, checks = 0, cases = 0;
std::mt19937 rng(1);

uint32_t rnd(uint32_t n) { return static_cast<uint32_t>(rng() % n); }
float frnd(float lo, float hi) { return lo + (hi - lo) * static_cast<float>(rng() % 1000001) / 1000000.0f; }

// Pixels of a format through the software pipeline's own conversions
bool unpack(PipeFmt fmt, const uint8_t* p, float o[4]) {
    switch (fmt) {
#define X(F) case PipeFmt::F: sw::Px<PipeFmt::F>::unpack(p, o); return true;
        SW_COLOR_FORMATS(X)
#undef X
    default: return false;
    }
}
void pack(PipeFmt fmt, const float c[4], uint8_t* p) {
    switch (fmt) {
#define X(F) case PipeFmt::F: sw::Px<PipeFmt::F>::pack(c, p); return;
        SW_COLOR_FORMATS(X)
#undef X
    default: return;
    }
}
uint32_t raw_channel(PipeFmt fmt, const uint8_t* p, uint32_t c) {
    sw::ChanLayout l;
    if (!sw::chan_layout(fmt, l) || !l.bits[c]) return 0;
    uint64_t v[2] = {};
    std::memcpy(v, p, pp::fmt_info(fmt).bytes);
    const uint32_t off = l.off[c];
    const uint64_t w = off >= 64 ? v[1] >> (off - 64) : v[0] >> off;
    return static_cast<uint32_t>(l.bits[c] >= 32 ? w : w & ((1ull << l.bits[c]) - 1));
}

// Full-screen triangle of a position attribute
sh::Module vs_module() {
    sh::Module m;
    m.stage = sh::Stage::kVertex;
    const uint32_t in = m.input(sh::Sem::kGeneric, 0, sh::Interp::kSmooth);
    const uint32_t o = m.output(sh::Sem::kPosition, 0);
    m.emit(Op::kMov, sh::odst(o, sh::kMaskAll), sh::isrc(in, sh::kSwzId));
    return m;
}

// Colours from the pixel position, some outside [0, 1]; dual: a second colour; targets: colours 0 .. targets - 1
sh::Module fs_module(uint32_t targets, bool dual, const float (&a)[3][4], const float (&b)[3][4]) {
    sh::Module m;
    m.stage = sh::Stage::kFragment;
    const uint32_t pos = m.input(sh::Sem::kFragCoord, 0, sh::Interp::kNoPerspective);
    auto colour = [&](uint32_t o, uint32_t k, uint8_t swz) {
        const uint32_t ia = m.imm_f(a[k][0], a[k][1], a[k][2], a[k][3]), ib = m.imm_f(b[k][0], b[k][1], b[k][2], b[k][3]);
        // separate multiply and add: no fused rounding on either side
        const uint32_t t = m.temp();
        m.emit(Op::kMul, sh::rdst(t, sh::kMaskAll), sh::isrc(pos, swz), sh::msrc(ia));
        m.emit(Op::kAdd, sh::odst(o, sh::kMaskAll), sh::rsrc(t, sh::kSwzId), sh::msrc(ib));
    };
    for (uint32_t t = 0; t < targets; ++t) colour(m.output(sh::Sem::kColor, static_cast<uint8_t>(t)), t, sh::swz(0, 1, 0, 1));
    if (dual) colour(m.output(sh::Sem::kColor1, 0), 2, sh::swz(1, 0, 1, 0));
    return m;
}

struct Target {
    PipeFmt fmt;
    uint32_t pitch;
    std::vector<uint8_t> mem;
};

bool is_logic_fmt(PipeFmt f) {
    const pp::FmtInfo& i = pp::fmt_info(f);
    return (i.kind == pp::kUnorm && !i.srgb) || pp::fmt_is_integer(f);
}

// Destination contents: valid values of the format, each sample plane after the other
void fill(Target& t) {
    const pp::FmtInfo& i = pp::fmt_info(t.fmt);
    for (uint32_t p = 0; p < t.mem.size() / t.pitch / kH * kW * kH; ++p) {
        uint8_t* px = t.mem.data() + (p / kW) * t.pitch + (p % kW) * i.bytes;
        if (i.kind == pp::kFloat) {
            const float c[4] = {frnd(-1.5f, 2.0f), frnd(-0.5f, 1.5f), frnd(0.0f, 1.0f), frnd(0.0f, 1.0f)};
            pack(t.fmt, c, px);
        } else {
            for (uint32_t k = 0; k < i.bytes; ++k) px[k] = static_cast<uint8_t>(rng());
        }
    }
}

const uint8_t* pixel(const Target& t, uint32_t smp, uint32_t p) {
    return t.mem.data() + (smp * kH + p / kW) * t.pitch + (p % kW) * pp::fmt_info(t.fmt).bytes;
}

// Tile buffer contents of a pixel sample, as the background program leaves them
void to_tile(const Target& t, const RenderTarget& rt, uint32_t smp, uint32_t p, std::map<uint32_t, uint32_t>& tile) {
    const uint8_t* px = pixel(t, smp, p);
    if (rt.kind == RtKind::kInt) {
        for (uint32_t c = 0; c < rt.comps; ++c)
            agxsim::Machine::tile_store(static_cast<uint32_t>(rt.fmt), tile, rt.offset, c, raw_channel(t.fmt, px, c));
        return;
    }
    float v[4];
    unpack(t.fmt, px, v);
    for (uint32_t c = 0; c < rt.comps; ++c) agxsim::Machine::tile_store(static_cast<uint32_t>(rt.fmt), tile, rt.offset, c, u(v[c]));
}

const char* fname(PipeFmt f) {
    switch (f) {
#define X(F) case PipeFmt::F: return #F;
        SW_COLOR_FORMATS(X)
#undef X
    default: return "?";
    }
}

std::string describe(const pp::Blend& b) {
    char s[160];
    std::snprintf(s, sizeof(s), "en %d src %u/%u dst %u/%u eq %u/%u mask %x logic %d op %u", b.enable,
                  static_cast<unsigned>(b.src_rgb), static_cast<unsigned>(b.src_a), static_cast<unsigned>(b.dst_rgb),
                  static_cast<unsigned>(b.dst_a), static_cast<unsigned>(b.eq_rgb), static_cast<unsigned>(b.eq_a),
                  b.color_mask, b.logic, static_cast<unsigned>(b.logic_op));
    return s;
}

// The final value of channel c of the AGX tile against the reference pixel
bool same(const Target& t, const RenderTarget& rt, const std::map<uint32_t, uint32_t>& tile, const uint8_t* ref, uint32_t c,
          bool exact, std::string& msg) {
    const pp::FmtInfo& fi = pp::fmt_info(t.fmt);
    const uint32_t raw = agxsim::Machine::tile_load(static_cast<uint32_t>(rt.fmt), tile, rt.offset, c);
    const uint32_t want = raw_channel(t.fmt, ref, c);
    char s[160];
    if (rt.kind == RtKind::kInt) {
        const uint32_t bits = rt.bits[c] ? rt.bits[c] : 32, m = bits >= 32 ? ~0u : (1u << bits) - 1u;
        std::snprintf(s, sizeof(s), "got %#x want %#x", raw & m, want);
        msg = s;
        return (raw & m) == want;
    }
    const float x = f(raw);
    if (fi.kind == pp::kFloat) {
        float r[4];
        unpack(t.fmt, ref, r);
        std::snprintf(s, sizeof(s), "got %g want %g", x, r[c]);
        msg = s;
        const float tol = (rt.fmt == isa::MemFmt::kF16 ? 2e-3f : 2e-6f) * std::fmax(1.0f, std::fabs(r[c]));
        return std::fabs(x - r[c]) <= tol || (std::isnan(x) && std::isnan(r[c]));
    }
    const uint32_t bits = rt.bits[c], max = (1u << bits) - 1u;
    int32_t got, w = static_cast<int32_t>(want);
    if (fi.kind == pp::kSnorm) {
        const float y = std::isnan(x) ? 0.0f : std::fmin(std::fmax(x, -1.0f), 1.0f);
        got = static_cast<int32_t>(std::nearbyint(y * static_cast<float>(max >> 1)));
        if (w >> (bits - 1)) w -= static_cast<int32_t>(max) + 1;
    } else {
        float y = std::isnan(x) ? 0.0f : std::fmin(std::fmax(x, 0.0f), 1.0f);
        if (fi.srgb && c < 3) y = y <= 0.0031308f ? y * 12.92f : 1.055f * std::pow(y, 1.0f / 2.4f) - 0.055f;
        got = static_cast<int32_t>(std::nearbyint(y * static_cast<float>(max)));
    }
    std::snprintf(s, sizeof(s), "got %d want %d (%g)", got, w, x);
    msg = s;
    return std::abs(got - w) <= (exact ? 0 : 1);
}

struct Case {
    uint32_t n = 1;
    PipeFmt fmt[2];
    pp::Blend blend[2];
    float colour[4];
    bool dual = false;
    uint32_t samples = 1, mask = ~0u;
    bool a2c = false, a2o = false;
};

void run(const Case& k) {
    ++cases;
    float a[3][4], b[3][4];
    for (auto& r : a)
        for (float& x : r) x = frnd(-0.15f, 0.3f);
    for (auto& r : b)
        for (float& x : r) x = frnd(-0.3f, 1.1f);
    const sh::Module vs = vs_module(), fs = fs_module(k.n, k.dual, a, b);
    pp::State st;
    st.ncolor = k.n;
    std::vector<Target> tg(k.n);
    for (uint32_t i = 0; i < k.n; ++i) {
        tg[i].fmt = k.fmt[i];
        tg[i].pitch = kW * pp::fmt_info(k.fmt[i]).bytes;
        tg[i].mem.resize(size_t{tg[i].pitch} * kH * k.samples);
        fill(tg[i]);
        st.blend[i] = k.blend[i];
    }
    std::memcpy(st.blend_color, k.colour, sizeof(st.blend_color));
    std::string what = std::string(fname(k.fmt[0])) + (k.n > 1 ? std::string(" + ") + fname(k.fmt[1]) : "") + ": " +
                       describe(k.blend[0]) + (k.dual ? " dual" : "") + " samples " + std::to_string(k.samples) +
                       " mask " + std::to_string(k.mask & 15) + (k.a2c ? " a2c" : "") + (k.a2o ? " a2o" : "");
    st.ms.mask = k.mask, st.ms.alpha_to_coverage = k.a2c, st.ms.alpha_to_one = k.a2o;

    // AGX: the key as the encoder makes it, the program on the interpreter over tile contents of the destination
    PipeFmt fmts[kMaxRenderTargets] = {};
    for (uint32_t i = 0; i < k.n; ++i) fmts[i] = k.fmt[i], st.color[i].fmt = k.fmt[i];
    layout::Tib tib;
    if (!layout::tilebuffer(fmts, k.n, k.samples, tib)) {
        std::printf("FAIL %s: tile buffer\n", what.c_str());
        ++failures;
        return;
    }
    Key key;
    for (uint32_t i = 0; i < k.n; ++i) enc::target_key(st, i, tib.offset[i], key.rts[i]);
    key.samples = static_cast<uint8_t>(k.samples), key.sample_mask = static_cast<uint8_t>(k.mask & ((1u << k.samples) - 1u));
    key.alpha_to_coverage = k.a2c, key.alpha_to_one = k.a2o;
    Program p;
    if (!compile(fs, key, p)) {
        std::printf("FAIL %s: compile: %s\n", what.c_str(), p.error ? p.error : "?");
        ++failures;
        return;
    }
    agxsim::Machine m;
    m.lanes = kLanes, m.samples = k.samples;
    m.garbage(7);
    m.cf.assign(kFsCfFirst, std::vector<uint32_t>(kLanes, u(0.5f)));
    for (size_t i = 0; i < p.uniforms.size(); ++i) {
        const Uniform& un = p.uniforms[i];
        uint32_t v = un.value;
        if (un.kind == UniformKind::kBlendColor) v = enc::blend_color_word(st, un);
        else if (un.kind != UniformKind::kConstant) {
            std::printf("FAIL %s: uniform kind %u\n", what.c_str(), static_cast<unsigned>(un.kind));
            ++failures;
            return;
        }
        m.ureg[2 * i] = static_cast<uint16_t>(v), m.ureg[2 * i + 1] = static_cast<uint16_t>(v >> 16);
    }
    for (uint32_t l = 0; l < kLanes; ++l) {
        m.sr_pos[0][l] = l % kW, m.sr_pos[1][l] = l / kW;
        for (uint32_t i = 0; i < k.n; ++i)
            for (uint32_t smp = 0; smp < k.samples; ++smp) to_tile(tg[i], key.rts[i], smp, l, m.tile_of(l, smp));
    }
    const bool ran = m.run(std::vector<uint8_t>(p.code.begin(), p.code.end()));

    // Reference: the same draw through the software pipeline over the destination
    std::vector<Target> ref = tg;
    static const float tri[12] = {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1};
    st.vs_ir = &vs, st.fs_ir = &fs;
    st.vp = {0, 0, static_cast<float>(kW), static_cast<float>(kH), 0, 1};
    st.nattrib = 1, st.attrib[0] = {0, 0, PipeFmt::kR32G32B32A32Float, 0};
    st.vb[0].mem = {reinterpret_cast<uintptr_t>(tri), sizeof(tri)}, st.vb[0].stride = 16;
    for (uint32_t i = 0; i < k.n; ++i) {
        pp::Surface& s = st.color[i];
        s.mem = {reinterpret_cast<uintptr_t>(ref[i].mem.data()), ref[i].mem.size()};
        s.width = kW, s.height = kH, s.pitch = ref[i].pitch, s.fmt = k.fmt[i];
        s.samples = k.samples, s.sample_stride = uint64_t{ref[i].pitch} * kH;
    }
    pp::Draw d;
    d.prim = abi::PipePrim::kTriangles, d.count = 3;
    // GL 4.6 17.3.9: sRGB targets unchanged by a logic op and unblended, where sw_pipe applies it to the bytes
    for (uint32_t i = 0; i < k.n; ++i)
        if (st.blend[i].logic && pp::fmt_info(k.fmt[i]).srgb) st.blend[i].logic = st.blend[i].enable = false;
    const bool drawn = sw::sw_pipe_draw(nullptr, ~uint64_t{0}, st, d);

    ++checks;
    if (!ran || !drawn) {
        std::printf("FAIL %s: %s\n", what.c_str(), !ran ? m.err.c_str() : "reference draw");
        ++failures;
        return;
    }
    // Translucent pass type when the program reads or keeps tile contents
    bool keeps = false;
    for (uint32_t i = 0; i < k.n; ++i) {
        const pp::Blend& bl = k.blend[i];
        const uint32_t all = (1u << pp::fmt_info(k.fmt[i]).comps) - 1u;
        const bool integer = pp::fmt_is_integer(k.fmt[i]), logic = bl.logic && is_logic_fmt(k.fmt[i]);
        keeps |= (bl.color_mask & all) && ((bl.color_mask & all) != all || logic || (bl.enable && !bl.logic && !integer));
    }
    ++checks;
    if (p.reads_tib != keeps) {
        std::printf("FAIL %s: reads_tib %d, want %d\n", what.c_str(), p.reads_tib, keeps);
        ++failures;
    }
    int bad = 0;
    for (uint32_t i = 0; i < k.n; ++i) {
        const bool exact = k.blend[i].logic && is_logic_fmt(k.fmt[i]);
        for (uint32_t smp = 0; smp < k.samples; ++smp)
            for (uint32_t l = 0; l < kLanes; ++l) {
                const uint8_t* rp = pixel(ref[i], smp, l);
                for (uint32_t c = 0; c < key.rts[i].comps; ++c) {
                    std::string msg;
                    ++checks;
                    if (same(tg[i], key.rts[i], m.tile_of(l, smp), rp, c, exact, msg)) continue;
                    ++failures;
                    if (++bad <= 2)
                        std::printf("FAIL %s: target %u pixel %u,%u sample %u comp %u: %s\n", what.c_str(), i, l % kW, l / kW, smp, c,
                                    msg.c_str());
                }
            }
    }
}

constexpr PipeFmt kBlendFmts[] = {
    PipeFmt::kR8G8B8A8Unorm, PipeFmt::kB8G8R8A8Unorm, PipeFmt::kR8Unorm, PipeFmt::kR8G8Unorm, PipeFmt::kR8G8B8A8Snorm,
    PipeFmt::kR16G16B16A16Unorm, PipeFmt::kR16G16Snorm, PipeFmt::kR16G16B16A16Float, PipeFmt::kR32G32B32A32Float,
    PipeFmt::kR32Float, PipeFmt::kR16Float, PipeFmt::kB5G6R5Unorm, PipeFmt::kB5G5R5A1Unorm, PipeFmt::kB4G4R4A4Unorm,
    PipeFmt::kR10G10B10A2Unorm, PipeFmt::kR8G8B8A8Srgb, PipeFmt::kB8G8R8A8Srgb,
};
constexpr PipeFmt kIntFmts[] = {PipeFmt::kR8G8B8A8Uint, PipeFmt::kR16Sint, PipeFmt::kR32G32Uint, PipeFmt::kR8G8Sint};

pp::Blend random_blend(PipeFmt fmt, bool dual) {
    pp::Blend b;
    const uint32_t nf = dual ? 19 : 15;
    b.enable = rnd(10) < 8;
    b.src_rgb = static_cast<PipeBlendFactor>(rnd(nf)), b.dst_rgb = static_cast<PipeBlendFactor>(rnd(nf));
    b.src_a = static_cast<PipeBlendFactor>(rnd(nf)), b.dst_a = static_cast<PipeBlendFactor>(rnd(nf));
    b.eq_rgb = static_cast<PipeBlendEq>(rnd(5)), b.eq_a = static_cast<PipeBlendEq>(rnd(5));
    b.color_mask = static_cast<uint8_t>(rnd(3) ? 0xf : rnd(16));
    if ((is_logic_fmt(fmt) || pp::fmt_info(fmt).srgb) && rnd(5) == 0) b.logic = true, b.enable = false, b.logic_op = static_cast<PipeLogicOp>(rnd(16));
    return b;
}

void random_colour(float (&c)[4]) {
    for (float& x : c) x = frnd(-0.4f, 1.4f);
}

// Every factor and equation on each format, as source and destination factor
void t_factors() {
    for (PipeFmt fmt : kBlendFmts)
        for (uint32_t fct = 0; fct < 19; ++fct)
            for (uint32_t eq = 0; eq < 5; ++eq) {
                Case k;
                k.fmt[0] = fmt;
                k.dual = fct >= 15;
                pp::Blend& b = k.blend[0];
                b.enable = true;
                const auto F = static_cast<PipeBlendFactor>(fct);
                const auto G = static_cast<PipeBlendFactor>((fct * 7 + eq * 3 + 2) % (k.dual ? 19 : 15));
                b.src_rgb = F, b.dst_rgb = G, b.src_a = G, b.dst_a = F;
                b.eq_rgb = static_cast<PipeBlendEq>(eq), b.eq_a = static_cast<PipeBlendEq>((eq + 1) % 5);
                if (eq & 1) std::swap(b.src_rgb, b.dst_rgb);
                random_colour(k.colour);
                run(k);
            }
}

// All logic ops on normalized and integer formats, sRGB ones unaffected
void t_logic() {
    for (PipeFmt fmt : kBlendFmts) {
        if (!is_logic_fmt(fmt) && !pp::fmt_info(fmt).srgb) continue;
        for (uint32_t op = 0; op < 16; ++op) {
            Case k;
            k.fmt[0] = fmt;
            k.blend[0].logic = true, k.blend[0].logic_op = static_cast<PipeLogicOp>(op);
            k.blend[0].color_mask = static_cast<uint8_t>(op & 3 ? 0xf : 0x5 + op % 7);
            run(k);
        }
    }
    for (PipeFmt fmt : kIntFmts)
        for (uint32_t op = 0; op < 16; ++op) {
            Case k;
            k.fmt[0] = fmt;
            k.blend[0].logic = true, k.blend[0].logic_op = static_cast<PipeLogicOp>(op);
            k.blend[0].color_mask = static_cast<uint8_t>(op & 1 ? 0xf : 0x3 + op);
            run(k);
        }
}

// Write masks without blending, also on packed formats that are written whole
void t_masks() {
    for (PipeFmt fmt : kBlendFmts)
        for (uint32_t mask = 0; mask < 16; ++mask) {
            Case k;
            k.fmt[0] = fmt;
            k.blend[0].color_mask = static_cast<uint8_t>(mask);
            run(k);
        }
    for (PipeFmt fmt : kIntFmts)
        for (uint32_t mask = 0; mask < 16; mask += 3) {
            Case k;
            k.fmt[0] = fmt;
            k.blend[0].color_mask = static_cast<uint8_t>(mask);
            run(k);
        }
}

// Random states, also on two targets with their own state
void t_random(uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
        Case k;
        k.n = 1 + rnd(2);
        k.dual = k.n == 1 && rnd(3) == 0;
        for (uint32_t t = 0; t < k.n; ++t) {
            k.fmt[t] = rnd(6) ? kBlendFmts[rnd(sizeof(kBlendFmts) / sizeof(kBlendFmts[0]))] : kIntFmts[rnd(4)];
            k.blend[t] = random_blend(k.fmt[t], k.dual);
        }
        random_colour(k.colour);
        run(k);
    }
}

// Multisampled targets: coverage from the sample mask and alpha to coverage, blending and masks on each sample
void t_multisample(uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
        Case k;
        const uint32_t pick = rnd(8);
        k.samples = pick < 3 ? 2 : pick < 7 ? 4 : 1;
        k.n = 1 + rnd(2);
        k.dual = k.n == 1 && rnd(4) == 0;
        for (uint32_t t = 0; t < k.n; ++t) {
            k.fmt[t] = rnd(6) ? kBlendFmts[rnd(sizeof(kBlendFmts) / sizeof(kBlendFmts[0]))] : kIntFmts[rnd(4)];
            k.blend[t] = random_blend(k.fmt[t], k.dual);
            if (rnd(3) == 0) k.blend[t] = pp::Blend{}, k.blend[t].color_mask = static_cast<uint8_t>(rnd(3) ? 0xf : rnd(16));
        }
        k.mask = rnd(2) ? ~0u : rng();
        k.a2c = rnd(2), k.a2o = rnd(3) == 0;
        random_colour(k.colour);
        run(k);
    }
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t n = argc > 1 ? static_cast<uint32_t>(std::atoi(argv[1])) : 400;
    t_factors();
    t_logic();
    t_masks();
    t_random(n);
    t_multisample(n);
    std::printf("blend: %d cases, %d checks, %d failures\n", cases, checks, failures);
    return failures ? 1 : 0;
}
