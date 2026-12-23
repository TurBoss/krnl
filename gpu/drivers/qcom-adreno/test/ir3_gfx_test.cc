// Host test of the Adreno ir3 code generator: vertex and fragment shaders in the ir3 emulator and the IR interpreter
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Vertex shaders run with random attributes, fragment shaders with random barycentrics, varyings and system
// values; there is no rasterization. Both get the same texture model: the interpreter through the IR's texture
// semantics (ir.h), the emulator through the operand layout of the cat5 instructions as Mesa's emit_tex()
// builds it. Linked GLSL pairs also have to pass prog::emit. Usage: ir3_gfx_test [seed]

#include "core/shader/glsl.h"
#include "core/shader/interp.h"
#include "drivers/qcom-adreno/ir3_cg.h"
#include "drivers/qcom-adreno/test/ir3_emu.h"
#include "drivers/qcom-adreno/test/ir3_test_util.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace usr { // the allocator of gpu::Vec
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
} // namespace usr

namespace S = gpu::shader;
namespace ip = gpu::shader::interp;
namespace ir3 = fb::adreno::ir3;
namespace prog = fb::adreno::prog;
using S::Module;
using S::Op;
using S::Sem;
using S::Stage;
using S::TexTarget;

namespace {

using namespace ir3test;

float as_f(uint32_t u) { return std::bit_cast<float>(u); }
uint32_t as_u(float f) { return std::bit_cast<uint32_t>(f); }
uint64_t mix(uint64_t x) {
    x ^= x >> 33, x *= 0xff51afd7ed558ccdull, x ^= x >> 33, x *= 0xc4ceb9fe1a85ec53ull, x ^= x >> 33;
    return x;
}
uint32_t top_bit(uint32_t m) { return m ? 32 - static_cast<uint32_t>(__builtin_clz(m)) : 0; }

// Texture model ---------------------------------------------------------------------------------------

struct Shape {
    uint32_t dims;
    bool array, shadow, cube, ms, buffer, rect;
};
Shape shape(TexTarget t) {
    switch (t) {
    case TexTarget::k1D: return {1, false, false, false, false, false, false};
    case TexTarget::k2D: return {2, false, false, false, false, false, false};
    case TexTarget::kRect: return {2, false, false, false, false, false, true};
    case TexTarget::k3D: return {3, false, false, false, false, false, false};
    case TexTarget::kCube: return {3, false, false, true, false, false, false};
    case TexTarget::k1DArray: return {1, true, false, false, false, false, false};
    case TexTarget::k2DArray: return {2, true, false, false, false, false, false};
    case TexTarget::kCubeArray: return {3, true, false, true, false, false, false};
    case TexTarget::kShadow1D: return {1, false, true, false, false, false, false};
    case TexTarget::kShadow2D: return {2, false, true, false, false, false, false};
    case TexTarget::kShadowRect: return {2, false, true, false, false, false, true};
    case TexTarget::kShadowCube: return {3, false, true, true, false, false, false};
    case TexTarget::kShadow2DArray: return {2, true, true, false, false, false, false};
    case TexTarget::kShadow1DArray: return {1, true, true, false, false, false, false};
    case TexTarget::kShadowCubeArray: return {3, true, true, true, false, false, false};
    case TexTarget::k2DMS: return {2, false, false, false, true, false, false};
    case TexTarget::k2DMSArray: return {2, true, false, false, true, false, false};
    case TexTarget::kBuffer: return {1, false, false, false, false, true, false};
    }
    return {2, false, false, false, false, false, false};
}

// d: depth of 3D textures, layers of arrays, cubes of cube arrays
struct Unit {
    bool used = false;
    TexTarget target = TexTarget::k2D;
    S::TexRet ret = S::TexRet::kFloat;
    uint32_t w = 1, h = 1, d = 1, levels = 1, samples = 1;
    uint64_t seed = 0;
};

uint32_t mip(uint32_t v, uint32_t l) { return std::max(1u, v >> l); }

struct Extent {
    uint32_t w, h, d; // d: depth slices or layers (faces for cube maps)
};
Extent extent(const Unit& u, uint32_t level) {
    const Shape s = shape(u.target);
    Extent e{mip(u.w, level), s.dims >= 2 || s.cube ? mip(u.h, level) : 1, 1};
    if (u.target == TexTarget::k3D) e.d = mip(u.d, level);
    else if (s.cube) e.d = 6 * (s.array ? u.d : 1);
    else if (s.array) e.d = u.d;
    return e;
}

void texel(const Unit& u, uint32_t level, uint32_t x, uint32_t y, uint32_t z, uint32_t smp, uint32_t out[4]) {
    for (uint32_t c = 0; c < 4; ++c) {
        const uint64_t h = mix(u.seed ^ (uint64_t{level} << 56) ^ (uint64_t{x} << 40) ^ (uint64_t{y} << 24) ^ (uint64_t{z} << 8) ^
                               (uint64_t{smp} << 4) ^ c);
        if (u.ret == S::TexRet::kFloat) out[c] = as_u(static_cast<float>(h & 255) / 256.0f);
        else if (u.ret == S::TexRet::kInt) out[c] = static_cast<uint32_t>(static_cast<int32_t>(h & 0xffff) - 0x8000);
        else out[c] = static_cast<uint32_t>(h & 0xffff);
    }
}

int32_t ifloor(float v) {
    if (!(v > -1e6f)) return -1000000;
    if (v > 1e6f) return 1000000;
    return static_cast<int32_t>(std::floor(v));
}
uint32_t clampi(int32_t v, uint32_t n) { return v < 0 ? 0 : static_cast<uint32_t>(v) >= n ? n - 1 : static_cast<uint32_t>(v); }

// Cube face and its coordinates in [0, 1] (GL 4.6 table 8.19)
uint32_t cube_face(const float c[3], float& s, float& t) {
    const float ax = std::fabs(c[0]), ay = std::fabs(c[1]), az = std::fabs(c[2]);
    uint32_t f;
    float sc, tc, ma;
    if (ax >= ay && ax >= az) f = c[0] >= 0 ? 0 : 1, ma = ax, sc = c[0] >= 0 ? -c[2] : c[2], tc = -c[1];
    else if (ay >= az) f = c[1] >= 0 ? 2 : 3, ma = ay, sc = c[0], tc = c[1] >= 0 ? c[2] : -c[2];
    else f = c[2] >= 0 ? 4 : 5, ma = az, sc = c[2] >= 0 ? c[0] : -c[0], tc = -c[1];
    if (!(ma > 0)) ma = 1;
    s = (sc / ma + 1) * 0.5f, t = (tc / ma + 1) * 0.5f;
    return f;
}

// Nearest texel of a level with clamp to edge; shadow targets give (ref <= texel, 0, 0, 1)
void sample_level(const Unit& u, uint32_t level, const float c[3], uint32_t layer, const int8_t off[3], float ref, uint32_t out[4]) {
    const Shape sh = shape(u.target);
    const Extent e = extent(u, level);
    float s = c[0], t = sh.dims >= 2 ? c[1] : 0, r = sh.dims >= 3 ? c[2] : 0;
    uint32_t z = 0;
    if (sh.cube) {
        const uint32_t f = cube_face(c, s, t);
        z = clampi(static_cast<int32_t>(layer), sh.array ? u.d : 1) * 6 + f;
    } else if (u.target == TexTarget::k3D) {
        z = clampi(ifloor(r * static_cast<float>(e.d)) + off[2], e.d);
    } else if (sh.array) {
        z = clampi(static_cast<int32_t>(layer), e.d);
    }
    const uint32_t x = clampi(ifloor(sh.rect ? s : s * static_cast<float>(e.w)) + (sh.cube ? 0 : off[0]), e.w);
    const uint32_t y = sh.dims >= 2 || sh.cube ? clampi(ifloor(sh.rect ? t : t * static_cast<float>(e.h)) + (sh.cube ? 0 : off[1]), e.h) : 0;
    texel(u, level, x, y, z, 0, out);
    if (sh.shadow) {
        out[0] = as_u(ref <= as_f(out[0]) ? 1.0f : 0.0f);
        out[1] = out[2] = 0, out[3] = as_u(1.0f);
    }
}

// The base level footprint of a bilinear lookup: texels (i0,j1), (i1,j1), (i1,j0), (i0,j0)
void gather(const Unit& u, const float c[3], uint32_t layer, const int8_t off[3], uint32_t comp, float ref, uint32_t out[4]) {
    const Shape sh = shape(u.target);
    const Extent e = extent(u, 0);
    float s = c[0], t = c[1];
    uint32_t z = 0;
    if (sh.cube) z = clampi(static_cast<int32_t>(layer), sh.array ? u.d : 1) * 6 + cube_face(c, s, t);
    else if (sh.array) z = clampi(static_cast<int32_t>(layer), e.d);
    const int32_t i0 = ifloor((sh.rect ? s : s * static_cast<float>(e.w)) - 0.5f) + (sh.cube ? 0 : off[0]);
    const int32_t j0 = ifloor((sh.rect ? t : t * static_cast<float>(e.h)) - 0.5f) + (sh.cube ? 0 : off[1]);
    const int32_t xi[4] = {i0, i0 + 1, i0 + 1, i0}, yj[4] = {j0 + 1, j0 + 1, j0, j0};
    for (uint32_t k = 0; k < 4; ++k) {
        uint32_t v[4];
        texel(u, 0, clampi(xi[k], e.w), clampi(yj[k], e.h), z, 0, v);
        out[k] = sh.shadow ? as_u(ref <= as_f(v[0]) ? 1.0f : 0.0f) : v[comp];
    }
}

// Level of detail from coordinate differences scaled to texels of the base level
float lod_from(const Unit& u, const float dx[3], const float dy[3]) {
    const Shape sh = shape(u.target);
    const float size[3] = {sh.rect ? 1.0f : static_cast<float>(u.w), sh.rect ? 1.0f : static_cast<float>(u.h), static_cast<float>(u.d)};
    const uint32_t n = sh.cube ? 3 : sh.dims;
    float x = 0, y = 0;
    for (uint32_t k = 0; k < n; ++k) {
        const float s = sh.cube ? static_cast<float>(u.w) : size[k];
        x += dx[k] * s * dx[k] * s, y += dy[k] * s * dy[k] * s;
    }
    const float rho2 = std::max(x, y);
    if (!(rho2 > 1e-20f)) return -64.0f;
    return std::clamp(0.5f * std::log2(rho2), -64.0f, 64.0f);
}
// Differences of lane 0 to lanes 1 and 2 of a quad
float lod_quad(const Unit& u, const float c[4][3]) {
    float dx[3], dy[3];
    for (uint32_t k = 0; k < 3; ++k) dx[k] = c[1][k] - c[0][k], dy[k] = c[2][k] - c[0][k];
    return lod_from(u, dx, dy);
}
// Nearest mipmap
uint32_t level_of(const Unit& u, float lod) {
    if (!(lod > 0.5f)) return 0;
    return std::min(u.levels - 1, static_cast<uint32_t>(std::floor(lod + 0.5f)));
}
uint32_t layer_of(float l) { return static_cast<uint32_t>(std::floor(std::clamp(l, 0.0f, 16777216.0f))); }

void fetch(const Unit& u, int32_t level, int32_t x, int32_t y, int32_t z, uint32_t smp, uint32_t out[4]) {
    out[0] = out[1] = out[2] = out[3] = 0;
    if (level < 0 || static_cast<uint32_t>(level) >= u.levels || smp >= u.samples) return;
    const Extent e = extent(u, static_cast<uint32_t>(level));
    if (x < 0 || y < 0 || z < 0 || static_cast<uint32_t>(x) >= e.w || static_cast<uint32_t>(y) >= e.h || static_cast<uint32_t>(z) >= e.d) return;
    texel(u, static_cast<uint32_t>(level), static_cast<uint32_t>(x), static_cast<uint32_t>(y), static_cast<uint32_t>(z), smp, out);
}

struct Model {
    std::vector<Unit> units = std::vector<Unit>(16);
};

// The IR side: TexFn of the interpreter --------------------------------------------------------------

void ref_tex(void* user, const ip::TexReq& q) {
    const Model& md = *static_cast<const Model*>(user);
    const Unit& u = md.units[q.unit];
    const Shape sh = shape(q.target);
    const int8_t* off = q.offset;
    static const int8_t kNone[3] = {0, 0, 0};
    if (!off) off = kNone;
    const uint32_t layer_c = sh.dims, ref_c = sh.dims + (sh.array ? 1 : 0);
    const bool cube_s1 = q.target == TexTarget::kShadowCubeArray;
    auto f = [&](uint32_t k, uint32_t c, uint32_t l) { return as_f(q.src[k]->v[c][l]); };
    auto iv = [&](uint32_t k, uint32_t c, uint32_t l) { return static_cast<int32_t>(q.src[k]->v[c][l]); };
    float co[4][3] = {};
    for (uint32_t l = 0; l < 4; ++l)
        for (uint32_t k = 0; k < sh.dims; ++k) co[l][k] = q.op == Op::kTxp ? f(0, k, l) / f(0, 3, l) : f(0, k, l);
    for (uint32_t l = 0; l < 4; ++l) {
        if (!(q.lanes >> l & 1)) continue;
        uint32_t r[4] = {0, 0, 0, 0};
        if (q.op == Op::kTxs) {
            const int32_t lod = iv(0, 0, l);
            if (lod >= 0 && static_cast<uint32_t>(lod) < u.levels) {
                const Extent e = extent(u, static_cast<uint32_t>(lod));
                r[0] = e.w, r[3] = u.levels;
                if (q.target == TexTarget::k1DArray || q.target == TexTarget::kShadow1DArray) r[1] = u.d;
                else if (sh.dims >= 2 || sh.cube) r[1] = e.h;
                if (q.target == TexTarget::k3D) r[2] = e.d;
                else if (sh.array && sh.dims >= 2) r[2] = u.d;
                if (sh.buffer) r[1] = 0;
            }
        } else if (q.op == Op::kTxf) {
            const int32_t x = iv(0, 0, l) + off[0], y = sh.dims >= 2 ? iv(0, 1, l) + off[1] : 0;
            const int32_t z = q.target == TexTarget::k3D ? iv(0, 2, l) + off[2] : sh.array ? iv(0, layer_c, l) : 0;
            fetch(u, sh.ms ? 0 : iv(1, 0, l), x, y, z, sh.ms ? static_cast<uint32_t>(iv(1, 0, l)) : 0, r);
        } else {
            const uint32_t layer = sh.array ? layer_of(f(0, layer_c, l) + 0.5f) : 0;
            float ref = 0;
            if (sh.shadow) ref = cube_s1 ? f(1, 1, l) : ref_c == 3 || q.op != Op::kTxp ? f(0, ref_c, l) : f(0, ref_c, l) / f(0, 3, l);
            float lod = 0;
            if (q.op == Op::kTex || q.op == Op::kTxp || q.op == Op::kTxb || q.op == Op::kLodq) lod = q.quad ? lod_quad(u, co) : 0;
            if (q.op == Op::kTxb) lod += f(1, 0, l);
            if (q.op == Op::kTxl) lod = f(1, 0, l);
            if (q.op == Op::kTxd) {
                float dx[3] = {}, dy[3] = {};
                for (uint32_t k = 0; k < sh.dims; ++k) dx[k] = f(1, k, l), dy[k] = f(2, k, l);
                lod = lod_from(u, dx, dy);
            }
            if (q.op == Op::kLodq) {
                r[0] = as_u(std::clamp(lod, 0.0f, static_cast<float>(u.levels - 1))), r[1] = as_u(lod);
            } else if (q.op == Op::kTg4) {
                gather(u, co[l], layer, off, cube_s1 ? 0 : static_cast<uint32_t>(iv(1, 0, l)) & 3, ref, r);
            } else {
                sample_level(u, level_of(u, lod), co[l], layer, off, ref, r);
            }
        }
        for (uint32_t c = 0; c < 4; ++c) q.dst->v[c][l] = r[c];
    }
}

// The hardware side: cat5 operands of the emulator ---------------------------------------------------

bool hw_tex(const Model& md, const ir3emu::TexCall& c, const ir3emu::TexRead& rd, uint32_t out[4], std::string& err) {
    using ir3::Op;
    using ir3::Type;
    if (c.tex >= md.units.size() || !md.units[c.tex].used) return err = "texture " + std::to_string(c.tex) + " not bound", false;
    const Unit& u = md.units[c.tex];
    const Shape sh = shape(u.target);
    const bool sizeq = c.op == Op::kGetsize || c.op == Op::kGetinfo || c.op == Op::kGetbuf;
    if (!sizeq && c.samp != c.tex) return err = "sampler and texture differ", false;
    if (c.op != Op::kGetinfo && c.op != Op::kGetbuf && c.is3d != (sh.dims == 3)) return err = "3d flag", false;
    if (c.op != Op::kGetinfo && c.op != Op::kGetbuf && c.a != (sh.array && c.op != Op::kGetlod)) return err = "array flag", false;
    const Type want = sizeq ? Type::kU32 : c.op == Op::kGetlod ? Type::kS32 : sh.shadow || u.ret == S::TexRet::kFloat ? Type::kF32
                    : u.ret == S::TexRet::kInt ? Type::kS32 : Type::kU32;
    if (c.type != want) return err = "result type", false;
    const uint32_t L = c.lane;
    auto fl = [&](uint32_t k, uint32_t i, uint32_t q) { return as_f(rd(k, i, q)); };
    auto in = [&](uint32_t k, uint32_t i) { return static_cast<int32_t>(rd(k, i, L)); };
    if (c.op == Op::kGetsize) {
        const int32_t lod = in(0, 0);
        if (lod < 0 || static_cast<uint32_t>(lod) >= u.levels) return err = "getsize lod out of range", false;
        const Extent e = extent(u, static_cast<uint32_t>(lod));
        out[0] = e.w, out[1] = e.h, out[2] = u.target == TexTarget::k3D ? e.d : 1, out[3] = sh.array ? u.d : 1;
        return true;
    }
    if (c.op == Op::kGetinfo) return out[2] = u.levels, true;
    if (c.op == Op::kGetbuf) return out[0] = u.w, true;
    // Offsets and the lod or bias in the second source
    int8_t off[3] = {0, 0, 0};
    uint32_t k1 = 0;
    const uint32_t axes = S::offset_axes(u.target);
    if (c.o) {
        if (!axes) return err = "offsets on a target without them", false;
        for (uint32_t a = 0; a < axes; ++a) off[a] = static_cast<int8_t>(in(1, k1++));
        if (axes < 2 && in(1, k1++) != 0) return err = "offset padding", false;
    }
    const bool fetchop = c.op == Op::kIsam || c.op == Op::kIsaml || c.op == Op::kIsamm;
    if (fetchop) {
        uint32_t k = 0;
        const int32_t x = in(0, k++) + off[0];
        int32_t y = 0, z = 0;
        if (sh.dims >= 2) y = in(0, k++) + off[1];
        else if (in(0, k++) != 0) return err = "1D fetch padding", false;
        if (u.target == TexTarget::k3D) z = in(0, k++) + off[2];
        if (sh.array) z = in(0, k++);
        uint32_t smp = 0;
        int32_t lod = 0;
        if (c.op == Op::kIsamm) {
            if (!sh.ms) return err = "isamm on a single sample texture", false;
            smp = static_cast<uint32_t>(in(0, k++));
        } else if (sh.ms) {
            return err = "isam on a multisampled texture", false;
        }
        if (c.op == Op::kIsaml) lod = in(1, k1++);
        fetch(u, lod, x, y, z, smp, out);
        return true;
    }
    if (sh.ms || sh.buffer) return err = "sampling a multisampled or buffer texture", false;
    // Coordinates of every lane of the quad, for implicit derivatives
    float co[4][3] = {};
    for (uint32_t q = 0; q < 4; ++q)
        for (uint32_t i = 0; i < sh.dims; ++i) co[q][i] = fl(0, i, c.quad ? q : L);
    uint32_t k = sh.dims;
    if (sh.dims == 1 && rd(0, k++, L) != as_u(0.5f)) return err = "1D coordinate padding", false;
    float ref = 0;
    if (sh.shadow && c.op != Op::kGetlod) ref = fl(0, k++, L);
    uint32_t layer = 0;
    if (sh.array && c.op != Op::kGetlod) layer = layer_of(fl(0, k++, L));
    float lod = 0;
    switch (c.op) {
    case Op::kSam: case Op::kGetlod: case Op::kSamb:
        if (!c.quad) return err = "implicit derivatives outside of a fragment quad", false;
        lod = lod_quad(u, co);
        if (c.op == Op::kSamb) lod += fl(1, k1++, L);
        break;
    case Op::kSaml: lod = fl(1, k1++, L); break;
    case Op::kSamgq: {
        if (k > 4) return err = "samgq coordinates beyond the gradients", false;
        for (; k < 4; ++k)
            if (rd(0, k, L) != 0) return err = "samgq padding", false;
        float dx[3] = {}, dy[3] = {};
        for (float* g : {dx, dy}) {
            for (uint32_t i = 0; i < sh.dims; ++i) g[i] = fl(0, k++, L);
            if (sh.dims < 2 && rd(0, k++, L) != 0) return err = "samgq gradient padding", false;
        }
        lod = lod_from(u, dx, dy);
        break;
    }
    case Op::kGather4r: case Op::kGather4g: case Op::kGather4b: case Op::kGather4a: break;
    default: return err = "operation not modelled", false;
    }
    if (c.op == Op::kGetlod) {
        // 4.8 fixed point
        out[0] = static_cast<uint32_t>(static_cast<int32_t>(std::lround(std::clamp(lod, 0.0f, static_cast<float>(u.levels - 1)) * 256.0f)));
        out[1] = static_cast<uint32_t>(static_cast<int32_t>(std::lround(lod * 256.0f)));
        return true;
    }
    if (c.op >= Op::kGather4r && c.op <= Op::kGather4a) {
        gather(u, co[L], layer, off, static_cast<uint32_t>(c.op) - static_cast<uint32_t>(Op::kGather4r), ref, out);
        return true;
    }
    sample_level(u, level_of(u, lod), co[L], layer, off, ref, out);
    return true;
}

// Cases ------------------------------------------------------------------------------------------------

struct Case {
    std::string name;
    std::string vs, fs;                    // a GLSL pair: both stages run, prog::emit links them
    std::function<void(Module&)> build;    // or one module of the stage it sets
    Tol tol;
    float lodq_tol = 0;                    // LOD query results are 4.8 fixed point in hardware
    const char* expect_fail = nullptr;
    float attr_range = 4.0f;
    // Attribute 0 between texel boundaries of every size up to 12 (odd multiples of 1/55440): the SFU error of
    // rcp must not move a projected nearest lookup to the next texel
    bool grid = false;
};

S::glsl::Options glsl_options() {
    S::glsl::Options o;
    o.max_version = 430;
    o.instancing = o.texture_array = o.texture_ms = o.uniform_blocks = o.texture_lod = o.texture_gather = o.cube_array = true;
    o.sample_shading = o.derivative_control = o.tex_offsets = o.gpu_shader5 = true;
    o.max_cull_distances = 8, o.max_dual_source_draw_buffers = 1, o.max_viewports = 16, o.vertex_layer = true;
    return o;
}

bool glsl_pair(const Case& cs, Module& vs, Module& fs, std::string& err) {
    const S::glsl::Options opt = glsl_options();
    auto v = std::make_unique<S::glsl::Shader>(), f = std::make_unique<S::glsl::Shader>();
    auto p = std::make_unique<S::glsl::Program>();
    const std::string vsrc = "#version 430\n" + cs.vs, fsrc = "#version 430\n" + cs.fs;
    if (!S::glsl::compile(Stage::kVertex, vsrc.data(), vsrc.size(), opt, *v)) return err = std::string("vs: ") + (v->log.data() ? v->log.data() : "?"), false;
    if (!S::glsl::compile(Stage::kFragment, fsrc.data(), fsrc.size(), opt, *f)) return err = std::string("fs: ") + (f->log.data() ? f->log.data() : "?"), false;
    if (!S::glsl::link(*v, *f, nullptr, 0, *p)) return err = std::string("link: ") + (p->log.data() ? p->log.data() : "?"), false;
    if (!vs.copy_header(p->vs) || !vs.code.copy_from(p->vs.code) || !fs.copy_header(p->fs) || !fs.code.copy_from(p->fs.code))
        return err = "out of memory", false;
    return true;
}

// Random textures for the samplers of a module
void make_units(const Module& m, std::mt19937& rng, Model& md) {
    for (const S::Sampler& s : m.samplers) {
        Unit& u = md.units[s.unit];
        u.used = true, u.target = s.target, u.ret = s.ret, u.seed = rng();
        const Shape sh = shape(s.target);
        u.w = 1 + rng() % 12, u.h = sh.dims >= 2 ? 1 + rng() % 12 : 1, u.d = 1 + rng() % 5;
        if (s.target == TexTarget::k3D) u.d = 1 + rng() % 9;
        if (sh.cube) u.h = u.w;
        if (sh.buffer) u.w = 1 + rng() % 60, u.d = 1;
        if (!sh.array && s.target != TexTarget::k3D) u.d = 1;
        uint32_t maxl = 1;
        while ((std::max({u.w, u.h, s.target == TexTarget::k3D ? u.d : 1u}) >> maxl) && maxl < 8) ++maxl;
        u.levels = sh.ms || sh.buffer || sh.rect ? 1 : 1 + rng() % maxl;
        u.samples = sh.ms ? 4 : 1;
    }
}

const prog::VsOutput* find_output(const ir3::Compiled& c, uint8_t slot) {
    for (const prog::VsOutput& o : c.outputs)
        if (o.slot == slot) return &o;
    return nullptr;
}

struct Fixed {
    ir3::Compiled c[2]; // a7xx, a6xx
};

std::string tagged(const std::string& t, ir3::Gen g) { return t + (g == ir3::Gen::kA7xx ? " a7xx" : " a6xx"); }

// Compiles for both generations and checks the encoding; false when the module is (expected to be) refused
bool compile_both(const Case& cs, const Module& m, const std::string& tag, Fixed& out) {
    bool all = true;
    for (uint32_t gi = 0; gi < 2; ++gi) {
        const ir3::Gen gen = gi ? ir3::Gen::kA6xx : ir3::Gen::kA7xx;
        const std::string gt = tagged(tag, gen);
        ir3::Compiled& c = out.c[gi];
        const char* e = nullptr;
        const bool ok = ir3::compile(m, gen, c, &e);
        if (cs.expect_fail) {
            check(!ok && e && std::strstr(e, cs.expect_fail), gt + ": expected failure '" + cs.expect_fail + "', got " + (ok ? "success" : e ? e : "?"));
            all = false;
            continue;
        }
        check(ok, gt + ": compile: " + (e ? e : "?"));
        if (!ok) {
            all = false;
            continue;
        }
        const char* dump = std::getenv("IR3_DUMP");
        if (dump && std::strstr(gt.c_str(), dump))
            std::printf("== %s: %u instrs, %u regs, branchstack %u, constlen %u\n%s", gt.c_str(), c.instrs, c.prog.full_regs, c.prog.branchstack,
                        c.prog.constlen, disasm(c, gen).c_str());
        check(c.words.size() == size_t{c.prog.instrlen} * fb::adreno::cs::kInstrUnit * 2, gt + ": padding");
    }
    return all;
}

std::vector<uint32_t> cbuf_words(const Module& m, std::mt19937& rng, uint16_t binding) {
    std::vector<uint32_t> w;
    for (const S::ConstBuf& b : m.cbufs)
        if (b.binding == binding) w.resize(size_t{b.vec4s} * 4);
    for (uint32_t& x : w) x = rfloat(rng, 4.0f);
    return w;
}

// The constants of fill_consts() from the same buffer contents the interpreter gets
std::vector<uint32_t> const_file(const ir3::Compiled& c, const std::vector<std::vector<uint32_t>>& cb, const std::string& gt,
                                 float coord_scale = 1.0f, float coord_offset = 0.0f) {
    std::vector<const uint8_t*> ptr(c.cbufs.size());
    std::vector<uint32_t> bytes(c.cbufs.size());
    for (size_t i = 0; i < c.cbufs.size(); ++i)
        ptr[i] = reinterpret_cast<const uint8_t*>(cb[c.cbufs[i].binding].data()), bytes[i] = static_cast<uint32_t>(cb[c.cbufs[i].binding].size() * 4);
    ir3::ConstInputs ci;
    ci.cbuf = ptr.data(), ci.cbuf_bytes = bytes.data();
    ci.coord_scale = coord_scale, ci.coord_offset = coord_offset;
    gpu::Vec<uint32_t> consts;
    check(ir3::fill_consts(c, ci, consts), gt + ": fill_consts");
    std::vector<uint32_t> cw(consts.data(), consts.data() + consts.size());
    cw.resize(size_t{c.prog.constlen} * 4, 0xdeadbeefu);
    return cw;
}

bool load(ir3emu::Emu& emu, const ir3::Compiled& c, ir3::Gen gen, const std::string& gt) {
    std::string err;
    const bool ok = emu.load(c.words.data(), c.words.size() / 2, gen, err);
    check(ok, gt + ": decode: " + err);
    for (const ir3::Instr& in : emu.code()) {
        gpu::Vec<char> t;
        check(ir3::disasm(in, gen, t), gt + ": disassembly of " + ir3::op_name(in.op));
    }
    return ok;
}

void stats(const ir3emu::Stats& st, uint32_t n) {
    invocations += n, emu_instrs += st.instrs, divergent += st.divergent;
    max_parked = std::max(max_parked, st.max_parked);
}

void compare(const std::string& what, uint32_t got, uint32_t want, const Tol& t, uint32_t& bad, std::string& first) {
    ++checks;
    if (same(got, want, t)) return;
    if (!bad++) {
        char b[160];
        std::snprintf(b, sizeof b, "%s: %08x (%g), want %08x (%g)", what.c_str(), got, as_f(got), want, as_f(want));
        first = b;
    }
}

// Vertex shaders -----------------------------------------------------------------------------------------

void run_vs(const Case& cs, const Module& m, const std::string& tag, const Fixed& fx, std::mt19937& rng) {
    Model md;
    make_units(m, rng, md);
    std::vector<std::vector<uint32_t>> cb(65536 > 0 ? 16 : 0);
    for (const S::ConstBuf& b : m.cbufs)
        if (b.binding < cb.size()) cb[b.binding] = cbuf_words(m, rng, b.binding);
    for (uint32_t n : {1u, 13u, 64u, 100u}) {
        const std::string t = tag + " vs n" + std::to_string(n);
        const uint32_t ni = static_cast<uint32_t>(m.inputs.size()), no = static_cast<uint32_t>(m.outputs.size());
        std::vector<uint32_t> in(size_t{n} * ni * 4), want(size_t{n} * no * 4);
        const uint32_t base_instance = rng() % 3;
        for (uint32_t v = 0; v < n; ++v)
            for (uint32_t i = 0; i < ni; ++i)
                for (uint32_t c = 0; c < 4; ++c) {
                    uint32_t x = rfloat(rng, cs.attr_range);
                    if (cs.grid && i == 0) x = as_u(static_cast<float>(2 * static_cast<int32_t>(rng() % 41580) - 13860 + 1) / 55440.0f);
                    if (m.inputs[i].sem == Sem::kVertexId) x = v * 3 + 7;
                    if (m.inputs[i].sem == Sem::kInstanceId) x = v / 5 + base_instance;
                    in[(size_t{v} * ni + i) * 4 + c] = x;
                }
        // Reference
        ip::Program* p = ip::create(m);
        check(p != nullptr, t + ": interp create");
        if (!p) return;
        ip::Machine mach;
        bool ok = true;
        for (uint32_t v0 = 0; v0 < n && ok; v0 += 4) {
            ok = mach.bind(p);
            for (const S::ConstBuf& b : m.cbufs)
                mach.set_cbuf(b.binding, reinterpret_cast<const uint8_t*>(cb[b.binding].data()), cb[b.binding].size() * 4);
            mach.set_tex(ref_tex, &md);
            uint32_t mask = 0;
            for (uint32_t l = 0; l < 4; ++l) {
                const uint32_t v = std::min(v0 + l, n - 1);
                if (v0 + l < n) mask |= 1u << l;
                for (uint32_t i = 0; i < ni; ++i)
                    for (uint32_t c = 0; c < 4; ++c) mach.in(i)->v[c][l] = in[(size_t{v} * ni + i) * 4 + c];
            }
            ok = ok && mach.run(mask, false) == mask;
            for (uint32_t l = 0; l < 4 && v0 + l < n; ++l)
                for (uint32_t o = 0; o < no; ++o)
                    for (uint32_t c = 0; c < 4; ++c) want[(size_t{v0 + l} * no + o) * 4 + c] = mach.out(o)->v[c][l];
        }
        ip::destroy(p);
        check(ok, t + ": reference did not complete");
        if (!ok) return;
        for (uint32_t gi = 0; gi < 2; ++gi) {
            const ir3::Gen gen = gi ? ir3::Gen::kA6xx : ir3::Gen::kA7xx;
            const std::string gt = tagged(t, gen);
            const ir3::Compiled& c = fx.c[gi];
            ir3emu::Emu emu;
            if (!load(emu, c, gen, gt)) continue;
            const std::vector<uint32_t> cw = const_file(c, cb, gt);
            // Registers of every output component, as prog::emit names them
            std::vector<uint32_t> reg(size_t{no} * 4, ~0u);
            uint32_t nclip = 0;
            for (const S::Io& io : m.outputs)
                if (io.sem == Sem::kClipDist) nclip = std::max(nclip, 4u * io.index + top_bit(io.mask & 0xf));
            check(c.vs.clip_mask == (1u << nclip) - 1, gt + ": clip mask");
            for (uint32_t o = 0; o < no; ++o) {
                const S::Io& io = m.outputs[o];
                for (uint32_t k = 0; k < 4; ++k) {
                    if (!(io.mask >> k & 1)) continue;
                    uint32_t r = ~0u;
                    if (io.sem == Sem::kPosition) r = c.vs.position + k;
                    else if (io.sem == Sem::kPointSize && k == 0) r = c.vs.point_size;
                    else if (io.sem == Sem::kClipDist || io.sem == Sem::kCullDist) {
                        const uint32_t d = (io.sem == Sem::kCullDist ? nclip : 0) + 4 * io.index + k;
                        r = d < 4 ? c.vs.clip0 + d : c.vs.clip1 + d - 4;
                    } else if (const prog::VsOutput* vo = find_output(c, ir3::varying_slot(io.sem, io.index))) {
                        r = vo->reg + k;
                    }
                    if (io.sem == Sem::kLayer && k == 0) check(c.vs.layer != prog::kNoReg, gt + ": layer register");
                    if (io.sem == Sem::kViewport && k == 0) check(c.vs.viewport != prog::kNoReg, gt + ": viewport register");
                    check(r < 0xfc, gt + ": no register for output " + std::to_string(o) + "." + "xyzw"[k]);
                    reg[o * 4 + k] = r;
                }
            }
            // Vertex fetch layout
            for (const fb::adreno::vfd::Input& a : c.attribs) check(a.mask && a.regid + top_bit(a.mask) <= c.prog.full_regs * 4, gt + ": attribute registers");
            std::vector<uint32_t> regs(size_t{n} * ir3emu::kScalars);
            ir3emu::Group g;
            g.stage = ir3emu::Stage::kVertex, g.count = n;
            g.consts = &cw, g.constlen = c.prog.constlen, g.full_regs = c.prog.full_regs, g.branchstack = c.prog.branchstack;
            g.seed = rng(), g.out_regs = &regs;
            for (uint32_t r : reg)
                if (r < 0xfc) g.end_regs.push_back(r);
            g.init = [&](uint32_t v, uint32_t* rf) {
                for (uint32_t i = 0; i < ni; ++i) {
                    const S::Io& io = m.inputs[i];
                    if (io.sem == Sem::kVertexId) rf[c.vs.vertex_id] = in[(size_t{v} * ni + i) * 4];
                    if (io.sem == Sem::kInstanceId) rf[c.vs.instance_id] = in[(size_t{v} * ni + i) * 4];
                    if (io.sem != Sem::kGeneric) continue;
                    for (const fb::adreno::vfd::Input& a : c.attribs)
                        if (a.location == io.index)
                            for (uint32_t k = 0; k < 4; ++k)
                                if (a.mask >> k & 1) rf[a.regid + k] = in[(size_t{v} * ni + i) * 4 + k];
                }
            };
            g.tex = [&](const ir3emu::TexCall& tc, const ir3emu::TexRead& rd, uint32_t out[4], std::string& e) { return hw_tex(md, tc, rd, out, e); };
            ir3emu::Stats st;
            std::string err;
            const bool run_ok = emu.run(g, st, err);
            check(run_ok, gt + ": emulation: " + err);
            if (!run_ok) {
                if (!std::getenv("IR3_DUMP")) std::printf("%s", disasm(c, gen).c_str());
                continue;
            }
            stats(st, n);
            uint32_t bad = 0;
            std::string first;
            for (uint32_t v = 0; v < n; ++v)
                for (uint32_t o = 0; o < no; ++o)
                    for (uint32_t k = 0; k < 4; ++k)
                        if (reg[o * 4 + k] < 0xfc)
                            compare("vertex " + std::to_string(v) + " output " + std::to_string(o) + "." + "xyzw"[k],
                                    regs[size_t{v} * ir3emu::kScalars + reg[o * 4 + k]], want[(size_t{v} * no + o) * 4 + k], cs.tol, bad, first);
            if (bad) ++fails, std::printf("FAIL %s: %u mismatches, first %s\n", gt.c_str(), bad, first.c_str());
        }
    }
}

// Fragment shaders -----------------------------------------------------------------------------------------

// Per pixel: barycentrics of the six modes, window position, depth, 1/w, face, sample
struct Pixel {
    float ij[6][2];
    uint32_t x, y;
    float z, w;
    bool front;
    uint32_t sample, mask;
};

uint32_t ij_mode(const S::Io& io, bool per_sample) {
    const uint32_t at = per_sample || io.sample ? 2 : io.centroid ? 1 : 0;
    return 2 * at + (io.interp == S::Interp::kNoPerspective ? 1 : 0);
}

float interp(const uint32_t abc[3], const float ij[2]) { return (as_f(abc[0]) + ij[0] * as_f(abc[1])) + ij[1] * as_f(abc[2]); }

struct FsRef {
    const Module* m;
    const std::vector<Pixel>* px;
    const std::vector<uint32_t>* vary; // per quad, input, component: a, b, c
    uint32_t quad;
};

void ref_interp(void* user, Op op, uint32_t input, const ip::Reg*, ip::Reg* dst) {
    const FsRef& r = *static_cast<const FsRef*>(user);
    const S::Io& io = r.m->inputs[input];
    const uint32_t ni = static_cast<uint32_t>(r.m->inputs.size());
    S::Io ce = io;
    ce.centroid = op == Op::kInterpC;
    for (uint32_t l = 0; l < 4; ++l) {
        const Pixel& p = (*r.px)[r.quad * 4 + l];
        for (uint32_t c = 0; c < 4; ++c) {
            const uint32_t* abc = r.vary->data() + ((size_t{r.quad} * ni + input) * 4 + c) * 3;
            dst->v[c][l] = io.interp == S::Interp::kFlat ? abc[0] : as_u(interp(abc, p.ij[ij_mode(ce, S::per_sample(*r.m))]));
        }
    }
}

void run_fs(const Case& cs, const Module& m, const std::string& tag, const Fixed& fx, std::mt19937& rng) {
    Model md;
    make_units(m, rng, md);
    std::vector<std::vector<uint32_t>> cb(16);
    for (const S::ConstBuf& b : m.cbufs)
        if (b.binding < cb.size()) cb[b.binding] = cbuf_words(m, rng, b.binding);
    const bool per_sample = S::per_sample(m);
    const uint32_t ni = static_cast<uint32_t>(m.inputs.size()), no = static_cast<uint32_t>(m.outputs.size());
    // FragCoord.y rows of pipe::coord_rows: top down, or bottom up on a target of 64 to 71 rows
    const bool up = rng() & 1;
    const float cscale = up ? -1.0f : 1.0f, coffset = up ? static_cast<float>(64 + rng() % 8) : -static_cast<float>(rng() % 8);
    for (uint32_t quads : {1u, 16u, 25u}) {
        const std::string t = tag + " fs q" + std::to_string(quads);
        const uint32_t n = quads * 4;
        std::vector<Pixel> px(n);
        std::vector<uint32_t> vary(size_t{quads} * ni * 4 * 3);
        for (uint32_t q = 0; q < quads; ++q) {
            const uint32_t qx = rng() % 64, qy = rng() % 64;
            const bool front = rng() & 1;
            float b[6][2], dx[6][2], dy[6][2];
            for (uint32_t k = 0; k < 6; ++k)
                for (uint32_t a = 0; a < 2; ++a) {
                    b[k][a] = static_cast<float>(rng() % 4096) / 4096.0f;
                    dx[k][a] = static_cast<float>(static_cast<int32_t>(rng() % 801) - 400) / 2048.0f;
                    dy[k][a] = static_cast<float>(static_cast<int32_t>(rng() % 801) - 400) / 2048.0f;
                }
            for (uint32_t l = 0; l < 4; ++l) {
                Pixel& p = px[q * 4 + l];
                const float fx2 = static_cast<float>(l & 1), fy2 = static_cast<float>(l >> 1);
                for (uint32_t k = 0; k < 6; ++k)
                    for (uint32_t a = 0; a < 2; ++a) p.ij[k][a] = b[k][a] + fx2 * dx[k][a] + fy2 * dy[k][a];
                p.x = qx * 2 + (l & 1), p.y = qy * 2 + (l >> 1);
                p.z = static_cast<float>(rng() % 65536) / 65536.0f, p.w = 0.25f + static_cast<float>(rng() % 1024) / 256.0f;
                p.front = front, p.sample = rng() % 4, p.mask = 1u << p.sample | (rng() % 16);
            }
            for (uint32_t i = 0; i < ni; ++i)
                for (uint32_t c = 0; c < 4; ++c) {
                    uint32_t* abc = vary.data() + ((size_t{q} * ni + i) * 4 + c) * 3;
                    abc[0] = as_u(-0.25f + static_cast<float>(rng() % 6144) / 4096.0f);
                    abc[1] = as_u(static_cast<float>(static_cast<int32_t>(rng() % 4097) - 2048) / 2048.0f);
                    abc[2] = as_u(static_cast<float>(static_cast<int32_t>(rng() % 4097) - 2048) / 2048.0f);
                    if (m.inputs[i].interp == S::Interp::kFlat && rng() % 2) abc[0] = rint_special(rng);
                }
        }
        // Reference: inputs as interpolated, quads of the interpreter
        ip::Program* p = ip::create(m);
        check(p != nullptr, t + ": interp create");
        if (!p) return;
        ip::Machine mach;
        std::vector<uint32_t> want(size_t{n} * no * 4);
        std::vector<uint8_t> want_kill(n);
        bool ok = true;
        FsRef fr{&m, &px, &vary, 0};
        for (uint32_t q = 0; q < quads && ok; ++q) {
            ok = mach.bind(p);
            for (const S::ConstBuf& b : m.cbufs)
                mach.set_cbuf(b.binding, reinterpret_cast<const uint8_t*>(cb[b.binding].data()), cb[b.binding].size() * 4);
            mach.set_tex(ref_tex, &md);
            fr.quad = q;
            mach.set_interp(ref_interp, &fr);
            for (uint32_t l = 0; l < 4; ++l) {
                const Pixel& pp = px[q * 4 + l];
                for (uint32_t i = 0; i < ni; ++i) {
                    const S::Io& io = m.inputs[i];
                    for (uint32_t c = 0; c < 4; ++c) {
                        const uint32_t* abc = vary.data() + ((size_t{q} * ni + i) * 4 + c) * 3;
                        uint32_t v = io.interp == S::Interp::kFlat ? abc[0] : as_u(interp(abc, pp.ij[ij_mode(io, per_sample)]));
                        if (io.sem == Sem::kFragCoord) {
                            const float fc[4] = {static_cast<float>(pp.x) + 0.5f, cscale * (static_cast<float>(pp.y) + 0.5f) + coffset, pp.z, pp.w};
                            v = as_u(fc[c]);
                        } else if (io.sem == Sem::kFrontFace) {
                            v = pp.front ? ~0u : 0;
                        } else if (io.sem == Sem::kSampleId) {
                            v = pp.sample;
                        } else if (io.sem == Sem::kSampleMask) {
                            v = pp.mask;
                        }
                        mach.in(i)->v[c][l] = v;
                    }
                }
            }
            const uint32_t done = mach.run(0xf, true);
            for (uint32_t l = 0; l < 4; ++l) {
                want_kill[q * 4 + l] = !(done >> l & 1);
                for (uint32_t o = 0; o < no; ++o)
                    for (uint32_t c = 0; c < 4; ++c) want[(size_t{q * 4 + l} * no + o) * 4 + c] = mach.out(o)->v[c][l];
            }
        }
        ip::destroy(p);
        check(ok, t + ": reference bind");
        if (!ok) return;
        for (uint32_t gi = 0; gi < 2; ++gi) {
            const ir3::Gen gen = gi ? ir3::Gen::kA6xx : ir3::Gen::kA7xx;
            const std::string gt = tagged(t, gen);
            const ir3::Compiled& c = fx.c[gi];
            ir3emu::Emu emu;
            if (!load(emu, c, gen, gt)) continue;
            const std::vector<uint32_t> cw = const_file(c, cb, gt, cscale, coffset);
            // Varying locations: the IR input of each component location
            std::vector<uint32_t> loc_in(prog::kMaxLocations, ~0u), loc_c(prog::kMaxLocations, 0);
            check(c.fs.total_in <= prog::kMaxLocations, gt + ": total_in");
            for (const prog::FsInput& f : c.inputs) {
                uint32_t i = 0;
                while (i < ni && ir3::varying_slot(m.inputs[i].sem, m.inputs[i].index) != f.slot) ++i;
                check(i < ni, gt + ": varying slot without an input");
                check(f.mask == (1u << top_bit(f.mask)) - 1, gt + ": varying mask not contiguous");
                for (uint32_t k = 0; k < top_bit(f.mask) && i < ni; ++k) {
                    check(f.loc + k < c.fs.total_in && loc_in[f.loc + k] == ~0u, gt + ": varying locations overlap");
                    loc_in[f.loc + k] = i, loc_c[f.loc + k] = k;
                }
                check(f.flat == (i < ni && m.inputs[i].interp == S::Interp::kFlat), gt + ": flat flag");
            }
            std::vector<uint32_t> reg(size_t{no} * 4, ~0u);
            for (uint32_t o = 0; o < no; ++o) {
                const S::Io& io = m.outputs[o];
                for (uint32_t k = 0; k < 4; ++k) {
                    if (!(io.mask >> k & 1)) continue;
                    uint32_t r = ~0u;
                    if (io.sem == Sem::kColor) r = c.fs.color[io.index] + k;
                    else if (io.sem == Sem::kColor1) r = c.fs.color[1] + k, check(c.fs.dual_src, gt + ": dual source");
                    else if (k == 0 && io.sem == Sem::kDepth) r = c.fs.depth;
                    else if (k == 0 && io.sem == Sem::kSampleMask) r = c.fs.sample_mask;
                    check(r < 0xfc, gt + ": no register for output " + std::to_string(o));
                    reg[o * 4 + k] = r;
                }
            }
            if (m.color0_all)
                for (uint32_t i = 1; i < 8; ++i) check(c.fs.color[i] == c.fs.color[0], gt + ": gl_FragColor to every target");
            std::vector<uint32_t> regs(size_t{n} * ir3emu::kScalars);
            std::vector<uint8_t> killed(n);
            ir3emu::Group g;
            g.stage = ir3emu::Stage::kFragment, g.count = n;
            g.consts = &cw, g.constlen = c.prog.constlen, g.full_regs = c.prog.full_regs, g.branchstack = c.prog.branchstack;
            g.seed = rng(), g.out_regs = &regs, g.killed = &killed;
            for (uint32_t r : reg)
                if (r < 0xfc) g.end_regs.push_back(r);
            const uint8_t ijr[6] = {c.fs.ij_persp_pixel, c.fs.ij_linear_pixel, c.fs.ij_persp_centroid,
                                    c.fs.ij_linear_centroid, c.fs.ij_persp_sample, c.fs.ij_linear_sample};
            g.init = [&](uint32_t inv, uint32_t* rf) {
                const Pixel& pp = px[inv];
                for (uint32_t k = 0; k < 6; ++k)
                    if (ijr[k] < 0xfc) rf[ijr[k]] = as_u(pp.ij[k][0]), rf[ijr[k] + 1] = as_u(pp.ij[k][1]);
                if (c.fs.frag_coord < 0xfc) {
                    rf[c.fs.frag_coord] = pp.x * 16 + 8, rf[c.fs.frag_coord + 1] = pp.y * 16 + 8;
                    rf[c.fs.frag_coord + 2] = as_u(pp.z), rf[c.fs.frag_coord + 3] = as_u(pp.w);
                }
                // Half registers: the low half of the full one, the high half stays garbage
                auto half = [&](uint8_t h, uint32_t v) { rf[h / 2] = (h & 1) ? (rf[h / 2] & 0xffffu) | v << 16 : (rf[h / 2] & ~0xffffu) | (v & 0xffffu); };
                if (c.fs.front_face < 0xfc) half(c.fs.front_face, pp.front ? 0 : 0xffff);
                if (c.fs.sample_id < 0xfc) half(c.fs.sample_id, pp.sample);
                if (c.fs.sample_mask_in < 0xfc) rf[c.fs.sample_mask_in] = pp.mask;
            };
            bool vary_ok = true;
            g.varying = [&](uint32_t inv, uint32_t loc, uint32_t abc[3]) {
                if (loc >= prog::kMaxLocations || loc_in[loc] == ~0u) {
                    vary_ok = false;
                    abc[0] = abc[1] = abc[2] = 0;
                    return;
                }
                const uint32_t* v = vary.data() + ((size_t{inv / 4} * ni + loc_in[loc]) * 4 + loc_c[loc]) * 3;
                abc[0] = v[0], abc[1] = v[1], abc[2] = v[2];
            };
            g.tex = [&](const ir3emu::TexCall& tc, const ir3emu::TexRead& rd, uint32_t out[4], std::string& e) { return hw_tex(md, tc, rd, out, e); };
            ir3emu::Stats st;
            std::string err;
            const bool run_ok = emu.run(g, st, err);
            check(run_ok, gt + ": emulation: " + err);
            check(vary_ok, gt + ": bary.f/flat.b of a location without a varying");
            if (!run_ok) {
                if (!std::getenv("IR3_DUMP")) std::printf("%s", disasm(c, gen).c_str());
                continue;
            }
            stats(st, n);
            check(c.kills == std::any_of(m.code.begin(), m.code.end(), [](const S::Inst& in) { return in.op == Op::kKill; }), gt + ": kills");
            uint32_t bad = 0;
            std::string first;
            for (uint32_t i = 0; i < n; ++i) {
                ++checks;
                if (killed[i] != want_kill[i]) {
                    if (!bad++) first = "pixel " + std::to_string(i) + (killed[i] ? " killed" : " not killed");
                    continue;
                }
                if (killed[i]) continue;
                for (uint32_t o = 0; o < no; ++o)
                    for (uint32_t k = 0; k < 4; ++k) {
                        if (reg[o * 4 + k] >= 0xfc) continue;
                        Tol tol = cs.tol;
                        if (cs.lodq_tol > 0) tol.floats = true, tol.abs = std::max(tol.abs, cs.lodq_tol);
                        compare("pixel " + std::to_string(i) + " output " + std::to_string(o) + "." + "xyzw"[k],
                                regs[size_t{i} * ir3emu::kScalars + reg[o * 4 + k]], want[(size_t{i} * no + o) * 4 + k], tol, bad, first);
                    }
            }
            if (bad) ++fails, std::printf("FAIL %s: %u mismatches, first %s\n", gt.c_str(), bad, first.c_str());
        }
    }
}

void link_check(const Fixed& v, const Fixed& f, const std::string& tag) {
    for (uint32_t gi = 0; gi < 2; ++gi) {
        prog::Vs vs = ir3::vs_program(v.c[gi]);
        prog::Fs fs = ir3::fs_program(f.c[gi]);
        vs.prog.iova = 0x100000, fs.prog.iova = 0x200000;
        for (fb::adreno::Family fam : {fb::adreno::Family::kGen1, fb::adreno::Family::kGen2}) {
            fb::adreno::ChipInfo chip{};
            chip.family = fam;
            prog::Options opt;
            opt.targets = 0xff, opt.clip_planes = 0xff;
            usr::Vec<uint32_t> ib;
            fb::adreno::pm4::Writer o{ib};
            check(prog::emit(o, chip, vs, fs, opt), tagged(tag, gi ? ir3::Gen::kA6xx : ir3::Gen::kA7xx) + ": prog::emit rejects the pair");
        }
        // Every varying the fragment shader reads comes from the vertex shader
        for (const prog::FsInput& in : f.c[gi].inputs)
            if (!in.point_coord) check(find_output(v.c[gi], in.slot) != nullptr, tag + ": varying slot " + std::to_string(in.slot) + " not written");
    }
}

void run_case(const Case& cs, uint32_t seed) {
    const char* only = std::getenv("IR3_ONLY");
    if (only && cs.name.find(only) == std::string::npos) return;
    if (std::getenv("IR3_VERBOSE")) std::printf("%s\n", cs.name.c_str());
    std::mt19937 rng(seed * 7919u + static_cast<uint32_t>(std::hash<std::string>{}(cs.name)));
    std::string err;
    if (!cs.vs.empty()) {
        Module vs, fs;
        const bool ok = glsl_pair(cs, vs, fs, err);
        check(ok, cs.name + ": glsl: " + err);
        if (!ok) return;
        shaders += 2;
        if (const char* ir = std::getenv("IR3_IR"); ir && std::strstr(cs.name.c_str(), ir)) {
            std::vector<char> t(1 << 20);
            for (const Module* m : {&vs, &fs}) {
                const size_t len = S::dump(*m, t.data(), t.size());
                std::printf("== %s IR\n%.*s\n", cs.name.c_str(), static_cast<int>(len), t.data());
            }
        }
        Fixed fv, ff;
        const bool okv = compile_both(cs, vs, cs.name + " vs", fv), okf = compile_both(cs, fs, cs.name + " fs", ff);
        if (okv) run_vs(cs, vs, cs.name, fv, rng);
        if (okf) run_fs(cs, fs, cs.name, ff, rng);
        if (okv && okf) link_check(fv, ff, cs.name);
        return;
    }
    Module m;
    cs.build(m);
    check(!m.failed() && S::validate(m), cs.name + ": invalid module");
    ++shaders;
    if (const char* ir = std::getenv("IR3_IR"); ir && std::strstr(cs.name.c_str(), ir)) {
        std::vector<char> t(1 << 20);
        const size_t len = S::dump(m, t.data(), t.size());
        std::printf("== %s IR\n%.*s\n", cs.name.c_str(), static_cast<int>(len), t.data());
    }
    Fixed fx;
    if (!compile_both(cs, m, cs.name, fx)) return;
    if (m.stage == Stage::kVertex) run_vs(cs, m, cs.name, fx, rng);
    else run_fs(cs, m, cs.name, fx, rng);
}

// Corpus -------------------------------------------------------------------------------------------------

constexpr Tol kExact{};
constexpr Tol kFloat{true, 4, 1e-5f, 1e-5f};

// One texture operation per direct-IR case: s0 from a varying or attribute, s1 / s2 from immediates or inputs
struct TexCase {
    const char* name;
    Op op;
    TexTarget target;
    S::TexRet ret = S::TexRet::kFloat;
    int8_t off[3] = {0, 0, 0};
};

void tex_module(Module& m, Stage st, const TexCase& tc) {
    m.stage = st;
    m.sampler(3, tc.target, tc.ret);
    const Shape sh = shape(tc.target);
    // Coordinates in [-0.25, 1.25] from a varying; cube maps take directions around the origin
    const uint32_t a = st == Stage::kVertex ? m.input(Sem::kGeneric, 0) : m.input(Sem::kGeneric, 0);
    const uint32_t b = m.input(Sem::kGeneric, 1);
    const uint32_t t = m.temp(4);
    S::Src s0 = S::isrc(a), s1 = S::isrc(b), s2 = S::isrc(b, S::swz(2, 3, 0, 1));
    if (sh.cube) {
        m.emit(Op::kAdd, S::rdst(t), S::isrc(a), S::msrc(m.imm_f(-0.5f, -0.5f, -0.5f, 0.0f)));
        m.emit(Op::kMov, S::rdst(t, 0x8), S::isrc(a));
        s0 = S::rsrc(t);
    }
    if (sh.array) {
        // layer = 3 * a.layer - 0.5, crossing the rounding points
        const uint32_t c = sh.cube ? 3 : sh.dims;
        m.emit(Op::kMad, S::rdst(t, static_cast<uint8_t>(1u << c)), S::isrc(a, S::swz_rep(static_cast<uint8_t>(c))),
               S::msrc(m.imm_f(3, 3, 3, 3)), S::msrc(m.imm_f(-0.5f, -0.5f, -0.5f, -0.5f)));
        if (!sh.cube) m.emit(Op::kMov, S::rdst(t, static_cast<uint8_t>(0xf & ~(1u << c))), S::isrc(a));
        s0 = S::rsrc(t);
    }
    if (tc.op == Op::kTxf || tc.op == Op::kTxs) {
        // Integer texel coordinates around the texture: c * 16 - 2
        const uint32_t ic = m.temp();
        m.emit(Op::kMad, S::rdst(ic), S::isrc(a), S::msrc(m.imm_f(16, 16, 4, 16)), S::msrc(m.imm_f(-2, -2, -0.5f, -2)));
        m.emit(Op::kF2I, S::rdst(ic), S::rsrc(ic));
        s0 = S::rsrc(ic);
        if (tc.op == Op::kTxs) s0 = S::msrc(m.imm_u(0, 0, 0, 0));
        if (sh.ms) s1 = S::msrc(m.imm_u(2, 0, 0, 0));
        else if (tc.op == Op::kTxf) {
            // lod 0 or 1 from the attribute
            const uint32_t l = m.temp();
            m.emit(Op::kSge, S::rdst(l, 1), S::isrc(b), S::msrc(m.imm_f(0.5f, 0, 0, 0)));
            m.emit(Op::kAnd, S::rdst(l, 1), S::rsrc(l), S::msrc(m.imm_u(1, 0, 0, 0)));
            s1 = S::rsrc(l, S::swz_rep(0));
        }
    }
    if (tc.op == Op::kTg4 && tc.target != TexTarget::kShadowCubeArray) s1 = S::msrc(m.imm_u(2, 0, 0, 0));
    if (tc.op == Op::kTxb || tc.op == Op::kTxl) {
        // lod or bias in [-1, 3], and the shadow reference of kShadowCubeArray in y
        const uint32_t l = m.temp();
        m.emit(Op::kMad, S::rdst(l), S::isrc(b), S::msrc(m.imm_f(4, 1, 1, 1)), S::msrc(m.imm_f(-1, 0, 0, 0)));
        s1 = S::rsrc(l);
    }
    if (tc.op == Op::kTxd) {
        // gradients of up to a few texels
        const uint32_t gx = m.temp(), gy = m.temp();
        m.emit(Op::kMul, S::rdst(gx), S::isrc(b), S::msrc(m.imm_f(0.3f, 0.3f, 0.3f, 0.3f)));
        m.emit(Op::kMul, S::rdst(gy), S::isrc(b, S::swz(2, 3, 0, 1)), S::msrc(m.imm_f(0.2f, 0.2f, 0.2f, 0.2f)));
        s1 = S::rsrc(gx), s2 = S::rsrc(gy);
    }
    if (tc.op == Op::kTxp) {
        // q of 0.5 or 2 in w: hardware multiplies by the reciprocal (Mesa nir_lower_tex), exact only for powers of two
        const uint32_t pq = m.temp();
        m.emit(Op::kMov, S::rdst(pq), s0);
        m.emit(Op::kSge, S::rdst(pq, 8), S::isrc(b, S::swz_rep(3)), S::msrc(m.imm_f(0, 0, 0, 0)));
        m.emit(Op::kAnd, S::rdst(pq, 8), S::rsrc(pq), S::msrc(m.imm_f(0, 0, 0, 1)));
        m.emit(Op::kMad, S::rdst(pq, 8), S::rsrc(pq), S::msrc(m.imm_f(0, 0, 0, 1.5f)), S::msrc(m.imm_f(0, 0, 0, 0.5f)));
        s0 = S::rsrc(pq);
    }
    const uint32_t r = m.temp();
    S::Inst& in = m.emit(tc.op, S::rdst(r), s0);
    const uint32_t nsrc = S::op_info(tc.op).srcs;
    if (nsrc > 1) in.src[1] = s1;
    if (nsrc > 2) in.src[2] = s2;
    in.unit = 3, in.target = tc.target;
    for (uint32_t k = 0; k < 3; ++k) in.offset[k] = tc.off[k];
    const bool ints = tc.ret != S::TexRet::kFloat && !sh.shadow && tc.op != Op::kLodq;
    if (st == Stage::kVertex) {
        const uint32_t o = m.output(Sem::kPosition), v = m.output(Sem::kGeneric, 0);
        m.emit(Op::kMov, S::odst(o), S::isrc(a));
        m.emit(Op::kMov, S::odst(v), S::rsrc(r));
        (void)ints;
    } else {
        const uint32_t o = m.output(Sem::kColor, 0);
        m.emit(Op::kMov, S::odst(o), S::rsrc(r));
    }
}

std::vector<Case> corpus() {
    std::vector<Case> v;
    // GLSL pairs ----------------------------------------------------------------------------------------
    {
        Case c;
        c.name = "glsl-passthrough";
        c.vs = "in vec4 pos; in vec3 nrm; in vec2 uv; out vec3 n; out vec2 t; flat out int id;\n"
               "uniform mat4 mvp;\n"
               "void main() { gl_Position = mvp * pos; n = nrm * 2.0; t = uv; id = gl_VertexID + gl_InstanceID; }\n";
        c.fs = "in vec3 n; in vec2 t; flat in int id; out vec4 col;\n"
               "void main() { col = vec4(n * t.x, float(id & 7)); }\n";
        c.tol = kFloat;
        v.push_back(c);
    }
    {
        Case c;
        c.name = "glsl-varyings";
        c.vs = "in vec4 a; in vec4 b; out vec4 v0; noperspective out vec2 v1; centroid out float v2; flat out uvec2 v3;\n"
               "out float gl_ClipDistance[3];\n"
               "void main() { gl_Position = a; gl_PointSize = b.w * 4.0; v0 = a * b; v1 = b.xy; v2 = a.z - b.z; v3 = uvec2(floatBitsToUint(a.x), 7u);\n"
               "  gl_ClipDistance[0] = a.x; gl_ClipDistance[1] = a.y; gl_ClipDistance[2] = b.x; }\n";
        c.fs = "in vec4 v0; noperspective in vec2 v1; centroid in float v2; flat in uvec2 v3; layout(location = 0) out vec4 c0;\n"
               "layout(location = 1) out uvec4 c1;\n"
               "void main() { c0 = v0 + vec4(v1, v2, 1.0); c1 = uvec4(v3, v3.x ^ v3.y, uint(gl_FrontFacing)); }\n";
        c.tol = kFloat;
        v.push_back(c);
    }
    {
        Case c;
        c.name = "glsl-fragcoord-discard";
        c.vs = "in vec4 p; out vec4 q; void main() { gl_Position = p; q = p; }\n";
        c.fs = "in vec4 q; out vec4 o;\n"
               "void main() { if (q.x > 0.8) discard; vec4 f = gl_FragCoord; o = vec4(f.x * 0.01, f.y * 0.02, f.z, f.w);\n"
               "  for (int i = 0; i < 8; ++i) { if (q.y + float(i) * 0.1 > 1.1) discard; o.x += 0.125; } }\n";
        c.tol = kFloat;
        v.push_back(c);
    }
    {
        Case c;
        c.name = "glsl-textures";
        c.vs = "in vec4 p; in vec4 q; out vec4 t; out vec4 u; uniform sampler2D vt; uniform sampler2DArray va;\n"
               "void main() { gl_Position = p; t = textureLod(vt, q.xy, q.z * 3.0) + texture(va, vec3(p.xy, p.z * 4.0)); u = q; }\n";
        c.fs = "in vec4 t; in vec4 u; out vec4 o; uniform sampler2D s0; uniform sampler3D s1; uniform samplerCube s2;\n"
               "uniform usampler2D s3; uniform sampler2DShadow s4; uniform sampler2DArray s5;\n"
               "void main() { vec4 a = texture(s0, u.xy) + textureOffset(s0, u.yx, ivec2(1, -2));\n"
               "  a += texture(s1, u.xyz) + texture(s2, u.xyz - 0.5) + vec4(texelFetch(s3, ivec2(u.zw * 8.0), 0));\n"
               "  a.x += texture(s4, vec3(u.xy, t.x)); a += texture(s5, vec3(u.xy, u.z * 3.0), 0.5);\n"
               "  a += textureGrad(s0, u.xy, vec2(u.z, 0.0), vec2(0.0, u.w)) + textureLod(s1, u.zyx, t.y * 2.0);\n"
               "  a += vec4(textureSize(s1, 0), textureQueryLevels(s5)); o = a + t; }\n";
        c.tol = kFloat;
        v.push_back(c);
    }
    {
        Case c;
        c.name = "glsl-gather-lod";
        c.vs = "in vec4 p; out vec2 t; void main() { gl_Position = p; t = p.zw; }\n";
        c.fs = "in vec2 t; out vec4 o; uniform sampler2D s; uniform isampler2D si; uniform sampler2DShadow sh;\n"
               "void main() { o = textureGather(s, t, 1) + vec4(textureGatherOffset(si, t, ivec2(-1, 2), 3)) * 0.001;\n"
               "  o += textureGather(sh, t, 0.5); o.xy += textureQueryLod(s, t * 3.0); }\n";
        c.tol = kFloat;
        c.lodq_tol = 1.0f / 256.0f;
        v.push_back(c);
    }
    {
        Case c;
        c.name = "glsl-derivatives";
        c.vs = "in vec4 p; out vec4 t; void main() { gl_Position = p; t = p; }\n";
        c.fs = "#extension GL_ARB_derivative_control : require\nin vec4 t; out vec4 o;\n"
               "void main() { vec4 x = t * t; o = vec4(dFdxFine(x.x), dFdyFine(x.y), dFdx(t.z), fwidthFine(x.w)); }\n";
        c.tol = Tol{true, 16, 1e-4f, 1e-4f};
        v.push_back(c);
    }
    {
        Case c;
        c.name = "glsl-control-flow";
        c.vs = "in vec4 p; in vec4 q; out vec4 r; uniform vec4 k[8]; uniform int n;\n"
               "void main() { vec4 s = vec4(0.0); for (int i = 0; i < 8; ++i) { if (q[i & 3] > float(i) * 0.25 - 1.0) s += k[i]; else s -= p; }\n"
               "  gl_Position = p; r = s; }\n";
        c.fs = "in vec4 r; out vec4 o; uniform vec4 kf[4];\n"
               "void main() { vec4 s = r; int i = 0; while (s.x < 4.0 && i < 20) { s = s * 1.5 + kf[i & 3]; ++i; if (s.y > 8.0) break; }\n"
               "  o = s + float(i); }\n";
        c.tol = Tol{true, 16, 1e-3f, 1e-4f};
        v.push_back(c);
    }
    {
        Case c;
        c.name = "glsl-system-values";
        c.vs = "#extension GL_AMD_vertex_shader_layer : require\n#extension GL_AMD_vertex_shader_viewport_index : require\n"
               "#extension GL_ARB_cull_distance : require\n"
               "in vec4 p; out vec4 q; void main() { gl_Position = p; q = p; gl_Layer = int(p.x * 4.0) & 3; gl_ViewportIndex = 1;\n"
               "  gl_CullDistance[0] = p.y; gl_ClipDistance[0] = p.z; }\n";
        c.fs = "in vec4 q; out vec4 o;\n"
               "void main() { o = vec4(float(gl_SampleID), float(gl_SampleMaskIn[0] & 15), gl_FrontFacing ? 1.0 : -1.0, q.x);\n"
               "  gl_SampleMask[0] = gl_SampleMaskIn[0] & 5; gl_FragDepth = q.y * 0.5; }\n";
        c.tol = kFloat;
        v.push_back(c);
    }
    // Direct IR: one texture operation per target --------------------------------------------------------
    const TexCase texs[] = {
        {"tex-1d", Op::kTex, TexTarget::k1D},
        {"tex-2d", Op::kTex, TexTarget::k2D},
        {"tex-2d-offset", Op::kTex, TexTarget::k2D, S::TexRet::kFloat, {-3, 2, 0}},
        {"tex-3d", Op::kTex, TexTarget::k3D},
        {"tex-3d-offset", Op::kTxl, TexTarget::k3D, S::TexRet::kFloat, {1, -1, 2}},
        {"tex-cube", Op::kTxl, TexTarget::kCube},
        {"tex-1d-array", Op::kTex, TexTarget::k1DArray},
        {"tex-2d-array", Op::kTex, TexTarget::k2DArray},
        {"tex-cube-array", Op::kTxl, TexTarget::kCubeArray},
        {"tex-rect", Op::kTex, TexTarget::kRect},
        {"tex-shadow-1d", Op::kTex, TexTarget::kShadow1D},
        {"tex-shadow-2d", Op::kTex, TexTarget::kShadow2D},
        {"tex-shadow-cube", Op::kTxl, TexTarget::kShadowCube},
        {"tex-shadow-2d-array", Op::kTex, TexTarget::kShadow2DArray},
        {"tex-shadow-1d-array", Op::kTxl, TexTarget::kShadow1DArray},
        {"tex-shadow-cube-array", Op::kTxl, TexTarget::kShadowCubeArray},
        {"txb-2d", Op::kTxb, TexTarget::k2D},
        {"txb-2d-array", Op::kTxb, TexTarget::k2DArray},
        {"txl-2d-int", Op::kTxl, TexTarget::k2D, S::TexRet::kInt},
        {"txp-2d", Op::kTxp, TexTarget::k2D},
        {"txp-3d", Op::kTxp, TexTarget::k3D},
        {"txp-shadow-2d", Op::kTxp, TexTarget::kShadow2D},
        {"txd-2d", Op::kTxd, TexTarget::k2D},
        {"txd-1d", Op::kTxd, TexTarget::k1D},
        {"txd-3d", Op::kTxd, TexTarget::k3D},
        {"txd-2d-array-offset", Op::kTxd, TexTarget::k2DArray, S::TexRet::kFloat, {2, 1, 0}},
        {"txf-1d", Op::kTxf, TexTarget::k1D, S::TexRet::kUint},
        {"txf-2d", Op::kTxf, TexTarget::k2D, S::TexRet::kInt},
        {"txf-2d-offset", Op::kTxf, TexTarget::k2D, S::TexRet::kFloat, {-2, 3, 0}},
        {"txf-3d", Op::kTxf, TexTarget::k3D},
        {"txf-2d-array", Op::kTxf, TexTarget::k2DArray, S::TexRet::kUint},
        {"txf-2dms", Op::kTxf, TexTarget::k2DMS},
        {"txf-2dms-array", Op::kTxf, TexTarget::k2DMSArray, S::TexRet::kInt},
        {"txf-buffer", Op::kTxf, TexTarget::kBuffer, S::TexRet::kUint},
        {"txs-1d", Op::kTxs, TexTarget::k1D},
        {"txs-2d", Op::kTxs, TexTarget::k2D},
        {"txs-3d", Op::kTxs, TexTarget::k3D},
        {"txs-cube", Op::kTxs, TexTarget::kCube},
        {"txs-1d-array", Op::kTxs, TexTarget::k1DArray},
        {"txs-2d-array", Op::kTxs, TexTarget::k2DArray},
        {"txs-cube-array", Op::kTxs, TexTarget::kCubeArray},
        {"txs-2dms-array", Op::kTxs, TexTarget::k2DMSArray},
        {"txs-buffer", Op::kTxs, TexTarget::kBuffer},
        {"tg4-2d", Op::kTg4, TexTarget::k2D},
        {"tg4-2d-offset", Op::kTg4, TexTarget::k2D, S::TexRet::kUint, {1, -3, 0}},
        {"tg4-2d-array", Op::kTg4, TexTarget::k2DArray},
        {"tg4-shadow-2d", Op::kTg4, TexTarget::kShadow2D},
        {"tg4-shadow-cube-array", Op::kTg4, TexTarget::kShadowCubeArray},
        {"lodq-2d", Op::kLodq, TexTarget::k2D},
        {"lodq-3d", Op::kLodq, TexTarget::k3D},
    };
    for (const TexCase& tc : texs)
        for (Stage st : {Stage::kVertex, Stage::kFragment}) {
            if (tc.op == Op::kLodq && st == Stage::kVertex) continue;
            Case c;
            c.name = std::string(tc.name) + (st == Stage::kVertex ? "-vs" : "-fs");
            c.build = [tc, st](Module& m) { tex_module(m, st, tc); };
            c.tol = tc.op == Op::kLodq ? Tol{true, 0, 1.0f / 256.0f + 1e-6f, 0} : kExact;
            c.attr_range = 2.0f;
            c.grid = tc.op == Op::kTxp;
            v.push_back(c);
        }
    // Direct IR: interpolation modes and system values -----------------------------------------------------
    {
        Case c;
        c.name = "fs-interp-modes";
        c.build = [](Module& m) {
            m.stage = Stage::kFragment;
            const uint32_t a = m.input(Sem::kGeneric, 0), b = m.input(Sem::kGeneric, 1, S::Interp::kNoPerspective, 0x3);
            const uint32_t cc = m.input(Sem::kTexCoord, 2), d = m.input(Sem::kColor, 0, S::Interp::kFlat, 0x5);
            m.inputs[cc].centroid = true;
            const uint32_t e = m.input(Sem::kGeneric, 5, S::Interp::kNoPerspective, 0x4);
            m.inputs[e].centroid = true;
            const uint32_t f = m.input(Sem::kFog, 0, S::Interp::kSmooth, 0x1);
            m.inputs[f].sample = true;
            const uint32_t o0 = m.output(Sem::kColor, 0), o1 = m.output(Sem::kColor, 2), o2 = m.output(Sem::kColor, 5);
            m.emit(Op::kAdd, S::odst(o0), S::isrc(a), S::isrc(b, S::swz(0, 1, 1, 0)));
            m.emit(Op::kMul, S::odst(o1), S::isrc(cc), S::isrc(d, S::swz(0, 2, 0, 2)));
            m.emit(Op::kMov, S::odst(o2, 0x3), S::isrc(e, S::swz_rep(2)));
            m.emit(Op::kMov, S::odst(o2, 0xc), S::isrc(f, S::swz_rep(0)));
            const uint32_t t = m.temp();
            m.emit(Op::kInterpC, S::rdst(t), S::isrc(a));
            m.emit(Op::kAdd, S::odst(o2, 0x1), S::rsrc(t), S::isrc(e, S::swz_rep(2)));
        };
        c.tol = kFloat;
        v.push_back(c);
    }
    {
        Case c;
        c.name = "fs-flat-only";
        c.build = [](Module& m) {
            m.stage = Stage::kFragment;
            const uint32_t a = m.input(Sem::kGeneric, 0, S::Interp::kFlat), b = m.input(Sem::kGeneric, 1, S::Interp::kFlat, 0x2);
            const uint32_t o = m.output(Sem::kColor, 0);
            m.emit(Op::kIAdd, S::odst(o), S::isrc(a), S::isrc(b, S::swz_rep(1)));
        };
        v.push_back(c);
    }
    {
        Case c;
        c.name = "fs-dual-source";
        c.build = [](Module& m) {
            m.stage = Stage::kFragment;
            const uint32_t a = m.input(Sem::kGeneric, 0);
            const uint32_t o = m.output(Sem::kColor, 0), o1 = m.output(Sem::kColor1, 0);
            m.emit(Op::kMov, S::odst(o), S::isrc(a));
            m.emit(Op::kMul, S::odst(o1), S::isrc(a), S::isrc(a));
        };
        c.tol = kFloat;
        v.push_back(c);
    }
    {
        Case c;
        c.name = "fs-color0-all";
        c.build = [](Module& m) {
            m.stage = Stage::kFragment;
            m.color0_all = true;
            const uint32_t a = m.input(Sem::kGeneric, 0), o = m.output(Sem::kColor, 0);
            m.emit(Op::kMul, S::odst(o), S::isrc(a), S::isrc(a, S::swz(3, 2, 1, 0)));
        };
        c.tol = kFloat;
        v.push_back(c);
    }
    {
        Case c;
        c.name = "fs-kill-loop";
        c.build = [](Module& m) {
            m.stage = Stage::kFragment;
            const uint32_t a = m.input(Sem::kGeneric, 0), o = m.output(Sem::kColor, 0), t = m.temp(), k = m.temp();
            m.emit(Op::kMov, S::rdst(t), S::isrc(a));
            m.emit(Op::kLoop);
            m.emit(Op::kSgt, S::rdst(k, 1), S::rsrc(t, S::swz_rep(0)), S::msrc(m.imm_f(1.5f, 0, 0, 0)));
            m.emit(Op::kKill, S::Dst{}, S::rsrc(k, S::swz_rep(0)));
            m.emit(Op::kSlt, S::rdst(k, 1), S::rsrc(t, S::swz_rep(1)), S::msrc(m.imm_f(-1.0f, 0, 0, 0)));
            m.emit(Op::kIf, S::Dst{}, S::rsrc(k, S::swz_rep(0)));
            m.emit(Op::kBreak);
            m.emit(Op::kEndIf);
            m.emit(Op::kAdd, S::rdst(t), S::rsrc(t), S::msrc(m.imm_f(0.25f, -0.5f, 1, 2)));
            m.emit(Op::kEndLoop);
            m.emit(Op::kMov, S::odst(o), S::rsrc(t));
        };
        c.tol = kFloat;
        v.push_back(c);
    }
    {
        Case c;
        c.name = "fs-kill-always";
        c.build = [](Module& m) {
            m.stage = Stage::kFragment;
            const uint32_t a = m.input(Sem::kGeneric, 0), o = m.output(Sem::kColor, 0), k = m.temp();
            m.emit(Op::kSlt, S::rdst(k, 1), S::isrc(a, S::swz_rep(0)), S::msrc(m.imm_f(0.3f, 0, 0, 0)));
            m.emit(Op::kIf, S::Dst{}, S::rsrc(k, S::swz_rep(0)));
            m.emit(Op::kKill);
            m.emit(Op::kEndIf);
            m.emit(Op::kMov, S::odst(o), S::isrc(a));
        };
        c.tol = kFloat;
        v.push_back(c);
    }
    {
        Case c;
        c.name = "vs-attribs-ids";
        c.build = [](Module& m) {
            m.stage = Stage::kVertex;
            const uint32_t a = m.input(Sem::kGeneric, 3, S::Interp::kSmooth, 0x5), b = m.input(Sem::kGeneric, 0, S::Interp::kSmooth, 0x2);
            const uint32_t vid = m.input(Sem::kVertexId, 0, S::Interp::kSmooth, 1), iid = m.input(Sem::kInstanceId, 0, S::Interp::kSmooth, 1);
            const uint32_t p = m.output(Sem::kPosition), o = m.output(Sem::kGeneric, 4), ps = m.output(Sem::kPointSize, 0, 1);
            const uint32_t cl = m.output(Sem::kClipDist, 1, 0x3), cu = m.output(Sem::kCullDist, 0, 0x1), cl0 = m.output(Sem::kClipDist, 0);
            m.emit(Op::kMov, S::odst(p), S::isrc(a, S::swz(0, 2, 0, 2)));
            m.emit(Op::kIAdd, S::odst(o, 0x3), S::isrc(vid, S::swz_rep(0)), S::isrc(iid, S::swz_rep(0)));
            m.emit(Op::kMov, S::odst(o, 0xc), S::isrc(b, S::swz_rep(1)));
            m.emit(Op::kMul, S::odst(ps, 1), S::isrc(b, S::swz_rep(1)), S::isrc(b, S::swz_rep(1)));
            m.emit(Op::kMov, S::odst(cl, 0x3), S::isrc(a, S::swz(2, 0, 0, 0)));
            m.emit(Op::kMov, S::odst(cu, 0x1), S::isrc(b, S::swz_rep(1)));
            m.emit(Op::kMov, S::odst(cl0), S::isrc(a, S::swz(0, 0, 2, 2)));
        };
        c.tol = kFloat;
        v.push_back(c);
    }
    return v;
}

void rejects() {
    auto expect = [](const char* what, Module& m, const char* text) {
        for (ir3::Gen gen : {ir3::Gen::kA7xx, ir3::Gen::kA6xx}) {
            ir3::Compiled c;
            const char* e = nullptr;
            const bool ok = ir3::compile(m, gen, c, &e);
            check(!ok && e && std::strstr(e, text) && c.words.empty(), std::string("reject ") + what + ": " + (ok ? "accepted" : e ? e : "no error"));
        }
    };
    {
        Module m;
        m.stage = Stage::kFragment;
        m.sampler(16, TexTarget::k2D);
        const uint32_t o = m.output(Sem::kColor), a = m.input(Sem::kGeneric, 0);
        m.emit(Op::kTex, S::odst(o), S::isrc(a)).unit = 16;
        expect("sampler unit 16", m, "units above 15");
    }
    {
        Module m;
        m.stage = Stage::kFragment;
        const uint32_t o = m.output(Sem::kColor), a = m.input(Sem::kGeneric, 0);
        m.emit(Op::kInterpO, S::odst(o), S::isrc(a), S::msrc(m.imm_f(0.1f, 0.1f, 0, 0)));
        expect("interpolate at offset", m, "sample or offset");
    }
    {
        Module m;
        m.stage = Stage::kFragment;
        const uint32_t o = m.output(Sem::kColor), a = m.input(Sem::kPrimitiveId);
        m.emit(Op::kMov, S::odst(o), S::isrc(a));
        expect("primitive id", m, "gl_PrimitiveID");
    }
    {
        Module m;
        m.stage = Stage::kVertex;
        const uint32_t o = m.output(Sem::kPosition);
        m.emit(Op::kKill);
        m.emit(Op::kMov, S::odst(o), S::msrc(m.imm_f(0, 0, 0, 1)));
        expect("vertex discard", m, "fragment-only");
    }
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t seed = argc > 1 ? static_cast<uint32_t>(std::strtoul(argv[1], nullptr, 0)) : 1;
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    rejects();
    for (const Case& c : corpus()) run_case(c, seed);
    std::printf("ir3_gfx_test: %llu checks, %d failures; %llu shaders x 2 generations, %llu invocations, %llu emulated instructions "
                "(%llu divergent), up to %u parked points\n",
                static_cast<unsigned long long>(checks), fails, static_cast<unsigned long long>(shaders), static_cast<unsigned long long>(invocations),
                static_cast<unsigned long long>(emu_instrs), static_cast<unsigned long long>(divergent), max_parked);
    return fails ? 1 : 0;
}
