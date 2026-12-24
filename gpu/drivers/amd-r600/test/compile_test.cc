// Shader-level host test of the R600/R700 compiler: IR modules compiled for both chips run on the sq.h model with
// random inputs, constants and textures and are compared against the IR reference interpreter
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "sq.h"

#include "core/shader/glsl.h"
#include "core/shader/interp.h"
#include "drivers/amd-r600/compile.h"

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

namespace {

namespace S = gpu::shader;
namespace I = gpu::shader::interp;
namespace E = emu::r600;
using fb::r600::isa::Chip;
using S::Op;
using S::Sem;
using S::TexTarget;

int checks = 0, failed = 0, declined_ok = 0;
std::set<Op> covered;
std::string ctx;

bool check(bool ok, const std::string& what) {
    ++checks;
    if (!ok && ++failed < 400) printf("FAIL %s: %s\n", ctx.c_str(), what.c_str());
    return ok;
}

uint32_t fu(float f) { return std::bit_cast<uint32_t>(f); }
float uf(uint32_t u) { return std::bit_cast<float>(u); }

// ---------------------------------------------------------------- comparison
enum class Cmp { kBits, kFloat, kUlp, kAbs, kRel, kNone };
struct Tol {
    Cmp kind = Cmp::kFloat;
    double v = 0;
};

bool denorm_or_zero(float f) { return f == 0.0f || std::fpclassify(f) == FP_SUBNORMAL; }

bool same(uint32_t ref, uint32_t got, const Tol& t) {
    if (t.kind == Cmp::kNone) return true;
    if (t.kind == Cmp::kBits) return ref == got;
    const float r = uf(ref), g = uf(got);
    if (std::isnan(r) || std::isnan(g)) return std::isnan(r) && std::isnan(g);
    if (denorm_or_zero(r) && denorm_or_zero(g)) return true;
    if (std::isinf(r) || std::isinf(g)) return r == g;
    switch (t.kind) {
    case Cmp::kFloat: return r == g || (denorm_or_zero(r) && g == 0.0f);
    case Cmp::kUlp: {
        if (denorm_or_zero(r)) return std::fabs(g) < 1e-37;
        const int64_t a = std::bit_cast<int32_t>(r), b = std::bit_cast<int32_t>(g);
        if ((a < 0) != (b < 0)) return false;
        return std::llabs(a - b) <= int64_t(t.v);
    }
    case Cmp::kAbs: return std::fabs(double(r) - g) <= t.v;
    case Cmp::kRel: return std::fabs(double(r) - g) <= t.v * std::max(1.0, std::fabs(double(r)));
    default: return false;
    }
}

// ---------------------------------------------------------------- input generators
enum class Gen {
    kFloat,    // [-4, 4]
    kPos,      // [0.25, 4]
    kWide,     // signs, magnitudes 2^-20..2^20, zeros
    kInt,      // edge values and random words
    kSmallInt, // 0..7
    kF2I,      // F2I/F2U edge cases: huge, infinities, boundaries, NaN
    kAffine,   // exact quad-affine floats (derivatives)
    kBool,     // 0 or ~0
    kTrig,     // [-40, 40]
    kUnit,     // [0, 1]
    kIndex,    // -3..9: relative indices in and out of range
    kTexCoord, // quad texture coordinates with a chosen LOD
};

struct Rng {
    std::mt19937 r;
    explicit Rng(uint32_t seed) : r(seed) {}
    double uni(double a, double b) { return std::uniform_real_distribution<double>(a, b)(r); }
    uint32_t u32() { return r(); }
    int32_t irange(int32_t a, int32_t b) { return std::uniform_int_distribution<int32_t>(a, b)(r); }
};

uint32_t gen_word(Gen g, Rng& r) {
    static const uint32_t kInts[] = {0, 1, 0xffffffff, 2, 0xfffffffe, 0x80000000, 0x7fffffff, 0x80000001, 31, 32,
                                     33, 63, 64, 3, 7, 0xfffffff9, 100, 0xffffff9c, 12345, 65536};
    static const float kF2iVals[] = {0.0f, -0.0f, 0.5f, -0.5f, 1.5f, -1.5f, 2147483520.0f, 2147483648.0f,
                                     -2147483648.0f, -2147483904.0f, 4294967040.0f, 4294967296.0f, 1e20f, -1e20f,
                                     INFINITY, -INFINITY, 3e9f, -3e9f, 123456.7f, -7.99f};
    switch (g) {
    case Gen::kFloat: return fu(float(r.uni(-4, 4)));
    case Gen::kPos: return fu(float(r.uni(0.25, 4)));
    case Gen::kWide: {
        const uint32_t k = r.u32() % 16;
        if (k == 0) return 0;
        if (k == 1) return 0x80000000;
        const float m = float(r.uni(1, 2) * std::ldexp(1.0, r.irange(-20, 20)));
        return fu(k & 1 ? -m : m);
    }
    case Gen::kInt: return r.u32() % 3 ? kInts[r.u32() % (sizeof(kInts) / 4)] : r.u32();
    case Gen::kSmallInt: return r.u32() % 8;
    case Gen::kF2I: {
        const uint32_t k = r.u32() % 24;
        if (k < 20) return fu(kF2iVals[k]);
        return fu(float(r.uni(-5e9, 5e9)));
    }
    case Gen::kBool: return r.u32() & 1 ? 0xffffffff : 0;
    case Gen::kTrig: return fu(float(r.uni(-40, 40)));
    case Gen::kUnit: return fu(float(r.uni(0, 1)));
    case Gen::kIndex: return uint32_t(r.irange(-3, 9));
    default: return fu(float(r.uni(-4, 4)));
    }
}

// ---------------------------------------------------------------- textures
// RGBA32F, linear general, nearest filtering, clamped to the edge, mipmapped with nearest levels
struct HostTex {
    TexTarget target = TexTarget::k2D;
    uint32_t dim = 1, w = 16, h = 16, d = 1, levels = 1; // d: depth, layers
    uint64_t base = 0, mip = 0;
    std::vector<std::vector<float>> data;
    uint32_t lw(uint32_t l) const { return std::max(1u, w >> l); }
    uint32_t lh(uint32_t l) const { return std::max(1u, h >> l); }
    uint32_t slices(uint32_t l) const {
        if (dim == 2) return std::max(1u, d >> l);
        if (dim == 3) return 6;
        return dim == 4 || dim == 5 ? d : 1;
    }
    const float* texel(uint32_t l, uint32_t x, uint32_t y, uint32_t z) const {
        return &data[l][((size_t(z) * lh(l) + y) * lw(l) + x) * 4];
    }
};

constexpr uint32_t kUnits = 8;
std::vector<uint8_t> mem(8u << 20);
HostTex texs[kUnits];

void setup_textures() {
    struct D {
        TexTarget t;
        uint32_t dim, w, h, d, levels;
    } const ds[kUnits] = {
        {TexTarget::k2D, 1, 16, 16, 1, 5},     {TexTarget::k3D, 2, 8, 8, 8, 4},
        {TexTarget::kCube, 3, 8, 8, 1, 4},     {TexTarget::k1D, 0, 16, 1, 1, 5},
        {TexTarget::k2DArray, 5, 8, 8, 4, 4},  {TexTarget::k1DArray, 4, 16, 1, 3, 5},
        {TexTarget::kRect, 1, 16, 10, 1, 1},   {TexTarget::kShadow2D, 1, 16, 16, 1, 5},
    };
    Rng r(4242);
    uint64_t at = 1u << 20;
    for (uint32_t u = 0; u < kUnits; ++u) {
        HostTex& t = texs[u];
        t.target = ds[u].t, t.dim = ds[u].dim, t.w = ds[u].w, t.h = ds[u].h, t.d = ds[u].d, t.levels = ds[u].levels;
        t.data.resize(t.levels);
        for (uint32_t l = 0; l < t.levels; ++l) {
            const size_t n = size_t(t.lw(l)) * t.lh(l) * t.slices(l) * 4;
            t.data[l].resize(n);
            for (float& f : t.data[l]) f = float(r.uni(0, 1));
            if (l < 2) at = (at + 255) & ~uint64_t(255); // levels 2 and up follow level 1 packed
            if (l == 0) t.base = at;
            if (l == 1) t.mip = at;
            std::memcpy(&mem[at], t.data[l].data(), n * 4);
            at += n * 4;
        }
        if (t.levels == 1) t.mip = t.base;
    }
}

void tex_words(uint32_t* r, const HostTex& t) {
    const uint32_t layers = t.dim == 4 || t.dim == 5 ? t.d : 1;
    r[0] = t.dim | 0u << 3 | 0u << 7 | (t.w / 8 - 1) << 8 | (t.w - 1) << 19;
    r[1] = (t.h - 1) | ((t.dim == 2 || t.dim == 4 || t.dim == 5 ? t.d : 1) - 1) << 13 | 35u << 26;
    r[2] = uint32_t(t.base >> 8);
    r[3] = uint32_t(t.mip >> 8);
    r[4] = 0x688u << 16; // xyzw, base level 0
    r[5] = (t.levels - 1) | 0u << 4 | (layers - 1) << 17;
    r[6] = 2u << 30;
}

void sampler_words(uint32_t* r, bool shadow) {
    r[0] = 2u | 2u << 3 | 2u << 6 | 0u << 9 | 0u << 12 | 1u << 17 | (shadow ? 3u << 26 : 0u); // clamp, point, mip point
    r[1] = 0u | (15u * 64) << 10;
    r[2] = 0;
}

double floor_lod_level(double lod, uint32_t levels) {
    if (lod <= 0) return 0;
    return std::min(double(levels - 1), std::floor(lod + 0.5));
}

// GL cube face selection: face, sc, tc, major axis
void cube_face(double x, double y, double z, uint32_t& face, double& s, double& t) {
    const double ax = std::fabs(x), ay = std::fabs(y), az = std::fabs(z);
    double sc, tc, ma;
    if (ax >= ay && ax >= az) face = x > 0 ? 0 : 1, sc = x > 0 ? -z : z, tc = -y, ma = ax;
    else if (ay >= az) face = y > 0 ? 2 : 3, sc = x, tc = y > 0 ? z : -z, ma = ay;
    else face = z > 0 ? 4 : 5, sc = z > 0 ? x : -x, tc = -y, ma = az;
    s = 0.5 * (sc / ma + 1), t = 0.5 * (tc / ma + 1);
}

void ref_tex(void*, const I::TexReq& q) {
    const HostTex& t = texs[q.unit % kUnits];
    const TexTarget tt = q.target;
    const bool sh = tt == TexTarget::kShadow2D || tt == TexTarget::kShadow1D || tt == TexTarget::kShadow2DArray ||
                    tt == TexTarget::kShadowRect || tt == TexTarget::kShadow1DArray || tt == TexTarget::kShadowCube;
    const bool arr = tt == TexTarget::k1DArray || tt == TexTarget::k2DArray || tt == TexTarget::kShadow2DArray ||
                     tt == TexTarget::kShadow1DArray;
    const bool cb = tt == TexTarget::kCube || tt == TexTarget::kShadowCube;
    const bool rc = tt == TexTarget::kRect || tt == TexTarget::kShadowRect;
    const uint32_t n = tt == TexTarget::k1D || tt == TexTarget::k1DArray || tt == TexTarget::kShadow1D ||
                               tt == TexTarget::kShadow1DArray ? 1 : tt == TexTarget::k3D || cb ? 3 : 2;
    const uint32_t dims = cb ? 2 : n;
    auto f = [&](uint32_t s, uint32_t c, uint32_t l) { return uf(q.src[s]->v[c][l]); };
    auto i32 = [&](uint32_t s, uint32_t c, uint32_t l) { return int32_t(q.src[s]->v[c][l]); };
    double co[4][4];
    for (uint32_t l = 0; l < 4; ++l)
        for (uint32_t c = 0; c < 4; ++c) {
            co[l][c] = f(0, c, l);
        }
    if (q.op == Op::kTxp)
        for (uint32_t l = 0; l < 4; ++l)
            for (uint32_t c = 0; c < 3; ++c) co[l][c] = double(f(0, c, l) * (1.0f / f(0, 3, l)));
    for (uint32_t l = 0; l < 4; ++l) {
        float out[4] = {};
        if (q.op == Op::kTxs) {
            const uint32_t lod = uint32_t(i32(0, 0, l));
            uint32_t v[4] = {t.lw(lod), t.lh(lod), t.dim == 2 ? std::max(1u, t.d >> lod) : t.d, t.levels};
            if (t.dim == 4) v[1] = t.d;
            for (uint32_t c = 0; c < 4; ++c) q.dst->v[c][l] = v[c];
            continue;
        }
        if (q.op == Op::kTxf) {
            const uint32_t lod = uint32_t(i32(1, 0, l));
            int32_t x = i32(0, 0, l) + (q.offset ? q.offset[0] : 0);
            int32_t y = n > 1 ? i32(0, 1, l) + (q.offset ? q.offset[1] : 0) : 0;
            int32_t z = n > 2 ? i32(0, 2, l) + (q.offset ? q.offset[2] : 0) : 0;
            if (arr) z = i32(0, n, l);
            const float* p = t.texel(lod, uint32_t(x), uint32_t(y), uint32_t(z));
            for (uint32_t c = 0; c < 4; ++c) q.dst->v[c][l] = fu(p[c]);
            continue;
        }
        double c[4] = {co[l][0], co[l][1], co[l][2], co[l][3]};
        uint32_t face = 0;
        if (cb) {
            double s, tt2;
            cube_face(c[0], c[1], c[2], face, s, tt2);
            c[0] = s, c[1] = tt2;
        }
        const double sz[3] = {double(t.lw(0)), double(t.lh(0)), double(t.dim == 2 ? t.d : 1)};
        auto rho = [&](const double dx[3], const double dy[3]) {
            double a = 0, b = 0;
            for (uint32_t k = 0; k < dims; ++k) a += dx[k] * dx[k], b += dy[k] * dy[k];
            const double r = std::sqrt(std::max(a, b));
            return r > 0 ? std::log2(r) : -1000.0;
        };
        double lod = 0;
        if (q.op == Op::kTxl) {
            lod = f(1, 0, l);
        } else if (q.op == Op::kTxd) {
            double dx[3], dy[3];
            for (uint32_t k = 0; k < 3; ++k)
                dx[k] = f(1, k, l) * (rc ? 1.0 : sz[k]), dy[k] = f(2, k, l) * (rc ? 1.0 : sz[k]);
            lod = rho(dx, dy);
        } else if (q.quad && !cb) {
            double dx[3], dy[3];
            for (uint32_t k = 0; k < 3; ++k)
                dx[k] = (co[1][k] - co[0][k]) * (rc ? 1.0 : sz[k]), dy[k] = (co[2][k] - co[0][k]) * (rc ? 1.0 : sz[k]);
            lod = rho(dx, dy);
        } else if (q.quad && cb) {
            lod = -1000; // the cube tests keep the direction constant in a quad
        }
        if (q.op == Op::kTxb) lod += f(1, 0, l);
        lod = std::clamp(lod, 0.0, 15.0);
        const uint32_t lv = uint32_t(floor_lod_level(lod, t.levels));
        int32_t idx[3] = {0, 0, 0};
        for (uint32_t k = 0; k < dims; ++k) {
            const double size = k == 0 ? t.lw(lv) : k == 1 ? t.lh(lv) : std::max(1u, t.d >> lv);
            const double u = rc ? c[k] : c[k] * size;
            idx[k] = int32_t(std::floor(u)) + (q.offset ? q.offset[k] : 0);
            idx[k] = std::clamp(idx[k], 0, int32_t(size) - 1);
        }
        uint32_t z = uint32_t(idx[2]);
        if (cb) z = face;
        if (arr) z = uint32_t(std::clamp(std::nearbyint(c[n]), 0.0, double(t.d - 1)));
        const float* p = t.texel(lv, uint32_t(idx[0]), uint32_t(idx[1]), z);
        if (sh) {
            const double ref = c[n + (arr ? 1 : 0)];
            const float res = ref <= p[0] ? 1.0f : 0.0f;
            for (float& o : out) o = res;
        } else {
            for (uint32_t k = 0; k < 4; ++k) out[k] = p[k];
        }
        for (uint32_t k = 0; k < 4; ++k) q.dst->v[k][l] = fu(out[k]);
    }
}

// ---------------------------------------------------------------- one module on both sides
constexpr uint32_t kLanes = 16;

struct Run {
    std::vector<Gen> gen;            // per input, default kFloat
    Tol tol;                         // all compared components
    std::vector<Tol> out_tol;        // per output, overrides tol
    std::vector<uint8_t> out_mask;   // per output, components compared (default: all written)
    std::vector<uint32_t> divisor;   // VS: per attribute location
    uint32_t rounds = 6;
    bool two_side = false;
    uint32_t color_targets = 1;
    bool expect_decline = false;
    bool sin_normalized = false;
    uint32_t tex_lod = 0;            // kTexCoord: largest LOD chosen
    std::function<void(Rng&, uint32_t lane, uint32_t input, uint32_t v[4])> custom;
    std::function<bool(uint32_t lane, const uint32_t* in)> skip;
};

struct Exported {
    uint32_t v[4];
    uint32_t mask;
};

void run_module(const std::string& name, const S::Module& m, const Run& o, Chip chip, uint32_t seed) {
    ctx = name + (chip == Chip::kR700 ? " [R700]" : " [R600]") + (m.stage == S::Stage::kVertex ? " VS" : " FS");
    const bool fs = m.stage == S::Stage::kFragment;
    const char* verr = nullptr;
    if (!check(S::validate(m, &verr), std::string("module does not validate: ") + (verr ? verr : ""))) return;
    fb::r600::VsAttr attrs[16];
    for (uint32_t a = 0; a < 16; ++a) {
        attrs[a].used = true, attrs[a].resource = uint8_t(a), attrs[a].format = 34, attrs[a].num_format = 1;
        attrs[a].mega = 16;
        attrs[a].divisor = a < o.divisor.size() ? o.divisor[a] : 0;
    }
    fb::r600::CompileOptions co;
    co.chip = chip, co.attrs = attrs, co.nattrs = 16, co.tex_resource_base = fs ? 0 : 16, co.sampler_base = 0;
    co.cbuf_resource_base = fs ? 16 : 32;
    co.color_targets = o.color_targets, co.two_side = o.two_side, co.sin_normalized = o.sin_normalized;
    fb::r600::isa::Program prog(chip);
    fb::r600::ShaderInfo info;
    const char* err = fb::r600::compile(m, co, prog, info);
    if (o.expect_decline) {
        if (check(err != nullptr, "expected the compiler to decline")) ++declined_ok;
        return;
    }
    if (!check(err == nullptr, std::string("compile: ") + (err ? err : ""))) return;

    I::Program* ip = I::create(m);
    if (!check(ip != nullptr, "interp create")) return;
    I::Machine mach;
    mach.bind(ip);
    mach.set_tex(ref_tex, nullptr);
    Rng rng(seed);
    const uint32_t nin = uint32_t(m.inputs.size()), nout = uint32_t(m.outputs.size());
    bool all_ok = true;
    for (uint32_t round = 0; round < o.rounds; ++round) {
        // Constants: kcache bank n at 4 MiB + 64 KiB n
        constexpr uint64_t kCbufAt = 4u << 20;
        uint64_t cbuf[16] = {};
        uint32_t cbuf_lines[16] = {};
        for (const fb::r600::ConstPlace& cp : info.consts) {
            std::vector<uint32_t> words(size_t(cp.vec4s) * 4);
            for (uint32_t& w : words) w = fu(float(rng.uni(-4, 4)));
            if (cp.binding == 1) // integer buffer for relative-index tests
                for (uint32_t& w : words) w = gen_word(Gen::kSmallInt, rng);
            mach.set_cbuf(cp.binding, reinterpret_cast<const uint8_t*>(words.data()), words.size() * 4);
            cbuf[cp.bank] = kCbufAt + uint64_t{cp.bank} * 0x10000, cbuf_lines[cp.bank] = (cp.vec4s + 15) / 16;
            std::memset(&mem[cbuf[cp.bank]], 0, size_t{cbuf_lines[cp.bank]} * 256);
            std::memcpy(&mem[cbuf[cp.bank]], words.data(), words.size() * 4);
        }
        // Inputs: in[lane][input][c]
        std::vector<uint32_t> in(size_t(kLanes) * nin * 4);
        auto at = [&](uint32_t l, uint32_t i) { return &in[(size_t(l) * nin + i) * 4]; };
        std::vector<uint32_t> instance(kLanes);
        for (uint32_t l = 0; l < kLanes; ++l) instance[l] = uint32_t(rng.irange(0, 20));
        for (uint32_t i = 0; i < nin; ++i) {
            const S::Io& io = m.inputs[i];
            const Gen g = i < o.gen.size() ? o.gen[i] : Gen::kFloat;
            for (uint32_t q = 0; q < kLanes / 4; ++q) {
                double base[4], dx[4], dy[4];
                for (uint32_t c = 0; c < 4; ++c) {
                    base[c] = rng.irange(-64, 64) / 16.0, dx[c] = rng.irange(-32, 32) / 16.0;
                    dy[c] = rng.irange(-32, 32) / 16.0;
                }
                const uint32_t lod = o.tex_lod ? uint32_t(rng.irange(0, int32_t(o.tex_lod))) : 0;
                const double step = std::ldexp(1.0, int(lod)) * std::exp2(0.25) / 16.0;
                for (uint32_t c = 0; c < 4; ++c) base[c] = g == Gen::kTexCoord ? rng.uni(0, 1) : base[c];
                for (uint32_t k = 0; k < 4; ++k) {
                    const uint32_t l = q * 4 + k, x = k & 1, y = k >> 1;
                    uint32_t* v = at(l, i);
                    for (uint32_t c = 0; c < 4; ++c) {
                        if (g == Gen::kAffine) v[c] = fu(float(base[c] + dx[c] * x + dy[c] * y));
                        else if (g == Gen::kTexCoord)
                            v[c] = fu(float(base[c] + (fs ? (c == 0 ? step * x : c == 1 ? step * y : 0) : 0)));
                        else v[c] = gen_word(g, rng);
                    }
                    if (o.custom) o.custom(rng, l, i, v);
                    if (io.sem == Sem::kVertexId) v[0] = l;
                    if (io.sem == Sem::kInstanceId) v[0] = instance[l];
                    if (io.sem == Sem::kFrontFace) v[0] = rng.u32() & 1 ? 0xffffffff : 0;
                    if (io.sem == Sem::kFragCoord) {
                        v[0] = fu(float(4 + x) + 0.5f), v[1] = fu(float(7 + y) + 0.5f);
                        v[2] = fu(float(rng.uni(0, 1))), v[3] = fu(float(rng.uni(0.5, 4)));
                    }
                }
            }
        }
        // Back colors of two-sided cases
        std::vector<uint32_t> back(size_t(kLanes) * nin * 4);
        for (uint32_t& w : back) w = fu(float(rng.uni(0, 1)));

        // Reference
        uint32_t alive = 0;
        std::vector<uint32_t> ref_out(size_t(kLanes) * nout * 4);
        for (uint32_t l = 0; l < kLanes; ++l)
            for (uint32_t i = 0; i < nin; ++i) {
                I::Reg* r = mach.in(i, 0, l / 4);
                uint32_t* v = at(l, i);
                for (uint32_t c = 0; c < 4; ++c) r->v[c][l % 4] = v[c];
                const S::Io& io = m.inputs[i];
                if (io.sem == Sem::kFragCoord) r->v[3][l % 4] = fu(1.0f / uf(v[3]));
                if (io.sem == Sem::kColor && o.two_side) {
                    uint32_t face = 0;
                    for (uint32_t j = 0; j < nin; ++j)
                        if (m.inputs[j].sem == Sem::kFrontFace) face = at(l, j)[0];
                    if (!face)
                        for (uint32_t c = 0; c < 4; ++c) r->v[c][l % 4] = back[(size_t(l) * nin + i) * 4 + c];
                }
                if (!fs && io.sem == Sem::kGeneric && io.index < o.divisor.size() && o.divisor[io.index]) {
                    // instanced attribute: element instance / divisor (filled below for the model too)
                }
            }
        // Instanced attributes read the element of instance / divisor: lane data is the buffer
        std::vector<std::vector<uint32_t>> vb(16, std::vector<uint32_t>(64 * 4, 0));
        if (!fs)
            for (uint32_t i = 0; i < nin; ++i) {
                const S::Io& io = m.inputs[i];
                if (io.sem != Sem::kGeneric) continue;
                const uint32_t div = io.index < o.divisor.size() ? o.divisor[io.index] : 0;
                for (uint32_t e = 0; e < 64; ++e)
                    for (uint32_t c = 0; c < 4; ++c)
                        vb[io.index][e * 4 + c] = e < kLanes ? at(e, i)[c] : gen_word(Gen::kFloat, rng);
                if (div)
                    for (uint32_t l = 0; l < kLanes; ++l) {
                        I::Reg* r = mach.in(i, 0, l / 4);
                        for (uint32_t c = 0; c < 4; ++c) r->v[c][l % 4] = vb[io.index][(instance[l] / div) * 4 + c];
                    }
            }
        alive = mach.run(0xffff, fs);
        for (uint32_t l = 0; l < kLanes; ++l)
            for (uint32_t oi = 0; oi < nout; ++oi) {
                const I::Reg* r = mach.out(oi, l / 4);
                for (uint32_t c = 0; c < 4; ++c) ref_out[(size_t(l) * nout + oi) * 4 + c] = r->v[c][l % 4];
            }

        // Model
        E::Stage st;
        st.family = chip == Chip::kR700 ? E::Family::kR700 : E::Family::kR600;
        st.pixel = fs;
        st.start = 0x1000;
        st.gprs = info.gprs;
        st.stack = info.stack_entries(4);
        st.clause_temps = 4;
        st.dx9_consts = false, st.cbuf = cbuf, st.cbuf_size = cbuf_lines;
        std::vector<uint32_t> res(64 * 7, 0), smp(18 * 3, 0);
        for (const fb::r600::ConstPlace& cp : info.consts) // relatively read buffers as VTX resources
            if (cp.rel) {
                uint32_t* r = &res[(co.cbuf_resource_base + cp.bank) * 7];
                r[0] = uint32_t(cbuf[cp.bank]), r[1] = cp.vec4s * 16u - 1, r[2] = 16u << 8, r[6] = 3u << 30;
            }
        const uint32_t tbase = fs ? 0 : 16;
        for (uint32_t u = 0; u < kUnits; ++u) {
            tex_words(&res[(tbase + u) * 7], texs[u]);
            bool sh = false;
            for (const S::Sampler& s : m.samplers)
                if (s.unit == u)
                    sh = s.target == TexTarget::kShadow2D || s.target == TexTarget::kShadow1D ||
                         s.target == TexTarget::kShadow2DArray || s.target == TexTarget::kShadowRect ||
                         s.target == TexTarget::kShadow1DArray || s.target == TexTarget::kShadowCube;
            sampler_words(&smp[u * 3], sh);
        }
        const uint64_t vbase = 0x40000;
        if (!fs)
            for (uint32_t a = 0; a < 16; ++a) {
                const uint64_t b = vbase + a * 64 * 16;
                std::memcpy(&mem[b], vb[a].data(), 64 * 16);
                uint32_t* r = &res[a * 7];
                r[0] = uint32_t(b), r[1] = 64 * 16 - 1, r[2] = 16u << 8, r[3] = r[4] = r[5] = 0, r[6] = 3u << 30;
            }
        st.res = res.data(), st.nres = 64, st.samp = smp.data(), st.nsamp = 18;
        if (uint64_t(prog.size()) * 4 + 0x1000 > vbase) return void(check(false, "program too large for the test"));
        std::memcpy(&mem[0x1000], prog.data(), size_t(prog.size()) * 4);
        st.mem.at = [](uint64_t a, uint64_t n) -> uint8_t* { return a + n <= mem.size() ? &mem[a] : nullptr; };
        std::map<uint64_t, Exported> ex; // (type, base, lane)
        st.exp = [&](uint32_t type, uint32_t base, uint32_t lane, const uint32_t v[4], uint32_t mask) {
            Exported e;
            std::memcpy(e.v, v, 16);
            e.mask = mask;
            ex[uint64_t(type) << 40 | uint64_t(base) << 8 | lane] = e;
        };
        std::vector<std::string> errs;
        st.error = [&](const std::string& s) { errs.push_back(s); };
        E::Lanes lanes;
        lanes.resize(kLanes);
        for (uint32_t l = 0; l < kLanes; ++l) {
            if (!fs) {
                lanes.reg(l, 0)[0] = l, lanes.reg(l, 0)[3] = instance[l];
                continue;
            }
            for (uint32_t i = 0; i < nin; ++i) std::memcpy(lanes.reg(l, i), at(l, i), 16);
            if (o.two_side) {
                for (uint32_t s = 0; s < info.inputs.size(); ++s) {
                    const fb::r600::PsInput& pi = info.inputs[s];
                    if (pi.semantic >= 0x42 && pi.semantic <= 0x43)
                        for (uint32_t i = 0; i < nin; ++i)
                            if (m.inputs[i].sem == Sem::kColor && m.inputs[i].index == pi.semantic - 0x42)
                                std::memcpy(lanes.reg(l, s), &back[(size_t(l) * nin + i) * 4], 16);
                    if (pi.kind == fb::r600::PsSlot::kFace && s >= nin) lanes.reg(l, s)[0] = 0xffffffff;
                }
            }
        }
        E::run(st, lanes);
        for (const std::string& e : errs) all_ok &= check(false, "model: " + e);
        if (!errs.empty()) break;

        // Compare
        auto dump_lane = [&](uint32_t l) {
            for (uint32_t i = 0; i < nin; ++i) {
                const uint32_t* v = at(l, i);
                printf("      lane %u in %u: %08x %08x %08x %08x (%g %g %g %g)\n", l, i, v[0], v[1], v[2], v[3], uf(v[0]),
                       uf(v[1]), uf(v[2]), uf(v[3]));
            }
        };
        uint32_t param = 0;
        for (uint32_t oi = 0; oi < nout; ++oi) {
            const S::Io& io = m.outputs[oi];
            uint32_t type = 0, base = 0;
            std::vector<uint32_t> bases;
            if (!fs) {
                type = 1;
                if (io.sem == Sem::kPosition) base = 60;
                else if (io.sem == Sem::kPointSize) base = 61;
                else if (io.sem == Sem::kClipDist) base = 62 + io.index;
                else type = 2, base = param++;
                bases.push_back(base);
                if (io.sem == Sem::kClipDist) ++param; // also a parameter for the FS
            } else if (io.sem == Sem::kDepth) {
                bases.push_back(61);
            } else if (io.index == 0 && m.color0_all) {
                for (uint32_t t = 0; t < o.color_targets; ++t) bases.push_back(t);
            } else {
                bases.push_back(io.index);
            }
            const Tol tol = oi < o.out_tol.size() ? o.out_tol[oi] : o.tol;
            uint8_t cmask = oi < o.out_mask.size() ? o.out_mask[oi] : io.mask;
            if (io.sem == Sem::kPointSize || io.sem == Sem::kDepth) cmask &= 1;
            for (uint32_t b : bases)
                for (uint32_t l = 0; l < kLanes; ++l) {
                    const auto it = ex.find(uint64_t(type) << 40 | uint64_t(b) << 8 | l);
                    const bool ref_alive = alive >> l & 1;
                    if (fs) {
                        if (!check(ref_alive == (it != ex.end()),
                                   "lane " + std::to_string(l) + (ref_alive ? " not exported" : " not killed")))
                            all_ok = false, dump_lane(l);
                        if (!ref_alive || it == ex.end()) continue;
                    } else if (it == ex.end()) {
                        all_ok &= check(false, "output " + std::to_string(oi) + " not exported");
                        continue;
                    }
                    if (o.skip && o.skip(l, at(l, 0))) continue;
                    const int failed_before = failed;
                    for (uint32_t c = 0; c < 4; ++c) {
                        if (!(cmask >> c & 1)) continue;
                        const uint32_t rv = ref_out[(size_t(l) * nout + oi) * 4 + c], hv = it->second.v[c];
                        if (!same(rv, hv, tol)) {
                            char b2[200];
                            snprintf(b2, sizeof(b2), "out %u lane %u .%c: ref %08x (%g) got %08x (%g) round %u", oi, l,
                                     "xyzw"[c], rv, uf(rv), hv, uf(hv), round);
                            all_ok &= check(false, b2);
                        } else {
                            ++checks;
                        }
                    }
                    if (failed != failed_before && failed < 60) dump_lane(l);
                }
        }
        if (!all_ok) break;
    }
    if (all_ok)
        for (const S::Inst& in : m.code) covered.insert(in.op);
    I::destroy(ip);
}

void run_both(const std::string& name, const S::Module& m, const Run& o, uint32_t seed = 1) {
    run_module(name, m, o, Chip::kR600, seed);
    run_module(name, m, o, Chip::kR700, seed + 1000);
}

// ---------------------------------------------------------------- module builders
using S::csrc;
using S::isrc;
using S::msrc;
using S::odst;
using S::rdst;
using S::rsrc;

// out = op(in0, in1, in2) in a VS (generic output 0 and a position) or a FS (color 0)
S::Module op_module(S::Stage stage, Op op, uint32_t nsrc, uint8_t mask = 0xf, bool sat = false,
                    const S::Src* mods = nullptr) {
    S::Module m;
    m.stage = stage;
    for (uint32_t i = 0; i < 3; ++i) m.input(Sem::kGeneric, uint8_t(i));
    const uint32_t o = stage == S::Stage::kVertex ? m.output(Sem::kGeneric, 0) : m.output(Sem::kColor, 0);
    if (stage == S::Stage::kVertex) {
        const uint32_t p = m.output(Sem::kPosition, 0);
        m.emit(Op::kMov, odst(p), isrc(0));
    }
    S::Src s[3] = {isrc(0), isrc(1), isrc(2)};
    if (mods)
        for (uint32_t k = 0; k < 3; ++k) s[k].neg = mods[k].neg, s[k].abs = mods[k].abs, s[k].swizzle = mods[k].swizzle;
    S::Dst d = odst(o, mask);
    d.sat = sat;
    if (stage == S::Stage::kFragment && mask != 0xf) m.emit(Op::kMov, odst(o), isrc(2));
    m.emit(op, d, nsrc > 0 ? s[0] : S::Src{}, nsrc > 1 ? s[1] : S::Src{}, nsrc > 2 ? s[2] : S::Src{});
    return m;
}

void op_case(const char* name, Op op, uint32_t nsrc, std::vector<Gen> gen, Tol tol, uint32_t seed,
             std::function<bool(uint32_t, const uint32_t*)> skip = nullptr) {
    Run r;
    r.gen = gen, r.tol = tol, r.skip = skip;
    for (S::Stage st : {S::Stage::kVertex, S::Stage::kFragment}) {
        S::Module m = op_module(st, op, nsrc);
        Run rr = r;
        if (st == S::Stage::kVertex) rr.out_tol = {tol, Tol{Cmp::kBits, 0}};
        run_both(name, m, rr, seed);
    }
}

void alu_cases() {
    const Tol bits{Cmp::kBits, 0}, flt{Cmp::kFloat, 0};
    using G = Gen;
    uint32_t seed = 10;
    op_case("Mov", Op::kMov, 1, {G::kInt}, bits, ++seed);
    op_case("Add", Op::kAdd, 2, {G::kWide, G::kWide}, flt, ++seed);
    op_case("Mul", Op::kMul, 2, {G::kWide, G::kWide}, flt, ++seed);
    op_case("Mad", Op::kMad, 3, {G::kPos, G::kPos, G::kPos}, Tol{Cmp::kUlp, 1}, ++seed);
    op_case("Div", Op::kDiv, 2, {G::kWide, G::kWide}, Tol{Cmp::kUlp, 3}, ++seed);
    op_case("Min", Op::kMin, 2, {G::kWide, G::kWide}, flt, ++seed);
    op_case("Max", Op::kMax, 2, {G::kWide, G::kWide}, flt, ++seed);
    op_case("Rcp", Op::kRcp, 1, {G::kWide}, Tol{Cmp::kUlp, 2}, ++seed);
    op_case("Rsq", Op::kRsq, 1, {G::kPos}, Tol{Cmp::kUlp, 2}, ++seed);
    op_case("Sqrt", Op::kSqrt, 1, {G::kPos}, Tol{Cmp::kUlp, 2}, ++seed);
    op_case("Exp2", Op::kExp2, 1, {G::kFloat}, Tol{Cmp::kRel, 2e-6}, ++seed);
    op_case("Log2", Op::kLog2, 1, {G::kPos}, Tol{Cmp::kAbs, 1e-6}, ++seed);
    op_case("Pow", Op::kPow, 2, {G::kPos, G::kFloat}, Tol{Cmp::kRel, 2e-5}, ++seed);
    op_case("Sin", Op::kSin, 1, {G::kTrig}, Tol{Cmp::kAbs, 1.0 / 2048}, ++seed);
    op_case("Cos", Op::kCos, 1, {G::kTrig}, Tol{Cmp::kAbs, 1.0 / 2048}, ++seed);
    op_case("Floor", Op::kFloor, 1, {G::kWide}, flt, ++seed);
    op_case("Ceil", Op::kCeil, 1, {G::kWide}, flt, ++seed);
    op_case("Fract", Op::kFract, 1, {G::kWide}, Tol{Cmp::kUlp, 1}, ++seed);
    op_case("Trunc", Op::kTrunc, 1, {G::kWide}, flt, ++seed);
    op_case("Round", Op::kRound, 1, {G::kAffine}, flt, ++seed); // multiples of 1/16: halves included
    op_case("Sign", Op::kSign, 1, {G::kWide}, flt, ++seed);
    for (Op op : {Op::kSlt, Op::kSle, Op::kSeq, Op::kSne, Op::kSge, Op::kSgt})
        op_case(S::op_info(op).name, op, 2, {G::kAffine, G::kAffine}, bits, ++seed);
    op_case("Seq NaN", Op::kSne, 2, {G::kF2I, G::kF2I}, bits, ++seed);
    for (Op op : {Op::kIAdd, Op::kISub, Op::kIMul, Op::kINeg, Op::kIAbs, Op::kIMin, Op::kIMax, Op::kUMin, Op::kUMax,
                  Op::kIDiv, Op::kUDiv, Op::kIMod, Op::kUMod, Op::kShl, Op::kIShr, Op::kUShr, Op::kAnd, Op::kOr,
                  Op::kXor, Op::kNot, Op::kILt, Op::kIGe, Op::kIEq, Op::kINe, Op::kULt, Op::kUGe})
        op_case(S::op_info(op).name, op, S::op_info(op).srcs, {G::kInt, G::kInt}, bits, ++seed);
    op_case("I2F", Op::kI2F, 1, {G::kInt}, flt, ++seed);
    op_case("U2F", Op::kU2F, 1, {G::kInt}, flt, ++seed);
    auto nan_in = [](uint32_t, const uint32_t* in) {
        for (uint32_t c = 0; c < 4; ++c)
            if (std::isnan(uf(in[c]))) return true;
        return false;
    };
    op_case("F2I", Op::kF2I, 1, {G::kF2I}, bits, ++seed, nan_in);
    op_case("F2U", Op::kF2U, 1, {G::kF2I}, bits, ++seed, nan_in);
    // Division of random words: the divisor estimate's refinements
    op_case("UDiv words", Op::kUDiv, 2, {G::kSmallInt, G::kSmallInt}, bits, ++seed);
    {
        Run r;
        r.tol = bits;
        r.custom = [](Rng& g, uint32_t, uint32_t i, uint32_t v[4]) {
            for (uint32_t c = 0; c < 4; ++c) v[c] = i ? (g.u32() >> (g.u32() % 32)) : g.u32();
        };
        for (Op op : {Op::kUDiv, Op::kUMod, Op::kIDiv, Op::kIMod}) {
            S::Module m = op_module(S::Stage::kFragment, op, 2);
            r.rounds = 30;
            run_both(std::string(S::op_info(op).name) + " random", m, r, ++seed);
        }
    }
    // Dot products: the hardware sums in its own order
    for (Op op : {Op::kDp2, Op::kDp3, Op::kDp4}) {
        Run r;
        r.gen = {G::kFloat, G::kFloat};
        r.tol = Tol{Cmp::kAbs, 2e-5};
        r.out_tol = {r.tol, bits};
        for (S::Stage st : {S::Stage::kVertex, S::Stage::kFragment}) run_both(S::op_info(op).name, op_module(st, op, 2), r, ++seed);
    }
    // Sel and modifiers
    {
        Run r;
        r.gen = {G::kBool, G::kWide, G::kWide};
        r.tol = bits;
        S::Src mods[3];
        mods[1].neg = true, mods[2].abs = true, mods[2].neg = true;
        mods[1].swizzle = S::swz(3, 2, 1, 0);
        for (S::Stage st : {S::Stage::kVertex, S::Stage::kFragment})
            run_both("Sel mods", op_module(st, Op::kSel, 3, 0xf, false, mods), r, ++seed);
        const S::Src mm[3] = {mods[1], {}, {}};
        run_both("Mov mods", op_module(S::Stage::kFragment, Op::kMov, 1, 0xf, false, mm), r, ++seed);
        Run f;
        f.gen = {G::kWide, G::kWide, G::kWide};
        f.tol = flt;
        S::Src m2[3];
        m2[0].abs = true, m2[1].neg = true, m2[2].abs = true;
        m2[0].swizzle = S::swz(1, 1, 0, 3);
        Run fr = f;
        fr.tol = Tol{Cmp::kRel, 1e-5};
        run_both("Mad abs neg", op_module(S::Stage::kFragment, Op::kMad, 3, 0xf, false, m2), fr, ++seed);
        run_both("Add sat", op_module(S::Stage::kFragment, Op::kAdd, 2, 0xb, true), f, ++seed);
        run_both("Mov sat", op_module(S::Stage::kFragment, Op::kMov, 1, 0xf, true), f, ++seed);
        Run s = f;
        s.gen = {G::kF2I};
        run_both("Mov sat specials", op_module(S::Stage::kFragment, Op::kMov, 1, 0xf, true), s, ++seed);
        Run sn;
        sn.gen = {G::kFloat};
        sn.tol = Tol{Cmp::kAbs, 1.0 / 2048};
        sn.custom = [](Rng& g, uint32_t, uint32_t, uint32_t v[4]) {
            for (uint32_t c = 0; c < 4; ++c) v[c] = fu(float(g.uni(-3.1, 3.1)));
        };
        run_both("Sin small", op_module(S::Stage::kFragment, Op::kSin, 1), sn, ++seed);
    }
    // Write after read inside one instruction: swizzles that read components written before
    {
        S::Module m;
        m.stage = S::Stage::kFragment;
        m.input(Sem::kGeneric, 0);
        m.input(Sem::kGeneric, 1);
        const uint32_t o = m.output(Sem::kColor, 0);
        const uint32_t t = m.temp();
        m.emit(Op::kMov, rdst(t), isrc(0));
        m.emit(Op::kIAdd, rdst(t), rsrc(t, S::swz(3, 0, 1, 2)), isrc(1));
        m.emit(Op::kIDiv, rdst(t, 0x6), rsrc(t, S::swz(0, 0, 1, 3)), isrc(1));
        m.emit(Op::kMov, odst(o), rsrc(t));
        Run r;
        r.gen = {G::kSmallInt, G::kSmallInt};
        r.tol = bits;
        run_both("swizzle overlap", m, r, ++seed);
    }
}

// Constant read ports, long clauses with relative reads, register pressure
void port_cases() {
    uint32_t seed = 400;
    {
        S::Module m;
        m.stage = S::Stage::kFragment;
        m.input(Sem::kGeneric, 0);
        m.cbuf(0, 8);
        const uint32_t o = m.output(Sem::kColor, 0), t = m.temp();
        m.emit(Op::kDp4, rdst(t, 0x1), csrc(0, 0), csrc(0, 1, S::swz(3, 1, 2, 0)));
        m.emit(Op::kMad, rdst(t, 0xe), csrc(0, 2), csrc(0, 3, S::swz(1, 0, 3, 2)), csrc(0, 4, S::swz(2, 3, 0, 1)));
        m.emit(Op::kDp3, rdst(t, 0x8), S::abs(isrc(0, S::swz(2, 1, 0, 3))), csrc(0, 5));
        m.emit(Op::kMov, odst(o), rsrc(t));
        Run r;
        r.tol = Tol{Cmp::kAbs, 1e-5};
        run_both("constant ports", m, r, ++seed);
    }
    {
        S::Module m;
        m.stage = S::Stage::kFragment;
        m.input(Sem::kGeneric, 0);
        m.input(Sem::kGeneric, 1);
        const uint32_t o = m.output(Sem::kColor, 0);
        const uint32_t sum = m.temp(), arr = m.temp(5);
        m.array(arr, 5);
        for (uint32_t e = 0; e < 5; ++e) m.emit(Op::kIAdd, rdst(arr + e), isrc(1), S::msrc(m.imm_u(e, 2 * e, 3 * e, 4 * e)));
        m.emit(Op::kMov, rdst(sum), isrc(1));
        for (uint32_t k = 0; k < 40; ++k) {
            m.emit(Op::kAnd, rdst(sum, uint8_t(1u << (k % 4))), rsrc(sum), S::msrc(m.imm_u(3, 3, 3, 3)));
            S::Src b = rsrc(arr);
            b.rel = sum, b.rel_comp = uint8_t(k % 4);
            m.emit(Op::kIAdd, rdst(sum, uint8_t(1u << ((k + 1) % 4))), b, isrc(0));
        }
        m.emit(Op::kMov, odst(o), rsrc(sum));
        Run r;
        r.tol = Tol{Cmp::kBits, 0};
        r.gen = {Gen::kInt, Gen::kInt};
        run_both("long clause relative reads", m, r, ++seed);
    }
    {
        S::Module m;
        m.stage = S::Stage::kFragment;
        m.input(Sem::kGeneric, 0);
        const uint32_t o = m.output(Sem::kColor, 0), idx = m.temp(), arr = m.temp(130);
        m.array(arr, 130);
        m.emit(Op::kF2I, rdst(idx), isrc(0));
        S::Dst d = rdst(arr);
        d.rel = idx;
        m.emit(Op::kMov, d, isrc(0));
        S::Src a = rsrc(arr);
        a.rel = idx, a.rel_comp = 1;
        m.emit(Op::kMov, odst(o), a);
        Run e;
        e.expect_decline = true;
        run_both("too many registers declined", m, e, ++seed);
    }
    { // more kcache lines and banks than the two sets of a clause, a relative read among them
        S::Module m;
        m.stage = S::Stage::kFragment;
        m.input(Sem::kGeneric, 0);
        m.input(Sem::kGeneric, 1);
        m.cbuf(0, 300), m.cbuf(3, 40), m.cbuf(2, 4096);
        const uint32_t o = m.output(Sem::kColor, 0), t = m.temp(), i = m.temp();
        m.emit(Op::kMov, rdst(t), isrc(0));
        const uint32_t lines[] = {0, 17, 33, 255, 16, 299, 48, 1, 200};
        for (uint32_t k = 0; k < 9; ++k) {
            m.emit(Op::kMad, rdst(t), rsrc(t), csrc(0, lines[k]), csrc(2, lines[k] * 13 % 4096));
            m.emit(Op::kMad, rdst(t, 0x5), csrc(2, 4095 - k * 31), csrc(0, (lines[k] + 1) % 300), rsrc(t));
        }
        m.emit(Op::kF2I, rdst(i), S::abs(isrc(1)));
        S::Src r = csrc(3, 3);
        r.rel = i, r.rel_comp = 2;
        m.emit(Op::kAdd, rdst(t), rsrc(t), r);
        m.emit(Op::kMov, odst(o), rsrc(t));
        Run e;
        e.tol = Tol{Cmp::kRel, 1e-4};
        run_both("kcache lines and banks", m, e, ++seed);
    }
}

// ---------------------------------------------------------------- control flow
void cf_cases() {
    const Tol bits{Cmp::kBits, 0};
    uint32_t seed = 500;
    // if / else nested two deep, both stages
    for (S::Stage st : {S::Stage::kVertex, S::Stage::kFragment}) {
        S::Module m;
        m.stage = st;
        m.input(Sem::kGeneric, 0);
        m.input(Sem::kGeneric, 1);
        const uint32_t o = st == S::Stage::kVertex ? m.output(Sem::kGeneric, 0) : m.output(Sem::kColor, 0);
        if (st == S::Stage::kVertex) m.emit(Op::kMov, odst(m.output(Sem::kPosition)), isrc(1));
        const uint32_t t = m.temp();
        m.emit(Op::kAnd, rdst(t), isrc(0), S::msrc(m.imm_u(1, 2, 4, 8)));
        m.emit(Op::kIf, {}, rsrc(t, S::swz_rep(0)));
        m.emit(Op::kMov, odst(o, 0x3), isrc(1));
        m.emit(Op::kIf, {}, rsrc(t, S::swz_rep(1)));
        m.emit(Op::kIAdd, odst(o, 0x4), isrc(1), isrc(0));
        m.emit(Op::kElse);
        m.emit(Op::kISub, odst(o, 0x4), isrc(1), isrc(0));
        m.emit(Op::kEndIf);
        m.emit(Op::kElse);
        m.emit(Op::kXor, odst(o, 0x9), isrc(1), isrc(0));
        m.emit(Op::kIf, {}, rsrc(t, S::swz_rep(2)));
        m.emit(Op::kNot, odst(o, 0x2), isrc(1));
        m.emit(Op::kEndIf);
        m.emit(Op::kEndIf);
        Run r;
        r.gen = {Gen::kInt, Gen::kInt};
        r.tol = bits;
        run_both("if else nested", m, r, ++seed);
    }
    // Loop with break and continue inside ifs, sums of a counter, nested loop
    for (S::Stage st : {S::Stage::kVertex, S::Stage::kFragment}) {
        S::Module m;
        m.stage = st;
        m.input(Sem::kGeneric, 0); // x: trip count (small int), y: break threshold
        m.input(Sem::kGeneric, 1);
        const uint32_t o = st == S::Stage::kVertex ? m.output(Sem::kGeneric, 0) : m.output(Sem::kColor, 0);
        if (st == S::Stage::kVertex) m.emit(Op::kMov, odst(m.output(Sem::kPosition)), isrc(1));
        const uint32_t i = m.temp(), sum = m.temp(), c = m.temp(), j = m.temp();
        const uint32_t k = m.imm_u(0, 1, 2, 0xffffffff);
        m.emit(Op::kMov, rdst(i), S::msrc(k, S::swz_rep(0)));
        m.emit(Op::kMov, rdst(sum), S::msrc(k, S::swz_rep(0)));
        m.emit(Op::kLoop);
        m.emit(Op::kIGe, rdst(c, 1), rsrc(i, S::swz_rep(0)), isrc(0, S::swz_rep(0)));
        m.emit(Op::kIf, {}, rsrc(c, S::swz_rep(0)));
        m.emit(Op::kBreak);
        m.emit(Op::kEndIf);
        m.emit(Op::kIAdd, rdst(i, 1), rsrc(i), S::msrc(k, S::swz_rep(1)));
        m.emit(Op::kAnd, rdst(c, 1), rsrc(i), S::msrc(k, S::swz_rep(1)));
        m.emit(Op::kIf, {}, rsrc(c, S::swz_rep(0)));
        m.emit(Op::kIAdd, rdst(sum, 2), rsrc(sum, S::swz_rep(2)), S::msrc(k, S::swz_rep(2)));
        m.emit(Op::kCont);
        m.emit(Op::kEndIf);
        // inner loop: j from 0 to i, sum.x += j
        m.emit(Op::kMov, rdst(j, 1), S::msrc(k, S::swz_rep(0)));
        m.emit(Op::kLoop);
        m.emit(Op::kIGe, rdst(c, 1), rsrc(j, S::swz_rep(0)), rsrc(i, S::swz_rep(0)));
        m.emit(Op::kIf, {}, rsrc(c, S::swz_rep(0)));
        m.emit(Op::kBreak);
        m.emit(Op::kEndIf);
        m.emit(Op::kIAdd, rdst(sum, 1), rsrc(sum), rsrc(j, S::swz_rep(0)));
        m.emit(Op::kIAdd, rdst(j, 1), rsrc(j), S::msrc(k, S::swz_rep(1)));
        m.emit(Op::kEndLoop);
        m.emit(Op::kIGe, rdst(c, 1), rsrc(sum, S::swz_rep(0)), isrc(0, S::swz_rep(1)));
        m.emit(Op::kIf, {}, rsrc(c, S::swz_rep(0)));
        m.emit(Op::kIAdd, rdst(sum, 8), rsrc(sum, S::swz_rep(3)), S::msrc(k, S::swz_rep(1)));
        m.emit(Op::kBreak);
        m.emit(Op::kEndIf);
        m.emit(Op::kEndLoop);
        m.emit(Op::kMov, odst(o, 0xf), rsrc(sum));
        m.emit(Op::kMov, odst(o, 0x2), rsrc(i, S::swz_rep(0)));
        Run r;
        r.tol = bits;
        r.custom = [](Rng& g, uint32_t, uint32_t in, uint32_t v[4]) {
            if (in == 0) v[0] = uint32_t(g.irange(0, 9)), v[1] = uint32_t(g.irange(0, 40));
        };
        run_both("loops break continue", m, r, ++seed);
    }
    // Kill in a branch and in a loop, Ret in an if and inside a loop
    {
        S::Module m;
        m.stage = S::Stage::kFragment;
        m.input(Sem::kGeneric, 0);
        const uint32_t o = m.output(Sem::kColor, 0);
        const uint32_t i = m.temp(), c = m.temp();
        const uint32_t k = m.imm_u(0, 1, 5, 3);
        m.emit(Op::kMov, odst(o), isrc(0));
        m.emit(Op::kIEq, rdst(c, 1), isrc(0, S::swz_rep(1)), S::msrc(k, S::swz_rep(3)));
        m.emit(Op::kKill, {}, rsrc(c, S::swz_rep(0)));
        m.emit(Op::kMov, rdst(i, 1), S::msrc(k, S::swz_rep(0)));
        m.emit(Op::kLoop);
        m.emit(Op::kIAdd, rdst(i, 1), rsrc(i), S::msrc(k, S::swz_rep(1)));
        m.emit(Op::kIEq, rdst(c, 1), rsrc(i, S::swz_rep(0)), isrc(0, S::swz_rep(0)));
        m.emit(Op::kKill, {}, rsrc(c, S::swz_rep(0)));
        m.emit(Op::kIGe, rdst(c, 1), rsrc(i, S::swz_rep(0)), S::msrc(k, S::swz_rep(2)));
        m.emit(Op::kIf, {}, rsrc(c, S::swz_rep(0)));
        m.emit(Op::kBreak);
        m.emit(Op::kEndIf);
        m.emit(Op::kEndLoop);
        m.emit(Op::kMov, odst(o, 0x2), rsrc(i, S::swz_rep(0)));
        m.emit(Op::kIEq, rdst(c, 1), isrc(0, S::swz_rep(2)), S::msrc(k, S::swz_rep(0)));
        m.emit(Op::kIf, {}, rsrc(c, S::swz_rep(0)));
        m.emit(Op::kMov, odst(o, 0x4), S::msrc(k, S::swz_rep(2)));
        m.emit(Op::kRet);
        m.emit(Op::kEndIf);
        m.emit(Op::kMov, odst(o, 0x4), S::msrc(k, S::swz_rep(3)));
        Run r;
        r.tol = bits;
        r.gen = {Gen::kSmallInt};
        run_both("kill and ret", m, r, ++seed);
    }
    for (S::Stage st : {S::Stage::kVertex, S::Stage::kFragment}) {
        S::Module m;
        m.stage = st;
        m.input(Sem::kGeneric, 0);
        const uint32_t o = st == S::Stage::kVertex ? m.output(Sem::kGeneric, 0) : m.output(Sem::kColor, 0);
        if (st == S::Stage::kVertex) m.emit(Op::kMov, odst(m.output(Sem::kPosition)), isrc(0));
        const uint32_t i = m.temp(), c = m.temp();
        const uint32_t k = m.imm_u(0, 1, 100, 7);
        m.emit(Op::kMov, rdst(i, 1), S::msrc(k, S::swz_rep(0)));
        m.emit(Op::kMov, odst(o, 0xf), S::msrc(k, S::swz_rep(3)));
        m.emit(Op::kLoop);
        m.emit(Op::kLoop);
        m.emit(Op::kIAdd, rdst(i, 1), rsrc(i), S::msrc(k, S::swz_rep(1)));
        m.emit(Op::kIGe, rdst(c, 1), rsrc(i, S::swz_rep(0)), isrc(0, S::swz_rep(0)));
        m.emit(Op::kIf, {}, rsrc(c, S::swz_rep(0)));
        m.emit(Op::kMov, odst(o, 0x1), rsrc(i, S::swz_rep(0)));
        m.emit(Op::kRet);
        m.emit(Op::kEndIf);
        m.emit(Op::kIGe, rdst(c, 1), rsrc(i, S::swz_rep(0)), S::msrc(k, S::swz_rep(3)));
        m.emit(Op::kIf, {}, rsrc(c, S::swz_rep(0)));
        m.emit(Op::kBreak);
        m.emit(Op::kEndIf);
        m.emit(Op::kEndLoop);
        m.emit(Op::kMov, odst(o, 0x2), S::msrc(k, S::swz_rep(2)));
        m.emit(Op::kBreak);
        m.emit(Op::kEndLoop);
        m.emit(Op::kMov, odst(o, 0x4), S::msrc(k, S::swz_rep(2)));
        Run r;
        r.tol = bits;
        r.gen = {Gen::kSmallInt};
        run_both("ret in nested loop", m, r, ++seed);
    }
    // Deep nesting: the stack size the compiler reports
    {
        S::Module m;
        m.stage = S::Stage::kFragment;
        m.input(Sem::kGeneric, 0);
        const uint32_t o = m.output(Sem::kColor, 0);
        const uint32_t k = m.imm_u(1, 2, 3, 0);
        m.emit(Op::kMov, odst(o), S::msrc(k, S::swz_rep(3)));
        for (uint32_t d = 0; d < 12; ++d) {
            const uint32_t t = m.temp();
            m.emit(Op::kAnd, rdst(t, 1), isrc(0, S::swz_rep(uint8_t(d % 4))), S::msrc(m.imm_u(1u << (d / 4), 0, 0, 0), 0));
            m.emit(d % 3 == 2 ? Op::kLoop : Op::kIf, {}, d % 3 == 2 ? S::Src{} : rsrc(t, 0));
            m.emit(Op::kIAdd, odst(o, uint8_t(1u << (d % 4))), S::Src{S::File::kOutput, S::swz_rep(uint8_t(d % 4)), false, false, 0, 0, o, S::kNoRel}, S::msrc(k, 0));
        }
        for (uint32_t d = 12; d-- > 0;) {
            if (d % 3 == 2) m.emit(Op::kBreak), m.emit(Op::kEndLoop);
            else m.emit(Op::kEndIf);
        }
        Run r;
        r.tol = bits;
        r.gen = {Gen::kInt};
        run_both("deep nesting", m, r, ++seed);
    }
}

// ---------------------------------------------------------------- relative addressing
void rel_cases() {
    const Tol bits{Cmp::kBits, 0};
    uint32_t seed = 700;
    for (S::Stage st : {S::Stage::kVertex, S::Stage::kFragment}) {
        S::Module m;
        m.stage = st;
        m.input(Sem::kGeneric, 0); // indices
        m.input(Sem::kGeneric, 1); // data
        m.cbuf(0, 12);
        const uint32_t o = st == S::Stage::kVertex ? m.output(Sem::kGeneric, 0) : m.output(Sem::kColor, 0);
        const uint32_t o2 = st == S::Stage::kVertex ? m.output(Sem::kGeneric, 1) : m.output(Sem::kColor, 1);
        if (st == S::Stage::kVertex) m.emit(Op::kMov, odst(m.output(Sem::kPosition)), isrc(1));
        const uint32_t idx = m.temp(), arr = m.temp(6), t = m.temp();
        m.array(arr, 6);
        const uint32_t k = m.imm_u(0, 1, 0, 0);
        m.emit(Op::kMov, rdst(idx), isrc(0));
        for (uint32_t e = 0; e < 6; ++e)
            m.emit(Op::kIAdd, rdst(arr + e), isrc(1), S::msrc(m.imm_u(e, e * 16, e * 256, e * 4096), S::kSwzId));
        // relative writes, in range and out of it
        S::Dst w = rdst(arr + 1, 0x5);
        w.rel = idx, w.rel_comp = 1;
        m.emit(Op::kMov, w, isrc(1, S::swz(1, 1, 3, 3)));
        // relative reads of temps and constants
        S::Src a = rsrc(arr, S::swz(2, 3, 0, 1));
        a.rel = idx, a.rel_comp = 0;
        S::Src b = rsrc(arr + 2);
        b.rel = idx, b.rel_comp = 2;
        m.emit(Op::kIAdd, rdst(t), a, b);
        m.emit(Op::kMov, odst(o), rsrc(t));
        S::Src cs = csrc(0, 3, S::swz(3, 2, 1, 0));
        cs.rel = idx, cs.rel_comp = 3;
        m.emit(Op::kMov, odst(o2), cs);
        (void)k;
        Run r;
        r.tol = bits;
        r.gen = {Gen::kIndex, Gen::kInt};
        run_both("relative temps and constants", m, r, ++seed);
    }
    // Relative read and write in a loop: a running prefix
    {
        S::Module m;
        m.stage = S::Stage::kFragment;
        m.input(Sem::kGeneric, 0);
        const uint32_t o = m.output(Sem::kColor, 0);
        const uint32_t i = m.temp(), c = m.temp(), arr = m.temp(8);
        m.array(arr, 8);
        const uint32_t k = m.imm_u(0, 1, 8, 0);
        for (uint32_t e = 0; e < 8; ++e) m.emit(Op::kMov, rdst(arr + e), isrc(0));
        m.emit(Op::kMov, rdst(i, 1), S::msrc(k, S::swz_rep(1)));
        m.emit(Op::kLoop);
        m.emit(Op::kIGe, rdst(c, 1), rsrc(i, S::swz_rep(0)), S::msrc(k, S::swz_rep(2)));
        m.emit(Op::kIf, {}, rsrc(c, S::swz_rep(0)));
        m.emit(Op::kBreak);
        m.emit(Op::kEndIf);
        m.emit(Op::kISub, rdst(c, 1), rsrc(i), S::msrc(k, S::swz_rep(1)));
        S::Src prev = rsrc(arr);
        prev.rel = c, prev.rel_comp = 0;
        S::Src cur = rsrc(arr);
        cur.rel = i, cur.rel_comp = 0;
        S::Dst d = rdst(arr);
        d.rel = i, d.rel_comp = 0;
        m.emit(Op::kIAdd, d, cur, prev);
        m.emit(Op::kIAdd, rdst(i, 1), rsrc(i), S::msrc(k, S::swz_rep(1)));
        m.emit(Op::kEndLoop);
        m.emit(Op::kMov, odst(o), rsrc(arr + 7));
        Run r;
        r.tol = bits;
        r.gen = {Gen::kInt};
        run_both("relative prefix loop", m, r, ++seed);
    }
}

// ---------------------------------------------------------------- texturing, derivatives, I/O
S::Module tex_module(S::Stage st, Op op, TexTarget t, uint8_t unit, const int8_t* off = nullptr, uint8_t mask = 0xf) {
    S::Module m;
    m.stage = st;
    m.input(Sem::kGeneric, 0);
    m.input(Sem::kGeneric, 1);
    m.input(Sem::kGeneric, 2);
    m.sampler(unit, t);
    const uint32_t o = st == S::Stage::kVertex ? m.output(Sem::kGeneric, 0) : m.output(Sem::kColor, 0);
    if (st == S::Stage::kVertex) m.emit(Op::kMov, odst(m.output(Sem::kPosition)), isrc(2));
    if (mask != 0xf) m.emit(Op::kMov, odst(o), isrc(2));
    const uint32_t ns = S::op_info(op).srcs;
    S::Inst& in = m.emit(op, odst(o, mask), isrc(0), ns > 1 ? isrc(1) : S::Src{}, ns > 2 ? isrc(2) : S::Src{});
    in.unit = unit, in.target = t;
    if (off)
        for (uint32_t k = 0; k < 3; ++k) in.offset[k] = off[k];
    return m;
}

void tex_cases() {
    const Tol bits{Cmp::kBits, 0};
    uint32_t seed = 900;
    struct T {
        TexTarget t;
        uint8_t unit;
    } const ts[] = {{TexTarget::k2D, 0}, {TexTarget::k3D, 1}, {TexTarget::k1D, 3}, {TexTarget::k2DArray, 4},
                    {TexTarget::k1DArray, 5}, {TexTarget::kRect, 6}, {TexTarget::kShadow2D, 7}};
    for (const T& x : ts) {
        const std::string tn = std::to_string(int(x.t)) + " unit " + std::to_string(x.unit);
        const bool sh = x.t == TexTarget::kShadow2D, rc = x.t == TexTarget::kRect;
        const bool arr = x.t == TexTarget::k2DArray || x.t == TexTarget::k1DArray;
        const uint32_t layers = texs[x.unit].d;
        auto coords = [=](Rng& g, uint32_t l, uint32_t i, uint32_t v[4]) {
            if (i == 0) {
                if (rc) v[0] = fu(uf(v[0]) * 16), v[1] = fu(uf(v[1]) * 10);
                if (arr) v[x.t == TexTarget::k1DArray ? 1 : 2] = fu(float(g.irange(-1, int32_t(layers))) + 0.3f);
                if (sh) v[2] = fu(float(g.uni(0, 1)));
            }
            if (i == 1) v[0] = fu(float(g.irange(-2, 3)) + 0.2f); // LOD and bias away from level boundaries
            (void)l;
        };
        Run r;
        r.tol = bits;
        r.gen = {Gen::kTexCoord, Gen::kFloat, Gen::kFloat};
        r.tex_lod = rc ? 0 : 3;
        r.custom = coords;
        r.out_tol = {bits, bits};
        for (S::Stage st : {S::Stage::kVertex, S::Stage::kFragment}) {
            run_both("Tex " + tn, tex_module(st, Op::kTex, x.t, x.unit), r, ++seed);
            run_both("Txl " + tn, tex_module(st, Op::kTxl, x.t, x.unit), r, ++seed);
            run_both("Txb " + tn, tex_module(st, Op::kTxb, x.t, x.unit), r, ++seed);
        }
        if (!arr) {
            Run p = r;
            p.custom = [=](Rng& g, uint32_t l, uint32_t i, uint32_t v[4]) {
                coords(g, l, i, v);
                if (i == 0) {
                    const float q = float(g.uni(0.5, 2));
                    for (uint32_t c = 0; c < 3; ++c) v[c] = fu(uf(v[c]) * q);
                    v[3] = fu(q);
                }
            };
            p.tex_lod = 0;
            run_both("Txp " + tn, tex_module(S::Stage::kFragment, Op::kTxp, x.t, x.unit), p, ++seed);
        }
        Run d = r;
        d.custom = [=](Rng& g, uint32_t l, uint32_t i, uint32_t v[4]) {
            coords(g, l, i, v);
            if (i == 1 || i == 2)
                for (uint32_t c = 0; c < 4; ++c) v[c] = fu(float(g.uni(-0.3, 0.3) * (rc ? 16 : 1)));
        };
        run_both("Txd " + tn, tex_module(S::Stage::kFragment, Op::kTxd, x.t, x.unit), d, ++seed);
        if (!sh) {
            int8_t off[3] = {-2, 3, 1};
            for (uint32_t k = S::offset_axes(x.t); k < 3; ++k) off[k] = 0;
            run_both("Tex offset " + tn, tex_module(S::Stage::kFragment, Op::kTex, x.t, x.unit, off), r, ++seed);
            // Txf: integer texel coordinates in range of the level
            Run f;
            f.tol = bits;
            const HostTex& ht = texs[x.unit];
            f.custom = [=, &ht](Rng& g, uint32_t, uint32_t i, uint32_t v[4]) {
                if (i != 0) return;
                if (i == 0) {
                    const uint32_t lod = uint32_t(g.irange(0, int32_t(ht.levels) - 1));
                    v[0] = uint32_t(g.irange(0, int32_t(ht.lw(lod)) - 1));
                    v[1] = uint32_t(g.irange(0, int32_t(ht.lh(lod)) - 1));
                    v[2] = uint32_t(g.irange(0, int32_t(ht.dim == 2 ? std::max(1u, ht.d >> lod) : 1) - 1));
                    if (arr) v[x.t == TexTarget::k1DArray ? 1 : 2] = uint32_t(g.irange(0, int32_t(ht.d) - 1));
                    v[3] = lod;
                }
            };
            S::Module m = tex_module(S::Stage::kFragment, Op::kTxf, x.t, x.unit);
            m.code.back().src[1] = isrc(0, S::swz_rep(3));
            run_both("Txf " + tn, m, f, ++seed);
            S::Module mv = tex_module(S::Stage::kVertex, Op::kTxf, x.t, x.unit);
            mv.code.back().src[1] = isrc(0, S::swz_rep(3));
            f.out_tol = {bits, Tol{Cmp::kNone, 0}};
            run_both("Txf " + tn, mv, f, ++seed);
        }
        // Txs: the components the target defines
        Run s;
        s.tol = bits;
        s.custom = [=](Rng& g, uint32_t, uint32_t i, uint32_t v[4]) {
            if (i == 0) v[0] = uint32_t(g.irange(0, int32_t(texs[x.unit].levels) - 1));
        };
        const uint8_t smask = x.t == TexTarget::k1D ? 0x9 : x.t == TexTarget::k3D || x.t == TexTarget::k2DArray ? 0xf
                              : rc ? 0x3 : 0xb;
        s.out_mask = {smask};
        run_both("Txs " + tn, tex_module(S::Stage::kFragment, Op::kTxs, x.t, x.unit), s, ++seed);
    }
    // Cube maps: directions constant in a quad
    {
        Run r;
        r.tol = bits;
        r.custom = [](Rng& g, uint32_t l, uint32_t i, uint32_t v[4]) {
            static uint32_t dir[4];
            if (i == 0) {
                if (l % 4 == 0)
                    for (uint32_t c = 0; c < 3; ++c) dir[c] = fu(float(g.uni(-1, 1)));
                for (uint32_t c = 0; c < 3; ++c) v[c] = dir[c];
            }
            if (i == 1) v[0] = fu(float(g.irange(0, 3)) + 0.2f);
        };
        r.out_tol = {bits, bits};
        for (S::Stage st : {S::Stage::kVertex, S::Stage::kFragment}) {
            run_both("Tex cube", tex_module(st, Op::kTex, TexTarget::kCube, 2), r, ++seed);
            run_both("Txl cube", tex_module(st, Op::kTxl, TexTarget::kCube, 2), r, ++seed);
        }
        Run e;
        e.expect_decline = true;
        run_both("Txd cube declined", tex_module(S::Stage::kFragment, Op::kTxd, TexTarget::kCube, 2), e, ++seed);
        run_both("cube array declined", tex_module(S::Stage::kFragment, Op::kTex, TexTarget::kCubeArray, 2), e, ++seed);
    }
    // Derivatives of quad-affine data, partial write masks
    {
        Run r;
        r.tol = Tol{Cmp::kFloat, 0};
        r.gen = {Gen::kAffine, Gen::kAffine, Gen::kAffine};
        S::Src mods[3];
        mods[0].neg = true, mods[0].swizzle = S::swz(2, 0, 3, 1);
        run_both("Ddx", op_module(S::Stage::kFragment, Op::kDdx, 1, 0xd), r, ++seed);
        run_both("Ddy", op_module(S::Stage::kFragment, Op::kDdy, 1, 0xf, false, mods), r, ++seed);
    }
    // FS inputs: position, face, point coordinate, flat and linear inputs, two-sided color, depth and MRT outputs
    {
        S::Module m;
        m.stage = S::Stage::kFragment;
        const uint32_t pos = m.input(Sem::kFragCoord), face = m.input(Sem::kFrontFace);
        const uint32_t col = m.input(Sem::kColor, 0), flat = m.input(Sem::kGeneric, 3, S::Interp::kFlat);
        const uint32_t pc = m.input(Sem::kPointCoord), lin = m.input(Sem::kTexCoord, 1, S::Interp::kNoPerspective);
        const uint32_t o0 = m.output(Sem::kColor, 0), o1 = m.output(Sem::kColor, 2), od = m.output(Sem::kDepth);
        m.emit(Op::kMov, odst(o0), isrc(pos));
        m.emit(Op::kSel, odst(o1), isrc(face, S::swz_rep(0)), isrc(col), isrc(flat));
        m.emit(Op::kAdd, odst(o1, 0x8), isrc(pc, S::swz_rep(1)), isrc(lin, S::swz_rep(2)));
        m.emit(Op::kMov, odst(od, 1), isrc(pos, S::swz_rep(2)));
        Run r;
        r.tol = Tol{Cmp::kFloat, 0};
        run_both("FS inputs and outputs", m, r, ++seed);
        Run t = r;
        t.two_side = true;
        run_both("FS two-sided color", m, t, ++seed);
        S::Module c;
        c.stage = S::Stage::kFragment;
        c.color0_all = true;
        c.input(Sem::kGeneric, 0);
        c.emit(Op::kMov, odst(c.output(Sem::kColor, 0)), isrc(0));
        Run ca = r;
        ca.color_targets = 3;
        run_both("FS color0 to all targets", c, ca, ++seed);
        S::Module k;
        k.stage = S::Stage::kFragment;
        k.input(Sem::kGeneric, 0);
        k.emit(Op::kKill, {}, isrc(0, S::swz_rep(0)));
        Run kr = r;
        kr.gen = {Gen::kBool};
        run_both("FS kill without outputs", k, kr, ++seed);
    }
    // VS: vertex and instance ids, instanced attributes, point size, clip distances, outputs not written
    {
        S::Module m;
        m.stage = S::Stage::kVertex;
        const uint32_t a0 = m.input(Sem::kGeneric, 0), a3 = m.input(Sem::kGeneric, 3), a5 = m.input(Sem::kGeneric, 5);
        const uint32_t vid = m.input(Sem::kVertexId), iid = m.input(Sem::kInstanceId);
        const uint32_t p = m.output(Sem::kPosition), ps = m.output(Sem::kPointSize), cd = m.output(Sem::kClipDist, 0);
        const uint32_t g = m.output(Sem::kGeneric, 2), tc = m.output(Sem::kTexCoord, 0), un = m.output(Sem::kColor, 1);
        m.emit(Op::kMov, odst(p), isrc(a0));
        m.emit(Op::kMov, odst(ps, 1), isrc(a3, S::swz_rep(2)));
        m.emit(Op::kAdd, odst(cd), isrc(a0), isrc(a3));
        m.emit(Op::kMov, odst(g, 0x3), isrc(vid, S::swz_rep(0)));
        m.emit(Op::kMov, odst(g, 0xc), isrc(iid, S::swz_rep(0)));
        m.emit(Op::kMov, odst(tc), isrc(a5));
        m.emit(Op::kIf, {}, isrc(a3, S::swz_rep(0)));
        m.emit(Op::kMov, odst(un, 0x2), isrc(a5));
        m.emit(Op::kEndIf);
        Run r;
        r.tol = Tol{Cmp::kBits, 0};
        r.divisor = {0, 0, 0, 1, 0, 3};
        r.gen = {Gen::kFloat, Gen::kInt, Gen::kFloat};
        run_both("VS ids, instancing, point size, clip", m, r, ++seed);
    }
    // Declines
    {
        Run e;
        e.expect_decline = true;
        S::Module d = op_module(S::Stage::kFragment, Op::kMov, 1);
        d.code.back().op = Op::kDAdd;
        d.code.back().dst.mask = 1;
        d.code.back().src[1] = isrc(1);
        run_both("doubles declined", d, e, ++seed);
        S::Module g;
        g.stage = S::Stage::kFragment;
        g.input(Sem::kSampleId);
        g.emit(Op::kMov, odst(g.output(Sem::kColor, 0)), isrc(0));
        run_both("sample id declined", g, e, ++seed);
    }
}

// ---------------------------------------------------------------- GLSL frontend
bool glsl_program(const char* vs, const char* fs, S::glsl::Program& out) {
    S::glsl::Options opt;
    opt.max_version = 130;
    S::glsl::Shader v, f;
    if (!S::glsl::compile(S::Stage::kVertex, vs, strlen(vs), opt, v)) {
        printf("%s\n", v.log.data());
        return false;
    }
    if (!S::glsl::compile(S::Stage::kFragment, fs, strlen(fs), opt, f)) {
        printf("%s\n", f.log.data());
        return false;
    }
    if (!S::glsl::link(v, f, nullptr, 0, out)) {
        printf("%s\n", out.log.data());
        return false;
    }
    return true;
}

void glsl_cases() {
    uint32_t seed = 1300;
    struct G {
        const char* name;
        const char* vs;
        const char* fs;
        bool ints = false;
    } const gs[] = {
        {"glsl loop array",
         "#version 130\nin vec4 a; in vec4 b; out vec4 v; uniform vec4 k[8]; uniform int n;\n"
         "void main() { vec4 s = vec4(0.0); for (int i = 0; i < 8; ++i) { if (i >= n) break; if (i == 2) continue;\n"
         "  s += k[i] * a; } v = s; gl_Position = b; }\n",
         "#version 130\nin vec4 v; out vec4 c; uniform int m;\n"
         "void main() { float t[5]; for (int i = 0; i < 5; ++i) t[i] = v[i & 3] * float(i);\n"
         "  int j = int(abs(v.x)) % 7; c = vec4(t[j < 5 ? j : 0], t[(m & 3)], v.z, v.w); }\n"},
        {"glsl integers",
         "#version 130\nin ivec4 a; in vec4 p; flat out ivec4 v;\n"
         "void main() { ivec4 q = a / (a.yzwx | 1); v = q % 5 + (a << 3) - (a >> 2); gl_Position = p; }\n",
         "#version 130\nflat in ivec4 v; out vec4 c;\n"
         "void main() { if (v.x < 0) discard; c = vec4(v) * 0.25 + vec4(uvec4(v) / 3u); }\n", true},
        {"glsl discard in loop",
         "#version 130\nin vec4 a; out vec4 v; void main() { v = a; gl_Position = a; }\n",
         "#version 130\nin vec4 v; out vec4 c;\n"
         "void main() { float s = 0.0; for (int i = 0; i < 16; ++i) { s += v.x; if (s > 3.0) discard; if (s < -2.0) break; }\n"
         "  c = vec4(s, sin(v.y), pow(abs(v.z) + 0.5, 1.5), fract(v.w)); }\n"},
    };
    for (const G& g : gs) {
        S::glsl::Program p;
        ctx = g.name;
        if (!check(glsl_program(g.vs, g.fs, p), "GLSL compile")) continue;
        Run r;
        r.tol = Tol{Cmp::kRel, 1e-5};
        r.gen = {Gen::kFloat, Gen::kFloat, Gen::kFloat};
        if (g.ints) r.gen = {Gen::kInt, Gen::kFloat, Gen::kInt};
        run_both(std::string(g.name) + " vs", p.vs, r, ++seed);
        run_both(std::string(g.name) + " fs", p.fs, r, ++seed);
    }
}

// ---------------------------------------------------------------- the division sequence with a less exact reciprocal
void udiv_robustness() {
    ctx = "udiv sequence, reciprocal off by -4..4 ulp";
    Rng r(77);
    uint64_t bad = 0, n = 0;
    auto run = [&](uint32_t x, uint32_t y, int e) {
        const uint32_t y1 = std::max(y, 1u);
        float rc = 1.0f / float(y1);
        rc = uf(fu(rc) + uint32_t(e));
        const float m = rc * uf(0x4f7ffff0);
        uint32_t z = m >= 4294967296.0f ? 0xffffffffu : uint32_t(m);
        const uint32_t nz = uint32_t(-int64_t(y1)) * z;
        z += uint32_t((uint64_t(z) * nz) >> 32);
        uint32_t q = uint32_t((uint64_t(x) * z) >> 32), rm = x - q * y1;
        for (int i = 0; i < 2; ++i)
            if (rm >= y1) ++q, rm -= y1;
        ++n;
        if (y && (q != x / y || rm != x % y)) ++bad;
    };
    for (uint32_t i = 0; i < 2000000; ++i) {
        const uint32_t x = r.u32(), y = r.u32() >> (r.u32() % 32);
        run(x, y, int(i % 9) - 4);
    }
    for (uint32_t y = 1; y < 70000; ++y) run(0xffffffffu, y, int(y % 9) - 4), run(0xfffffffeu - y, y, 4);
    for (uint32_t s = 0; s < 32; ++s) run(0xffffffffu, 1u << s, 4), run(0xffffffffu, (1u << s) + 1, -4);
    check(bad == 0, std::to_string(bad) + " of " + std::to_string(n) + " wrong");
}

} // namespace

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    setup_textures();
    udiv_robustness();
    alu_cases();
    port_cases();
    cf_cases();
    rel_cases();
    tex_cases();
    glsl_cases();
    std::string missing;
    for (uint32_t i = 0; i < uint32_t(Op::kCount); ++i) {
        const Op op = Op(i);
        const S::OpClass c = S::op_info(op).cls;
        if (c == S::OpClass::kMem || c == S::OpClass::kD) continue;
        if (op == Op::kTg4 || op == Op::kLodq || op == Op::kBarrier || op == Op::kMemBar || op == Op::kEmit ||
            op == Op::kEndPrim || S::is_interp(op) || op == Op::kVoteAny || op == Op::kOrder || op == Op::kDemote ||
            op == Op::kNop)
            continue;
        if (!covered.count(op)) missing += std::string(" ") + S::op_info(op).name;
    }
    printf("coverage: %zu ops compared; not covered:%s\n", covered.size(), missing.empty() ? " none" : missing.c_str());
    printf("declines checked: %d\n", declined_ok);
    printf("COMPILE TEST %s (%d checks, %d failed)\n", failed ? "FAIL" : "PASS", checks, failed);
    return failed ? 1 : 0;
}
