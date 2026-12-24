// Host test of the NV30 / NV40 3D engine templates (nv40_3d.h) on the method-level model (nv40_3d_model.h): GLSL
// programs compiled for the VP and FP targets, sent through the push ring of a test device and drawn by the model;
// pixels read back with the test's own decoding. Devices: an nv-curie like NV40 (ring at a video memory offset,
// jumps from 0), the same with an NV30 class, and an RSX like one (big-endian GPU and vertex fetch, ring in the GART
// at a nonzero push address, no colour broadcast).
// nv40_3d_test
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "core/shader/glsl.h"
#include "drivers/nv-common/fp/fp.h"
#include "drivers/nv-common/nv40_3d.h"
#include "drivers/nv-common/test/nv40_3d_model.h"
#include "drivers/nv-common/vp/vp.h"

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

namespace {

namespace sh = gpu::shader;
namespace n = fb::nv40;
namespace fp = fb::nv::fp;
namespace vp = fb::nv::vp;

int g_checks = 0, g_fails = 0;
std::string g_test;

void check(bool ok, const char* what, double a = 0, double b = 0) {
    ++g_checks;
    if (ok) return;
    if (++g_fails <= 60) std::printf("FAIL [%s] %s (%g vs %g)\n", g_test.c_str(), what, a, b);
}

struct DevCfg {
    const char* name;
    bool curie, gpu_be, vertex_be, no_broadcast;
    uint32_t push_base, ring_words;
    bool push_in_gart;
};

constexpr uint32_t kVram = 8u << 20, kGart = 1u << 20;
constexpr uint32_t kPushOff = 0x700000, kFpOff = 0x600000, kVbOff = 0x500000, kTexOff = 0x400000;
constexpr uint32_t kColorOff = 0x000000, kColor1Off = 0x100000, kZetaOff = 0x200000, kSemOff = 0x40;

} // namespace

// The test device and its hooks, found by argument-dependent lookup (external linkage: not all are used)
namespace rig {

struct Dev {
    uint32_t put = 0, cur = 0, free = 0;
    bool dead = false;
    abi::IoRing* ring = nullptr;
    uint64_t fills = 0, blits = 0;
    fb::nv04::State2d s2d;
    const DevCfg* c = nullptr;
    nv40model::Model* m = nullptr;
    uint32_t get = 0;
    uint64_t clock = 0;
    std::string lock;
};
uint32_t mem_off(const Dev* d) { return d->c->push_in_gart ? 0x8000 : kPushOff; }
std::vector<uint8_t>& push_mem(Dev* d) { return d->c->push_in_gart ? d->m->gart : d->m->vram; }
uint32_t ring_get(Dev* d) { return d->get; }
void ring_put(Dev* d, uint32_t words) {
    d->put = words;
    if (!d->m->run(d->get, words, d->c->ring_words)) d->dead = true;
    d->get = words;
}
void ring_word(Dev* d, uint32_t v) { d->m->wr32(push_mem(d), mem_off(d) + 4ull * d->cur++, v, d->c->gpu_be); }
uint32_t ring_words(const Dev* d) { return d->c->ring_words - 1; }
uint32_t ring_base(const Dev* d) { return d->c->push_base; }
uint64_t now_us(Dev* d) { return d->clock += 1000; }
void sleep_ms(Dev*, uint32_t) {}
void lockup(Dev* d, const char* where) { d->dead = true, d->lock = where; }
uint64_t vram_usable(const Dev*) { return kVram; }
bool curie(const Dev* d) { return d->c->curie; }
uint32_t obj_3d(const Dev*) { return 0x31337000; }
uint32_t dma_vram(const Dev*) { return 0xfeed0000; }
uint32_t dma_gart(const Dev*) { return 0xfeed0001; }
uint32_t dma_sem(const Dev*) { return 0x66626660; }
volatile uint8_t* vram_cpu(Dev* d, uint32_t off) { return d->m->vram.data() + off; }
bool gpu_big_endian(const Dev* d) { return d->c->gpu_be; }
bool vertex_fetch_be(const Dev* d) { return d->c->vertex_be; }
bool rt_r8_as_b8(const Dev* d) { return d->c->gpu_be; }
bool no_rt_broadcast(const Dev* d) { return d->c->no_broadcast; }

} // namespace rig

namespace {

using rig::Dev;

// --- programs ---

struct Shaders {
    sh::glsl::Program prog;
    vp::Program vp;
    fp::Program fp;
    bool ok = false;
};
const char* g_why = nullptr;
bool build(const char* vs, const char* fs, const DevCfg& c, const fp::Key& key, Shaders& out) {
    sh::glsl::Options o;
    o.max_version = 120;
    sh::glsl::Shader v, f;
    if (!sh::glsl::compile(sh::Stage::kVertex, vs, std::strlen(vs), o, v) ||
        !sh::glsl::compile(sh::Stage::kFragment, fs, std::strlen(fs), o, f)) {
        std::printf("GLSL: %s%s\n", v.log.data(), f.log.data());
        return false;
    }
    if (!sh::glsl::link(v, f, nullptr, 0, out.prog)) return std::printf("link: %s\n", out.prog.log.data()), false;
    if (!vp::compile(out.prog.vs, c.curie ? vp::kNv40 : vp::kNv30, out.vp, &g_why)) return false;
    if (!fp::compile(out.prog.fs, c.curie ? fp::kNv40 : fp::kNv30, key, out.fp, &g_why)) return false;
    return out.ok = true;
}
int attrib(const Shaders& s, const char* name) {
    for (const sh::glsl::Attribute& a : s.prog.attribs)
        if (!std::strcmp(s.prog.str(a.name), name)) return a.location;
    return -1;
}

// Uniform buffers of a stage from name / value pairs
struct Uni {
    const char* name;
    float v[4];
};
std::vector<uint32_t> cbuf(const Shaders& s, uint32_t stage, const std::vector<Uni>& us) {
    std::vector<uint32_t> b(size_t(s.prog.uniform_vec4s[stage]) * 4, 0);
    for (const Uni& u : us) {
        uint32_t x = 0, el = 0;
        if (!sh::glsl::find_uniform(s.prog, u.name, std::strlen(u.name), x, el)) continue;
        const uint32_t off = s.prog.uniforms[x].offset[stage];
        if (off == sh::glsl::kNoSlot) continue;
        for (int k = 0; k < 4 && off + k < b.size(); ++k) std::memcpy(&b[off + k], &u.v[k], 4);
    }
    return b;
}

// --- scene ---

struct Scene {
    uint32_t w = 16, h = 16, colors = 1;
    uint32_t rt_fmt = n::kRtA8R8G8B8;
    bool swizzled = false, zeta = false, broadcast = false;
    std::vector<n::MethodValue> state;
};

struct Rig {
    DevCfg c;
    nv40model::Model m;
    Dev d;
    explicit Rig(const DevCfg& cfg) : c(cfg), m(model_cfg(cfg)) {
        m.vram.assign(kVram, 0), m.gart.assign(kGart, 0), m.sem.assign(4096, 0);
        d.c = &c, d.m = &m;
        d.put = d.cur = d.get = fb::nv04::kPushSkips, d.free = ring_words(&d) - d.cur;
        n::init_3d(&d);
        fb::nv04::push_kick(&d);
    }
    static nv40model::Config model_cfg(const DevCfg& c) {
        nv40model::Config m;
        m.curie = c.curie, m.gpu_be = c.gpu_be, m.vertex_fetch_be = c.vertex_be;
        m.obj_3d = 0x31337000, m.dma_vram = 0xfeed0000, m.dma_gart = 0xfeed0001, m.dma_sem = 0x66626660;
        m.push_base = c.push_base, m.push_in_gart = c.push_in_gart, m.push_off = c.push_in_gart ? 0x8000 : kPushOff;
        return m;
    }
    uint32_t pitch(const Scene& s) const { return s.swizzled ? 0 : 256; }
    void targets(const Scene& s) {
        n::Targets t;
        t.colors = s.colors, t.swizzled = s.swizzled, t.width = s.w, t.height = s.h, t.broadcast = s.broadcast;
        for (uint32_t i = 0; i < s.colors; ++i) t.color[i] = {i ? kColor1Off + (i - 1) * 0x40000 : kColorOff, pitch(s), s.rt_fmt};
        t.has_zeta = s.zeta, t.zeta = {kZetaOff, pitch(s), n::kRtZ24S8};
        n::set_targets(&d, t);
        const float sc[3] = {float(s.w) / 2, -float(s.h) / 2, 0.5f}, tr[3] = {float(s.w) / 2, float(s.h) / 2, 0.5f};
        n::set_viewport(&d, sc, tr, 0.0f, 1.0f, 0, 0, s.w, s.h);
        n::set_scissor(&d, 0, 0, 0, 0);
        // what each draw of the pipe layer sends: masks, faces, shading; then the scene's own
        const n::MethodValue base[] = {{n::kColorMask, 0x01010101}, {n::kShadeModel, n::kGlSmooth}, {n::kFrontFace, n::kGlCcw},
                                       {n::kCullFaceEnable, 0}, {n::kMrtColorMask, 0xfff0}};
        n::send_state(&d, base, c.curie ? 5 : 4);
        n::send_state(&d, s.state.data(), uint32_t(s.state.size()));
    }
    void programs(const Shaders& p, const std::vector<uint32_t>& vcb, const std::vector<uint32_t>& fcb) {
        n::load_vp(&d, p.vp.words.data(), p.vp.insns(), 0);
        std::vector<float> consts(p.vp.consts.size() * 4);
        for (size_t i = 0; i < p.vp.consts.size(); ++i) {
            const vp::Const& k = p.vp.consts[i];
            for (int c = 0; c < 4; ++c) {
                uint32_t bits = k.kind == vp::ConstKind::kUniform && k.index * 4 + c < vcb.size() ? vcb[k.index * 4 + c] : k.value[c];
                std::memcpy(&consts[i * 4 + c], &bits, 4);
            }
        }
        n::vp_consts(&d, 0, consts.data(), uint32_t(p.vp.consts.size()));
        uint32_t results = p.vp.result_en;
        for (uint32_t t = 0; t < 10; ++t)
            if (p.fp.texcoords >> t & 1) results |= t < 8 ? 0x4000u << t : 0x1000u << (t - 8);
        n::start_vp(&d, 0, p.vp.attribs, results);
        std::vector<uint32_t> words(p.fp.words.begin(), p.fp.words.end());
        for (const fp::Patch& pt : p.fp.patches) {
            const uint32_t idx = pt.index * 4 + pt.comp;
            words[pt.word] = fp::patch_value(pt, idx < fcb.size() ? fcb[idx] : 0);
        }
        n::write_fp(&d, kFpOff, words.data(), uint32_t(words.size()));
        n::bind_fp(&d, kFpOff, p.fp.control, p.fp.texcoords);
        n::set_coords(&d, 16, 0, 0);
    }
    // Vertices of vec4 attributes at their locations, interleaved, as the vertex fetch reads them
    void vertices(const std::vector<std::vector<float>>& attrs, const std::vector<int>& locs, uint32_t count) {
        const uint32_t stride = uint32_t(attrs.size()) * 16;
        std::vector<n::VtxArray> a(16);
        for (size_t i = 0; i < attrs.size(); ++i) {
            if (locs[i] < 0) continue;
            a[uint32_t(locs[i])] = {kVbOff + uint32_t(i) * 16, n::kVtxF32 | 4u << 4 | stride << 8};
            for (uint32_t v = 0; v < count; ++v)
                for (int k = 0; k < 4; ++k) {
                    uint32_t bits;
                    std::memcpy(&bits, &attrs[i][v * 4 + k], 4);
                    m.wr32(m.vram, kVbOff + v * stride + i * 16 + 4 * k, bits, c.vertex_be);
                }
        }
        n::set_arrays(&d, a.data(), 16);
    }
    // Pixel of the A8R8G8B8 target i as 0xAARRGGBB
    uint32_t pixel(const Scene& s, uint32_t i, uint32_t x, uint32_t y) const {
        const uint32_t base = i ? kColor1Off + (i - 1) * 0x40000 : kColorOff;
        const uint64_t a = base + (s.swizzled ? uint64_t(n::swizzle_index(x, y, 0, s.w, s.h, 1)) * 4 : uint64_t(y) * 256 + x * 4);
        return m.rd32(m.vram, a, c.gpu_be);
    }
    bool kick() {
        fb::nv04::push_kick(&d);
        if (!m.err.empty()) std::printf("  model: %s\n", m.err.c_str());
        if (std::getenv("NV3D_VERBOSE"))
            std::printf("  [%s] draws %llu triangles %llu quads %llu clears %llu\n", g_test.c_str(), (unsigned long long)m.draws,
                        (unsigned long long)m.tris, (unsigned long long)m.quads_shaded, (unsigned long long)m.clears);
        return !d.dead && m.err.empty();
    }
};

const char* kVsPass = "attribute vec4 pos, col;\nvarying vec4 c;\nvoid main() { gl_Position = pos; c = col; }\n";
const char* kFsPass = "varying vec4 c;\nvoid main() { gl_FragColor = c; }\n";

uint8_t to8(float v) { return uint8_t(std::lround(std::fmin(std::fmax(v, 0.0f), 1.0f) * 255.0f)); }
bool near8(uint32_t a, uint32_t b, int tol) {
    for (int k = 0; k < 32; k += 8)
        if (std::abs(int(a >> k & 255) - int(b >> k & 255)) > tol) return false;
    return true;
}

// A rectangle in NDC of one colour as two triangles
void rect(std::vector<float>& pos, std::vector<float>& col, float x0, float y0, float x1, float y1, float z, const float c[4]) {
    const float v[6][2] = {{x0, y0}, {x1, y0}, {x0, y1}, {x1, y0}, {x1, y1}, {x0, y1}};
    for (const auto& p : v) {
        pos.insert(pos.end(), {p[0], p[1], z, 1.0f});
        col.insert(col.end(), c, c + 4);
    }
}

void test_clear(const DevCfg& c) {
    g_test = std::string(c.name) + " clear";
    Rig r(c);
    Scene s;
    s.zeta = true;
    r.targets(s);
    n::clear(&r.d, n::kClearRgba | n::kClearDepth | n::kClearStencil, 0x80402010, 0xffffff00u | 0x5a);
    check(r.kick(), "kick");
    check(r.pixel(s, 0, 3, 7) == 0x80402010, "colour", r.pixel(s, 0, 3, 7), 0x80402010);
    check(r.m.rd32(r.m.vram, kZetaOff + 5 * 256 + 4 * 2, c.gpu_be) == 0xffffff5au, "zeta");
    // scissored, masked clear: green and alpha only inside
    n::set_scissor(&r.d, 4, 4, 8, 8);
    n::clear(&r.d, n::kClearG | n::kClearA, 0x11223344, 0);
    check(r.kick(), "kick 2");
    check(r.pixel(s, 0, 5, 5) == 0x11403310, "masked clear inside", r.pixel(s, 0, 5, 5), 0x11403310);
    check(r.pixel(s, 0, 2, 5) == 0x80402010, "masked clear outside");
}

void test_gradient(const DevCfg& c, bool swizzled) {
    g_test = std::string(c.name) + (swizzled ? " gradient swizzled" : " gradient");
    Rig r(c);
    Shaders p;
    if (!build(kVsPass, kFsPass, c, fp::Key{}, p)) return check(false, g_why ? g_why : "build");
    Scene s;
    s.swizzled = swizzled;
    r.targets(s);
    n::clear(&r.d, n::kClearRgba, 0, 0);
    r.programs(p, {}, {});
    // one triangle over the target with a colour per corner
    const std::vector<float> pos = {-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1};
    const std::vector<float> col = {1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1};
    r.vertices({pos, col}, {attrib(p, "pos"), attrib(p, "col")}, 3);
    n::draw_arrays(&r.d, n::kPrimTriangles, 0, 3);
    check(r.kick(), "kick");
    // red falls with x, green with y, at pixel centres (the target's rows go down from y = 1 in NDC)
    for (uint32_t y = 0; y < s.h; y += 3)
        for (uint32_t x = 0; x < s.w; x += 3) {
            const float nx = (float(x) + 0.5f) / float(s.w) * 2 - 1, ny = 1 - (float(y) + 0.5f) / float(s.h) * 2;
            const float g = (nx + 1) / 4, b = (ny + 1) / 4, rr = 1 - g - b;
            const uint32_t want = 0xffu << 24 | uint32_t(to8(rr)) << 16 | uint32_t(to8(g)) << 8 | to8(b);
            check(near8(r.pixel(s, 0, x, y), want, 2), "gradient pixel", r.pixel(s, 0, x, y), want);
        }
}

void test_depth_blend(const DevCfg& c) {
    g_test = std::string(c.name) + " depth blend";
    Rig r(c);
    Shaders p;
    if (!build(kVsPass, kFsPass, c, fp::Key{}, p)) return check(false, g_why ? g_why : "build");
    Scene s;
    s.zeta = true;
    s.state = {{n::kDepthFunc, n::kGlNever + 1}, {n::kDepthWriteEnable, 1}, {n::kDepthTestEnable, 1}};
    r.targets(s);
    n::clear(&r.d, n::kClearRgba | n::kClearDepth, 0xff000000, 0xffffff00);
    r.programs(p, {}, {});
    std::vector<float> pos, col;
    const float red[4] = {1, 0, 0, 1}, blue[4] = {0, 0, 1, 1}, half[4] = {0, 1, 0, 0.5f};
    rect(pos, col, -1, -1, 0.5f, 0.5f, 0.2f, red);   // near, drawn first
    rect(pos, col, -0.5f, -0.5f, 1, 1, 0.6f, blue);  // far: hidden where it overlaps
    r.vertices({pos, col}, {attrib(p, "pos"), attrib(p, "col")}, 12);
    n::draw_arrays(&r.d, n::kPrimTriangles, 0, 12);
    check(r.kick(), "kick");
    check(r.pixel(s, 0, 8, 8) == 0xffff0000, "overlap keeps the near red", r.pixel(s, 0, 8, 8));
    check(r.pixel(s, 0, 14, 1) == 0xff0000ff, "far blue alone", r.pixel(s, 0, 14, 1));
    // blending over it without depth: src alpha, one minus src alpha
    const n::MethodValue bl[] = {{n::kDepthTestEnable, 0}, {n::kBlendFuncEnable, 1}, {n::kBlendFuncSrc, 0x03020302},
                                 {n::kBlendFuncDst, 0x03030303}, {n::kBlendEquation, c.curie ? 0x80068006u : 0x8006u}};
    n::send_state(&r.d, bl, 5);
    std::vector<float> pos2, col2;
    rect(pos2, col2, -1, -1, 1, 1, 0.5f, half);
    r.vertices({pos2, col2}, {attrib(p, "pos"), attrib(p, "col")}, 6);
    n::draw_arrays(&r.d, n::kPrimTriangles, 0, 6);
    check(r.kick(), "kick 2");
    check(near8(r.pixel(s, 0, 8, 8), 0xbf808000u, 1), "blend over red", r.pixel(s, 0, 8, 8), 0xbf808000u);
}

void test_texture(const DevCfg& c, bool linear) {
    g_test = std::string(c.name) + (linear ? " texture linear layout" : " texture swizzled");
    if (!c.curie) return; // NV30 texture words are not modelled yet
    Rig r(c);
    Shaders p;
    const char* vs = "attribute vec4 pos, col;\nvarying vec2 t;\nvoid main() { gl_Position = pos; t = col.xy; }\n";
    const char* fs = "uniform sampler2D s;\nvarying vec2 t;\nvoid main() { gl_FragColor = texture2D(s, t); }\n";
    if (!build(vs, fs, c, fp::Key{}, p)) return check(false, g_why ? g_why : "build");
    Scene s;
    s.w = s.h = 8;
    r.targets(s);
    r.programs(p, {}, {});
    // 8x8 A8R8G8B8 texels, value from the coordinates
    auto texel = [](uint32_t x, uint32_t y) { return 0xff000000u | (x * 31) << 16 | (y * 29) << 8 | ((x ^ y) * 17); };
    for (uint32_t y = 0; y < 8; ++y)
        for (uint32_t x = 0; x < 8; ++x) {
            const uint64_t a = kTexOff + (linear ? uint64_t(y) * 64 + x * 4 : uint64_t(n::swizzle_index(x, y, 0, 8, 8, 1)) * 4);
            r.m.wr32(r.m.vram, a, texel(x, y), c.gpu_be);
        }
    n::TexUnit t;
    const uint8_t src[4] = {n::kSwzTexel, n::kSwzTexel, n::kSwzTexel, n::kSwzTexel}, comp[4] = {2, 1, 0, 3}; // B G R A memory
    t.offset = kTexOff;
    t.format = n::kTexDma0 | n::kTexNoBorder | n::kTex2D | n::kTexA8R8G8B8 << 8 | n::kTexNv40Bit15 | 1u << 16 |
               (linear ? n::kTexLinear : 0u);
    t.wrap = 3 | 3u << 8 | 3u << 16;
    t.enable = n::kTexEnable40;
    t.swizzle = n::tex_swizzle(src, comp);
    t.filter = 0x2000 | 0x00010000 | 0x01000000; // nearest
    t.npot = 8u << 16 | 8;
    t.size1 = 1u << 20 | (linear ? 64u : 0u);
    n::set_texture(&r.d, 0, t);
    std::vector<float> pos, col;
    const float v[6][4] = {{-1, -1, 0, 1}, {1, -1, 1, 1}, {-1, 1, 0, 0}, {1, -1, 1, 1}, {1, 1, 1, 0}, {-1, 1, 0, 0}};
    for (const auto& q : v) pos.insert(pos.end(), {q[0], q[1], 0, 1}), col.insert(col.end(), {q[2], q[3], 0, 0});
    r.vertices({pos, col}, {attrib(p, "pos"), attrib(p, "col")}, 6);
    n::draw_arrays(&r.d, n::kPrimTriangles, 0, 6);
    check(r.kick(), "kick");
    for (uint32_t y = 0; y < 8; ++y)
        for (uint32_t x = 0; x < 8; ++x) check(r.pixel(s, 0, x, y) == texel(x, y), "texel", r.pixel(s, 0, x, y), texel(x, y));
}

// broadcast: gl_FragColor to both targets, by the program (fp::Key::targets) or with hw by the RT_ENABLE without MRT
void test_mrt(const DevCfg& c, bool broadcast, bool hw = false) {
    g_test = std::string(c.name) + (hw ? " colour broadcast" : broadcast ? " gl_FragColor to two targets" : " two targets");
    if (hw && c.no_broadcast) return;
    Rig r(c);
    Shaders p;
    const char* fs = broadcast ? "varying vec4 c;\nvoid main() { gl_FragColor = c.bgra; }\n"
                               : "varying vec4 c;\nvoid main() { gl_FragData[0] = c; gl_FragData[1] = c.bgra; }\n";
    fp::Key key;
    // devices without the broadcast get gl_FragColor copied by the program and the MRT mode
    if (broadcast && !hw) key.targets = 2;
    if (!build(kVsPass, fs, c, key, p)) return check(false, g_why ? g_why : "build");
    Scene s;
    s.colors = 2, s.broadcast = hw;
    r.targets(s);
    r.programs(p, {}, {});
    std::vector<float> pos, col;
    const float k[4] = {0.25f, 0.5f, 0.75f, 1};
    rect(pos, col, -1, -1, 1, 1, 0.5f, k);
    r.vertices({pos, col}, {attrib(p, "pos"), attrib(p, "col")}, 6);
    n::draw_arrays(&r.d, n::kPrimTriangles, 0, 6);
    check(r.kick(), "kick");
    const uint32_t a = 0xff4080bf, b = 0xffbf8040;
    check(near8(r.pixel(s, 0, 3, 3), broadcast ? b : a, 1), "target 0", r.pixel(s, 0, 3, 3));
    check(near8(r.pixel(s, 1, 3, 3), b, 1), "target 1", r.pixel(s, 1, 3, 3));
}

void test_uniforms_wrap(const DevCfg& c) {
    g_test = std::string(c.name) + " uniforms and ring wraps";
    Rig r(c);
    Shaders p;
    const char* vs = "attribute vec4 pos;\nuniform vec4 off;\nvoid main() { gl_Position = pos + off; }\n";
    const char* fs = "uniform vec4 k;\nvoid main() { gl_FragColor = k; }\n";
    if (!build(vs, fs, c, fp::Key{}, p)) return check(false, g_why ? g_why : "build");
    Scene s;
    r.targets(s);
    n::clear(&r.d, n::kClearRgba, 0, 0);
    std::vector<float> pos, col;
    const float z[4] = {};
    rect(pos, col, -1, -1, -0.75f, -0.75f, 0.5f, z);
    r.vertices({pos}, {attrib(p, "pos")}, 6);
    // a 2x2 pixel square per draw, moved by a uniform, its colour from the fragment program's patched constant
    for (uint32_t i = 0; i < 64; ++i) {
        const float ox = float(i % 8) * 0.25f, oy = float(i / 8) * 0.25f;
        const float kv[4] = {float(i) / 63.0f, 1 - float(i) / 63.0f, 0.5f, 1};
        r.programs(p, cbuf(p, sh::glsl::kLinkVertex, {{"off", {ox, oy, 0, 0}}}), cbuf(p, sh::glsl::kLinkFragment, {{"k", {kv[0], kv[1], kv[2], kv[3]}}}));
        n::draw_arrays(&r.d, n::kPrimTriangles, 0, 6);
        fb::nv04::push_kick(&r.d);
    }
    check(r.kick(), "kick");
    check(r.d.lock.empty(), r.d.lock.c_str());
    for (uint32_t i = 0; i < 64; ++i) {
        const uint32_t x = (i % 8) * 2, y = 15 - (i / 8) * 2;
        const uint32_t want = 0xff000000u | uint32_t(to8(float(i) / 63.0f)) << 16 | uint32_t(to8(1 - float(i) / 63.0f)) << 8 | 0x80;
        check(near8(r.pixel(s, 0, x, y), want, 1), "square colour", r.pixel(s, 0, x, y), want);
    }
    n::sem_release(&r.d, kSemOff, 0xc0ffee);
    check(r.kick(), "semaphore kick");
    check(r.m.rd32(r.m.sem, kSemOff, c.gpu_be) == 0xc0ffee, "semaphore value");
}

void test_r8(const DevCfg& c) {
    g_test = std::string(c.name) + " R8 as B8";
    if (!c.gpu_be) return;
    Rig r(c);
    Shaders p;
    fp::Key key;
    key.remap[0] = fp::Remap::kRtoB;
    if (!build(kVsPass, kFsPass, c, key, p)) return check(false, g_why ? g_why : "build");
    Scene s;
    s.rt_fmt = n::kRtB8;
    r.targets(s);
    r.programs(p, {}, {});
    std::vector<float> pos, col;
    const float k[4] = {0.6f, 0.1f, 0.2f, 1};
    rect(pos, col, -1, -1, 1, 1, 0.5f, k);
    r.vertices({pos, col}, {attrib(p, "pos"), attrib(p, "col")}, 6);
    n::draw_arrays(&r.d, n::kPrimTriangles, 0, 6);
    check(r.kick(), "kick");
    check(r.m.vram[kColorOff + 2 * 256 + 5] == to8(0.6f), "red in the B8 byte", r.m.vram[kColorOff + 2 * 256 + 5]);
}

const DevCfg kDevs[] = {
    {"nv43", true, false, false, false, 0, 4096, false},
    {"nv43 small ring", true, false, false, false, 0, 600, false},
    {"nv34", false, false, false, false, 0, 4096, false},
    {"rsx", true, true, true, true, 0x0d008000, 1024, true},
};

} // namespace

int main(int argc, char** argv) {
    const char* only = argc > 1 ? argv[1] : nullptr;
    for (const DevCfg& c : kDevs) {
        if (only && std::strcmp(only, c.name)) continue;
        test_clear(c);
        test_gradient(c, false);
        test_gradient(c, true);
        test_depth_blend(c);
        test_texture(c, false);
        test_texture(c, true);
        test_mrt(c, false);
        test_mrt(c, true);
        test_mrt(c, true, true);
        test_uniforms_wrap(c);
        test_r8(c);
    }
    std::printf("NV40 3D TEST %s (%d checks, %d failures)\n", g_fails ? "FAIL" : "PASS", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
