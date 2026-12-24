// Host test of the AGX draw encoder: words decoded by hand from cmdbuf.xml, the programs they reference run on the
// interpreter with the inputs the decoded bindings select
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/apple-agx/encode.h"
#include "agx_sim.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

using namespace fb::apple_agx;
namespace sh = gpu::shader;
namespace pp = gpu::pipe;
using agxsim::f;
using agxsim::u;
using sh::Op;

namespace {

int passed = 0, failed = 0;
void check(const char* name, bool ok) {
    ok ? ++passed : ++failed;
    if (!ok) std::printf("FAIL %s\n", name);
}
void check_eq(const char* name, uint64_t got, uint64_t want) {
    const bool ok = got == want;
    ok ? ++passed : ++failed;
    if (!ok) std::printf("FAIL %s: got 0x%llx want 0x%llx\n", name, (unsigned long long)got, (unsigned long long)want);
}
void check_f(const char* name, float got, float want) {
    const float d = got - want;
    const bool ok = d < 1e-5f && d > -1e-5f;
    ok ? ++passed : ++failed;
    if (!ok) std::printf("FAIL %s: got %g want %g\n", name, got, want);
}

constexpr uint64_t kUscBase = 0x100000000ull, kVramVa = 0x4000000000ull;

// GPU memory model: allocations at their addresses, gpu-srv memory at kVramVa
struct Mock {
    std::map<uint64_t, std::vector<uint8_t>> mem;
    std::vector<uint8_t> vram = std::vector<uint8_t>(1 << 20);
    uint64_t next_usc = kUscBase + 0x10000, next_data = 0x300000000ull;
    int code_allocs = 0, code_frees = 0;
    bool fail = false;
    enc::Gpu gpu() {
        enc::Gpu g;
        g.ctx = this;
        g.alloc = [](void* c, uint64_t bytes, uint32_t align, bool usc, uint64_t& va, uint8_t*& cpu) {
            Mock& m = *static_cast<Mock*>(c);
            if (m.fail || !bytes || (align & (align - 1))) return false;
            uint64_t& next = usc ? m.next_usc : m.next_data;
            va = (next + align - 1) & ~uint64_t{align - 1};
            next = va + bytes;
            cpu = (m.mem[va] = std::vector<uint8_t>(bytes)).data();
            return true;
        };
        g.code_alloc = [](void* c, uint64_t bytes, uint64_t& va, uint8_t*& cpu) {
            Mock& m = *static_cast<Mock*>(c);
            ++m.code_allocs;
            va = (m.next_usc + 127) & ~uint64_t{127};
            m.next_usc = va + bytes;
            cpu = (m.mem[va] = std::vector<uint8_t>(bytes)).data();
            return true;
        };
        g.code_free = [](void* c, uint64_t va) {
            Mock& m = *static_cast<Mock*>(c);
            m.code_frees += m.mem.erase(va) ? 1 : 0;
        };
        g.va = [](void*, uint64_t vram) { return kVramVa + vram; };
        g.cpu = [](void* c, uint64_t vram) -> const uint8_t* { return static_cast<Mock*>(c)->vram.data() + vram; };
        g.usc_base = kUscBase;
        return g;
    }
    // Bytes from va to the end of the allocation holding it
    const uint8_t* at(uint64_t va, size_t n, size_t* avail = nullptr) const {
        if (va >= kVramVa && va + n <= kVramVa + vram.size()) {
            if (avail) *avail = kVramVa + vram.size() - va;
            return vram.data() + (va - kVramVa);
        }
        auto it = mem.upper_bound(va);
        if (it == mem.begin()) return nullptr;
        --it;
        if (va + n > it->first + it->second.size()) return nullptr;
        if (avail) *avail = it->first + it->second.size() - va;
        return it->second.data() + (va - it->first);
    }
};

uint64_t bits(const uint8_t* p, uint32_t start, uint32_t size) {
    uint64_t v = 0;
    for (uint32_t i = 0; i < size; ++i) v |= uint64_t{(p[(start + i) / 8] >> ((start + i) % 8)) & 1u} << i;
    return v;
}
uint32_t w32(const uint8_t* p) { return static_cast<uint32_t>(bits(p, 0, 32)); }

// USC words (cmdbuf.xml:640-735), walked to the end marker
struct UscBinding {
    uint32_t start = 0, count = 0;
    uint64_t buffer = 0;
};
struct Usc {
    std::vector<UscBinding> uniforms, textures, samplers;
    bool shared = false, shared_used = false, has_shader = false, has_regs = false, frag_props = false;
    uint32_t shared_layout = 0, sample_stride8 = 0;
    uint64_t code = 0;
    bool loads_varyings = false;
    uint32_t unk2 = 0, reg_groups = 0, regs_unk1 = 0, regs_unk4 = 0;
    bool early_z = false;
    bool ok = false;
};
Usc decode_usc(const Mock& m, uint64_t va) {
    Usc u;
    size_t avail = 0;
    const uint8_t* p = m.at(va, 1, &avail);
    for (size_t o = 0; p && o < avail;) {
        const uint8_t* q = p + o;
        switch (q[0]) {
        case 0x1d: case 0x3d: { // Uniform (high): start halves 8, size groups(1) 20, buffer shr(2) 26
            const uint32_t n = static_cast<uint32_t>(bits(q, 20, 6));
            u.uniforms.push_back({static_cast<uint32_t>(bits(q, 8, 8)) + (q[0] == 0x3d ? 256u : 0u), n ? n : 64u,
                                  bits(q, 26, 38) << 2});
            o += 8;
            break;
        }
        case 0xdd: u.textures.push_back({uint32_t(bits(q, 8, 8)), uint32_t(bits(q, 20, 7)), bits(q, 27, 36) << 3}), o += 8; break;
        case 0x9d: u.samplers.push_back({uint32_t(bits(q, 8, 8)), uint32_t(bits(q, 20, 7)), bits(q, 27, 36) << 3}), o += 8; break;
        case 0x4d:
            u.shared = true, u.shared_used = bits(q, 8, 1), u.shared_layout = uint32_t(bits(q, 10, 6));
            u.sample_stride8 = uint32_t(bits(q, 20, 4)), o += 4;
            break;
        case 0x0d:
            u.has_shader = true, u.loads_varyings = bits(q, 8, 1), u.unk2 = uint32_t(bits(q, 10, 6)), u.code = bits(q, 16, 32);
            o += 6;
            break;
        case 0x8d:
            u.has_regs = true, u.reg_groups = uint32_t(bits(q, 8, 5)), u.regs_unk1 = uint32_t(bits(q, 13, 1));
            u.regs_unk4 = uint32_t(bits(q, 24, 8)), o += 4;
            break;
        case 0x58: u.frag_props = true, u.early_z = bits(q, 8, 1), o += 4; break;
        case 0x88: u.ok = true; return u;
        default: return u;
        }
    }
    return u;
}

// Uniform registers as the bindings load them
void load_uniforms(const Mock& m, const Usc& u, agxsim::Machine& s) {
    for (const UscBinding& b : u.uniforms) {
        const uint8_t* p = m.at(b.buffer, 2 * b.count);
        check("uniform buffer mapped", p);
        if (!p) continue;
        for (uint32_t h = 0; h < b.count; ++h) s.ureg[b.start + h] = static_cast<uint16_t>(p[2 * h] | p[2 * h + 1] << 8);
    }
}

std::vector<uint8_t> code_at(const Mock& m, uint64_t va) {
    size_t avail = 0;
    const uint8_t* p = m.at(va, 1, &avail);
    return p ? std::vector<uint8_t>(p, p + avail) : std::vector<uint8_t>();
}

void map_memory(const Mock& m, agxsim::Machine& s) {
    for (const auto& [va, bytes] : m.mem) s.mem[va] = bytes;
    s.mem[kVramVa] = m.vram;
}

// Control stream (cmdbuf.xml:738-1009)
struct Vdm {
    bool state = false, vs_w0 = false, vs_w1 = false, outputs = false, unknown = false;
    uint32_t vs_word0 = 0;
    uint64_t vs_pipeline = 0;
    uint32_t out1 = 0, out2 = 0, flat = 0;
    uint64_t ppp = 0;
    uint32_t ppp_words = 0;
    bool draw = false;
    uint32_t prim = 0, count = 0, instances = 0, start = 0;
    bool indexed = false;
    uint64_t ib = 0;
    uint32_t ib_size = 0, index_size = 0;
    bool terminated = false;
    size_t bytes = 0;
};
size_t decode_draw(const uint8_t* p, Vdm& v) {
    size_t o = 0;
    const uint32_t h = w32(p);
    check_eq("vdm state type", bits(p, 29, 3), 2);
    v.state = true;
    o = 4;
    if (h & 1) o += 4; // restart index
    if (h & 2) v.vs_w0 = true, v.vs_word0 = w32(p + o), o += 4;
    if (h & 4) v.vs_w1 = true, v.vs_pipeline = bits(p + o, 6, 26) << 6, o += 4;
    if (h & 8) v.outputs = true, v.out1 = uint32_t(bits(p + o, 0, 8)), v.out2 = uint32_t(bits(p + o, 8, 8)), o += 4;
    if (h & 32) v.unknown = true, v.flat = uint32_t(bits(p + o, 0, 2)), o += 4;
    o = (o + 7) & ~size_t{7}; // VDM blocks are padded to 8 bytes (cmdbuf.xml:737)
    check_eq("ppp update type", bits(p + o, 29, 3), 0);
    v.ppp = bits(p + o, 0, 8) << 32 | bits(p + o, 32, 32);
    v.ppp_words = uint32_t(bits(p + o, 8, 8));
    o += 8;
    check_eq("index list type", bits(p + o, 29, 3), 3);
    const uint8_t* il = p + o;
    v.draw = true, v.prim = uint32_t(bits(il, 8, 8)), v.index_size = uint32_t(bits(il, 17, 3));
    o += 4;
    if (bits(il, 21, 1)) v.indexed = true, v.ib = bits(il, 0, 8) << 32 | w32(p + o), o += 4;
    if (bits(il, 22, 1)) v.count = w32(p + o), o += 4;
    if (bits(il, 23, 1)) v.instances = w32(p + o), o += 4;
    if (bits(il, 24, 1)) v.start = w32(p + o), o += 4;
    if (bits(il, 20, 1)) v.ib_size = w32(p + o) << 2, o += 4;
    return o;
}

// PPP update (cmdbuf.xml:419-641): blocks in header bit order
struct Ppp {
    uint32_t header = 0, views = 0;
    uint32_t fc = 0, face = 0, face2 = 0, dbs = 0, osel = 0, counts32 = 0, cull = 0, output_size = 0;
    float vp[6] = {};
    uint32_t region[2] = {};
    uint32_t fs[4] = {};
    size_t bytes = 0;
};
Ppp decode_ppp(const uint8_t* p) {
    Ppp s;
    s.header = w32(p);
    s.views = uint32_t(bits(p, 12, 4)) + 1;
    size_t o = 4;
    auto word = [&](uint32_t bit, uint32_t* dst, size_t n = 4) {
        if (!(s.header >> bit & 1)) return;
        if (dst) *dst = w32(p + o);
        o += n;
    };
    word(0, &s.fc), word(1, nullptr), word(2, &s.face), word(3, &s.face2), word(4, nullptr);
    word(5, nullptr), word(6, nullptr), word(7, nullptr), word(8, &s.dbs);
    if (s.header >> 10 & 1) s.region[0] = w32(p + o), s.region[1] = w32(p + o + 4), o += 8 * s.views;
    if (s.header >> 11 & 1) {
        o += 4; // viewport control
        for (int i = 0; i < 6; ++i) std::memcpy(&s.vp[i], p + o + 4 * i, 4);
        o += 24 * s.views;
    }
    word(16, nullptr), word(17, &s.osel), word(18, &s.counts32), word(19, nullptr), word(21, &s.cull), word(22, nullptr);
    if (s.header >> 23 & 1) {
        for (int i = 0; i < 4; ++i) s.fs[i] = w32(p + o + 4 * i);
        o += 16;
    }
    word(24, nullptr), word(25, nullptr), word(26, nullptr), word(27, &s.output_size), word(28, nullptr, 8);
    s.bytes = o;
    return s;
}

// IR shorthands as cg_test
sh::Src I(uint32_t i, uint8_t s = sh::kSwzId) { return sh::isrc(i, s); }
sh::Src R(uint32_t r, uint8_t s = sh::kSwzId) { return sh::rsrc(r, s); }
sh::Dst D(uint32_t r, uint8_t m = sh::kMaskAll) { return sh::rdst(r, m); }
sh::Dst O(uint32_t o, uint8_t m = sh::kMaskAll) { return sh::odst(o, m); }

// Vertex shader: position from attribute 0, Generic 0 = attribute 1 * c[0].x, TexCoord 0 = attribute 1, Color 0 =
// attribute 0 + attribute 1
sh::Module vs_module() {
    sh::Module m;
    m.stage = sh::Stage::kVertex;
    const uint32_t a0 = m.input(sh::Sem::kGeneric, 0), a1 = m.input(sh::Sem::kGeneric, 1);
    const uint32_t p = m.output(sh::Sem::kPosition, 0), g = m.output(sh::Sem::kGeneric, 0);
    const uint32_t t = m.output(sh::Sem::kTexCoord, 0), c = m.output(sh::Sem::kColor, 0);
    m.cbuf(0, 1);
    m.emit(Op::kMov, O(p), I(a0));
    m.emit(Op::kMul, O(g), I(a1), sh::csrc(0, 0, sh::swz_rep(0)));
    m.emit(Op::kMov, O(t), I(a1));
    m.emit(Op::kAdd, O(c), I(a0), I(a1));
    return m;
}

// Fragment shader: Color = Generic 0 * c[0].y + Color 0 (flat) + TexCoord 0 (no perspective)
sh::Module fs_module() {
    sh::Module m;
    m.stage = sh::Stage::kFragment;
    const uint32_t t = m.input(sh::Sem::kTexCoord, 0, sh::Interp::kNoPerspective);
    const uint32_t c = m.input(sh::Sem::kColor, 0, sh::Interp::kFlat);
    const uint32_t g = m.input(sh::Sem::kGeneric, 0, sh::Interp::kSmooth);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    const uint32_t r = m.temp();
    m.cbuf(0, 1);
    m.emit(Op::kMad, D(r), I(g), sh::csrc(0, 0, sh::swz_rep(1)), I(c));
    m.emit(Op::kAdd, O(o), R(r), I(t));
    return m;
}

constexpr uint32_t kVb = 0x1000, kTarget = 0x10000, kW = 64, kH = 32;
float attr(uint32_t a, uint32_t v, uint32_t c) { return 0.25f * float(a + 1) + 0.5f * float(v) + 0.125f * float(c); }
const float kVsConst[4] = {2.0f, 0.0f, 0.0f, 0.0f}, kFsConst[4] = {0.0f, 3.0f, 0.0f, 0.0f};

struct Fixture {
    Mock mock;
    enc::Gpu g;
    sh::Module vsm = vs_module(), fsm = fs_module();
    enc::Shader *vs = nullptr, *fs = nullptr;
    std::unique_ptr<pp::State> st = std::make_unique<pp::State>();
    Fixture() {
        g = mock.gpu();
        vs = enc::shader_create(vsm), fs = enc::shader_create(fsm);
        pp::State& s = *st;
        s.vs = reinterpret_cast<pp::Shader*>(vs), s.fs = reinterpret_cast<pp::Shader*>(fs);
        s.vs_ir = &vsm, s.fs_ir = &fsm;
        s.ncolor = 1;
        // RGBA32F: i32 tile buffer words, which the interpreter models
        s.color[0].mem = {kTarget, kW * 16 * kH};
        s.color[0].width = kW, s.color[0].height = kH, s.color[0].pitch = kW * 16;
        s.color[0].fmt = abi::PipeFmt::kR32G32B32A32Float;
        s.vp = {0, 0, float(kW), float(kH), 0.0f, 1.0f};
        s.vb[0].mem = {kVb, 3 * 32};
        s.vb[0].stride = 32;
        s.nattrib = 2;
        s.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0};
        s.attrib[1] = {1, 0, abi::PipeFmt::kR32G32B32A32Float, 16};
        s.cb[0][0].cpu = reinterpret_cast<const uint8_t*>(kVsConst), s.cb[0][0].bytes = 16;
        s.cb[pp::kStageFs][0].cpu = reinterpret_cast<const uint8_t*>(kFsConst), s.cb[pp::kStageFs][0].bytes = 16;
        for (uint32_t v = 0; v < 3; ++v)
            for (uint32_t a = 0; a < 2; ++a)
                for (uint32_t c = 0; c < 4; ++c) {
                    const float x = attr(a, v, c);
                    std::memcpy(mock.vram.data() + kVb + 32 * v + 16 * a + 4 * c, &x, 4);
                }
    }
    ~Fixture() {
        enc::shader_destroy(g, vs);
        enc::shader_destroy(g, fs);
    }
};

void t_draw_end_to_end() {
    Fixture fx;
    pp::State& st = *fx.st;
    pp::Draw d;
    d.count = 3;
    enc::Pass pass;
    const char* why = nullptr;
    check("pass begin", enc::pass_begin(st, pass, &why));
    check("supported", enc::supported(fx.g, st, d, &why));
    const bool drew = enc::draw(fx.g, pass, st, d, &why);
    check("draw", drew);
    if (!drew) {
        std::printf("  why: %s\n", why ? why : "?");
        return;
    }
    enc::PassWords w;
    check("pass end", enc::pass_end(fx.g, pass, w, &why));
    check_eq("two programs uploaded", fx.mock.code_allocs, 2);

    size_t avail = 0;
    const uint8_t* stream = fx.mock.at(w.vdm, 8, &avail);
    check("control stream mapped", stream);
    if (!stream) return;
    Vdm v;
    const size_t used = decode_draw(stream, v);
    check_eq("stream terminate", bits(stream + used, 29, 3), 6);
    check("vertex shader words", v.vs_w0 && v.vs_w1 && v.outputs && v.unknown);
    check_eq("primitive triangles", v.prim, 6);
    check_eq("vertex count", v.count, 3);
    check_eq("instances", v.instances, 1);
    check_eq("first vertex", v.start, 0);
    check("not indexed", !v.indexed);
    check_eq("GL provoking vertex last", v.flat, 2);
    // Position 4 slots, three linked varyings of 4 slots
    check_eq("vertex output slots", v.out1, 16);
    check_eq("vertex output slots 2", v.out2, 16);

    const uint8_t* pp_words = fx.mock.at(v.ppp, v.ppp_words * 4);
    check("ppp mapped", pp_words);
    if (!pp_words) return;
    const Ppp s = decode_ppp(pp_words);
    check_eq("ppp size matches the blocks", s.bytes, v.ppp_words * 4u);
    check_f("viewport translate x", s.vp[0], 32.0f);
    check_f("viewport scale x", s.vp[1], 32.0f);
    check_f("viewport translate y", s.vp[2], 16.0f);
    check_f("viewport scale y", s.vp[3], 16.0f);
    check_f("viewport translate z", s.vp[4], 0.0f);
    check_f("viewport scale z", s.vp[5], 1.0f);
    // Region clip (cmdbuf.xml): max X minus(1) 0..8, min X 16, enable 31, max Y minus(1) 32..40, min Y 48
    check_eq("region clip max x tiles", (s.region[0] & 0x1ff) + 1, 2);
    check_eq("region clip enable", s.region[0] >> 31, 1);
    check_eq("region clip max y tiles", (s.region[1] & 0x1ff) + 1, 1);
    // smooth Generic, flat Colour, linear TexCoord: 4 components each (agx_nir_lower_uvs.c:280)
    check_eq("varying counts", s.counts32, 4 | 4 << 8 | 4 << 16);
    check_eq("output size", s.output_size, 16);
    // Output select (cmdbuf.xml:573-602): varyings 16, point size 18, render target 20, frag coord z 21
    check("output select varyings and z", (s.osel >> 16 & 1) && (s.osel >> 21 & 1) && !(s.osel >> 18 & 1) && !(s.osel >> 20 & 1));
    const uint32_t ncf = s.fs[0] >> 16 & 0x7f;
    check_eq("cf binding count", ncf, 5);
    const uint64_t fs_usc_va = kUscBase + (uint64_t{s.fs[1]} >> 6 << 6);
    const uint64_t cf_va = kUscBase + (uint64_t{s.fs[2]} >> 2 << 2);

    // Vertex shader through its USC words
    const Usc vu = decode_usc(fx.mock, kUscBase + v.vs_pipeline);
    check("vertex usc", vu.ok && vu.has_shader && vu.has_regs && vu.shared && !vu.shared_used);
    check_eq("vertex usc unk 2", vu.unk2, 3);
    check_eq("vertex usc registers unk 4", vu.regs_unk4, 1);
    agxsim::Machine vsim;
    vsim.lanes = 4;
    map_memory(fx.mock, vsim);
    load_uniforms(fx.mock, vu, vsim);
    for (uint32_t l = 0; l < 4; ++l) vsim.s32(2 * kVsVertexIdReg, l, l % 3), vsim.s32(2 * kVsInstanceIdReg, l, 0);
    const bool vs_ran = vsim.run(code_at(fx.mock, kUscBase + vu.code));
    check("vertex shader runs", vs_ran);
    if (!vs_ran) std::printf("  sim: %s\n", vsim.err.c_str());
    check_eq("vertex word 0 uniforms", bits(reinterpret_cast<const uint8_t*>(&v.vs_word0), 1, 3),
             vu.uniforms.empty() ? 0 : (vu.uniforms.back().start + vu.uniforms.back().count + 63) / 64 % 8);
    for (uint32_t l = 0; l < 3; ++l) {
        check_f("position x", f(vsim.vary[l][0]), attr(0, l, 0));
        // GL clip z (z + w) / 2
        check_f("position z", f(vsim.vary[l][2]), 0.5f * (attr(0, l, 2) + attr(0, l, 3)));
        check_f("position w", f(vsim.vary[l][3]), attr(0, l, 3));
    }

    // CF bindings: header slots and registers, then 4-byte bindings (cmdbuf.xml:543-560)
    const uint8_t* cf = fx.mock.at(cf_va, 4 + 4 * ncf);
    check("cf bindings mapped", cf);
    if (!cf) return;
    struct B {
        uint32_t comps, shade, source, slot, reg;
    };
    std::vector<B> bs;
    bool reads_z = false;
    for (uint32_t i = 0; i < ncf; ++i) {
        const uint8_t* q = cf + 4 + 4 * i;
        bs.push_back({uint32_t(bits(q, 0, 2)) + 1, uint32_t(bits(q, 2, 3)), uint32_t(bits(q, 5, 3)),
                      uint32_t(bits(q, 8, 8)), uint32_t(bits(q, 16, 8))});
        reads_z |= bs.back().source == 1;
    }
    const uint32_t user_base = 1 + (reads_z ? 1 : 0); // agx_nir_lower_uvs.c:320
    check_eq("cf slots", bits(cf, 0, 8), user_base + 12);
    // Fragment lanes take vertex l % 3 for interpolated bindings, the provoking vertex for flat ones
    agxsim::Machine fsim;
    fsim.lanes = 4;
    map_memory(fx.mock, fsim);
    fsim.cf.assign(64, std::vector<uint32_t>(agxsim::kMaxLanes, 0));
    for (const B& b : bs) {
        for (uint32_t l = 0; l < 4; ++l) {
            const uint32_t vert = b.shade == 0 ? 0 : b.shade == 2 ? 2 : b.shade == 6 ? 1 : l % 3;
            for (uint32_t c = 0; c < b.comps; ++c) {
                uint32_t val = u(1.0f);
                if (b.source == 1) val = vsim.vary[vert][2];
                else if (b.source == 0 && b.slot >= user_base) val = vsim.vary[vert][b.slot - user_base + 4 + c];
                fsim.cf[b.reg + c][l] = val;
            }
        }
    }
    const Usc fu = decode_usc(fx.mock, fs_usc_va);
    check("fragment usc", fu.ok && fu.has_shader && fu.loads_varyings && fu.frag_props && fu.shared_used);
    check_eq("fragment usc unk 2", fu.unk2, 2);
    check_eq("fragment registers unk 1", fu.regs_unk1, 1);
    check_eq("tile buffer layout 32x32", fu.shared_layout, 0x2f);
    check_eq("tile buffer sample stride", fu.sample_stride8, 2);
    load_uniforms(fx.mock, fu, fsim);
    const bool fs_ran = fsim.run(code_at(fx.mock, kUscBase + fu.code));
    check("fragment shader runs", fs_ran);
    if (!fs_ran) std::printf("  sim: %s\n", fsim.err.c_str());
    for (uint32_t l = 0; l < 4; ++l)
        for (uint32_t c = 0; c < 4; ++c) {
            const uint32_t vert = l % 3;
            const float want = 2.0f * attr(1, vert, c) * 3.0f + (attr(0, 2, c) + attr(1, 2, c)) + attr(1, vert, c);
            check_f("fragment colour", f(fsim.tile[l][4 * c]), want);
        }

    // End-of-tile program: offset into r1, block store of target 0 through PBE 0 (applegpu.py:5815)
    const Usc eu = decode_usc(fx.mock, kUscBase + w.eot_usc);
    check("eot usc", eu.ok && eu.has_shader && eu.textures.size() == 1 && eu.shared_used);
    check_eq("eot unk 2", eu.unk2, 0);
    check_eq("eot registers unk 4", eu.regs_unk4, 0);
    const std::vector<uint8_t> eot = code_at(fx.mock, kUscBase + eu.code);
    check("eot mov_imm", eot.size() >= 18 && eot[0] == 0x62 && w32(&eot[2]) == 0);
    if (eot.size() >= 18) {
        const uint8_t* b = &eot[6];
        check_eq("eot opcode", b[0], 0xb1);
        check_eq("eot format i32", bits(b, 8, 1) | bits(b, 64, 3) << 1, 2);
        check_eq("eot offset register r1", bits(b, 9, 6), 2);
        check_eq("eot pbe 0", bits(b, 32, 6), 0);
        check_eq("eot dim 2d", bits(b, 40, 3), 2);
        check_eq("eot stop", eot[16], 0x88);
    }
    if (!eu.textures.empty()) {
        const uint8_t* pbe = fx.mock.at(eu.textures[0].buffer, 24);
        check("pbe mapped", pbe);
        if (pbe) {
            check_eq("pbe linear layout", bits(pbe, 4, 2), 0);
            check_eq("pbe width", bits(pbe, 24, 14) + 1, kW);
            check_eq("pbe height", bits(pbe, 38, 14) + 1, kH);
            check_eq("pbe buffer", bits(pbe, 64, 36) << 4, kVramVa + kTarget);
        }
    }
    check("no clear, no background program", !w.bg_usc);
}

void t_variants_and_errors() {
    Fixture fx;
    pp::State& st = *fx.st;
    pp::Draw d;
    d.count = 6;
    enc::Pass pass;
    const char* why = nullptr;
    check("pass begin 2", enc::pass_begin(st, pass, &why));
    check("first draw", enc::draw(fx.g, pass, st, d, &why));
    check("second draw", enc::draw(fx.g, pass, st, d, &why));
    check_eq("variants reused", fx.mock.code_allocs, 2);
    st.rs.flags |= abi::kPipeRsClipHalfZ;
    check("half z draw", enc::draw(fx.g, pass, st, d, &why));
    check_eq("half z vertex variant", fx.mock.code_allocs, 3);
    st.rs.flags |= abi::kPipeRsFlatShade;
    check("flat shading draw", enc::draw(fx.g, pass, st, d, &why));
    check_eq("flat colour fragment variant", fx.mock.code_allocs, 4);
    check_eq("draws counted", pass.draws, 4);

    st.blend[0].enable = true;
    check("blending declined", !enc::supported(fx.g, st, d, &why));
    st.blend[0].enable = false;
    d.prim = abi::PipePrim::kPatches;
    check("patches declined", !enc::supported(fx.g, st, d, &why));
    d.prim = abi::PipePrim::kPoints;
    check("points without point size declined", !enc::supported(fx.g, st, d, &why));
    d.prim = abi::PipePrim::kTriangles;
    st.attrib[1].fmt = abi::PipeFmt::kB5G6R5Unorm;
    check("packed vertex format declined", !enc::supported(fx.g, st, d, &why));
    st.attrib[1].fmt = abi::PipeFmt::kR32G32B32A32Float;
    fx.mock.fail = true;
    check("out of pass memory reported", !enc::draw(fx.g, pass, st, d, &why) && why);
    fx.mock.fail = false;

    check("pass matches", enc::pass_matches(pass, st));
    pp::Clear c;
    c.mask = abi::kPipeClearColor;
    check("clear after draws refused", !enc::pass_clear(pass, st, c));
    enc::Pass p2;
    check("pass begin 3", enc::pass_begin(st, p2, &why));
    c.color[0] = 0.5f;
    check("clear recorded", enc::pass_clear(p2, st, c));
    enc::PassWords w;
    check("clear pass end", enc::pass_end(fx.g, p2, w, &why));
    check("background program", w.bg_usc);
    const Usc bu = decode_usc(fx.mock, kUscBase + w.bg_usc);
    check("background usc", bu.ok && bu.has_shader && bu.shared_used && bu.textures.empty());
    agxsim::Machine bsim;
    bsim.lanes = 4;
    const bool bg_ran = bsim.run(code_at(fx.mock, kUscBase + bu.code));
    check("background program runs", bg_ran);
    if (bg_ran) check_f("cleared red", f(bsim.tile[0][0]), 0.5f);
    st.color[0].width = 32;
    check("smaller target differs", !enc::pass_matches(pass, st));

    const int allocs = fx.mock.code_allocs;
    enc::shader_destroy(fx.g, fx.vs), enc::shader_destroy(fx.g, fx.fs);
    fx.vs = fx.fs = nullptr;
    check_eq("variants freed", fx.mock.code_frees, allocs);
}

void t_vertex_formats() {
    check("float4 fetch", enc::vertex_format(abi::PipeFmt::kR32G32B32A32Float));
    check("half4 fetch", enc::vertex_format(abi::PipeFmt::kR16G16B16A16Float));
    check("unorm8 fetch", enc::vertex_format(abi::PipeFmt::kR8G8B8A8Unorm));
    check("sscaled16 fetch", enc::vertex_format(abi::PipeFmt::kR16G16Sscaled));
    check("10:10:10:2 fetch", enc::vertex_format(abi::PipeFmt::kR10G10B10A2Unorm));
    check("bgra declined", !enc::vertex_format(abi::PipeFmt::kB8G8R8A8Unorm));
    check("565 declined", !enc::vertex_format(abi::PipeFmt::kB5G6R5Unorm));
    check("bc1 declined", !enc::vertex_format(abi::PipeFmt::kBc1Unorm));
}

void t_tex_layout() {
    layout::Layout l;
    check("2D mipmapped layout", enc::tex_layout(abi::PipeFmt::kR8G8B8A8Unorm, abi::PipeTexTarget::k2D, 256, 256, 1, 9, 1, l));
    check_eq("levels", l.levels, 9);
    check("size covers level 0", l.size >= 256u * 256u * 4u);
    check("depth formats left to the depth path",
          !enc::tex_layout(abi::PipeFmt::kZ32Float, abi::PipeTexTarget::k2D, 64, 64, 1, 1, 1, l));
}

} // namespace

int main() {
    t_draw_end_to_end();
    t_variants_and_errors();
    t_vertex_formats();
    t_tex_layout();
    std::printf("encode_test: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
