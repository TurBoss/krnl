// Host test of Rogue texture sampling: fragment code compiled by usc.cc runs on the USC/TPU model with the driver's
// texture state, layout and shared registers, against the software pipe's sampling as GL reference
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/pvr-rogue/pipe.cc"
#include "drivers/pvr-rogue/test/rogue_model.h"
#include "core/util/sw_tex.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
void* realloc(void* p, size_t n) { return std::realloc(p, n); }
} // namespace usr

namespace pvr::rogue::rt {
bool host_to_gpu(uintptr_t host, uint64_t, uint64_t& gpu) { return gpu = host & 0xffffffffffu, true; } // 40 bit GPU VA
bool flush_gpu_range(uint64_t, uint64_t) { return true; }
void wait_idle() {}
} // namespace pvr::rogue::rt

namespace {

namespace R = pvr::rogue;
namespace S = gpu::shader;
namespace ip = gpu::shader::interp;
using rogue_model::f32;
using rogue_model::u32;

int g_checks = 0, g_fail = 0, g_runs = 0, g_unaligned = 0;
std::mt19937 g_rng(20261224u);

uint32_t rnd(uint32_t n) { return n ? static_cast<uint32_t>(g_rng() % n) : 0u; }
float rndf(float a, float b) { return a + (b - a) * static_cast<float>(g_rng() % 1000000u) / 1000000.0f; }

struct Case {
    S::TexTarget target = S::TexTarget::k2D;
    S::Op op = S::Op::kTex;
    uint32_t w = 1, h = 1, depth = 1, levels = 1;
    uint32_t first_layer = 0, layers = 0, base_level = 0, max_level = 1000;
    abi::PipeFilter mag = abi::PipeFilter::kNearest, min = abi::PipeFilter::kNearest;
    abi::PipeMipFilter mip = abi::PipeMipFilter::kNone;
    abi::PipeWrap wrap[2] = {abi::PipeWrap::kRepeat, abi::PipeWrap::kRepeat};
    float bias = 0.0f;
    // per coordinate component c: value at (x, y) = a[c] x + b[c] y + c0[c]
    float a[4]{}, b[4]{}, c0[4] = {0.0f, 0.0f, 0.0f, 1.0f}; // component 3: q of TXP
    float lod = 0.0f;               // TXB bias / TXL lod
    float ddx[2]{}, ddy[2]{};       // TXD
    int32_t ilod = 0;               // TXF / TXS
    bool tolerate = false;          // filtering differences of one unit
    abi::PipeFmt fmt = abi::PipeFmt::kR8G8B8A8Unorm;
    S::TexRet ret = S::TexRet::kFloat; // integer: the raw components through four R32F outputs
    bool unaligned_ok = false;         // 1 and 2 byte texels: layers or levels off the 4 byte alignment are declined
    int8_t off[3]{};                // texel offsets (textureOffset, texelFetchOffset)
};

abi::PipeTexTarget pipe_target(S::TexTarget t) {
    switch (t) {
    case S::TexTarget::k1D: return abi::PipeTexTarget::k1D;
    case S::TexTarget::k1DArray: return abi::PipeTexTarget::k1DArray;
    case S::TexTarget::k2DArray: return abi::PipeTexTarget::k2DArray;
    case S::TexTarget::k3D: return abi::PipeTexTarget::k3D;
    default: return abi::PipeTexTarget::k2D;
    }
}

uint32_t ncoord(S::TexTarget t) { return t == S::TexTarget::k1D || t == S::TexTarget::k1DArray ? 1u : t == S::TexTarget::k3D ? 3u : 2u; }
bool is_array(S::TexTarget t) { return t == S::TexTarget::k1DArray || t == S::TexTarget::k2DArray; }

uint32_t texel_value(uint32_t level, uint32_t layer, uint32_t x, uint32_t y) {
    uint32_t v = (level * 0x9e3779b1u) ^ (layer * 0x85ebca6bu) ^ (x * 0xc2b2ae35u) ^ (y * 0x27d4eb2fu);
    v ^= v >> 15;
    v *= 0x2c1b3c6du;
    return v ^ (v >> 12);
}

// Fragment shader: color0 = sample of unit 0 (TXS: sizes / 255, through I2F)
bool build_shader(const Case& c, S::Module& m) {
    m.stage = S::Stage::kFragment;
    const uint32_t uv = m.input(S::Sem::kTexCoord, 0);
    const uint32_t out = m.output(S::Sem::kColor, 0);
    m.sampler(0, c.target, c.ret);
    const uint32_t t = m.temp(), r = m.temp();
    if (c.op == S::Op::kTxf) {
        // integer coordinates from the varying through F2I
        const uint32_t ic = m.temp();
        m.emit(S::Op::kF2I, S::rdst(ic), S::isrc(uv));
        const uint32_t l = m.imm_u(static_cast<uint32_t>(c.ilod), static_cast<uint32_t>(c.ilod), static_cast<uint32_t>(c.ilod), static_cast<uint32_t>(c.ilod));
        auto& op = m.emit(S::Op::kTxf, S::rdst(r), S::rsrc(ic), S::msrc(l));
        op.unit = 0, op.target = c.target;
        for (uint32_t k = 0; k < 3; ++k) op.offset[k] = c.off[k];
    } else if (c.op == S::Op::kTxs) {
        const uint32_t l = m.imm_u(static_cast<uint32_t>(c.ilod), static_cast<uint32_t>(c.ilod), static_cast<uint32_t>(c.ilod), static_cast<uint32_t>(c.ilod));
        auto& op = m.emit(S::Op::kTxs, S::rdst(t), S::msrc(l));
        op.unit = 0, op.target = c.target;
        const uint32_t f = m.temp();
        m.emit(S::Op::kI2F, S::rdst(f), S::rsrc(t));
        const uint32_t k = m.imm_f(1.0f / 255.0f, 1.0f / 255.0f, 1.0f / 255.0f, 1.0f / 255.0f);
        m.emit(S::Op::kMul, S::rdst(r), S::rsrc(f), S::msrc(k));
    } else if (c.op == S::Op::kTxd) {
        const uint32_t dx = m.imm_f(c.ddx[0], c.ddx[1], 0.0f, 0.0f), dy = m.imm_f(c.ddy[0], c.ddy[1], 0.0f, 0.0f);
        auto& op = m.emit(S::Op::kTxd, S::rdst(r), S::isrc(uv), S::msrc(dx), S::msrc(dy));
        op.unit = 0, op.target = c.target;
        for (uint32_t k = 0; k < 3; ++k) op.offset[k] = c.off[k];
    } else if (c.op == S::Op::kTxb || c.op == S::Op::kTxl) {
        const uint32_t l = m.imm_f(c.lod, c.lod, c.lod, c.lod);
        auto& op = m.emit(c.op, S::rdst(r), S::isrc(uv), S::msrc(l));
        op.unit = 0, op.target = c.target;
        for (uint32_t k = 0; k < 3; ++k) op.offset[k] = c.off[k];
    } else {
        auto& op = m.emit(c.op == S::Op::kTxp ? S::Op::kTxp : S::Op::kTex, S::rdst(r), S::isrc(uv));
        op.unit = 0, op.target = c.target;
        for (uint32_t k = 0; k < 3; ++k) op.offset[k] = c.off[k];
    }
    if (c.ret == S::TexRet::kFloat) {
        m.emit(S::Op::kMov, S::odst(out), S::rsrc(r));
    } else {
        m.emit(S::Op::kMov, S::odst(out), S::rsrc(r, S::swz_rep(0)));
        for (uint8_t k = 1; k < 4; ++k) m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kColor, k)), S::rsrc(r, S::swz_rep(k)));
    }
    return !m.failed();
}

struct Tex {
    std::vector<uint8_t> drv, lin; // driver layout (or linear) for the model, linear for the reference
    uintptr_t drv_base = 0;
    P::Texture t; // storage
};

void make_texture(const Case& c, Tex& tx) {
    P::Texture& t = tx.t;
    t = P::Texture{};
    t.fmt = c.fmt, t.target = pipe_target(c.target);
    const uint32_t bpp = gpu::pipe::fmt_info(c.fmt).bytes;
    t.width = c.w, t.height = c.h, t.depth = c.depth, t.levels = c.levels;
    const uint64_t lin_bytes = gpu::pipe::linear_offset(t, t.levels, 0u);
    tx.lin.assign(lin_bytes + 64u, 0u);
    for (uint32_t l = 0; l < t.levels; ++l) {
        const uint32_t lw = std::max(1u, c.w >> l), lh = std::max(1u, c.h >> l);
        const uint32_t lz = c.target == S::TexTarget::k3D ? std::max(1u, c.depth >> l) : c.depth;
        for (uint32_t z = 0; z < lz; ++z)
            for (uint32_t y = 0; y < lh; ++y)
                for (uint32_t x = 0; x < lw; ++x) {
                    for (uint32_t b = 0; b < bpp; b += 4u) {
                        const uint32_t v = texel_value(l, z, x + b * 0x1000u, y);
                        std::memcpy(&tx.lin[gpu::pipe::linear_offset(t, l, z) + (uint64_t{y} * lw + x) * bpp + b], &v, std::min(4u, bpp - b));
                    }
                }
    }
    const uint64_t drv_bytes = hook_tex_size(nullptr, t);
    const uint64_t size = drv_bytes ? drv_bytes : lin_bytes;
    tx.drv.assign(size + 8192u, 0xeeu);
    tx.drv_base = (reinterpret_cast<uintptr_t>(tx.drv.data()) + 4095u) & ~uintptr_t{4095u};
    t.mem = {tx.drv_base, size};
    if (drv_bytes) {
        t.driver_layout = true;
        for (uint32_t l = 0; l < t.levels; ++l) {
            const uint32_t lw = std::max(1u, c.w >> l), lh = std::max(1u, c.h >> l);
            const uint32_t lz = c.target == S::TexTarget::k3D ? std::max(1u, c.depth >> l) : c.depth;
            for (uint32_t z = 0; z < lz; ++z)
                if (!hook_tex_write(nullptr, t, l, z, 0, 0, lw, lh, &tx.lin[gpu::pipe::linear_offset(t, l, z)]))
                    std::printf("FAIL tex write level %u layer %u\n", l, z), ++g_fail;
        }
    } else {
        std::memcpy(reinterpret_cast<uint8_t*>(tx.drv_base), tx.lin.data(), lin_bytes);
    }
}

void fill_sampler(const Case& c, P::Sampler& s) {
    s = P::Sampler{};
    s.mag = c.mag, s.min = c.min, s.mip = c.mip;
    s.wrap[0] = c.wrap[0], s.wrap[1] = c.wrap[1], s.wrap[2] = abi::PipeWrap::kClampToEdge;
    s.lod_bias = c.bias;
    s.min_lod = 0.0f, s.max_lod = 1000.0f;
}

uint32_t pack(float v) {
    v = v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
    return static_cast<uint32_t>(std::nearbyint(v * 255.0f));
}

// One case: false if it ran and differed
bool run_case(const Case& c, const char* name, bool quiet = false) {
    Tex tx;
    make_texture(c, tx);
    P::TexBinding tb;
    tb.tex = tx.t;
    tb.tex.target = pipe_target(c.target);
    tb.tex.first_layer = c.first_layer, tb.tex.layers = c.layers;
    tb.tex.base_level = c.base_level, tb.tex.max_level = c.max_level;
    fill_sampler(c, tb.samp);
    R::raster::TextureState tstate[R::usc::kMaxTextureUnits]{};
    const char* why = nullptr;
    ++g_checks;
    if (!make_texture_state(tb, tstate[0], why)) {
        if (c.unaligned_ok && !std::strcmp(why, "texture mapping")) return ++g_unaligned, true;
        std::printf("FAIL %s: texture state declined: %s\n", name, why);
        return ++g_fail, false;
    }
    S::Module m;
    if (!build_shader(c, m)) {
        std::printf("FAIL %s: IR\n", name);
        return ++g_fail, false;
    }
    R::usc::FragProgram prog{};
    R::usc::FragBlend outs[R::usc::kMaxColorTargets]{};
    for (uint8_t k = 0; k < 4u; ++k) outs[k].out = {R::usc::OutFmt::kF32, 1u, k};
    if (!(c.ret == S::TexRet::kFloat ? R::usc::compile_fragment(m, prog, false) : R::usc::compile_fragment(m, prog, false, outs))) {
        std::printf("FAIL %s: compile: %s\n", name, prog.why ? prog.why : "?");
        return ++g_fail, false;
    }
    if (rnd(2u)) tstate[1] = tstate[0]; // a unit the shader does not declare stays out of the shader's layout
    R::raster::SharedState sh;
    R::raster::build_shared_state(prog, tstate, 0u, 0u, sh);
    // Model
    rogue_model::Quad q{};
    for (uint32_t i = 0; i < sh.dwords; ++i) q.shared[i] = sh.data[i];
    const uint32_t px = 3u + rnd(20u), py = 5u + rnd(20u);
    for (uint32_t l = 0; l < 4u; ++l) q.x[l] = static_cast<float>(px + (l & 1u)), q.y[l] = static_cast<float>(py + (l >> 1));
    for (uint32_t k = 0; k < 4u; ++k) {
        q.coeff[4u * k] = u32(c.a[k]), q.coeff[4u * k + 1u] = u32(c.b[k]);
        q.coeff[4u * k + 2u] = u32(c.c0[k] - c.a[k] * static_cast<float>(px) - c.b[k] * static_cast<float>(py));
    }
    rogue_model::Memory mem{tx.drv_base & 0xffffffffffu, reinterpret_cast<const uint8_t*>(tx.drv_base), tx.t.mem.size};
    rogue_model::Usc usc(q, mem);
    ++g_runs;
    if (!usc.run(prog.code.data(), prog.bytes())) {
        std::printf("FAIL %s: model: %s\n", name, usc.error.c_str());
        return ++g_fail, false;
    }
    // Reference: the software pipe's sampling of the linear copy, coordinates as the model's iterators made them
    P::TexBinding binds[P::kMaxUnits];
    binds[0] = tb;
    binds[0].tex.mem = {0u, tx.lin.size()};
    binds[0].tex.driver_layout = false;
    auto* stage = static_cast<gpu::sw::TexStage*>(std::calloc(1, sizeof(gpu::sw::TexStage)));
    gpu::sw::tex_stage_init(*stage, tx.lin.data(), tx.lin.size(), binds);
    ip::Reg s0{}, s1{}, s2{}, out{};
    for (uint32_t l = 0; l < 4u; ++l)
        for (uint32_t k = 0; k < 4u; ++k) {
            const float v = f32(u32(f32(q.coeff[4u * k]) * q.x[l] + f32(q.coeff[4u * k + 1u]) * q.y[l] + f32(q.coeff[4u * k + 2u])));
            s0.v[k][l] = c.op == S::Op::kTxf ? static_cast<uint32_t>(static_cast<int32_t>(v)) : u32(v);
        }
    for (uint32_t l = 0; l < 4u; ++l) {
        s1.v[0][l] = c.op == S::Op::kTxf || c.op == S::Op::kTxs ? static_cast<uint32_t>(c.ilod) : u32(c.lod);
        if (c.op == S::Op::kTxs) s0.v[0][l] = static_cast<uint32_t>(c.ilod);
        for (uint32_t k = 0; k < 2u; ++k) s1.v[k][l] = c.op == S::Op::kTxd ? u32(c.ddx[k]) : s1.v[k][l], s2.v[k][l] = u32(c.ddy[k]);
    }
    const ip::TexReq req{c.op, 0, c.target, c.ret, ip::kAllLanes, true, {&s0, &s1, &s2}, &out, c.off};
    gpu::sw::tex_sample(stage, req);
    std::free(stage);
    bool ok = true;
    for (uint32_t l = 0; l < 4u && ok; ++l)
        for (uint32_t k = 0; k < 4u; ++k) {
            uint32_t want = 0u, got = 0u;
            if (c.ret != S::TexRet::kFloat) want = out.v[k][l], got = q.pixout[k][l];
            else if (c.op == S::Op::kTxs) want = std::min(out.v[k][l], 255u);
            else want = pack(f32(out.v[k][l]));
            if (c.ret == S::TexRet::kFloat) got = (q.pixout[0][l] >> (8u * k)) & 255u;
            const uint32_t d = got > want ? got - want : want - got;
            if (d > (c.tolerate && c.ret == S::TexRet::kFloat ? 1u : 0u)) {
                if (!quiet)
                    std::printf("FAIL %s: lane %u comp %u: model %u, reference %u (target %d op %d %ux%ux%u lv %u view %u+%u base %u)\n",
                                name, l, k, got, want, static_cast<int>(c.target), static_cast<int>(c.op), c.w, c.h, c.depth,
                                c.levels, c.first_layer, c.layers, c.base_level);
                ok = false;
                break;
            }
        }
    if (!ok) ++g_fail;
    return ok;
}

// Random cases away from filter decision boundaries; filtering may differ by one unit
Case random_case(S::TexTarget target, S::Op op) {
    Case c;
    c.target = target, c.op = op;
    const bool one = ncoord(target) == 1u;
    c.w = 1u + rnd(40u), c.h = one ? 1u : 1u + rnd(40u);
    c.depth = is_array(target) ? 1u + rnd(9u) : 1u;
    uint32_t full = 1u;
    while ((std::max(c.w, c.h) >> full) > 0u) ++full;
    c.levels = 1u + rnd(full);
    if (is_array(target)) {
        c.first_layer = rnd(c.depth);
        c.layers = 1u + rnd(c.depth - c.first_layer);
    } else {
        c.layers = 1u;
    }
    c.base_level = rnd(c.levels);
    c.max_level = c.base_level + rnd(c.levels - c.base_level + 2u);
    const bool mips = c.levels > 1u && rnd(3u) != 0u;
    c.mip = !mips ? abi::PipeMipFilter::kNone : rnd(2u) ? abi::PipeMipFilter::kLinear : abi::PipeMipFilter::kNearest;
    c.mag = rnd(2u) ? abi::PipeFilter::kLinear : abi::PipeFilter::kNearest;
    c.min = rnd(2u) ? abi::PipeFilter::kLinear : abi::PipeFilter::kNearest;
    // GL_CLAMP only with nearest filtering (no border colour table)
    static const abi::PipeWrap kWraps[4] = {abi::PipeWrap::kRepeat, abi::PipeWrap::kClampToEdge, abi::PipeWrap::kMirroredRepeat,
                                            abi::PipeWrap::kClamp};
    const uint32_t nwrap = c.mag == abi::PipeFilter::kNearest && c.min == abi::PipeFilter::kNearest ? 4u : 3u;
    c.wrap[0] = kWraps[rnd(nwrap)], c.wrap[1] = kWraps[rnd(nwrap)];
    c.bias = rnd(3u) ? 0.0f : static_cast<float>(static_cast<int>(rnd(3u)) - 1);
    c.tolerate = c.mag == abi::PipeFilter::kLinear || c.min == abi::PipeFilter::kLinear || c.mip == abi::PipeMipFilter::kLinear;
    const uint32_t bw = std::max(1u, c.w >> std::min(c.base_level, c.levels - 1u));
    const uint32_t bh = std::max(1u, c.h >> std::min(c.base_level, c.levels - 1u));
    // LOD: 2^k texels per pixel plus a quarter, away from level and filter switches
    const int32_t k = static_cast<int32_t>(rnd(5u)) - 1;
    const float scale = std::exp2(static_cast<float>(k) + 0.25f);
    const bool rot = rnd(2u);
    c.a[0] = rot ? 0.0f : scale / static_cast<float>(bw), c.b[0] = rot ? scale / static_cast<float>(bw) : 0.0f;
    c.a[1] = rot ? scale / static_cast<float>(bh) : 0.0f, c.b[1] = rot ? 0.0f : scale / static_cast<float>(bh);
    // texel centre plus a little, so that nearest sampling stays clear of texel edges at every level
    c.c0[0] = (static_cast<float>(rnd(3u * bw)) - static_cast<float>(bw) + 0.37f) / static_cast<float>(bw);
    c.c0[1] = (static_cast<float>(rnd(3u * bh)) - static_cast<float>(bh) + 0.41f) / static_cast<float>(bh);
    if (one) c.a[1] = c.b[1] = c.c0[1] = 0.0f;
    const uint32_t lc = ncoord(target);
    if (is_array(target)) {
        // layer coordinates beyond both ends and across the quad; a layer between two halves rounds up
        c.c0[lc] = rndf(-1.6f, static_cast<float>(c.layers) + 0.6f);
        if (rnd(4u) == 0u) c.c0[lc] = static_cast<float>(rnd(c.layers + 1u)) - 0.5f;
        if (rnd(2u)) c.a[lc] = rndf(-1.0f, 1.0f);
        if (rnd(2u)) c.b[lc] = rndf(-1.0f, 1.0f);
    }
    const float view_top = static_cast<float>(std::min(c.max_level, c.levels - 1u) - c.base_level);
    if (op == S::Op::kTxl) c.lod = std::min(view_top + 1.0f, static_cast<float>(rnd(4u))) + (rnd(2u) ? 0.25f : -0.25f) * (c.mip != abi::PipeMipFilter::kNone ? 1.0f : 0.0f) + (c.mip == abi::PipeMipFilter::kNone ? 1.25f : 0.0f);
    if (op == S::Op::kTxb) c.lod = static_cast<float>(static_cast<int>(rnd(3u)) - 1);
    if (op == S::Op::kTxd) {
        const float s2 = std::exp2(static_cast<float>(static_cast<int>(rnd(5u)) - 1) + 0.25f);
        c.ddx[0] = s2 / static_cast<float>(bw), c.ddy[1] = one ? 0.0f : s2 / static_cast<float>(bh);
        if (one) c.ddy[0] = 0.5f * s2 / static_cast<float>(bw);
        if (!one && rnd(2u)) {
            // sheared: |ddx| = s 2^0.5 for a LOD of k + 0.6, each coordinate's gradient only s (k + 0.1)
            const float s3 = std::exp2(static_cast<float>(static_cast<int>(rnd(5u)) - 1) + 0.1f);
            c.ddx[0] = s3 / static_cast<float>(bw), c.ddx[1] = s3 / static_cast<float>(bh), c.ddy[0] = c.ddy[1] = 0.0f;
        }
    }
    if (op == S::Op::kTxf || op == S::Op::kTxs) {
        const uint32_t top = static_cast<uint32_t>(view_top);
        c.ilod = static_cast<int32_t>(rnd(top + 1u));
        const uint32_t lw = std::max(1u, bw >> c.ilod), lh = std::max(1u, bh >> c.ilod);
        // texel coordinates inside the level: a[c] whole steps, values + 0.5 truncate to the texel
        c.a[0] = lw > 1u ? 1.0f : 0.0f, c.b[0] = 0.0f, c.a[1] = 0.0f, c.b[1] = lh > 1u && !one ? 1.0f : 0.0f;
        c.c0[0] = static_cast<float>(rnd(lw > 1u ? lw - 1u : 1u)) + 0.5f, c.c0[1] = one ? 0.0f : static_cast<float>(rnd(lh > 1u ? lh - 1u : 1u)) + 0.5f;
        if (is_array(target)) c.c0[lc] = static_cast<float>(rnd(c.layers)) + 0.5f, c.a[lc] = c.b[lc] = 0.0f;
        c.tolerate = false;
    }
    return c;
}

// Layer selection on the boundaries GL fixes: clamp(floor(layer + 0.5), 0, layers - 1)
void test_layer_select() {
    for (uint32_t layers = 1; layers <= 6; ++layers)
        for (int32_t i = -3; i <= static_cast<int32_t>(2 * layers + 2); ++i) {
            Case c;
            c.target = S::TexTarget::k2DArray, c.op = S::Op::kTex;
            c.w = c.h = 4u, c.depth = layers + 2u, c.levels = 1u, c.first_layer = 1u, c.layers = layers;
            c.a[0] = 0.25f, c.b[1] = 0.25f, c.c0[0] = 0.13f, c.c0[1] = 0.11f;
            c.c0[2] = static_cast<float>(i) * 0.5f; // halves round up
            char name[64];
            std::snprintf(name, sizeof name, "layer %g of %u", static_cast<double>(c.c0[2]), layers);
            run_case(c, name);
        }
}

void test_random(uint32_t n) {
    static const S::TexTarget kTargets[4] = {S::TexTarget::k1D, S::TexTarget::k2D, S::TexTarget::k1DArray, S::TexTarget::k2DArray};
    static const S::Op kOps[6] = {S::Op::kTex, S::Op::kTxb, S::Op::kTxl, S::Op::kTxd, S::Op::kTxf, S::Op::kTxs};
    for (uint32_t i = 0; i < n; ++i) {
        const S::TexTarget t = kTargets[rnd(4u)];
        const S::Op op = kOps[rnd(6u)];
        Case c = random_case(t, op);
        char name[48];
        std::snprintf(name, sizeof name, "random %u", i);
        run_case(c, name);
    }
}

// Texel offsets of GLSL 1.30 in the lookup word, -8..7 on the axes of the target
void test_offsets(uint32_t n) {
    static const S::TexTarget kTargets[4] = {S::TexTarget::k1D, S::TexTarget::k2D, S::TexTarget::k1DArray, S::TexTarget::k2DArray};
    static const S::Op kOps[5] = {S::Op::kTex, S::Op::kTxb, S::Op::kTxl, S::Op::kTxd, S::Op::kTxf};
    for (uint32_t i = 0; i < n; ++i) {
        const S::TexTarget t = kTargets[rnd(4u)];
        Case c = random_case(t, kOps[rnd(5u)]);
        // GL_CLAMP as clamp to edge clamps after the offset, sw_tex before it
        for (abi::PipeWrap& w : c.wrap)
            if (w == abi::PipeWrap::kClamp) w = abi::PipeWrap::kClampToEdge;
        for (uint32_t k = 0; k < ncoord(t); ++k) c.off[k] = static_cast<int8_t>(static_cast<int>(rnd(16u)) - 8);
        if (c.op == S::Op::kTxf) {
            // fetches outside the level are undefined: offsets keep the quad's texels inside
            const uint32_t bl = std::min(c.base_level, c.levels - 1u);
            const int32_t lw[2] = {static_cast<int32_t>(std::max(1u, std::max(1u, c.w >> bl) >> c.ilod)),
                                   static_cast<int32_t>(std::max(1u, std::max(1u, c.h >> bl) >> c.ilod))};
            for (uint32_t k = 0; k < ncoord(t); ++k) {
                const int32_t x0 = static_cast<int32_t>(c.c0[k]), x1 = x0 + ((k ? c.b[1] : c.a[0]) > 0.0f ? 1 : 0);
                const int32_t lo = std::max(-8, -x0), hi = std::min(7, lw[k] - 1 - x1);
                c.off[k] = static_cast<int8_t>(lo + static_cast<int32_t>(rnd(static_cast<uint32_t>(hi - lo + 1))));
            }
        }
        char name[48];
        std::snprintf(name, sizeof name, "offset %u", i);
        run_case(c, name);
    }
}

// Group assembler fields against hardware-verified captures
void test_encoders() {
    uint8_t b[32];
    // smp of two coordinates into r0..3 (captured enc_smp2d form)
    R::usc::Smp s;
    s.dst = R::usc::temp(4), s.data = R::usc::temp(6), s.image = R::usc::shared(4), s.sampler = R::usc::shared(0);
    const uint32_t n = R::usc::enc_smp(b, s);
    uint8_t ref[32];
    const uint32_t rn = R::usc::enc_smp2d(ref, R::usc::temp(4), 0, R::usc::temp(6), R::usc::shared(4), R::usc::shared(0), 4u);
    ++g_checks;
    if (n != rn || std::memcmp(b, ref, n)) std::printf("FAIL smp encoding differs from the captured form\n"), ++g_fail;
    // imadd64 lo hi: the model computes {hi, lo} = s0 * s1 + {s3, s2}
    rogue_model::Quad q{};
    q.temp[10][0] = 7u, q.shared[3] = 0x10000000u, q.shared[4] = 0xfffffff0u, q.shared[5] = 2u;
    uint8_t code[64];
    uint32_t at = R::usc::enc_imadd64(code, R::usc::temp(20), R::usc::temp(21), R::usc::shared(3), R::usc::temp(10),
                                      R::usc::shared(4), R::usc::shared(5));
    at += R::usc::enc_end_frag(code + at);
    rogue_model::Memory mem;
    rogue_model::Usc u(q, mem);
    ++g_checks;
    if (!u.run(code, at) || q.temp[20][0] != 0x6ffffff0u || q.temp[21][0] != 3u)
        std::printf("FAIL imadd64: %s %08x %08x\n", u.error.c_str(), q.temp[20][0], q.temp[21][0]), ++g_fail;
}

} // namespace

// Integer formats: raw components of every lookup, exact; linear filters requested are point sampled
void test_integer(uint32_t n) {
    struct F {
        abi::PipeFmt f;
        S::TexRet ret;
    };
    static const F kFmts[] = {{abi::PipeFmt::kR8Uint, S::TexRet::kUint},          {abi::PipeFmt::kR8Sint, S::TexRet::kInt},
                              {abi::PipeFmt::kR8G8Uint, S::TexRet::kUint},        {abi::PipeFmt::kR8G8Sint, S::TexRet::kInt},
                              {abi::PipeFmt::kR8G8B8A8Uint, S::TexRet::kUint},    {abi::PipeFmt::kR8G8B8A8Sint, S::TexRet::kInt},
                              {abi::PipeFmt::kR16Uint, S::TexRet::kUint},         {abi::PipeFmt::kR16Sint, S::TexRet::kInt},
                              {abi::PipeFmt::kR16G16Uint, S::TexRet::kUint},      {abi::PipeFmt::kR16G16Sint, S::TexRet::kInt},
                              {abi::PipeFmt::kR16G16B16A16Uint, S::TexRet::kUint}, {abi::PipeFmt::kR16G16B16A16Sint, S::TexRet::kInt},
                              {abi::PipeFmt::kR32Uint, S::TexRet::kUint},         {abi::PipeFmt::kR32Sint, S::TexRet::kInt},
                              {abi::PipeFmt::kR32G32Uint, S::TexRet::kUint},      {abi::PipeFmt::kR32G32Sint, S::TexRet::kInt},
                              {abi::PipeFmt::kR32G32B32A32Uint, S::TexRet::kUint}, {abi::PipeFmt::kR32G32B32A32Sint, S::TexRet::kInt},
                              {abi::PipeFmt::kR10G10B10A2Uint, S::TexRet::kUint}};
    static const S::Op kOps[] = {S::Op::kTex, S::Op::kTxb, S::Op::kTxl, S::Op::kTxd, S::Op::kTxf};
    static const S::TexTarget kTargets[] = {S::TexTarget::k2D, S::TexTarget::k1D, S::TexTarget::k2DArray};
    for (uint32_t i = 0; i < n; ++i) {
        const F& f = kFmts[i % (sizeof(kFmts) / sizeof(kFmts[0]))];
        Case c = random_case(kTargets[rnd(3u)], kOps[rnd(5u)]);
        c.fmt = f.f, c.ret = f.ret, c.tolerate = false, c.unaligned_ok = gpu::pipe::fmt_info(f.f).bytes < 4u;
        char name[64];
        std::snprintf(name, sizeof(name), "integer format %u", static_cast<unsigned>(f.f));
        run_case(c, name);
    }
}

// textureSize of 3D textures: width, height and depth of the level, the level count
void test_size_3d(uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
        Case c;
        c.target = S::TexTarget::k3D, c.op = S::Op::kTxs;
        c.w = 1u + rnd(40u), c.h = 1u + rnd(40u), c.depth = 1u + rnd(40u);
        uint32_t full = 1u;
        while ((std::max({c.w, c.h, c.depth}) >> full) > 0u) ++full;
        c.levels = 1u + rnd(full);
        c.base_level = rnd(c.levels), c.max_level = c.base_level + rnd(c.levels - c.base_level + 2u);
        const uint32_t top = std::min(c.max_level, c.levels - 1u) - c.base_level;
        c.ilod = static_cast<int32_t>(rnd(top + 1u));
        run_case(c, "3D texture size");
    }
}

// Projective lookups of arrays: s and t divided by q, the layer not
void test_proj_arrays(uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
        const S::TexTarget t = rnd(2u) ? S::TexTarget::k2DArray : S::TexTarget::k1DArray;
        Case c = random_case(t, S::Op::kTex);
        c.op = S::Op::kTxp;
        const float q = rnd(2u) ? rndf(0.5f, 2.0f) : -rndf(0.5f, 2.0f);
        for (uint32_t k = 0; k < ncoord(t); ++k) c.a[k] *= q, c.b[k] *= q, c.c0[k] *= q;
        c.c0[3] = q;
        run_case(c, "projective array lookup");
    }
}

int main(int argc, char** argv) {
    const uint32_t n = argc > 1 ? static_cast<uint32_t>(std::atoi(argv[1])) : 600u;
    if (argc > 2) g_rng.seed(static_cast<uint32_t>(std::strtoul(argv[2], nullptr, 0)));
    test_encoders();
    test_layer_select();
    test_random(n);
    test_offsets(n / 3u);
    test_integer(n / 2u);
    test_size_3d(n / 6u);
    test_proj_arrays(n / 3u);
    std::printf("rogue tpu test: %d checks, %d model runs (%d unaligned declined), %d failed\n", g_checks, g_runs, g_unaligned, g_fail);
    return g_fail ? 1 : 0;
}
