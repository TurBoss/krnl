// Host test of converted primitives: points, lines, polygon modes, line stipple, smooth lines and points and mixed
// interpolation go through hook_raster (prims batch, fragment variants); a triangle rasterizer with the software
// pipe's rule feeds the coefficient planes to the fragment code on the USC model, against the software pipe
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include "drivers/pvr-rogue/pipe.cc"
#include "drivers/pvr-rogue/test/rogue_model.h"
#include "core/util/geom_rules.h"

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
uint64_t g_pixels = 0, g_quads = 0;
std::mt19937 g_rng(20261224u);
bool g_verbose = false;

uint32_t rnd(uint32_t n) { return n ? static_cast<uint32_t>(g_rng() % n) : 0u; }
float rndf(float a, float b) { return a + (b - a) * static_cast<float>(g_rng() % 1000000u) / 1000000.0f; }

constexpr uint32_t kW = 64, kH = 64;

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
Sh* vs_shader(bool psize) {
    Sh* s = new Sh;
    S::Module& m = s->m;
    m.stage = S::Stage::kVertex;
    m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kPosition)), S::isrc(m.input(S::Sem::kGeneric, 0)));
    m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kColor, 0)), S::isrc(m.input(S::Sem::kGeneric, 1)));
    const uint32_t a2 = m.input(S::Sem::kGeneric, 2);
    m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kGeneric, 0)), S::isrc(a2));
    if (psize) m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kPointSize, 0, 0x1)), S::isrc(a2, S::swz_rep(3)));
    return finish(s);
}

enum class Fs { kColor, kPointCoord, kMixed, kFragCoord, kFrontFace };
Sh* fs_shader(Fs k, S::Interp gen = S::Interp::kSmooth) {
    Sh* s = new Sh;
    S::Module& m = s->m;
    m.stage = S::Stage::kFragment;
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
    return 0x80000000u | ((x * 37u + y * 11u) & 0x3fu) << 16 | ((x * 5u + y * 53u) & 0x3fu) << 8 | ((x ^ y) & 0x3fu);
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
};

// Plane A x + B y + C through three values at the hardware vertex positions
void plane(const gpu::sw::RasterVertex* t, const float* f, float* abc) {
    const double x0 = t[0].x, y0 = t[0].y, dx1 = t[1].x - x0, dy1 = t[1].y - y0, dx2 = t[2].x - x0, dy2 = t[2].y - y0;
    const double det = dx1 * dy2 - dx2 * dy1, d1 = double(f[1]) - f[0], d2 = double(f[2]) - f[0];
    const double a = det != 0.0 ? (d1 * dy2 - d2 * dy1) / det : 0.0, b = det != 0.0 ? (dx1 * d2 - dx2 * d1) / det : 0.0;
    abc[0] = static_cast<float>(a), abc[1] = static_cast<float>(b), abc[2] = static_cast<float>(f[0] - a * x0 - b * y0);
}

// Draws the jobs into the target: coverage as the software pipe's rasterizer (top-left rule) on the card's grid at the
// pixel centres the hardware samples (integer coordinates of the shifted vertices), fragments on the USC model
bool model_draw(uint8_t* target, uint32_t pitch, const char* name) {
    for (const Job& j : g_jobs) {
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
                    for (uint32_t l = 0; l < 4; ++l) {
                        const int32_t x = qx + int32_t(l & 1), y = qy + int32_t(l >> 1);
                        q.x[l] = float(x), q.y[l] = float(y);
                        if (x >= 0 && y >= 0 && x < int32_t(kW) && y < int32_t(kH)) std::memcpy(&q.pixout[0][l], target + y * pitch + x * 4, 4);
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
                        std::memcpy(target + y * pitch + x * 4, &q.pixout[0][l], 4);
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

// Vertices: position (clip space), colour, generic 0 (.w: point size)
bool run_case(const Case& c, const std::vector<float>& verts) {
    if (const char* only = getenv("PRIM_ONLY"); only && std::strcmp(only, c.name)) return true;
    ++g_checks;
    std::vector<uint8_t> ref(kW * kH * 4), hw(kW * kH * 4);
    for (uint32_t y = 0; y < kH; ++y)
        for (uint32_t x = 0; x < kW; ++x) {
            const uint32_t b = background(x, y);
            std::memcpy(&ref[(y * kW + x) * 4], &b, 4), std::memcpy(&hw[(y * kW + x) * 4], &b, 4);
        }
    P::State st;
    st.ncolor = 1;
    st.color[0].fmt = abi::PipeFmt::kR8G8B8A8Unorm, st.color[0].width = kW, st.color[0].height = kH, st.color[0].pitch = kW * 4;
    st.color[0].mem = {reinterpret_cast<uintptr_t>(ref.data()), ref.size()};
    st.vp = {0, 0, float(kW), float(kH), 0, 1};
    st.rs = c.rs;
    st.rs.subpixel_bits = 4; // the reference on the card's grid
    Sh* vs = vs_shader(c.psize);
    Sh* fs = fs_shader(c.fs, c.gen);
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
    if (c.logic) {
        st.blend[0].logic = true, st.blend[0].logic_op = static_cast<abi::PipeLogicOp>(c.logic - 1u);
        st.blend[0].color_mask = c.mask;
    }
    P::Draw d;
    d.prim = c.prim, d.count = c.count;
    if (!gpu::sw::sw_pipe_draw(nullptr, UINT64_MAX, st, d)) {
        std::printf("FAIL %s: software pipe\n", c.name);
        return ++g_fail, false;
    }
    st.color[0].mem = {reinterpret_cast<uintptr_t>(hw.data()), hw.size()};
    st.rs.subpixel_bits = 0; // the driver brings its grid
    fb::FbDev dev{};
    g_jobs.clear();
    const Result r = hook_raster(&dev, st, d);
    if (r != Result::kSubmitted) {
        std::printf("FAIL %s: hook_raster %s: %s\n", c.name, r == Result::kDeclined ? "declined" : "failed",
                    dev.pipe_reason ? dev.pipe_reason : "?");
        return ++g_fail, false;
    }
    if (!model_draw(hw.data(), kW * 4, c.name)) return ++g_fail, false;
    uint32_t bad = 0, worst = 0, wx = 0, wy = 0;
    for (uint32_t i = 0; i < kW * kH; ++i) {
        uint32_t dmax = 0;
        for (uint32_t k = 0; k < 4; ++k) {
            const int dd = std::abs(int(ref[i * 4 + k]) - int(hw[i * 4 + k]));
            dmax = std::max(dmax, uint32_t(dd));
        }
        if (dmax > c.tol) ++bad;
        if (dmax > worst) worst = dmax, wx = i % kW, wy = i / kW;
    }
    ppm((std::string(c.name) + "_ref").c_str(), ref.data()), ppm((std::string(c.name) + "_hw").c_str(), hw.data());
    if (bad > c.bad_ok) {
        uint32_t a, b;
        std::memcpy(&a, &ref[(wy * kW + wx) * 4], 4), std::memcpy(&b, &hw[(wy * kW + wx) * 4], 4);
        std::printf("FAIL %s: %u pixels differ by more than %u, worst %u at %u,%u (software %08x, model %08x)\n", c.name, bad,
                    c.tol, worst, wx, wy, a, b);
        return ++g_fail, false;
    }
    if (g_verbose) std::printf("ok %s: worst %u, %u above\n", c.name, worst, bad);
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

void logic_front() {
    for (int i = 0; i < 48; ++i) {
        Case c("logic ops");
        c.prim = abi::PipePrim::kTriangles, c.count = 3 * (1 + rnd(4)), c.logic = 1 + i % 16;
        c.mask = rnd(3) ? 0xf : static_cast<uint8_t>(rnd(16));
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

} // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i)
        if (!std::strcmp(argv[i], "-v")) g_verbose = true;
    points();
    lines();
    polygon_modes();
    polygon_stipple();
    logic_front();
    mixed_inputs();
    for (Sh* s : g_shaders) gpu::sw::sw_shader_destroy(s->h), delete s;
    std::printf("prim_test: %d cases, %d failed, %llu quads, %llu pixels on the model\n", g_checks, g_fail,
                static_cast<unsigned long long>(g_quads), static_cast<unsigned long long>(g_pixels));
    return g_fail ? 1 : 0;
}
