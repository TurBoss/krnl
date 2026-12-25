// Host test of converted primitives: points, lines, polygon modes, line stipple, smooth lines and points and mixed
// interpolation go through hook_raster (prims batch, fragment variants); a triangle rasterizer with the software
// pipe's rule feeds the coefficient planes to the fragment code on the USC model, against the software pipe. The
// target goes through the model's background load-op and PBE store in each colour format the driver renders
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/pvr-rogue/pipe.cc"
#include "drivers/pvr-rogue/test/rogue_model.h"
#include "drivers/pvr-rogue/tri_capture.h"
#include "core/util/geom_rules.h"
#include "core/util/sw_fmt.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

namespace usr {
void* realloc(void* p, size_t n) { return std::realloc(p, n); }
} // namespace usr

namespace {
// System BOs of the driver (polygon stipple textures) in one range the model reads
alignas(4096) uint8_t g_arena[1u << 20];
uint64_t g_arena_used = 0;
} // namespace

namespace pvr::rogue::rt {
bool host_to_gpu(uintptr_t host, uint64_t, uint64_t& gpu) { return gpu = host & 0xffffffffffu, true; }
bool sys_take(uint64_t bytes, uint64_t& off, uint8_t*& cpu) {
    bytes = (bytes + 4095u) & ~uint64_t{4095u};
    if (bytes > sizeof(g_arena) - g_arena_used) return false;
    off = g_arena_used, cpu = g_arena + g_arena_used, g_arena_used += bytes;
    return true;
}
void sys_give(uint64_t) {}
bool ready() { return true; }
bool submit_clear_rgba8(uint64_t, uint32_t, uint32_t, uint32_t, uint32_t) { return false; }
bool flush_gpu_range(uint64_t, uint64_t) { return true; }
void wait_idle() {}
} // namespace pvr::rogue::rt

namespace {

namespace R = pvr::rogue;
namespace S = gpu::shader;
using rogue_model::f32;
using rogue_model::u32;

// Submissions of hook_raster
struct Job {
    R::raster::Target tgt;
    R::usc::FragProgram frag;
    std::vector<gpu::sw::RasterVertex> v;
    std::vector<float> extra;
};
std::vector<Job> g_jobs;

} // namespace

namespace pvr::rogue {
const RogueDevice* rogue_device() { return nullptr; }
} // namespace pvr::rogue

namespace pvr::rogue::raster {
bool ready() { return true; }
bool submit(const Target& t, const usc::FragProgram& f, const gpu::sw::RasterVertex* v, uint32_t n, const float* extra) {
    Job j{t, {}, std::vector<gpu::sw::RasterVertex>(v, v + n), {}};
    if (!j.frag.copy_from(f)) return false;
    const uint32_t nin = f.input_count;
    if (nin > 1u && extra) j.extra.assign(extra, extra + size_t(n) * (nin - 1u) * 4u);
    g_jobs.push_back(std::move(j));
    return true;
}
void reset_ocquery(uint16_t) {}
uint32_t read_ocquery(uint16_t) { return 0; }
} // namespace pvr::rogue::raster

namespace {

int g_checks = 0, g_fail = 0;
// one more failed check; PRIM_FAILFAST ends the run at the first (mutation runs)
int failed_check() {
    if (getenv("PRIM_FAILFAST")) std::exit(1);
    return ++g_fail;
}
uint64_t g_pixels = 0, g_quads = 0;
std::mt19937 g_rng(20261224u);
bool g_verbose = false;

uint32_t rnd(uint32_t n) { return n ? static_cast<uint32_t>(g_rng() % n) : 0u; }
float rndf(float a, float b) { return a + (b - a) * static_cast<float>(g_rng() % 1000000u) / 1000000.0f; }

constexpr uint32_t kW = 64, kH = 64;

// Target pixels through the software pipe's format conversion
template <abi::PipeFmt F> struct FmtOps {
    static void pack(const float c[4], uint8_t* p) { gpu::sw::Px<F>::pack(c, p); }
    static void unpack(const uint8_t* p, float o[4]) { gpu::sw::Px<F>::unpack(p, o); }
};
bool px_conv(abi::PipeFmt f, bool pack, const float* c, uint8_t* p, float* o) {
    switch (f) {
#define PX_CASE(F)                                                                                                     \
    case abi::PipeFmt::F: pack ? FmtOps<abi::PipeFmt::F>::pack(c, p) : FmtOps<abi::PipeFmt::F>::unpack(p, o); return true;
        PX_CASE(kR8G8B8A8Unorm) PX_CASE(kB8G8R8A8Unorm) PX_CASE(kB5G6R5Unorm) PX_CASE(kB4G4R4A4Unorm)
        PX_CASE(kB5G5R5A1Unorm) PX_CASE(kR8Unorm) PX_CASE(kR8G8Unorm) PX_CASE(kR10G10B10A2Unorm) PX_CASE(kR16Float)
        PX_CASE(kR16G16Float) PX_CASE(kR16G16B16A16Float) PX_CASE(kR8G8B8A8Srgb) PX_CASE(kB8G8R8A8Srgb) PX_CASE(kR32Float)
#undef PX_CASE
    default: return false;
    }
}
uint32_t fmt_bytes(abi::PipeFmt f) { return P::fmt_info(f).bytes; }

struct Sh {
    S::Module m;
    P::Shader* h = nullptr;
};
std::vector<Sh*> g_shaders;
Sh* finish(Sh* s) {
    const char* err = nullptr;
    if (!S::validate(s->m, &err)) std::printf("invalid module: %s\n", err), std::exit(1);
    s->h = gpu::sw::sw_shader_create(s->m);
    g_shaders.push_back(s);
    return s;
}

// VS: position from attribute 0, colour from 1, generic 0 from 2 and with psize the point size from attribute 2 .w
// with clip: eight clip distances, generic 0 minus 0.5 and the colour minus 0.25
Sh* vs_shader(bool psize, bool clip = false) {
    Sh* s = new Sh;
    S::Module& m = s->m;
    m.stage = S::Stage::kVertex;
    m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kPosition)), S::isrc(m.input(S::Sem::kGeneric, 0)));
    const uint32_t a1 = m.input(S::Sem::kGeneric, 1);
    m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kColor, 0)), S::isrc(a1));
    const uint32_t a2 = m.input(S::Sem::kGeneric, 2);
    m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kGeneric, 0)), S::isrc(a2));
    if (psize) m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kPointSize, 0, 0x1)), S::isrc(a2, S::swz_rep(3)));
    if (clip) {
        const uint32_t h = m.imm_f(-0.5f, -0.5f, -0.5f, -0.5f), q = m.imm_f(-0.25f, -0.25f, -0.25f, -0.25f);
        m.emit(S::Op::kAdd, S::odst(m.output(S::Sem::kClipDist, 0)), S::isrc(a2), S::msrc(h));
        m.emit(S::Op::kAdd, S::odst(m.output(S::Sem::kClipDist, 1)), S::isrc(a1), S::msrc(q));
    }
    return finish(s);
}

// kTex2: the product of units 0 and 1 at generic 0; kTexU1: unit 1 alone times the colour; kAllUnits: samplers declared on
// every unit of the driver; kMrt: targets colour, colour.zxyw, generic 0, colour times generic 0
// kDual: colour and the second colour generic 0; kMrtRev: kMrt with the outputs declared from the last target down
// kInt: the targets of int_mask F2I(generic 0 * scale - offset), within the 32-bit range, the others the colour
enum class Fs { kColor, kPointCoord, kMixed, kFragCoord, kFrontFace, kTex2, kTexU1, kAllUnits, kMrt, kDual, kMrtRev, kInt };
Sh* fs_shader(Fs k, S::Interp gen = S::Interp::kSmooth, bool early = false, uint32_t targets = 1, uint32_t int_mask = 0) {
    Sh* s = new Sh;
    S::Module& m = s->m;
    m.stage = S::Stage::kFragment;
    m.early_depth = early;
    if (k == Fs::kInt) {
        const uint32_t col = m.input(S::Sem::kColor, 0), g = m.input(S::Sem::kGeneric, 0, gen);
        const uint32_t sc = m.imm_f(2.0e9f, 1.5e9f, 1.0e9f, 2.1e9f), off = m.imm_f(-1.0e9f, -0.7e9f, 0.0f, -1.0e9f);
        const uint32_t a = m.temp(), b = m.temp();
        m.emit(S::Op::kMul, S::rdst(a), S::isrc(g), S::msrc(sc));
        m.emit(S::Op::kAdd, S::rdst(b), S::rsrc(a), S::msrc(off));
        for (uint32_t t = 0; t < targets; ++t) {
            const uint32_t o = m.output(S::Sem::kColor, t);
            if (int_mask >> t & 1u) m.emit(S::Op::kF2I, S::odst(o), S::rsrc(b, S::swz(t & 3u, (t + 1u) & 3u, (t + 2u) & 3u, (t + 3u) & 3u)));
            else m.emit(S::Op::kMov, S::odst(o), S::isrc(col));
        }
        return finish(s);
    }
    if (k == Fs::kMrtRev) {
        const uint32_t col = m.input(S::Sem::kColor, 0), g = m.input(S::Sem::kGeneric, 0, gen);
        for (uint32_t t = targets; t-- > 0;) {
            const uint32_t o = m.output(S::Sem::kColor, t);
            if (t == 0) m.emit(S::Op::kMov, S::odst(o), S::isrc(col));
            if (t == 1) m.emit(S::Op::kMov, S::odst(o), S::isrc(col, S::swz(2, 0, 1, 3)));
            if (t == 2) m.emit(S::Op::kMov, S::odst(o), S::isrc(g));
            if (t == 3) m.emit(S::Op::kMul, S::odst(o), S::isrc(col), S::isrc(g));
        }
        return finish(s);
    }
    const uint32_t out = m.output(S::Sem::kColor, 0);
    const uint32_t col = m.input(S::Sem::kColor, 0);
    switch (k) {
    case Fs::kColor: m.emit(S::Op::kMov, S::odst(out), S::isrc(col)); break;
    case Fs::kPointCoord: {
        const uint32_t pc = m.input(S::Sem::kPointCoord, 0, S::Interp::kSmooth, 0x3);
        m.emit(S::Op::kMov, S::odst(out, 0x3), S::isrc(pc));
        m.emit(S::Op::kMov, S::odst(out, 0xc), S::isrc(col));
        break;
    }
    case Fs::kMixed: {
        const uint32_t g = m.input(S::Sem::kGeneric, 0, gen);
        m.emit(S::Op::kMov, S::odst(out, 0x5), S::isrc(col));
        m.emit(S::Op::kMov, S::odst(out, 0xa), S::isrc(g));
        break;
    }
    case Fs::kFrontFace: {
        const uint32_t ff = m.input(S::Sem::kFrontFace, 0, S::Interp::kFlat, 0x1);
        const uint32_t back = m.imm_f(0.25f, 0.5f, 0.75f, 1.0f);
        m.emit(S::Op::kSel, S::odst(out), S::isrc(ff, S::swz_rep(0)), S::isrc(col), S::msrc(back));
        break;
    }
    case Fs::kTex2: {
        const uint32_t g = m.input(S::Sem::kGeneric, 0, gen), a = m.temp(), b = m.temp();
        for (uint8_t u = 0; u < 2; ++u) {
            m.sampler(u, S::TexTarget::k2D);
            S::Inst& tx = m.emit(S::Op::kTex, S::rdst(u ? b : a), S::isrc(g, S::swz(0, 1, 1, 1)));
            tx.unit = u, tx.target = S::TexTarget::k2D;
        }
        m.emit(S::Op::kMul, S::odst(out), S::rsrc(a), S::rsrc(b));
        break;
    }
    case Fs::kTexU1: {
        const uint32_t g = m.input(S::Sem::kGeneric, 0, gen), a = m.temp();
        m.sampler(1, S::TexTarget::k2D);
        S::Inst& tx = m.emit(S::Op::kTex, S::rdst(a), S::isrc(g, S::swz(0, 1, 1, 1)));
        tx.unit = 1, tx.target = S::TexTarget::k2D;
        m.emit(S::Op::kMul, S::odst(out), S::rsrc(a), S::isrc(col));
        break;
    }
    case Fs::kMrt: {
        const uint32_t g = m.input(S::Sem::kGeneric, 0, gen);
        m.emit(S::Op::kMov, S::odst(out), S::isrc(col));
        if (targets > 1) m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kColor, 1)), S::isrc(col, S::swz(2, 0, 1, 3)));
        if (targets > 2) m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kColor, 2)), S::isrc(g));
        if (targets > 3) m.emit(S::Op::kMul, S::odst(m.output(S::Sem::kColor, 3)), S::isrc(col), S::isrc(g));
        break;
    }
    case Fs::kDual: {
        const uint32_t g = m.input(S::Sem::kGeneric, 0, gen);
        m.emit(S::Op::kMov, S::odst(out), S::isrc(col));
        m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kColor1, 0)), S::isrc(g));
        break;
    }
    case Fs::kMrtRev: case Fs::kInt: break;
    case Fs::kAllUnits:
        for (uint8_t u = 0; u < R::usc::kMaxTextureUnits; ++u) m.sampler(u, S::TexTarget::k2D);
        m.emit(S::Op::kMov, S::odst(out), S::isrc(col));
        break;
    case Fs::kFragCoord: {
        const uint32_t fc = m.input(S::Sem::kFragCoord, 0, S::Interp::kNoPerspective);
        const uint32_t k64 = m.imm_f(1.0f / 64.0f, 1.0f / 64.0f, 1.0f, 1.0f);
        m.emit(S::Op::kMul, S::odst(out, 0x3), S::isrc(fc), S::msrc(k64));
        m.emit(S::Op::kMov, S::odst(out, 0xc), S::isrc(col));
        break;
    }
    }
    return finish(s);
}

uint32_t background(uint32_t x, uint32_t y) {
    return (0x20u + ((x * 7u + y * 3u) & 0xbfu)) << 24 | ((x * 37u + y * 11u) & 0x3fu) << 16 | ((x * 5u + y * 53u) & 0x3fu) << 8 |
           ((x ^ y) & 0x3fu);
}

struct Case {
    explicit Case(const char* n) : name(n) {}
    const char* name;
    abi::PipePrim prim = abi::PipePrim::kTriangles;
    uint32_t count = 0;
    Fs fs = Fs::kColor;
    S::Interp gen = S::Interp::kSmooth;
    bool psize = false;
    P::Raster rs;
    bool blend = false;
    uint32_t logic = 0; // PipeLogicOp + 1
    uint8_t mask = 0xf;
    bool persp = true;  // random w
    uint32_t tol = 2;   // per channel
    uint32_t bad_ok = 0; // pixels allowed beyond tol
    abi::PipeFmt fmt = abi::PipeFmt::kR8G8B8A8Unorm;
    const char* decline = nullptr; // the reason hook_raster has to decline with
    bool early = false;            // early fragment tests
    uint32_t pitch_pad = 0;        // pixels past the width in a row
    uint32_t targets = 1;          // colour targets of kMrt, each with a blend kind (0 none, 1 alpha, 2 add, 3 modulate,
                                   // 4 constant colour, 5 destination alpha, 6 and 7 second colour)
    uint8_t kinds[4]{}, masks[4] = {0xf, 0xf, 0xf, 0xf};
    abi::PipeFmt fmts[4] = {abi::PipeFmt::kNone, abi::PipeFmt::kNone, abi::PipeFmt::kNone, abi::PipeFmt::kNone}; // kNone: fmt
    float blend_color[4] = {};
    Sh* fs_sh = nullptr; // the fragment shader of an earlier case (program cache)
    bool clip = false;   // eight clip distances of the vertex shader (vs_shader)
};

// Blending of a colour target of kind k (Case::kinds)
void target_blend(P::Blend& b, uint32_t k) {
    using F = abi::PipeBlendFactor;
    static const F kSrc[8] = {F::kOne, F::kSrcAlpha, F::kOne, F::kDstColor, F::kConstColor, F::kOneMinusDstAlpha,
                              F::kSrc1Color, F::kSrc1Alpha},
                   kDst[8] = {F::kZero, F::kOneMinusSrcAlpha, F::kOne, F::kZero, F::kOneMinusConstAlpha, F::kDstAlpha,
                              F::kOneMinusSrc1Alpha, F::kOneMinusSrc1Color};
    b.enable = k != 0, b.src_rgb = b.src_a = kSrc[k % 8], b.dst_rgb = b.dst_a = kDst[k % 8];
}

// Linear RGBA8 8x8 textures of the kTex2 program on units 0 and 1, nearest and repeating, in the model's memory
uint32_t* g_texels[2];
P::TexBinding user_texture(uint32_t u) {
    P::TexBinding tb;
    tb.tex.fmt = abi::PipeFmt::kR8G8B8A8Unorm, tb.tex.target = abi::PipeTexTarget::k2D;
    tb.tex.width = tb.tex.height = 8, tb.tex.pitch = 32, tb.tex.levels = 1, tb.tex.max_level = 0;
    tb.tex.mem = {reinterpret_cast<uintptr_t>(g_texels[u]), 64 * 4};
    tb.samp.min = tb.samp.mag = abi::PipeFilter::kNearest, tb.samp.mip = abi::PipeMipFilter::kNone;
    return tb;
}

// Plane A x + B y + C through three values at the hardware vertex positions
void plane(const gpu::sw::RasterVertex* t, const float* f, float* abc) {
    const double x0 = t[0].x, y0 = t[0].y, dx1 = t[1].x - x0, dy1 = t[1].y - y0, dx2 = t[2].x - x0, dy2 = t[2].y - y0;
    const double det = dx1 * dy2 - dx2 * dy1, d1 = double(f[1]) - f[0], d2 = double(f[2]) - f[0];
    const double a = det != 0.0 ? (d1 * dy2 - d2 * dy1) / det : 0.0, b = det != 0.0 ? (dx1 * d2 - dx2 * d1) / det : 0.0;
    abc[0] = static_cast<float>(a), abc[1] = static_cast<float>(b), abc[2] = static_cast<float>(f[0] - a * x0 - b * y0);
}

// Draws the jobs into the target: coverage as the software pipe's rasterizer (top-left rule) on the card's grid at the
// pixel centres the hardware samples (integer coordinates of the shifted vertices), fragments on the USC model; the
// background load-op samples the target with the driver's image words, the PBE stores with its PBE words
bool model_draw(uint8_t* target, uint32_t bytes, const char* name) {
    for (const Job& j : g_jobs) {
        const rogue_model::Memory tmem{reinterpret_cast<uintptr_t>(target) & 0xffffffffffu, target, bytes, target};
        const uint64_t tw0 = R::raster::target_tex_image_word0(j.tgt), tw1 = R::raster::target_tex_image_word1(j.tgt);
        const uint32_t iw[4] = {uint32_t(tw0), uint32_t(tw0 >> 32), uint32_t(tw1), uint32_t(tw1 >> 32)};
        const uint32_t nt = j.tgt.num_targets > 1u ? j.tgt.num_targets : 1u;
        uint64_t pbe0[R::usc::kMaxColorTargets];
        uint32_t sw0[R::usc::kMaxColorTargets], sw1[R::usc::kMaxColorTargets];
        for (uint32_t t = 0; t < nt; ++t) {
            const R::raster::ColorTarget ct = R::raster::target_color(j.tgt, t);
            pbe0[t] = R::raster::target_pbe_word0(ct.fmt, ct.pitch, false);
            sw0[t] = R::pbe_state_word0(ct.gpu_va), sw1[t] = R::raster::target_pbe_state_word1(j.tgt, t);
        }
        const uint64_t pbe1 = R::raster::target_pbe_word1(j.tgt);
        // several targets or other outputs than U8: the generated load-op program with the driver's shared words
        gpu::Vec<uint8_t> bgp;
        uint32_t bgw[8u * R::usc::kMaxColorTargets];
        const uint32_t nbgw = R::raster::background_state(j.tgt, bgw);
        const bool gen = R::raster::generated_loadop(j.tgt);
        R::usc::FragOut outs[R::usc::kMaxColorTargets];
        if (gen && (!R::raster::target_outputs(j.tgt, outs) || !R::usc::compile_background(nt, outs, bgp))) {
            std::printf("FAIL %s: load-op program\n", name);
            return false;
        }
        const uint32_t nin = j.frag.input_count;
        const uint32_t cx0 = j.tgt.clip_w ? j.tgt.clip_x : 0u, cy0 = j.tgt.clip_h ? j.tgt.clip_y : 0u;
        const uint32_t cx1 = j.tgt.clip_w ? cx0 + j.tgt.clip_w : j.tgt.width, cy1 = j.tgt.clip_h ? cy0 + j.tgt.clip_h : j.tgt.height;
        for (size_t t0 = 0; t0 + 2 < j.v.size(); t0 += 3) {
            const gpu::sw::RasterVertex* t = &j.v[t0];
            int64_t X[3], Y[3];
            // the card snaps to 1/16 pixel (Mesa pvr_physical_device.c:628-629), rounded once as the software pipe's grid;
            // its planes come from the snapped positions
            gpu::sw::RasterVertex sv[3];
            for (int k = 0; k < 3; ++k) {
                auto snap = [](float hw) { return int64_t{gpu::geom_rules::snap(hw + 0.5f, 4)}; };
                X[k] = snap(t[k].x), Y[k] = snap(t[k].y);
                sv[k] = t[k], sv[k].x = float(X[k]) / 256.0f - 0.5f, sv[k].y = float(Y[k]) / 256.0f - 0.5f;
            }
            int64_t area = (X[1] - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (Y[1] - Y[0]);
            if (!area) continue;
            int o[3] = {0, 1, 2};
            if (area < 0) o[1] = 2, o[2] = 1;
            // coefficients: W, then per input and component
            rogue_model::Quad base{};
            R::raster::SharedState sh;
            R::raster::build_shared_state(j.frag, j.tgt.tex, 0u, 0u, sh);
            for (uint32_t i = 0; i < sh.dwords; ++i) base.shared[i] = sh.data[i];
            float abc[3], f[3];
            for (int k = 0; k < 3; ++k) f[k] = t[k].inv_w;
            plane(sv, f, abc);
            for (int k = 0; k < 3; ++k) base.coeff[k] = u32(abc[k]);
            for (uint32_t in = 0; in < nin; ++in) {
                const bool persp = j.frag.perspective && !(j.frag.np_mask >> in & 1u);
                for (uint32_t c = 0; c < 4; ++c) {
                    for (int k = 0; k < 3; ++k) {
                        const float val = in == 0 ? t[k].value[c] : j.extra[((t0 + k) * (nin - 1u) + in - 1u) * 4u + c];
                        f[k] = persp ? val * t[k].inv_w : val;
                    }
                    plane(sv, f, abc);
                    const uint32_t at = (j.frag.perspective ? 4u : 0u) + 16u * in + 4u * c;
                    for (int k = 0; k < 3; ++k) base.coeff[at + k] = u32(abc[k]);
                }
            }
            auto inside = [&](int32_t px, int32_t py) {
                if (px < int32_t(cx0) || py < int32_t(cy0) || px >= int32_t(cx1) || py >= int32_t(cy1)) return false;
                const int64_t sx = int64_t(px) * 256 + 128, sy = int64_t(py) * 256 + 128;
                for (int k = 0; k < 3; ++k) {
                    const int a = o[k], b = o[(k + 1) % 3];
                    const int64_t dx = X[b] - X[a], dy = Y[b] - Y[a];
                    const int64_t thr = (dy < 0 || (dy == 0 && dx > 0)) ? 0 : 1;
                    if (dx * (sy - Y[a]) - dy * (sx - X[a]) < thr) return false;
                }
                return true;
            };
            int64_t minx = X[0], maxx = X[0], miny = Y[0], maxy = Y[0];
            for (int k = 1; k < 3; ++k) minx = std::min(minx, X[k]), maxx = std::max(maxx, X[k]), miny = std::min(miny, Y[k]), maxy = std::max(maxy, Y[k]);
            const int32_t px0 = static_cast<int32_t>(std::max<int64_t>(int64_t(cx0), (minx >> 8) - 1)) & ~1;
            const int32_t py0 = static_cast<int32_t>(std::max<int64_t>(int64_t(cy0), (miny >> 8) - 1)) & ~1;
            const int32_t px1 = static_cast<int32_t>(std::min<int64_t>(int64_t(cx1) - 1, (maxx >> 8) + 1));
            const int32_t py1 = static_cast<int32_t>(std::min<int64_t>(int64_t(cy1) - 1, (maxy >> 8) + 1));
            for (int32_t qy = py0; qy <= py1; qy += 2)
                for (int32_t qx = px0; qx <= px1; qx += 2) {
                    bool cov[4], any = false;
                    for (uint32_t l = 0; l < 4; ++l) any |= cov[l] = inside(qx + int32_t(l & 1), qy + int32_t(l >> 1));
                    if (!any) continue;
                    rogue_model::Quad q = base;
                    rogue_model::Usc lop(q, tmem);
                    if (gen) {
                        rogue_model::Quad bq{};
                        for (uint32_t i = 0; i < nbgw; ++i) bq.shared[i] = bgw[i];
                        for (uint32_t l = 0; l < 4; ++l) bq.x[l] = float(qx + int32_t(l & 1)), bq.y[l] = float(qy + int32_t(l >> 1));
                        rogue_model::Usc bu(bq, tmem);
                        if (!bu.run(bgp.data(), uint32_t(bgp.size()))) {
                            std::printf("FAIL %s: load-op program: %s\n", name, bu.error.c_str());
                            return false;
                        }
                        for (uint32_t l = 0; l < 4; ++l) {
                            q.x[l] = bq.x[l], q.y[l] = bq.y[l];
                            for (uint32_t r = 0; r < 4; ++r) q.pixout[r][l] = bq.pixout[r][l];
                        }
                    }
                    for (uint32_t l = 0; l < 4 && !gen; ++l) {
                        const int32_t x = qx + int32_t(l & 1), y = qy + int32_t(l >> 1);
                        q.x[l] = float(x), q.y[l] = float(y);
                        float bg[4];
                        if (x < 0 || y < 0 || x >= int32_t(kW) || y >= int32_t(kH)) continue;
                        if (!lop.load_texel(iw, x, y, bg)) {
                            std::printf("FAIL %s: load-op: %s\n", name, lop.error.c_str());
                            return false;
                        }
                        q.pixout[0][l] = 0;
                        for (uint32_t c = 0; c < 4; ++c)
                            q.pixout[0][l] |= static_cast<uint32_t>(std::nearbyint(std::fmin(std::fmax(bg[c], 0.0f), 1.0f) * 255.0f)) << (8 * c);
                    }
                    const rogue_model::Memory mem{reinterpret_cast<uintptr_t>(g_arena) & 0xffffffffffu, g_arena, sizeof(g_arena)};
                    rogue_model::Usc usc(q, mem);
                    ++g_quads;
                    if (!usc.run(j.frag.code.data(), j.frag.bytes())) {
                        std::printf("FAIL %s: model: %s\n", name, usc.error.c_str());
                        return false;
                    }
                    for (uint32_t l = 0; l < 4; ++l) {
                        const int32_t x = qx + int32_t(l & 1), y = qy + int32_t(l >> 1);
                        if (!cov[l] || (q.feedback && !q.fed[l])) continue;
                        for (uint32_t t = 0; t < nt; ++t) {
                            const uint32_t pos = sw1[t] >> 14 & 3u;
                            uint32_t src[4] = {};
                            for (uint32_t k = 0; pos + k < 4u; ++k) src[k] = q.pixout[pos + k][l];
                            if ((sw1[t] >> 16 & 7u) != t) {
                                std::printf("FAIL %s: MRT index of target %u\n", name, t);
                                return false;
                            }
                            if (!rogue_model::pbe_write(tmem, pbe0[t], pbe1, sw0[t], sw1[t], uint32_t(x), uint32_t(y), src)) {
                                std::printf("FAIL %s: PBE store of target %u at %d,%d\n", name, t, x, y);
                                return false;
                            }
                        }
                        ++g_pixels;
                    }
                }
        }
    }
    return true;
}

void ppm(const char* name, const uint8_t* img) {
    if (!getenv("PRIM_PPM")) return;
    char fn[128];
    std::snprintf(fn, sizeof fn, "objs/pvr-prim-test/%s.ppm", name);
    FILE* f = std::fopen(fn, "wb");
    if (!f) return;
    std::fprintf(f, "P6\n%u %u\n255\n", kW, kH);
    for (uint32_t i = 0; i < kW * kH; ++i) std::fwrite(img + i * 4, 1, 3, f);
    std::fclose(f);
}

// Channel k of pixel p in format f against the software pipe: the stored field of fixed point formats in steps (tol of
// 255 for 8 bits and more, one step for 2 to 6 bits, exact for 1 bit), half and single floats as values within tol / 255
// (relative above 1); one_step: one step of every fixed point width, floats exact. Returns the deviation in
// tolerances, above 1 fails
float chan_dev(abi::PipeFmt f, const gpu::sw::ChanLayout& lay, uint32_t k, const uint8_t* ref, const uint8_t* hw, uint32_t tol,
               bool one_step = false) {
    if (!lay.bits[k]) return 0.0f;
    const P::FmtInfo& info = P::fmt_info(f);
    if (info.kind == P::kFloat) {
        float fr[4], fh[4];
        px_conv(f, false, nullptr, const_cast<uint8_t*>(ref), fr), px_conv(f, false, nullptr, const_cast<uint8_t*>(hw), fh);
        if (fr[k] != fr[k] || fh[k] != fh[k]) return fr[k] != fr[k] && fh[k] != fh[k] ? 0.0f : 1e9f;
        const float d = std::abs(fr[k] - fh[k]);
        if (one_step || !tol) return d > 0.0f ? 1e9f : 0.0f;
        return d / (float(tol) / 255.0f * std::max(1.0f, std::abs(fr[k])));
    }
    uint64_t vr = 0, vh = 0;
    std::memcpy(&vr, ref, info.bytes), std::memcpy(&vh, hw, info.bytes);
    const uint64_t m = (uint64_t{1} << lay.bits[k]) - 1u;
    const float d = std::abs(float((vr >> lay.off[k]) & m) - float((vh >> lay.off[k]) & m));
    const float t = one_step ? 1.0f : lay.bits[k] >= 8u ? std::round(float(tol) * float(m) / 255.0f) : lay.bits[k] >= 2u ? 1.0f : 0.0f;
    return t > 0.0f ? d / t : d > 0.0f ? 1e9f : 0.0f;
}

// Vertices: position (clip space), colour, generic 0 (.w: point size)
bool run_case(const Case& c, const std::vector<float>& verts) {
    if (const char* only = getenv("PRIM_ONLY"); only && std::strcmp(only, c.name)) return true;
    ++g_checks;
    const uint32_t nt = c.targets;
    abi::PipeFmt fmt[4];
    uint32_t bpp[4], pitch[4], plane[4], at0[4], total = 0;
    for (uint32_t t = 0; t < nt; ++t) {
        fmt[t] = c.fmts[t] != abi::PipeFmt::kNone ? c.fmts[t] : c.fmt;
        bpp[t] = fmt_bytes(fmt[t]), pitch[t] = (kW + c.pitch_pad) * bpp[t], plane[t] = kH * pitch[t], at0[t] = total;
        total += (plane[t] + 63u) & ~63u;
    }
    std::vector<uint8_t> ref(total), hw(total);
    for (uint32_t t = 0; t < nt; ++t)
        for (uint32_t y = 0; y < kH; ++y)
            for (uint32_t x = 0; x < kW; ++x) {
                const uint32_t b = background(x + 13 * t, y + 7 * t), at = at0[t] + y * pitch[t] + x * bpp[t];
                const float bc[4] = {float(b & 255) / 255.0f, float(b >> 8 & 255) / 255.0f, float(b >> 16 & 255) / 255.0f, float(b >> 24) / 255.0f};
                // integer targets: raw bytes
                for (uint32_t k = 0; k < bpp[t] && P::fmt_is_integer(fmt[t]); ++k) ref[at + k] = static_cast<uint8_t>((b >> (8u * (k & 3u))) * (k / 4u + 1u));
                if (!P::fmt_is_integer(fmt[t])) px_conv(fmt[t], true, bc, &ref[at], nullptr);
                std::memcpy(&hw[at], &ref[at], bpp[t]);
            }
    P::State st;
    st.ncolor = nt;
    for (uint32_t t = 0; t < nt; ++t) {
        st.color[t].fmt = fmt[t], st.color[t].width = kW, st.color[t].height = kH, st.color[t].pitch = pitch[t];
        st.color[t].mem = {reinterpret_cast<uintptr_t>(ref.data() + at0[t]), plane[t]};
    }
    st.vp = {0, 0, float(kW), float(kH), 0, 1};
    st.rs = c.rs;
    st.rs.subpixel_bits = 4; // the reference on the card's grid
    Sh* vs = vs_shader(c.psize, c.clip);
    uint32_t int_mask = 0;
    for (uint32_t t = 0; t < nt; ++t) int_mask |= P::fmt_is_integer(fmt[t]) ? 1u << t : 0u;
    Sh* fs = c.fs_sh ? c.fs_sh : fs_shader(c.fs, c.gen, c.early, nt, int_mask);
    if (c.fs == Fs::kTex2)
        for (uint32_t u = 0; u < 2; ++u) st.tex[1][u] = user_texture(u);
    if (c.fs == Fs::kTexU1) st.tex[1][1] = user_texture(1);
    st.vs = vs->h, st.fs = fs->h, st.vs_ir = &vs->m, st.fs_ir = &fs->m;
    st.vb[0].mem = {reinterpret_cast<uintptr_t>(verts.data()), verts.size() * 4};
    st.vb[0].stride = 48;
    st.nattrib = 3;
    for (uint32_t i = 0; i < 3; ++i) st.attrib[i] = {uint8_t(i), 0, abi::PipeFmt::kR32G32B32A32Float, 16 * i};
    if (c.blend) {
        P::Blend& b = st.blend[0];
        b.enable = true;
        b.src_rgb = b.src_a = abi::PipeBlendFactor::kSrcAlpha;
        b.dst_rgb = b.dst_a = abi::PipeBlendFactor::kOneMinusSrcAlpha;
    }
    for (uint32_t t = 1; t < nt; ++t) target_blend(st.blend[t], c.kinds[t]), st.blend[t].color_mask = c.masks[t];
    if (nt > 1 || c.kinds[0]) target_blend(st.blend[0], c.kinds[0]);
    for (uint32_t t = 0; t < nt && c.logic; ++t) st.blend[t].logic = true, st.blend[t].logic_op = static_cast<abi::PipeLogicOp>(c.logic - 1u);
    st.blend[0].color_mask = nt > 1 ? c.masks[0] : c.mask;
    for (uint32_t k = 0; k < 4; ++k) st.blend_color[k] = c.blend_color[k];
    P::Draw d;
    d.prim = c.prim, d.count = c.count;
    if (!gpu::sw::sw_pipe_draw(nullptr, UINT64_MAX, st, d)) {
        std::printf("FAIL %s: software pipe\n", c.name);
        return failed_check(), false;
    }
    for (uint32_t t = 0; t < nt; ++t) st.color[t].mem = {reinterpret_cast<uintptr_t>(hw.data() + at0[t]), plane[t]};
    st.rs.subpixel_bits = 0; // the driver brings its grid
    fb::FbDev dev{};
    g_jobs.clear();
    const Result r = hook_raster(&dev, st, d);
    if (c.decline) {
        if (r == Result::kDeclined && dev.pipe_reason && !std::strcmp(dev.pipe_reason, c.decline)) return true;
        std::printf("FAIL %s: expected the decline \"%s\", got %s\n", c.name, c.decline,
                    r == Result::kDeclined ? dev.pipe_reason : "no decline");
        return failed_check(), false;
    }
    if (r != Result::kSubmitted) {
        std::printf("FAIL %s: hook_raster %s: %s\n", c.name, r == Result::kDeclined ? "declined" : "failed",
                    dev.pipe_reason ? dev.pipe_reason : "?");
        for (uint32_t t = 0; t < nt && getenv("PRIM_DBG"); ++t) std::printf(" t%u fmt %u\n", t, unsigned(fmt[t]));
        return failed_check(), false;
    }
    if (!model_draw(hw.data(), uint32_t(hw.size()), c.name)) return failed_check(), false;
    std::vector<uint8_t> ref8(nt * kW * kH * 4), hw8(nt * kW * kH * 4);
    uint32_t bad = 0, wx = 0, wy = 0, wt = 0;
    float worst = 0.0f;
    for (uint32_t i = 0; i < nt * kW * kH; ++i) {
        const uint32_t t = i / (kW * kH);
        gpu::sw::ChanLayout lay{};
        gpu::sw::chan_layout(fmt[t], lay);
        float fr[4], fh[4];
        const uint32_t at = at0[t] + (i / kW % kH) * pitch[t] + (i % kW) * bpp[t];
        const bool ints = P::fmt_is_integer(fmt[t]);
        for (uint32_t k = 0; k < 4 && ints; ++k)
            fr[k] = float(ref[at + k % bpp[t]]) / 255.0f, fh[k] = float(hw[at + k % bpp[t]]) / 255.0f;
        if (!ints) px_conv(fmt[t], false, nullptr, &ref[at], fr), px_conv(fmt[t], false, nullptr, &hw[at], fh);
        // integer targets exact
        float dmax = ints && std::memcmp(&ref[at], &hw[at], bpp[t]) ? 1e9f : 0.0f;
        for (uint32_t k = 0; k < 4; ++k) {
            ref8[i * 4 + k] = uint8_t(std::nearbyint(std::fmin(std::fmax(fr[k], 0.0f), 1.0f) * 255.0f));
            hw8[i * 4 + k] = uint8_t(std::nearbyint(std::fmin(std::fmax(fh[k], 0.0f), 1.0f) * 255.0f));
            if (!ints) dmax = std::max(dmax, chan_dev(fmt[t], lay, k, &ref[at], &hw[at], c.tol));
        }
        bad += dmax > 1.0f;
        if (dmax > worst) worst = dmax, wx = i % kW, wy = i / kW % kH, wt = t;
    }
    ppm((std::string(c.name) + "_ref").c_str(), ref8.data()), ppm((std::string(c.name) + "_hw").c_str(), hw8.data());
    if (bad > c.bad_ok) {
        uint32_t a, b;
        const uint32_t i = (wt * kH + wy) * kW + wx;
        std::memcpy(&a, &ref8[i * 4], 4), std::memcpy(&b, &hw8[i * 4], 4);
        std::printf("FAIL %s (format %u): %u pixels differ by more than %u, worst %.2f tolerances at %u,%u of target %u (software %08x, model %08x)\n",
                    c.name, unsigned(fmt[wt]), bad, c.tol, worst, wx, wy, wt, a, b);
        if (getenv("PRIM_DBG")) {
            for (uint32_t t = 0; t < nt; ++t) std::printf(" t%u fmt %u kind %u mask %x\n", t, unsigned(fmt[t]), c.kinds[t], c.masks[t]);
            std::printf(" count %u logic %u\n", c.count, c.logic);
        }
        return failed_check(), false;
    }
    if (g_verbose) std::printf("ok %s: worst %.2f, %u above\n", c.name, worst, bad);
    return true;
}

std::vector<float> random_verts(uint32_t n, bool persp, float reach, float psize_lo, float psize_hi) {
    std::vector<float> v;
    for (uint32_t i = 0; i < n; ++i) {
        const float w = persp ? rndf(0.5f, 2.0f) : 1.0f;
        v.insert(v.end(), {rndf(-reach, reach) * w, rndf(-reach, reach) * w, rndf(-0.5f, 0.5f) * w, w});
        v.insert(v.end(), {rndf(0, 1), rndf(0, 1), rndf(0, 1), rndf(0.3f, 1)});
        v.insert(v.end(), {rndf(0, 1), rndf(0, 1), rndf(0, 1), rndf(psize_lo, psize_hi)});
    }
    return v;
}

void points() {
    for (int i = 0; i < 40; ++i) {
        Case c("points");
        c.prim = abi::PipePrim::kPoints, c.count = 1 + rnd(24);
        c.rs.point_size = std::round(rndf(1.0f, 7.0f) * 4.0f) / 4.0f;
        c.psize = rnd(2) != 0;
        if (c.psize) c.rs.flags |= abi::kPipeRsProgPointSize;
        run_case(c, random_verts(c.count, rnd(2) != 0, 1.1f, 1.0f, 9.0f));
    }
    for (int i = 0; i < 30; ++i) {
        Case c("sprites");
        c.prim = abi::PipePrim::kPoints, c.count = 1 + rnd(12), c.fs = Fs::kPointCoord;
        c.rs.point_size = rndf(2.0f, 12.0f);
        if (rnd(2)) c.rs.flags |= abi::kPipeRsPointSpriteLowerLeft;
        run_case(c, random_verts(c.count, true, 0.9f, 1.0f, 1.0f));
    }
    for (int i = 0; i < 30; ++i) {
        Case c("smooth points");
        c.prim = abi::PipePrim::kPoints, c.count = 1 + rnd(12), c.blend = true;
        c.rs.point_size = rndf(1.0f, 10.0f);
        c.rs.flags |= abi::kPipeRsPointSmooth;
        run_case(c, random_verts(c.count, true, 0.9f, 1.0f, 1.0f));
    }
}

void lines() {
    const abi::PipePrim prims[3] = {abi::PipePrim::kLines, abi::PipePrim::kLineStrip, abi::PipePrim::kLineLoop};
    for (int i = 0; i < 60; ++i) {
        Case c("lines");
        c.prim = prims[rnd(3)], c.count = 2 + rnd(12);
        c.rs.line_width = rnd(2) ? 1.0f : float(1 + rnd(4));
        run_case(c, random_verts(c.count, rnd(2) != 0, 1.2f, 1, 1));
    }
    for (int i = 0; i < 60; ++i) {
        Case c("stippled lines");
        c.prim = prims[rnd(3)], c.count = 2 + rnd(10);
        c.rs.line_width = rnd(3) ? 1.0f : 2.0f;
        c.rs.flags |= abi::kPipeRsLineStipple;
        c.rs.line_factor = static_cast<uint16_t>(1 + rnd(3)), c.rs.line_pattern = static_cast<uint16_t>(g_rng());
        run_case(c, random_verts(c.count, rnd(2) != 0, 1.2f, 1, 1));
    }
    for (int i = 0; i < 40; ++i) {
        Case c("smooth lines");
        c.prim = prims[rnd(3)], c.count = 2 + rnd(8), c.blend = true, c.tol = 3;
        c.rs.line_width = rndf(1.0f, 4.0f);
        c.rs.flags |= abi::kPipeRsLineSmooth;
        if (c.prim == abi::PipePrim::kLines && rnd(2)) {
            c.rs.flags |= abi::kPipeRsLineStipple;
            c.rs.line_factor = static_cast<uint16_t>(1 + rnd(3)), c.rs.line_pattern = static_cast<uint16_t>(g_rng());
        }
        run_case(c, random_verts(c.count, rnd(2) != 0, 1.1f, 1, 1));
    }
    // Axis-aligned lines on pixel edges and centres: the ties of the minor axis
    for (int i = 0; i < 20; ++i) {
        Case c("axis lines");
        c.prim = abi::PipePrim::kLines, c.count = 2, c.persp = false;
        std::vector<float> v = random_verts(2, false, 0.8f, 1, 1);
        const float k = float(rnd(64)) + (rnd(2) ? 0.5f : 0.0f), ndc = k / 32.0f - 1.0f;
        v[rnd(2) ? 1 : 0] = ndc, v[12 + (v[1] == ndc ? 1 : 0)] = ndc;
        run_case(c, v);
    }
}

void polygon_modes() {
    const abi::PipePrim prims[4] = {abi::PipePrim::kTriangles, abi::PipePrim::kTriangleStrip, abi::PipePrim::kQuads,
                                    abi::PipePrim::kPolygon};
    for (int i = 0; i < 60; ++i) {
        Case c("polygon modes");
        c.prim = prims[rnd(4)], c.count = 3 + rnd(9);
        const abi::PipePolyMode m = rnd(2) ? abi::PipePolyMode::kLine : abi::PipePolyMode::kPoint;
        c.rs.poly_front = c.rs.poly_back = m;
        c.rs.cull = static_cast<abi::PipeCull>(rnd(3));
        if (m == abi::PipePolyMode::kLine && rnd(2)) {
            c.rs.flags |= abi::kPipeRsLineStipple;
            c.rs.line_factor = 1, c.rs.line_pattern = static_cast<uint16_t>(g_rng());
        }
        c.rs.point_size = 3.0f;
        run_case(c, random_verts(c.count, true, 1.0f, 1, 1));
    }
}

void polygon_stipple() {
    const abi::PipePrim prims[4] = {abi::PipePrim::kTriangles, abi::PipePrim::kTriangleStrip, abi::PipePrim::kQuads,
                                    abi::PipePrim::kPolygon};
    const Fs kinds[3] = {Fs::kColor, Fs::kMixed, Fs::kFragCoord};
    for (int i = 0; i < 40; ++i) {
        Case c("polygon stipple");
        c.prim = prims[rnd(4)], c.count = 3 + rnd(9), c.fs = kinds[rnd(3)];
        c.rs.flags |= abi::kPipeRsPolyStipple | (rnd(2) ? abi::kPipeRsFragCoordLowerLeft : 0u);
        // a few patterns: the driver keeps one texture each
        for (uint32_t r = 0; r < 32; ++r) c.rs.poly_stipple[r] = 0x9e3779b9u * (r + 1 + rnd(3) * 7) ^ (r & 1 ? 0xf0f0f0f0u : 0u);
        c.rs.cull = static_cast<abi::PipeCull>(rnd(3));
        run_case(c, random_verts(c.count, true, 1.0f, 1, 1));
    }
}

// The stipple texture takes the lowest unit the program leaves free; none free or early fragment tests: declined
void stipple_units() {
    for (uint32_t u = 0; u < 2; ++u) {
        uint64_t off;
        uint8_t* cpu;
        if (!R::rt::sys_take(64 * 4, off, cpu)) return void(failed_check());
        g_texels[u] = reinterpret_cast<uint32_t*>(cpu);
        for (uint32_t k = 0; k < 64; ++k) g_texels[u][k] = static_cast<uint32_t>(g_rng()) | 0xff000000u;
    }
    for (int i = 0; i < 10; ++i) {
        Case c("stipple on a textured program");
        c.prim = abi::PipePrim::kTriangles, c.count = 3 * (1 + rnd(3)), c.fs = i % 2 ? Fs::kTexU1 : Fs::kTex2, c.bad_ok = 4;
        c.rs.flags |= abi::kPipeRsPolyStipple;
        for (uint32_t r = 0; r < 32; ++r) c.rs.poly_stipple[r] = 0x9e3779b9u * (r + 1) ^ (r & 1 ? 0x0ff00ff0u : 0u);
        run_case(c, random_verts(c.count, true, 1.0f, 1, 1));
    }
    Case full("stipple without a free unit");
    full.prim = abi::PipePrim::kTriangles, full.count = 3, full.fs = Fs::kAllUnits, full.decline = "polygon stipple fragment shader";
    full.rs.flags |= abi::kPipeRsPolyStipple;
    run_case(full, random_verts(3, true, 1.0f, 1, 1));
    // forced early tests are known by a discard under early_depth (without one they are the linker's own, made late)
    Case early("stipple with early fragment tests");
    Sh* ek = fs_shader(Fs::kColor, S::Interp::kSmooth, true);
    ek->m.emit(S::Op::kKill, {}, S::msrc(ek->m.imm_f(1.0f, 1.0f, 1.0f, 1.0f)));
    early.prim = abi::PipePrim::kTriangles, early.count = 3, early.fs_sh = ek, early.decline = "polygon stipple fragment shader";
    early.rs.flags |= abi::kPipeRsPolyStipple;
    run_case(early, random_verts(3, true, 1.0f, 1, 1));
}

void logic_front() {
    for (int i = 0; i < 48; ++i) {
        Case c("logic ops");
        c.prim = abi::PipePrim::kTriangles, c.count = 3 * (1 + rnd(4)), c.logic = 1 + i % 16;
        c.mask = rnd(3) ? 0xf : static_cast<uint8_t>(rnd(16));
        // a colour one step off after interpolation changes several low bits after xor and the like
        c.bad_ok = 1;
        run_case(c, random_verts(c.count, true, 1.0f, 1, 1));
    }
    const abi::PipePrim prims[3] = {abi::PipePrim::kTriangles, abi::PipePrim::kTriangleStrip, abi::PipePrim::kPolygon};
    for (int i = 0; i < 30; ++i) {
        Case c("front face");
        c.prim = prims[rnd(3)], c.count = 3 + rnd(9), c.fs = Fs::kFrontFace;
        if (rnd(3) == 0) c.rs.poly_front = c.rs.poly_back = rnd(2) ? abi::PipePolyMode::kLine : abi::PipePolyMode::kPoint;
        c.rs.point_size = 3.0f;
        run_case(c, random_verts(c.count, true, 1.0f, 1, 1));
    }
}

void mixed_inputs() {
    const S::Interp modes[3] = {S::Interp::kSmooth, S::Interp::kNoPerspective, S::Interp::kFlat};
    for (int i = 0; i < 40; ++i) {
        Case c("mixed interpolation");
        c.prim = abi::PipePrim::kTriangles, c.count = 3 * (1 + rnd(4)), c.fs = Fs::kMixed, c.gen = modes[rnd(3)];
        run_case(c, random_verts(c.count, true, 1.0f, 1, 1));
    }
    for (int i = 0; i < 10; ++i) {
        Case c("blended triangles");
        c.prim = abi::PipePrim::kTriangles, c.count = 3 * (1 + rnd(4)), c.blend = true;
        run_case(c, random_verts(c.count, true, 1.0f, 1, 1));
    }
    for (int i = 0; i < 20; ++i) {
        Case c("fragcoord lines");
        c.prim = abi::PipePrim::kLineStrip, c.count = 2 + rnd(6), c.fs = Fs::kFragCoord;
        run_case(c, random_verts(c.count, true, 1.0f, 1, 1));
    }
}

// Colours outside [0, 1]: fixed point targets clamp them before blending and storing, float targets keep them
std::vector<float> wide_colours(std::vector<float> v) {
    for (size_t i = 0; i < v.size(); i += 12)
        for (size_t k = 4; k < 8; ++k) v[i + k] = v[i + k] * 2.0f - 0.5f;
    return v;
}

const abi::PipeFmt kTargetFmts[] = {abi::PipeFmt::kR8G8B8A8Unorm, abi::PipeFmt::kB8G8R8A8Unorm, abi::PipeFmt::kB5G6R5Unorm,
                                    abi::PipeFmt::kB4G4R4A4Unorm, abi::PipeFmt::kB5G5R5A1Unorm, abi::PipeFmt::kR8Unorm,
                                    abi::PipeFmt::kR8G8Unorm, abi::PipeFmt::kR10G10B10A2Unorm, abi::PipeFmt::kR16Float,
                                    abi::PipeFmt::kR16G16Float, abi::PipeFmt::kR16G16B16A16Float, abi::PipeFmt::kR8G8B8A8Srgb,
                                    abi::PipeFmt::kB8G8R8A8Srgb, abi::PipeFmt::kR32Float};
const abi::PipeFmt kIntFmts[] = {
    abi::PipeFmt::kR8Uint, abi::PipeFmt::kR8Sint, abi::PipeFmt::kR8G8Uint, abi::PipeFmt::kR8G8Sint, abi::PipeFmt::kR8G8B8A8Uint,
    abi::PipeFmt::kR8G8B8A8Sint, abi::PipeFmt::kR16Uint, abi::PipeFmt::kR16Sint, abi::PipeFmt::kR16G16Uint, abi::PipeFmt::kR16G16Sint,
    abi::PipeFmt::kR16G16B16A16Uint, abi::PipeFmt::kR16G16B16A16Sint, abi::PipeFmt::kR32Uint, abi::PipeFmt::kR32Sint,
    abi::PipeFmt::kR32G32Uint, abi::PipeFmt::kR32G32Sint, abi::PipeFmt::kR32G32B32A32Uint, abi::PipeFmt::kR32G32B32A32Sint,
    abi::PipeFmt::kR10G10B10A2Uint};
// fixed point channels other than 8 bits: the logic op on the U8 output would not be exact
bool logic_declined(abi::PipeFmt f) {
    return f == abi::PipeFmt::kB5G6R5Unorm || f == abi::PipeFmt::kB4G4R4A4Unorm || f == abi::PipeFmt::kB5G5R5A1Unorm ||
           f == abi::PipeFmt::kR10G10B10A2Unorm;
}

// Output registers of a target: four F16 channels take two (Mesa pvr_formats.c:57 accumulation sizes)
uint32_t out_dwords(abi::PipeFmt f) {
    if (P::fmt_is_integer(f)) return fmt_bytes(f) > 4u ? fmt_bytes(f) / 4u : 1u;
    return f == abi::PipeFmt::kR16G16B16A16Float || f == abi::PipeFmt::kR10G10B10A2Unorm || f == abi::PipeFmt::kR8G8B8A8Srgb ||
                   f == abi::PipeFmt::kB8G8R8A8Srgb
               ? 2u
               : 1u;
}
// targets in four output registers, first fit, two register targets on even registers (Mesa pvr_arch_mrt.c:56-80)
bool outputs_fit(const abi::PipeFmt* f, uint32_t n) {
    uint32_t used = 0;
    for (uint32_t t = 0; t < n; ++t) {
        const uint32_t size = out_dwords(f[t]), mask = (1u << size) - 1u;
        uint32_t r = 0;
        while (r + size <= 4u && (used >> r & mask)) r += size;
        if (r + size > 4u) return false;
        used |= mask << r;
    }
    return true;
}

// Several colour targets of the same or mixed formats: blending and colour masks per target, logic ops on all, the
// load-op of every target; targets beyond the four output registers are declined
void color_targets() {
    for (int i = 0; i < 96; ++i) {
        Case c("colour targets");
        c.fs = Fs::kMrt, c.targets = 2 + rnd(3), c.count = 3 * (1 + rnd(4));
        c.fmt = rnd(2) ? abi::PipeFmt::kR8G8B8A8Unorm : abi::PipeFmt::kB8G8R8A8Unorm;
        bool no_logic = false;
        for (uint32_t t = 0; t < c.targets; ++t) {
            c.kinds[t] = i % 4 ? static_cast<uint8_t>(rnd(6)) : 0;
            c.masks[t] = i % 3 == 2 ? static_cast<uint8_t>(rnd(16)) : 0xf;
            c.fmts[t] = i < 48 ? c.fmt : kTargetFmts[rnd(sizeof(kTargetFmts) / sizeof(kTargetFmts[0]))];
            no_logic |= logic_declined(c.fmts[t]);
        }
        if (i % 8 == 7) c.logic = 1 + rnd(16);
        if (c.logic && no_logic)
            c.decline = "logic op on a target with channels other than 8 bits";
        else if (!outputs_fit(c.fmts, c.targets))
            c.decline = "colour targets beyond the output registers";
        // overlapping triangles blend in the output registers (U8 for narrow formats) where the software pipe
        // re-reads the stored target: one more rounding step at some pixels
        if (i >= 48) c.bad_ok = 4;
        const std::vector<float> v = random_verts(c.count, true, 1.0f, 1, 1);
        run_case(c, i >= 48 && i % 2 ? wide_colours(v) : v);
    }
    Case n("colour targets of a 16-bit format");
    n.fs = Fs::kMrt, n.targets = 2, n.count = 3, n.fmt = abi::PipeFmt::kB5G6R5Unorm;
    run_case(n, random_verts(3, true, 1.0f, 1, 1));
    Case h("colour targets of half floats");
    h.fs = Fs::kMrt, h.targets = 2, h.count = 6, h.fmt = abi::PipeFmt::kR16G16B16A16Float, h.kinds[0] = 1, h.kinds[1] = 2;
    run_case(h, random_verts(6, true, 1.0f, 1, 1));
    // a clamped target before one that keeps colours beyond [0, 1]
    const abi::PipeFmt pairs[][2] = {{abi::PipeFmt::kR8G8B8A8Srgb, abi::PipeFmt::kR16G16B16A16Float},
                                     {abi::PipeFmt::kR8G8B8A8Unorm, abi::PipeFmt::kR32Float},
                                     {abi::PipeFmt::kR10G10B10A2Unorm, abi::PipeFmt::kR16Float}};
    for (const auto& pr : pairs)
        for (uint8_t k = 0; k < 2; ++k) {
            Case w("colour targets of clamped and float formats");
            w.fs = Fs::kMrt, w.targets = 2, w.count = 6, w.fmt = pr[0], w.fmts[0] = pr[0], w.fmts[1] = pr[1];
            w.kinds[0] = k ? 2 : 0, w.kinds[1] = k ? 2 : 0;
            run_case(w, wide_colours(random_verts(w.count, true, 1.0f, 1, 1)));
        }
    Case o("colour targets beyond the output registers");
    o.fs = Fs::kMrt, o.targets = 3, o.count = 3, o.fmt = abi::PipeFmt::kR16G16B16A16Float;
    o.decline = "colour targets beyond the output registers";
    run_case(o, random_verts(3, true, 1.0f, 1, 1));
}

// Colour clear through the raster path against the software pipe's packed clear value, one format step
bool run_clear(abi::PipeFmt fmt, uint32_t pitch_pad = 0, const char* decline = nullptr, uint8_t mask = 0x10) {
    ++g_checks;
    const uint32_t bpp = fmt_bytes(fmt), pitch = (kW + pitch_pad) * bpp;
    std::vector<uint8_t> hw(kH * pitch, 0x5a);
    P::State st;
    st.ncolor = 1;
    st.color[0].fmt = fmt, st.color[0].width = kW, st.color[0].height = kH, st.color[0].pitch = pitch;
    st.color[0].mem = {reinterpret_cast<uintptr_t>(hw.data()), hw.size()};
    P::Clear cl;
    // mask 0x10: kPipeClearNoMasks, else the colour mask of the state
    cl.mask = abi::kPipeClearColor | (mask & 0x10 ? abi::kPipeClearNoMasks : 0u);
    st.blend[0].color_mask = mask & 0xf;
    // beyond [0, 1]: fixed point targets clamp, float targets keep the value
    for (float& v : cl.color) v = rndf(-0.5f, 1.5f);
    for (uint32_t& v : cl.color_bits) v = static_cast<uint32_t>(rnd(0x10000u)) << 16 | rnd(0x10000u);
    uint8_t ref[16]{};
    fb::FbDev dev{};
    g_jobs.clear();
    if (decline) {
        if (hook_clear(&dev, st, cl) == Result::kDeclined && dev.pipe_reason && !std::strcmp(dev.pipe_reason, decline)) return true;
        std::printf("FAIL target format clear: expected the decline \"%s\", got %s\n", decline, dev.pipe_reason ? dev.pipe_reason : "none");
        return failed_check(), false;
    }
    if (!gpu::sw::sw_pack_clear(fmt, cl, ref) || hook_clear(&dev, st, cl) != Result::kSubmitted ||
        !model_draw(hw.data(), uint32_t(hw.size()), "target format clear")) {
        std::printf("FAIL target format clear: %s\n", dev.pipe_reason ? dev.pipe_reason : "software pipe or model");
        return failed_check(), false;
    }
    // the channels the mask leaves out keep the old pixel
    gpu::sw::ChanLayout lay{};
    gpu::sw::chan_layout(fmt, lay);
    if (P::fmt_is_integer(fmt)) {
        uint8_t keep[16]{};
        for (uint32_t k = 0; k < 4 && !(mask & 0x10); ++k)
            for (uint32_t b = 0; !(mask >> k & 1) && b < lay.bits[k]; ++b) keep[(lay.off[k] + b) / 8] |= uint8_t(1u << ((lay.off[k] + b) % 8));
        for (uint32_t i = 0; i < kW * kH; ++i)
            for (uint32_t b = 0; b < bpp; ++b) {
                const uint8_t want = uint8_t((ref[b] & ~keep[b]) | (0x5a & keep[b]));
                if (hw[(i / kW) * pitch + (i % kW) * bpp + b] != want) {
                    std::printf("FAIL integer target clear (format %u): pixel %u,%u byte %u (software %02x, model %02x, mask %x)\n", unsigned(fmt), i % kW, i / kW, b, want, hw[(i / kW) * pitch + (i % kW) * bpp + b], mask);
                    return failed_check(), false;
                }
            }
        return true;
    }
    uint64_t want = 0;
    std::memcpy(&want, ref, bpp);
    for (uint32_t k = 0; k < 4 && !(mask & 0x10); ++k)
        if (!(mask >> k & 1) && lay.bits[k]) {
            const uint64_t m = ((uint64_t{1} << lay.bits[k]) - 1u) << lay.off[k];
            want = (want & ~m) | (0x5a5a5a5a5a5a5a5aull & m);
        }
    uint8_t wpx[16]{};
    std::memcpy(wpx, &want, bpp);
    // fixed point within one step (8 bits rounded twice for narrow channels, F16 then the target for 10-bit and sRGB),
    // half and single floats exact
    for (uint32_t i = 0; i < kW * kH; ++i) {
        const uint8_t* px = &hw[(i / kW) * pitch + (i % kW) * bpp];
        for (uint32_t k = 0; k < 4; ++k)
            if (chan_dev(fmt, lay, k, wpx, px, 1u, true) > 1.0f) {
                std::printf("FAIL target format clear (format %u): pixel %u,%u channel %u\n", unsigned(fmt), i % kW, i / kW, k);
                return failed_check(), false;
            }
    }
    return true;
}


// Colour formats the PBE packs: plain, blended (also with constant colours and colours outside [0, 1]) and masked
// triangles and logic ops through the model's load-op and PBE; logic ops on fixed point channels other than 8 bits are
// declined, on float and sRGB targets they have no effect (GL 4.6 section 17.3.9)
void formats() {
    for (const abi::PipeFmt f : kTargetFmts) {
        for (int i = 0; i < 20; ++i) {
            Case c("target formats");
            c.fmt = f, c.prim = abi::PipePrim::kTriangles, c.count = 3 * (1 + rnd(4));
            c.blend = i % 5 == 1 || i % 5 == 4, c.logic = i % 5 == 3 ? 1 + rnd(16) : 0;
            c.mask = i % 5 == 2 ? static_cast<uint8_t>(rnd(16)) : 0xf;
            if (c.logic && logic_declined(f)) c.decline = "logic op on a target with channels other than 8 bits";
            std::vector<float> v = random_verts(c.count, true, 1.0f, 1, 1);
            if (i % 5 == 4) {
                // constant colour or destination alpha factors and colours beyond [0, 1]
                c.blend = false, c.targets = 1, c.fs = Fs::kColor, v = wide_colours(v);
                c.kinds[0] = i % 10 == 4 ? 4 : 5;
                for (float& k : c.blend_color) k = rndf(-0.5f, 1.5f);
            } else if (i % 10 == 5) {
                v = wide_colours(v);
            }
            run_case(c, v);
        }
        Case p("target format lines");
        p.fmt = f, p.prim = abi::PipePrim::kLineStrip, p.count = 2 + rnd(6), p.fs = Fs::kFragCoord;
        run_case(p, random_verts(p.count, true, 1.0f, 1, 1));
        for (int i = 0; i < 2; ++i) run_clear(f);
        run_clear(f, 0, nullptr, static_cast<uint8_t>(rnd(16)));
    }
    // formats the PBE is not given and rows of an odd pixel count
    Case u("unsupported target format");
    u.fmt = abi::PipeFmt::kR16G16B16A16Unorm, u.count = 3, u.decline = "target layout or format";
    run_case(u, random_verts(u.count, true, 1.0f, 1, 1));
    Case o("odd target pitch");
    o.fmt = abi::PipeFmt::kB5G6R5Unorm, o.count = 3, o.pitch_pad = 1, o.decline = "target layout or format";
    run_case(o, random_verts(o.count, true, 1.0f, 1, 1));
    run_clear(abi::PipeFmt::kR16G16B16A16Unorm, 0, "clear target layout or format");
    run_clear(abi::PipeFmt::kB5G6R5Unorm, 1, "clear target layout or format");
}

// Integer targets: the fields packed by the program, exact against the software pipe (flat inputs: no interpolation
// differences); blending is ignored (GL 4.6 section 17.3.6), logic ops work on the packed words, colour masks keep fields;
// with a float target before them and beyond the output registers; clears with the colour words
void int_targets() {
    constexpr uint32_t n = sizeof(kIntFmts) / sizeof(kIntFmts[0]);
    for (const abi::PipeFmt f : kIntFmts) {
        for (int i = 0; i < 8; ++i) {
            Case c("integer target formats");
            c.fmt = f, c.fs = Fs::kInt, c.gen = S::Interp::kFlat, c.count = 3 * (1 + rnd(4));
            c.blend = i % 4 == 1, c.logic = i % 4 == 3 ? 1 + rnd(16) : 0;
            c.mask = i % 4 == 2 || i == 7 ? static_cast<uint8_t>(rnd(16)) : 0xf;
            run_case(c, random_verts(c.count, true, 1.0f, 1, 1));
        }
        Case p("integer target lines");
        p.fmt = f, p.prim = abi::PipePrim::kLineStrip, p.count = 2 + rnd(6), p.fs = Fs::kInt, p.gen = S::Interp::kFlat;
        run_case(p, random_verts(p.count, true, 1.0f, 1, 1));
        for (int i = 0; i < 2; ++i) run_clear(f);
        run_clear(f, 0, nullptr, static_cast<uint8_t>(rnd(16)));
    }
    for (int i = 0; i < 24; ++i) {
        Case m("integer and float targets");
        m.fs = Fs::kInt, m.gen = S::Interp::kFlat, m.targets = 2 + rnd(3), m.count = 3 * (1 + rnd(4));
        m.fmt = m.fmts[0] = rnd(2) ? abi::PipeFmt::kR8G8B8A8Unorm : abi::PipeFmt::kR16G16B16A16Float;
        for (uint32_t t = 1; t < m.targets; ++t) m.fmts[t] = kIntFmts[rnd(n)], m.masks[t] = i % 3 ? 0xf : static_cast<uint8_t>(rnd(16));
        m.kinds[0] = i % 2 ? 1 : 0;
        if (i % 6 == 5) m.logic = 1 + rnd(16);
        if (m.logic && m.fmt == abi::PipeFmt::kR16G16B16A16Float) m.logic = 0;
        if (!outputs_fit(m.fmts, m.targets)) m.decline = "colour targets beyond the output registers";
        run_case(m, random_verts(m.count, true, 1.0f, 1, 1));
    }
}

// Dual-source blending: the second colour (generic 0, beyond [0, 1]) in the factors of target 0 in every format; with
// two targets declined
void dual_source() {
    for (const abi::PipeFmt f : kTargetFmts)
        for (uint8_t k = 6; k < 8; ++k) {
            Case c("dual-source blending");
            c.fmt = f, c.fs = Fs::kDual, c.count = 3 * (1 + rnd(4)), c.kinds[0] = k;
            std::vector<float> v = random_verts(c.count, true, 1.0f, 1, 1);
            for (size_t i = 0; i < v.size(); i += 12)
                for (size_t j = 8; j < 12; ++j) v[i + j] = v[i + j] * 2.0f - 0.5f;
            run_case(c, k == 6 ? wide_colours(v) : v);
        }
    Case n("dual-source blending into two targets");
    n.fs = Fs::kMrt, n.targets = 2, n.count = 3, n.kinds[0] = 6, n.decline = "blending or colour mask";
    run_case(n, random_verts(3, true, 1.0f, 1, 1));
    // outputs declared from the last target down
    for (int i = 0; i < 8; ++i) {
        Case r("colour targets declared in reverse");
        r.fs = Fs::kMrtRev, r.targets = 2 + rnd(3), r.count = 3 * (1 + rnd(4));
        for (uint32_t t = 0; t < r.targets; ++t) r.kinds[t] = static_cast<uint8_t>(rnd(6));
        run_case(r, random_verts(r.count, true, 1.0f, 1, 1));
    }
}

// The compiled program cache: one shader through draws that differ in a single key field each (colour mask, blending,
// logic op, its operation, the target's output format), every draw against the software pipe
void program_cache() {
    Sh* fs = fs_shader(Fs::kColor);
    struct Step { abi::PipeFmt fmt; uint8_t mask; bool blend; uint32_t logic; };
    const Step steps[] = {
        {abi::PipeFmt::kR8G8B8A8Unorm, 0xf, false, 0}, {abi::PipeFmt::kR8G8B8A8Unorm, 0x5, false, 0},
        {abi::PipeFmt::kR8G8B8A8Unorm, 0x5, true, 0},  {abi::PipeFmt::kR8G8B8A8Unorm, 0xf, true, 0},
        {abi::PipeFmt::kR8G8B8A8Unorm, 0xf, false, 7}, {abi::PipeFmt::kR8G8B8A8Unorm, 0xf, false, 4},
        {abi::PipeFmt::kR8G8B8A8Unorm, 0xf, false, 0}, {abi::PipeFmt::kR16G16B16A16Float, 0xf, false, 0},
        {abi::PipeFmt::kR32Float, 0xf, false, 0},      {abi::PipeFmt::kR16G16B16A16Float, 0xf, true, 0},
        {abi::PipeFmt::kR8G8B8A8Srgb, 0xf, true, 0},   {abi::PipeFmt::kR8G8B8A8Unorm, 0xf, true, 0},
    };
    for (const Step& st : steps) {
        Case c("program cache");
        c.fmt = st.fmt, c.mask = st.mask, c.blend = st.blend, c.logic = st.logic, c.fs = Fs::kColor, c.fs_sh = fs;
        c.count = 6;
        run_case(c, wide_colours(random_verts(c.count, true, 1.0f, 1, 1)));
    }
}

// Clear programs by colour mask and output: each lookup, also after replacements, equals a fresh compile
void clear_cache() {
    using O = R::usc::OutFmt;
    const R::usc::FragOut outs[] = {{O::kU8, 4u, 0u}, {O::kF16, 4u, 0u}, {O::kF16, 1u, 0u}, {O::kF32, 1u, 0u},
                                    {O::kF16, 4u, 0u, true, true}, {O::kInt, 4u, 0u, false, false, 8u},
                                    {O::kInt, 2u, 0u, false, false, 32u}};
    for (uint32_t round = 0; round < 2; ++round)
        for (uint32_t i = 0; i < 40; ++i) {
            ++g_checks;
            const uint8_t mask = static_cast<uint8_t>(i % 3 == 0 ? 0u : (i * 7u) & 0xfu);
            const R::usc::FragOut& fo = outs[i % 7];
            const uint32_t bits[4] = {i % 4u, 7u, 0u, i % 3u};
            const R::usc::FragProgram* p = clear_program(mask, fo, bits);
            R::usc::FragProgram want{};
            if (!p || !build_clear_program(mask, fo, bits, want) || p->bytes() != want.bytes() ||
                std::memcmp(p->code.data(), want.code.data(), want.bytes())) {
                std::printf("FAIL clear program cache: mask %x output %u\n", mask, unsigned(fo.fmt));
                failed_check();
            }
        }
}

// Blits draw with the copy program's U8 output: other targets are declined, U8 ones run on the model (source in the
// arena the model's sampler reads)
void blit_targets() {
    uint64_t off = 0;
    uint8_t* src = nullptr;
    if (!R::rt::sys_take(kW * kH * 4u, off, src)) return void(std::printf("FAIL blit source\n")), void(failed_check());
    for (uint32_t i = 0; i < kW * kH * 4u; ++i) src[i] = static_cast<uint8_t>(i * 13u);
    P::Surface sf;
    sf.fmt = abi::PipeFmt::kR8G8B8A8Unorm, sf.width = kW, sf.height = kH, sf.pitch = kW * 4u;
    sf.mem = {reinterpret_cast<uintptr_t>(src), kW * kH * 4u};
    for (const abi::PipeFmt f : kTargetFmts) {
        ++g_checks;
        const P::FmtInfo& fi = P::fmt_info(f);
        const bool want = fi.kind == P::kUnorm && !fi.srgb && f != abi::PipeFmt::kR10G10B10A2Unorm;
        std::vector<uint8_t> dst(kH * kW * fmt_bytes(f));
        P::Surface d;
        d.fmt = f, d.width = kW, d.height = kH, d.pitch = kW * fmt_bytes(f);
        d.mem = {reinterpret_cast<uintptr_t>(dst.data()), dst.size()};
        g_jobs.clear();
        const P::Rect r{0, 0, kW, kH};
        const bool ok = hook_blit(nullptr, d, r, sf, r, abi::PipeFilter::kNearest, false, false);
        if (ok != want || (ok && !model_draw(dst.data(), uint32_t(dst.size()), "blit"))) {
            std::printf("FAIL blit into format %u: %s\n", unsigned(f), ok ? "drawn" : "declined");
            failed_check();
        }
    }
}

// User clip distances: some of the eight enabled, clipped by the frontend
void clip_distances() {
    for (int i = 0; i < 12; ++i) {
        Case c("clip distances");
        c.clip = true, c.count = 3 * (1 + rnd(6)), c.rs.clip_mask = i ? 1u + rnd(255) : 0xffu;
        run_case(c, random_verts(c.count, true, 1.0f, 1, 1));
    }
}

// Capabilities: every colour format with the Render cap draws (rt_fmt_of), the target formats render, blend and filter,
// sRGB rendering, BPTC and ETC2 advertised
void caps_consistent() {
    for (uint32_t i = 1; i < static_cast<uint32_t>(abi::PipeFmt::kCount); ++i) {
        const abi::PipeFmt f = static_cast<abi::PipeFmt>(i);
        if (P::fmt_info(f).kind == P::kDepth) continue;
        ++g_checks;
        R::RtFmt r{};
        if (((hook_fmt_caps(nullptr, f) & abi::kFmtCapRender) != 0) != rt_fmt_of(f, r))
            std::printf("FAIL render cap of format %u\n", i), failed_check();
    }
    constexpr uint32_t kAll = abi::kFmtCapRender | abi::kFmtCapBlend | abi::kFmtCapFilter | abi::kFmtCapTexture;
    for (const abi::PipeFmt f : kTargetFmts)
        if (++g_checks, (hook_fmt_caps(nullptr, f) & kAll) != kAll) std::printf("FAIL caps of target format %u\n", unsigned(f)), failed_check();
    // integer targets render and sample, neither blended nor filtered
    for (const abi::PipeFmt f : kIntFmts)
        if (++g_checks, (hook_fmt_caps(nullptr, f) & kAll) != (abi::kFmtCapRender | abi::kFmtCapTexture))
            std::printf("FAIL caps of integer target format %u\n", unsigned(f)), failed_check();
    abi::PipeCaps caps{};
    hook_caps(nullptr, caps);
    constexpr uint32_t kF2 = abi::kPipeFeat2SrgbRender | abi::kPipeFeat2TexBptc | abi::kPipeFeat2TexEtc2;
    if (++g_checks, (caps.features2 & kF2) != kF2) std::printf("FAIL features2 %x\n", caps.features2), failed_check();
    // eight user clip distances, set explicitly (0 would mean the default of 8)
    if (++g_checks, caps.max_clip_distances != 8u) std::printf("FAIL max_clip_distances %u\n", caps.max_clip_distances), failed_check();
}

// Target words of every draw: the target count clamped to 1..4, the captured load-op for one U8 target
void target_words() {
    ++g_checks;
    R::raster::Target t{};
    t.fmt = R::RtFmt::kRgba8;
    bool ok = true;
    for (uint32_t n : {0u, 5u, 1000u}) t.num_targets = n, ok = ok && R::raster::target_count(t) == 1u;
    for (uint32_t n = 1; n <= 4; ++n) t.num_targets = n, ok = ok && R::raster::target_count(t) == n;
    t.num_targets = 1;
    ok = ok && !R::raster::generated_loadop(t);
    t.fmt = R::RtFmt::kB5G6R5, ok = ok && !R::raster::generated_loadop(t);
    t.fmt = R::RtFmt::kSrgba8, ok = ok && R::raster::generated_loadop(t);
    t.fmt = R::RtFmt::kRgba8, t.num_targets = 2, ok = ok && R::raster::generated_loadop(t);
    if (!ok) std::printf("FAIL target count or load-op choice\n"), failed_check();
}

} // namespace

int main(int argc, char** argv) {
    bool targets_first = false; // -t: the target format and colour target cases first (mutation runs)
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "-v")) g_verbose = true;
        if (!std::strcmp(argv[i], "-t")) targets_first = true;
    }
    if (targets_first) formats(), color_targets(), int_targets();
    points();
    lines();
    polygon_modes();
    polygon_stipple();
    logic_front();
    mixed_inputs();
    if (!targets_first) formats();
    stipple_units();
    if (!targets_first) color_targets();
    dual_source();
    if (!targets_first) int_targets();
    program_cache();
    clear_cache();
    blit_targets();
    target_words();
    caps_consistent();
    clip_distances();
    if (std::memcmp(R::raster::kBackgroundSampler, R::cap::kCapUsc + 0x540, sizeof R::raster::kBackgroundSampler))
        std::printf("FAIL load-op sampler words against the capture\n"), failed_check();
    for (Sh* s : g_shaders) gpu::sw::sw_shader_destroy(s->h), delete s;
    std::printf("prim_test: %d cases, %d failed, %llu quads, %llu pixels on the model\n", g_checks, g_fail,
                static_cast<unsigned long long>(g_quads), static_cast<unsigned long long>(g_pixels));
    return g_fail ? 1 : 0;
}
