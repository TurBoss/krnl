// Host test of the AGX draw encoder: words decoded by hand from cmdbuf.xml, the programs they reference run on the
// interpreter with the inputs the decoded bindings select
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/apple-agx/encode.h"
#include "drivers/apple-agx/format.h"
#include "drivers/apple-agx/gs.h"
#include "drivers/apple-agx/hooks.h"
#include "agx_sim.h"
#include "../../../../tests/host/caps_file.h"

#include <array>
#include <cmath>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <random>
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
uint8_t* g_fx_vram = nullptr;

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
    uint32_t shared_layout = 0, sample_stride8 = 0, shared_groups = 0;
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
            u.sample_stride8 = uint32_t(bits(q, 20, 4)), u.shared_groups = uint32_t(bits(q, 24, 8)), o += 4;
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
    bool has_restart = false;
    uint32_t restart_index = 0;
};
size_t decode_draw(const uint8_t* p, Vdm& v) {
    size_t o = 0;
    const uint32_t h = w32(p);
    check_eq("vdm state type", bits(p, 29, 3), 2);
    v.state = true;
    o = 4;
    if (h & 1) v.has_restart = true, v.restart_index = w32(p + o), o += 4;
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
    uint32_t fc = 0, face = 0, face2 = 0, bface = 0, dbs = 0, osel = 0, counts32 = 0, cull = 0, output_size = 0, oq = ~0u;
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
    word(5, &s.bface), word(6, nullptr), word(7, nullptr), word(8, &s.dbs);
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
    word(24, &s.oq), word(25, nullptr), word(26, nullptr), word(27, &s.output_size), word(28, nullptr, 8);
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

// blend: colour * constant + destination, through ld_tile in a translucent pass
void t_draw_end_to_end(bool blend) {
    Fixture fx;
    pp::State& st = *fx.st;
    static const float kBlendColour[4] = {0.25f, 0.5f, 0.75f, 2.0f};
    if (blend) {
        st.blend[0].enable = true;
        st.blend[0].src_rgb = st.blend[0].src_a = abi::PipeBlendFactor::kConstColor;
        st.blend[0].dst_rgb = st.blend[0].dst_a = abi::PipeBlendFactor::kOne;
        std::memcpy(st.blend_color, kBlendColour, sizeof(kBlendColour));
    }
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
    check_eq("pass type opaque, translucent when blending", s.fc >> 29, blend ? 1u : 0u);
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
    for (uint32_t l = 0; l < 4; ++l)
        for (uint32_t c = 0; c < 4; ++c) fsim.tile[l][4 * c] = u(0.5f * float(c) - float(l));
    const bool fs_ran = fsim.run(code_at(fx.mock, kUscBase + fu.code));
    check("fragment shader runs", fs_ran);
    if (!fs_ran) std::printf("  sim: %s\n", fsim.err.c_str());
    for (uint32_t l = 0; l < 4; ++l)
        for (uint32_t c = 0; c < 4; ++c) {
            const uint32_t vert = l % 3;
            float want = 2.0f * attr(1, vert, c) * 3.0f + (attr(0, 2, c) + attr(1, 2, c)) + attr(1, vert, c);
            if (blend) want = want * kBlendColour[c] + (0.5f * float(c) - float(l));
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
    check("no clear: background program loads", w.bg_usc && w.partial_bg_usc);
    check_eq("no depth target: no ZLS", w.zls.control | w.zls.z_base | w.zls.pixels, 0);
    check_eq("background object values", w.zls.bg_vals, 0x300);
    check("nothing cleared, empty tiles skipped", !w.process_empty_tiles);
    check_eq("no spilled registers: no scratch", w.scratch_vs | w.scratch_fs, 0);
}

// Points with a vertex shader without point size: the rasterizer's size from a uniform (agx_state.c:5075)
// The restart index is compared with the fetched index as is (GL 4.6 section 10.3.6, pipe::IndexBuffer): one the index
// size cannot hold never restarts
void t_restart_index() {
    for (uint32_t ib : {1u, 2u, 4u})
        for (uint32_t ri : {0x78u, 0x5678u, 0x12345678u}) {
            Fixture fx;
            pp::State& st = *fx.st;
            pp::Draw d;
            d.count = 3, d.indexed = true;
            st.ib.mem = {0x28000, 64}, st.ib.index_bytes = ib, st.ib.restart = true, st.ib.restart_index = ri;
            enc::Pass pass;
            enc::PassWords w;
            const char* why = nullptr;
            check("restart pass", enc::pass_begin(st, pass, &why) && enc::draw(fx.g, pass, st, d, &why) && enc::pass_end(fx.g, pass, w, &why));
            const uint8_t* stream = fx.mock.at(w.vdm, 8);
            if (!stream) return check("restart stream", false);
            Vdm v;
            decode_draw(stream, v);
            const bool fits = ri <= (ib == 1 ? 0xffu : ib == 2 ? 0xffffu : ~0u);
            check("restart enabled when the index size holds it", v.indexed && v.has_restart == fits);
            if (fits) check_eq("restart index as given", v.restart_index, ri);
        }
}

void t_points() {
    Fixture fx;
    pp::State& st = *fx.st;
    st.rs.point_size = 3.5f;
    pp::Draw d;
    d.count = 3, d.prim = abi::PipePrim::kPoints;
    enc::Pass pass;
    const char* why = nullptr;
    check("points pass", enc::pass_begin(st, pass, &why) && enc::draw(fx.g, pass, st, d, &why));
    enc::PassWords w;
    check("points pass end", enc::pass_end(fx.g, pass, w, &why));
    const uint8_t* stream = fx.mock.at(w.vdm, 8);
    if (!stream) return check("points stream", false);
    Vdm v;
    decode_draw(stream, v);
    check_eq("points primitive", v.prim, 0);
    const uint8_t* pw = fx.mock.at(v.ppp, v.ppp_words * 4);
    if (!pw) return check("points ppp", false);
    const Ppp s = decode_ppp(pw);
    check("output select point size", s.osel >> 18 & 1);
    check_eq("output size with the point size", s.output_size, 17);
    const Usc vu = decode_usc(fx.mock, kUscBase + v.vs_pipeline);
    agxsim::Machine vsim;
    vsim.lanes = 3;
    map_memory(fx.mock, vsim);
    load_uniforms(fx.mock, vu, vsim);
    for (uint32_t l = 0; l < 3; ++l) vsim.s32(2 * kVsVertexIdReg, l, l), vsim.s32(2 * kVsInstanceIdReg, l, 0);
    check("points vertex shader runs", vsim.run(code_at(fx.mock, kUscBase + vu.code)));
    for (uint32_t l = 0; l < 3; ++l) check_f("point size", f(vsim.vary[l][16]), 3.5f);
}

// Occlusion queries: counting draws of one query share a slot, a boundary starts the next one
void t_occlusion() {
    Fixture fx;
    pp::State& st = *fx.st;
    pp::Draw d;
    d.count = 3;
    enc::Pass pass;
    const char* why = nullptr;
    check("occlusion pass", enc::pass_begin(st, pass, &why));
    const bool counting[6] = {false, true, true, false, true, true};
    for (int i = 0; i < 6; ++i) {
        if (i == 5) check_eq("boundary: next slot", enc::pass_query_boundary(pass), 2);
        st.count_samples = counting[i];
        check("occlusion draw", enc::draw(fx.g, pass, st, d, &why));
    }
    enc::PassWords w;
    check("occlusion pass end", enc::pass_end(fx.g, pass, w, &why));
    check_eq("occlusion slots", w.oq_slots, 3);
    const uint8_t* stream = fx.mock.at(w.vdm, 8);
    size_t o = 0;
    const uint32_t want_mode[6] = {0, 2, 2, 0, 2, 2}, want_index[6] = {0, 0, 0, 0, 1, 2};
    for (int i = 0; stream && i < 6; ++i) {
        Vdm v;
        o += decode_draw(stream + o, v);
        const uint8_t* pw = fx.mock.at(v.ppp, v.ppp_words * 4);
        if (!pw) return check("occlusion ppp", false);
        const Ppp s = decode_ppp(pw);
        check_eq("visibility mode", s.fc >> 14 & 3, want_mode[i]);
        check_eq("occlusion index", s.oq >> 17, want_index[i]);
    }
    st.count_prims = true;
    check("primitive queries counted by the hooks", enc::supported(fx.g, st, d, &why));
    st.count_prims = false, st.count_stats = true;
    check("statistics queries declined", !enc::supported(fx.g, st, d, &why));
}

// Alpha to coverage of single-sampled targets: a fragment variant that discards, punch-through pass type
void t_alpha_coverage() {
    Fixture fx;
    pp::State& st = *fx.st;
    st.ms.alpha_to_coverage = true;
    pp::Draw d;
    d.count = 3;
    enc::Pass pass;
    const char* why = nullptr;
    check("alpha to coverage draw", enc::pass_begin(st, pass, &why) && enc::draw(fx.g, pass, st, d, &why));
    st.ms.alpha_to_one = true;
    check("alpha to one draw", enc::draw(fx.g, pass, st, d, &why));
    check_eq("alpha to coverage and one variants", fx.mock.code_allocs, 3);
    enc::PassWords w;
    const uint8_t* stream = enc::pass_end(fx.g, pass, w, &why) ? fx.mock.at(w.vdm, 8) : nullptr;
    Vdm v;
    if (stream) decode_draw(stream, v);
    const uint8_t* pw = stream ? fx.mock.at(v.ppp, v.ppp_words * 4) : nullptr;
    check("alpha to coverage ppp", pw);
    if (pw) check_eq("punch-through pass type", decode_ppp(pw).fc >> 29, 2);
}

// Clip distances: output select planes up to the highest enabled one, their slots after the varyings
void t_clip() {
    Fixture fx;
    pp::State& st = *fx.st;
    st.rs.clip_mask = 0x5;
    pp::Draw d;
    d.count = 3;
    enc::Pass pass;
    const char* why = nullptr;
    check("clip distance draw", enc::pass_begin(st, pass, &why) && enc::draw(fx.g, pass, st, d, &why));
    enc::PassWords w;
    const uint8_t* stream = enc::pass_end(fx.g, pass, w, &why) ? fx.mock.at(w.vdm, 8) : nullptr;
    Vdm v;
    if (stream) decode_draw(stream, v);
    const uint8_t* pw = stream ? fx.mock.at(v.ppp, v.ppp_words * 4) : nullptr;
    check("clip pass words", pw);
    if (pw) {
        const Ppp s = decode_ppp(pw);
        check_eq("clip planes 0-2 selected", s.osel & 0xffff, 0x7);
        check_eq("output size with clip distances", s.output_size, 19);
        check_eq("vertex outputs with clip distances", v.out1, 19);
    }
    st.rs.clip_mask = 0x100;
    check("ninth clip distance declined", !enc::supported(fx.g, st, d, &why));
}

// Cull distances: flags in linear varyings after the user ones, linked into an extra FS binding
void t_cull() {
    Fixture fx;
    pp::State& st = *fx.st;
    sh::Module vm = vs_module();
    const uint32_t cd = vm.output(sh::Sem::kCullDist, 0);
    vm.outputs[cd].mask = 0x5;
    vm.emit(Op::kAdd, O(cd), I(1), sh::msrc(vm.imm_f(-1.0f, -1.0f, -1.0f, -1.0f)));
    enc::Shader* vs = enc::shader_create(vm);
    st.vs = reinterpret_cast<pp::Shader*>(vs), st.vs_ir = &vm;
    pp::Draw d;
    d.count = 3;
    enc::Pass pass;
    const char* why = nullptr;
    check("cull distance draw", enc::pass_begin(st, pass, &why) && enc::draw(fx.g, pass, st, d, &why));
    enc::PassWords w;
    const uint8_t* stream = enc::pass_end(fx.g, pass, w, &why) ? fx.mock.at(w.vdm, 8) : nullptr;
    Vdm v;
    if (stream) decode_draw(stream, v);
    const uint8_t* pw = stream ? fx.mock.at(v.ppp, v.ppp_words * 4) : nullptr;
    check("cull pass words", pw);
    if (pw) {
        const Ppp s = decode_ppp(pw);
        check_eq("cull flags linear", s.counts32, 4 | 4 << 8 | 8 << 16);
        check_eq("output size with cull flags", s.output_size, 20);
        check_eq("cf bindings with cull flags", s.fs[0] >> 16 & 0x7f, 6);
        const Usc vu = decode_usc(fx.mock, kUscBase + v.vs_pipeline);
        agxsim::Machine vsim;
        vsim.lanes = 3;
        map_memory(fx.mock, vsim);
        load_uniforms(fx.mock, vu, vsim);
        for (uint32_t l = 0; l < 3; ++l) vsim.s32(2 * kVsVertexIdReg, l, l), vsim.s32(2 * kVsInstanceIdReg, l, 0);
        check("cull vertex shader runs", vsim.run(code_at(fx.mock, kUscBase + vu.code)));
        // Generic smooth, Color flat, TexCoord then the flags linear: slots 16-19
        for (uint32_t l = 0; l < 3; ++l)
            for (uint32_t c = 0; c < 4; ++c) {
                const float want = (c == 1 || c == 3 || attr(1, l, c) - 1.0f >= 0.0f) ? 1.0f : 0.0f;
                check_f("cull flag", f(vsim.vary[l][16 + c]), want);
            }
    }
    enc::shader_destroy(fx.g, vs);
    st.vs = reinterpret_cast<pp::Shader*>(fx.vs), st.vs_ir = &fx.vsm;
}

// A draw through the encoder: its vertex shader on vertices 0-2, its fragment shader on lanes at pixel (x[l], y[l])
// facing back[l], interpolated bindings of vertex l % 3 and flat ones of the provoking vertex; the point coordinate
// binding takes pc(lane, comp)
struct DrawRun {
    std::vector<uint32_t> x, y, back;
    std::function<float(uint32_t, uint32_t)> pc;
    agxsim::Machine vs, fs;
    std::vector<uint32_t> cf_sources; // per binding: source
};
bool run_draw(Fixture& fx, pp::State& st, const pp::Draw& d, DrawRun& r) {
    enc::Pass pass;
    const char* why = nullptr;
    if (!enc::pass_begin(st, pass, &why) || !enc::draw(fx.g, pass, st, d, &why)) {
        std::printf("  draw: %s\n", why ? why : "?");
        return false;
    }
    enc::PassWords w;
    const uint8_t* stream = enc::pass_end(fx.g, pass, w, &why) ? fx.mock.at(w.vdm, 8) : nullptr;
    if (!stream) return false;
    Vdm v;
    decode_draw(stream, v);
    const uint8_t* pw = fx.mock.at(v.ppp, v.ppp_words * 4);
    if (!pw) return false;
    const Ppp s = decode_ppp(pw);
    const Usc vu = decode_usc(fx.mock, kUscBase + v.vs_pipeline);
    r.vs.lanes = 3;
    map_memory(fx.mock, r.vs);
    load_uniforms(fx.mock, vu, r.vs);
    for (uint32_t l = 0; l < 3; ++l) r.vs.s32(2 * kVsVertexIdReg, l, l), r.vs.s32(2 * kVsInstanceIdReg, l, 0);
    if (!r.vs.run(code_at(fx.mock, kUscBase + vu.code))) return std::printf("  vs: %s\n", r.vs.err.c_str()), false;
    const uint32_t ncf = s.fs[0] >> 16 & 0x7f;
    const uint8_t* cf = fx.mock.at(kUscBase + (uint64_t{s.fs[2]} >> 2 << 2), 4 + 4 * ncf);
    if (!cf) return false;
    const uint32_t lanes = static_cast<uint32_t>(r.x.size());
    r.fs.lanes = lanes;
    map_memory(fx.mock, r.fs);
    r.fs.cf.assign(64, std::vector<uint32_t>(agxsim::kMaxLanes, 0));
    for (uint32_t i = 0; i < ncf; ++i) {
        const uint8_t* q = cf + 4 + 4 * i;
        const uint32_t comps = uint32_t(bits(q, 0, 2)) + 1, shade = uint32_t(bits(q, 2, 3)), source = uint32_t(bits(q, 5, 3));
        const uint32_t slot = uint32_t(bits(q, 8, 8)), reg = uint32_t(bits(q, 16, 8));
        r.cf_sources.push_back(source);
        for (uint32_t l = 0; l < lanes; ++l) {
            const uint32_t vert = shade == 0 ? 0 : shade == 2 ? 2 : shade == 6 ? 1 : l % 3;
            for (uint32_t c = 0; c < comps; ++c) {
                uint32_t val = u(1.0f);
                if (source == 1) val = r.vs.vary[vert][2];
                else if (source == 2 && r.pc) val = u(r.pc(l, c));
                else if (source == 0 && slot >= 2) val = r.vs.vary[vert][slot - 2 + 4 + c];
                r.fs.cf[reg + c][l] = val;
            }
        }
    }
    const Usc fu = decode_usc(fx.mock, kUscBase + (uint64_t{s.fs[1]} >> 6 << 6));
    load_uniforms(fx.mock, fu, r.fs);
    for (uint32_t l = 0; l < lanes; ++l) {
        r.fs.sr_pos[0][l] = r.x[l], r.fs.sr_pos[1][l] = r.y[l];
        r.fs.backfacing[l] = l < r.back.size() ? r.back[l] : 0;
    }
    if (!r.fs.run(code_at(fx.mock, kUscBase + fu.code))) return std::printf("  fs: %s\n", r.fs.err.c_str()), false;
    return true;
}


// Two-sided colour: colour 0 takes the back colour on back faces, colour 1 has none and stays; flat shading as well
void t_two_side() {
    for (uint32_t mode = 0; mode < 3; ++mode) {
        Fixture fx;
        pp::State& st = *fx.st;
        sh::Module vm;
        vm.stage = sh::Stage::kVertex;
        const uint32_t a0 = vm.input(sh::Sem::kGeneric, 0), a1 = vm.input(sh::Sem::kGeneric, 1);
        const uint32_t p = vm.output(sh::Sem::kPosition, 0), c0 = vm.output(sh::Sem::kColor, 0);
        const uint32_t b0 = vm.output(sh::Sem::kBackColor, 0), c1 = vm.output(sh::Sem::kColor, 1);
        vm.emit(Op::kMov, O(p), I(a0));
        vm.emit(Op::kMov, O(c0), I(a1));
        vm.emit(Op::kMul, O(b0), I(a1), sh::msrc(vm.imm_f(-2.0f, -2.0f, -2.0f, -2.0f)));
        vm.emit(Op::kAdd, O(c1), I(a1), sh::msrc(vm.imm_f(8.0f, 8.0f, 8.0f, 8.0f)));
        sh::Module fm;
        fm.stage = sh::Stage::kFragment;
        const uint32_t i0 = fm.input(sh::Sem::kColor, 0), i1 = fm.input(sh::Sem::kColor, 1);
        const uint32_t o = fm.output(sh::Sem::kColor, 0), t = fm.temp();
        fm.emit(Op::kMul, D(t), I(i1), sh::msrc(fm.imm_f(16.0f, 16.0f, 16.0f, 16.0f)));
        fm.emit(Op::kAdd, O(o), R(t), I(i0));
        enc::Shader* vs = enc::shader_create(vm);
        enc::Shader* fs = enc::shader_create(fm);
        st.vs = reinterpret_cast<pp::Shader*>(vs), st.vs_ir = &vm;
        st.fs = reinterpret_cast<pp::Shader*>(fs), st.fs_ir = &fm;
        if (mode) st.rs.flags |= abi::kPipeRsTwoSide;
        if (mode == 2) st.rs.flags |= abi::kPipeRsFlatShade;
        pp::Draw d;
        d.count = 3;
        DrawRun r;
        for (uint32_t l = 0; l < 8; ++l) r.x.push_back(l), r.y.push_back(0), r.back.push_back(l & 1);
        const bool ran = run_draw(fx, st, d, r);
        check("two-sided colour draw runs", ran);
        for (uint32_t l = 0; ran && l < 8; ++l)
            for (uint32_t c = 0; c < 4; ++c) {
                const uint32_t vert = mode == 2 ? 2 : l % 3;
                const float front = attr(1, vert, c), col1 = 16.0f * (front + 8.0f);
                const float want = col1 + (mode && (l & 1) ? -2.0f * front : front);
                check_f("two-sided colour", f(r.fs.tile[l][4 * c]), want);
            }
        enc::shader_destroy(fx.g, vs);
        enc::shader_destroy(fx.g, fs);
        st.vs = reinterpret_cast<pp::Shader*>(fx.vs), st.vs_ir = &fx.vsm;
        st.fs = reinterpret_cast<pp::Shader*>(fx.fs), st.fs_ir = &fx.fsm;
    }
}

// Fragment colour clamping: colour outputs to [0, 1] before blending into a float target; off: unclamped
void t_clamp_color() {
    for (uint32_t on = 0; on < 2; ++on) {
        Fixture fx;
        pp::State& st = *fx.st;
        if (on) st.rs.flags |= abi::kPipeRsClampFragColor;
        st.blend[0].enable = true;
        st.blend[0].src_rgb = st.blend[0].src_a = abi::PipeBlendFactor::kOne;
        st.blend[0].dst_rgb = st.blend[0].dst_a = abi::PipeBlendFactor::kOne;
        pp::Draw d;
        d.count = 3;
        DrawRun r;
        for (uint32_t l = 0; l < 4; ++l) r.x.push_back(l), r.y.push_back(0);
        for (uint32_t l = 0; l < 4; ++l)
            for (uint32_t c = 0; c < 4; ++c) r.fs.tile[l][4 * c] = u(0.25f * float(c));
        const bool ran = run_draw(fx, st, d, r);
        check("clamped colour draw runs", ran);
        for (uint32_t l = 0; ran && l < 4; ++l)
            for (uint32_t c = 0; c < 4; ++c) {
                const uint32_t vert = l % 3;
                float col = 2.0f * attr(1, vert, c) * 3.0f + (attr(0, 2, c) + attr(1, 2, c)) + attr(1, vert, c);
                if (on) col = col < 0.0f ? 0.0f : col > 1.0f ? 1.0f : col;
                check_f("clamped colour", f(r.fs.tile[l][4 * c]), col + 0.25f * float(c));
            }
    }
}

// Polygon stipple (GL 2.1 section 3.5.6): pixel (x, y) kept where bit 31 - (x & 31) of row y & 31 is set, rows
// counted from the bottom for a lower left origin; faces drawn as lines or points and lines are not stippled
void t_poly_stipple() {
    std::mt19937 rng(7);
    for (uint32_t mode = 0; mode < 4; ++mode) {
        Fixture fx;
        pp::State& st = *fx.st;
        st.rs.flags |= abi::kPipeRsPolyStipple;
        for (uint32_t& row : st.rs.poly_stipple) row = static_cast<uint32_t>(rng());
        if (mode & 1) st.rs.flags |= abi::kPipeRsFragCoordLowerLeft;
        if (mode == 2) st.rs.poly_back = abi::PipePolyMode::kLine;
        pp::Draw d;
        d.count = 3;
        DrawRun r;
        for (uint32_t l = 0; l < 32; ++l) {
            r.x.push_back(static_cast<uint32_t>(rng() % kW)), r.y.push_back(static_cast<uint32_t>(rng() % kH));
            r.back.push_back(l & 1);
        }
        if (mode == 3) {
            st.rs.line_width = 1.0f;
            d.prim = abi::PipePrim::kLines;
            d.count = 2;
        }
        const bool ran = run_draw(fx, st, d, r);
        check("stippled draw runs", ran);
        for (uint32_t l = 0; ran && l < 32; ++l) {
            const uint32_t row = (mode & 1) ? kH - 1 - r.y[l] : r.y[l];
            bool keep = st.rs.poly_stipple[row & 31] >> (31 - (r.x[l] & 31)) & 1;
            if ((mode == 2 && (l & 1)) || mode == 3) keep = true;
            check_eq("stipple kills", r.fs.killed[l], !keep);
        }
    }
}

// Smooth points: alpha times clamp(size / 2 - distance from the centre, 0, 1), the size from the point coordinate's
// derivative (prim_aa point_aa_fs); off on multisampled rasterization, declined with one face drawn as points
void t_point_smooth() {
    Fixture fx;
    pp::State& st = *fx.st;
    st.rs.flags |= abi::kPipeRsPointSmooth;
    st.rs.point_size = 6.0f;
    pp::Draw d;
    d.prim = abi::PipePrim::kPoints;
    d.count = 3;
    DrawRun r;
    // Quads of lanes x + 2 y over an 8 x 8 square around a point at (4, 4) of size 6
    for (uint32_t l = 0; l < 32; ++l) {
        const uint32_t q = l / 4;
        r.x.push_back(2 * (q % 4) + (l & 1)), r.y.push_back(2 * (q / 4) + (l >> 1 & 1));
    }
    const float size = 6.0f, cx = 4.0f, cy = 4.0f;
    r.pc = [&](uint32_t l, uint32_t c) {
        const float p = (c ? float(r.y[l]) - cy : float(r.x[l]) - cx) + 0.5f;
        return p / size + 0.5f;
    };
    const bool ran = run_draw(fx, st, d, r);
    check("smooth point draw runs", ran);
    for (uint32_t l = 0; ran && l < 32; ++l) {
        const float dx = float(r.x[l]) + 0.5f - cx, dy = float(r.y[l]) + 0.5f - cy;
        float cov = size * 0.5f - std::sqrt(dx * dx + dy * dy);
        cov = cov < 0.0f ? 0.0f : cov > 1.0f ? 1.0f : cov;
        const uint32_t vert = l % 3;
        const float a = 2.0f * attr(1, vert, 3) * 3.0f + (attr(0, 2, 3) + attr(1, 2, 3)) + attr(1, vert, 3);
        const float got = f(r.fs.tile[l][12]), want = a * cov;
        const bool ok = std::fabs(got - want) <= 1e-4f * std::fabs(want) + 1e-5f;
        check("smooth point coverage", ok);
        if (!ok) std::printf("  lane %u (%u, %u): got %g want %g\n", l, r.x[l], r.y[l], got, want);
    }
    const char* why = nullptr;
    st.rs.poly_front = abi::PipePolyMode::kPoint;
    d.prim = abi::PipePrim::kTriangles;
    check("smooth points of one face declined", !enc::supported(fx.g, st, d, &why));
    st.rs.poly_back = abi::PipePolyMode::kPoint;
    check("smooth points of both faces", enc::supported(fx.g, st, d, &why));
    st.color[0].samples = 4, st.color[0].sample_stride = kW * 16 * kH;
    check("smooth points of 4 samples", enc::supported(fx.g, st, d, &why));
    st.rs.flags |= abi::kPipeRsMultisample;
    check("round points on multisample rasterization declined", !enc::supported(fx.g, st, d, &why));
}

// Line smoothing and stipple stay declined for faces drawn as lines and stipple for strips (t_lines draws the
// others); they have no effect on filled faces
void t_line_modes() {
    Fixture fx;
    pp::State& st = *fx.st;
    const char* why = nullptr;
    pp::Draw d;
    d.count = 3;
    st.rs.flags |= abi::kPipeRsLineSmooth | abi::kPipeRsLineStipple;
    check("line modes on filled triangles", enc::supported(fx.g, st, d, &why));
    st.rs.poly_back = abi::PipePolyMode::kLine;
    check("smooth faces drawn as lines declined", !enc::supported(fx.g, st, d, &why));
    st.rs.poly_back = abi::PipePolyMode::kFill;
    d.prim = abi::PipePrim::kLineStrip;
    check("smooth stippled strips declined", !enc::supported(fx.g, st, d, &why));
    st.rs.flags &= ~abi::kPipeRsLineSmooth;
    check("stippled strips declined", !enc::supported(fx.g, st, d, &why));
    st.rs.flags ^= abi::kPipeRsLineSmooth | abi::kPipeRsLineStipple;
    check("smooth strips", enc::supported(fx.g, st, d, &why));
}

// Fragment shader: Color = texture unit of TexCoord 0
sh::Module tex_fs(uint8_t unit);

// Depth and stencil planes of driver-layout BOs as textures: R32 float of the Z32F plane (also Z24), R16 unorm,
// the S8 plane as R8 uint, GPU tiled at the plane's address
void t_zs_texture() {
    struct Case {
        const char* name;
        abi::PipeFmt fmt;
        bool stencil;
        uint32_t channels, type;
    };
    const Case cs[] = {
        {"z32f", abi::PipeFmt::kZ32Float, false, desc::channels::kR32, 4},
        {"z24 as z32f", abi::PipeFmt::kZ24UnormS8Uint, false, desc::channels::kR32, 4},
        {"z16", abi::PipeFmt::kZ16Unorm, false, desc::channels::kR16, 0},
        {"stencil of z24s8", abi::PipeFmt::kZ24UnormS8Uint, true, desc::channels::kR8, 2},
    };
    for (const Case& c : cs) {
        Fixture fx;
        pp::State& st = *fx.st;
        sh::Module m = tex_fs(1);
        enc::Shader* fs = enc::shader_create(m);
        st.fs = reinterpret_cast<pp::Shader*>(fs), st.fs_ir = &m;
        enc::ZsLayout zl;
        check("zs layout", enc::zs_layout(c.fmt, 40, 24, zl));
        pp::TexBinding& tb = st.tex[pp::kStageFs][1];
        tb.tex.fmt = c.fmt, tb.tex.mem = {0x40000, zl.size}, tb.tex.width = 40, tb.tex.height = 24;
        tb.tex.driver_zs = true, tb.tex.stencil = c.stencil;
        tb.samp.wrap[0] = abi::PipeWrap::kClampToBorder;
        tb.samp.border[0] = 2.0f; // Z24 clamps to 1, Z32F keeps it; stencil: the bits of 2
        if (c.stencil) {
            const uint32_t two = 2;
            std::memcpy(&tb.samp.border[0], &two, 4);
        }
        tb.samp.compare = c.stencil ? abi::kPipeNone : 3u;
        pp::Draw d;
        d.count = 3;
        enc::Pass pass;
        const char* why = nullptr;
        const bool drew = enc::pass_begin(st, pass, &why) && enc::draw(fx.g, pass, st, d, &why);
        check((std::string("zs texture draw ") + c.name).c_str(), drew);
        if (!drew) std::printf("  why: %s\n", why ? why : "?");
        enc::PassWords w;
        const uint8_t* stream = drew && enc::pass_end(fx.g, pass, w, &why) ? fx.mock.at(w.vdm, 8) : nullptr;
        Vdm v;
        if (stream) decode_draw(stream, v);
        const uint8_t* pw = stream ? fx.mock.at(v.ppp, v.ppp_words * 4) : nullptr;
        if (!pw) {
            check("zs texture pass words", false);
        } else {
            const Usc fu = decode_usc(fx.mock, kUscBase + (uint64_t{decode_ppp(pw).fs[1]} >> 6 << 6));
            const uint8_t* td = fu.textures.size() == 1 ? fx.mock.at(fu.textures[0].buffer, 2 * 24) : nullptr;
            const uint8_t* sd = fu.samplers.size() == 1 ? fx.mock.at(fu.samplers[0].buffer, 2 * 24) : nullptr;
            check("zs texture tables", td && sd);
            if (td && sd) {
                const uint8_t* t = td + 24;
                check_eq((std::string("zs texture layout gpu ") + c.name).c_str(), bits(t, 4, 2), 2);
                check_eq((std::string("zs texture channels ") + c.name).c_str(), bits(t, 6, 7), c.channels);
                check_eq((std::string("zs texture type ") + c.name).c_str(), bits(t, 13, 3), c.type);
                check_eq("zs texture size", (bits(t, 28, 14) + 1) | (bits(t, 42, 14) + 1) << 16, 40 | 24 << 16);
                check_eq((std::string("zs texture plane ") + c.name).c_str(), bits(t, 66, 36) << 4,
                         kVramVa + 0x40000 + (c.stencil ? zl.s_offset : 0));
                const uint8_t* s = sd + 24;
                check_eq("zs sampler compare", bits(s, 42, 1), !c.stencil);
                const uint32_t want = c.stencil ? 2u : c.fmt == abi::PipeFmt::kZ16Unorm ? 0xffffu
                                    : c.fmt == abi::PipeFmt::kZ24UnormS8Uint ? 0x3f800000u : 0x40000000u;
                check_eq((std::string("zs border ") + c.name).c_str(), w32(s + 8), want);
            }
        }
        st.fs = reinterpret_cast<pp::Shader*>(fx.fs), st.fs_ir = &fx.fsm;
        enc::shader_destroy(fx.g, fs);
    }
}

sh::Module tex_fs(uint8_t unit) {
    sh::Module m;
    m.stage = sh::Stage::kFragment;
    const uint32_t t = m.input(sh::Sem::kTexCoord, 0, sh::Interp::kNoPerspective);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    m.sampler(unit, sh::TexTarget::k2D);
    sh::Inst& tx = m.emit(Op::kTex, O(o), I(t));
    tx.unit = unit, tx.target = sh::TexTarget::k2D;
    return m;
}

// Depth textures with layers, faces and levels (pipe_tex_size): both planes with a layer stride, descriptors of
// array, cube and mipmapped views at their first layer, a layer and level as depth target, CPU copies there
void t_zs_layers() {
    constexpr uint64_t kTex = 0x40000;
    using T = abi::PipeTexTarget;
    pp::Texture q;
    q.fmt = abi::PipeFmt::kZ32Float, q.width = q.height = 32;
    check_eq("single-level 2D depth: pipe_zs_size", enc::zs_tex_size(q), 0);
    q.target = T::k3D, q.depth = 4;
    check_eq("3D depth refused", enc::zs_tex_size(q), 0);
    q.target = T::k1DArray;
    check_eq("1D depth array refused", enc::zs_tex_size(q), 0);
    struct Case {
        const char* name;
        abi::PipeFmt fmt;
        T storage, view;
        sh::TexTarget st;
        uint32_t depth, levels, first, layers, dim, field;
        bool stencil;
    };
    const Case cs[] = {
        {"shadow cube", abi::PipeFmt::kZ32Float, T::kCube, T::kCube, sh::TexTarget::kShadowCube, 6, 3, 0, 6, 6, 1, false},
        {"depth array view", abi::PipeFmt::kZ24UnormS8Uint, T::k2DArray, T::k2DArray, sh::TexTarget::kShadow2DArray, 5, 1, 2, 3, 3, 3, false},
        {"stencil array view", abi::PipeFmt::kZ24UnormS8Uint, T::k2DArray, T::k2DArray, sh::TexTarget::k2DArray, 5, 1, 1, 2, 3, 2, true},
        {"mipmapped z16", abi::PipeFmt::kZ16Unorm, T::k2D, T::k2D, sh::TexTarget::k2D, 1, 4, 0, 1, 2, 1, false},
        {"cube array layer as 2D", abi::PipeFmt::kZ32Float, T::kCubeArray, T::k2D, sh::TexTarget::k2D, 12, 2, 7, 1, 2, 1, false},
    };
    for (const Case& c : cs) {
        Fixture fx;
        pp::State& st = *fx.st;
        sh::Module m;
        m.stage = sh::Stage::kFragment;
        const uint32_t t = m.input(sh::Sem::kTexCoord, 0, sh::Interp::kNoPerspective);
        const uint32_t o = m.output(sh::Sem::kColor, 0);
        m.sampler(1, c.st, c.stencil ? sh::TexRet::kUint : sh::TexRet::kFloat);
        sh::Inst& tx = m.emit(Op::kTex, O(o), I(t));
        tx.unit = 1, tx.target = c.st;
        enc::Shader* fs = enc::shader_create(m);
        st.fs = reinterpret_cast<pp::Shader*>(fs), st.fs_ir = &m;
        pp::TexBinding& tb = st.tex[pp::kStageFs][1];
        tb.tex.fmt = c.fmt, tb.tex.target = c.storage, tb.tex.width = tb.tex.height = 32;
        tb.tex.depth = c.depth, tb.tex.levels = c.levels;
        const uint64_t size = enc::zs_tex_size(tb.tex);
        enc::ZsLayout zl;
        check((std::string("zs layout ") + c.name).c_str(),
              size && enc::zs_layout(c.fmt, 32, 32, zl, 1, c.depth, c.levels) && size == zl.size);
        const layout::Layout& pl = c.stencil ? zl.s : zl.z;
        check((std::string("page aligned layers ") + c.name).c_str(), c.depth == 1 || pl.layer_stride % layout::kPage == 0);
        tb.tex.target = c.view, tb.tex.driver_layout = true, tb.tex.stencil = c.stencil;
        tb.tex.first_layer = c.first, tb.tex.layers = c.layers, tb.tex.mem = {kTex, size};
        tb.samp.compare = c.st == sh::TexTarget::kShadowCube || c.st == sh::TexTarget::kShadow2DArray ? 3u : abi::kPipeNone;
        pp::Draw d;
        d.count = 3;
        enc::Pass pass;
        const char* why = nullptr;
        const bool drew = enc::pass_begin(st, pass, &why) && enc::draw(fx.g, pass, st, d, &why);
        check((std::string(c.name) + " draw").c_str(), drew);
        if (!drew) std::printf("  why: %s\n", why ? why : "?");
        enc::PassWords w;
        const uint8_t* stream = drew && enc::pass_end(fx.g, pass, w, &why) ? fx.mock.at(w.vdm, 8) : nullptr;
        Vdm v;
        if (stream) decode_draw(stream, v);
        const uint8_t* pw = stream ? fx.mock.at(v.ppp, v.ppp_words * 4) : nullptr;
        const Usc fu = pw ? decode_usc(fx.mock, kUscBase + (uint64_t{decode_ppp(pw).fs[1]} >> 6 << 6)) : Usc{};
        const uint8_t* td = fu.textures.size() == 1 ? fx.mock.at(fu.textures[0].buffer, 2 * 24) : nullptr;
        if (!td) {
            check((std::string(c.name) + " tables").c_str(), false);
        } else {
            const std::string n = c.name;
            check_eq((n + " dimension").c_str(), bits(td + 24, 0, 4), c.dim);
            check_eq((n + " gpu layout").c_str(), bits(td + 24, 4, 2), 2);
            check_eq((n + " channels").c_str(), bits(td + 24, 6, 7),
                     c.stencil ? desc::channels::kR8 : c.fmt == abi::PipeFmt::kZ16Unorm ? desc::channels::kR16 : desc::channels::kR32);
            check_eq((n + " layers").c_str(), bits(td + 24, 110, 14) + 1, c.field);
            check_eq((n + " levels").c_str(), bits(td + 24, 60, 4), c.levels - 1);
            check_eq((n + " address").c_str(), bits(td + 24, 66, 36) << 4,
                     kVramVa + kTex + (c.stencil ? zl.s_offset : 0) + uint64_t{c.first} * pl.layer_stride);
        }
        st.fs = reinterpret_cast<pp::Shader*>(fx.fs), st.fs_ir = &fx.fsm;
        enc::shader_destroy(fx.g, fs);
    }
    // Views past the stored layers and 3D are declined
    {
        Fixture fx;
        pp::State& st = *fx.st;
        sh::Module m = tex_fs(1);
        enc::Shader* fs = enc::shader_create(m);
        st.fs = reinterpret_cast<pp::Shader*>(fs), st.fs_ir = &m;
        pp::TexBinding& tb = st.tex[pp::kStageFs][1];
        tb.tex.fmt = abi::PipeFmt::kZ32Float, tb.tex.target = T::k2DArray, tb.tex.width = tb.tex.height = 32, tb.tex.depth = 4;
        tb.tex.driver_layout = true, tb.tex.mem = {kTex, enc::zs_tex_size(tb.tex)};
        tb.tex.target = T::k2D, tb.tex.first_layer = 4, tb.tex.layers = 1;
        pp::Draw d;
        d.count = 3;
        const char* why = nullptr;
        enc::Pass pass;
        check("depth view past the layers declined", enc::pass_begin(st, pass, &why) && !enc::draw(fx.g, pass, st, d, &why));
        tb.tex.first_layer = 3;
        check("last depth layer as 2D", enc::draw(fx.g, pass, st, d, &why));
        st.fs = reinterpret_cast<pp::Shader*>(fx.fs), st.fs_ir = &fx.fsm;
        enc::shader_destroy(fx.g, fs);
    }
    // Layer 2, level 1 of a Z24S8 array as the depth target: both planes there, strides of the whole layer
    {
        Fixture fx;
        pp::State& st = *fx.st;
        enc::ZsLayout zl;
        check("target layout", enc::zs_layout(abi::PipeFmt::kZ24UnormS8Uint, 64, 32, zl, 1, 4, 2));
        pp::Surface& z = st.zs;
        z.fmt = abi::PipeFmt::kZ24UnormS8Uint, z.mem = {kTex, zl.size}, z.width = 32, z.height = 16;
        z.tex_width = 64, z.tex_height = 32, z.depth = 4, z.levels = 2, z.level = 1, z.layer = 2;
        z.target = T::k2DArray;
        st.color[0].width = 32, st.color[0].height = 16;
        enc::Pass pass;
        const char* why = nullptr;
        pp::Draw d;
        d.count = 3;
        check("depth layer target", enc::pass_begin(st, pass, &why) && enc::draw(fx.g, pass, st, d, &why));
        enc::PassWords w;
        check("depth layer pass end", enc::pass_end(fx.g, pass, w, &why));
        check_eq("depth layer base", w.zls.z_base, kVramVa + kTex + 2 * zl.z.layer_stride + zl.z.level_offset[1]);
        check_eq("stencil layer base", w.zls.s_base, kVramVa + kTex + zl.s_offset + 2 * zl.s.layer_stride + zl.s.level_offset[1]);
        check_eq("depth layer stride", w.zls.z_stride, ((zl.z.layer_stride / layout::kPage - 1) << 14) | 1);
        check_eq("level pixels", w.zls.pixels, 31 | 15 << 15);
        z.layer = 4;
        check("layer past the texture declined", !enc::pass_begin(st, pass, &why));
        // CPU copies at that layer and level
        std::vector<uint8_t> image(zl.size);
        const uint32_t v = 0x5a800000u | 0x123456u, back = 0;
        check("zs copy in at a layer and level",
              enc::zs_copy(zl, abi::PipeFmt::kZ24UnormS8Uint, image.data(), 2, 1, 5, 3, 1, 1, reinterpret_cast<const uint8_t*>(&v), nullptr));
        check_eq("stencil at the layer and level", image[zl.s_offset + layout::offset(zl.s, 2, 1, 5, 3)], 0x5a);
        float zf = 0.0f;
        __builtin_memcpy(&zf, image.data() + layout::offset(zl.z, 2, 1, 5, 3), 4);
        check("depth at the layer and level", zf == static_cast<float>(v & 0xffffffu) / 16777215.0f);
        uint32_t out = back;
        check("zs copy out", enc::zs_copy(zl, abi::PipeFmt::kZ24UnormS8Uint, image.data(), 2, 1, 5, 3, 1, 1, nullptr,
                                          reinterpret_cast<uint8_t*>(&out)));
        check_eq("zs copy round trip", out, v);
        check("zs copy past the levels refused",
              !enc::zs_copy(zl, abi::PipeFmt::kZ24UnormS8Uint, image.data(), 0, zl.z.levels, 0, 0, 1, 1, nullptr, reinterpret_cast<uint8_t*>(&out)));
        check("zs copy past the layers refused",
              !enc::zs_copy(zl, abi::PipeFmt::kZ24UnormS8Uint, image.data(), 4, 0, 0, 0, 1, 1, nullptr, reinterpret_cast<uint8_t*>(&out)));
        check("zs copy outside the level refused",
              !enc::zs_copy(zl, abi::PipeFmt::kZ24UnormS8Uint, image.data(), 0, 1, 32, 0, 1, 1, nullptr, reinterpret_cast<uint8_t*>(&out)));
    }
}


// Custom border colours: samplers of 24 bytes with the border in the format's channels and types
// (agx_state.c:2797-2838, agx_border.c), sampler state count "8 extended"
void t_border() {
    struct Case {
        const char* name;
        abi::PipeFmt fmt;
        float border[4];
        uint32_t want[4];
    };
    auto bits_of = [](uint32_t x) { float v; std::memcpy(&v, &x, 4); return v; };
    const Case cs[] = {
        {"rgba8 unorm", abi::PipeFmt::kR8G8B8A8Unorm, {0.5f, 0.25f, 2.0f, -1.0f}, {128, 64, 255, 0}},
        {"bgra8 unorm", abi::PipeFmt::kB8G8R8A8Unorm, {1.0f, 0.0f, 0.2f, 0.6f}, {51, 0, 255, 153}},
        {"r8 snorm", abi::PipeFmt::kR8Snorm, {-0.5f, 1.0f, 1.0f, 1.0f}, {0xc0, 0, 0, 0}},
        {"rg16 float", abi::PipeFmt::kR16G16Float, {1.0f, -2.0f, 0, 0}, {0x3c00, 0xc000, 0, 0}},
        {"rgba32 uint", abi::PipeFmt::kR32G32B32A32Uint, {bits_of(7), bits_of(0xffffffff), bits_of(1), bits_of(0)},
         {7, 0xffffffff, 1, 0}},
        {"rgba8 sint", abi::PipeFmt::kR8G8B8A8Sint, {bits_of(200), bits_of(0xffffff00), bits_of(5), bits_of(0)},
         {0x7f, 0x80, 5, 0}},
        {"b5g6r5 unorm", abi::PipeFmt::kB5G6R5Unorm, {1.0f, 0.5f, 0.0f, 1.0f}, {0, 32, 31, 0}},
        {"r11g11b10 float", abi::PipeFmt::kR11G11B10Float, {0.5f, -2.0f, 65504.0f, 0.25f}, {0x3800, 0xc000, 0x7bff, 0}},
        {"r9g9b9e5 float", abi::PipeFmt::kR9G9B9E5Float, {1.0f, 0.0f, 3.0f, 0.5f}, {0x3c00, 0, 0x4200, 0}},
        // agx_border.c:33-84, 114: sRGB colour channels in 12 bits, compressed formats in their decoded precision
        {"rgba8 srgb", abi::PipeFmt::kR8G8B8A8Srgb, {0.5f, 0.25f, 1.0f, 0.6f}, {2048, 1024, 4095, 153}},
        {"bgra8 srgb", abi::PipeFmt::kB8G8R8A8Srgb, {1.0f, 0.0f, 0.2f, 0.6f}, {819, 0, 4095, 153}},
        {"bc1 unorm", abi::PipeFmt::kBc1Unorm, {0.5f, 0.25f, 1.0f, 0.0f}, {128, 64, 255, 0}},
        {"bc3 srgb", abi::PipeFmt::kBc3Srgb, {0.5f, 0.25f, 1.0f, 0.6f}, {2048, 1024, 4095, 153}},
        {"bc4 snorm", abi::PipeFmt::kBc4Snorm, {-0.5f, 1.0f, 1.0f, 1.0f}, {0x3000, 0, 0, 0}},
        {"bc5 unorm", abi::PipeFmt::kBc5Unorm, {0.5f, 1.0f, 1.0f, 1.0f}, {8192, 16383, 0, 0}},
        {"eac rg11 snorm", abi::PipeFmt::kEacRg11Snorm, {1.0f, -1.0f, 0, 0}, {1023, 0x401, 0, 0}},
        {"bc6h ufloat", abi::PipeFmt::kBc6hUfloat, {0.5f, -2.0f, 1.0f, 0.25f}, {0x3800, 0xc000, 0x3c00, 0}},
        {"etc2 rgb8a1 unorm", abi::PipeFmt::kEtc2Rgb8A1Unorm, {0.2f, 0.4f, 0.6f, 1.0f}, {51, 102, 153, 255}},
    };
    for (const Case& c : cs) {
        Fixture fx;
        pp::State& st = *fx.st;
        sh::Module m = tex_fs(2);
        enc::Shader* fs = enc::shader_create(m);
        st.fs = reinterpret_cast<pp::Shader*>(fs), st.fs_ir = &m;
        pp::TexBinding& tb = st.tex[pp::kStageFs][2];
        tb.tex.fmt = c.fmt, tb.tex.mem = {0x20000, 1024}, tb.tex.width = 16, tb.tex.height = 4;
        tb.samp.wrap[0] = abi::PipeWrap::kClampToBorder;
        std::memcpy(tb.samp.border, c.border, sizeof(c.border));
        pp::Draw d;
        d.count = 3;
        enc::Pass pass;
        const char* why = nullptr;
        const bool drew = enc::pass_begin(st, pass, &why) && enc::draw(fx.g, pass, st, d, &why);
        check((std::string("border draw ") + c.name).c_str(), drew);
        if (!drew) std::printf("  why: %s\n", why ? why : "?");
        enc::PassWords w;
        const uint8_t* stream = drew && enc::pass_end(fx.g, pass, w, &why) ? fx.mock.at(w.vdm, 8) : nullptr;
        Vdm v;
        if (stream) decode_draw(stream, v);
        const uint8_t* pw = stream ? fx.mock.at(v.ppp, v.ppp_words * 4) : nullptr;
        if (pw) {
            const Ppp s = decode_ppp(pw);
            check_eq((std::string("extended sampler states ") + c.name).c_str(), s.fs[0] >> 9 & 7, 6);
            const Usc fu = decode_usc(fx.mock, kUscBase + (uint64_t{s.fs[1]} >> 6 << 6));
            const uint8_t* sd = fu.samplers.size() == 1 ? fx.mock.at(fu.samplers[0].buffer, 3 * 24) : nullptr;
            check("sampler table", sd);
            if (sd) {
                check_eq((std::string("custom border colour ") + c.name).c_str(), bits(sd + 2 * 24, 55, 2), 3);
                check_eq("unbound unit zero", bits(sd, 0, 64), 0);
                for (uint32_t k = 0; k < 4; ++k)
                    check_eq((std::string("border channel ") + c.name).c_str(), w32(sd + 2 * 24 + 8 + 4 * k), c.want[k]);
            }
        } else {
            check("border pass words", false);
        }
        st.fs = reinterpret_cast<pp::Shader*>(fx.fs), st.fs_ir = &fx.fsm;
        enc::shader_destroy(fx.g, fs);
    }
    // Black and white borders stay compact
    Fixture fx;
    pp::State& st = *fx.st;
    sh::Module m = tex_fs(0);
    enc::Shader* fs = enc::shader_create(m);
    st.fs = reinterpret_cast<pp::Shader*>(fs), st.fs_ir = &m;
    pp::TexBinding& tb = st.tex[pp::kStageFs][0];
    tb.tex.fmt = abi::PipeFmt::kBc1Unorm, tb.tex.mem = {0x20000, 256}, tb.tex.width = tb.tex.height = 4;
    tb.samp.wrap[1] = abi::PipeWrap::kClampToBorder;
    tb.samp.border[3] = 1.0f;
    pp::Draw d;
    d.count = 3;
    const char* why = nullptr;
    check("opaque black border", enc::supported(fx.g, st, d, &why));
    tb.samp.border[0] = 0.5f;
    check("custom border of a compressed format", enc::supported(fx.g, st, d, &why));
    st.fs = reinterpret_cast<pp::Shader*>(fx.fs), st.fs_ir = &fx.fsm;
    enc::shader_destroy(fx.g, fs);
}

// Integer textures and targets (GL 3.0 EXT_texture_integer, GL 4.6 17.3.6): texture_load returns the raw words, the
// tile holds the integer bits without conversion, blending is ignored and logic ops apply; descriptors and end-of-tile
// store keep the integer type and tile format
void t_integer() {
    using desc::TexType;
    using isa::MemFmt;
    struct Case {
        const char* name;
        abi::PipeFmt fmt;
        bool logic;
        MemFmt tib;   // formats.c:87-135
        TexType type;
    };
    const Case cs[] = {
        {"rgba8 uint", abi::PipeFmt::kR8G8B8A8Uint, false, MemFmt::kI8, TexType::kUint},
        {"rgba8 sint", abi::PipeFmt::kR8G8B8A8Sint, false, MemFmt::kI8, TexType::kSint},
        {"rg16 uint", abi::PipeFmt::kR16G16Uint, false, MemFmt::kI16, TexType::kUint},
        {"rgba16 sint xor", abi::PipeFmt::kR16G16B16A16Sint, true, MemFmt::kI16, TexType::kSint},
        {"r32 uint", abi::PipeFmt::kR32Uint, false, MemFmt::kI32, TexType::kUint},
        {"rgba32 sint xor", abi::PipeFmt::kR32G32B32A32Sint, true, MemFmt::kI32, TexType::kSint},
        {"rgb10a2 uint", abi::PipeFmt::kR10G10B10A2Uint, false, MemFmt::kI16, TexType::kUint},
    };
    static constexpr uint32_t kAdd[4] = {1, 0xffffffffu, 0x100, 7};
    for (const Case& c : cs) {
        const std::string n = c.name;
        fb::apple_agx::fmt::Info fi;
        check(("integer format " + n).c_str(), fb::apple_agx::fmt::info(c.fmt, fi) && fi.renderable && fi.tib == c.tib &&
                                                   fi.type == c.type);
        const bool sint = c.type == TexType::kSint;
        Fixture fx;
        pp::State& st = *fx.st;
        sh::Module m;
        m.stage = sh::Stage::kFragment;
        m.sampler(1, sh::TexTarget::k2D, sint ? sh::TexRet::kInt : sh::TexRet::kUint);
        const uint32_t fc = m.input(sh::Sem::kFragCoord, 0, sh::Interp::kNoPerspective, 0x3);
        const uint32_t o = m.output(sh::Sem::kColor, 0);
        const uint32_t zero = m.imm_u(0, 0, 0, 0), t = m.temp(), v = m.temp();
        m.emit(Op::kF2I, D(t, 0x3), I(fc));
        m.emit(Op::kMov, D(t, 0xc), sh::msrc(zero));
        sh::Inst& tx = m.emit(Op::kTxf, D(v), R(t), sh::msrc(zero));
        tx.unit = 1, tx.target = sh::TexTarget::k2D;
        m.emit(Op::kIAdd, D(v), R(v), sh::msrc(m.imm_u(kAdd[0], kAdd[1], kAdd[2], kAdd[3])));
        m.emit(Op::kMov, O(o), R(v));
        enc::Shader* fs = enc::shader_create(m);
        st.fs = reinterpret_cast<pp::Shader*>(fs), st.fs_ir = &m;
        const uint32_t bytes = pp::fmt_info(c.fmt).bytes;
        pp::TexBinding& tb = st.tex[pp::kStageFs][1];
        tb.tex.fmt = c.fmt, tb.tex.mem = {0x20000, 16 * 16 * bytes}, tb.tex.width = tb.tex.height = 16;
        st.color[0].fmt = c.fmt, st.color[0].pitch = kW * bytes;
        st.blend[0].enable = true;
        st.blend[0].src_rgb = st.blend[0].dst_rgb = st.blend[0].src_a = st.blend[0].dst_a = abi::PipeBlendFactor::kOne;
        st.blend[0].logic = c.logic, st.blend[0].logic_op = abi::PipeLogicOp::kXor;
        pp::Draw d;
        d.count = 3;
        enc::Pass pass;
        const char* why = nullptr;
        const bool drew = enc::pass_begin(st, pass, &why) && enc::draw(fx.g, pass, st, d, &why);
        check(("integer draw " + n).c_str(), drew);
        if (!drew) std::printf("  why: %s\n", why ? why : "?");
        const uint32_t tib_off = pass.tib.offset[0];
        enc::PassWords w;
        const uint8_t* stream = drew && enc::pass_end(fx.g, pass, w, &why) ? fx.mock.at(w.vdm, 8) : nullptr;
        Vdm vd;
        if (stream) decode_draw(stream, vd);
        const uint8_t* pw = stream ? fx.mock.at(vd.ppp, vd.ppp_words * 4) : nullptr;
        check(("integer pass words " + n).c_str(), pw);
        if (pw) {
            const Usc fu = decode_usc(fx.mock, kUscBase + (uint64_t{decode_ppp(pw).fs[1]} >> 6 << 6));
            const uint8_t* td = fu.textures.size() == 1 ? fx.mock.at(fu.textures[0].buffer, 2 * 24) : nullptr;
            check(("integer texture table " + n).c_str(), td);
            if (td) {
                check_eq(("integer texture channels " + n).c_str(), bits(td + 24, 6, 7), fi.channels);
                check_eq(("integer texture type " + n).c_str(), bits(td + 24, 13, 3), static_cast<uint32_t>(fi.type));
            }
            // The program on the interpreter: texel words per lane and channel, the tile prefilled with other bits
            agxsim::Machine sim;
            sim.lanes = 4;
            map_memory(fx.mock, sim);
            load_uniforms(fx.mock, fu, sim);
            sim.cf.assign(64, std::vector<uint32_t>(agxsim::kMaxLanes, u(1.0f)));
            auto texel = [](uint32_t l, uint32_t ch) { return 0x9e3779b9u * (l + 1) ^ (0x01020304u << ch); };
            int bad_tex = 0;
            sim.tex = [&](const agxsim::TexCall& call, uint32_t out[4]) {
                if (!call.load || call.texture != 1 || call.coord[0] != 3 + call.lane || call.coord[1] != 5) ++bad_tex;
                for (uint32_t ch = 0; ch < 4; ++ch) out[ch] = texel(call.lane, ch);
            };
            const uint32_t unit = c.tib == MemFmt::kI8 ? 1 : c.tib == MemFmt::kI16 ? 2 : 4;
            const uint32_t mask = unit == 4 ? ~0u : (1u << (8 * unit)) - 1u;
            for (uint32_t l = 0; l < 4; ++l) {
                sim.sr_pos[0][l] = 3 + l, sim.sr_pos[1][l] = 5;
                for (uint32_t ch = 0; ch < 4; ++ch) sim.tile[l][tib_off + ch * unit] = (0x5a5a5a5au + l + ch) & mask;
            }
            const bool ran = sim.run(code_at(fx.mock, kUscBase + fu.code));
            check(("integer program runs " + n).c_str(), ran && !bad_tex);
            if (!ran) std::printf("  sim: %s\n", sim.err.c_str());
            for (uint32_t l = 0; ran && l < 4; ++l)
                for (uint32_t ch = 0; ch < pp::fmt_info(c.fmt).comps; ++ch) {
                    const uint32_t src = texel(l, ch) + kAdd[ch], dst = (0x5a5a5a5au + l + ch) & mask;
                    check_eq(("integer tile bits " + n).c_str(), sim.tile[l][tib_off + ch * unit], (c.logic ? src ^ dst : src) & mask);
                }
        }
        // End-of-tile store in the integer tile format through a PBE of the integer type
        const Usc eu = drew ? decode_usc(fx.mock, kUscBase + w.eot_usc) : Usc{};
        const std::vector<uint8_t> eot = drew ? code_at(fx.mock, kUscBase + eu.code) : std::vector<uint8_t>{};
        check(("integer eot " + n).c_str(), eot.size() >= 18 && eu.textures.size() == 1);
        if (eot.size() >= 18 && eu.textures.size() == 1) {
            check_eq(("integer eot format " + n).c_str(), bits(&eot[6], 8, 1) | bits(&eot[6], 64, 3) << 1,
                     static_cast<uint32_t>(c.tib));
            const uint8_t* pbe = fx.mock.at(eu.textures[0].buffer, 24);
            check(("integer pbe " + n).c_str(), pbe && bits(pbe, 6, 7) == fi.channels &&
                                                   bits(pbe, 13, 3) == static_cast<uint32_t>(fi.type));
        }
        st.fs = reinterpret_cast<pp::Shader*>(fx.fs), st.fs_ir = &fx.fsm;
        enc::shader_destroy(fx.g, fs);
    }
}

// GL 3.0 formats beyond 2.1: RGTC and float depth descriptors (EXT_texture_compression_rgtc, ARB_depth_buffer_float)
void t_gl30_formats() {
    // Z32F with and without a stencil plane as depth targets: ZLS format 32F
    for (abi::PipeFmt f : {abi::PipeFmt::kZ32Float, abi::PipeFmt::kZ32FloatS8X24Uint}) {
        enc::ZsLayout zl;
        check("float depth layout", enc::zs_layout(f, kW, kH, zl) && zl.depth && !zl.z16 && zl.stencil == (f != abi::PipeFmt::kZ32Float));
    }
}

// sRGB: texture descriptors decode before filtering, targets blend and clear in linear space through the SRGBA8
// tile format and their PBE encodes (GL 4.6 8.24, 17.3.7)
void t_srgb() {
    for (const abi::PipeFmt f : {abi::PipeFmt::kB8G8R8A8Srgb, abi::PipeFmt::kR8G8B8A8Unorm}) {
        const bool srgb = f == abi::PipeFmt::kB8G8R8A8Srgb;
        Fixture fx;
        pp::State& st = *fx.st;
        sh::Module m = tex_fs(1);
        enc::Shader* fs = enc::shader_create(m);
        st.fs = reinterpret_cast<pp::Shader*>(fs), st.fs_ir = &m;
        pp::TexBinding& tb = st.tex[pp::kStageFs][1];
        tb.tex.fmt = f, tb.tex.mem = {0x20000, 1024}, tb.tex.width = 16, tb.tex.height = 4;
        layout::Layout tl;
        check("srgb target layout", enc::tex_layout(f, abi::PipeTexTarget::k2D, kW, kH, 1, 1, 1, tl));
        pp::Surface& t0 = st.color[0];
        t0 = pp::Surface{};
        t0.mem = {0x40000, tl.size}, t0.fmt = f, t0.levels = 1;
        t0.width = t0.tex_width = kW, t0.height = t0.tex_height = kH;
        pp::Draw d;
        d.count = 3;
        enc::Pass pass;
        const char* why = nullptr;
        pp::Clear c;
        c.mask = abi::kPipeClearColor;
        c.color[0] = 0.25f, c.color[1] = 0.0031308f, c.color[2] = 1.0f, c.color[3] = 0.25f;
        const bool drew = enc::pass_begin(st, pass, &why) && enc::pass_clear(pass, st, c) && enc::draw(fx.g, pass, st, d, &why);
        check("srgb draw", drew);
        enc::PassWords w;
        const uint8_t* stream = drew && enc::pass_end(fx.g, pass, w, &why) ? fx.mock.at(w.vdm, 8) : nullptr;
        Vdm v;
        if (stream) decode_draw(stream, v);
        const uint8_t* pw = stream ? fx.mock.at(v.ppp, v.ppp_words * 4) : nullptr;
        check("srgb pass words", pw);
        if (!pw) continue;
        const Usc fu = decode_usc(fx.mock, kUscBase + (uint64_t{decode_ppp(pw).fs[1]} >> 6 << 6));
        const uint8_t* td = fu.textures.size() == 1 ? fx.mock.at(fu.textures[0].buffer + 24, 24) : nullptr;
        check("srgb texture descriptor", td);
        if (td) check_eq("texture srgb bit (cmdbuf.xml Texture sRGB)", bits(td, 108, 1), srgb);
        const Usc eu = decode_usc(fx.mock, kUscBase + w.eot_usc);
        const uint8_t* pd = eu.textures.size() == 1 ? fx.mock.at(eu.textures[0].buffer, 24) : nullptr;
        check("pbe descriptor", pd);
        if (pd) check_eq("pbe srgb bit", bits(pd, 125, 1), srgb);
        // Clear value encoded by the tile format: 0.25 -> 137, the linear segment's end 0.0031308 -> 10
        const Usc bu = decode_usc(fx.mock, kUscBase + w.bg_usc);
        agxsim::Machine cs;
        cs.lanes = 4;
        const bool ran = bu.ok && cs.run(code_at(fx.mock, kUscBase + bu.code));
        check("srgb clear program runs", ran);
        if (ran) {
            const uint32_t o = pass.tib.offset[0];
            check_eq("srgb clear red", cs.tile[1][o], srgb ? 137 : 64);
            check_eq("srgb clear green", cs.tile[1][o + 1], srgb ? 10 : 1);
            check_eq("srgb clear blue", cs.tile[1][o + 2], 255);
            check_eq("srgb clear alpha linear", cs.tile[1][o + 3], 64);
        }
        st.fs = reinterpret_cast<pp::Shader*>(fx.fs), st.fs_ir = &fx.fsm;
        enc::shader_destroy(fx.g, fs);
    }
}

// Sampler LOD bias: a uniform of sampling shaders only, clamped to +-16 (agx_state.c:511)
void t_lod_bias() {
    Fixture fx;
    pp::State& st = *fx.st;
    pp::Draw d;
    d.count = 3;
    enc::Pass pass;
    const char* why = nullptr;
    st.tex[pp::kStageFs][3].tex.fmt = abi::PipeFmt::kR8G8B8A8Unorm;
    st.tex[pp::kStageFs][3].tex.mem = {0x20000, 64};
    st.tex[pp::kStageFs][3].tex.width = st.tex[pp::kStageFs][3].tex.height = 4;
    st.tex[pp::kStageFs][3].samp.lod_bias = -20.0f;
    check("lod bias pass", enc::pass_begin(st, pass, &why) && enc::draw(fx.g, pass, st, d, &why));
    check_eq("bias of an unsampled unit: no variant", fx.mock.code_allocs, 2);
    sh::Module m = tex_fs(3);
    enc::Shader* fs = enc::shader_create(m);
    st.fs = reinterpret_cast<pp::Shader*>(fs), st.fs_ir = &m;
    const bool drew = enc::draw(fx.g, pass, st, d, &why);
    check("biased lookup drawn", drew);
    if (!drew) std::printf("  why: %s\n", why ? why : "?");
    enc::PassWords w;
    check("lod bias pass end", enc::pass_end(fx.g, pass, w, &why));
    const uint8_t* stream = fx.mock.at(w.vdm, 8);
    if (drew && stream) {
        Vdm v;
        decode_draw(stream + decode_draw(stream, v), v);
        const uint8_t* pw = fx.mock.at(v.ppp, v.ppp_words * 4);
        const Usc fu = pw ? decode_usc(fx.mock, kUscBase + (uint64_t{decode_ppp(pw).fs[1]} >> 6 << 6)) : Usc{};
        agxsim::Machine sim;
        sim.lanes = 4;
        load_uniforms(fx.mock, fu, sim);
        int calls = 0;
        sim.tex = [&](const agxsim::TexCall& c, uint32_t out[4]) {
            ++calls;
            check("biased implicit LOD", c.lod_mode == 5 && c.lod == -16.0f && c.texture == 3);
            out[0] = out[1] = out[2] = out[3] = 0;
        };
        check("biased lookup runs", sim.run(code_at(fx.mock, kUscBase + fu.code)) && calls);
    }
    st.fs = reinterpret_cast<pp::Shader*>(fx.fs), st.fs_ir = &fx.fsm;
    enc::shader_destroy(fx.g, fs);
}

// Fragment storage writes: the binding's address and limit as uniforms, late Z of a NaN under NEVER with ALWAYS
// in the face words (hk_cmd_draw.c:2417, 2684), tri merging off
void t_storage() {
    Fixture fx;
    pp::State& st = *fx.st;
    sh::Module m;
    m.stage = sh::Stage::kFragment;
    const uint32_t fc = m.input(sh::Sem::kFragCoord, 0);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    const uint32_t a = m.temp();
    m.sbuf(2, true);
    m.emit(Op::kF2I, D(a), I(fc));
    m.emit(Op::kIMul, D(a, 0x1), R(a), sh::msrc(m.imm_u(4, 0, 0, 0)));
    sh::Dst one;
    one.mask = 1;
    sh::Inst& sg = m.emit(Op::kStG, one, R(a, sh::swz_rep(0)), I(fc, sh::swz_rep(1)));
    sg.unit = 2;
    m.emit(Op::kMov, O(o), I(fc));
    enc::Shader* fs = enc::shader_create(m);
    st.fs = reinterpret_cast<pp::Shader*>(fs), st.fs_ir = &m;
    constexpr uint64_t kBuf = 0x30000;
    st.gfx_sbuf[pp::kStageFs][2] = {kBuf, 8};
    enc::ZsLayout zl;
    check("Z32F layout", enc::zs_layout(abi::PipeFmt::kZ32Float, kW, kH, zl));
    st.zs.mem = {0x80000, zl.size};
    st.zs.width = kW, st.zs.height = kH, st.zs.fmt = abi::PipeFmt::kZ32Float, st.zs.driver_zs = true;
    st.ds.depth_test = true, st.ds.depth_func = abi::PipeCompare::kNever;
    pp::Draw d;
    d.count = 3;
    enc::Pass pass;
    const char* why = nullptr;
    const bool drew = enc::pass_begin(st, pass, &why) && enc::draw(fx.g, pass, st, d, &why);
    check("storage draw", drew);
    if (!drew) std::printf("  why: %s\n", why ? why : "?");
    enc::PassWords w;
    const uint8_t* stream = drew && enc::pass_end(fx.g, pass, w, &why) ? fx.mock.at(w.vdm, 8) : nullptr;
    Vdm v;
    if (stream) decode_draw(stream, v);
    const uint8_t* pw = stream ? fx.mock.at(v.ppp, v.ppp_words * 4) : nullptr;
    check("storage ppp", pw);
    if (pw) {
        const Ppp s = decode_ppp(pw);
        check_eq("tri merging off", s.fc >> 26 & 1, 1);
        check_eq("NEVER as ALWAYS", s.face >> 24 & 7, 7);
        const Usc fu = decode_usc(fx.mock, kUscBase + (uint64_t{s.fs[1]} >> 6 << 6));
        agxsim::Machine sim;
        sim.lanes = 4;
        map_memory(fx.mock, sim);
        load_uniforms(fx.mock, fu, sim);
        sim.cf.assign(64, std::vector<uint32_t>(agxsim::kMaxLanes, 0));
        for (uint32_t l = 0; l < 4; ++l) sim.sr_pos[0][l] = l, sim.sr_pos[1][l] = 5 + l;
        check("storage fragment runs", sim.run(code_at(fx.mock, kUscBase + fu.code)));
        const std::vector<uint8_t>& vr = sim.mem[kVramVa];
        for (uint32_t l = 0; l < 4; ++l) {
            uint32_t got = 0;
            std::memcpy(&got, vr.data() + kBuf + 4 * l, 4);
            check_eq("stored inside, dropped past the end", got, l < 2 ? u(5.5f + float(l)) : 0u);
        }
        for (uint32_t l = 0; l < 4; ++l)
            check("NaN depth", sim.depth_written[l] && std::isnan(f(sim.depth[l])));
    }
    st.fs = reinterpret_cast<pp::Shader*>(fx.fs), st.fs_ir = &fx.fsm;
    enc::shader_destroy(fx.g, fs);
}

// texture_load as the descriptor decoded by hand (cmdbuf.xml:283) selects: texel (x, y) of its first level
struct TexModel {
    const Mock& m;
    uint64_t descs = 0;
    int calls = 0, bad = 0;
    void operator()(const agxsim::TexCall& c, uint32_t out[4]) {
        ++calls;
        const uint8_t* d = m.at(descs + 24 * c.texture, 24);
        // 2D, or 2D arrays of layered passes (the layer after x and y)
        if (!d || !c.load || (c.dim != 2 && c.dim != 3) || bits(d, 0, 4) != c.dim || c.lod_mode != 6 || c.lod_raw != 0) {
            ++bad;
            return;
        }
        const uint32_t layer = c.dim == 3 ? c.coord[2] : 0, depth = uint32_t(bits(d, 110, 14)) + 1;
        const uint32_t lay = uint32_t(bits(d, 4, 2)), ch = uint32_t(bits(d, 6, 7)), type = uint32_t(bits(d, 13, 3));
        const uint32_t w = uint32_t(bits(d, 28, 14)) + 1, h = uint32_t(bits(d, 42, 14)) + 1, first = uint32_t(bits(d, 56, 4));
        const uint64_t addr = bits(d, 66, 36) << 4;
        const uint32_t bytes = ch == 0x28 || ch == 0x21 ? 4 : ch == 0x38 ? 16 : 0, x = c.coord[0], y = c.coord[1];
        if (!bytes || x >= w || y >= h || (lay == 0 && layer)) {
            ++bad;
            return;
        }
        uint64_t off = 0;
        if (lay == 0) {
            off = uint64_t{y} * ((bits(d, 110, 18) << 4) + 16) + uint64_t{x} * bytes;
        } else {
            layout::Desc ld;
            ld.width = w, ld.height = h, ld.bytes = bytes, ld.renderable = true;
            ld.levels = first + 1, ld.depth = depth;
            layout::Layout l;
            if (lay != 2 || layer >= depth || !layout::make(ld, l) || l.page_aligned_layers != (bits(d, 126, 1) != 0)) {
                ++bad;
                return;
            }
            off = layout::offset(l, layer, first, x, y);
        }
        const uint8_t* p = m.at(addr + off, bytes);
        if (!p) {
            ++bad;
            return;
        }
        uint32_t v[6] = {};
        for (uint32_t k = 0; k < 4; ++k) v[k] = ch == 0x21 ? (k ? 0u : w32(p)) : bytes == 4 ? u(float(p[k]) / 255.0f) : w32(p + 4 * k);
        v[4] = type == 2 || type == 3 ? 1u : u(1.0f), v[5] = 0; // integer formats read an integer one (UNVERIFIED)
        for (uint32_t k = 0; k < 4; ++k) out[k] = v[bits(d, 16 + 3 * k, 3) < 6 ? bits(d, 16 + 3 * k, 3) : 5];
    }
};

// Storage image of level 1 of a GPU-tiled R32 uint texture: descriptors after the units (texture, then PBE),
// loads through texture_load, atomics at the layout's texel address, a lane outside left alone
void t_images() {
    Fixture fx;
    pp::State& st = *fx.st;
    sh::Module m;
    m.stage = sh::Stage::kFragment;
    const uint32_t fc = m.input(sh::Sem::kFragCoord, 0);
    const uint32_t o = m.output(sh::Sem::kColor, 0);
    const uint32_t a = m.temp(), v = m.temp(), w = m.temp();
    m.image(1, sh::TexTarget::k2D, sh::TexRet::kUint, true);
    m.emit(Op::kF2I, D(a), I(fc));
    sh::Inst& ld = m.emit(Op::kLdImg, D(v), R(a));
    ld.unit = 1, ld.target = sh::TexTarget::k2D;
    sh::Inst& at = m.emit(Op::kAtomImg, D(w, 0x1), R(a), sh::msrc(m.imm_u(5, 5, 5, 5)), R(a));
    at.unit = 1, at.target = sh::TexTarget::k2D, at.atom = sh::AtomOp::kAdd;
    m.emit(Op::kIAdd, D(v, 0x2), R(v), R(w, sh::swz_rep(0)));
    m.emit(Op::kMov, O(o), R(v));
    enc::Shader* fs = enc::shader_create(m);
    st.fs = reinterpret_cast<pp::Shader*>(fs), st.fs_ir = &m;
    constexpr uint64_t kImg = 0x40000;
    pp::Image& im = st.gfx_img[pp::kStageFs][1];
    im.tex.fmt = abi::PipeFmt::kR32Uint, im.tex.width = 16, im.tex.height = 8, im.tex.levels = 2, im.tex.driver_layout = true;
    im.level = 1;
    layout::Layout l;
    check("image layout", enc::tex_layout(im.tex, l));
    im.tex.mem = {kImg, l.size};
    for (uint32_t y = 0; y < 4; ++y)
        for (uint32_t x = 0; x < 8; ++x) {
            const uint32_t t = 100 + x + 10 * y;
            std::memcpy(fx.mock.vram.data() + kImg + layout::offset(l, 0, 1, x, y), &t, 4);
        }
    pp::Draw d;
    d.count = 3;
    enc::Pass pass;
    const char* why = nullptr;
    const bool drew = enc::pass_begin(st, pass, &why) && enc::draw(fx.g, pass, st, d, &why);
    check("image draw", drew);
    if (!drew) std::printf("  why: %s\n", why ? why : "?");
    enc::PassWords pw_;
    const uint8_t* stream = drew && enc::pass_end(fx.g, pass, pw_, &why) ? fx.mock.at(pw_.vdm, 8) : nullptr;
    Vdm vd;
    if (stream) decode_draw(stream, vd);
    const uint8_t* pw = stream ? fx.mock.at(vd.ppp, vd.ppp_words * 4) : nullptr;
    check("image ppp", pw);
    if (!pw) return;
    const Ppp sp = decode_ppp(pw);
    const Usc fu = decode_usc(fx.mock, kUscBase + (uint64_t{sp.fs[1]} >> 6 << 6));
    check("image bindings", fu.textures.size() == 1 && fu.samplers.size() == 1);
    if (fu.textures.size() != 1 || fu.samplers.size() != 1) return;
    check_eq("texture state of units and two images", fu.textures[0].count, 4);
    check("a sampler for the loads", fu.samplers[0].count >= 1);
    const uint8_t* td = fx.mock.at(fu.textures[0].buffer + 2 * 24, 48);
    check("image descriptors", td);
    if (!td) return;
    check_eq("texture of the level: first level", bits(td, 56, 4), 1);
    const uint8_t* pb = td + 24;
    check_eq("PBE layout GPU", bits(pb, 4, 2), 2);
    check_eq("PBE level", bits(pb, 100, 4), 1);
    check_eq("PBE buffer", bits(pb, 64, 36) << 4, kVramVa + kImg);
    agxsim::Machine sim;
    sim.lanes = 4;
    map_memory(fx.mock, sim);
    load_uniforms(fx.mock, fu, sim);
    TexModel tm{fx.mock, fu.textures[0].buffer};
    sim.tex = std::ref(tm);
    const uint32_t xs[4] = {0, 3, 7, 9};
    for (uint32_t k = 0; k < 4; ++k) sim.sr_pos[0][k] = xs[k], sim.sr_pos[1][k] = k;
    check("image fragment runs", sim.run(code_at(fx.mock, kUscBase + fu.code)));
    check_eq("image loads inside only", tm.bad, 0);
    const std::vector<uint8_t>& vr = sim.mem[kVramVa];
    for (uint32_t k = 0; k < 3; ++k) {
        uint32_t t = 0;
        std::memcpy(&t, vr.data() + kImg + layout::offset(l, 0, 1, xs[k], k), 4);
        check_eq("atomic add at the tiled texel", t, 105 + xs[k] + 10 * k);
        const auto it = sim.tile[k].find(0);
        check_eq("loaded texel", it != sim.tile[k].end() ? it->second : 0u, 100 + xs[k] + 10 * k);
    }
    const auto it = sim.tile[3].find(0);
    check_eq("outside reads 0", it != sim.tile[3].end() ? it->second : 1u, 0u);
    st.fs = reinterpret_cast<pp::Shader*>(fx.fs), st.fs_ir = &fx.fsm;
    enc::shader_destroy(fx.g, fs);
}

// Buffer texture: a linear 2D descriptor kTexBufWidth wide at the aligned address below the first element, the
// shader adding the elements in between and reading indices outside as the view's outside values
void t_tex_buffer() {
    // RGBA32 uint with constants in z and w, RGBA8 unorm read as float with alpha one and a tail of 2 texels; the
    // last element starts a row of the view with the tail
    for (const bool flt : {false, true}) {
        Fixture fx;
        pp::State& st = *fx.st;
        sh::Module m;
        m.stage = sh::Stage::kFragment;
        const uint32_t fc = m.input(sh::Sem::kFragCoord, 0);
        const uint32_t o = m.output(sh::Sem::kColor, 0);
        const uint32_t a = m.temp();
        m.sampler(0, sh::TexTarget::kBuffer, flt ? sh::TexRet::kFloat : sh::TexRet::kUint);
        m.emit(Op::kF2I, D(a, 0x1), I(fc));
        m.emit(Op::kIMul, D(a, 0x1), R(a), sh::msrc(m.imm_u(5461, 0, 0, 0)));
        m.emit(Op::kIAdd, D(a, 0x1), R(a), sh::msrc(m.imm_u(~0u, 0, 0, 0)));
        sh::Inst& tf = m.emit(Op::kTxf, O(o), R(a, sh::swz_rep(0)), sh::msrc(m.imm_u(0, 0, 0, 0)));
        tf.unit = 0, tf.target = sh::TexTarget::kBuffer;
        enc::Shader* fs = enc::shader_create(m);
        st.fs = reinterpret_cast<pp::Shader*>(fs), st.fs_ir = &m;
        constexpr uint64_t kBuf = 0xa0000;
        constexpr uint32_t kN = 16383;
        const uint32_t bytes = flt ? 4 : 16, tail = flt ? 2 : 0;
        for (uint32_t k = 0; k < kN; ++k) {
            const uint32_t v = (k & 0xff) | (k >> 8 & 0xff) << 8 | 0x7f0000u, w[4] = {1000000 + k, k, 7, 9};
            std::memcpy(fx.mock.vram.data() + kBuf + bytes * (tail + k), flt ? &v : w, bytes);
        }
        pp::TexBinding& tb = st.tex[pp::kStageFs][0];
        tb.tex.fmt = flt ? abi::PipeFmt::kR8G8B8A8Unorm : abi::PipeFmt::kR32G32B32A32Uint, tb.tex.target = abi::PipeTexTarget::kBuffer;
        tb.tex.width = kN, tb.tex.mem = {kBuf + bytes * tail, uint64_t{bytes} * kN};
        if (flt) tb.tex.swizzle[3] = abi::kPipeSwz1;
        else tb.tex.swizzle[2] = abi::kPipeSwz0, tb.tex.swizzle[3] = abi::kPipeSwz1;
        pp::Draw d;
        d.count = 3;
        enc::Pass pass;
        const char* why = nullptr;
        const bool drew = enc::pass_begin(st, pass, &why) && enc::draw(fx.g, pass, st, d, &why);
        check("buffer texture draw", drew);
        if (!drew) std::printf("  why: %s\n", why ? why : "?");
        enc::PassWords pw_;
        const uint8_t* stream = drew && enc::pass_end(fx.g, pass, pw_, &why) ? fx.mock.at(pw_.vdm, 8) : nullptr;
        Vdm vd;
        if (stream) decode_draw(stream, vd);
        const uint8_t* pw = stream ? fx.mock.at(vd.ppp, vd.ppp_words * 4) : nullptr;
        check("buffer texture ppp", pw);
        if (!pw) return;
        const Ppp sp = decode_ppp(pw);
        const Usc fu = decode_usc(fx.mock, kUscBase + (uint64_t{sp.fs[1]} >> 6 << 6));
        check("buffer texture bindings", fu.textures.size() == 1);
        if (fu.textures.size() != 1) return;
        const uint8_t* td = fx.mock.at(fu.textures[0].buffer, 24);
        check("buffer texture descriptor", td);
        if (!td) return;
        check_eq("linear", bits(td, 4, 2), 0);
        check_eq("dimension 2D", bits(td, 0, 4), 2);
        check_eq("width", bits(td, 28, 14) + 1, kTexBufWidth);
        check_eq("rows", bits(td, 42, 14) + 1, (kN + tail + kTexBufWidth - 1) / kTexBufWidth);
        check_eq("row stride", (bits(td, 110, 18) << 4) + 16, bytes * kTexBufWidth);
        check_eq("aligned address", bits(td, 66, 36) << 4, kVramVa + kBuf);
        agxsim::Machine sim;
        sim.lanes = 4;
        map_memory(fx.mock, sim);
        load_uniforms(fx.mock, fu, sim);
        TexModel tm{fx.mock, fu.textures[0].buffer};
        sim.tex = std::ref(tm);
        // indices -1, 16382 (the last), 10921 and 49148
        const uint32_t xs[4] = {0, 3, 2, 9};
        for (uint32_t k = 0; k < 4; ++k) sim.sr_pos[0][k] = xs[k], sim.sr_pos[1][k] = k;
        check("buffer texture fragment runs", sim.run(code_at(fx.mock, kUscBase + fu.code)));
        check_eq("loads inside the view", tm.bad, 0);
        for (uint32_t k = 0; k < 4; ++k) {
            const uint32_t i = xs[k] * 5461 - 1;
            const bool in = i < kN;
            uint32_t want[4] = {in ? 1000000 + i : 0u, in ? i : 0u, 0, 1u};
            if (flt) {
                want[0] = in ? u(float(i & 0xff) / 255.0f) : 0u, want[1] = in ? u(float(i >> 8 & 0xff) / 255.0f) : 0u;
                want[2] = in ? u(float(0x7f) / 255.0f) : 0u, want[3] = u(1.0f);
            }
            for (uint32_t c = 0; c < 4; ++c) {
                const auto it = sim.tile[k].find(4 * c);
                check_eq("buffer texel or outside", it != sim.tile[k].end() ? it->second : 0xdeadu, want[c]);
            }
        }
        st.fs = reinterpret_cast<pp::Shader*>(fx.fs), st.fs_ir = &fx.fsm;
        enc::shader_destroy(fx.g, fs);
    }
}

// Compute: a direct and an indirect dispatch in one CDM stream (barrier, launches, link, terminate); the launches
// run on the interpreter by workgroups of two SIMD groups that swap values through threadgroup memory
void t_dispatch() {
    Fixture fx;
    pp::State& st = *fx.st;
    sh::Module m;
    m.stage = sh::Stage::kCompute;
    m.local_size[0] = 16, m.local_size[1] = 4, m.local_size[2] = 1;
    m.shared_bytes = 64 * 4;
    const uint32_t ix = m.input(sh::Sem::kLocalIndex, 0), gl = m.input(sh::Sem::kGlobalId, 0);
    const uint32_t ng = m.input(sh::Sem::kNumGroups, 0);
    const uint32_t a = m.temp(), v = m.temp(), w = m.temp();
    m.sbuf(2, true);
    sh::Dst one;
    one.mask = 0x1;
    // shared[ix] = gl.x * 7 + gl.y; barrier; out[gl.y * 16 * ng.x + gl.x] = shared[(ix + 32) % 64] + 1000 ng.x + 100000 ng.y
    m.emit(Op::kIMul, D(a, 0x1), sh::isrc(ix, sh::swz_rep(0)), sh::msrc(m.imm_u(4, 0, 0, 0)));
    m.emit(Op::kIMul, D(v, 0x1), sh::isrc(gl, sh::swz_rep(0)), sh::msrc(m.imm_u(7, 0, 0, 0)));
    m.emit(Op::kIAdd, D(v, 0x1), R(v), sh::isrc(gl, sh::swz_rep(1)));
    m.emit(Op::kStS, one, R(a, sh::swz_rep(0)), R(v, sh::swz_rep(0)));
    m.emit(Op::kBarrier);
    m.emit(Op::kIAdd, D(a, 0x2), sh::isrc(ix, sh::swz_rep(0)), sh::msrc(m.imm_u(0, 32, 0, 0)));
    m.emit(Op::kAnd, D(a, 0x2), R(a), sh::msrc(m.imm_u(0, 63, 0, 0)));
    m.emit(Op::kIMul, D(a, 0x2), R(a), sh::msrc(m.imm_u(0, 4, 0, 0)));
    m.emit(Op::kLdS, D(w, 0x1), R(a, sh::swz_rep(1)));
    m.emit(Op::kIMul, D(v, 0x2), sh::isrc(ng, sh::swz_rep(0)), sh::msrc(m.imm_u(0, 1000, 0, 0)));
    m.emit(Op::kIMul, D(v, 0x4), sh::isrc(ng, sh::swz_rep(1)), sh::msrc(m.imm_u(0, 0, 100000, 0)));
    m.emit(Op::kIAdd, D(w, 0x1), R(w), R(v, sh::swz_rep(1)));
    m.emit(Op::kIAdd, D(w, 0x1), R(w), R(v, sh::swz_rep(2)));
    m.emit(Op::kIMul, D(a, 0x4), sh::isrc(ng, sh::swz_rep(0)), sh::msrc(m.imm_u(0, 0, 16, 0)));
    m.emit(Op::kIMul, D(a, 0x4), R(a), sh::isrc(gl, sh::swz_rep(1)));
    m.emit(Op::kIAdd, D(a, 0x4), R(a), sh::isrc(gl, sh::swz_rep(0)));
    m.emit(Op::kIMul, D(a, 0x4), R(a), sh::msrc(m.imm_u(0, 0, 4, 0)));
    sh::Inst& stg = m.emit(Op::kStG, one, R(a, sh::swz_rep(2)), R(w, sh::swz_rep(0)));
    stg.unit = 2;
    enc::Shader* cs = enc::shader_create(m);
    st.cs = reinterpret_cast<pp::Shader*>(cs), st.cs_ir = &m;
    constexpr uint64_t kOut0 = 0x50000, kOut1 = 0x60000, kInd = 0x70000;
    const uint32_t ind_groups[3] = {1, 2, 1};
    std::memcpy(fx.mock.vram.data() + kInd, ind_groups, 12);
    enc::ComputePass cp;
    const char* why = nullptr;
    pp::Dispatch d0;
    d0.groups[0] = 2, d0.groups[1] = 3, d0.groups[2] = 1;
    st.sbuf[2] = {kOut0, 2 * 16 * 3 * 4 * 4};
    check("dispatch supported", enc::dispatch_supported(fx.g, st, d0, &why));
    const bool ok0 = enc::dispatch(fx.g, cp, st, d0, &why);
    pp::Dispatch d1;
    d1.indirect = {kInd, 12};
    st.sbuf[2] = {kOut1, 16 * 4 * 2 * 4};
    const bool ok1 = ok0 && enc::dispatch(fx.g, cp, st, d1, &why);
    pp::Dispatch dz;
    dz.groups[1] = 0;
    const bool okz = ok1 && enc::dispatch(fx.g, cp, st, dz, &why);
    check("dispatches", okz);
    if (!okz) std::printf("  why: %s\n", why ? why : "?");
    check_eq("two launches, the empty dispatch adds none", cp.dispatches, 2);
    // Walk the stream
    struct Launch {
        uint32_t w0 = 0;
        uint64_t pipeline = 0, indirect = 0;
        uint32_t global[3] = {}, local[3] = {};
    };
    std::vector<Launch> launches;
    uint64_t va = cp.cdm;
    bool terminated = false, start_barrier = false;
    uint32_t barriers = 0, links = 0;
    for (int guard = 0; guard < 64 && okz && !terminated; ++guard) {
        size_t avail = 0;
        const uint8_t* q = fx.mock.at(va, 4, &avail);
        check("CDM stream mapped", q);
        if (!q) break;
        const uint32_t type = static_cast<uint32_t>(bits(q, 29, 3));
        if (type == 3) {
            const uint32_t b = static_cast<uint32_t>(bits(q, 0, 29));
            if (va == cp.cdm) start_barrier = b == 0x168;
            else check_eq("barrier after a launch", b, 0xfffff), ++barriers;
            va += 4;
        } else if (type == 0) {
            Launch l;
            l.w0 = w32(q);
            l.pipeline = bits(q, 38, 26) << 6;
            const bool ind = bits(q, 27, 2) == 1;
            size_t o = 8;
            if (ind) {
                l.indirect = bits(q + 8, 0, 8) << 32 | (w32(q + 12) & ~3u);
                o += 8;
            } else {
                for (uint32_t c = 0; c < 3; ++c) l.global[c] = w32(q + o + 4 * c);
                o += 12;
            }
            for (uint32_t c = 0; c < 3; ++c) l.local[c] = w32(q + o + 4 * c);
            launches.push_back(l);
            va += o + 12;
        } else if (type == 1) {
            va = bits(q, 0, 8) << 32 | w32(q + 4), ++links;
        } else if (type == 2) {
            check_eq("terminate word 1", w32(q + 4), 0);
            terminated = true;
        } else {
            check("CDM block type", false);
            break;
        }
    }
    check("stream barrier first", start_barrier);
    check("terminated", terminated);
    check_eq("one link between the launches", links, 1);
    check_eq("barriers", barriers, 2);
    check_eq("launches", launches.size(), 2);
    if (launches.size() != 2) return;
    check_eq("direct global size x", launches[0].global[0], 32);
    check_eq("direct global size y", launches[0].global[1], 12);
    check_eq("local size", launches[0].local[0] | launches[0].local[1] << 8 | launches[0].local[2] << 16, 16 | 4 << 8 | 1 << 16);
    check_eq("indirect address", launches[1].indirect, kVramVa + kInd);
    agxsim::Machine sim;
    map_memory(fx.mock, sim);
    for (uint32_t li = 0; li < 2; ++li) {
        const Launch& l = launches[li];
        const Usc u = decode_usc(fx.mock, kUscBase + l.pipeline);
        check("compute USC words", u.ok && u.has_shader && u.has_regs);
        check_eq("compute shader stage word", u.unk2, 3);
        check("threadgroup memory", u.shared && u.shared_used);
        check_eq("threadgroup memory layout", u.shared_layout, 0x24);
        check_eq("threadgroup memory 256-byte groups", u.shared_groups, 2);
        check_eq("registers unk4 as gallium's compute", u.regs_unk4, 0);
        check_eq("launch uniform groups", bits(reinterpret_cast<const uint8_t*>(&l.w0), 1, 3), (u.uniforms.empty() ? 0 : 1));
        load_uniforms(fx.mock, u, sim);
        const std::vector<uint8_t> code = code_at(fx.mock, kUscBase + u.code);
        uint32_t groups[3];
        if (l.indirect) std::memcpy(groups, sim.mem[kVramVa].data() + (l.indirect - kVramVa), 12);
        else for (uint32_t c = 0; c < 3; ++c) groups[c] = l.global[c] / l.local[c];
        std::vector<uint8_t> local(u.shared_groups * 256);
        sim.local = &local, sim.yield_at_barrier = true;
        const uint32_t n = l.local[0] * l.local[1] * l.local[2], simds = (n + 31) / 32;
        std::vector<agxsim::Machine::Group> gs(simds);
        for (uint32_t gy = 0; gy < groups[1]; ++gy)
            for (uint32_t gx = 0; gx < groups[0]; ++gx) {
                for (uint32_t k = 0; k < simds; ++k) {
                    agxsim::Machine::Group& g = gs[k];
                    g.r.assign(sizeof(sim.r) / sizeof(sim.r[0][0]), 0);
                    g.lanes = std::min(32u, n - 32 * k), g.resume_pc = 0, g.srv.clear();
                    for (uint32_t ln = 0; ln < g.lanes; ++ln) {
                        const uint32_t i = 32 * k + ln, id[3] = {i % l.local[0], i / l.local[0] % l.local[1], 0};
                        const uint32_t g3[3] = {gx, gy, 0};
                        for (uint32_t c = 0; c < 3; ++c)
                            g.srv[c][ln] = g3[c], g.srv[48 + c][ln] = id[c], g.srv[80 + c][ln] = g3[c] * l.local[c] + id[c];
                        g.srv[51][ln] = i;
                    }
                }
                std::vector<bool> done(simds);
                for (bool left = true; left;) {
                    left = false;
                    for (uint32_t k = 0; k < simds; ++k) {
                        if (done[k]) continue;
                        sim.swap_group(gs[k]);
                        const bool ran = sim.run(code);
                        const bool wait = sim.at_barrier;
                        sim.swap_group(gs[k]);
                        check("compute launch runs", ran);
                        if (!ran) { std::printf("  sim: %s\n", sim.err.c_str()); return; }
                        if (wait) left = true;
                        else done[k] = true;
                    }
                }
            }
        sim.local = nullptr;
        // Expected words: out[(gy * 16 + y) * 16 * ng.x + gx * 16 + x] from the partner of local index i
        const uint64_t out = li ? kOut1 : kOut0;
        uint32_t bad = 0;
        for (uint32_t gy = 0; gy < groups[1]; ++gy)
            for (uint32_t gx = 0; gx < groups[0]; ++gx)
                for (uint32_t i = 0; i < n; ++i) {
                    const uint32_t x = gx * 16 + i % 16, y = gy * 4 + i / 16;
                    const uint32_t j = (i + 32) % 64, px = gx * 16 + j % 16, py = gy * 4 + j / 16;
                    const uint32_t want = px * 7 + py + 1000 * groups[0] + 100000 * groups[1];
                    uint32_t got = 0;
                    std::memcpy(&got, sim.mem[kVramVa].data() + out + 4 * (uint64_t{y} * 16 * groups[0] + x), 4);
                    bad += got != want;
                }
        check_eq("compute results", bad, 0);
    }
    st.cs = nullptr, st.cs_ir = nullptr;
    enc::shader_destroy(fx.g, cs);
}

uint8_t texel8(uint32_t x, uint32_t y, uint32_t c) { return static_cast<uint8_t>(x * 3 + y * 5 + c * 7 + 1); }
float texel32(uint32_t x, uint32_t y, uint32_t c) { return 0.25f * float(x) - 0.5f * float(y) + float(c); }

// A pass without a full clear restores both targets: RGBA8 in the GPU layout, RGBA32F linear
void t_load_pass() {
    Fixture fx;
    pp::State& st = *fx.st;
    constexpr uint32_t kTiled = 0x40000;
    layout::Layout tl;
    check("tiled target layout", enc::tex_layout(abi::PipeFmt::kR8G8B8A8Unorm, abi::PipeTexTarget::k2D, kW, kH, 1, 1, 1, tl));
    st.ncolor = 2;
    st.color[1] = st.color[0];
    pp::Surface& t0 = st.color[0];
    t0 = pp::Surface{};
    t0.mem = {kTiled, tl.size};
    t0.width = kW, t0.height = kH, t0.fmt = abi::PipeFmt::kR8G8B8A8Unorm, t0.tiling = 1;
    t0.tex_width = kW, t0.tex_height = kH, t0.levels = 1;
    for (uint32_t y = 0; y < kH; ++y)
        for (uint32_t x = 0; x < kW; ++x)
            for (uint32_t c = 0; c < 4; ++c) {
                fx.mock.vram[kTiled + layout::offset(tl, 0, 0, x, y) + c] = texel8(x, y, c);
                const float v = texel32(x, y, c);
                std::memcpy(fx.mock.vram.data() + kTarget + y * kW * 16 + 16 * x + 4 * c, &v, 4);
            }
    enc::Pass pass;
    const char* why = nullptr;
    check("load pass begin", enc::pass_begin(st, pass, &why));
    enc::PassWords w;
    check("load pass end", enc::pass_end(fx.g, pass, w, &why));
    if (!w.bg_usc) return;
    // zero uniforms and preshader registers encode as one group (agx_pack_header.h:66)
    check_eq("background counts: 2 textures, one sampler, unknown 0xffff", w.bg_counts,
             1u << 1 | 1u << 4 | 1u << 9 | 1u << 12 | 0xffffu << 16);
    for (int partial = 0; partial < 2; ++partial) {
        const Usc bu = decode_usc(fx.mock, kUscBase + (partial ? w.partial_bg_usc : w.bg_usc));
        check("load usc", bu.ok && bu.has_shader && bu.shared_used && bu.textures.size() == 1 && bu.samplers.size() == 1);
        check_eq("load usc unk 2", bu.unk2, 0);
        if (bu.textures.empty() || bu.samplers.empty()) return;
        check_eq("two target textures", bu.textures[0].count, 2);
        const uint8_t* smp = fx.mock.at(bu.samplers[0].buffer, 8);
        check("sampler mapped", smp);
        if (smp) {
            check("sampler pixel coordinates", bits(smp, 38, 1));
            check_eq("sampler clamp to edge", bits(smp, 29, 9), 0);
        }
        TexModel tm{fx.mock, bu.textures[0].buffer};
        agxsim::Machine sim;
        sim.lanes = 16;
        sim.garbage(7);
        for (uint32_t l = 0; l < 16; ++l) sim.sr_pos[0][l] = 13 + 9 * (l % 4), sim.sr_pos[1][l] = 2 + 7 * (l / 4);
        sim.tex = std::ref(tm);
        const bool ran = sim.run(code_at(fx.mock, kUscBase + bu.code));
        check("load program runs", ran);
        if (!ran) std::printf("  sim: %s\n", sim.err.c_str());
        check("texture loads as the descriptors select", tm.calls == 32 && !tm.bad);
        for (uint32_t l = 0; l < 16; ++l) {
            const uint32_t x = sim.sr_pos[0][l], y = sim.sr_pos[1][l];
            for (uint32_t c = 0; c < 4; ++c) {
                auto a = sim.tile[l].find(pass.tib.offset[0] + c), b = sim.tile[l].find(pass.tib.offset[1] + 4 * c);
                check_eq("rgba8 restored", a != sim.tile[l].end() ? a->second : ~0u, texel8(x, y, c));
                check_eq("rgba32f restored", b != sim.tile[l].end() ? b->second : ~0u, u(texel32(x, y, c)));
            }
        }
    }
    // Cleared: the clear value in both, the partial render program still loads both
    enc::Pass p2;
    check("clear pass begin", enc::pass_begin(st, p2, &why));
    pp::Clear c;
    c.mask = abi::kPipeClearColor;
    c.color[0] = 0.25f, c.color[3] = 1.0f;
    check("clear recorded", enc::pass_clear(p2, st, c));
    enc::PassWords w2;
    check("clear pass end", enc::pass_end(fx.g, p2, w2, &why));
    const Usc cu = decode_usc(fx.mock, kUscBase + w2.bg_usc);
    check("clear: no textures", cu.ok && cu.textures.empty() && cu.samplers.empty());
    check_eq("clear counts", w2.bg_counts, 1u << 1 | 1u << 4 | 1u << 12 | 0xffffu << 16);
    check("partial render program loads", decode_usc(fx.mock, kUscBase + w2.partial_bg_usc).textures.size() == 1);
    check("clear is stored: empty tiles processed", w2.process_empty_tiles);
    agxsim::Machine cs;
    cs.lanes = 4;
    const bool ran = cs.run(code_at(fx.mock, kUscBase + cu.code));
    check("clear program runs", ran);
    if (ran) {
        check_eq("rgba8 cleared red", cs.tile[1][p2.tib.offset[0]], 64);
        check_eq("rgba8 cleared alpha", cs.tile[1][p2.tib.offset[0] + 3], 255);
        check_eq("rgba32f cleared red", cs.tile[1][p2.tib.offset[1]], u(0.25f));
    }
}

// Layered targets (GL 3.2 4.4.7): layers 1-2 of a 3-layer RGBA8 array. The tile programs take the layer from the
// threadgroup z (srv 2): the background loads it from a 2D array descriptor at the first layer, the end-of-tile
// program stores through a 2D array PBE of the pass's layers; the vertex shader's layer goes to the UVS slot after
// the varyings with both output select bits, only when the targets are layered
void t_layered() {
    constexpr uint32_t kTiled = 0x40000, kLayers = 3;
    auto texel = [](uint32_t x, uint32_t y, uint32_t l, uint32_t c) { return static_cast<uint8_t>(texel8(x, y, c) + 50 * l); };
    for (uint32_t ns : {1u, 2u}) {
        Fixture fx;
        pp::State& st = *fx.st;
        layout::Layout tl;
        const abi::PipeTexTarget tgt = ns > 1 ? abi::PipeTexTarget::k2DMSArray : abi::PipeTexTarget::k2DArray;
        check("layered target layout", enc::tex_layout(abi::PipeFmt::kR8G8B8A8Unorm, tgt, kW, kH, kLayers, 1, ns, tl));
        pp::Surface& t0 = st.color[0];
        t0 = pp::Surface{};
        t0.mem = {kTiled, tl.size};
        t0.width = t0.tex_width = kW, t0.height = t0.tex_height = kH, t0.fmt = abi::PipeFmt::kR8G8B8A8Unorm, t0.levels = 1;
        t0.target = tgt, t0.depth = kLayers, t0.layer = 1, t0.layers = 2, t0.samples = ns;
        if (ns == 1)
            for (uint32_t l = 0; l < kLayers; ++l)
                for (uint32_t y = 0; y < kH; ++y)
                    for (uint32_t x = 0; x < kW; ++x)
                        for (uint32_t c = 0; c < 4; ++c) fx.mock.vram[kTiled + layout::offset(tl, l, 0, x, y) + c] = texel(x, y, l, c);
        enc::Pass pass;
        const char* why = nullptr;
        check("layered pass begin", enc::pass_begin(st, pass, &why));
        check_eq("pass layers", pass.layers, 2);
        check("same layers match", enc::pass_matches(pass, st));
        t0.layers = 3;
        check("other layers do not match", !enc::pass_matches(pass, st));
        t0.layers = 2;
        // Layer output: 0x10001 keeps the low 16 bits, viewport 0 above
        sh::Module vm = vs_module();
        const uint32_t lo = vm.output(sh::Sem::kLayer, 0, 0x1);
        vm.emit(Op::kMov, sh::odst(lo, 0x1), sh::msrc(vm.imm_u(0x10001, 0, 0, 0), sh::swz_rep(0)));
        enc::Shader* vs = enc::shader_create(vm);
        st.vs = reinterpret_cast<pp::Shader*>(vs), st.vs_ir = &vm;
        pp::Draw d;
        d.count = 3;
        check("layered draw", enc::draw(fx.g, pass, st, d, &why));
        enc::PassWords w;
        check("layered pass end", enc::pass_end(fx.g, pass, w, &why));
        const uint8_t* stream = fx.mock.at(w.vdm, 8);
        if (stream) {
            Vdm v;
            decode_draw(stream, v);
            const uint8_t* pw = fx.mock.at(v.ppp, v.ppp_words * 4);
            const Ppp pp_ = pw ? decode_ppp(pw) : Ppp{};
            check("output select viewport and render target", pw && (pp_.osel >> 19 & 3) == 3);
            check_eq("output size with the layer", pp_.output_size, 17);
            const Usc vu = decode_usc(fx.mock, kUscBase + v.vs_pipeline);
            agxsim::Machine vsim;
            vsim.lanes = 3;
            map_memory(fx.mock, vsim);
            load_uniforms(fx.mock, vu, vsim);
            for (uint32_t l = 0; l < 3; ++l) vsim.s32(2 * kVsVertexIdReg, l, l), vsim.s32(2 * kVsInstanceIdReg, l, 0);
            check("layer vertex shader runs", vsim.run(code_at(fx.mock, kUscBase + vu.code)));
            for (uint32_t l = 0; l < 3; ++l) check_eq("layer slot", vsim.vary[l].count(16) ? vsim.vary[l][16] : ~0u, 1);
        } else {
            check("layered stream", false);
        }
        // End of tile: PBE and the stores of each lane at its layer
        const Usc eu = decode_usc(fx.mock, kUscBase + w.eot_usc);
        check("layered eot usc", eu.ok && eu.textures.size() == 1);
        if (!eu.textures.empty()) {
            const uint8_t* pbe = fx.mock.at(eu.textures[0].buffer, 16);
            check("layered pbe", pbe);
            if (pbe) {
                check_eq("pbe 2D array", bits(pbe, 0, 4), ns > 1 ? 8 : 3);
                check_eq("pbe layers", bits(pbe, 108, 14) + 1, 2);
                check_eq("pbe at the first layer", bits(pbe, 64, 36) << 4, kVramVa + kTiled + tl.layer_stride);
            }
            agxsim::Machine es;
            es.lanes = 4;
            es.garbage(3);
            for (uint32_t l = 0; l < 4; ++l) es.srv[2][l] = l & 1;
            std::vector<agxsim::BlockStore> stores;
            es.block_store = [&](const agxsim::BlockStore& b) { stores.push_back(b); };
            check("layered eot runs", es.run(code_at(fx.mock, kUscBase + eu.code)));
            bool ok = stores.size() == 4;
            for (const agxsim::BlockStore& b : stores) ok &= b.dim == (ns > 1 ? 8u : 3u) && b.layer == (b.lane & 1) && b.pbe == 0;
            check("eot stores at the lane's layer", ok);
            check_eq("eot layer coordinate in r2", stores.empty() ? ~0u : stores[0].coord, 4);
        }
        if (ns == 1) {
            // Background: texels of the lane's layer from the first one on
            const Usc bu = decode_usc(fx.mock, kUscBase + w.bg_usc);
            if (bu.textures.empty()) {
                check("layered background textures", false);
            } else {
                TexModel tm{fx.mock, bu.textures[0].buffer};
                agxsim::Machine sim;
                sim.lanes = 8;
                for (uint32_t l = 0; l < 8; ++l) sim.sr_pos[0][l] = 3 + 5 * l, sim.sr_pos[1][l] = 1 + 3 * l, sim.srv[2][l] = l & 1;
                sim.tex = std::ref(tm);
                check("layered background runs", sim.run(code_at(fx.mock, kUscBase + bu.code)));
                check("layered loads as the descriptor selects", tm.calls == 8 && !tm.bad);
                for (uint32_t l = 0; l < 8; ++l) {
                    auto a = sim.tile[l].find(pass.tib.offset[0] + 2);
                    check_eq("layer restored", a != sim.tile[l].end() ? a->second : ~0u,
                             texel(sim.sr_pos[0][l], sim.sr_pos[1][l], 1 + (l & 1), 2));
                }
            }
        } else {
            const Usc bu = decode_usc(fx.mock, kUscBase + w.bg_usc);
            agxsim::Machine sim;
            sim.lanes = 4, sim.samples = ns;
            for (uint32_t l = 0; l < 4; ++l) sim.srv[2][l] = 1 + (l & 1);
            int bad = 0, calls = 0;
            sim.tex = [&](const agxsim::TexCall& c, uint32_t out[4]) {
                ++calls;
                bad += c.dim != 8 || !c.array || c.coord[2] != 1 + (c.lane & 1) || c.sample >= 2;
                for (uint32_t k = 0; k < 4; ++k) out[k] = 0;
            };
            const bool ran = bu.ok && sim.run(code_at(fx.mock, kUscBase + bu.code));
            check("layered multisampled background runs", ran);
            if (!ran) std::printf("  sim: %s\n", sim.err.c_str());
            check("multisampled layer after the sample", calls == 8 && !bad);
        }
        // A fragment shader without inputs: the layer is no user varying
        {
            sh::Module cf;
            cf.stage = sh::Stage::kFragment;
            const uint32_t o = cf.output(sh::Sem::kColor, 0);
            cf.emit(Op::kMov, O(o), sh::msrc(cf.imm_f(1.0f, 0.5f, 0.25f, 1.0f)));
            enc::Shader* fs = enc::shader_create(cf);
            st.fs = reinterpret_cast<pp::Shader*>(fs), st.fs_ir = &cf;
            enc::Pass pc;
            enc::PassWords wc;
            check("layered draw without varyings", enc::pass_begin(st, pc, &why) && enc::draw(fx.g, pc, st, d, &why) &&
                                                       enc::pass_end(fx.g, pc, wc, &why));
            const uint8_t* sc = fx.mock.at(wc.vdm, 8);
            if (sc) {
                Vdm v;
                decode_draw(sc, v);
                const uint8_t* pw = fx.mock.at(v.ppp, v.ppp_words * 4);
                check_eq("output size: position, varyings and layer", pw ? decode_ppp(pw).output_size : 0, 17);
            }
            st.fs = reinterpret_cast<pp::Shader*>(fx.fs), st.fs_ir = &fx.fsm;
            enc::shader_destroy(fx.g, fs);
        }
        // Not layered: the layer output is dropped
        t0.layers = 1;
        enc::Pass p1;
        check("single layer pass", enc::pass_begin(st, p1, &why) && enc::draw(fx.g, p1, st, d, &why) && p1.layers == 1);
        enc::PassWords w1;
        check("single layer pass end", enc::pass_end(fx.g, p1, w1, &why));
        const uint8_t* s1 = fx.mock.at(w1.vdm, 8);
        if (s1) {
            Vdm v;
            decode_draw(s1, v);
            const uint8_t* pw = fx.mock.at(v.ppp, v.ppp_words * 4);
            const Ppp pp_ = pw ? decode_ppp(pw) : Ppp{};
            check("no layer output select", pw && !(pp_.osel >> 19 & 3));
            check_eq("output size without the layer", pp_.output_size, 16);
        }
        st.vs = reinterpret_cast<pp::Shader*>(fx.vs), st.vs_ir = &fx.vsm;
        enc::shader_destroy(fx.g, vs);
    }
    // Layers of the fewest attachment, layered depth at its first layer, linear layered colour declined
    {
        Fixture fx;
        pp::State& st = *fx.st;
        enc::ZsLayout zl;
        check("layered depth layout", enc::zs_layout(abi::PipeFmt::kZ32Float, kW, kH, zl, 1, 4, 1));
        layout::Layout tl;
        check("colour array layout", enc::tex_layout(abi::PipeFmt::kR8G8B8A8Unorm, abi::PipeTexTarget::k2DArray, kW, kH, 4, 1, 1, tl));
        pp::Surface& t0 = st.color[0];
        t0 = pp::Surface{};
        t0.mem = {kTiled, tl.size};
        t0.width = t0.tex_width = kW, t0.height = t0.tex_height = kH, t0.fmt = abi::PipeFmt::kR8G8B8A8Unorm, t0.levels = 1;
        t0.target = abi::PipeTexTarget::k2DArray, t0.depth = 4, t0.layers = 4;
        pp::Surface& z = st.zs;
        z.fmt = abi::PipeFmt::kZ32Float, z.mem = {0x80000, zl.size}, z.width = kW, z.height = kH;
        z.tex_width = kW, z.tex_height = kH, z.depth = 4, z.levels = 1, z.layer = 1, z.layers = 3;
        z.target = abi::PipeTexTarget::k2DArray;
        enc::Pass pass;
        const char* why = nullptr;
        check("layered depth pass", enc::pass_begin(st, pass, &why));
        check_eq("layers of the fewest attachment", pass.layers, 3);
        enc::PassWords w;
        check("layered depth pass end", enc::pass_end(fx.g, pass, w, &why));
        check_eq("layered depth base", w.zls.z_base, kVramVa + 0x80000 + zl.z.layer_stride);
        check_eq("layered depth stride", w.zls.z_stride, ((zl.z.layer_stride / layout::kPage - 1) << 14) | 1);
        st.zs = pp::Surface{};
        st.color[0] = pp::Surface{};
        st.color[0].mem = {kTarget, kW * 16 * kH * 2};
        st.color[0].width = kW, st.color[0].height = kH, st.color[0].pitch = kW * 16;
        st.color[0].fmt = abi::PipeFmt::kR32G32B32A32Float, st.color[0].layers = 2, st.color[0].layer_stride = kW * 16 * kH;
        enc::Pass lp;
        enc::PassWords lw;
        check("linear layered target declined", !(enc::pass_begin(st, lp, &why) && enc::pass_end(fx.g, lp, lw, &why)));
        st.color[0].layers = enc::kMaxLayers + 1;
        check("too many layers declined", !enc::pass_begin(st, lp, &why));
    }
}

// Multisampled pass: each sample restored by its own texture_load, the render command's sample words, coverage
// state accepted, sample shading declined
void t_multisample() {
    Fixture fx;
    pp::State& st = *fx.st;
    constexpr uint32_t kTiled = 0x40000, kN = 4;
    layout::Layout tl;
    check("ms target layout", enc::tex_layout(abi::PipeFmt::kR8G8B8A8Unorm, abi::PipeTexTarget::k2DMS, kW, kH, 1, 1, kN, tl));
    pp::Surface& t0 = st.color[0];
    t0 = pp::Surface{};
    t0.mem = {kTiled, tl.size};
    t0.width = t0.tex_width = kW, t0.height = t0.tex_height = kH, t0.fmt = abi::PipeFmt::kR8G8B8A8Unorm, t0.levels = 1;
    t0.samples = kN, t0.target = abi::PipeTexTarget::k2DMS;
    auto texel = [](uint32_t x, uint32_t y, uint32_t s, uint32_t c) { return static_cast<uint8_t>(texel8(x, y, c) + 40 * s); };
    for (uint32_t y = 0; y < kH; ++y)
        for (uint32_t x = 0; x < kW; ++x)
            for (uint32_t s = 0; s < kN; ++s)
                for (uint32_t c = 0; c < 4; ++c) fx.mock.vram[kTiled + layout::offset(tl, 0, 0, x, y) + 4 * s + c] = texel(x, y, s, c);
    enc::Pass pass;
    const char* why = nullptr;
    check("ms pass begin", enc::pass_begin(st, pass, &why));
    st.ms.mask = 0x5, st.ms.alpha_to_coverage = true;
    pp::Draw d;
    d.count = 3;
    check("ms draw with sample mask and alpha to coverage", enc::draw(fx.g, pass, st, d, &why));
    st.ms.min_shading = 1.0f;
    check("sample shading declined", !enc::supported(fx.g, st, d, &why));
    enc::PassWords w;
    check("ms pass end", enc::pass_end(fx.g, pass, w, &why));
    check_eq("render command samples", w.samples, kN);
    check_eq("sample bytes", w.sample_bytes, pass.tib.sample_bytes);
    check_eq("standard 4x positions (agx_state.c:3258)", w.sample_ctl, 0xeaa26e26u);
    const Usc bu = decode_usc(fx.mock, kUscBase + w.bg_usc);
    check("ms load usc", bu.ok && bu.textures.size() == 1);
    if (bu.textures.empty()) return;
    const uint8_t* desc = fx.mock.at(bu.textures[0].buffer, 24);
    int calls = 0, bad = 0;
    auto model = [&](const agxsim::TexCall& c, uint32_t out[4]) {
        ++calls;
        if (!desc || c.dim != 4 || !c.load || c.texture || c.sample >= kN || c.coord[0] >= kW || c.coord[1] >= kH ||
            (bits(desc, 66, 36) << 4) != kVramVa + kTiled)
            return void(++bad);
        for (uint32_t k = 0; k < 4; ++k) out[k] = u(float(texel(c.coord[0], c.coord[1], c.sample, k)) / 255.0f);
    };
    agxsim::Machine sim;
    sim.lanes = 16, sim.samples = kN;
    sim.garbage(9);
    for (uint32_t l = 0; l < 16; ++l) sim.sr_pos[0][l] = l % kW, sim.sr_pos[1][l] = l / kW;
    sim.tex = model;
    const bool ran = sim.run(code_at(fx.mock, kUscBase + bu.code));
    check("ms load program runs", ran);
    if (!ran) std::printf("  sim: %s\n", sim.err.c_str());
    check("one texture load per sample", calls == 16 * int(kN) && !bad);
    for (uint32_t l = 0; l < 16; ++l)
        for (uint32_t s = 0; s < kN; ++s)
            for (uint32_t c = 0; c < 4; ++c) {
                auto it = sim.tile_of(l, s).find(pass.tib.offset[0] + c);
                check_eq("sample restored", it != sim.tile_of(l, s).end() ? it->second : ~0u, texel(l % kW, l / kW, s, c));
            }
    // Multisampled depth: a k2DMS texture in the depth/stencil layout, sampled as such
    pp::Texture zt;
    zt.fmt = abi::PipeFmt::kZ24UnormS8Uint, zt.target = abi::PipeTexTarget::k2DMS, zt.width = kW, zt.height = kH, zt.samples = kN;
    zt.driver_layout = true;
    enc::ZsLayout z1, zn;
    check("ms depth layout", enc::zs_tex_layout(zt, zn) && enc::zs_layout(zt.fmt, kW, kH, z1) && zn.z.size == z1.z.size * kN &&
                                 zn.s.d.samples == kN);
}

// Depth/stencil load, store and clear values of the render command (agx_pipe.c:1244-1356)
void t_zls() {
    Fixture fx;
    pp::State& st = *fx.st;
    constexpr uint32_t kZs = 0x80000;
    enc::ZsLayout zl;
    check("Z24S8 layout", enc::zs_layout(abi::PipeFmt::kZ24UnormS8Uint, kW, kH, zl) && zl.depth && zl.stencil && !zl.z16);
    check_eq("stencil plane page aligned", zl.s_offset % layout::kPage, 0);
    check("planes apart", zl.s_offset >= zl.z.size && zl.size >= zl.s_offset + kW * kH);
    st.zs.mem = {kZs, zl.size};
    st.zs.width = kW, st.zs.height = kH, st.zs.fmt = abi::PipeFmt::kZ24UnormS8Uint;
    enc::Pass pass;
    const char* why = nullptr;
    pp::Draw d;
    d.count = 3;
    check("linear depth target declined", !enc::pass_begin(st, pass, &why) && !enc::supported(fx.g, st, d, &why));
    st.zs.driver_zs = true;
    check("depth pass begin", enc::pass_begin(st, pass, &why));
    check("depth draw", enc::draw(fx.g, pass, st, d, &why));
    enc::PassWords w;
    check("depth pass end", enc::pass_end(fx.g, pass, w, &why));
    // ZLS control (cmdbuf.xml:1110): S load 14, Z load 15, S store 18, Z store 19, Z format 25 (32F 0)
    check_eq("load and store depth and stencil", w.zls.control, 1u << 14 | 1u << 15 | 1u << 18 | 1u << 19);
    check_eq("depth base", w.zls.z_base, kVramVa + kZs);
    check_eq("stencil base", w.zls.s_base, kVramVa + kZs + zl.s_offset);
    check_eq("depth stride", w.zls.z_stride, 1);
    check_eq("zls pixels", w.zls.pixels, (kW - 1) | (kH - 1) << 15);
    check_eq("no clear depth", w.zls.bg_depth, u(1.0f));
    check("no clear: empty tiles skipped", !w.process_empty_tiles);

    enc::Pass p2;
    check("cleared depth pass", enc::pass_begin(st, p2, &why));
    pp::Clear c;
    c.mask = abi::kPipeClearDepth | abi::kPipeClearStencil, c.depth = 0.25f, c.stencil = 7;
    check("depth clear recorded", enc::pass_clear(p2, st, c));
    enc::PassWords w2;
    check("cleared pass end", enc::pass_end(fx.g, p2, w2, &why));
    check_eq("store only", w2.zls.control, 1u << 18 | 1u << 19);
    check_eq("clear depth", w2.zls.bg_depth, u(0.25f));
    check_eq("clear stencil", w2.zls.bg_vals, 0x307);
    check("depth clear stored: empty tiles processed", w2.process_empty_tiles);

    st.zs.fmt = abi::PipeFmt::kZ16Unorm;
    enc::Pass p3;
    check("Z16 pass", enc::pass_begin(st, p3, &why) && enc::pass_clear(p3, st, c));
    enc::PassWords w3;
    check("Z16 pass end", enc::pass_end(fx.g, p3, w3, &why));
    check_eq("Z16 store, format 16", w3.zls.control, 1u << 19 | 2u << 25);
    check_eq("Z16 clear as unorm", w3.zls.bg_depth, 16384);
    check("Z16 depth is an integer", w3.zls.depth_int && !w3.zls.s_base);

    // A stencil target of its own: the Z16 plane with the S8 plane of another BO, a pass of it alone
    constexpr uint32_t kSt = 0xc0000;
    enc::ZsLayout sl;
    check("S8 layout", enc::zs_layout(abi::PipeFmt::kS8Uint, kW, kH, sl) && sl.stencil && !sl.depth);
    st.stencil = st.zs;
    st.stencil.mem = {kSt, sl.size}, st.stencil.fmt = abi::PipeFmt::kS8Uint;
    enc::Pass p4;
    check("separate stencil pass", enc::pass_begin(st, p4, &why) && enc::draw(fx.g, p4, st, d, &why));
    check("separate stencil pass matches", enc::pass_matches(p4, st));
    enc::PassWords w4;
    check("separate stencil pass end", enc::pass_end(fx.g, p4, w4, &why));
    check_eq("Z16 and separate stencil loaded and stored", w4.zls.control, 1u << 14 | 1u << 15 | 1u << 18 | 1u << 19 | 2u << 25);
    check_eq("depth of the depth target", w4.zls.z_base, kVramVa + kZs);
    check_eq("stencil of the stencil target", w4.zls.s_base, kVramVa + kSt + sl.s_offset);
    pp::State other = st;
    other.stencil.mem.vram = kSt + 0x10000;
    check("other stencil target: another pass", !enc::pass_matches(p4, other));
    pp::Surface zs = st.zs;
    st.zs = pp::Surface{};
    enc::Pass p5;
    check("stencil target alone", enc::pass_begin(st, p5, &why) && enc::draw(fx.g, p5, st, d, &why));
    enc::PassWords w5;
    check("stencil alone pass end", enc::pass_end(fx.g, p5, w5, &why));
    check_eq("stencil alone: S load and store", w5.zls.control, 1u << 14 | 1u << 18);
    check_eq("stencil alone: no depth", w5.zls.z_base, 0);
    check_eq("stencil alone base", w5.zls.s_base, kVramVa + kSt + sl.s_offset);
    st.stencil.fmt = abi::PipeFmt::kZ16Unorm;
    check("stencil target without a stencil plane declined", !enc::pass_begin(st, p5, &why));
    st.zs = zs, st.stencil = pp::Surface{};
}

// CPU access to the depth/stencil planes: packed rows in, the same rows out, values in the planes
void t_zs_copy() {
    enc::ZsLayout l;
    constexpr uint32_t kZw = 256, kZh = 64;
    check("Z24S8 256x64", enc::zs_layout(abi::PipeFmt::kZ24UnormS8Uint, kZw, kZh, l));
    std::vector<uint8_t> image(l.size), rows(kZw * kZh * 4), back(rows.size());
    bool same = true;
    // all depth values in steps of 0x41, with the extremes
    for (uint32_t base = 0; base <= 0xffffffu; base += kZw * kZh * 0x41u) {
        for (uint32_t i = 0; i < kZw * kZh; ++i) {
            uint32_t z = base + i * 0x41u;
            if (z > 0xffffffu) z = 0xffffffu;
            if (i == 0) z = 0;
            const uint32_t v = z | (i * 13u & 0xffu) << 24;
            std::memcpy(&rows[4 * i], &v, 4);
        }
        enc::zs_copy(l, abi::PipeFmt::kZ24UnormS8Uint, image.data(), 0, 0, 0, 0, kZw, kZh, rows.data(), nullptr);
        enc::zs_copy(l, abi::PipeFmt::kZ24UnormS8Uint, image.data(), 0, 0, 0, 0, kZw, kZh, nullptr, back.data());
        same &= rows == back;
    }
    check("Z24S8 values survive the Z32F plane", same);
    uint32_t v = 0x00abcdefu | 0x5au << 24;
    enc::zs_copy(l, abi::PipeFmt::kZ24UnormS8Uint, image.data(), 0, 0, 3, 2, 1, 1, reinterpret_cast<const uint8_t*>(&v), nullptr);
    float zf;
    std::memcpy(&zf, image.data() + layout::offset(l.z, 0, 0, 3, 2), 4);
    check_f("depth plane float", zf, float(0xabcdef) / 16777215.0f);
    check_eq("stencil plane byte", image[l.s_offset + layout::offset(l.s, 0, 0, 3, 2)], 0x5a);
    check("outside refused", !enc::zs_copy(l, abi::PipeFmt::kZ24UnormS8Uint, image.data(), 0, 0, kZw - 1, 0, 2, 1, rows.data(), nullptr));
    enc::ZsLayout f;
    check("Z32F_S8X24", enc::zs_layout(abi::PipeFmt::kZ32FloatS8X24Uint, 8, 8, f));
    std::vector<uint8_t> im2(f.size), in(8 * 8 * 8), out(in.size());
    for (size_t i = 0; i < in.size(); ++i) in[i] = (i % 8) >= 5 ? 0 : static_cast<uint8_t>(i * 7 + 3);
    enc::zs_copy(f, abi::PipeFmt::kZ32FloatS8X24Uint, im2.data(), 0, 0, 0, 0, 8, 8, in.data(), nullptr);
    enc::zs_copy(f, abi::PipeFmt::kZ32FloatS8X24Uint, im2.data(), 0, 0, 0, 0, 8, 8, nullptr, out.data());
    check("Z32F_S8X24 round trip", in == out);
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
    check("blended draw", enc::draw(fx.g, pass, st, d, &why));
    check_eq("blending fragment variant", fx.mock.code_allocs, 5);
    st.blend[0].src_rgb = abi::PipeBlendFactor::kSrcAlpha;
    check("blend function draw", enc::draw(fx.g, pass, st, d, &why));
    check_eq("blend function variant", fx.mock.code_allocs, 6);
    st.blend[0].enable = false;
    check("unblended draw", enc::draw(fx.g, pass, st, d, &why));
    check_eq("unused blend factors: variant reused", fx.mock.code_allocs, 6);
    d.prim = abi::PipePrim::kPatches;
    check("patches declined", !enc::supported(fx.g, st, d, &why));
    d.prim = abi::PipePrim::kPoints;
    check("points without point size: the fixed size", enc::draw(fx.g, pass, st, d, &why));
    check_eq("points vertex variant", fx.mock.code_allocs, 7);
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
    check_eq("background counts unknown 0xffff", w.bg_counts >> 16, 0xffff);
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

// Layer views of storage that holds one layer per descriptor: linear 2D arrays start at the view's layer, the
// single-layer depth/stencil layouts decline any other layer
void t_layer_views() {
    constexpr uint64_t kTex = 0x40000;
    const auto descs = [](Fixture& fx, pp::State& st, const char* name, uint32_t count) -> const uint8_t* {
        pp::Draw d;
        d.count = 3;
        enc::Pass pass;
        const char* why = nullptr;
        const bool drew = enc::pass_begin(st, pass, &why) && enc::draw(fx.g, pass, st, d, &why);
        check((std::string(name) + " draw").c_str(), drew);
        if (!drew) return std::printf("  why: %s\n", why ? why : "?"), nullptr;
        enc::PassWords w;
        const uint8_t* stream = enc::pass_end(fx.g, pass, w, &why) ? fx.mock.at(w.vdm, 8) : nullptr;
        Vdm v;
        if (stream) decode_draw(stream, v);
        const uint8_t* pw = stream ? fx.mock.at(v.ppp, v.ppp_words * 4) : nullptr;
        if (!pw) return check((std::string(name) + " pass words").c_str(), false), nullptr;
        const Usc fu = decode_usc(fx.mock, kUscBase + (uint64_t{decode_ppp(pw).fs[1]} >> 6 << 6));
        if (fu.textures.size() != 1 || fu.textures[0].count != count) return check((std::string(name) + " table").c_str(), false), nullptr;
        return fx.mock.at(fu.textures[0].buffer, count * 24);
    };
    {
        Fixture fx;
        pp::State& st = *fx.st;
        sh::Module m = tex_fs(1);
        enc::Shader* fs = enc::shader_create(m);
        st.fs = reinterpret_cast<pp::Shader*>(fs), st.fs_ir = &m;
        pp::TexBinding& tb = st.tex[pp::kStageFs][1];
        tb.tex.fmt = abi::PipeFmt::kR8G8B8A8Unorm, tb.tex.width = 16, tb.tex.height = 8, tb.tex.depth = 3, tb.tex.levels = 1;
        tb.tex.mem = {kTex, pp::linear_size(tb.tex.fmt, abi::PipeTexTarget::k2DArray, 16, 8, 3, 1)};
        tb.tex.first_layer = 2, tb.tex.layers = 1;
        if (const uint8_t* td = descs(fx, st, "linear layer view", 2)) {
            check_eq("linear layer view layout", bits(td + 24, 4, 2), 0);
            check_eq("linear layer view address", bits(td + 24, 66, 36) << 4, kVramVa + kTex + pp::linear_offset(tb.tex, 0, 2));
        }
        st.fs = reinterpret_cast<pp::Shader*>(fx.fs), st.fs_ir = &fx.fsm;
        enc::shader_destroy(fx.g, fs);
    }
    {
        Fixture fx;
        pp::State& st = *fx.st;
        sh::Module m;
        m.stage = sh::Stage::kFragment;
        const uint32_t fc = m.input(sh::Sem::kFragCoord, 0);
        const uint32_t o = m.output(sh::Sem::kColor, 0);
        const uint32_t a = m.temp(), v = m.temp();
        m.image(1, sh::TexTarget::k2D, sh::TexRet::kUint, true);
        m.emit(Op::kF2I, D(a), I(fc));
        sh::Inst& ld = m.emit(Op::kLdImg, D(v), R(a));
        ld.unit = 1, ld.target = sh::TexTarget::k2D;
        m.emit(Op::kMov, O(o), R(v));
        enc::Shader* fs = enc::shader_create(m);
        st.fs = reinterpret_cast<pp::Shader*>(fs), st.fs_ir = &m;
        pp::Image& im = st.gfx_img[pp::kStageFs][1];
        im.tex.fmt = abi::PipeFmt::kR32Uint, im.tex.width = 16, im.tex.height = 8, im.tex.depth = 3, im.tex.levels = 1;
        im.tex.mem = {kTex, pp::linear_size(im.tex.fmt, abi::PipeTexTarget::k2DArray, 16, 8, 3, 1)};
        im.tex.first_layer = 1, im.tex.layers = 1;
        if (const uint8_t* td = descs(fx, st, "linear image layer", 4)) {
            const uint64_t at = kVramVa + kTex + pp::linear_offset(im.tex, 0, 1);
            check_eq("linear image layer texture", bits(td + 48, 66, 36) << 4, at);
            check_eq("linear image layer PBE", bits(td + 72, 64, 36) << 4, at);
        }
        st.fs = reinterpret_cast<pp::Shader*>(fx.fs), st.fs_ir = &fx.fsm;
        enc::shader_destroy(fx.g, fs);
    }
    {
        Fixture fx;
        pp::State& st = *fx.st;
        sh::Module m = tex_fs(1);
        enc::Shader* fs = enc::shader_create(m);
        st.fs = reinterpret_cast<pp::Shader*>(fs), st.fs_ir = &m;
        enc::ZsLayout zl;
        check("zs layer layout", enc::zs_layout(abi::PipeFmt::kZ32Float, 40, 24, zl));
        pp::TexBinding& tb = st.tex[pp::kStageFs][1];
        tb.tex.fmt = abi::PipeFmt::kZ32Float, tb.tex.mem = {kTex, zl.size}, tb.tex.width = 40, tb.tex.height = 24;
        tb.tex.depth = 2, tb.tex.driver_zs = true, tb.tex.first_layer = 1, tb.tex.layers = 1;
        pp::Draw d;
        d.count = 3;
        enc::Pass pass;
        const char* why = nullptr;
        const bool drew = enc::pass_begin(st, pass, &why) && enc::draw(fx.g, pass, st, d, &why);
        check("zs layer view declined", !drew && why && !std::strcmp(why, "depth/stencil texture layers"));
        st.fs = reinterpret_cast<pp::Shader*>(fx.fs), st.fs_ir = &fx.fsm;
        enc::shader_destroy(fx.g, fs);
    }
}

// GPU-tiled 3D, cube and array textures: descriptor dimension, depth or layer count (cubes in sets of 6), the view's
// first layer at its layer stride; cube_faces as seamful cube maps; depth clamp in the cull word
void t_targets() {
    constexpr uint64_t kTex = 0x40000;
    using T = abi::PipeTexTarget;
    struct Case {
        const char* name;
        T target;
        sh::TexTarget st;
        uint32_t depth, first, layers, dim, field;
        bool faces;
    };
    const Case cs[] = {
        {"3D", T::k3D, sh::TexTarget::k3D, 5, 0, 0, 5, 5, false},
        {"cube", T::kCube, sh::TexTarget::kCube, 6, 0, 6, 6, 1, true},
        {"cube array view", T::kCubeArray, sh::TexTarget::kCubeArray, 18, 6, 12, 7, 2, false},
        {"2D array view", T::k2DArray, sh::TexTarget::k2DArray, 7, 3, 4, 3, 4, false},
        {"1D array", T::k1DArray, sh::TexTarget::k1DArray, 3, 0, 3, 1, 3, false},
    };
    for (const Case& c : cs) {
        Fixture fx;
        pp::State& st = *fx.st;
        sh::Module m;
        m.stage = sh::Stage::kFragment;
        const uint32_t t = m.input(sh::Sem::kTexCoord, 0, sh::Interp::kNoPerspective);
        const uint32_t o = m.output(sh::Sem::kColor, 0);
        m.sampler(1, c.st);
        sh::Inst& tx = m.emit(Op::kTex, O(o), I(t));
        tx.unit = 1, tx.target = c.st;
        enc::Shader* fs = enc::shader_create(m);
        st.fs = reinterpret_cast<pp::Shader*>(fs), st.fs_ir = &m;
        pp::TexBinding& tb = st.tex[pp::kStageFs][1];
        const uint32_t h = c.target == T::k1DArray ? 1 : 16;
        tb.tex.fmt = abi::PipeFmt::kR8G8B8A8Unorm, tb.tex.target = c.target, tb.tex.width = 16, tb.tex.height = h;
        tb.tex.depth = c.depth, tb.tex.levels = 3, tb.tex.driver_layout = true;
        tb.tex.first_layer = c.first, tb.tex.layers = c.layers;
        layout::Layout l;
        check((std::string("layout ") + c.name).c_str(), enc::tex_layout(tb.tex, l));
        tb.tex.mem = {kTex, l.size};
        tb.samp.cube_faces = c.faces;
        st.rs.flags |= c.faces ? abi::kPipeRsDepthClamp : 0u;
        pp::Draw d;
        d.count = 3;
        enc::Pass pass;
        const char* why = nullptr;
        const bool drew = enc::pass_begin(st, pass, &why) && enc::draw(fx.g, pass, st, d, &why);
        check((std::string(c.name) + " draw").c_str(), drew);
        if (!drew) std::printf("  why: %s\n", why ? why : "?");
        enc::PassWords w;
        const uint8_t* stream = drew && enc::pass_end(fx.g, pass, w, &why) ? fx.mock.at(w.vdm, 8) : nullptr;
        Vdm v;
        if (stream) decode_draw(stream, v);
        const uint8_t* pw = stream ? fx.mock.at(v.ppp, v.ppp_words * 4) : nullptr;
        const Usc fu = pw ? decode_usc(fx.mock, kUscBase + (uint64_t{decode_ppp(pw).fs[1]} >> 6 << 6)) : Usc{};
        const uint8_t* td = fu.textures.size() == 1 ? fx.mock.at(fu.textures[0].buffer, 2 * 24) : nullptr;
        const uint8_t* sd = fu.samplers.size() == 1 ? fx.mock.at(fu.samplers[0].buffer, 2 * 8) : nullptr; // compact
        if (!td || !sd) {
            check((std::string(c.name) + " tables").c_str(), false);
        } else {
            const std::string n = c.name;
            check_eq((n + " dimension").c_str(), bits(td + 24, 0, 4), c.dim);
            check_eq((n + " gpu layout").c_str(), bits(td + 24, 4, 2), 2);
            check_eq((n + " depth or layers").c_str(), bits(td + 24, 110, 14) + 1, c.field);
            check_eq((n + " levels").c_str(), bits(td + 24, 60, 4), 2);
            check_eq((n + " address").c_str(), bits(td + 24, 66, 36) << 4,
                     kVramVa + kTex + uint64_t{c.first} * l.layer_stride);
            check_eq((n + " seamful cube").c_str(), bits(sd + 8, 57, 1), c.faces);
            check_eq((n + " depth clamp").c_str(), decode_ppp(pw).cull >> 11 & 1, c.faces);
            check_eq((n + " depth clip").c_str(), decode_ppp(pw).cull >> 10 & 1, !c.faces);
        }
        st.fs = reinterpret_cast<pp::Shader*>(fx.fs), st.fs_ir = &fx.fsm;
        enc::shader_destroy(fx.g, fs);
    }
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

// Occlusion and fence queries through the pipe hooks over a fake backend; the "hardware" adds a known count per slot
struct FakeBackend {
    struct Sub {
        enc::PassWords w;
        bool done = false;
        uint64_t ts = 0; // stamps: render four, compute two (enc ts_base)
        bool compute = false;
    };
    std::vector<Sub> subs;
    std::map<uint64_t, std::vector<uint8_t>> chunks; // gpu-srv offset -> memory
    uint64_t next_off = 0x10000000, lost = 0;
    int takes = 0, gives = 0;
    bool stamps = true; // the firmware writes them
    std::map<uint64_t, std::vector<uint8_t>> fw; // firmware memory: va -> memory
    uint64_t next_fw = 0xf000000000ull;
    int fw_takes = 0, fw_gives = 0;
    uint8_t* fw_at(uint64_t va) {
        auto it = fw.upper_bound(va);
        if (it == fw.begin()) return nullptr;
        --it;
        return va + 8 <= it->first + it->second.size() ? it->second.data() + (va - it->first) : nullptr;
    }
    static uint64_t stamp(size_t sub, uint32_t k) { return 1000000 * (sub + 1) + 1000 * k + 5; }
    static uint64_t count(size_t sub, uint32_t slot) { return 1000 * (sub + 1) + 3 * slot + 1; }
    uint8_t* at(uint64_t va) {
        const uint64_t off = va - kVramVa;
        auto it = chunks.upper_bound(off);
        if (it == chunks.begin()) return nullptr;
        --it;
        return off + 8 <= it->first + it->second.size() ? it->second.data() + (off - it->first) : nullptr;
    }
    // Runs submission i: adds to the slots, which the driver must have zeroed
    void run(size_t i) {
        Sub& s = subs[i];
        if (s.done) return;
        s.done = true;
        for (uint32_t k = 0; k < s.w.oq_slots; ++k) {
            uint8_t* p = at(s.w.oq_base + 8 * k);
            if (!p) return check("slot memory", false);
            uint64_t v;
            std::memcpy(&v, p, 8);
            v += count(i, k);
            std::memcpy(p, &v, 8);
        }
        for (uint32_t k = 0; stamps && s.ts && k < (s.compute ? 2u : 4u); ++k) {
            uint8_t* p = fw_at(s.ts + 8 * k);
            if (!p) return check("stamp memory", false);
            const uint64_t v = stamp(i, k);
            std::memcpy(p, &v, 8);
        }
    }
};
FakeBackend* g_be = nullptr;

// Block-compressed formats: descriptors against formats.c:204-275 and cmdbuf.xml (Channels 0x58-0x5c, 0x74-0x7b),
// sampling swizzles of their Gallium descriptions, the caps, and pipe_tex_write/read in blocks at their place
void t_compressed() {
    using desc::TexType;
    using C = desc::Channel;
    struct Case {
        abi::PipeFmt fmt;
        uint32_t channels, bytes;
        TexType type;
        bool srgb;
        C swz[4];
    };
    const C kRgba[4] = {C::kR, C::kG, C::kB, C::kA}, kRgb1[4] = {C::kR, C::kG, C::kB, C::k1};
    const C kR001[4] = {C::kR, C::k0, C::k0, C::k1}, kRg01[4] = {C::kR, C::kG, C::k0, C::k1};
    auto mk = [](abi::PipeFmt f, uint32_t ch, uint32_t by, TexType t, bool srgb, const C* sw) {
        Case c{f, ch, by, t, srgb, {}};
        for (uint32_t i = 0; i < 4; ++i) c.swz[i] = sw[i];
        return c;
    };
    using F = abi::PipeFmt;
    const TexType U = TexType::kUnorm, S = TexType::kSnorm, Fl = TexType::kFloat;
    const Case cs[] = {
        mk(F::kBc1Unorm, 0x74, 8, U, false, kRgba), mk(F::kBc1Srgb, 0x74, 8, U, true, kRgba),
        mk(F::kBc2Unorm, 0x75, 16, U, false, kRgba), mk(F::kBc2Srgb, 0x75, 16, U, true, kRgba),
        mk(F::kBc3Unorm, 0x76, 16, U, false, kRgba), mk(F::kBc3Srgb, 0x76, 16, U, true, kRgba),
        mk(F::kBc4Unorm, 0x77, 8, U, false, kR001), mk(F::kBc4Snorm, 0x77, 8, S, false, kR001),
        mk(F::kBc5Unorm, 0x78, 16, U, false, kRg01), mk(F::kBc5Snorm, 0x78, 16, S, false, kRg01),
        mk(F::kBc6hSfloat, 0x79, 16, Fl, false, kRgb1), mk(F::kBc6hUfloat, 0x7a, 16, Fl, false, kRgb1),
        mk(F::kBc7Unorm, 0x7b, 16, U, false, kRgba), mk(F::kBc7Srgb, 0x7b, 16, U, true, kRgba),
        mk(F::kEtc2Rgb8Unorm, 0x58, 8, U, false, kRgb1), mk(F::kEtc2Rgb8Srgb, 0x58, 8, U, true, kRgb1),
        mk(F::kEtc2Rgb8A1Unorm, 0x5a, 8, U, false, kRgba), mk(F::kEtc2Rgb8A1Srgb, 0x5a, 8, U, true, kRgba),
        mk(F::kEtc2Rgba8Unorm, 0x59, 16, U, false, kRgba), mk(F::kEtc2Rgba8Srgb, 0x59, 16, U, true, kRgba),
        mk(F::kEacR11Unorm, 0x5b, 8, U, false, kR001), mk(F::kEacR11Snorm, 0x5b, 8, S, false, kR001),
        mk(F::kEacRg11Unorm, 0x5c, 16, U, false, kRg01), mk(F::kEacRg11Snorm, 0x5c, 16, S, false, kRg01),
    };
    Fixture fx;
    Backend b;
    b.gpu = fx.g;
    b.submit = [](void*, const enc::Pass&, const enc::PassWords&, uint64_t& seq) { return seq = 1, true; };
    b.passed = [](void*, uint64_t) { return true; };
    b.wait = [](void*, uint64_t) {};
    b.cpu = [](void*, uint64_t vram) { return g_fx_vram + vram; };
    g_fx_vram = fx.mock.vram.data();
    fb::FbDev dev{};
    check("compressed: hooks attach", attach_pipe(dev, b));
    abi::PipeCaps caps{};
    dev.pipe_caps(&dev, caps);
    check_eq("BC1-3 claimed", caps.features & abi::kPipeFeatTexCompressed, abi::kPipeFeatTexCompressed);
    check_eq("BPTC claimed", caps.features2 & abi::kPipeFeat2TexBptc, abi::kPipeFeat2TexBptc);
    check_eq("ETC2 and EAC claimed", caps.features2 & abi::kPipeFeat2TexEtc2, abi::kPipeFeat2TexEtc2);
    std::mt19937 rng(77);
    for (const Case& c : cs) {
        const std::string n = "compressed fmt " + std::to_string(static_cast<uint32_t>(c.fmt));
        check_eq((n + " caps").c_str(), dev.pipe_fmt_caps(&dev, c.fmt) & (abi::kFmtCapRender | abi::kFmtCapFilter), abi::kFmtCapFilter);
        // 21x13: partial blocks at the right and bottom edges; level 1 is 10x6
        pp::State& st = *fx.st;
        sh::Module m = tex_fs(0);
        enc::Shader* fs = enc::shader_create(m);
        st.fs = reinterpret_cast<pp::Shader*>(fs), st.fs_ir = &m;
        pp::TexBinding& tb = st.tex[pp::kStageFs][0];
        tb = pp::TexBinding{};
        tb.tex.fmt = c.fmt, tb.tex.width = 21, tb.tex.height = 13, tb.tex.levels = 2, tb.tex.driver_layout = true;
        layout::Layout l;
        check((n + " layout").c_str(), enc::tex_layout(tb.tex, l) && l.levels >= 2);
        tb.tex.mem = {0x20000, l.size};
        tb.samp.min = tb.samp.mag = abi::PipeFilter::kLinear;
        pp::Draw d;
        d.count = 3;
        enc::Pass pass;
        const char* why = nullptr;
        const bool drew = enc::pass_begin(st, pass, &why) && enc::draw(fx.g, pass, st, d, &why);
        check((n + " draw").c_str(), drew);
        enc::PassWords w;
        const uint8_t* stream = drew && enc::pass_end(fx.g, pass, w, &why) ? fx.mock.at(w.vdm, 8) : nullptr;
        Vdm vd;
        if (stream) decode_draw(stream, vd);
        const uint8_t* pw = stream ? fx.mock.at(vd.ppp, vd.ppp_words * 4) : nullptr;
        const Usc fu = pw ? decode_usc(fx.mock, kUscBase + (uint64_t{decode_ppp(pw).fs[1]} >> 6 << 6)) : Usc{};
        const uint8_t* td = fu.textures.size() == 1 ? fx.mock.at(fu.textures[0].buffer, 24) : nullptr;
        check((n + " descriptor").c_str(), td != nullptr);
        if (td) {
            check_eq((n + " channels").c_str(), bits(td, 6, 7), c.channels);
            check_eq((n + " type").c_str(), bits(td, 13, 3), static_cast<uint32_t>(c.type));
            for (uint32_t k = 0; k < 4; ++k) check_eq((n + " swizzle").c_str(), bits(td, 16 + 3 * k, 3), static_cast<uint32_t>(c.swz[k]));
            check_eq((n + " width in texels").c_str(), bits(td, 28, 14) + 1, 21);
            check_eq((n + " height in texels").c_str(), bits(td, 42, 14) + 1, 13);
            check_eq((n + " sRGB").c_str(), bits(td, 108, 1), c.srgb);
            check_eq((n + " gpu layout").c_str(), bits(td, 4, 2), 2);
            check_eq((n + " address").c_str(), bits(td, 66, 36) << 4, kVramVa + 0x20000);
        }
        st.fs = reinterpret_cast<pp::Shader*>(fx.fs), st.fs_ir = &fx.fsm;
        enc::shader_destroy(fx.g, fs);
        // Writes of sub-rectangles in texels land as whole blocks where a full level read finds them
        std::memset(fx.mock.vram.data() + 0x20000, 0, l.size);
        for (uint32_t lv = 0; lv < 2; ++lv) {
            const uint32_t bw = lv ? 3 : 6, bh = lv ? 2 : 4; // blocks of 10x6 and 21x13
            std::vector<uint8_t> want(bw * bh * c.bytes, 0);
            const uint32_t rx[2] = {4, lv ? 8u : 20u}, rw[2] = {lv ? 4u : 16u, lv ? 2u : 1u};
            for (uint32_t r = 0; r < 2; ++r) {
                const uint32_t x = rx[r], y = r ? 4 : 0, wd = rw[r], ht = lv ? (r ? 2u : 4u) : (r ? 9u : 4u);
                const uint32_t bx = x / 4, by = y / 4, nbx = (wd + 3) / 4, nby = (ht + 3) / 4;
                std::vector<uint8_t> src(nbx * nby * c.bytes);
                for (uint8_t& v : src) v = static_cast<uint8_t>(rng());
                check((n + " write").c_str(), dev.pipe_tex_write(&dev, tb.tex, lv, 0, x, y, wd, ht, src.data()));
                for (uint32_t j = 0; j < nby; ++j)
                    std::memcpy(&want[((by + j) * bw + bx) * c.bytes], &src[j * nbx * c.bytes], nbx * c.bytes);
            }
            std::vector<uint8_t> got(want.size(), 0xee);
            check((n + " read").c_str(), dev.pipe_tex_read(&dev, tb.tex, lv, 0, 0, 0, lv ? 10 : 21, lv ? 6 : 13, got.data()));
            check((n + " blocks in place").c_str(), got == want);
        }
    }
    g_fx_vram = nullptr;
}

// Stream output: the variant's vertex order against a walk of the draw as sw_pipe_geom.cc put() assembles it
struct RefPrims {
    uint32_t vpp = 0;
    std::vector<std::array<uint32_t, 6>> p;
};
// Adjacency primitives from GL 3.2 2.6.1 and table 2.4 (1-based there): adj every vertex in geometry shader input order,
// else the primitive's lines and triangles as sw_pipe_geom.cc put_adj() captures them
RefPrims ref_adj(abi::PipePrim prim, bool ff, uint32_t n, bool adj) {
    using P = abi::PipePrim;
    RefPrims r;
    const bool lines = prim == P::kLinesAdj || prim == P::kLineStripAdj;
    r.vpp = adj ? (lines ? 4 : 6) : lines ? 2 : 3;
    auto add = [&](std::array<uint32_t, 6> v) {
        if (adj) return r.p.push_back(v);
        if (lines) return r.p.push_back({v[1], v[2]});
        r.p.push_back({v[0], v[2], v[4]});
    };
    if (prim == P::kLinesAdj) for (uint32_t i = 0; 4 * i + 4 <= n; ++i) add({4 * i, 4 * i + 1, 4 * i + 2, 4 * i + 3});
    if (prim == P::kLineStripAdj) for (uint32_t i = 0; i + 4 <= n; ++i) add({i, i + 1, i + 2, i + 3});
    if (prim == P::kTrianglesAdj) for (uint32_t i = 0; 6 * i + 6 <= n; ++i) add({6 * i, 6 * i + 1, 6 * i + 2, 6 * i + 3, 6 * i + 4, 6 * i + 5});
    if (prim == P::kTriangleStripAdj && n >= 6) {
        const uint32_t tris = (n - 4) / 2;
        for (uint32_t i = 0; i < tris; ++i) {
            // 1-based table rows: primitive vertices 1st 2nd 3rd, adjacent 1/2 2/3 3/1
            uint32_t v[6];
            const bool last = i + 1 == tris, odd = i & 1;
            if (tris == 1) v[0] = 1, v[2] = 3, v[4] = 5, v[1] = 2, v[3] = 6, v[5] = 4;
            else if (!i) v[0] = 1, v[2] = 3, v[4] = 5, v[1] = 2, v[3] = 7, v[5] = 4;
            else if (odd) v[0] = 2 * i + 3, v[2] = 2 * i + 1, v[4] = 2 * i + 5, v[1] = 2 * i - 1, v[3] = 2 * i + 4, v[5] = last ? 2 * i + 6 : 2 * i + 7;
            else v[0] = 2 * i + 1, v[2] = 2 * i + 3, v[4] = 2 * i + 5, v[1] = 2 * i - 1, v[3] = last ? 2 * i + 6 : 2 * i + 7, v[5] = 2 * i + 4;
            std::array<uint32_t, 6> z;
            for (uint32_t k = 0; k < 6; ++k) z[k] = v[k] - 1;
            // captured odd triangles lead with their provoking vertex under the first vertex convention
            if (!adj && odd && ff) r.p.push_back({z[2], z[4], z[0]});
            else add(z);
        }
    }
    return r;
}
bool ref_is_adj(abi::PipePrim p) {
    using P = abi::PipePrim;
    return p == P::kLinesAdj || p == P::kLineStripAdj || p == P::kTrianglesAdj || p == P::kTriangleStripAdj;
}
RefPrims ref_prims(abi::PipePrim prim, bool ff, uint32_t n, bool adj = false) {
    using P = abi::PipePrim;
    if (ref_is_adj(prim)) return ref_adj(prim, ff, n, adj);
    RefPrims r;
    r.vpp = prim == P::kPoints ? 1 : prim == P::kLines || prim == P::kLineStrip || prim == P::kLineLoop ? 2 : 3;
    auto add = [&](uint32_t a, uint32_t b, uint32_t c) { r.p.push_back({a, b, c}); };
    uint32_t af = 0, aa = 0, ab = 0;
    for (uint32_t an = 0; an < n; ++an) {
        const uint32_t s = an;
        switch (prim) {
        case P::kPoints: add(s, 0, 0); break;
        case P::kLines: if (an & 1) add(ab, s, 0); break;
        case P::kLineStrip: if (an) add(ab, s, 0); break;
        case P::kLineLoop: if (!an) af = s; else add(ab, s, 0); break;
        case P::kTriangles: if (an % 3 == 0) aa = s; else if (an % 3 == 2) add(aa, ab, s); break;
        case P::kTriangleStrip:
            if (an >= 2) {
                if (!((an - 2) & 1)) add(aa, ab, s);
                else if (ff) add(aa, s, ab);
                else add(ab, aa, s);
            }
            aa = ab;
            break;
        case P::kTriangleFan: if (!an) af = s; else if (an >= 2) ff ? add(ab, s, af) : add(af, ab, s); break;
        case P::kQuads:
            if (an % 4 == 0) af = s;
            else if (an % 4 == 1) aa = s;
            else if (an % 4 == 3 && ff) add(af, aa, ab), add(af, ab, s);
            else if (an % 4 == 3) add(af, aa, s), add(aa, ab, s);
            break;
        case P::kQuadStrip:
            if (an >= 3 && (an & 1)) add(af, aa, s), ff ? add(af, s, ab) : add(ab, af, s);
            af = aa, aa = ab;
            break;
        case P::kPolygon: if (!an) af = s; else if (an >= 2) add(af, ab, s); break;
        default: break;
        }
        ab = s;
    }
    if (prim == P::kLineLoop && n >= 2) add(ab, af, 0);
    return r;
}

constexpr abi::PipePrim kSoPrims[] = {abi::PipePrim::kPoints, abi::PipePrim::kLines, abi::PipePrim::kLineLoop,
                                      abi::PipePrim::kLineStrip, abi::PipePrim::kTriangles, abi::PipePrim::kTriangleStrip,
                                      abi::PipePrim::kTriangleFan, abi::PipePrim::kQuads, abi::PipePrim::kQuadStrip,
                                      abi::PipePrim::kPolygon};

constexpr abi::PipePrim kAdjPrims[] = {abi::PipePrim::kLinesAdj, abi::PipePrim::kLineStripAdj, abi::PipePrim::kTrianglesAdj,
                                       abi::PipePrim::kTriangleStripAdj};

void t_so_order() {
    uint32_t bad = 0, cases = 0;
    for (abi::PipePrim prim : kSoPrims)
        for (int ff = 0; ff < 2; ++ff)
            for (uint32_t n = 0; n <= 13; ++n) {
                const RefPrims r = ref_prims(prim, ff, n);
                ++cases;
                bad += so_vpp(prim) != r.vpp || so_prims(prim, n) != r.p.size();
                for (uint32_t p = 0; p < r.p.size(); ++p)
                    for (uint32_t j = 0; j < r.vpp; ++j) bad += so_vertex(prim, ff, n, p, j) != r.p[p][j];
            }
    check_eq("stream output vertex order as put()", bad, 0);
    check("topologies", cases == 280);
    check_eq("no capture of patches", so_vpp(abi::PipePrim::kPatches), 0);
    // adjacency: captured lines and triangles, and every vertex for a geometry shader
    bad = 0, cases = 0;
    for (abi::PipePrim prim : kAdjPrims)
        for (int adj = 0; adj < 2; ++adj)
            for (int ff = 0; ff < 2; ++ff)
                for (uint32_t n = 0; n <= 17; ++n) {
                    const RefPrims r = ref_prims(prim, ff, n, adj);
                    ++cases;
                    bad += so_vpp(prim, adj) != r.vpp || so_prims(prim, n) != r.p.size() || !is_adj(prim);
                    for (uint32_t p = 0; p < r.p.size(); ++p)
                        for (uint32_t j = 0; j < r.vpp; ++j) bad += so_vertex(prim, ff, n, p, j, adj) != r.p[p][j];
                }
    check_eq("adjacency vertex order as GL 3.2 table 2.4", bad, 0);
    check("adjacency topologies", cases == 288);
    check_eq("no adjacency of other topologies", so_vpp(abi::PipePrim::kTriangles, true), 0);
}

// Runs the launches of a CDM stream on the interpreter, threads in workgroups of SIMD groups of 32
bool run_cdm(const Mock& mock, uint64_t cdm, agxsim::Machine& sim, uint32_t* launches = nullptr) {
    uint64_t va = cdm;
    uint32_t nl = 0;
    for (int guard = 0; guard < 256; ++guard) {
        const uint8_t* q = mock.at(va, 4);
        if (!q) return check("CDM stream mapped", false), false;
        const uint32_t type = static_cast<uint32_t>(bits(q, 29, 3));
        if (type == 3) {
            va += 4;
        } else if (type == 1) {
            va = bits(q, 0, 8) << 32 | w32(q + 4);
        } else if (type == 2) {
            if (launches) *launches = nl;
            return true;
        } else if (type == 0) {
            const uint64_t pipeline = bits(q, 38, 26) << 6;
            if (bits(q, 27, 2) == 1) return check("direct launches", false), false;
            uint32_t global[3], local[3];
            for (uint32_t c = 0; c < 3; ++c) global[c] = w32(q + 8 + 4 * c), local[c] = w32(q + 20 + 4 * c);
            va += 32, ++nl;
            const Usc u = decode_usc(mock, kUscBase + pipeline);
            if (!u.ok || !u.has_shader) return check("compute USC words", false), false;
            load_uniforms(mock, u, sim);
            const std::vector<uint8_t> code = code_at(mock, kUscBase + u.code);
            const uint32_t n = local[0] * local[1] * local[2], simds = (n + 31) / 32;
            for (uint32_t gz = 0; gz < global[2] / local[2]; ++gz)
                for (uint32_t gy = 0; gy < global[1] / local[1]; ++gy)
                    for (uint32_t gx = 0; gx < global[0] / local[0]; ++gx)
                        for (uint32_t k = 0; k < simds; ++k) {
                            agxsim::Machine::Group g;
                            g.r.assign(sizeof(sim.r) / sizeof(sim.r[0][0]), 0);
                            g.lanes = std::min(32u, n - 32 * k), g.resume_pc = 0;
                            for (uint32_t ln = 0; ln < g.lanes; ++ln) {
                                const uint32_t i = 32 * k + ln;
                                const uint32_t id[3] = {i % local[0], i / local[0] % local[1], i / (local[0] * local[1])};
                                const uint32_t g3[3] = {gx, gy, gz};
                                for (uint32_t c = 0; c < 3; ++c)
                                    g.srv[c][ln] = g3[c], g.srv[48 + c][ln] = id[c], g.srv[80 + c][ln] = g3[c] * local[c] + id[c];
                                g.srv[51][ln] = i;
                            }
                            sim.swap_group(g);
                            const bool ran = sim.run(code);
                            sim.swap_group(g);
                            if (!ran) return std::printf("  sim: %s\n", sim.err.c_str()), check("launch runs", false), false;
                        }
        } else {
            return check("CDM block type", false), false;
        }
    }
    return check("CDM stream terminated", false), false;
}

// Vertex shader of the capture tests: position = attribute 0, Generic 0 = (vertex id, instance id, attribute 1.xy),
// Generic 1 = attribute 0 * c[0].x
sh::Module so_vs() {
    sh::Module m;
    m.stage = sh::Stage::kVertex;
    const uint32_t a0 = m.input(sh::Sem::kGeneric, 0), a1 = m.input(sh::Sem::kGeneric, 1);
    const uint32_t vid = m.input(sh::Sem::kVertexId, 0, sh::Interp::kSmooth, 0x1);
    const uint32_t iid = m.input(sh::Sem::kInstanceId, 0, sh::Interp::kSmooth, 0x1);
    const uint32_t p = m.output(sh::Sem::kPosition, 0), g0 = m.output(sh::Sem::kGeneric, 0), g1 = m.output(sh::Sem::kGeneric, 1);
    m.cbuf(0, 1);
    m.emit(Op::kMov, O(p), I(a0));
    m.emit(Op::kMov, O(g0, 0x1), I(vid, sh::swz_rep(0)));
    m.emit(Op::kMov, O(g0, 0x2), I(iid, sh::swz_rep(0)));
    m.emit(Op::kMov, O(g0, 0xc), I(a1, sh::swz(0, 0, 0, 1)));
    m.emit(Op::kMul, O(g1), I(a0), sh::csrc(0, 0, sh::swz_rep(0)));
    return m;
}

struct SoCase {
    abi::PipePrim prim;
    bool ff;
    uint32_t first, count, instances;
    uint32_t index_bytes; // 0 non-indexed
    int32_t base_vertex;
    uint32_t done;        // vertices written before
    uint32_t room0;       // buffer 0 capacity in vertices
    uint32_t base_instance = 0;
    uint64_t restart = 0; // positions after first holding the restart index (primitive restart on)
    bool adj = false;     // every vertex of adjacency primitives (geometry shader input)
};

constexpr uint64_t kSoVb0 = 0x20000, kSoVb1 = 0x24000, kSoIb = 0x28000, kSoBuf0 = 0x30000, kSoBuf1 = 0x40000;
constexpr uint32_t kSoStride0 = 28, kSoStride1 = 12, kSoVerts = 64;
uint32_t so_a0(uint32_t v, uint32_t c) { return std::bit_cast<uint32_t>(float(v) * 0.5f + float(c) * 0.125f + 1.0f); }
uint32_t so_a1(uint32_t i, uint32_t c) { return std::bit_cast<uint32_t>(float(i) * 4.0f + float(c) + 0.25f); }
uint32_t so_index(uint32_t k) { return (k * 7 + 3) % 29; }

const pp::StreamDecl kSoDecls[] = {
    {sh::Sem::kPosition, 0, 0, 4, 0, 0, 0}, {sh::Sem::kGeneric, 0, 1, 2, 0, 16, 0}, {sh::Sem::kGeneric, 0, 0, 1, 1, 4, 0},
    {sh::Sem::kGeneric, 1, 2, 1, 1, 0, 0},  {sh::Sem::kGeneric, 5, 0, 1, 1, 8, 0},
};

// Sets up a capture of c on st: buffers and vertex data in mock memory
void so_setup(Fixture& fx, pp::State& st, const SoCase& c) {
    st.nattrib = 2;
    st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0};
    st.attrib[1] = {1, 1, abi::PipeFmt::kR32G32B32A32Float, 0};
    st.vb[0].mem = {kSoVb0, 64 * 16}, st.vb[0].stride = 16, st.vb[0].divisor = 0;
    st.vb[1].mem = {kSoVb1, 8 * 16}, st.vb[1].stride = 16, st.vb[1].divisor = 1;
    for (uint32_t v = 0; v < 64; ++v)
        for (uint32_t k = 0; k < 4; ++k) {
            const uint32_t a = so_a0(v, k), b = so_a1(v, k);
            std::memcpy(fx.mock.vram.data() + kSoVb0 + 16 * v + 4 * k, &a, 4);
            if (v < 8) std::memcpy(fx.mock.vram.data() + kSoVb1 + 16 * v + 4 * k, &b, 4);
        }
    for (uint32_t k = 0; k < 64; ++k) {
        const bool r = k >= c.first && k - c.first < 64 && (c.restart >> (k - c.first) & 1);
        const uint32_t x = r ? 0xffffffffu : so_index(k);
        uint8_t* q = fx.mock.vram.data() + kSoIb + k * (c.index_bytes ? c.index_bytes : 1);
        if (c.index_bytes) std::memcpy(q, &x, c.index_bytes); // little endian
    }
    std::memset(fx.mock.vram.data() + kSoBuf0, 0xee, kSoVerts * kSoStride0);
    std::memset(fx.mock.vram.data() + kSoBuf1, 0xdd, kSoVerts * kSoStride1);
    st.ib.mem = {kSoIb, 64 * 4}, st.ib.index_bytes = c.index_bytes, st.ib.restart = c.restart != 0;
    st.ib.restart_index = c.index_bytes == 1 ? 0xffu : c.index_bytes == 2 ? 0xffffu : 0xffffffffu; // the index type's largest
    st.so.nbuf = 2, st.so.ndecl = sizeof(kSoDecls) / sizeof(kSoDecls[0]), st.so.decl = kSoDecls;
    st.so.buf[0].mem = {kSoBuf0, uint64_t{c.room0} * kSoStride0 + kSoStride0 - 4}, st.so.buf[0].stride = kSoStride0;
    st.so.buf[1].mem = {kSoBuf1, kSoVerts * kSoStride1}, st.so.buf[1].stride = kSoStride1;
    st.so.vertices[0] = c.done;
    st.rs.flags = (st.rs.flags & ~abi::kPipeRsFlatFirst) | (c.ff ? abi::kPipeRsFlatFirst : 0);
}

// Expected buffer words after the capture; returns the primitives written
uint32_t so_expect(const SoCase& c, std::vector<uint32_t>& b0, std::vector<uint32_t>& b1, uint64_t* generated = nullptr) {
    b0.assign(kSoVerts * kSoStride0 / 4, 0xeeeeeeeeu), b1.assign(kSoVerts * kSoStride1 / 4, 0xddddddddu);
    // each run between restart indices assembles from its start (sw_pipe_geom.cc restart())
    RefPrims r = ref_prims(c.prim, c.ff, 0, c.adj);
    for (uint32_t s = 0, k = 0; k <= c.count; ++k)
        if (k == c.count || (k < 64 && (c.restart >> k & 1))) {
            for (auto q : ref_prims(c.prim, c.ff, k - s, c.adj).p) {
                for (uint32_t& v : q) v += s;
                r.p.push_back(q);
            }
            s = k + 1;
        }
    const uint32_t total = static_cast<uint32_t>(r.p.size()) * c.instances;
    if (generated) *generated = total;
    const uint32_t fit0 = c.room0 > c.done ? (c.room0 - c.done) / r.vpp : 0;
    const uint32_t fit1 = kSoVerts > c.done ? (kSoVerts - c.done) / r.vpp : 0;
    const uint32_t w = std::min(total, std::min(fit0, fit1));
    for (uint32_t q = 0; q < w; ++q) {
        const uint32_t i = q / static_cast<uint32_t>(r.p.size()), p = q % static_cast<uint32_t>(r.p.size());
        for (uint32_t j = 0; j < r.vpp; ++j) {
            const uint32_t k = r.p[p][j], at = c.first + k;
            const uint32_t vid = c.index_bytes ? so_index(at) + static_cast<uint32_t>(c.base_vertex) : at;
            const uint32_t vtx = c.done + q * r.vpp + j;
            uint32_t* w0 = b0.data() + vtx * kSoStride0 / 4;
            uint32_t* w1 = b1.data() + vtx * kSoStride1 / 4;
            for (uint32_t e = 0; e < 4; ++e) w0[e] = so_a0(vid, e);
            w0[4] = i, w0[5] = so_a1(i + c.base_instance, 0);
            w1[1] = vid;
            w1[0] = std::bit_cast<uint32_t>(std::bit_cast<float>(so_a0(vid, 2)) * 2.0f);
            w1[2] = 0;
        }
    }
    return w;
}

void t_stream_out() {
    Fixture fx;
    pp::State& st = *fx.st;
    sh::Module vsm = so_vs();
    enc::Shader* vs = enc::shader_create(vsm);
    st.vs = reinterpret_cast<pp::Shader*>(vs), st.vs_ir = &vsm;
    std::vector<SoCase> cases;
    for (abi::PipePrim prim : kSoPrims)
        for (int ff = 0; ff < 2; ++ff) {
            cases.push_back({prim, bool(ff), 2, 9, 1, 0, 0, 0, kSoVerts});
            cases.push_back({prim, bool(ff), 0, 12, 2, 2, 3, 5, kSoVerts}); // indexed u16, base vertex, appended
        }
    cases.push_back({abi::PipePrim::kTriangles, false, 1, 9, 3, 1, 0, 0, kSoVerts});     // u8
    cases.push_back({abi::PipePrim::kTriangleStrip, false, 4, 7, 2, 4, 2, 0, kSoVerts}); // u32
    cases.push_back({abi::PipePrim::kTriangles, false, 0, 30, 1, 0, 0, 4, 20});          // buffer 0 fills after 5
    cases.push_back({abi::PipePrim::kLines, false, 0, 40, 3, 0, 0, 0, kSoVerts});        // buffer 1 fills
    cases.push_back({abi::PipePrim::kPoints, false, 0, 70, 1, 0, 0, 0, kSoVerts});       // more than a workgroup
    cases.push_back({abi::PipePrim::kQuads, true, 0, 8, 1, 0, 0, 62, kSoVerts});         // no room
    cases.push_back({abi::PipePrim::kTriangles, false, 0, 2, 4, 0, 0, 0, kSoVerts});     // no primitive
    cases.push_back({abi::PipePrim::kPoints, false, 0, 3, 3, 0, 0, 0, kSoVerts, 4});     // instanced attribute from base 4
    // Primitive restart: runs assemble from their start (strip parity, loop closing, fan pivot, partial primitives
    // dropped), runs without primitives, restarts at both ends and in a row, more runs than a power of two
    for (abi::PipePrim prim : kSoPrims)
        for (int ff = 0; ff < 2; ++ff)
            cases.push_back({prim, bool(ff), 3, 17, 2, 2, 4, 0, kSoVerts, 0, 0x1u | 1u << 6 | 1u << 7 | 1u << 10 | 1u << 16});
    cases.push_back({abi::PipePrim::kTriangleStrip, true, 0, 13, 1, 1, 0, 0, kSoVerts, 0, 1u << 5});      // u8
    cases.push_back({abi::PipePrim::kLineLoop, false, 1, 20, 1, 4, 0, 0, kSoVerts, 0, 0x8421u});          // u32
    cases.push_back({abi::PipePrim::kPoints, false, 0, 61, 1, 2, 0, 0, kSoVerts, 0, 0x0aaaaaaaaaaaaaaaull}); // 30 runs
    cases.push_back({abi::PipePrim::kTriangles, false, 0, 9, 1, 2, 0, 0, kSoVerts, 0, 0x1ffu});            // no run
    cases.push_back({abi::PipePrim::kLineStrip, false, 0, 40, 2, 2, 0, 10, 20, 0, 1u << 9 | 1u << 21});   // room for some
    // Adjacency: captured as lines and triangles, and every vertex for a geometry shader, also with restart
    for (abi::PipePrim prim : kAdjPrims)
        for (int ff = 0; ff < 2; ++ff)
            for (int adj = 0; adj < 2; ++adj) {
                cases.push_back({prim, bool(ff), 1, 14, 1, 0, 0, 0, kSoVerts, 0, 0, bool(adj)});
                cases.push_back({prim, bool(ff), 0, 25, 2, 2, 3, 2, kSoVerts, 0, 1u << 3 | 1u << 11, bool(adj)});
            }
    uint32_t bad_words = 0, bad_counts = 0, bad_launch = 0;
    for (const SoCase& c : cases) {
        so_setup(fx, st, c);
        pp::Draw d;
        d.prim = c.prim, d.indexed = c.index_bytes != 0, d.first = c.first, d.count = c.count;
        d.instances = c.instances, d.base_vertex = c.base_vertex, d.base_instance = c.base_instance;
        const char* why = nullptr;
        enc::ComputePass cp;
        enc::SoResult r;
        const bool ok = enc::stream_out_supported(fx.g, st, d, &why, c.adj) && enc::stream_out(fx.g, cp, st, d, r, &why, c.adj);
        if (!ok) {
            std::printf("  stream out prim %u: %s\n", unsigned(c.prim), why ? why : "?");
            check("stream out", false);
            continue;
        }
        std::vector<uint32_t> e0, e1;
        uint64_t gen = 0;
        const uint32_t w = so_expect(c, e0, e1, &gen);
        const uint32_t vpp = so_vpp(c.prim, c.adj);
        bad_counts += r.generated != gen || r.written != w || r.vertices != w * vpp;
        if (r.generated != gen || r.written != w)
            std::printf("  prim %u restart %llx: generated %llu written %llu, want %llu %u\n", unsigned(c.prim),
                        static_cast<unsigned long long>(c.restart), static_cast<unsigned long long>(r.generated),
                        static_cast<unsigned long long>(r.written), static_cast<unsigned long long>(gen), w);
        bad_launch += (cp.dispatches != 0) != (w != 0);
        agxsim::Machine sim;
        map_memory(fx.mock, sim);
        if (cp.dispatches && !run_cdm(fx.mock, cp.cdm, sim)) {
            std::printf("  prim %u ff %d count %u first %u indexed %u restart %llx: launch\n", unsigned(c.prim), c.ff, c.count,
                        c.first, c.index_bytes, static_cast<unsigned long long>(c.restart));
            continue;
        }
        const uint8_t* m = sim.mem[kVramVa].data();
        bad_words += std::memcmp(m + kSoBuf0, e0.data(), e0.size() * 4) != 0;
        bad_words += std::memcmp(m + kSoBuf1, e1.data(), e1.size() * 4) != 0;
        if (std::memcmp(m + kSoBuf0, e0.data(), e0.size() * 4) || std::memcmp(m + kSoBuf1, e1.data(), e1.size() * 4))
            std::printf("  prim %u ff %d count %u indexed %u restart %llx: buffers differ\n", unsigned(c.prim), c.ff, c.count,
                        c.index_bytes, static_cast<unsigned long long>(c.restart));
    }
    check_eq("captured words", bad_words, 0);
    check_eq("primitives generated and written", bad_counts, 0);
    check_eq("a launch when primitives fit", bad_launch, 0);
    // restart variants are cached per search depth
    for (int k = 0; k < 2; ++k) {
        const SoCase c{abi::PipePrim::kLineStrip, false, 0, 40, 1, 2, 0, 0, kSoVerts, 0, 1u << 9 | 1u << 21};
        so_setup(fx, st, c);
        pp::Draw d;
        d.prim = c.prim, d.indexed = true, d.count = c.count;
        const char* why = nullptr;
        enc::ComputePass cp;
        enc::SoResult r;
        const uint32_t before = fx.mock.code_allocs;
        check("restart capture", enc::stream_out(fx.g, cp, st, d, r, &why));
        if (k) check_eq("restart variant reused", fx.mock.code_allocs, before);
    }
    // Declined: vertex streams, topologies without capture
    pp::Draw d;
    d.prim = abi::PipePrim::kTriangles, d.count = 3, d.indexed = true;
    SoCase c0{abi::PipePrim::kTriangles, false, 0, 3, 1, 2, 0, 0, kSoVerts};
    so_setup(fx, st, c0);
    const char* why = nullptr;
    pp::StreamDecl s1[] = {{sh::Sem::kPosition, 0, 0, 4, 0, 0, 1}};
    st.so.decl = s1, st.so.ndecl = 1;
    check("vertex stream 1 declined", !enc::stream_out_supported(fx.g, st, d, &why));
    st.so.decl = kSoDecls, st.so.ndecl = sizeof(kSoDecls) / sizeof(kSoDecls[0]);
    d.prim = abi::PipePrim::kPatches;
    check("patches declined", !enc::stream_out_supported(fx.g, st, d, &why));
    st.so = pp::StreamOut{};
    st.vs = reinterpret_cast<pp::Shader*>(fx.vs), st.vs_ir = &fx.vsm;
    enc::shader_destroy(fx.g, vs);
}

// Adjacency draws without a geometry shader: a list of their lines or triangles whose vertex shader variant fetches
// the source draw's vertex (GL 3.2 2.6.1): positions against the reference assembly, with restart and instances
void t_adjacency_draws() {
    Fixture fx;
    pp::State& st = *fx.st;
    sh::Module vsm = so_vs();
    enc::Shader* vs = enc::shader_create(vsm);
    st.vs = reinterpret_cast<pp::Shader*>(vs), st.vs_ir = &vsm;
    uint32_t bad_draw = 0, bad_vtx = 0, runs = 0;
    for (abi::PipePrim prim : kAdjPrims)
        for (int ff = 0; ff < 2; ++ff)
            for (int ib = 0; ib < 3; ++ib) {
                const uint32_t ibytes = ib == 0 ? 0 : ib == 1 ? 2 : 4;
                const SoCase c{prim, bool(ff), 2, 27, ib == 1 ? 2u : 1u, ibytes, ibytes ? 3 : 0, 0, kSoVerts, 1,
                               ib == 2 ? (1u << 4 | 1u << 12 | 1u << 13) : 0};
                so_setup(fx, st, c);
                st.so = pp::StreamOut{};
                pp::Draw d;
                d.prim = prim, d.indexed = ibytes != 0, d.first = c.first, d.count = c.count, d.instances = c.instances;
                d.base_vertex = c.base_vertex, d.base_instance = c.base_instance;
                enc::Pass pass;
                const char* why = nullptr;
                if (!enc::supported(fx.g, st, d, &why) || !enc::pass_begin(st, pass, &why) || !enc::draw(fx.g, pass, st, d, &why)) {
                    std::printf("  adjacency prim %u: %s\n", unsigned(prim), why ? why : "?");
                    ++bad_draw;
                    continue;
                }
                enc::PassWords w;
                const uint8_t* stream = enc::pass_end(fx.g, pass, w, &why) ? fx.mock.at(w.vdm, 8) : nullptr;
                if (!stream) {
                    ++bad_draw;
                    continue;
                }
                Vdm v;
                decode_draw(stream, v);
                RefPrims r = ref_prims(prim, c.ff, 0);
                for (uint32_t s = 0, k = 0; k <= c.count; ++k)
                    if (k == c.count || (c.restart >> k & 1)) {
                        for (auto q : ref_prims(prim, c.ff, k - s).p) {
                            for (uint32_t& x : q) x += s;
                            r.p.push_back(q);
                        }
                        s = k + 1;
                    }
                const uint32_t n = static_cast<uint32_t>(r.p.size()) * r.vpp;
                // lines 1, triangles 6 (cmdbuf.xml Primitive); a list from vertex 0 without indices or restart
                bad_draw += v.prim != (r.vpp == 2 ? 1u : 6u) || v.indexed || v.has_restart || v.count != n || v.start != 0 ||
                            v.instances != c.instances;
                const Usc vu = decode_usc(fx.mock, kUscBase + v.vs_pipeline);
                const std::vector<uint8_t> code = code_at(fx.mock, kUscBase + vu.code);
                for (uint32_t inst = 0; inst < c.instances; ++inst)
                    for (uint32_t at = 0; at < n; at += 32) {
                        agxsim::Machine vsim;
                        vsim.lanes = std::min(32u, n - at);
                        map_memory(fx.mock, vsim);
                        load_uniforms(fx.mock, vu, vsim);
                        for (uint32_t l = 0; l < vsim.lanes; ++l) vsim.s32(2 * kVsVertexIdReg, l, at + l), vsim.s32(2 * kVsInstanceIdReg, l, inst);
                        ++runs;
                        if (!vsim.run(code)) {
                            std::printf("  sim: %s\n", vsim.err.c_str());
                            ++bad_vtx;
                            continue;
                        }
                        for (uint32_t l = 0; l < vsim.lanes; ++l) {
                            const uint32_t k = r.p[(at + l) / r.vpp][(at + l) % r.vpp], src = c.first + k;
                            const uint32_t vid = ibytes ? so_index(src) + static_cast<uint32_t>(c.base_vertex) : src;
                            bad_vtx += vsim.vary[l][0] != so_a0(vid, 0) || vsim.vary[l][1] != so_a0(vid, 1);
                            // generic 0: vertex and instance ids
                            bool ids = false;
                            for (uint32_t sl = 4; sl < 16; sl += 4)
                                ids |= vsim.vary[l].count(sl) && vsim.vary[l][sl] == vid && vsim.vary[l][sl + 1] == inst;
                            bad_vtx += !ids;
                        }
                    }
            }
    check_eq("adjacency list draws", bad_draw, 0);
    check_eq("adjacency list vertices", bad_vtx, 0);
    check("adjacency vertex shaders ran", runs > 24);
    st.vs = reinterpret_cast<pp::Shader*>(fx.vs), st.vs_ir = &fx.vsm;
    enc::shader_destroy(fx.g, vs);
}

// Smooth and stippled lines through line_vs(): a list of 6 (two triangles of the quad) or 2 vertices per segment
// of lines, strips and loops, indexed with restart; corners carry their end's values (the provoking end's when
// flat) and lie one pixel beyond their end and half the width plus one beside the segment
void t_lines() {
    Fixture fx;
    pp::State& st = *fx.st;
    constexpr uint32_t kN = 24;
    auto pos = [](uint32_t v, uint32_t c) {
        const uint32_t h = (v * 2654435761u) >> 7;
        const float x = float(h % 97) / 60.0f - 0.8f, y = float((h / 97) % 89) / 55.0f - 0.8f, w = v & 1 ? 2.0f : 1.0f;
        return c == 0 ? x * w : c == 1 ? y * w : c == 2 ? 0.25f * w : w;
    };
    auto col = [](uint32_t v, uint32_t c) { return float(v) + 0.25f * float(c); };
    for (uint32_t v = 0; v < kN; ++v)
        for (uint32_t c = 0; c < 4; ++c) {
            const float a = pos(v, c), b = col(v, c);
            std::memcpy(fx.mock.vram.data() + kSoVb0 + 32 * v + 4 * c, &a, 4);
            std::memcpy(fx.mock.vram.data() + kSoVb0 + 32 * v + 16 + 4 * c, &b, 4);
        }
    // restart at index 9 (indexed strips and loops; lines start after it)
    for (uint32_t k = 0; k < 2 * kN; ++k) {
        const uint16_t x = k == 9 ? 0xffff : static_cast<uint16_t>((k * 5 + 1) % kN);
        std::memcpy(fx.mock.vram.data() + kSoIb + 2 * k, &x, 2);
    }
    st.nattrib = 2;
    st.attrib[0] = {0, 0, abi::PipeFmt::kR32G32B32A32Float, 0}, st.attrib[1] = {1, 0, abi::PipeFmt::kR32G32B32A32Float, 16};
    st.vb[0].mem = {kSoVb0, kN * 32}, st.vb[0].stride = 32, st.vb[0].divisor = 0;
    st.ib.mem = {kSoIb, kN * 4}, st.ib.index_bytes = 2, st.ib.restart_index = 0xffff;
    st.rs.line_width = 3.0f, st.rs.line_factor = 2, st.rs.line_pattern = 0x0f0f;
    uint32_t bad_draw = 0, bad_vtx = 0, bad_pos = 0, runs = 0;
    for (int flat = 0; flat < 2; ++flat) {
        sh::Module vm, fm;
        vm.stage = sh::Stage::kVertex, fm.stage = sh::Stage::kFragment;
        const uint32_t a0 = vm.input(sh::Sem::kGeneric, 0), a1 = vm.input(sh::Sem::kGeneric, 1);
        vm.emit(Op::kMov, O(vm.output(sh::Sem::kPosition, 0)), I(a0));
        vm.emit(Op::kMov, O(vm.output(sh::Sem::kGeneric, 0)), I(a1));
        const uint32_t g = fm.input(sh::Sem::kGeneric, 0, flat ? sh::Interp::kFlat : sh::Interp::kSmooth);
        fm.emit(Op::kMov, O(fm.output(sh::Sem::kColor, 0)), I(g));
        enc::Shader* vs = enc::shader_create(vm);
        enc::Shader* fs = enc::shader_create(fm);
        st.vs = reinterpret_cast<pp::Shader*>(vs), st.vs_ir = &vm, st.fs = reinterpret_cast<pp::Shader*>(fs), st.fs_ir = &fm;
        for (abi::PipePrim prim : {abi::PipePrim::kLines, abi::PipePrim::kLineStrip, abi::PipePrim::kLineLoop})
            for (int mode = 0; mode < 3; ++mode) // smooth, stippled, both
                for (int ib = 0; ib < 2; ++ib)
                    for (int ff = 0; ff < 2; ++ff) {
                        const bool smooth = mode != 1, stipple = mode != 0;
                        if (stipple && prim != abi::PipePrim::kLines) continue;
                        st.rs.flags = (st.rs.flags & ~(abi::kPipeRsLineSmooth | abi::kPipeRsLineStipple | abi::kPipeRsFlatFirst)) |
                                      (smooth ? abi::kPipeRsLineSmooth : 0u) | (stipple ? abi::kPipeRsLineStipple : 0u) |
                                      (ff ? abi::kPipeRsFlatFirst : 0u);
                        st.ib.restart = ib && prim != abi::PipePrim::kLines;
                        pp::Draw d;
                        d.prim = prim, d.indexed = ib, d.first = !ib ? 1 : st.ib.restart ? 2 : 10, d.count = 17, d.instances = 1;
                        // the segments' ends: runs between restart indices assembled from their start
                        std::vector<std::array<uint32_t, 2>> segs;
                        std::vector<uint32_t> run;
                        auto flush = [&] {
                            const uint32_t n = static_cast<uint32_t>(run.size());
                            if (prim == abi::PipePrim::kLines)
                                for (uint32_t k = 0; k + 1 < n; k += 2) segs.push_back({run[k], run[k + 1]});
                            else
                                for (uint32_t k = 0; k + 1 < n; ++k) segs.push_back({run[k], run[k + 1]});
                            if (prim == abi::PipePrim::kLineLoop && n > 1) segs.push_back({run[n - 1], run[0]});
                            run.clear();
                        };
                        for (uint32_t k = d.first; k < d.first + d.count; ++k) {
                            if (ib && st.ib.restart && k == 9) {
                                flush();
                                continue;
                            }
                            run.push_back(ib ? (k * 5 + 1) % kN : k);
                        }
                        flush();
                        enc::Pass pass;
                        const char* why = nullptr;
                        if (!enc::supported(fx.g, st, d, &why) || !enc::pass_begin(st, pass, &why) || !enc::draw(fx.g, pass, st, d, &why)) {
                            std::printf("  line prim %u mode %d: %s\n", unsigned(prim), mode, why ? why : "?");
                            ++bad_draw;
                            continue;
                        }
                        enc::PassWords w;
                        const uint8_t* stream = enc::pass_end(fx.g, pass, w, &why) ? fx.mock.at(w.vdm, 8) : nullptr;
                        if (!stream) {
                            std::printf("  line pass end: %s\n", why ? why : "?");
                            ++bad_draw;
                            continue;
                        }
                        Vdm v;
                        decode_draw(stream, v);
                        const uint32_t corners = smooth ? 6 : 2, n = static_cast<uint32_t>(segs.size()) * corners;
                        bad_draw += v.prim != (smooth ? 6u : 1u) || v.indexed || v.count != n || v.start != 0;
                        const uint8_t* pw = fx.mock.at(v.ppp, v.ppp_words * 4);
                        bad_draw += !pw;
                        if (pw) {
                            const Ppp pp_ = decode_ppp(pw);
                            bad_draw += pp_.output_size != 12; // position, generic 0, the segment's window ends
                            const uint32_t obj = smooth ? uint32_t(desc::ObjectType::kTriangle) : uint32_t(desc::ObjectType::kLine);
                            bad_draw += (pp_.cull & 3) != 0 || (pp_.face2 >> 28) != obj;
                        }
                        const Usc vu = decode_usc(fx.mock, kUscBase + v.vs_pipeline);
                        const std::vector<uint8_t> code = code_at(fx.mock, kUscBase + vu.code);
                        for (uint32_t at = 0; at < n; at += 32) {
                            agxsim::Machine vsim;
                            vsim.lanes = std::min(32u, n - at);
                            map_memory(fx.mock, vsim);
                            load_uniforms(fx.mock, vu, vsim);
                            for (uint32_t l = 0; l < vsim.lanes; ++l) vsim.s32(2 * kVsVertexIdReg, l, at + l), vsim.s32(2 * kVsInstanceIdReg, l, 0);
                            ++runs;
                            if (!vsim.run(code)) {
                                std::printf("  line sim prim %u mode %d ib %d: %s\n", unsigned(prim), mode, ib, vsim.err.c_str());
                                ++bad_vtx;
                                continue;
                            }
                            static constexpr uint32_t kCorner[6] = {0, 1, 2, 2, 1, 3};
                            for (uint32_t l = 0; l < vsim.lanes; ++l) {
                                const uint32_t t = at + l, sgi = t / corners, c = smooth ? kCorner[t % 6] : t % 2, e = c & 1;
                                const std::array<uint32_t, 2> sg = segs[sgi];
                                const uint32_t src = flat ? sg[ff ? 0 : 1] : sg[e];
                                float cp[4];
                                for (uint32_t k = 0; k < 4; ++k) cp[k] = std::bit_cast<float>(vsim.vary[l][k]);
                                const float wx = float(kW) * 0.5f * (cp[0] / cp[3] + 1.0f), wy = float(kH) * 0.5f * (cp[1] / cp[3] + 1.0f);
                                float S[2], E[2];
                                for (uint32_t k = 0; k < 2; ++k) {
                                    const float sz = k ? float(kH) : float(kW);
                                    S[k] = sz * 0.5f * (pos(sg[0], k) / pos(sg[0], 3) + 1.0f), E[k] = sz * 0.5f * (pos(sg[1], k) / pos(sg[1], 3) + 1.0f);
                                }
                                if (smooth && !flat) {
                                    // quad corners: the values at their clip parameter t (1 / w end) / (1 / w corner), GL 4.6 eq. 14.5
                                    const float dx = E[0] - S[0], dy = E[1] - S[1], l2 = dx * dx + dy * dy;
                                    const float t = ((wx - S[0]) * dx + (wy - S[1]) * dy) / l2, sp = t * cp[3] / pos(sg[1], 3);
                                    for (uint32_t k = 0; k < 4; ++k) {
                                        const float a = col(sg[0], k), b = col(sg[1], k), want = a + (b - a) * sp;
                                        bad_vtx += std::fabs(std::bit_cast<float>(vsim.vary[l][4 + k]) - want) >
                                                   1e-3f + std::fabs(b - a) * cp[3] / pos(sg[1], 3) / (32.0f * std::sqrt(l2));
                                    }
                                } else {
                                    for (uint32_t k = 0; k < 4; ++k)
                                        bad_vtx += vsim.vary[l][4 + k] != std::bit_cast<uint32_t>(col(src, k));
                                }
                                if (!smooth) {
                                    const float* P = e ? E : S;
                                    bad_pos += std::fabs(wx - P[0]) > 1.0f / 64 || std::fabs(wy - P[1]) > 1.0f / 64;
                                    continue;
                                }
                                const float dx = E[0] - S[0], dy = E[1] - S[1], len = std::sqrt(dx * dx + dy * dy);
                                const float ux = dx / len, uy = dy / len, px = wx - (e ? E[0] : S[0]), py = wy - (e ? E[1] : S[1]);
                                const float along = px * ux + py * uy, across = std::fabs(px * uy - py * ux);
                                bad_pos += std::fabs(along - (e ? 1.0f : -1.0f)) > 1.0f / 32 || std::fabs(across - 2.5f) > 1.0f / 32;
                            }
                        }
                    }
        st.vs = reinterpret_cast<pp::Shader*>(fx.vs), st.vs_ir = &fx.vsm, st.fs = reinterpret_cast<pp::Shader*>(fx.fs), st.fs_ir = &fx.fsm;
        enc::shader_destroy(fx.g, vs);
        enc::shader_destroy(fx.g, fs);
    }
    check_eq("line list draws", bad_draw, 0);
    check_eq("line corner values", bad_vtx, 0);
    check_eq("line corner positions", bad_pos, 0);
    check("line vertex shaders ran", runs >= 40);

    // One smooth segment: its draw words and the clip positions of corners 0 and 1
    struct One {
        bool ok = false;
        Vdm v;
        Ppp p;
        float c[2][4] = {};
    };
    auto one = [&](const float (&a)[4], const float (&b)[4]) {
        One r;
        for (uint32_t c = 0; c < 4; ++c) {
            std::memcpy(fx.mock.vram.data() + kSoVb0 + 4 * c, &a[c], 4);
            std::memcpy(fx.mock.vram.data() + kSoVb0 + 32 + 4 * c, &b[c], 4);
        }
        pp::Draw d;
        d.prim = abi::PipePrim::kLines, d.count = 2;
        enc::Pass pass;
        enc::PassWords w;
        const char* why = nullptr;
        if (!enc::pass_begin(st, pass, &why) || !enc::draw(fx.g, pass, st, d, &why) || !enc::pass_end(fx.g, pass, w, &why)) {
            std::printf("  line: %s\n", why ? why : "?");
            return r;
        }
        const uint8_t* stream = fx.mock.at(w.vdm, 8);
        if (!stream) return r;
        decode_draw(stream, r.v);
        const uint8_t* pw = fx.mock.at(r.v.ppp, r.v.ppp_words * 4);
        if (!pw) return r;
        r.p = decode_ppp(pw);
        if (r.v.prim != 6) return r.ok = true, r;
        const Usc vu = decode_usc(fx.mock, kUscBase + r.v.vs_pipeline);
        agxsim::Machine vsim;
        vsim.lanes = 2;
        map_memory(fx.mock, vsim);
        load_uniforms(fx.mock, vu, vsim);
        for (uint32_t l = 0; l < 2; ++l) vsim.s32(2 * kVsVertexIdReg, l, l), vsim.s32(2 * kVsInstanceIdReg, l, 0);
        if (!vsim.run(code_at(fx.mock, kUscBase + vu.code))) return r;
        for (uint32_t l = 0; l < 2; ++l)
            for (uint32_t k = 0; k < 4; ++k) r.c[l][k] = std::bit_cast<float>(vsim.vary[l][k]);
        return r.ok = true, r;
    };
    sh::Module vm, fm;
    vm.stage = sh::Stage::kVertex, fm.stage = sh::Stage::kFragment;
    const uint32_t a0 = vm.input(sh::Sem::kGeneric, 0), a1 = vm.input(sh::Sem::kGeneric, 1);
    vm.emit(Op::kMov, O(vm.output(sh::Sem::kPosition, 0)), I(a0));
    vm.emit(Op::kMov, O(vm.output(sh::Sem::kColor, 0)), I(a1));
    vm.emit(Op::kMov, O(vm.output(sh::Sem::kBackColor, 0)), I(a0));
    fm.emit(Op::kMov, O(fm.output(sh::Sem::kColor, 0)), I(fm.input(sh::Sem::kColor, 0)));
    enc::Shader* vs = enc::shader_create(vm);
    enc::Shader* fs = enc::shader_create(fm);
    st.vs = reinterpret_cast<pp::Shader*>(vs), st.vs_ir = &vm, st.fs = reinterpret_cast<pp::Shader*>(fs), st.fs_ir = &fm;
    st.rs.flags = (st.rs.flags & ~(abi::kPipeRsLineStipple | abi::kPipeRsFlatFirst)) | abi::kPipeRsLineSmooth;
    const float pa[4] = {-0.5f, 0.0f, 0.5f, 1.0f}, pb[4] = {0.5f, 0.0f, 2.5f, 1.0f}, pn[4] = {0.5f, 0.0f, -0.5f, 1.0f};
    // the end corner's window x: z beyond the far plane clips at a quarter of the segment (x -0.25) unless clamped;
    // one pixel past the end, or at a clipped end where the depth would leave the clip range
    auto end_x = [&](const One& r) { return float(kW) * 0.5f * (r.c[1][0] / r.c[1][3] + 1.0f); };
    One r = one(pa, pb);
    check("far plane clips the end", r.ok && std::fabs(end_x(r) - float(kW) * 0.5f * 0.75f) < 1.0f / 32);
    st.rs.flags |= abi::kPipeRsDepthClamp;
    r = one(pa, pb);
    check("depth clamp keeps the end", r.ok && std::fabs(end_x(r) - float(kW) * 0.75f - 1.0f) < 1.0f / 32);
    st.rs.flags &= ~abi::kPipeRsDepthClamp;
    // z from 0.5 to -0.5: inside [-w, w], clipped at z 0 in [0, w] (x 0)
    r = one(pa, pn);
    check("near plane of [-w, w]", r.ok && std::fabs(end_x(r) - float(kW) * 0.75f - 1.0f) < 1.0f / 32);
    st.rs.flags |= abi::kPipeRsClipHalfZ;
    r = one(pa, pn);
    check("near plane of [0, w]", r.ok && std::fabs(end_x(r) - float(kW) * 0.5f) < 1.0f / 32);
    st.rs.flags &= ~abi::kPipeRsClipHalfZ;
    // lines face the front: polygon modes, culling, back stencil, two-sided colours and polygon stipple do not apply
    r = one(pa, pa);
    const One plain = one(pa, pb);
    st.rs.poly_front = abi::PipePolyMode::kPoint, st.rs.poly_back = abi::PipePolyMode::kLine;
    st.rs.cull = abi::PipeCull::kFrontAndBack;
    st.ds.stencil = true, st.ds.front.ref = 3, st.ds.back.ref = 7;
    st.rs.flags |= abi::kPipeRsTwoSide | abi::kPipeRsPolyStipple;
    for (uint32_t y = 0; y < 32; ++y) st.rs.poly_stipple[y] = 0x5555aaaau;
    r = one(pa, pb);
    check("line quads filled, not culled", r.ok && (r.p.face >> 18 & 3) == 0 && (r.p.bface >> 18 & 3) == 0 && (r.p.cull & 3) == 0);
    check_eq("line quads take the front stencil reference", r.p.bface & 0xff, 3);
    auto fs_code = [&](const One& o) { return decode_usc(fx.mock, kUscBase + (uint64_t{o.p.fs[1]} >> 6 << 6)).code; };
    check("line quads without back colours or polygon stipple",
          r.ok && plain.ok && r.p.output_size == plain.p.output_size && fs_code(r) == fs_code(plain));
    st.rs.poly_front = st.rs.poly_back = abi::PipePolyMode::kFill, st.rs.cull = abi::PipeCull::kNone;
    st.ds.stencil = false, st.ds.front.ref = st.ds.back.ref = 0;
    st.rs.flags &= ~(abi::kPipeRsTwoSide | abi::kPipeRsPolyStipple);
    // polygon offset: the line flag, not the fill one
    st.rs.flags |= abi::kPipeRsOffsetFill;
    r = one(pa, pb);
    check("no line offset", r.ok && !(r.p.fc >> 17 & 1));
    st.rs.flags = (st.rs.flags & ~abi::kPipeRsOffsetFill) | abi::kPipeRsOffsetLine;
    r = one(pa, pb);
    check("line offset on the quads", r.ok && (r.p.fc >> 17 & 1));
    st.rs.flags &= ~abi::kPipeRsOffsetLine;
    // multisampled rasterization draws smooth lines as the rasterizer's
    const pp::Surface c0 = st.color[0];
    st.color[0].samples = 4, st.color[0].tiling = 1, st.color[0].pitch = 0;
    st.color[0].tex_width = kW, st.color[0].tex_height = kH, st.color[0].levels = 1;
    st.rs.flags |= abi::kPipeRsMultisample;
    r = one(pa, pb);
    check("multisampled smooth lines are lines", r.ok && r.v.prim == 1 && r.v.count == 2);
    st.color[0] = c0;
    st.rs.flags &= ~abi::kPipeRsMultisample;
    st.vs = reinterpret_cast<pp::Shader*>(fx.vs), st.vs_ir = &fx.vsm, st.fs = reinterpret_cast<pp::Shader*>(fx.fs), st.fs_ir = &fx.fsm;
    enc::shader_destroy(fx.g, vs);
    enc::shader_destroy(fx.g, fs);
    // Declined: stippled strips (the counter carries across segments), smooth or stippled polygon edges
    const char* why = nullptr;
    pp::Draw d;
    d.prim = abi::PipePrim::kLineStrip, d.count = 5;
    st.rs.flags |= abi::kPipeRsLineStipple;
    check("stippled strip declined", !enc::supported(fx.g, st, d, &why));
    d.prim = abi::PipePrim::kTriangles, d.count = 3;
    st.rs.poly_front = st.rs.poly_back = abi::PipePolyMode::kLine;
    check("stippled polygon edges declined", !enc::supported(fx.g, st, d, &why));
    st.rs.poly_front = st.rs.poly_back = abi::PipePolyMode::kFill;
    st.rs.flags &= ~(abi::kPipeRsLineStipple | abi::kPipeRsLineSmooth);
}

// Hooks: capture as a compute submission ahead of the draw, nothing drawn under rasterizer discard, the position
// advanced, primitive queries counted on the CPU across intervals
std::vector<enc::ComputePass> g_so_subs;
std::string g_so_order; // r: render pass, c: compute submission
uint32_t g_so_waits = 0;
void t_so_hooks() {
    Fixture fx;
    FakeBackend be;
    g_be = &be;
    g_so_subs.clear(), g_so_order.clear(), g_so_waits = 0;
    Backend b;
    b.gpu = fx.g;
    b.submit = [](void*, const enc::Pass&, const enc::PassWords& w, uint64_t& seq) {
        g_be->subs.push_back({w, false});
        g_so_order += 'r';
        seq = g_be->subs.size() + g_so_subs.size();
        return true;
    };
    b.submit_compute = [](void*, const enc::ComputePass& p, uint64_t& seq) {
        g_so_subs.push_back(p);
        g_so_order += 'c';
        seq = g_be->subs.size() + g_so_subs.size();
        return true;
    };
    b.passed = [](void*, uint64_t seq) { return seq <= g_so_waits; };
    b.wait = [](void*, uint64_t seq) { g_so_waits = std::max<uint32_t>(g_so_waits, uint32_t(seq)); };
    b.cpu = [](void*, uint64_t vram) { return g_fx_vram + vram; };
    b.mem_take = [](void*, uint64_t bytes, uint64_t& off, uint8_t*& cpu) {
        off = g_be->next_off, g_be->next_off += bytes;
        cpu = (g_be->chunks[off] = std::vector<uint8_t>(bytes, 0)).data();
        return true;
    };
    b.mem_give = [](void*, uint64_t off) { g_be->chunks.erase(off); };
    b.losses = [](void*) { return g_be->lost; };
    b.sample_counts = 1;
    g_fx_vram = fx.mock.vram.data();
    fb::FbDev dev{};
    check("hooks attach", attach_pipe(dev, b));
    abi::PipeCaps caps{};
    dev.pipe_caps(&dev, caps);
    check("transform feedback with compute", (caps.features & abi::kPipeFeatStreamOut) && caps.max_xfb_components >= 64);
    pp::State& st = *fx.st;
    sh::Module vsm = so_vs();
    enc::Shader* vs = enc::shader_create(vsm);
    st.vs = reinterpret_cast<pp::Shader*>(vs), st.vs_ir = &vsm;
    using QT = abi::PipeQueryType;
    pp::Query* gen = dev.pipe_query_create(&dev, QT::kPrimsGenerated, 0);
    pp::Query* wr = dev.pipe_query_create(&dev, QT::kPrimsWritten, 0);
    check("primitive queries", gen && wr && !dev.pipe_query_create(&dev, QT::kPrimsWritten, 1));
    if (!gen || !wr) return;
    check("queries begin", dev.pipe_query_begin(&dev, gen) && dev.pipe_query_begin(&dev, wr));
    pp::Query* gen2 = dev.pipe_query_create(&dev, QT::kPrimsGenerated, 0);
    check("one interval of a type", !dev.pipe_query_begin(&dev, gen) && gen2 && !dev.pipe_query_begin(&dev, gen2));
    dev.pipe_query_destroy(&dev, gen2);
    // 4 triangles of a strip into 64 vertices: all written, then 24 triangles of which 17 fit; the open pass, which
    // may read the buffers, goes first
    SoCase c{abi::PipePrim::kTriangleStrip, false, 0, 6, 1, 0, 0, 0, kSoVerts};
    so_setup(fx, st, c);
    pp::Draw d;
    d.count = 3;
    st.vs = reinterpret_cast<pp::Shader*>(fx.vs), st.vs_ir = &fx.vsm;
    const pp::StreamOut so = st.so;
    st.so = pp::StreamOut{};
    check("draw ahead of the capture", dev.pipe_draw(&dev, st, d));
    st.so = so;
    st.vs = reinterpret_cast<pp::Shader*>(vs), st.vs_ir = &vsm;
    st.rs.flags |= abi::kPipeRsDiscard;
    d.prim = abi::PipePrim::kTriangleStrip, d.count = 6;
    check("capture supported without a fragment stage", dev.pipe_draw_supported(&dev, st, d));
    check("capture", dev.pipe_draw(&dev, st, d));
    check_eq("position advanced", st.so.vertices[0], 12);
    d.prim = abi::PipePrim::kTriangles, d.count = 72;
    check("appended capture", dev.pipe_draw(&dev, st, d));
    check_eq("position after the buffer filled", st.so.vertices[0], 12 + 51);
    check_eq("nothing drawn but the earlier pass", be.subs.size(), 1);
    check_eq("no submission before a flush", g_so_subs.size(), 0);
    dev.hw_flush(&dev);
    check_eq("one compute submission", g_so_subs.size(), 1);
    check("render pass, then the captures", g_so_order == "rc");
    uint32_t launches = 0;
    agxsim::Machine sim;
    map_memory(fx.mock, sim);
    if (!g_so_subs.empty()) check("captures run", run_cdm(fx.mock, g_so_subs[0].cdm, sim, &launches));
    check_eq("two launches", launches, 2);
    // the second draw's first triangle (vertices 0 1 2) follows the strip's 4
    uint32_t w = 0;
    std::memcpy(&w, sim.mem[kVramVa].data() + kSoBuf1 + 12 * kSoStride1 + 4, 4);
    check_eq("appended vertex id", w, 0);
    std::memcpy(&w, sim.mem[kVramVa].data() + kSoBuf1 + 13 * kSoStride1 + 4, 4);
    check_eq("appended vertex id 1", w, 1);
    std::memcpy(&w, sim.mem[kVramVa].data() + kSoBuf1 + 63 * kSoStride1 + 4, 4);
    check_eq("last vertex of the buffer untouched", w, 0xddddddddu);
    // Paused (no buffers): drawn and generated, not written
    st.so = pp::StreamOut{};
    st.vs = reinterpret_cast<pp::Shader*>(fx.vs), st.vs_ir = &fx.vsm;
    st.rs.flags &= ~abi::kPipeRsDiscard;
    st.count_prims = true;
    d.count = 6;
    check("draw without capture", dev.pipe_draw(&dev, st, d));
    check("queries end", dev.pipe_query_end(&dev, gen) && dev.pipe_query_end(&dev, wr));
    uint64_t vg = 0, vw = 0;
    check("results ready", dev.pipe_query_result(&dev, gen, false, vg) == fb::QueryState::kReady &&
                               dev.pipe_query_result(&dev, wr, false, vw) == fb::QueryState::kReady);
    check_eq("primitives generated", vg, 1 + 4 + 24 + 2);
    check_eq("primitives written", vw, 4 + 17);
    // a second interval adds to the first
    check("query reopened", dev.pipe_query_begin(&dev, gen));
    check("draw", dev.pipe_draw(&dev, st, d));
    check("query ended", dev.pipe_query_end(&dev, gen));
    check("result", dev.pipe_query_result(&dev, gen, true, vg) == fb::QueryState::kReady);
    check_eq("intervals add", vg, 1 + 4 + 24 + 2 + 2);
    // restart: primitives counted from the indices in place, one triangle of the strip after the restart
    // positions past the buffer read 0 (sw_pipe_geom.cc), not the restart indices after it
    const uint16_t idx[8] = {1, 2, 0xffff, 3, 4, 5, 0xffff, 0xffff};
    std::memcpy(fx.mock.vram.data() + kSoIb, idx, sizeof(idx));
    d.indexed = true, d.prim = abi::PipePrim::kTriangleStrip, d.first = 0, d.count = 8;
    st.ib.mem = {kSoIb, 12}, st.ib.index_bytes = 2, st.ib.restart = true, st.ib.restart_index = 0xffffu;
    check("restart with a primitive query", dev.pipe_draw_supported(&dev, st, d));
    check("query reopened for restart", dev.pipe_query_begin(&dev, gen));
    check("restart draw", dev.pipe_draw(&dev, st, d));
    check("restart query ended", dev.pipe_query_end(&dev, gen));
    check("restart result", dev.pipe_query_result(&dev, gen, true, vg) == fb::QueryState::kReady);
    check_eq("restart counted from the indices", vg, 1 + 4 + 24 + 2 + 2 + 3);
    // indices written by a queued capture are read after it ran; others at once
    dev.hw_flush(&dev);
    const size_t subs0 = g_so_subs.size();
    const uint32_t waits0 = g_so_waits;
    st.so = so, st.so.vertices[0] = 0;
    st.vs = reinterpret_cast<pp::Shader*>(vs), st.vs_ir = &vsm;
    d.indexed = false, d.prim = abi::PipePrim::kPoints, d.count = 3;
    check("capture before the index read", dev.pipe_draw(&dev, st, d));
    st.so = pp::StreamOut{};
    st.vs = reinterpret_cast<pp::Shader*>(fx.vs), st.vs_ir = &fx.vsm;
    d.indexed = true, d.prim = abi::PipePrim::kTriangleStrip;
    check("restart draw with other indices", dev.pipe_draw(&dev, st, d));
    check_eq("the draw submits the capture", g_so_subs.size(), subs0 + 1);
    check_eq("no wait for indices the GPU does not write", g_so_waits, waits0);
    st.ib.mem = {kSoBuf1, kSoVerts * kSoStride1};
    check("restart draw of captured indices", dev.pipe_draw(&dev, st, d));
    // the capture's submission, not the render pass open since
    check_eq("waited for the capture", g_so_waits, g_so_order.rfind('c') + 1);
    // a capture still queued (nothing drawn) is submitted first
    st.so = so, st.so.vertices[0] = 0;
    st.rs.flags |= abi::kPipeRsDiscard;
    st.vs = reinterpret_cast<pp::Shader*>(vs), st.vs_ir = &vsm;
    d.indexed = false, d.prim = abi::PipePrim::kPoints, d.count = 3;
    check("queued capture", dev.pipe_draw(&dev, st, d));
    const size_t subs1 = g_so_subs.size();
    st.so.vertices[0] = 8;
    d.indexed = true;
    check("capture of captured indices", dev.pipe_draw(&dev, st, d));
    check_eq("the queued capture submitted", g_so_subs.size(), subs1 + 1);
    size_t seq = 0; // of compute submission subs1: its position among all submissions
    for (size_t n = 0; seq < g_so_order.size() && n <= subs1; ++seq) n += g_so_order[seq] == 'c';
    check_eq("and waited for", g_so_waits, seq);
    st.rs.flags &= ~abi::kPipeRsDiscard;
    st.so = pp::StreamOut{};
    st.vs = reinterpret_cast<pp::Shader*>(fx.vs), st.vs_ir = &fx.vsm;
    // indices that a dispatch writes through a storage buffer: the queued dispatch submitted and waited for
    sh::Module cm;
    cm.stage = sh::Stage::kCompute;
    cm.local_size[0] = cm.local_size[1] = cm.local_size[2] = 1;
    cm.sbuf(3, true);
    sh::Dst one;
    one.mask = 0x1;
    cm.emit(Op::kStG, one, sh::msrc(cm.imm_u(0, 0, 0, 0)), sh::msrc(cm.imm_u(0, 0, 0, 0))).unit = 3;
    enc::Shader* cs = enc::shader_create(cm);
    st.cs = reinterpret_cast<pp::Shader*>(cs), st.cs_ir = &cm;
    st.sbuf[3] = {kSoIb + 0x100, 64};
    pp::Dispatch dp;
    dp.groups[0] = dp.groups[1] = dp.groups[2] = 1;
    check("dispatch", dev.pipe_dispatch(&dev, st, dp));
    st.ib.mem = {kSoIb + 0x100, 64};
    d.indexed = true, d.prim = abi::PipePrim::kTriangleStrip, d.count = 3;
    const size_t c0 = g_so_subs.size();
    check("restart draw of dispatched indices", dev.pipe_draw(&dev, st, d));
    check_eq("the dispatch submitted", g_so_subs.size(), c0 + 1);
    check_eq("and waited for", g_so_waits, g_so_order.rfind('c') + 1);
    // storage buffers the dispatch only reads are not waited for
    cm.sbuf(4, false);
    enc::Shader* cs_rd = enc::shader_create(cm);
    st.cs = reinterpret_cast<pp::Shader*>(cs_rd);
    st.sbuf[4] = {kSoIb + 0x300, 64};
    check("dispatch with a read-only buffer", dev.pipe_dispatch(&dev, st, dp));
    st.ib.mem = {kSoIb + 0x300, 64};
    const uint32_t waits1 = g_so_waits;
    check("restart draw of indices a dispatch reads", dev.pipe_draw(&dev, st, d));
    check_eq("not waited for", g_so_waits, waits1);
    st.sbuf[4] = {};
    enc::shader_destroy(fx.g, cs_rd);
    st.cs = reinterpret_cast<pp::Shader*>(cs);
    // indices that a vertex shader writes through a storage buffer: the render pass waited for, not later work
    sh::Module wv = vs_module();
    wv.sbuf(0, true);
    enc::Shader* wvs = enc::shader_create(wv);
    st.vs = reinterpret_cast<pp::Shader*>(wvs), st.vs_ir = &wv;
    st.gfx_sbuf[0][0] = {kSoIb + 0x200, 64};
    d.indexed = false;
    check("draw with storage writes", dev.pipe_draw(&dev, st, d));
    dev.hw_flush(&dev);
    const size_t render_seq = g_so_order.size();
    st.vs = reinterpret_cast<pp::Shader*>(fx.vs), st.vs_ir = &fx.vsm;
    st.gfx_sbuf[0][0] = {};
    st.sbuf[3] = {kSoBuf0, 64};
    check("later dispatch", dev.pipe_dispatch(&dev, st, dp));
    dev.hw_flush(&dev);
    st.ib.mem = {kSoIb + 0x200, 64};
    d.indexed = true;
    check("restart draw of indices the vertex shader wrote", dev.pipe_draw(&dev, st, d));
    check_eq("waited for the render pass", g_so_waits, render_seq);
    st.cs = nullptr, st.cs_ir = nullptr, st.sbuf[3] = {};
    enc::shader_destroy(fx.g, cs), enc::shader_destroy(fx.g, wvs);
    st.count_prims = false;
    dev.pipe_query_destroy(&dev, gen), dev.pipe_query_destroy(&dev, wr);
    dev.hw_flush(&dev);
    // adjacency draws with restart read the indices on the CPU also without queries
    st.so = so, st.so.vertices[0] = 0;
    st.vs = reinterpret_cast<pp::Shader*>(vs), st.vs_ir = &vsm;
    d.indexed = false, d.prim = abi::PipePrim::kPoints, d.count = 3;
    check("capture before an adjacency draw", dev.pipe_draw(&dev, st, d));
    st.so = pp::StreamOut{};
    st.vs = reinterpret_cast<pp::Shader*>(fx.vs), st.vs_ir = &fx.vsm;
    st.ib.mem = {kSoBuf1, kSoVerts * kSoStride1};
    d.indexed = true, d.prim = abi::PipePrim::kTriangleStripAdj, d.count = 8;
    check("adjacency draw of captured indices", dev.pipe_draw(&dev, st, d));
    check_eq("adjacency draw waited for the capture", g_so_waits, g_so_order.rfind('c') + 1);
    dev.hw_flush(&dev);
    // so do smooth lines
    st.so = so, st.so.vertices[0] = 0;
    st.vs = reinterpret_cast<pp::Shader*>(vs), st.vs_ir = &vsm;
    d.indexed = false, d.prim = abi::PipePrim::kPoints, d.count = 3;
    check("capture before a smooth line draw", dev.pipe_draw(&dev, st, d));
    st.so = pp::StreamOut{};
    st.vs = reinterpret_cast<pp::Shader*>(fx.vs), st.vs_ir = &fx.vsm;
    st.rs.flags |= abi::kPipeRsLineSmooth;
    d.indexed = true, d.prim = abi::PipePrim::kLineStrip, d.count = 8;
    check("smooth line draw of captured indices", dev.pipe_draw(&dev, st, d));
    check_eq("smooth line draw waited for the capture", g_so_waits, g_so_order.rfind('c') + 1);
    st.rs.flags &= ~abi::kPipeRsLineSmooth;
    dev.hw_flush(&dev);
    enc::shader_destroy(fx.g, vs);
    g_be = nullptr;
}

// Geometry shader through the hooks: the vertex step and compute step as one compute submission, then the strip draw
// of the index regions (gs.h); the regions in memory as the steps leave them on the simulated launches
uint64_t g_gs_next = 0;
int g_gs_gives = 0;
sh::Module gs_hooks_module() {
    sh::Module m;
    m.stage = sh::Stage::kGeometry;
    m.gs_in = sh::GsPrim::kTriangles, m.gs_out = sh::GsPrim::kTriangles, m.gs_max_vertices = 4, m.gs_invocations = 2;
    const uint32_t pos = m.input(sh::Sem::kPosition), g0 = m.input(sh::Sem::kGeneric, 0);
    const uint32_t pid = m.input(sh::Sem::kPrimitiveId), iid = m.input(sh::Sem::kInvocationId);
    const uint32_t op = m.output(sh::Sem::kPosition), og = m.output(sh::Sem::kGeneric, 0), oi = m.output(sh::Sem::kGeneric, 1, 0x7);
    const uint32_t k = m.imm_f(0.5f, 1.0f, 2.0f, 4.0f), word = m.temp();
    m.sbuf(0, false); // its own storage buffer: a word into Generic 1 .z
    m.emit(Op::kLdG, sh::rdst(word, 0x1), sh::msrc(m.imm_u(8, 8, 8, 8))).unit = 0;
    auto vin = [](uint32_t i, uint16_t v, uint8_t sw = sh::kSwzId) {
        sh::Src r = sh::isrc(i, sw);
        r.buf = v;
        return r;
    };
    for (uint16_t v = 0; v < 4; ++v) {
        if (v == 3) m.emit(Op::kEndPrim);
        m.emit(Op::kAdd, O(op), vin(pos, v % 3), sh::msrc(k));
        m.emit(Op::kMov, O(og), vin(g0, v % 3));
        m.emit(Op::kMov, O(oi, 0x1), vin(pid, 0, sh::swz_rep(0)));
        m.emit(Op::kMov, O(oi, 0x2), vin(iid, 0, sh::swz_rep(0)));
        m.emit(Op::kMov, O(oi, 0x4), sh::rsrc(word, sh::swz_rep(0)));
        m.emit(Op::kEmit);
    }
    return m;
}

void t_gs_hooks() {
    Fixture fx;
    FakeBackend be;
    g_be = &be;
    g_so_subs.clear(), g_so_order.clear(), g_so_waits = 0, g_gs_next = 0x80000, g_gs_gives = 0;
    Backend b;
    b.gpu = fx.g;
    b.submit = [](void*, const enc::Pass&, const enc::PassWords& w, uint64_t& seq) {
        g_be->subs.push_back({w, false});
        g_so_order += 'r';
        seq = g_be->subs.size() + g_so_subs.size();
        return true;
    };
    b.submit_compute = [](void*, const enc::ComputePass& p, uint64_t& seq) {
        g_so_subs.push_back(p);
        g_so_order += 'c';
        seq = g_be->subs.size() + g_so_subs.size();
        return true;
    };
    b.passed = [](void*, uint64_t seq) { return seq <= g_so_waits; };
    b.wait = [](void*, uint64_t seq) { g_so_waits = std::max<uint32_t>(g_so_waits, uint32_t(seq)); };
    b.cpu = [](void*, uint64_t vram) { return g_fx_vram + vram; };
    // in mock VRAM so that the simulated launches see it; stale data: zeroing the index regions is the driver's
    b.mem_take = [](void*, uint64_t bytes, uint64_t& off, uint8_t*& cpu) {
        off = g_gs_next, g_gs_next += (bytes + 255) & ~uint64_t{255}, cpu = g_fx_vram + off;
        std::memset(cpu, 0xa5, bytes);
        return true;
    };
    b.mem_give = [](void*, uint64_t) { ++g_gs_gives; };
    b.losses = [](void*) { return g_be->lost; };
    b.sample_counts = 1;
    g_fx_vram = fx.mock.vram.data();
    fb::FbDev dev{};
    // the claim needs the query hooks' memory
    abi::PipeCaps gc{};
    auto losses = b.losses;
    b.losses = nullptr;
    check("hooks attach", attach_pipe(dev, b));
    dev.pipe_caps(&dev, gc);
    check("no geometry shaders without the query hooks", !(gc.features & abi::kPipeFeatGeometry));
    b.losses = losses;
    check("hooks attach", attach_pipe(dev, b));
    dev.pipe_caps(&dev, gc);
    check("geometry shaders claimed", (gc.features & abi::kPipeFeatGeometry) && gc.max_gs_vertices == 256 && gc.max_gs_vec4s == 256 &&
                                          gc.max_gs_inputs == 32 && gc.max_gs_outputs == 32);
    pp::State& st = *fx.st;
    sh::Module vsm = so_vs();
    enc::Shader* vs = enc::shader_create(vsm);
    st.vs = reinterpret_cast<pp::Shader*>(vs), st.vs_ir = &vsm;
    const SoCase c{abi::PipePrim::kTriangleStrip, false, 0, 6, 2, 2, 0, 0, kSoVerts};
    so_setup(fx, st, c);
    st.so = pp::StreamOut{};
    sh::Module gsm = gs_hooks_module();
    pp::Shader* gsh = dev.pipe_shader_create(&dev, gsm);
    check("geometry shader created", gsh);
    if (!gsh) return;
    st.gs = gsh, st.gs_ir = &gsm;
    const uint32_t sword = 0x13572468;
    std::memcpy(fx.mock.vram.data() + 0x7f000 + 8, &sword, 4);
    st.gfx_sbuf[pp::kStageGs][0] = {0x7f000, 64};
    pp::Draw d;
    d.prim = c.prim, d.indexed = true, d.count = c.count, d.instances = c.instances;
    check("geometry draw supported", dev.pipe_draw_supported(&dev, st, d));
    check("geometry draw", dev.pipe_draw(&dev, st, d));
    dev.hw_flush(&dev);
    check("steps, then the draw", g_so_order == "cr");
    uint32_t launches = 0;
    agxsim::Machine sim;
    map_memory(fx.mock, sim);
    if (!g_so_subs.empty()) check("steps run", run_cdm(fx.mock, g_so_subs[0].cdm, sim, &launches));
    check_eq("vertex and geometry launches", launches, 2);
    // the strip draw: u32 indices with restart index 0 over all regions
    const RefPrims rp = ref_prims(c.prim, c.ff, c.count);
    const uint32_t prims = static_cast<uint32_t>(rp.p.size()), threads = prims * 2 * c.instances, slots = 8;
    if (!be.subs.empty()) {
        const uint8_t* stream = fx.mock.at(be.subs[0].w.vdm, 8);
        Vdm v;
        if (stream) decode_draw(stream, v);
        check("draw indexed with restart index 0", stream && v.indexed && v.has_restart && v.restart_index == 0);
        check_eq("u32 indices", v.index_size, 2);
        check_eq("triangle strips", v.prim, 9);
        check_eq("all index regions", v.count, threads * slots);
        check_eq("one instance", v.instances, 1);
    }
    // vertex step after the parameter words, the vertices after it, then the index regions
    const uint64_t base = 0x80000, in_off = gs::kParamWords * 4, vtx_off = in_off + prims * c.instances * 3 * 2 * 16;
    const uint64_t idx_off = vtx_off + threads * 4 * 3 * 16;
    const uint8_t* mem = sim.mem[kVramVa].data() + base;
    uint32_t bad_v = 0, bad_i = 0;
    for (uint32_t t = 0; t < threads; ++t) {
        const uint32_t q = t % 2, p = t / 2 % prims, i = t / 2 / prims;
        const uint32_t want_idx[8] = {t * 4 + 1, t * 4 + 2, t * 4 + 3, 0, t * 4 + 4, 0, 0, 0};
        for (uint32_t e = 0; e < slots; ++e) {
            uint32_t w;
            std::memcpy(&w, mem + idx_off + (t * slots + e) * 4, 4);
            bad_i += w != want_idx[e];
        }
        for (uint32_t n = 0; n < 4; ++n) {
            const uint32_t vid = so_index(rp.p[p][n % 3]);
            uint32_t want[12] = {};
            static const float kAdd[4] = {0.5f, 1.0f, 2.0f, 4.0f};
            for (uint32_t e = 0; e < 4; ++e) want[e] = std::bit_cast<uint32_t>(std::bit_cast<float>(so_a0(vid, e)) + kAdd[e]);
            want[4] = vid, want[5] = i, want[6] = so_a1(i, 0), want[7] = so_a1(i, 1), want[8] = p, want[9] = q;
            want[10] = sword;
            for (uint32_t e = 0; e < 11; ++e) {
                uint32_t w;
                std::memcpy(&w, mem + vtx_off + ((t * 4 + n) * 3) * 16 + e * 4, 4);
                bad_v += w != want[e];
            }
        }
    }
    check_eq("geometry vertices", bad_v, 0);
    check_eq("index regions", bad_i, 0);
    // memory back once the draw passed, not when the compute steps before it did
    g_so_waits = 1;
    check("second geometry draw", dev.pipe_draw(&dev, st, d));
    dev.hw_flush(&dev);
    check_eq("memory kept while its draw runs", g_gs_gives, 0);
    g_so_waits = 100;
    dev.hw_wait_idle(&dev);
    check_eq("memory given back", g_gs_gives, 2);
    // under rasterizer discard only the compute submission dates the memory: given back at the next one
    st.rs.flags |= abi::kPipeRsDiscard;
    check("discarded geometry draw", dev.pipe_draw(&dev, st, d));
    dev.hw_flush(&dev);
    g_so_waits = 1000;
    check("second discarded geometry draw", dev.pipe_draw(&dev, st, d));
    dev.hw_flush(&dev);
    check_eq("discarded draw's memory back after its compute submission", g_gs_gives, 3);
    dev.hw_wait_idle(&dev);
    st.rs.flags &= ~abi::kPipeRsDiscard;
    // a primitive query: the shader fixes one triangle per invocation, counted at once
    pp::Query* q = dev.pipe_query_create(&dev, abi::PipeQueryType::kPrimsGenerated, 0);
    uint64_t qv = 0;
    st.count_prims = true;
    check("geometry draw with a primitive query", q && dev.pipe_query_begin(&dev, q) && dev.pipe_draw_supported(&dev, st, d) &&
                                                     dev.pipe_draw(&dev, st, d) && dev.pipe_query_end(&dev, q));
    check("fixed primitive count ready", q && dev.pipe_query_result(&dev, q, false, qv) == fb::QueryState::kReady);
    check_eq("geometry primitives generated", qv, threads);
    st.count_prims = false;
    if (q) dev.pipe_query_destroy(&dev, q);
    dev.hw_wait_idle(&dev);
    // gl_Layer = invocation id into a layered RGBA32F array: the draw's vertex shader writes it to the layer slot
    {
        sh::Module lm = gs_hooks_module();
        const uint32_t ol = lm.output(sh::Sem::kLayer, 0, 0x1);
        uint32_t iid = 0;
        for (uint32_t k = 0; k < lm.inputs.size(); ++k)
            if (lm.inputs[k].sem == sh::Sem::kInvocationId) iid = k;
        sh::Module lg;
        lg.copy_header(lm);
        for (const sh::Inst& in : lm.code) {
            if (in.op == Op::kEmit) {
                sh::Src r = sh::isrc(iid, sh::swz_rep(0));
                r.buf = 0;
                lg.emit(Op::kMov, O(ol, 0x1), r);
            }
            lg.code.push(in);
        }
        pp::Shader* lgh = dev.pipe_shader_create(&dev, lg);
        layout::Layout tl;
        check("layered geometry target", lgh && enc::tex_layout(abi::PipeFmt::kR32G32B32A32Float, abi::PipeTexTarget::k2DArray, kW, kH, 2, 1, 1, tl));
        const pp::Surface keep = st.color[0];
        pp::Surface& t0 = st.color[0];
        t0 = pp::Surface{};
        t0.mem = {0x40000, tl.size}, t0.width = t0.tex_width = kW, t0.height = t0.tex_height = kH;
        t0.fmt = abi::PipeFmt::kR32G32B32A32Float, t0.levels = 1, t0.target = abi::PipeTexTarget::k2DArray;
        t0.depth = 2, t0.layers = 2;
        st.gs = lgh, st.gs_ir = &lg;
        const size_t s0 = g_so_subs.size(), r0 = be.subs.size();
        check("layered geometry draw", lgh && dev.pipe_draw_supported(&dev, st, d) && dev.pipe_draw(&dev, st, d));
        dev.hw_flush(&dev);
        if (g_so_subs.size() > s0 && be.subs.size() > r0) {
            agxsim::Machine ls;
            map_memory(fx.mock, ls);
            check("layered steps run", run_cdm(fx.mock, g_so_subs[s0].cdm, ls));
            Vdm v;
            const uint8_t* stream = fx.mock.at(be.subs[r0].w.vdm, 8);
            if (stream) decode_draw(stream, v);
            const uint8_t* pw = stream ? fx.mock.at(v.ppp, v.ppp_words * 4) : nullptr;
            check("geometry layer output select", pw && (decode_ppp(pw).osel >> 19 & 3) == 3);
            const Usc vu = decode_usc(fx.mock, kUscBase + v.vs_pipeline);
            ls.lanes = 8;
            load_uniforms(fx.mock, vu, ls);
            // thread t's vertices from index t maxv + 1 on: threads 0 and 1 are invocations 0 and 1
            for (uint32_t l = 0; l < 8; ++l) ls.s32(2 * kVsVertexIdReg, l, l + 1), ls.s32(2 * kVsInstanceIdReg, l, 0);
            const bool ran = ls.run(code_at(fx.mock, kUscBase + vu.code));
            check("layered draw vertex shader runs", ran);
            if (!ran) std::printf("  sim: %s\n", ls.err.c_str());
            uint32_t bad = 0;
            for (uint32_t l = 0; ran && l < 8; ++l) bad += !ls.vary[l].count(16) || ls.vary[l][16] != l / 4;
            check_eq("geometry layers", bad, 0);
        } else {
            check("layered geometry submissions", false);
        }
        g_so_waits = 1000;
        dev.hw_wait_idle(&dev);
        t0 = keep;
        st.gs = gsh, st.gs_ir = &gsm;
        if (lgh) dev.pipe_shader_destroy(&dev, lgh);
    }
    // declined: another input topology
    d.prim = abi::PipePrim::kLines;
    check("lines into a triangle shader declined", !dev.pipe_draw_supported(&dev, st, d));
    dev.pipe_shader_destroy(&dev, gsh);
    st.gs = nullptr, st.gs_ir = nullptr;
    enc::shader_destroy(fx.g, vs);
    g_be = nullptr;
}

// Geometry shaders with stream output and primitive queries through the hooks: the capture step after the compute
// step, its primitives against the shader's strips in thread order; counts fixed by the shader at once, others read
// after a wait (stream output) or once the draw passed (a query alone). The backend's wait runs the compute submissions
// on the simulator into mock memory.
Mock* g_gs_mock = nullptr;
size_t g_gs_ran = 0;
void gs_run_pending() {
    agxsim::Machine sim;
    map_memory(*g_gs_mock, sim);
    for (; g_gs_ran < g_so_subs.size(); ++g_gs_ran)
        if (!run_cdm(*g_gs_mock, g_so_subs[g_gs_ran].cdm, sim)) check("geometry steps run", false);
    std::memcpy(g_gs_mock->vram.data(), sim.mem[kVramVa].data(), g_gs_mock->vram.size());
}

// A strip of two triangles from vertices 0 1 2 0, then with dynamic another triangle on odd primitives
sh::Module gs_capture_module(bool dynamic) {
    sh::Module m;
    m.stage = sh::Stage::kGeometry;
    m.gs_in = sh::GsPrim::kTriangles, m.gs_out = sh::GsPrim::kTriangles, m.gs_max_vertices = 7, m.gs_invocations = 2;
    const uint32_t pos = m.input(sh::Sem::kPosition), g0 = m.input(sh::Sem::kGeneric, 0);
    const uint32_t pid = m.input(sh::Sem::kPrimitiveId), iid = m.input(sh::Sem::kInvocationId);
    const uint32_t op = m.output(sh::Sem::kPosition), og = m.output(sh::Sem::kGeneric, 0), oi = m.output(sh::Sem::kGeneric, 1, 0x3);
    const uint32_t k = m.imm_f(0.5f, 1.0f, 2.0f, 4.0f), t = m.temp();
    auto vin = [](uint32_t i, uint16_t v, uint8_t sw = sh::kSwzId) {
        sh::Src r = sh::isrc(i, sw);
        r.buf = v;
        return r;
    };
    for (uint16_t v = 0; v < 7; ++v) {
        if (v == 4) {
            if (!dynamic) break;
            m.emit(Op::kAnd, D(t, 0x1), vin(pid, 0, sh::swz_rep(0)), sh::msrc(m.imm_u(1, 1, 1, 1)));
            m.emit(Op::kIf, {}, R(t, sh::swz_rep(0)));
            m.emit(Op::kEndPrim);
        }
        m.emit(Op::kAdd, O(op), vin(pos, v % 3), sh::msrc(k));
        m.emit(Op::kMov, O(og), vin(g0, v % 3));
        m.emit(Op::kMov, O(oi, 0x1), vin(pid, 0, sh::swz_rep(0)));
        m.emit(Op::kMov, O(oi, 0x2), vin(iid, 0, sh::swz_rep(0)));
        m.emit(Op::kEmit);
    }
    if (dynamic) m.emit(Op::kEndIf);
    return m;
}

void t_gs_capture() {
    Fixture fx;
    FakeBackend be;
    g_be = &be;
    g_gs_mock = &fx.mock, g_gs_ran = 0;
    g_so_subs.clear(), g_so_order.clear(), g_so_waits = 0, g_gs_next = 0x80000, g_gs_gives = 0;
    Backend b;
    b.gpu = fx.g;
    b.submit = [](void*, const enc::Pass&, const enc::PassWords& w, uint64_t& seq) {
        g_be->subs.push_back({w, false});
        g_so_order += 'r';
        seq = g_be->subs.size() + g_so_subs.size();
        return true;
    };
    b.submit_compute = [](void*, const enc::ComputePass& p, uint64_t& seq) {
        g_so_subs.push_back(p);
        g_so_order += 'c';
        seq = g_be->subs.size() + g_so_subs.size();
        return true;
    };
    b.passed = [](void*, uint64_t seq) { return seq <= g_so_waits; };
    b.wait = [](void*, uint64_t seq) {
        g_so_waits = std::max<uint32_t>(g_so_waits, uint32_t(seq));
        gs_run_pending();
    };
    b.cpu = [](void*, uint64_t vram) { return g_fx_vram + vram; };
    b.mem_take = [](void*, uint64_t bytes, uint64_t& off, uint8_t*& cpu) {
        off = g_gs_next, g_gs_next += (bytes + 255) & ~uint64_t{255}, cpu = g_fx_vram + off;
        std::memset(cpu, 0xa5, bytes);
        return true;
    };
    b.mem_give = [](void*, uint64_t) { ++g_gs_gives; };
    b.losses = [](void*) { return g_be->lost; };
    b.sample_counts = 1;
    g_fx_vram = fx.mock.vram.data();
    fb::FbDev dev{};
    check("hooks attach", attach_pipe(dev, b));
    pp::State& st = *fx.st;
    sh::Module vsm = so_vs();
    enc::Shader* vs = enc::shader_create(vsm);
    st.vs = reinterpret_cast<pp::Shader*>(vs), st.vs_ir = &vsm;
    SoCase c{abi::PipePrim::kTriangleStrip, false, 0, 6, 2, 2, 0, 0, kSoVerts};
    RefPrims rp = ref_prims(c.prim, c.ff, c.count);
    const uint32_t prims = static_cast<uint32_t>(rp.p.size()), threads = prims * 2 * c.instances;
    pp::Draw d;
    d.prim = c.prim, d.indexed = true, d.count = c.count, d.instances = c.instances;
    // buffer 0: position at 0, Generic 1 .xy at 16, stride 24; buffer 1: Generic 0 .y at 4, stride 12
    static const pp::StreamDecl kDecls[] = {
        {sh::Sem::kPosition, 0, 0, 4, 0, 0, 0}, {sh::Sem::kGeneric, 1, 0, 2, 0, 16, 0}, {sh::Sem::kGeneric, 0, 1, 1, 1, 4, 0}};
    constexpr uint32_t kS0 = 24, kS1 = 12, kDone = 3;
    // the vertex the shader emits n-th in thread t
    auto vertex = [&](uint32_t t, uint32_t n, uint32_t* w) {
        const uint32_t q = t % 2, p = t / 2 % prims, i = t / 2 / prims, vid = so_index(rp.p[p][n % 3]);
        static const float kAdd[4] = {0.5f, 1.0f, 2.0f, 4.0f};
        for (uint32_t e = 0; e < 4; ++e) w[e] = std::bit_cast<uint32_t>(std::bit_cast<float>(so_a0(vid, e)) + kAdd[e]);
        w[4] = vid, w[5] = i, w[6] = so_a1(i, 0), w[7] = so_a1(i, 1), w[8] = p, w[9] = q;
    };
    for (int dyn = 0; dyn < 3; ++dyn) {
        const bool dynamic = dyn != 0, capture = dyn != 2;
        c.ff = dyn == 1; // the strip's odd triangle in the order of the provoking vertex
        rp = ref_prims(c.prim, c.ff, c.count);
        so_setup(fx, st, c);
        st.so.nbuf = capture ? 2 : 0, st.so.ndecl = 3, st.so.decl = kDecls;
        st.so.buf[0].mem = {kSoBuf0, 7 * 3 * kS0}, st.so.buf[0].stride = kS0; // room for 6 after the 3 written
        st.so.buf[1].mem = {kSoBuf1, kSoVerts * kS1}, st.so.buf[1].stride = kS1;
        st.so.vertices[0] = kDone;
        std::memset(fx.mock.vram.data() + kSoBuf0, 0xee, 7 * 3 * kS0 + 64);
        sh::Module gsm = gs_capture_module(dynamic);
        pp::Shader* gsh = dev.pipe_shader_create(&dev, gsm);
        check("geometry shader created", gsh);
        if (!gsh) return;
        st.gs = gsh, st.gs_ir = &gsm;
        pp::Query* gen = dev.pipe_query_create(&dev, abi::PipeQueryType::kPrimsGenerated, 0);
        pp::Query* wr = dev.pipe_query_create(&dev, abi::PipeQueryType::kPrimsWritten, 0);
        st.count_prims = true;
        g_so_order.clear();
        const size_t subs0 = g_so_subs.size();
        g_so_waits = uint32_t(g_be->subs.size() + g_so_subs.size()); // the earlier cases passed
        check("capture draw supported", dev.pipe_draw_supported(&dev, st, d));
        check("capture draw", dev.pipe_query_begin(&dev, gen) && dev.pipe_query_begin(&dev, wr) && dev.pipe_draw(&dev, st, d) &&
                                  dev.pipe_query_end(&dev, gen) && dev.pipe_query_end(&dev, wr));
        dev.hw_flush(&dev);
        // the shader's triangles in thread order: thread, emitted vertices (sw_pipe_geom.cc emit())
        std::vector<std::array<uint32_t, 4>> want;
        for (uint32_t t = 0; t < threads; ++t) {
            want.push_back({t, 0, 1, 2});
            want.push_back(c.ff ? std::array<uint32_t, 4>{t, 1, 3, 2} : std::array<uint32_t, 4>{t, 2, 1, 3});
            if (dynamic && (t / 2 % prims) & 1) want.push_back({t, 4, 5, 6});
        }
        const uint32_t room = 6, written = capture ? std::min<uint32_t>(uint32_t(want.size()), room) : 0;
        uint64_t vg = 0, vw = 0;
        const bool pending = dyn == 2 && dev.pipe_query_result(&dev, gen, false, vg) == fb::QueryState::kPending;
        check(dyn == 2 ? "counts from memory wait for the draw" : "counts at once", dyn == 2 ? pending :
              dev.pipe_query_result(&dev, gen, false, vg) == fb::QueryState::kReady);
        check("generated", dev.pipe_query_result(&dev, gen, true, vg) == fb::QueryState::kReady && vg == want.size());
        check("written", dev.pipe_query_result(&dev, wr, false, vw) == fb::QueryState::kReady && vw == written);
        if (vg != want.size() || vw != written) std::printf("  case %d: generated %llu written %llu\n", dyn, (unsigned long long)vg, (unsigned long long)vw);
        check_eq("position advanced", st.so.vertices[0], capture ? kDone + 3 * written : kDone);
        check(dyn == 1 ? "steps, the wait, capture and draw" : capture ? "steps and capture, then the draw" : "steps, then the draw",
              g_so_order == (dyn == 1 ? "ccr" : "cr"));
        if (g_so_order != (dyn == 1 ? "ccr" : "cr")) std::printf("  case %d: order %s\n", dyn, g_so_order.c_str());
        g_so_waits = 1000;
        gs_run_pending();
        if (capture) {
            uint32_t launches = 0;
            for (size_t k = subs0; k < g_so_subs.size(); ++k) {
                agxsim::Machine sim;
                map_memory(fx.mock, sim);
                uint32_t n = 0;
                (void)run_cdm(fx.mock, g_so_subs[k].cdm, sim, &n); // already applied; counts the launches
                launches += n;
            }
            check_eq("vertex, geometry and capture launches", launches, 3);
            uint32_t bad = 0;
            const uint8_t* m0 = fx.mock.vram.data() + kSoBuf0;
            const uint8_t* m1 = fx.mock.vram.data() + kSoBuf1;
            for (uint32_t g = 0; g < written; ++g)
                for (uint32_t j = 0; j < 3; ++j) {
                    uint32_t w[10];
                    vertex(want[g][0], want[g][1 + j], w);
                    const uint32_t vi = kDone + 3 * g + j;
                    uint32_t got[6], g1;
                    std::memcpy(got, m0 + vi * kS0, 24), std::memcpy(&g1, m1 + vi * kS1 + 4, 4);
                    for (uint32_t e = 0; e < 4; ++e) bad += got[e] != w[e];
                    bad += got[4] != w[8] || got[5] != w[9] || g1 != w[5];
                }
            for (uint32_t k = (kDone + 3 * written) * kS0; k < 7 * 3 * kS0 + 64; ++k) bad += m0[k] != 0xee;
            check_eq("captured geometry primitives", bad, 0);
            if (bad) std::printf("  case %d: %u words differ\n", dyn, bad);
        }
        st.count_prims = false;
        dev.pipe_query_destroy(&dev, gen), dev.pipe_query_destroy(&dev, wr);
        dev.hw_wait_idle(&dev);
        dev.pipe_shader_destroy(&dev, gsh);
        st.gs = nullptr, st.gs_ir = nullptr;
    }
    // adjacency input takes adjacency draws only
    sh::Module adj;
    adj.stage = sh::Stage::kGeometry;
    adj.gs_in = sh::GsPrim::kTrianglesAdj, adj.gs_out = sh::GsPrim::kPoints, adj.gs_max_vertices = 1;
    const uint32_t ap = adj.input(sh::Sem::kPosition), ao = adj.output(sh::Sem::kPosition);
    sh::Src a5 = sh::isrc(ap);
    a5.buf = 5;
    adj.emit(Op::kMov, O(ao), a5);
    adj.emit(Op::kEmit);
    st.so = pp::StreamOut{};
    pp::Shader* ash = dev.pipe_shader_create(&dev, adj);
    st.gs = ash, st.gs_ir = &adj;
    d.prim = abi::PipePrim::kTriangleStripAdj, d.count = 12;
    check("adjacency input with a strip with adjacency", ash && dev.pipe_draw_supported(&dev, st, d));
    d.prim = abi::PipePrim::kTriangles;
    check("adjacency input with triangles declined", ash && !dev.pipe_draw_supported(&dev, st, d));
    if (ash) dev.pipe_shader_destroy(&dev, ash);
    st.gs = nullptr, st.gs_ir = nullptr;
    enc::shader_destroy(fx.g, vs);
    g_be = nullptr, g_gs_mock = nullptr;
}

void t_queries() {
    Fixture fx;
    FakeBackend be;
    g_be = &be;
    Backend b;
    b.gpu = fx.g;
    b.submit = [](void*, const enc::Pass&, const enc::PassWords& w, uint64_t& seq) {
        g_be->subs.push_back({w, false});
        seq = g_be->subs.size();
        return true;
    };
    b.passed = [](void*, uint64_t seq) { return !seq || g_be->subs[seq - 1].done; };
    b.wait = [](void*, uint64_t seq) {
        for (uint64_t i = 0; i < seq; ++i) g_be->run(i);
    };
    b.cpu = [](void*, uint64_t vram) { return g_fx_vram + vram; };
    b.mem_take = [](void*, uint64_t bytes, uint64_t& off, uint8_t*& cpu) {
        off = g_be->next_off, g_be->next_off += bytes, ++g_be->takes;
        cpu = (g_be->chunks[off] = std::vector<uint8_t>(bytes, 0xa5)).data(); // stale data: zeroing is the driver's
        return true;
    };
    b.mem_give = [](void*, uint64_t off) { g_be->gives += g_be->chunks.erase(off) ? 1 : 0; };
    b.losses = [](void*) { return g_be->lost; };
    b.submit_compute = [](void*, const enc::ComputePass&, uint64_t& seq) { return seq = g_be->subs.size(), true; }; // as driver.cc
    b.stamp_take = [](void*, uint64_t bytes, uint64_t& va, uint8_t*& cpu) {
        va = g_be->next_fw, g_be->next_fw += bytes;
        return (cpu = (g_be->fw[va] = std::vector<uint8_t>(bytes, 0)).data()) != nullptr;
    };
    b.stamp_give = [](void*, uint64_t va, uint64_t) { g_be->fw.erase(va); };
    b.now = [](void*) { return uint64_t{1}; };
    b.sample_counts = 1 | 2 | 4 | 8;
    g_fx_vram = fx.mock.vram.data();
    fb::FbDev dev{};
    check("hooks attach", attach_pipe(dev, b) && dev.pipe_query_create && dev.pipe_query_result);
    abi::PipeCaps caps{};
    dev.pipe_caps(&dev, caps);
    // AGX_CAPS_OUT=file: the caps for gl_glsl_test caps (tests/host/run_tests.sh)
    if (const char* out = std::getenv("AGX_CAPS_OUT")) {
        abi::PipeCaps fc = caps;
        if (dev.pipe_tex_views) fc.features |= abi::kPipeFeatTexView; // as gpu-srv reports it
        check("caps written", write_caps_file(out, fc, [&](abi::PipeFmt f) { return dev.pipe_fmt_caps(&dev, f); }));
    }
    check_eq("samples bits", caps.samples_bits, 64);
    check_eq("timer bits", caps.timer_bits, 64);
    check_eq("sample counts of the GPU the encoder supports", caps.sample_counts, 1 | 2 | 4);
    constexpr uint32_t kTargets = abi::kPipeFeatTex3d | abi::kPipeFeatTexCube | abi::kPipeFeatTexArray |
                                  abi::kPipeFeatTexCubeArray | abi::kPipeFeatCubeFaces | abi::kPipeFeatShadow |
                                  abi::kPipeFeatDepthClamp;
    check_eq("texture targets, shadow, seamful cubes, depth clamp", caps.features & kTargets, kTargets);
    constexpr uint32_t kGl30 = abi::kPipeFeatInteger | abi::kPipeFeatFmtWide | abi::kPipeFeatTexFloat |
                               abi::kPipeFeatDepthFloat | abi::kPipeFeatTexRgtc;
    check_eq("GL 3.0 formats", caps.features & kGl30, kGl30);
    check_eq("transform feedback and compute", caps.features & (abi::kPipeFeatStreamOut | abi::kPipeFeatCompute),
             abi::kPipeFeatStreamOut | abi::kPipeFeatCompute);
    check_eq("gathers", caps.max_gather_comps, 4);
    check_eq("buffer textures (agx_nir_texture.h:15-18)", caps.max_texel_buffer, kTexBufMax);
    check_eq("RGB9E5 sampled, not rendered", dev.pipe_fmt_caps(&dev, abi::PipeFmt::kR9G9B9E5Float) & (abi::kFmtCapRender | abi::kFmtCapFilter),
             abi::kFmtCapFilter);
    check_eq("integer targets unfiltered", dev.pipe_fmt_caps(&dev, abi::PipeFmt::kR16G16Sint) & (abi::kFmtCapRender | abi::kFmtCapFilter),
             abi::kFmtCapRender);
    check("float targets filtered", (dev.pipe_fmt_caps(&dev, abi::PipeFmt::kR32G32B32A32Float) & abi::kFmtCapFilter) &&
                                       (dev.pipe_fmt_caps(&dev, abi::PipeFmt::kZ32FloatS8X24Uint) & abi::kFmtCapRender));
    pp::State& st = *fx.st;
    pp::Draw d;
    d.count = 3;
    auto draw = [&](pp::Query* q) {
        st.count_samples = q != nullptr;
        check("query draw", dev.pipe_draw(&dev, st, d));
    };
    auto result = [&](pp::Query* q, bool wait, uint64_t& v) { return dev.pipe_query_result(&dev, q, wait, v); };
    using QT = abi::PipeQueryType;
    check("other streams declined", !dev.pipe_query_create(&dev, QT::kTimeElapsed, 1) &&
                                        !dev.pipe_query_create(&dev, QT::kSamplesPassed, 1));
    pp::Query* q1 = dev.pipe_query_create(&dev, QT::kSamplesPassed, 0);
    pp::Query* q2 = dev.pipe_query_create(&dev, QT::kSamplesPassed, 0);
    // Two queries in one pass, a draw between them uncounted: slots 0 and 1
    check("begin 1", dev.pipe_query_begin(&dev, q1));
    check("second samples query refused", !dev.pipe_query_begin(&dev, q2));
    draw(q1), draw(q1);
    check("end 1", dev.pipe_query_end(&dev, q1));
    draw(nullptr);
    check("begin 2", dev.pipe_query_begin(&dev, q2));
    draw(q2);
    check("end 2", dev.pipe_query_end(&dev, q2));
    uint64_t v = 0;
    check("pending until the pass ran", result(q1, false, v) == fb::QueryState::kPending && be.subs.size() == 1);
    check_eq("one pass, two slots", be.subs[0].w.oq_slots, 2);
    be.run(0);
    check("query 1 ready", result(q1, false, v) == fb::QueryState::kReady);
    check_eq("query 1 value", v, FakeBackend::count(0, 0));
    check("query 2 ready", result(q2, false, v) == fb::QueryState::kReady);
    check_eq("query 2 value", v, FakeBackend::count(0, 1));
    // Across passes, the begin in an open pass after an uncounted draw and the end before the next pass
    draw(nullptr);
    check("begin spanning", dev.pipe_query_begin(&dev, q1));
    draw(q1);
    dev.hw_flush(&dev);
    draw(q1);
    check("end spanning", dev.pipe_query_end(&dev, q1));
    check("waited result", result(q1, true, v) == fb::QueryState::kReady);
    check_eq("spanning value adds", v, FakeBackend::count(0, 0) + FakeBackend::count(1, 0) + FakeBackend::count(2, 0));
    uint64_t total1 = v;
    // Begun after another query's slot, open across a pass end: the next pass counts from its first slot
    pp::Query* q3 = dev.pipe_query_create(&dev, QT::kSamplesPassed, 0);
    check("q3", dev.pipe_query_begin(&dev, q3));
    draw(q3);
    check("q3 end", dev.pipe_query_end(&dev, q3));
    check("begin after a slot", dev.pipe_query_begin(&dev, q1));
    draw(q1);
    const size_t pa = be.subs.size();
    dev.hw_flush(&dev);
    draw(q1);
    check("end after a slot", dev.pipe_query_end(&dev, q1));
    check("result after a slot", result(q1, true, v) == fb::QueryState::kReady);
    total1 += FakeBackend::count(pa, 1) + FakeBackend::count(pa + 1, 0);
    check_eq("open across a pass end", v, total1);
    check("q3 result", result(q3, false, v) == fb::QueryState::kReady && v == FakeBackend::count(pa, 0));
    dev.pipe_query_destroy(&dev, q3);
    // Fence: available once the work before its end passed
    pp::Query* f = dev.pipe_query_create(&dev, QT::kFence, 0);
    draw(nullptr);
    check("fence", dev.pipe_query_begin(&dev, f) && dev.pipe_query_end(&dev, f));
    check("fence pending", result(f, false, v) == fb::QueryState::kPending);
    be.run(be.subs.size() - 1);
    check("fence ready", result(f, false, v) == fb::QueryState::kReady && v == 1);
    // A reset between begin and the result loses it
    check("lost begin", dev.pipe_query_begin(&dev, q2));
    draw(q2);
    check("lost end", dev.pipe_query_end(&dev, q2));
    dev.hw_flush(&dev);
    ++be.lost;
    check("lost", result(q2, true, v) == fb::QueryState::kLost);
    // Destroyed while its pass is queued, then many passes: the slot memory is reused
    check("destroy begin", dev.pipe_query_begin(&dev, q2));
    draw(q2);
    check("destroy end", dev.pipe_query_end(&dev, q2));
    dev.hw_flush(&dev);
    dev.pipe_query_destroy(&dev, q2);
    for (int i = 0; i < 40; ++i) {
        check("loop begin", dev.pipe_query_begin(&dev, q1));
        for (int k = 0; k <= i % 3; ++k) {
            draw(q1);
            dev.hw_flush(&dev);
            total1 += FakeBackend::count(be.subs.size() - 1, 0);
        }
        check("loop end", dev.pipe_query_end(&dev, q1));
        check("loop result", result(q1, true, v) == fb::QueryState::kReady);
        check_eq("loop value", v, total1);
    }
    check_eq("one chunk of slot memory", be.takes, 1);
    dev.pipe_query_destroy(&dev, q1);
    dev.pipe_query_destroy(&dev, f);
    // A scaled blit takes the draw path and caches its programs; attaching another backend frees them
    pp::Surface src = st.color[0], dst = st.color[0];
    src.mem.vram = 0x200000, dst.mem.vram = 0x300000;
    pp::Blit bl;
    bl.mask = abi::kPipeBlitColor, bl.filter = abi::PipeFilter::kNearest;
    bl.src[2] = static_cast<int32_t>(src.width / 2), bl.src[3] = static_cast<int32_t>(src.height / 2);
    bl.dst[2] = static_cast<int32_t>(dst.width), bl.dst[3] = static_cast<int32_t>(dst.height);
    bl.clip = {0, 0, dst.width, dst.height};
    const size_t subs = be.subs.size();
    const int allocs = fx.mock.code_allocs;
    check("scaled blit through the hook", dev.pipe_blit_region(&dev, dst, src, bl) && be.subs.size() == subs + 1);
    check("blit programs made", fx.mock.code_allocs > allocs);
    check("blit programs cached", dev.pipe_blit_region(&dev, dst, src, bl) && fx.mock.code_allocs == allocs + 2);
    const int frees = fx.mock.code_frees;
    check("same backend keeps them", attach_pipe(dev, b) && fx.mock.code_frees == frees);
    Mock other;
    Backend b2 = b;
    b2.gpu = other.gpu();
    check("reattach", attach_pipe(dev, b2));
    check_eq("blit programs freed with the old backend", fx.mock.code_frees - frees, 2);
    g_be = nullptr;
}

// Timer queries: firmware stamps of the submissions in an interval (earliest start to latest end), timestamps
uint64_t g_now = 0;
void t_timers() {
    Fixture fx;
    FakeBackend be;
    g_be = &be;
    Backend b;
    b.gpu = fx.g;
    b.submit = [](void*, const enc::Pass&, const enc::PassWords& w, uint64_t& seq) {
        g_be->subs.push_back({w, false, w.ts_base, false});
        seq = g_be->subs.size();
        return true;
    };
    b.submit_compute = [](void*, const enc::ComputePass& p, uint64_t& seq) {
        g_be->subs.push_back({enc::PassWords{}, false, p.ts_base, true});
        seq = g_be->subs.size();
        return true;
    };
    b.passed = [](void*, uint64_t seq) { return !seq || g_be->subs[seq - 1].done; };
    b.wait = [](void*, uint64_t seq) {
        for (uint64_t i = 0; i < seq; ++i) g_be->run(i);
    };
    b.cpu = [](void*, uint64_t vram) { return g_fx_vram + vram; };
    b.mem_take = [](void*, uint64_t bytes, uint64_t& off, uint8_t*& cpu) {
        off = g_be->next_off, g_be->next_off += bytes, ++g_be->takes;
        cpu = (g_be->chunks[off] = std::vector<uint8_t>(bytes, 0xa5)).data();
        return true;
    };
    b.mem_give = [](void*, uint64_t off) { g_be->gives += g_be->chunks.erase(off) ? 1 : 0; };
    b.losses = [](void*) { return g_be->lost; };
    b.stamp_take = [](void*, uint64_t bytes, uint64_t& va, uint8_t*& cpu) {
        va = g_be->next_fw, g_be->next_fw += bytes, ++g_be->fw_takes;
        cpu = (g_be->fw[va] = std::vector<uint8_t>(bytes, 0x5a)).data();
        return true;
    };
    b.stamp_give = [](void*, uint64_t va, uint64_t) { g_be->fw_gives += g_be->fw.erase(va) ? 1 : 0; };
    g_fx_vram = fx.mock.vram.data();
    using QT = abi::PipeQueryType;
    fb::FbDev dev{};
    abi::PipeCaps caps{};
    check("hooks attach", attach_pipe(dev, b));
    dev.pipe_caps(&dev, caps);
    b.now = [](void*) { return g_now; };
    auto stamp_take = b.stamp_take;
    b.stamp_take = nullptr;
    check("hooks attach", attach_pipe(dev, b));
    dev.pipe_caps(&dev, caps);
    check("no stamp memory, no timers", !caps.timer_bits && !dev.pipe_timestamp && !dev.pipe_query_create(&dev, QT::kTimestamp, 0));
    b.stamp_take = stamp_take, b.now = nullptr;
    check("hooks attach", attach_pipe(dev, b));
    dev.pipe_caps(&dev, caps);
    check("no clock, no timers", !caps.timer_bits && !dev.pipe_timestamp && !dev.pipe_query_create(&dev, QT::kTimeElapsed, 0) &&
                                     !dev.pipe_query_create(&dev, QT::kTimestamp, 0));
    b.now = [](void*) { return g_now; };
    check("hooks attach", attach_pipe(dev, b));
    dev.pipe_caps(&dev, caps);
    g_now = 777;
    check_eq("timer bits", caps.timer_bits, 64);
    check("the clock", dev.pipe_timestamp && dev.pipe_timestamp(&dev) == 777);
    pp::State& st = *fx.st;
    pp::Draw d;
    d.count = 3;
    auto draw = [&] { check("timed draw", dev.pipe_draw(&dev, st, d)); };
    auto result = [&](pp::Query* q, bool wait, uint64_t& v) { return dev.pipe_query_result(&dev, q, wait, v); };
    draw();
    pp::Query* t = dev.pipe_query_create(&dev, QT::kTimeElapsed, 0);
    pp::Query* t2 = dev.pipe_query_create(&dev, QT::kTimeElapsed, 0);
    check("time query", t && t2);
    // The draw before the begin is submitted on its own, two passes in the interval
    check("begin", dev.pipe_query_begin(&dev, t));
    check("one interval open", !dev.pipe_query_begin(&dev, t2));
    check_eq("work before the begin submitted", be.subs.size(), 1);
    draw(), draw();
    dev.hw_flush(&dev);
    draw();
    check("end", dev.pipe_query_end(&dev, t));
    check_eq("passes", be.subs.size(), 3);
    check("stamped in firmware memory", be.fw_at(be.subs[0].ts) && be.fw_at(be.subs[1].ts) && be.fw_at(be.subs[2].ts) &&
                                            be.subs[1].ts != be.subs[2].ts);
    uint64_t v = 0;
    check("pending", result(t, false, v) == fb::QueryState::kPending);
    be.run(0), be.run(1);
    check("pending until the last pass", result(t, false, v) == fb::QueryState::kPending);
    be.run(2);
    check("ready", result(t, false, v) == fb::QueryState::kReady);
    check_eq("first start to last end", v, FakeBackend::stamp(2, 3) - FakeBackend::stamp(1, 0));
    uint64_t total = v;
    // A second interval with a dispatch adds its compute stamps
    sh::Module cm;
    cm.stage = sh::Stage::kCompute;
    cm.local_size[0] = cm.local_size[1] = cm.local_size[2] = 1;
    cm.sbuf(0, true);
    sh::Dst one;
    one.mask = 0x1;
    cm.emit(Op::kStG, one, sh::msrc(cm.imm_u(0, 0, 0, 0)), sh::msrc(cm.imm_u(0, 0, 0, 0))).unit = 0;
    enc::Shader* cs = enc::shader_create(cm);
    st.cs = reinterpret_cast<pp::Shader*>(cs), st.cs_ir = &cm;
    st.sbuf[0] = {0x7f000, 64};
    pp::Dispatch dp;
    dp.groups[0] = dp.groups[1] = dp.groups[2] = 1;
    check("begin 2", dev.pipe_query_begin(&dev, t));
    check("dispatch", dev.pipe_dispatch(&dev, st, dp));
    check("end 2", dev.pipe_query_end(&dev, t));
    check("compute submitted", be.subs.size() == 4 && be.subs[3].compute && be.subs[3].ts);
    check("waited", result(t, true, v) == fb::QueryState::kReady);
    total += FakeBackend::stamp(3, 1) - FakeBackend::stamp(3, 0);
    check_eq("intervals add", v, total);
    // No work in the interval: nothing added; stamps the firmware did not write are not counted
    check("empty interval", dev.pipe_query_begin(&dev, t) && dev.pipe_query_end(&dev, t) &&
                                result(t, false, v) == fb::QueryState::kReady && v == total);
    be.stamps = false;
    check("begin unstamped", dev.pipe_query_begin(&dev, t));
    draw();
    check("end unstamped", dev.pipe_query_end(&dev, t));
    check("unstamped", result(t, true, v) == fb::QueryState::kReady && v == total);
    be.stamps = true;
    // One pass of two without stamps (stale memory): only the other counts
    check("begin half", dev.pipe_query_begin(&dev, t));
    draw();
    dev.hw_flush(&dev);
    draw();
    check("end half", dev.pipe_query_end(&dev, t));
    const size_t h = be.subs.size() - 2;
    be.stamps = false, be.run(h), be.stamps = true;
    check("half stamped", result(t, true, v) == fb::QueryState::kReady);
    total += FakeBackend::stamp(h + 1, 3) - FakeBackend::stamp(h + 1, 0);
    check_eq("the stamped pass", v, total);
    // A samples query in the interval: slots in gpu-srv memory, stamps in firmware memory
    pp::Query* sq = dev.pipe_query_create(&dev, QT::kSamplesPassed, 0);
    check("timed samples", dev.pipe_query_begin(&dev, t) && dev.pipe_query_begin(&dev, sq));
    st.count_samples = true;
    draw();
    st.count_samples = false;
    check("timed samples end", dev.pipe_query_end(&dev, sq) && dev.pipe_query_end(&dev, t));
    check("samples ready", result(sq, true, v) == fb::QueryState::kReady && v == FakeBackend::count(be.subs.size() - 1, 0));
    check("timed samples ready", result(t, true, v) == fb::QueryState::kReady);
    total += FakeBackend::stamp(be.subs.size() - 1, 3) - FakeBackend::stamp(be.subs.size() - 1, 0);
    check_eq("timed samples value", v, total);
    dev.pipe_query_destroy(&dev, sq);
    // Many intervals: the stamp memory is reused (64 granules in a chunk)
    for (int i = 0; i < 100; ++i) {
        check("loop begin", dev.pipe_query_begin(&dev, t));
        draw();
        check("loop end", dev.pipe_query_end(&dev, t));
        check("loop result", result(t, true, v) == fb::QueryState::kReady);
        total += FakeBackend::stamp(be.subs.size() - 1, 3) - FakeBackend::stamp(be.subs.size() - 1, 0);
    }
    check_eq("loop value", v, total);
    check_eq("one chunk of stamp memory for many passes", be.fw_takes, 1);
    // Two intervals before the result
    const size_t s0 = be.subs.size();
    for (int i = 0; i < 2; ++i) {
        check("begin n", dev.pipe_query_begin(&dev, t));
        draw();
        check("end n", dev.pipe_query_end(&dev, t));
    }
    check("two intervals", result(t, true, v) == fb::QueryState::kReady);
    total += FakeBackend::stamp(s0, 3) - FakeBackend::stamp(s0, 0) + FakeBackend::stamp(s0 + 1, 3) - FakeBackend::stamp(s0 + 1, 0);
    check_eq("two intervals add", v, total);
    // Timestamps: the end stamp of the last pass, the clock when there is none or it passed unstamped
    pp::Query* ts = dev.pipe_query_create(&dev, QT::kTimestamp, 0);
    draw();
    check("timestamp", ts && dev.pipe_query_begin(&dev, ts) && dev.pipe_query_end(&dev, ts));
    const size_t last = be.subs.size() - 1;
    check("timestamp pending", result(ts, false, v) == fb::QueryState::kPending);
    be.run(last);
    check("timestamp ready", result(ts, false, v) == fb::QueryState::kReady);
    check_eq("end stamp of the pass", v, FakeBackend::stamp(last, 3));
    // two passes queued: the last one's end
    draw();
    dev.hw_flush(&dev);
    draw();
    check("timestamp of two", dev.pipe_query_begin(&dev, ts) && dev.pipe_query_end(&dev, ts));
    check("timestamp of two ready", result(ts, true, v) == fb::QueryState::kReady);
    check_eq("end stamp of the last pass", v, FakeBackend::stamp(be.subs.size() - 1, 3));
    g_now = 123456789;
    check("idle timestamp", dev.pipe_query_begin(&dev, ts) && dev.pipe_query_end(&dev, ts));
    g_now = 5;
    check("idle timestamp ready", result(ts, false, v) == fb::QueryState::kReady && v == 123456789);
    dev.pipe_query_destroy(&dev, ts);
    dev.pipe_query_destroy(&dev, t2);
    dev.pipe_query_destroy(&dev, t);
    // Without timer queries, an unstamped pass still queued: the clock once it passed
    draw();
    dev.hw_flush(&dev);
    check_eq("unstamped once no timer query is left", be.subs.back().ts, 0);
    ts = dev.pipe_query_create(&dev, QT::kTimestamp, 0);
    check("late timestamp", dev.pipe_query_begin(&dev, ts) && dev.pipe_query_end(&dev, ts));
    g_now = 999;
    check("late timestamp pending", result(ts, false, v) == fb::QueryState::kPending);
    g_now = 1001;
    check("late timestamp waits", result(ts, true, v) == fb::QueryState::kReady && v == 1001 && be.subs.back().done);
    // A reset loses them
    t = dev.pipe_query_create(&dev, QT::kTimeElapsed, 0);
    check("lost begin", dev.pipe_query_begin(&dev, t));
    draw();
    check("lost end", dev.pipe_query_end(&dev, t));
    ++be.lost;
    check("lost", result(t, true, v) == fb::QueryState::kLost);
    dev.pipe_query_destroy(&dev, t);
    // after the reset a new query works; one destroyed while its pass is queued is left out
    t = dev.pipe_query_create(&dev, QT::kTimeElapsed, 0);
    t2 = dev.pipe_query_create(&dev, QT::kTimeElapsed, 0);
    check("destroyed begin", dev.pipe_query_begin(&dev, t2));
    draw();
    check("destroyed end", dev.pipe_query_end(&dev, t2));
    dev.pipe_query_destroy(&dev, t2);
    check("after reset", dev.pipe_query_begin(&dev, t));
    draw();
    check("after reset end", dev.pipe_query_end(&dev, t));
    check("after reset ready", result(t, true, v) == fb::QueryState::kReady);
    check_eq("after reset value", v, FakeBackend::stamp(be.subs.size() - 1, 3) - FakeBackend::stamp(be.subs.size() - 1, 0));
    dev.pipe_query_destroy(&dev, t);
    dev.pipe_query_destroy(&dev, ts);
    check_eq("one chunk of stamp memory", be.fw_takes, 1);
    check_eq("one chunk of slot memory", be.takes, 1);
    st.cs = nullptr, st.cs_ir = nullptr;
    enc::shader_destroy(fx.g, cs);
    g_be = nullptr;
}

int main() {
    t_timers();
    t_queries();
    t_compressed();
    t_so_order();
    t_stream_out();
    t_so_hooks();
    t_gs_hooks();
    t_adjacency_draws();
    t_lines();
    t_gs_capture();
    t_integer();
    t_gl30_formats();
    t_draw_end_to_end(false);
    t_draw_end_to_end(true);
    t_variants_and_errors();
    t_restart_index();
    t_points();
    t_lod_bias();
    t_border();
    t_clip();
    t_cull();
    t_two_side();
    t_clamp_color();
    t_poly_stipple();
    t_point_smooth();
    t_line_modes();
    t_occlusion();
    t_alpha_coverage();
    t_multisample();
    t_srgb();
    t_storage();
    t_images();
    t_tex_buffer();
    t_dispatch();
    t_zs_texture();
    t_vertex_formats();
    t_tex_layout();
    t_targets();
    t_layer_views();
    t_load_pass();
    t_layered();
    t_zls();
    t_zs_copy();
    t_zs_layers();
    std::printf("encode_test: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
