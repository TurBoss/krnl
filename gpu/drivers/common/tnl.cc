// Transform, lighting, clipping and triangle setup for fixed-function 3D hardware
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/common/tnl.h"

#include "core/mem.h"
#include "core/util/sw_fmt.h"
#include "drivers/fb_drv.h"

namespace fb::tnl {
namespace {

namespace pipe = gpu::pipe;
namespace fm = gpu::fmath;
using abi::PipePrim;
using abi::PipeTexGen;

constexpr uint32_t kBatchVerts = 3 * 512;
constexpr uint32_t kCache = 32;
constexpr uint64_t kNoKey = ~uint64_t{0}; // no vertex id
constexpr uint32_t kFrustum = 6, kPlanes = kFrustum + abi::kPipeFixedClipPlanes;
constexpr uint32_t kMaxPoly = 3 + kPlanes, kScratch = 2 * kPlanes; // every plane adds one vertex, creates two

// A transformed vertex, followed by s, t, r, q of every unit
struct TV {
    // linear in clip space
    float clip[4], eye[4];
    float color[2][4], second[2][4]; // front, back
    float fog;
    // derived
    float win[4]; // x, y, z, 1/w
    float psize;
    uint32_t code; // clip planes the vertex is outside of
    bool edge;
};
constexpr uint32_t kLinear = __builtin_offsetof(TV, win) / sizeof(float);
static_assert(sizeof(TV) % sizeof(float) == 0);
constexpr uint32_t kHead = sizeof(Vertex) / sizeof(float), kMaxOut = kHead + 4 * abi::kPipeFixedUnits; // floats

float dot3(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
float dot4(const float* a, const float* b) { return dot3(a, b) + a[3] * b[3]; }
void normalize(float* v) {
    const float l = dot3(v, v);
    if (l > 0.0f) {
        const float k = fm::rsqrt(l);
        v[0] *= k, v[1] *= k, v[2] *= k;
    }
}
void mul(const pipe::Mat4& a, const float* v, float* o) {
    for (uint32_t r = 0; r < 4; ++r) o[r] = a.m[r] * v[0] + a.m[4 + r] * v[1] + a.m[8 + r] * v[2] + a.m[12 + r] * v[3];
}
bool identity(const pipe::Mat4& a) {
    const pipe::Mat4 one;
    for (uint32_t i = 0; i < 16; ++i)
        if (a.m[i] != one.m[i]) return false;
    return true;
}

// Source of one vertex attribute
struct Fetch {
    const uint8_t* base = nullptr; // nullptr: the current value
    uint64_t size = 0;
    uint32_t stride = 0, divisor = 0, bytes = 0, floats = 0; // floats: components when they are 32-bit floats
    abi::PipeFmt fmt = abi::PipeFmt::kNone;
    float value[4] = {0, 0, 0, 1};
};

struct Engine {
    FbDev* dev;
    const pipe::State* st;
    const pipe::Fixed* ff;
    const pipe::Draw* d;
    Cursor* at;

    uint32_t units, unit_mask;
    uint32_t vstride, ostride; // floats of a TV and of an output vertex
    uint32_t flags;            // raster flags
    uint32_t codes;            // clip planes in use
    bool lit, two_side, sum, need_eye, need_normal, half_z, sprites;
    float sx, cx, sy, cy, sz, cz, zunit;
    float lim[4]; // x from, to, y from, to: the part of the view volume that is drawn, normalized
    float point_size, line_width;
    pipe::Mat4 mvp;
    float nm[9]; // columns
    Fetch pos, normal, color, second, fog, tex[abi::kPipeFixedUnits], material[abi::kPipeMatSlots];
    uint32_t vmat; // material slots read from vertices
    bool tex_id[abi::kPipeFixedUnits];
    struct Lamp {
        uint32_t index;
        float dir[3], half[3], spot[3]; // dir, half: directional lights only
    } lamp[abi::kPipeFixedLights];
    uint32_t lamps;

    gpu::Vec<float> vtx; // kCache shaded vertices, then kScratch from clipping
    uint64_t key[kCache];
    uint32_t next, scratch;
    gpu::Vec<float> out;
    uint32_t nout;
    bool fill; // kind of the triangles in out
    uint32_t extra; // work beyond one unit per vertex
    bool ok;

    TV* slot(uint32_t i) { return reinterpret_cast<TV*>(vtx.data() + size_t{i} * vstride); }
    float* tc(TV* v) const { return reinterpret_cast<float*>(v + 1); }
    const float* tc(const TV* v) const { return reinterpret_cast<const float*>(v + 1); }

    void note(const char* mode) const {
        if (dev->mode_missing) dev->mode_missing(dev, mode);
    }

    Fetch source(uint32_t location) const;
    void load(const Fetch& f, uint32_t id, float* o) const;
    bool setup();
    void shade(uint32_t id, TV* v);
    void light(TV* v, const float* n, const float* color, const float (*vm)[4]) const;
    void texgen(TV* v, const float* obj, const float* n) const;
    float dist(const TV* v, uint32_t plane) const;
    void window(TV* v) const;
    void finish(TV* v);
    TV* get(uint32_t id, uint32_t (&pin)[3], uint32_t k);

    bool flush();
    void store(float* o, const TV* v, uint32_t face, const TV* flat, float offset) const;
    void kind(bool filled);
    float* append();
    TV* lerp(const TV* a, const TV* b, float t);
    void tri(uint32_t a, uint32_t b, uint32_t c, uint32_t edges, uint32_t prov);
    void polygon(TV* const* v, const uint8_t* fl, uint32_t n, const TV* prov);
    void line_prim(uint32_t a, uint32_t b);
    void line(const TV* a, const TV* b, uint32_t face, float offset, const TV* flat);
    void quad(const float (&corner)[4][kMaxOut]);
    void point_prim(uint32_t a);
    void point(const TV* v, uint32_t face, float offset, const TV* flat);

    uint32_t index(uint32_t i, bool& restart) const;
    void end_strip();
    void put(uint32_t id, bool last);
    Result run(uint32_t& budget);
};

Fetch Engine::source(uint32_t location) const {
    Fetch f;
    for (uint32_t i = 0; i < 4; ++i) f.value[i] = fm::from_bits(st->attrib_value[location][i]);
    for (uint32_t i = 0; i < st->nattrib; ++i) {
        const pipe::Attrib& a = st->attrib[i];
        if (a.location != location) continue;
        const pipe::VertexBuffer& vb = st->vb[a.slot];
        const pipe::FmtInfo& fi = pipe::fmt_info(a.fmt);
        if (!vb.mem.size || a.offset > vb.mem.size) continue;
        f.base = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(vb.mem.vram)) + a.offset;
        f.size = vb.mem.size - a.offset, f.stride = vb.stride, f.divisor = vb.divisor;
        f.fmt = a.fmt, f.bytes = fi.bytes;
        f.floats = fi.kind == pipe::kFloat && fi.bytes == fi.comps * 4u ? fi.comps : 0;
    }
    return f;
}

void Engine::load(const Fetch& f, uint32_t id, float* o) const {
    if (!f.base) return (void)__builtin_memcpy(o, f.value, 16);
    const uint32_t e = f.divisor ? d->base_instance + at->instance / f.divisor : id;
    const uint64_t off = uint64_t{e} * f.stride;
    const uint8_t* p = f.size >= f.bytes && off <= f.size - f.bytes ? f.base + off : nullptr;
    o[0] = o[1] = o[2] = 0.0f, o[3] = 1.0f;
    if (!p) return;
    if (f.floats) {
        for (uint32_t i = 0; i < f.floats; ++i) o[i] = gpu::sw::ldf(p + 4 * i);
        return;
    }
    uint32_t raw[4];
    gpu::sw::fetch_attr(f.fmt, p, raw);
    const uint8_t kind = pipe::fmt_info(f.fmt).kind;
    for (uint32_t i = 0; i < 4; ++i)
        o[i] = kind == pipe::kUint ? static_cast<float>(raw[i])
               : kind == pipe::kSint ? static_cast<float>(static_cast<int32_t>(raw[i])) : fm::from_bits(raw[i]);
}

bool Engine::setup() {
    const abi::PipeTexGen kOff = PipeTexGen::kOff;
    unit_mask = tex_units(*st), units = unit_mask ? 32u - static_cast<uint32_t>(__builtin_clz(unit_mask)) : 0u;
    vstride = sizeof(TV) / sizeof(float) + units * 4u, ostride = kHead + units * 4u;
    flags = st->rs.flags, half_z = flags & abi::kPipeRsClipHalfZ, sprites = flags & abi::kPipeRsPointSprite;
    lit = ff->light_flags & abi::kPipeLtEnable, two_side = lit && (flags & abi::kPipeRsTwoSide);
    sum = pipe::color_sum(*ff);
    codes = ((1u << kFrustum) - 1u) | st->rs.clip_mask << kFrustum;
    const bool attenuate = ff->point_atten[1] != 0.0f || ff->point_atten[2] != 0.0f;
    const bool fog_eye = ff->fog != abi::PipeFog::kOff && !(ff->frag_flags & abi::kPipeFragFogCoord);
    need_eye = lit || fog_eye || st->rs.clip_mask || attenuate, need_normal = lit;
    for (uint32_t u = 0; u < units; ++u) {
        tex_id[u] = identity(ff->unit[u].matrix);
        for (PipeTexGen g : ff->unit[u].gen) {
            need_eye |= g != kOff && g != PipeTexGen::kObjectLinear && g != PipeTexGen::kNormal;
            need_normal |= g >= PipeTexGen::kSphere;
        }
    }
    for (uint32_t c = 0; c < 4; ++c) mul(ff->projection, ff->modelview.m + 4 * c, mvp.m + 4 * c);

    if (need_normal) {
        // inverse transpose of the upper 3x3: the cofactors over the determinant
        const float* m = ff->modelview.m;
        for (uint32_t c = 0; c < 3; ++c) {
            const uint32_t c1 = (c + 1) % 3 * 4, c2 = (c + 2) % 3 * 4;
            for (uint32_t r = 0; r < 3; ++r) {
                const uint32_t r1 = (r + 1) % 3, r2 = (r + 2) % 3;
                nm[c * 3 + r] = m[c1 + r1] * m[c2 + r2] - m[c1 + r2] * m[c2 + r1];
            }
        }
        const float det = m[0] * nm[0] + m[1] * nm[1] + m[2] * nm[2];
        float k = det != 0.0f ? 1.0f / det : 1.0f;
        if (ff->light_flags & abi::kPipeLtRescaleNormal) { // by the last row of the inverse
            const float l = dot3(nm + 6, nm + 6);
            if (l > 0.0f) k = fm::rsqrt(l) * (k < 0.0f ? -1.0f : 1.0f);
        }
        for (float& n : nm) n *= k;
    }
    lamps = 0;
    for (uint32_t i = 0; lit && i < abi::kPipeFixedLights; ++i) {
        if (!(ff->lights >> i & 1u)) continue;
        const abi::PipeLight& l = ff->light[i];
        Lamp& p = lamp[lamps++];
        p.index = i;
        for (uint32_t k = 0; k < 3; ++k) p.dir[k] = l.position[k], p.spot[k] = l.spot_dir[k];
        normalize(p.dir), normalize(p.spot);
        for (uint32_t k = 0; k < 3; ++k) p.half[k] = p.dir[k] + (k == 2 ? 1.0f : 0.0f);
        normalize(p.half);
    }

    pos = source(abi::kFixedPosition), normal = source(abi::kFixedNormal), color = source(abi::kFixedColor);
    second = source(abi::kFixedSecondary), fog = source(abi::kFixedFogCoord);
    for (uint32_t u = 0; u < units; ++u) tex[u] = source(abi::kFixedTexCoord + u);
    vmat = lit ? ff->track / abi::kPipeMatVertex : 0u;
    for (uint32_t i = 0; i < abi::kPipeMatSlots; ++i)
        if (vmat >> i & 1u) material[i] = source(abi::kFixedMaterial[i]);

    const pipe::Viewport& vp = st->vp;
    sx = vp.w * 0.5f, cx = vp.x + sx, sy = vp.h * 0.5f, cy = vp.y + sy;
    sz = half_z ? vp.zfar - vp.znear : (vp.zfar - vp.znear) * 0.5f, cz = half_z ? vp.znear : (vp.zfar + vp.znear) * 0.5f;
    const pipe::Surface& target = st->ncolor && st->color[0].valid() ? st->color[0] : st->zs;
    const float size[2] = {static_cast<float>(target.width), static_cast<float>(target.height)};
    for (uint32_t i = 0; i < 2; ++i) { // the hardware has a limited range of coordinates
        const float s = i ? sy : sx;
        float& c = i ? cy : cx;
        if (s == 0.0f) c = fm::clamp(c, -kGuard, size[i] + kGuard);
        float lo = s != 0.0f ? (-kGuard - c) / s : -1.0f, hi = s != 0.0f ? (size[i] + kGuard - c) / s : 1.0f;
        if (lo > hi) {
            const float t = lo;
            lo = hi, hi = t;
        }
        // A view volume beyond the range shrinks to the nearer bound, so that degenerate vertices stay within it too
        lim[2 * i] = fm::max(lo, fm::min(hi, -1.0f)), lim[2 * i + 1] = fm::min(hi, fm::max(lo, 1.0f));
    }
    // two steps, one can round to the same stored value
    zunit = st->zs.fmt == abi::PipeFmt::kZ16Unorm ? 2.0f / 65536.0f : 2.0f / 16777216.0f;
    point_size = st->rs.point_size, line_width = fm::max(fm::round_even(st->rs.line_width), 1.0f);
    if (flags & abi::kPipeRsLineSmooth) note("smooth lines");
    if (flags & abi::kPipeRsDepthClamp) note("depth clamp");
    if ((flags & abi::kPipeRsPointSmooth) && !sprites) note("smooth points");

    for (uint64_t& k : key) k = kNoKey;
    next = scratch = nout = extra = 0, ok = fill = true;
    const size_t nv = size_t{kCache + kScratch} * vstride, no = size_t{kBatchVerts} * ostride;
    return (vtx.size() >= nv || vtx.resize(nv)) && (out.size() >= no || out.resize(no));
}

// GL 2.1 section 2.14.1 for one or both faces
void Engine::light(TV* v, const float* n, const float* vc, const float (*vm)[4]) const {
    const float eye_w = v->eye[3] != 0.0f ? 1.0f / v->eye[3] : 1.0f;
    const float e[3] = {v->eye[0] * eye_w, v->eye[1] * eye_w, v->eye[2] * eye_w};
    float view[3] = {-e[0], -e[1], -e[2]};
    const bool local = ff->light_flags & abi::kPipeLtLocalViewer;
    if (local) normalize(view);
    const abi::PipeMaterial* m = ff->mat;
    const float* mat[2][4];
    for (uint32_t f = 0; f < 2; ++f) {
        const float* own[4] = {m[f].ambient, m[f].diffuse, m[f].specular, m[f].emission};
        for (uint32_t k = 0; k < 4; ++k)
            mat[f][k] = vmat >> (4 * f + k) & 1u ? vm[4 * f + k] : ff->track >> (4 * f + k) & 1u ? vc : own[k];
        for (uint32_t c = 0; c < 3; ++c) v->color[f][c] = mat[f][3][c] + ff->ambient[c] * mat[f][0][c], v->second[f][c] = 0.0f;
        v->color[f][3] = mat[f][1][3], v->second[f][3] = 0.0f;
    }
    float spec[2][3] = {};
    for (uint32_t i = 0; i < lamps; ++i) {
        const Lamp& p = lamp[i];
        const abi::PipeLight& l = ff->light[p.index];
        float dir[3] = {p.dir[0], p.dir[1], p.dir[2]}, k = 1.0f;
        if (l.position[3] != 0.0f) {
            const float iw = 1.0f / l.position[3];
            for (uint32_t c = 0; c < 3; ++c) dir[c] = l.position[c] * iw - e[c];
            const float dd = dot3(dir, dir), dist = fm::sqrt(dd);
            if (dist > 0.0f)
                for (float& c : dir) c /= dist;
            const float a = l.attenuation[0] + l.attenuation[1] * dist + l.attenuation[2] * dd;
            k = a > 0.0f ? 1.0f / a : 1.0f;
        }
        if (l.spot_cos != -1.0f) {
            const float sd = -dot3(dir, p.spot);
            if (sd < l.spot_cos) continue;
            if (l.spot_exponent != 0.0f) k *= fm::pow(fm::max(sd, 0.0f), l.spot_exponent);
        }
        float half[3] = {p.half[0], p.half[1], p.half[2]};
        if (local || l.position[3] != 0.0f) {
            for (uint32_t c = 0; c < 3; ++c) half[c] = dir[c] + (local ? view[c] : c == 2 ? 1.0f : 0.0f);
            normalize(half);
        }
        const float ndl = dot3(n, dir), ndh = dot3(n, half);
        for (uint32_t f = 0; f < (two_side ? 2u : 1u); ++f) {
            const float nl = fm::max(f ? -ndl : ndl, 0.0f), nh = f ? -ndh : ndh, sh = vmat >> 8 & 1u ? vm[8][f] : m[f].shininess;
            for (uint32_t c = 0; c < 3; ++c)
                v->color[f][c] += k * (l.ambient[c] * mat[f][0][c] + nl * l.diffuse[c] * mat[f][1][c]);
            if (!(nl > 0.0f) || !(nh > 0.0f)) continue;
            const float s = k * (sh > 0.0f ? fm::pow(nh, sh) : 1.0f);
            for (uint32_t c = 0; c < 3; ++c) spec[f][c] += s * l.specular[c] * mat[f][2][c];
        }
    }
    const bool sep = ff->light_flags & abi::kPipeLtSepSpecular;
    for (uint32_t f = 0; f < 2; ++f)
        for (uint32_t c = 0; c < 3; ++c) (sep ? v->second : v->color)[f][c] += spec[f][c];
    // clamped before interpolation (GL 2.1 section 2.14.6)
    for (uint32_t f = 0; f < 2; ++f)
        for (uint32_t c = 0; c < 4; ++c)
            v->color[f][c] = fm::clamp(v->color[f][c], 0.0f, 1.0f), v->second[f][c] = fm::clamp(v->second[f][c], 0.0f, 1.0f);
}

// GL 2.1 section 2.11.4, then the texture matrix
void Engine::texgen(TV* v, const float* obj, const float* n) const {
    float refl[3], sphere[2];
    bool have = false;
    for (uint32_t u = 0; u < units; ++u) {
        const pipe::FixedUnit& t = ff->unit[u];
        float* c = tc(v) + 4 * u;
        for (uint32_t k = 0; k < 4; ++k) {
            const PipeTexGen g = t.gen[k];
            if (g == PipeTexGen::kOff) continue;
            if ((g == PipeTexGen::kSphere || g == PipeTexGen::kReflection) && !have) {
                float e[3] = {v->eye[0], v->eye[1], v->eye[2]};
                normalize(e);
                const float two = 2.0f * dot3(n, e);
                for (uint32_t i = 0; i < 3; ++i) refl[i] = e[i] - two * n[i];
                const float z = refl[2] + 1.0f, l = refl[0] * refl[0] + refl[1] * refl[1] + z * z;
                const float m = l > 0.0f ? 0.5f * fm::rsqrt(l) : 0.0f;
                sphere[0] = refl[0] * m + 0.5f, sphere[1] = refl[1] * m + 0.5f, have = true;
            }
            switch (g) {
            case PipeTexGen::kObjectLinear: c[k] = dot4(obj, t.plane[k]); break;
            case PipeTexGen::kEyeLinear: c[k] = dot4(v->eye, t.plane[k]); break;
            case PipeTexGen::kSphere: c[k] = k < 2 ? sphere[k] : c[k]; break;
            case PipeTexGen::kReflection: c[k] = k < 3 ? refl[k] : c[k]; break;
            case PipeTexGen::kNormal: c[k] = k < 3 ? n[k] : c[k]; break;
            default: break;
            }
        }
        if (tex_id[u]) continue;
        const float in[4] = {c[0], c[1], c[2], c[3]};
        mul(t.matrix, in, c);
    }
}

void Engine::shade(uint32_t id, TV* v) {
    float obj[4], n[4] = {0, 0, 1, 0}, c[4];
    load(pos, id, obj);
    mul(mvp, obj, v->clip);
    if (need_eye) mul(ff->modelview, obj, v->eye);
    else v->eye[0] = v->eye[1] = v->eye[2] = v->eye[3] = 0.0f;
    if (need_normal) {
        load(normal, id, c);
        for (uint32_t r = 0; r < 3; ++r) n[r] = nm[r] * c[0] + nm[3 + r] * c[1] + nm[6 + r] * c[2];
        if (ff->light_flags & abi::kPipeLtNormalize) normalize(n);
    }
    load(color, id, c);
    if (lit) {
        float vm[abi::kPipeMatSlots][4];
        for (uint32_t m = vmat; m; m &= m - 1) {
            const auto i = static_cast<uint32_t>(__builtin_ctz(m));
            load(material[i], id, vm[i]);
        }
        light(v, n, c, vm);
    } else {
        float s[4] = {};
        if (sum) load(second, id, s);
        for (uint32_t f = 0; f < 2; ++f)
            for (uint32_t k = 0; k < 4; ++k)
                v->color[f][k] = fm::clamp(c[k], 0.0f, 1.0f), v->second[f][k] = k < 3 ? fm::clamp(s[k], 0.0f, 1.0f) : 0.0f;
    }
    for (uint32_t u = 0; u < units; ++u) load(tex[u], id, tc(v) + 4 * u);
    texgen(v, obj, n);

    v->fog = 1.0f;
    if (ff->fog != abi::PipeFog::kOff) {
        float z = v->eye[2];
        if (ff->frag_flags & abi::kPipeFragFogCoord) load(fog, id, n), z = n[0];
        z = fm::fabs(z);
        const float dz = ff->fog_density * z, span = ff->fog_end - ff->fog_start;
        const float f = ff->fog == abi::PipeFog::kLinear ? (span != 0.0f ? (ff->fog_end - z) / span : 1.0f)
                        : fm::exp(ff->fog == abi::PipeFog::kExp ? -dz : -dz * dz);
        v->fog = fm::clamp(f, 0.0f, 1.0f);
    }
    v->psize = point_size;
    if (ff->point_atten[0] != 1.0f || ff->point_atten[1] != 0.0f || ff->point_atten[2] != 0.0f) {
        const float dd = dot3(v->eye, v->eye);
        const float a = ff->point_atten[0] + ff->point_atten[1] * fm::sqrt(dd) + ff->point_atten[2] * dd;
        if (a > 0.0f) v->psize *= fm::rsqrt(a);
    }
    v->psize = fm::clamp(v->psize, ff->point_min, ff->point_max);

    v->edge = true;
    if (st->edge.on) {
        const uint64_t off = uint64_t{id} * st->edge.stride;
        if (off < st->edge.mem.size) v->edge = *reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(st->edge.mem.vram + off)) != 0;
    }
    finish(v);
}

float Engine::dist(const TV* v, uint32_t plane) const {
    const float* c = v->clip;
    switch (plane) {
    case 0: return half_z ? c[2] : c[2] + c[3];
    case 1: return c[3] - c[2];
    case 2: return c[0] - lim[0] * c[3];
    case 3: return lim[1] * c[3] - c[0];
    case 4: return c[1] - lim[2] * c[3];
    case 5: return lim[3] * c[3] - c[1];
    default: return dot4(v->eye, ff->clip[plane - kFrustum]);
    }
}

void Engine::window(TV* v) const {
    const float w = v->clip[3] > 1e-20f ? v->clip[3] : 1e-20f, iw = 1.0f / w;
    // inside the frustum but for rounding; a NaN that clipping made of huge numbers ends at the lower bound
    auto ndc = [iw](float c, float lo, float hi) { return c * iw > lo ? fm::min(c * iw, hi) : lo; };
    v->win[0] = cx + ndc(v->clip[0], lim[0], lim[1]) * sx, v->win[1] = cy + ndc(v->clip[1], lim[2], lim[3]) * sy;
    v->win[2] = cz + ndc(v->clip[2], half_z ? 0.0f : -1.0f, 1.0f) * sz, v->win[3] = fm::max(iw, 1e-20f);
}

void Engine::finish(TV* v) {
    v->code = 0;
    for (uint32_t m = codes; m; m &= m - 1) {
        const auto p = static_cast<uint32_t>(__builtin_ctz(m));
        if (!(dist(v, p) >= 0.0f)) v->code |= 1u << p; // NaN is outside of every plane
    }
    if (!v->code) window(v);
}

// Vertex k of a primitive, shaded unless it is in the cache; slots in pin[0 .. k) keep their vertices
TV* Engine::get(uint32_t id, uint32_t (&pin)[3], uint32_t k) {
    for (uint32_t i = 0; i < kCache; ++i)
        if (key[i] == id) return slot(pin[k] = i);
    auto pinned = [&] {
        for (uint32_t i = 0; i < k; ++i)
            if (pin[i] == next) return true;
        return false;
    };
    while (pinned()) next = (next + 1) % kCache;
    const uint32_t i = pin[k] = next;
    next = (next + 1) % kCache;
    shade(id, slot(i));
    key[i] = id;
    return slot(i);
}

bool Engine::flush() {
    if (nout && ok) {
        const Batch b{out.data(), ostride, nout, units, fill};
        ok = dev->draw_tris(dev, *st, b);
    }
    nout = 0;
    return ok;
}

uint32_t unorm8(float v) { return v > 0.0f ? static_cast<uint32_t>(static_cast<int32_t>(fm::min(v, 1.0f) * 255.0f + 0.5f)) : 0u; } // NaN: 0

// v as an output vertex with the colours of one face; flat: the provoking vertex with flat shading, else v
void Engine::store(float* o, const TV* v, uint32_t face, const TV* flat, float offset) const {
    Vertex& w = *reinterpret_cast<Vertex*>(o);
    const float *c = flat->color[face], *s = flat->second[face];
    w.x = v->win[0], w.y = v->win[1], w.z = fm::clamp(v->win[2] + offset, 0.0f, 1.0f), w.rhw = v->win[3];
    w.argb = unorm8(c[3]) << 24 | unorm8(c[0]) << 16 | unorm8(c[1]) << 8 | unorm8(c[2]);
    w.spec = unorm8(v->fog) << 24 | (sum ? unorm8(s[0]) << 16 | unorm8(s[1]) << 8 | unorm8(s[2]) : 0u);
    const float* t = tc(v);
    for (uint32_t i = 0; i < units * 4u; ++i) o[kHead + i] = fm::isfinite(t[i]) ? t[i] : 0.0f;
}

void Engine::kind(bool filled) {
    if (fill != filled) flush(), fill = filled;
}

float* Engine::append() {
    if (nout == kBatchVerts) flush(); // a multiple of 3, only full between triangles
    return out.data() + size_t{nout++} * ostride;
}

TV* Engine::lerp(const TV* a, const TV* b, float t) {
    if (scratch == kScratch) return nullptr;
    TV* n = slot(kCache + scratch++);
    auto mix = [t](float* o, const float* x, const float* y, uint32_t c) {
        for (uint32_t i = 0; i < c; ++i) o[i] = x[i] + (y[i] - x[i]) * t;
    };
    mix(reinterpret_cast<float*>(n), reinterpret_cast<const float*>(a), reinterpret_cast<const float*>(b), kLinear);
    mix(tc(n), tc(a), tc(b), units * 4u);
    n->psize = a->psize, n->code = 0, n->edge = true;
    return n;
}

// edges: bit k is set when the edge from vertex k to the next is a boundary of the polygon the triangle is part of
void Engine::tri(uint32_t a, uint32_t b, uint32_t c, uint32_t edges, uint32_t prov) {
    const abi::PipeCull cull = st->rs.cull;
    if (cull == abi::PipeCull::kFrontAndBack) return;
    uint32_t pin[3];
    TV* v[3] = {get(a, pin, 0), get(b, pin, 1), get(c, pin, 2)};
    if (v[0]->code & v[1]->code & v[2]->code) return;
    const uint32_t any = v[0]->code | v[1]->code | v[2]->code;
    uint8_t fl[2][kMaxPoly]; // bit 0: boundary edge, bit 1: vertex of the polygon
    for (uint32_t k = 0; k < 3; ++k) fl[0][k] = static_cast<uint8_t>(2u | (edges >> k & 1u));
    if (!any) return polygon(v, fl[0], 3, v[prov]);

    TV* poly[2][kMaxPoly] = {{v[0], v[1], v[2]}};
    uint32_t n = 3, cur = 0;
    scratch = 0;
    for (uint32_t m = any; m && n >= 3; m &= m - 1) {
        const auto p = static_cast<uint32_t>(__builtin_ctz(m));
        TV **in = poly[cur], **to = poly[cur ^ 1];
        uint8_t *fin = fl[cur], *fto = fl[cur ^ 1];
        uint32_t k = 0;
        for (uint32_t i = 0; i < n; ++i) {
            TV *x = in[i], *y = in[(i + 1) % n];
            const float dx = dist(x, p), dy = dist(y, p);
            const bool ix = dx >= 0.0f, iy = dy >= 0.0f;
            if (ix && k < kMaxPoly) to[k] = x, fto[k++] = fin[i];
            if (ix == iy) continue;
            // always from the inside vertex: neighbours sharing the edge get the same point
            TV* z = ix ? lerp(x, y, dx / (dx - dy)) : lerp(y, x, dy / (dy - dx));
            if (!z || k == kMaxPoly) return;
            to[k] = z, fto[k++] = ix ? 1 : fin[i] & 1; // the edge along the plane is a boundary
        }
        n = k, cur ^= 1;
    }
    if (n < 3) return;
    for (uint32_t i = 0; i < n; ++i)
        if (poly[cur][i]->code || !(fl[cur][i] & 2)) window(poly[cur][i]);
    polygon(poly[cur], fl[cur], n, v[prov]);
}

void Engine::polygon(TV* const* v, const uint8_t* fl, uint32_t n, const TV* prov) {
    float area = 0.0f, best = 0.0f;
    uint32_t bi = 1;
    for (uint32_t i = 1; i + 1 < n; ++i) {
        const float a = (v[i]->win[0] - v[0]->win[0]) * (v[i + 1]->win[1] - v[0]->win[1]) -
                        (v[i + 1]->win[0] - v[0]->win[0]) * (v[i]->win[1] - v[0]->win[1]);
        area += a;
        if (fm::fabs(a) > best) best = fm::fabs(a), bi = i;
    }
    if (!(area != 0.0f)) return;
    const bool front = (area < 0.0f) == ((flags & abi::kPipeRsFrontCcw) != 0u); // y down
    if (st->rs.cull == (front ? abi::PipeCull::kFront : abi::PipeCull::kBack)) return;
    const uint32_t face = front || !two_side ? 0 : 1;
    const abi::PipePolyMode mode = front ? st->rs.poly_front : st->rs.poly_back;
    float offset = 0.0f;
    if (flags & (mode == abi::PipePolyMode::kFill ? abi::kPipeRsOffsetFill
                 : mode == abi::PipePolyMode::kLine ? abi::kPipeRsOffsetLine : abi::kPipeRsOffsetPoint)) {
        const float *p = v[0]->win, *q = v[bi]->win, *r = v[bi + 1]->win;
        const float ax = q[0] - p[0], ay = q[1] - p[1], az = q[2] - p[2], bx = r[0] - p[0], by = r[1] - p[1], bz = r[2] - p[2];
        const float k = 1.0f / (ax * by - bx * ay);
        const float slope = fm::max(fm::fabs((az * by - bz * ay) * k), fm::fabs((bz * ax - az * bx) * k));
        offset = slope * st->rs.offset_factor + zunit * st->rs.offset_units;
        if (st->rs.offset_clamp > 0.0f) offset = fm::min(offset, st->rs.offset_clamp);
        else if (st->rs.offset_clamp < 0.0f) offset = fm::max(offset, st->rs.offset_clamp);
    }
    const bool flat = flags & abi::kPipeRsFlatShade;
    if (mode == abi::PipePolyMode::kFill) {
        kind(true);
        for (uint32_t i = 1; i + 1 < n; ++i)
            for (uint32_t k = 0; k < 3; ++k) {
                const TV* w = v[k ? i + k - 1 : 0];
                store(append(), w, face, flat ? prov : w, offset);
            }
        return;
    }
    if (mode == abi::PipePolyMode::kLine) at->stipple = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (mode == abi::PipePolyMode::kPoint) {
            if (fl[i] == 3) point(v[i], face, offset, flat ? prov : v[i]);
        } else if (fl[i] & 1) {
            line(v[i], v[(i + 1) % n], face, offset, flat ? prov : nullptr);
        }
    }
}

void Engine::line_prim(uint32_t ia, uint32_t ib) {
    uint32_t pin[3];
    const TV *a = get(ia, pin, 0), *b = get(ib, pin, 1);
    if (a->code & b->code) return;
    const TV* flat = flags & abi::kPipeRsFlatShade ? (flags & abi::kPipeRsFlatFirst ? a : b) : nullptr;
    float t0 = 0.0f, t1 = 1.0f;
    for (uint32_t m = a->code | b->code; m; m &= m - 1) {
        const auto p = static_cast<uint32_t>(__builtin_ctz(m));
        const float da = dist(a, p), db = dist(b, p);
        if (!(da >= 0.0f)) t0 = fm::max(t0, da / (da - db));
        else t1 = fm::min(t1, da / (da - db));
    }
    if (!(t0 < t1)) return;
    scratch = 0;
    const TV *x = a, *y = b;
    if (TV* n = a->code ? lerp(a, b, t0) : nullptr) window(n), x = n;
    if (TV* n = b->code ? lerp(a, b, t1) : nullptr) window(n), y = n;
    line(x, y, 0, 0.0f, flat);
}

void Engine::quad(const float (&corner)[4][kMaxOut]) {
    constexpr uint8_t kOrder[6] = {0, 1, 2, 0, 2, 3};
    kind(false);
    for (uint8_t k : kOrder) __builtin_memcpy(append(), corner[k], size_t{ostride} * 4u);
}

// The point at t between two output vertices: linear on the screen, texture coordinates with perspective
void lerp_out(float* o, const float* a, const float* b, float t, uint32_t floats) {
    for (uint32_t i = 0; i < 4; ++i) o[i] = a[i] + (b[i] - a[i]) * t;
    const Vertex &va = *reinterpret_cast<const Vertex*>(a), &vb = *reinterpret_cast<const Vertex*>(b);
    Vertex& vo = *reinterpret_cast<Vertex*>(o);
    auto bytes = [t](uint32_t x, uint32_t y) {
        uint32_t r = 0;
        for (uint32_t k = 0; k < 32; k += 8) {
            const float p = static_cast<float>(x >> k & 255u), q = static_cast<float>(y >> k & 255u);
            r |= static_cast<uint32_t>(static_cast<int32_t>(p + (q - p) * t + 0.5f)) << k;
        }
        return r;
    };
    vo.argb = bytes(va.argb, vb.argb), vo.spec = bytes(va.spec, vb.spec);
    for (uint32_t i = kHead; i < floats; ++i) o[i] = (a[i] * va.rhw + (b[i] * vb.rhw - a[i] * va.rhw) * t) / vo.rhw;
}

// Aliased lines (GL 2.1 sections 3.4.1, 3.4.2) as parallelograms of the line's width along the minor axis
void Engine::line(const TV* a, const TV* b, uint32_t face, float offset, const TV* flat) {
    const float dx = b->win[0] - a->win[0], dy = b->win[1] - a->win[1];
    const bool xmajor = fm::fabs(dx) >= fm::fabs(dy);
    const float major = xmajor ? dx : dy, len = fm::fabs(major), half = line_width * 0.5f;
    if (!(len > 0.0f)) return;
    float end[2][kMaxOut], corner[4][kMaxOut];
    store(end[0], a, face, flat ? flat : a, offset), store(end[1], b, face, flat ? flat : b, offset);
    // Back by the finest step common to the hardware: with an end on a pixel centre the first pixel is drawn and the
    // last one is not, in every direction
    for (float* e : end) e[0] -= dx * 0.0625f / len, e[1] -= dy * 0.0625f / len;
    auto piece = [&](const float* s, const float* e) {
        for (uint32_t k = 0; k < 4; ++k) {
            __builtin_memcpy(corner[k], k == 0 || k == 3 ? s : e, size_t{ostride} * 4u);
            corner[k][xmajor ? 1 : 0] += k < 2 ? -half : half;
        }
        quad(corner);
    };
    const uint32_t pattern = st->rs.line_pattern, factor = st->rs.line_factor;
    if (!(flags & abi::kPipeRsLineStipple) || pattern == 0xffffu) return piece(end[0], end[1]);
    // Distance from the start to the centre of the first pixel, and how many centres there are
    const float from = end[0][xmajor ? 0 : 1], to = major > 0.0f ? from : -from;
    const float lead = -fm::floor(0.5f - to) + 0.5f - to;
    const auto pixels = static_cast<uint32_t>(fm::iround(fm::max(-fm::floor(lead - fm::min(len, 65536.0f)), 0.0f)));
    auto on = [&](uint32_t i) { return (pattern >> (i / factor & 15u) & 1u) != 0u; };
    for (uint32_t i = 0, j; i < pixels; i = j) {
        const bool draw = on(at->stipple + i);
        for (j = i; j < pixels && on(at->stipple + j) == draw;) j += factor - (at->stipple + j) % factor;
        if (!draw) continue;
        float s[kMaxOut], e[kMaxOut]; // cut halfway between pixel centres
        lerp_out(s, end[0], end[1], i ? (static_cast<float>(i) + lead - 0.5f) / len : 0.0f, ostride);
        lerp_out(e, end[0], end[1], j < pixels ? (static_cast<float>(j) + lead - 0.5f) / len : 1.0f, ostride);
        piece(s, e), ++extra;
    }
    at->stipple += pixels;
}

void Engine::point_prim(uint32_t a) {
    uint32_t pin[3];
    const TV* v = get(a, pin, 0);
    if (!v->code) point(v, 0, 0.0f, v); // clipped by the centre
}

// Aliased points cover whole pixels (GL 2.1 section 3.3.1), sprites their exact square
void Engine::point(const TV* v, uint32_t face, float offset, const TV* flat) {
    const float size = sprites ? v->psize : fm::max(fm::round_even(v->psize), 1.0f);
    float x = v->win[0] - size * 0.5f, y = v->win[1] - size * 0.5f;
    if (!sprites) x = fm::floor(x + 0.5f), y = fm::floor(y + 0.5f);
    float corner[4][kMaxOut];
    for (uint32_t k = 0; k < 4; ++k) {
        float* o = corner[k];
        const bool right = k == 1 || k == 2, low = k >= 2;
        store(o, v, face, flat, offset);
        o[0] = x + (right ? size : 0.0f), o[1] = y + (low ? size : 0.0f);
        for (uint32_t u = 0; sprites && u < units; ++u) {
            if (!(ff->unit[u].flags & abi::kPipeEnvCoordReplace)) continue;
            float* t = o + kHead + 4 * u;
            t[0] = right ? 1.0f : 0.0f, t[1] = low != ((flags & abi::kPipeRsPointSpriteLowerLeft) != 0u) ? 1.0f : 0.0f;
            t[2] = 0.0f, t[3] = 1.0f;
        }
    }
    quad(corner);
}

// Vertex id of position i; restart: the index separates primitives
uint32_t Engine::index(uint32_t i, bool& restart) const {
    restart = false;
    if (!d->indexed) return d->first + i;
    const pipe::IndexBuffer& ib = st->ib;
    const uint64_t off = (uint64_t{d->first} + i) * ib.index_bytes;
    uint32_t raw = 0;
    if (off + ib.index_bytes <= ib.mem.size) {
        const auto* p = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(ib.mem.vram + off));
        raw = ib.index_bytes == 1 ? *p : ib.index_bytes == 2 ? gpu::sw::ld16(p) : gpu::sw::ld32(p);
    }
    restart = ib.restart && raw == (ib.restart_index & (0xffffffffu >> (32u - 8u * ib.index_bytes)));
    return raw + static_cast<uint32_t>(d->base_vertex);
}

void Engine::end_strip() {
    if (d->prim == PipePrim::kLineLoop && at->n >= 2) line_prim(at->b, at->first);
    at->n = 0, at->stipple = 0;
}

// Next vertex of the current strip; last: the strip or the draw ends with it
void Engine::put(uint32_t id, bool last) {
    Cursor& c = *at;
    const uint32_t n = c.n++;
    const bool first = flags & abi::kPipeRsFlatFirst;
    auto edge = [this](uint32_t v) -> uint32_t {
        if (!st->edge.on) return 1u;
        uint32_t pin[3];
        return get(v, pin, 0)->edge;
    };
    auto edges = [&](uint32_t x, uint32_t y, uint32_t z, uint32_t mask) {
        return mask & (edge(x) | edge(y) << 1 | edge(z) << 2);
    };
    switch (d->prim) {
    case PipePrim::kPoints: point_prim(id); break;
    case PipePrim::kLines:
        if (n & 1) c.stipple = 0, line_prim(c.b, id);
        break;
    case PipePrim::kLineLoop:
        if (!n) c.first = id;
        [[fallthrough]];
    case PipePrim::kLineStrip:
        if (n) line_prim(c.b, id);
        break;
    case PipePrim::kTriangles:
        if (n % 3 == 0) c.a = id;
        else if (n % 3 == 2) tri(c.a, c.b, id, edges(c.a, c.b, id, 7), first ? 0 : 2);
        break;
    case PipePrim::kTriangleStrip:
        // odd triangles swap two vertices to keep the orientation, not the provoking one
        if (n >= 2 && !(n & 1)) tri(c.a, c.b, id, 7, first ? 0 : 2);
        else if (n >= 2) first ? tri(c.a, id, c.b, 7, 0) : tri(c.b, c.a, id, 7, 2);
        c.a = c.b;
        break;
    case PipePrim::kTriangleFan:
        if (!n) c.first = id;
        else if (n >= 2) tri(c.first, c.b, id, 7, first ? 1 : 2);
        break;
    // Quads split along the diagonal to their last vertex
    case PipePrim::kQuads:
        if (n % 4 == 0) c.first = id;
        else if (n % 4 == 1) c.a = id;
        else if (n % 4 == 3)
            tri(c.first, c.a, id, edges(c.first, c.a, id, 5), 2), tri(c.a, c.b, id, edges(c.a, c.b, id, 3), 2);
        break;
    case PipePrim::kQuadStrip:
        if (n >= 3 && (n & 1)) tri(c.first, c.a, id, 3, 2), tri(c.b, c.first, id, 5, 2);
        c.first = c.a, c.a = c.b;
        break;
    case PipePrim::kPolygon:
        if (!n) c.first = id;
        else if (n >= 2) tri(c.first, c.b, id, edges(c.first, c.b, id, (n == 2 ? 1u : 0u) | 2u | (last ? 4u : 0u)), 0);
        break;
    default: break;
    }
    c.b = id;
}

Result Engine::run(uint32_t& budget) {
    if (!setup()) return Result::kFailed;
    Cursor& c = *at;
    for (;;) {
        bool restart, sep = false;
        const uint32_t id = index(c.pos, restart);
        const bool end = ++c.pos == d->count;
        if (restart) {
            end_strip();
        } else {
            if (!end && d->indexed && st->ib.restart) (void)index(c.pos, sep);
            put(id, end || sep);
        }
        if (end) {
            end_strip();
            c.pos = 0, ++c.instance;
            for (uint64_t& k : key) k = kNoKey; // attributes may step per instance
        }
        const uint32_t used = 1 + extra;
        extra = 0, budget = budget > used ? budget - used : 0;
        if (!ok) return Result::kFailed;
        if (c.instance == d->instances) return flush() ? Result::kDone : Result::kFailed;
        if (!budget) return flush() ? Result::kMore : Result::kFailed;
    }
}

Engine* g_engine; // one draw runs at a time, its buffers are kept

} // namespace

uint32_t tex_units(const pipe::State& st) {
    uint32_t m = 0;
    for (uint32_t u = 0; st.ff && u < abi::kPipeFixedUnits; ++u)
        if ((st.ff->unit[u].flags & abi::kPipeEnvEnable) && st.tex[1][u].bound()) m |= 1u << u;
    return m;
}

Result draw(FbDev* dev, const pipe::State& st, const pipe::Draw& d, Cursor& at, uint32_t& budget) {
    if (!dev->draw_tris || !st.ff || d.prim > PipePrim::kPolygon || (d.indexed && !st.ib.index_bytes)) return Result::kFailed;
    if (!d.count || at.instance >= d.instances || (st.rs.flags & abi::kPipeRsDiscard)) return Result::kDone;
    if (!g_engine && !(g_engine = gpu::make<Engine>())) return Result::kFailed;
    g_engine->dev = dev, g_engine->st = &st, g_engine->ff = st.ff, g_engine->d = &d, g_engine->at = &at;
    return g_engine->run(budget);
}

} // namespace fb::tnl
