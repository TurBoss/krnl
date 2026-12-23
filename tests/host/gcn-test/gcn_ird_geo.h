// Recorded geometry pipelines (PH_IR_DUMP pipeline records of tmp/piglit-host/ir_dump.cc) on the GFX8 emulator
// against the IR interpreter: the driver's LS, HS, TES, ES, GS and copy shader variants of the recorded modules, run
// with the driver's ring layouts on synthetic vertices; compared are the tess factors the HS writes, the TES outputs
// at the domain points and the GS vertices and primitive ends of every stream
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "core/util/sw_tess.h"
#include "gcn_emu.h"
#include <cstdarg>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace irdgeo {

namespace S = gpu::shader;
namespace I = gpu::shader::interp;

// A recorded texture binding (ir_dump.cc "TEXS"): the unit of a sampler or image, its texture without memory, the
// sampler state, or (images) the level and the slice flag
struct TexRec {
    uint32_t unit = 0;
    bool image = false;
    P::Texture tex;
    P::Sampler samp;
    uint32_t level = 0;
    bool slice = false;
};
struct Rec {
    S::Module m;
    std::vector<std::pair<uint32_t, std::vector<uint8_t>>> cb; // binding, recorded bytes
    std::vector<TexRec> tex; // samplers, then images, in the module's order (empty: recorded without)
};

inline bool read_file(const std::string& path, std::vector<uint8_t>& r) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    r.clear();
    uint8_t buf[65536];
    for (size_t k; (k = std::fread(buf, 1, sizeof buf, f)) > 0;) r.insert(r.end(), buf, buf + k);
    std::fclose(f);
    return true;
}
inline uint32_t rd32(const std::vector<uint8_t>& r, size_t at) {
    uint32_t v = 0;
    if (at + 4 <= r.size()) std::memcpy(&v, &r[at], 4);
    return v;
}
// A "KIRD" stage record
inline bool load(const std::string& path, Rec& out) {
    std::vector<uint8_t> r;
    if (!read_file(path, r) || r.size() < 12 || std::memcmp(r.data(), "KIRD", 4)) return false;
    const uint32_t wn = rd32(r, 8);
    if (r.size() < 12u + wn || !S::deserialize(&r[12], wn, out.m)) return false;
    size_t at = 12u + wn;
    const uint32_t ncb = rd32(r, at);
    at += 4;
    for (uint32_t i = 0; i < ncb; ++i) {
        const uint32_t binding = rd32(r, at), bytes = rd32(r, at + 4);
        at += 8;
        if (at + bytes > r.size()) return false;
        out.cb.push_back({binding, std::vector<uint8_t>(r.begin() + static_cast<long>(at), r.begin() + static_cast<long>(at + bytes))});
        at += bytes;
    }
    if (at + 8 > r.size() || rd32(r, at) != 0x53584554u) return true;
    const uint32_t nt = rd32(r, at + 4);
    at += 8;
    auto f32 = [&](size_t o) { float v; std::memcpy(&v, &r[o], 4); return v; };
    for (uint32_t i = 0; i < nt; ++i) {
        if (at + 4 * 15 > r.size()) return false;
        TexRec t;
        t.unit = rd32(r, at);
        P::Texture& x = t.tex;
        x.target = static_cast<abi::PipeTexTarget>(rd32(r, at + 4)), x.fmt = static_cast<P::PipeFmt>(rd32(r, at + 8));
        x.width = rd32(r, at + 12), x.height = rd32(r, at + 16), x.depth = rd32(r, at + 20), x.levels = rd32(r, at + 24);
        x.base_level = rd32(r, at + 28), x.max_level = rd32(r, at + 32);
        const uint32_t sw = rd32(r, at + 36);
        for (int k = 0; k < 4; ++k) x.swizzle[k] = static_cast<uint8_t>(sw >> (8 * k));
        x.first_layer = rd32(r, at + 40), x.layers = rd32(r, at + 44), x.samples = rd32(r, at + 48), x.driver_layout = rd32(r, at + 52) != 0;
        t.image = rd32(r, at + 56) != 0;
        at += 60;
        if (t.image) {
            if (at + 8 > r.size()) return false;
            t.level = rd32(r, at), t.slice = rd32(r, at + 4) != 0;
            at += 8;
        } else {
            if (at + 4 * 17 > r.size()) return false;
            P::Sampler& sp = t.samp;
            for (int k = 0; k < 3; ++k) sp.wrap[k] = static_cast<abi::PipeWrap>(rd32(r, at + 4 * k));
            sp.min = static_cast<abi::PipeFilter>(rd32(r, at + 12)), sp.mag = static_cast<abi::PipeFilter>(rd32(r, at + 16));
            sp.mip = static_cast<abi::PipeMipFilter>(rd32(r, at + 20));
            sp.lod_bias = f32(at + 24), sp.min_lod = f32(at + 28), sp.max_lod = f32(at + 32);
            for (int k = 0; k < 4; ++k) sp.border[k] = f32(at + 36 + 4 * k);
            sp.max_aniso = rd32(r, at + 52), sp.compare = rd32(r, at + 56), sp.unnormalized = rd32(r, at + 60) != 0;
            sp.cube_faces = rd32(r, at + 64) != 0;
            at += 68;
        }
        out.tex.push_back(t);
    }
    return true;
}

// Vertex attribute L of vertex v: small multiples of 1/8 with w 1, or for integer formats 1 or 2 (array indices
// and divisors both)
inline uint32_t attr(uint32_t v, uint32_t l, uint32_t c, bool integer) {
    if (integer) return 1u + (v + l + c) % 2u;
    return GcnEmu::u(c == 3 ? 1.0f : static_cast<float>((v * 7u + l * 3u + c * 5u) % 23u) * 0.125f - 1.375f);
}

inline uint32_t find_io(const std::vector<S::Io>& io, S::Sem sem, uint8_t index) {
    for (uint32_t i = 0; i < io.size(); ++i)
        if (io[i].sem == sem && io[i].index == index) return i;
    return ~0u;
}
template <class V> inline uint32_t find_io(const V& io, S::Sem sem, uint8_t index) {
    for (uint32_t i = 0; i < io.size(); ++i)
        if (io[i].sem == sem && io[i].index == index) return i;
    return ~0u;
}

// Machine of a recorded module with its constants
struct Ref {
    I::Program* p = nullptr;
    I::Machine m;
    const Rec* r = nullptr;
    ~Ref() { if (p) I::destroy(p); }
    bool init(const Rec& rec) {
        r = &rec, p = I::create(rec.m);
        return p && bind();
    }
    bool bind() {
        if (!m.bind(p)) return false;
        for (const auto& c : r->cb) m.set_cbuf(static_cast<uint16_t>(c.first), c.second.data(), c.second.size());
        return true;
    }
    const I::Info& info() const { return I::info(p); }
};

// Output words of a vertex: output o component c at o * 4 + c
using Vtx = std::vector<uint32_t>;

// The flat memory of a run: bump allocated from 4 KiB
struct Mem {
    std::vector<uint8_t> b = std::vector<uint8_t>(1u << 20, 0);
    uint64_t next = 0x1000;
    uint64_t alloc(uint64_t n, uint64_t align = 256) {
        next = (next + align - 1) & ~(align - 1);
        const uint64_t at = next;
        next += n;
        if (next > b.size()) b.resize((next + 0xFFFFF) & ~uint64_t{0xFFFFF}, 0);
        return at;
    }
    volatile uint32_t* p(uint64_t at) { return reinterpret_cast<volatile uint32_t*>(&b[at]); }
    void w32(uint64_t at, uint32_t v) { std::memcpy(&b[at], &v, 4); }
    uint32_t r32(uint64_t at) const { uint32_t v; std::memcpy(&v, &b[at], 4); return v; }
};

struct Run {
    const Rec *vs = nullptr, *tcs = nullptr, *tes = nullptr, *gs = nullptr;
    uint32_t icp = 3;
    uint32_t int_locs = 0; // attribute locations of integer formats
    std::string why;   // mismatch or the reason it did not run
    bool skipped = false;
    uint32_t checked = 0; // compared values
    Mem mem;
    uint64_t scratch = 0;          // scratch of the waves that run at the same time, a region per slot
    fb::gcn::GcnPipeShader* gsp = nullptr; // the geometry shader
    uint64_t esgs = 0;             // its ESGS ring
    // stream output of the draw (nbuf 0: none): the buffers, the words the interpreter's vertices give them
    P::StreamOut so;
    std::vector<P::StreamDecl> so_decl;
    std::vector<uint64_t> so_at;
    std::vector<std::vector<uint32_t>> so_want;
    uint32_t so_seq[S::kMaxVertexStreams] = {};
    const S::Module* so_m = nullptr; // whose outputs are captured

    P::State so_state() const {
        P::State st;
        st.so = so, st.so.decl = so_decl.data();
        return st;
    }
    // buffers for verts[stream] vertices of each stream, filled with 0xEE, and their raw V#s in vertex table vt
    void so_alloc(const uint32_t* verts, uint64_t vt) {
        so_at.assign(so.nbuf, 0), so_want.assign(so.nbuf, {});
        for (uint32_t b = 0; b < so.nbuf; ++b) {
            const uint32_t words = (verts[so.buf[b].stream] * so.buf[b].stride + 64u) / 4u;
            so_want[b].assign(words, 0xEEEEEEEEu);
            so_at[b] = mem.alloc(words * 4u);
            std::memset(&mem.b[so_at[b]], 0xEE, words * 4u);
        }
        so_tab(vt);
    }
    void so_tab(uint64_t vt) {
        const uint8_t swz[4] = {4, 5, 6, 7};
        for (uint32_t b = 0; b < so.nbuf; ++b)
            fb::gcn::write_vsharp(mem.p(vt + fb::gcn::kGcnVtxSoOff + b * 16u), so_at[b], 0u,
                                  static_cast<uint32_t>(so_want[b].size() * 4u), fb::gcn::kGcnBufFmt32, fb::gcn::kGcnBufNumFloat, swz);
    }
    // the next vertex of a stream: its captured components where the declarations put them; its write index
    uint32_t so_vertex(uint32_t stream, const Vtx& v) {
        const uint32_t seq = so_seq[stream]++;
        for (uint32_t k = 0; k < so_decl.size(); ++k) {
            const P::StreamDecl& d = so_decl[k];
            if (d.buffer >= so.nbuf || so.buf[d.buffer].stream != stream) continue;
            const uint32_t o = find_io(so_m->outputs, d.sem, d.index);
            if (o == ~0u) continue;
            for (uint32_t c = 0; c < d.count && d.first + c < 4u; ++c) {
                const size_t w = (size_t{seq} * so.buf[d.buffer].stride + d.offset) / 4u + c;
                if (w < so_want[d.buffer].size()) so_want[d.buffer][w] = v[o * 4u + d.first + c];
            }
        }
        return seq;
    }
    // the stream output SGPRs from ub on: config (vertex count 16-22, stream 24-25), write index, buffer offsets
    void so_sgprs(GcnEmu& e, uint32_t ub, uint32_t stream, uint32_t lanes, uint32_t widx) {
        e.s[ub] = lanes << 16 | stream << 24, e.s[ub + 1] = widx;
        for (uint32_t b = 0; b < so.nbuf; ++b) e.s[ub + 2 + b] = 0;
    }
    bool so_compare() {
        for (uint32_t b = 0; b < so.nbuf; ++b)
            for (size_t w = 0; w < so_want[b].size(); ++w) {
                const uint32_t got = mem.r32(so_at[b] + w * 4u);
                ++checked;
                if (!cgcheck::close(so_want[b][w], got))
                    return bad("stream output buffer %u word %zu: interp %08x (%g) emu %08x (%g)", b, w, so_want[b][w],
                               GcnEmu::f(so_want[b][w]), got, GcnEmu::f(got));
            }
        return true;
    }

    bool skip(const std::string& w) { return why = w, skipped = true, false; }
    bool bad(const char* fmt, ...) __attribute__((format(printf, 2, 3))) {
        char b[256];
        va_list a;
        va_start(a, fmt);
        std::vsnprintf(b, sizeof b, fmt, a);
        va_end(a);
        if (why.empty()) why = b;
        return false;
    }

    // Constant buffer table of a stage: a V# per binding (build_cbuf_table)
    uint64_t cb_table(const Rec& r) {
        const uint64_t t = mem.alloc(fb::gcn::kPipeMaxCbufs * 16u);
        for (const auto& c : r.cb) {
            if (c.first >= fb::gcn::kPipeMaxCbufs || c.second.empty()) continue;
            const uint64_t at = mem.alloc((c.second.size() + 15u) & ~size_t{15});
            std::memcpy(&mem.b[at], c.second.data(), c.second.size());
            const uint8_t swz[4] = {4, 5, 6, 7};
            fb::gcn::write_vsharp(mem.p(t + c.first * 16u), at, 0u, static_cast<uint32_t>(c.second.size()),
                                  fb::gcn::kGcnBufFmt32_32_32_32, fb::gcn::kGcnBufNumFloat, swz);
        }
        return t;
    }
    // Texture table of a stage: only the scratch V# (swizzled, ADD_TID, INDEX_STRIDE 64, 4-byte elements)
    uint64_t tex_table() {
        const uint64_t t = mem.alloc(fb::gcn::kGcnTexTableDw * 4u);
        const uint64_t at = t + fb::gcn::kGcnScratchDescDw * 4u;
        mem.w32(at, static_cast<uint32_t>(scratch)), mem.w32(at + 4, static_cast<uint32_t>(scratch >> 32) | 1u << 31);
        mem.w32(at + 8, 0xFFFFFFFFu), mem.w32(at + 12, (1u << 23) | (3u << 21) | (1u << 19));
        return t;
    }
    // A wave of shader sh; the scratch wave offset SGPR wo: the region of slot (waves running together)
    std::unique_ptr<GcnEmu> wave(const fb::gcn::GcnPipeShader* sh, uint32_t wo, std::vector<uint8_t>* lds = nullptr,
                                 uint32_t slot = 0) {
        auto e = std::make_unique<GcnEmu>();
        e->code.assign(sh->code, sh->code + sh->code_bytes / 4u);
        e->memp = &mem.b, e->mc_base = 0, e->lds = lds, e->fmt_io = cs_fmt;
        for (uint32_t& r : e->s) r = 0xBADC0DE5u;
        for (uint32_t& r : e->v) r = 0x7FBADBADu;
        e->exec = 0, e->pc = 0;
        e->s[wo] = slot * 64u * sh->scratch_lane_bytes;
        return e;
    }
    void alloc_scratch(std::initializer_list<const fb::gcn::GcnPipeShader*> l, uint32_t slots) {
        uint64_t m = 0;
        for (auto* s : l) m = s && s->scratch_lane_bytes > m ? s->scratch_lane_bytes : m;
        scratch = mem.alloc(m * 64u * slots + 64u, 4096);
    }
    // The exported value of output o of a VS-stage shader in lane l: POS0 or its parameter; false if not exported
    static bool exported(const fb::gcn::GcnPipeShader* sh, const GcnEmu& e, const S::Io& o, uint32_t c, int l, uint32_t& v) {
        uint32_t target = ~0u;
        if (o.sem == S::Sem::kPosition && o.index == 0) target = 12u;
        for (uint32_t k = 0; target == ~0u && k < sh->num_params; ++k)
            if (sh->varyings[k].sem == o.sem && sh->varyings[k].index == o.index) target = 32u + k;
        const GcnEmu::Export* x = nullptr;
        for (const GcnEmu::Export& xe : e.exports)
            if (xe.target == target) x = &xe;
        if (!x || !(x->en >> c & 1u)) return false;
        v = x->val[c][l];
        return true;
    }
    // Compares the exports of lane l with the interpreter's outputs out of module m
    bool cmp_vertex(const char* what, uint32_t id, const fb::gcn::GcnPipeShader* sh, const GcnEmu& e, int l,
                    const S::Module& m, const Vtx& want) {
        for (uint32_t o = 0; o < m.outputs.size(); ++o)
            for (uint32_t c = 0; c < 4; ++c) {
                if (!(m.outputs[o].mask >> c & 1u)) continue;
                uint32_t got;
                if (!exported(sh, e, m.outputs[o], c, l, got)) continue;
                ++checked;
                if (!cgcheck::close(want[o * 4 + c], got))
                    return bad("%s %u output %u (sem %u.%u) c%u: interp %08x (%g) emu %08x (%g)", what, id, o,
                               unsigned(m.outputs[o].sem), m.outputs[o].index, c, want[o * 4 + c],
                               GcnEmu::f(want[o * 4 + c]), got, GcnEmu::f(got));
            }
        return true;
    }

    // ---- reference: the vertex shader on the interpreter, four vertices at a time
    bool ref_vs(uint32_t nv, std::vector<Vtx>& out) {
        Ref r;
        if (!r.init(*vs)) return bad("interp vs");
        const S::Module& m = vs->m;
        out.assign(nv, Vtx(m.outputs.size() * 4u, 0));
        for (uint32_t b = 0; b < nv; b += 4) {
            const uint32_t n = nv - b < 4 ? nv - b : 4;
            for (uint32_t i = 0; i < m.inputs.size(); ++i)
                for (uint32_t l = 0; l < 4; ++l)
                    for (uint32_t c = 0; c < 4; ++c) {
                        const S::Io& in = m.inputs[i];
                        uint32_t v = 0;
                        if (in.sem == S::Sem::kVertexId) v = c ? 0u : b + l;
                        else if (in.sem == S::Sem::kGeneric) v = attr(b + l, in.index, c, int_locs >> in.index & 1u);
                        r.m.in(i)->v[c][l] = v;
                    }
            r.m.run((1u << n) - 1u, false);
            for (uint32_t l = 0; l < n; ++l)
                for (uint32_t o = 0; o < m.outputs.size(); ++o)
                    for (uint32_t c = 0; c < 4; ++c) out[b + l][o * 4 + c] = r.m.out(o)->v[c][l];
        }
        return true;
    }
    // The vertex shader's inputs on the GPU: a 32x4 buffer per attribute location, the vertex table
    uint64_t vtab_vs(uint32_t nv) {
        const uint64_t vt = mem.alloc(fb::gcn::kGcnVtxTabBytes);
        for (const S::Io& in : vs->m.inputs) {
            if (in.sem != S::Sem::kGeneric) continue;
            const uint64_t at = mem.alloc(uint64_t{nv} * 16u);
            for (uint32_t v = 0; v < nv; ++v)
                for (uint32_t c = 0; c < 4; ++c) mem.w32(at + v * 16u + c * 4u, attr(v, in.index, c, int_locs >> in.index & 1u));
            const uint8_t swz[4] = {4, 5, 6, 7};
            fb::gcn::write_vsharp(mem.p(vt + in.index * 16u), at, 16u, nv * 16u, 14u, 4u, swz); // GFX8: bytes
        }
        return vt;
    }
    bool vs_inputs_ok() {
        for (const S::Io& in : vs->m.inputs)
            if (in.sem != S::Sem::kGeneric && in.sem != S::Sem::kVertexId) return skip("vertex shader input kind");
        return true;
    }
    static bool resources(const S::Module& m) { return !m.samplers.empty() || !m.images.empty() || !m.sbufs.empty(); }

    // ---- GS input: the vertices (interpreter outputs) and, on the GPU, the ESGS ring dword offset of each
    struct EsOut {
        const S::Module* m = nullptr; // the module whose outputs the vertices hold
        std::vector<Vtx> v;
        std::vector<uint32_t> off;
    };

    bool tess(EsOut* es_out);
    bool run_vs_so();
    bool geometry(EsOut& es, const std::vector<std::vector<uint32_t>>& prims);
    bool run_gs_only();
};

// Tessellation: the patches of icp vertices through LS and HS, the TES at the domain points the interpreter's control
// shader's levels give; es_out: the TES runs as ES and its vertices feed the GS (primitives of the tessellator)
inline bool Run::tess(EsOut* es_out) {
    using namespace fb::gcn;
    GcnDev* d = g_d;
    if (!vs_inputs_ok()) return false;
    if (resources(vs->m) || resources(tcs->m) || resources(tes->m)) return skip("resources");
    P::Shader *vsh = pipe_shader_create_hook(&d->base, vs->m), *csh = pipe_shader_create_hook(&d->base, tcs->m),
              *esh = pipe_shader_create_hook(&d->base, tes->m), *gsh = nullptr;
    if (es_out) gsh = pipe_shader_create_hook(&d->base, gs->m);
    struct Free {
        GcnDev* d;
        P::Shader* s[4];
        ~Free() { for (P::Shader* x : s) if (x) pipe_shader_destroy_hook(&d->base, x); }
    } fr{d, {vsh, csh, esh, gsh}};
    if (!vsh || !csh || !esh || (es_out && !gsh))
        return bad("shader create: %s", d->base.pipe_reason ? d->base.pipe_reason : "?");
    GcnPipeShader *tcs_sh = gcn_sh(csh), *tes_sh = gcn_sh(esh);
    if (!tcs_sh->tio || !tes_sh->tio) return bad("tessellation io");
    GcnPipeShader* ls = ls_for(d, gcn_sh(vsh), *tcs_sh->tio);
    GcnPipeShader* hs = ls ? hs_for(d, tcs_sh, *tes_sh->tio) : nullptr;
    const P::State sst = so_state();
    GcnPipeShader* ts = es_out ? (gcn_sh(gsh)->gsi ? es_for(d, tes_sh, *gcn_sh(gsh)->gsi) : nullptr)
                        : so.nbuf ? vs_for_stream(d, tes_sh, sst) : tes_sh;
    if (!ls || !hs || !ts) return bad("variants: %s", d->base.pipe_reason ? d->base.pipe_reason : "?");
    TessLayout tl;
    if (!tess_layout(d, hs, icp, true, tl)) return bad("tess layout icp %u", icp);
    const uint32_t np = tl.patches, ocp = hs->hs_out_cp, wgb = gcn_offchip_wg_bytes(d);
    const uint32_t patches = np + 3u, wgs = (patches + np - 1u) / np, nv = patches * icp;

    // reference: VS, then per patch the control shader (four invocations a group, groups up to each barrier in turn)
    std::vector<Vtx> vout;
    if (!ref_vs(nv, vout)) return false;
    Ref cr, er;
    if (!cr.init(*tcs) || !er.init(*tes)) return bad("interp tcs/tes");
    const I::Info &ci = cr.info(), &ei = er.info();
    if (ci.patch_vertices != ocp) return bad("output vertices %u, hs %u", ci.patch_vertices, ocp);
    const uint32_t no = S::outer_levels(ei.domain), ni = ei.domain == S::Domain::kTriangles ? 1u : ei.domain == S::Domain::kQuads ? 2u : 0u;
    // output patch words the control shader does not write are undefined: they hold the offchip ring's fill here
    constexpr uint32_t kUnwritten = 0xCDCDCDCDu;
    std::vector<std::vector<uint32_t>> pmem(patches, std::vector<uint32_t>(I::patch_words(ci), kUnwritten));
    std::vector<gpu::tess::Patch> tp(patches);
    std::vector<std::vector<Vtx>> tout(patches);
    const uint32_t oo = I::find_output(cr.p, S::Sem::kTessOuter, 0), oi = I::find_output(cr.p, S::Sem::kTessInner, 0);
    for (uint32_t pid = 0; pid < patches; ++pid) {
        if (!cr.bind()) return bad("bind");
        for (uint32_t i = 0; i < ci.inputs; ++i) {
            const S::Io& in = I::input(cr.p, i);
            const uint32_t src = find_io(vs->m.outputs, in.sem, in.index);
            for (uint32_t k = 0; k < (S::prim_input(in.sem) ? 1u : icp); ++k)
                for (uint32_t c = 0; c < 4; ++c)
                    for (uint32_t l = 0; l < I::kLanes; ++l)
                        cr.m.in(i, k)->v[c][l] = in.sem == S::Sem::kPrimitiveId ? pid : in.sem == S::Sem::kPatchVertices ? icp
                                                 : src == ~0u ? 0u : vout[pid * icp + k][src * 4 + c];
        }
        const uint32_t groups = (ocp + I::kLanes - 1) / I::kLanes;
        auto enter = [&](uint32_t g) {
            uint32_t id[I::kLanes], lanes = 0;
            for (uint32_t l = 0; l < I::kLanes; ++l) id[l] = g * I::kLanes + l, lanes |= uint32_t{id[l] < ocp} << l;
            cr.m.set_patch(pmem[pid].data(), id, I::kLanes);
            for (uint32_t i = 0; i < ci.inputs; ++i)
                if (I::input(cr.p, i).sem == S::Sem::kInvocationId)
                    for (uint32_t l = 0; l < I::kLanes; ++l) cr.m.in(i)->v[0][l] = id[l];
            return lanes;
        };
        if (!ci.barrier || groups == 1) {
            for (uint32_t g = 0; g < groups; ++g) cr.m.run(enter(g), false);
        } else {
            std::vector<std::unique_ptr<I::Machine::Context>> ctx;
            for (uint32_t g = 0; g < groups; ++g) {
                ctx.push_back(std::make_unique<I::Machine::Context>());
                cr.m.start(enter(g), false, true);
                if (!cr.m.fork(*ctx[g])) return bad("fork");
            }
            for (bool more = true; more;) {
                more = false;
                for (uint32_t g = 0; g < groups; ++g) {
                    cr.m.swap(*ctx[g]);
                    (void)enter(g);
                    more |= !cr.m.resume();
                    cr.m.swap(*ctx[g]);
                }
            }
        }
        float outer[4] = {}, inner[2] = {};
        for (uint32_t c = 0; c < 4 && oo != ~0u; ++c) outer[c] = GcnEmu::f(pmem[pid][I::patch_word(ci, 0, oo, c)]);
        for (uint32_t c = 0; c < 2 && oi != ~0u; ++c) inner[c] = GcnEmu::f(pmem[pid][I::patch_word(ci, 0, oi, c)]);
        if (!gpu::tess::tessellate(ei.domain, ei.spacing, ei.ccw, ei.point_mode, outer, inner, tp[pid])) return bad("tessellate");
        // the evaluation shader at the patch's points
        const uint32_t n = static_cast<uint32_t>(tp[pid].points.size());
        tout[pid].assign(n, Vtx(tes->m.outputs.size() * 4u, 0));
        if (!er.bind()) return bad("bind");
        uint32_t coord = ~0u;
        for (uint32_t i = 0; i < ei.inputs; ++i) {
            const S::Io& in = I::input(er.p, i);
            if (in.sem == S::Sem::kTessCoord) { coord = i; continue; }
            if (in.sem == S::Sem::kPrimitiveId || in.sem == S::Sem::kPatchVertices) {
                for (uint32_t& w : er.m.in(i)->v[0]) w = in.sem == S::Sem::kPrimitiveId ? pid : ocp;
                continue;
            }
            const uint32_t src = I::find_output(cr.p, in.sem, in.index);
            for (uint32_t v = 0; v < (S::patch_io(in.sem) ? 1u : ei.vertices); ++v)
                for (uint32_t c = 0; c < 4; ++c)
                    for (uint32_t l = 0; l < I::kLanes; ++l)
                        er.m.in(i, v)->v[c][l] = src == ~0u || v >= ocp ? 0u : pmem[pid][I::patch_word(ci, v, src, c)];
        }
        for (uint32_t b = 0; b < n; b += I::kLanes) {
            const uint32_t k = n - b < I::kLanes ? n - b : I::kLanes;
            for (uint32_t l = 0; l < k && coord != ~0u; ++l) {
                const gpu::tess::Point& p = tp[pid].points[b + l];
                I::Reg& r = *er.m.in(coord);
                r.v[0][l] = GcnEmu::u(p.u), r.v[1][l] = GcnEmu::u(p.v);
                r.v[2][l] = GcnEmu::u(ei.domain == S::Domain::kTriangles ? 1.0f - p.u - p.v : 0.0f);
            }
            er.m.run((1u << k) - 1u, false);
            for (uint32_t l = 0; l < k; ++l)
                for (uint32_t o = 0; o < tes->m.outputs.size(); ++o)
                    for (uint32_t c = 0; c < 4; ++c) tout[pid][b + l][o * 4 + c] = er.m.out(o)->v[c][l];
        }
    }

    // GPU: memory for the tables and rings
    uint64_t pts = 0;
    for (const auto& t : tp) pts += t.points.size();
    alloc_scratch({ls, hs, ts}, (np * ocp + 63u) / 64u);
    const uint64_t vt = vtab_vs(nv), vcb = cb_table(*vs), hcb = cb_table(*tcs), ecb = cb_table(*tes);
    const uint64_t vtx_tex = tex_table(), hs_tex = tex_table(), es_tex = tex_table();
    const uint32_t tf_wg = (4u + np * (no + ni) * 4u + 15u) & ~15u;
    const uint64_t tf = mem.alloc(uint64_t{wgs} * tf_wg), oc = mem.alloc(uint64_t{wgs} * wgb);
    std::memset(&mem.b[tf], 0xCD, uint64_t{wgs} * tf_wg), std::memset(&mem.b[oc], 0xCD, uint64_t{wgs} * wgb);
    const uint64_t tt = mem.alloc(kGcnTessTabBytes), et = mem.alloc(kGcnVtxTabBytes);
    write_ring_vsharp(mem.p(tt), oc, 0u, wgs * wgb, false, 0u, GcnGen::kVi);
    write_ring_vsharp(mem.p(tt + 16), tf, 0u, wgs * tf_wg, false, 0u, GcnGen::kVi);
    write_ring_vsharp(mem.p(et + kGcnVtxTessOff), oc, 0u, wgs * wgb, false, 0u, GcnGen::kVi);
    if (so.nbuf && !es_out) {
        const uint32_t verts[S::kMaxVertexStreams] = {static_cast<uint32_t>(pts)};
        so_m = &tes->m;
        so_alloc(verts, et);
    }
    const uint32_t tub = so.nbuf && !es_out ? kGcnTesUserSgprs + 2u + so.nbuf : kGcnTesUserSgprs; // the offchip offset
    if (es_out) {
        gsp = gcn_sh(gsh);
        es_out->m = &tes->m;
        const uint64_t bytes = (pts + 64u * patches) * gcn_sh(gsh)->esgs_slots * 16u + 64u * 16u;
        esgs = mem.alloc(bytes);
        write_ring_vsharp(mem.p(et + kGcnVtxRingOff), esgs, 0u, static_cast<uint32_t>(bytes), true, 3u, GcnGen::kVi);
    }
    uint32_t es_waves = 0;
    for (uint32_t w = 0; w < wgs; ++w) {
        const uint32_t p0 = w * np, npw = patches - p0 < np ? patches - p0 : np;
        std::vector<uint8_t> lds(tl.lds ? tl.lds : 4u, 0xA5);
        // LS: the patches' vertices in order, RelAutoIndex their place in the workgroup
        const uint32_t nvw = npw * icp;
        for (uint32_t b = 0; b < nvw; b += 64u) {
            auto e = wave(ls, 7, &lds);
            e->s[0] = static_cast<uint32_t>(vt), e->s[1] = 0, e->s[2] = static_cast<uint32_t>(vcb), e->s[3] = 0;
            e->s[4] = static_cast<uint32_t>(vtx_tex), e->s[5] = 0, e->s[6] = 0;
            for (uint32_t l = 0; l < 64u && b + l < nvw; ++l)
                e->exec |= 1ull << l, e->V(0, int(l)) = p0 * icp + b + l, e->V(1, int(l)) = b + l, e->V(2, int(l)) = 0u;
            if (!e->run() || !e->done) return bad("LS: %s", e->err.c_str());
        }
        // HS: the waves of the workgroup run to each barrier together
        const uint32_t nt = npw * ocp, waves = (nt + 63u) / 64u;
        std::vector<std::unique_ptr<GcnEmu>> hw;
        for (uint32_t i = 0; i < waves; ++i) {
            auto e = wave(hs, 14, &lds, i);
            const uint32_t sg[14] = {uint32_t(tt), 0u, uint32_t(hcb), 0u, uint32_t(hs_tex), 0u, tl.hs[0], tl.hs[1], tl.hs[2],
                                     tl.hs[3], tl.hs[4], tl.hs[5], w * wgb, w * tf_wg};
            for (uint32_t k = 0; k < 14u; ++k) e->s[k] = sg[k];
            for (uint32_t l = 0; l < 64u && i * 64u + l < nt; ++l) {
                const uint32_t t = i * 64u + l;
                e->exec |= 1ull << l, e->V(0, int(l)) = p0 + t / ocp, e->V(1, int(l)) = t / ocp | (t % ocp) << 8;
            }
            hw.push_back(std::move(e));
        }
        for (bool left = true; left;) {
            uint32_t at = 0, done = 0;
            for (auto& e : hw) {
                if (!e->done && !e->cont()) return bad("HS: %s", e->err.c_str());
                at += e->at_barrier, done += e->done;
            }
            if (at && done) return bad("HS barrier not reached by every wave");
            left = done < waves;
        }
        // the TF ring: the control word of the workgroup, then each patch's factors
        if (mem.r32(tf + w * tf_wg) != 0x80000000u) return bad("TF control word %08x", mem.r32(tf + w * tf_wg));
        for (uint32_t rp = 0; rp < npw; ++rp) {
            const uint32_t pid = p0 + rp;
            for (uint32_t k = 0; k < no + ni; ++k) {
                // the TF ring holds isoline factors detail first (the IR's outer[1]), then density (outer[0])
                const uint32_t want = k < no ? (oo == ~0u ? 0u : pmem[pid][I::patch_word(ci, 0, oo, ei.domain == S::Domain::kIsolines ? 1u - k : k)])
                                             : (oi == ~0u ? 0u : pmem[pid][I::patch_word(ci, 0, oi, k - no)]);
                const uint32_t got = mem.r32(tf + w * tf_wg + 4u + (rp * (no + ni) + k) * 4u);
                if (want == kUnwritten) continue; // not written (out-of-bounds subscripts only): undefined
                ++checked;
                if (!cgcheck::close(want, got))
                    return bad("patch %u tess factor %u: interp %g emu %g", pid, k, GcnEmu::f(want), GcnEmu::f(got));
            }
            // TES: the patch's domain points, 64 a wave
            const auto& pt = tp[pid].points;
            for (uint32_t b = 0; b < pt.size(); b += 64u) {
                auto e = wave(ts, es_out ? 13 : tub + 1u);
                const uint32_t sg[10] = {uint32_t(et), 0u, uint32_t(ecb), 0u, uint32_t(es_tex), 0u, tl.tes[0], tl.tes[1], tl.tes[2], tl.tes[3]};
                for (uint32_t k = 0; k < 10u; ++k) e->s[k] = sg[k];
                e->s[tub] = w * wgb;
                if (es_out) e->s[11] = 0;
                if (so.nbuf && !es_out) {
                    const uint32_t n = pt.size() - b < 64u ? static_cast<uint32_t>(pt.size() - b) : 64u;
                    uint32_t widx = 0;
                    for (uint32_t l = 0; l < n; ++l) {
                        const uint32_t q = so_vertex(0, tout[pid][b + l]);
                        if (!l) widx = q;
                    }
                    so_sgprs(*e, kGcnTesUserSgprs, 0, n, widx);
                }
                const uint32_t es2gs = es_waves * 64u * (gsp ? gsp->esgs_slots : 0u) * 16u;
                if (es_out) e->s[12] = es2gs;
                for (uint32_t l = 0; l < 64u && b + l < pt.size(); ++l) {
                    e->exec |= 1ull << l;
                    e->V(0, int(l)) = GcnEmu::u(pt[b + l].u), e->V(1, int(l)) = GcnEmu::u(pt[b + l].v);
                    e->V(2, int(l)) = rp, e->V(3, int(l)) = pid;
                    if (es_out) es_out->off.push_back(es2gs / 4u + l);
                }
                const uint64_t lanes = e->exec;
                if (!e->run() || !e->done) return bad("TES: %s", e->err.c_str());
                ++es_waves;
                for (uint32_t l = 0; l < 64u; ++l)
                    if ((lanes >> l & 1u) && !es_out && !cmp_vertex("patch point", pid * 1000u + b + l, ts, *e, int(l), tes->m, tout[pid][b + l]))
                        return false;
            }
        }
    }
    if (so.nbuf && !es_out && !so_compare()) return false;
    if (es_out) {
        es_out->v.clear();
        std::vector<std::vector<uint32_t>> prims;
        const uint32_t nvp = ei.point_mode ? 1u : ei.domain == S::Domain::kIsolines ? 2u : 3u;
        if (gs_in_verts(gs->m.gs_in) != nvp) return skip("geometry input primitive of the tessellator");
        uint32_t base = 0;
        for (uint32_t pid = 0; pid < patches; ++pid) {
            for (const Vtx& v : tout[pid]) es_out->v.push_back(v);
            const auto& ix = tp[pid].index;
            for (uint32_t i = 0; i + nvp <= ix.size(); i += nvp) {
                std::vector<uint32_t> pr;
                for (uint32_t k = 0; k < nvp; ++k) pr.push_back(base + ix[i + k]);
                prims.push_back(pr);
            }
            base += static_cast<uint32_t>(tout[pid].size());
        }
        return geometry(*es_out, prims);
    }
    return true;
}

// A GS invocation's output of one stream: vertices and primitive ends, without ends that end no primitive
struct Tok {
    bool cut;
    Vtx v;
    uint32_t lane, n; // GPU: the GS lane and its vertex number in the stream
};
inline void norm(std::vector<Tok>& t) {
    std::vector<Tok> o;
    for (Tok& x : t)
        if (!x.cut || (!o.empty() && !o.back().cut)) o.push_back(std::move(x));
    if (!o.empty() && o.back().cut) o.pop_back();
    t = std::move(o);
}

// The geometry shader on the primitives of the ES vertices: per invocation and stream the interpreter's vertices
// and ends against the EMIT / CUT messages of the GS lane and the copy shader's exports of the GSVS ring
inline bool Run::geometry(EsOut& es, const std::vector<std::vector<uint32_t>>& prims) {
    using namespace fb::gcn;
    const S::Module& gm = gs->m;
    const GcnGsInfo& gi = *gsp->gsi;
    const P::State sst = so_state();
    GcnPipeShader* cp = so.nbuf ? vs_for_stream(g_d, gi.copy, sst, &gi) : gi.copy;
    if (!cp) return bad("copy shader stream output variant: %s", g_d->base.pipe_reason ? g_d->base.pipe_reason : "?");
    const uint32_t cwo = so.nbuf ? kGcnVsUserSgprs + 2u + so.nbuf : kGcnVsUserSgprs; // scratch wave offset
    const uint32_t nin = gs_in_verts(gm.gs_in), inv = gm.gs_invocations ? gm.gs_invocations : 1u;
    const uint32_t streams = gsp->gs_streams, maxv = gsp->gs_max_vert;
    const uint32_t lanes_total = static_cast<uint32_t>(prims.size()) * inv;
    // reference: one invocation at a time, vertices past max_vertices dropped (sw_pipe's Ctx::emit)
    std::vector<std::vector<std::vector<Tok>>> want(lanes_total, std::vector<std::vector<Tok>>(streams));
    Ref gr;
    if (!gr.init(*gs)) return bad("interp gs");
    struct Cap {
        Ref* r;
        std::vector<std::vector<Tok>>* out;
        uint32_t count, max, nout;
        bool overflow;
    } cap{&gr, nullptr, 0, gr.info().gs_max_vertices, static_cast<uint32_t>(gm.outputs.size()), false};
    auto emit = [](void* u, uint32_t lanes, bool end, uint32_t stream) {
        Cap& c = *static_cast<Cap*>(u);
        if (!(lanes & 1u)) return;
        if (stream >= c.out->size()) return void(c.overflow = true);
        if (end) return (*c.out)[stream].push_back({true, {}, 0, 0});
        if (c.count >= c.max) return;
        ++c.count;
        Vtx v(c.nout * 4u);
        for (uint32_t o = 0; o < c.nout; ++o)
            for (uint32_t k = 0; k < 4; ++k) v[o * 4 + k] = c.r->m.out(o)->v[k][0];
        (*c.out)[stream].push_back({false, std::move(v), 0, 0});
    };
    for (uint32_t p = 0; p < prims.size(); ++p)
        for (uint32_t i = 0; i < inv; ++i) {
            if (!gr.bind()) return bad("bind");
            gr.m.set_emit(emit, &cap);
            cap.out = &want[p * inv + i], cap.count = 0;
            for (uint32_t x = 0; x < gm.inputs.size(); ++x) {
                const S::Io& in = gm.inputs[x];
                const uint32_t src = find_io(es.m->outputs, in.sem, in.index);
                for (uint32_t k = 0; k < (S::prim_input(in.sem) ? 1u : nin); ++k)
                    for (uint32_t c = 0; c < 4; ++c)
                        gr.m.in(x, k)->v[c][0] = in.sem == S::Sem::kPrimitiveId ? p : in.sem == S::Sem::kInvocationId ? i
                                                 : src == ~0u ? 0u : es.v[prims[p][k]][src * 4 + c];
            }
            gr.m.run(1, false);
            for (auto& t : want[p * inv + i]) norm(t);
        }
    if (cap.overflow) return bad("interp stream out of range");
    uint32_t verts[S::kMaxVertexStreams] = {};
    for (const auto& lane : want)
        for (uint32_t st = 0; st < lane.size(); ++st)
            for (const Tok& t : lane[st]) verts[st] += !t.cut;

    // GPU: the GS waves, 64 invocations each (primitive-major), a GSVS region per wave
    const uint32_t stride = 4u * gsp->gsvs_comps * maxv, waves = (lanes_total + 63u) / 64u;
    const uint64_t region = uint64_t{stride} * 64u * streams;
    const uint64_t gsvs = mem.alloc(region * waves);
    std::memset(&mem.b[gsvs], 0xEE, region * waves);
    const uint64_t gt = mem.alloc(kGcnGsTabBytes), gcb = cb_table(*gs), gtex = tex_table(), ctex = tex_table();
    const uint64_t ccb = mem.alloc(kPipeMaxCbufs * 16u), cvt = mem.alloc(kGcnVtxTabBytes);
    write_ring_vsharp(mem.p(gt), esgs, 0u, 0x7FFFFFF0u, false, 0u, GcnGen::kVi);
    if (so.nbuf) so_m = &gm, so_alloc(verts, cvt);
    for (uint32_t k = 0; k < streams; ++k)
        write_ring_vsharp(mem.p(gt + 16u + k * 16u), gsvs + uint64_t{k} * stride * 64u, stride, 64u, true, 1u, GcnGen::kVi);
    static const uint32_t kOffVgpr[6] = {0, 1, 3, 4, 5, 6};
    for (uint32_t w = 0; w < waves; ++w) {
        auto e = wave(gsp, 9);
        e->s[0] = static_cast<uint32_t>(gt), e->s[1] = 0, e->s[2] = static_cast<uint32_t>(gcb), e->s[3] = 0;
        e->s[4] = static_cast<uint32_t>(gtex), e->s[5] = 0, e->s[6] = 0;
        e->s[7] = static_cast<uint32_t>(w * region), e->s[8] = w;
        for (uint32_t l = 0; l < 64u && w * 64u + l < lanes_total; ++l) {
            const uint32_t t = w * 64u + l, p = t / inv;
            e->exec |= 1ull << l;
            for (uint32_t k = 0; k < nin; ++k) e->V(kOffVgpr[k], int(l)) = es.off[prims[p][k]];
            e->V(2, int(l)) = p, e->V(7, int(l)) = t % inv;
        }
        const uint64_t live = e->exec;
        if (!e->run() || !e->done) return bad("GS: %s", e->err.c_str());
        // per lane and stream the EMIT / CUT messages
        std::vector<std::vector<std::vector<Tok>>> got(64, std::vector<std::vector<Tok>>(streams));
        std::vector<std::vector<uint32_t>> cnt(64, std::vector<uint32_t>(streams, 0));
        bool done = false;
        for (const GcnEmu::Msg& m : e->msgs) {
            const uint32_t id = m.simm & 0xFu, op = m.simm >> 4 & 3u, st = m.simm >> 8 & 3u;
            if (id == 3u) { done = true; continue; }
            if (id != 2u || done) return bad("GS message %x", m.simm);
            if (st >= streams) return bad("GS message %x of stream %u", m.simm, st);
            for (uint32_t l = 0; l < 64u; ++l) {
                if (!(m.exec >> l & 1u)) continue;
                if (op & 2u) {
                    if (cnt[l][st] >= maxv) return bad("GS lane %u stream %u: more than %u vertices", l, st, maxv);
                    got[l][st].push_back({false, {}, l, cnt[l][st]++});
                }
                if (op & 1u) got[l][st].push_back({true, {}, l, 0});
            }
        }
        if (!done) return bad("no GS_DONE");
        // the copy shader reads each stream's vertices back, 64 a wave
        for (uint32_t st = 0; st < streams; ++st) {
            std::vector<Tok*> vx;
            for (uint32_t l = 0; l < 64u; ++l) {
                if (!(live >> l & 1u)) continue;
                norm(got[l][st]);
                const auto& wt = want[w * 64u + l][st];
                if (wt.size() != got[l][st].size())
                    return bad("GS primitive %u invocation %u stream %u: interp %zu vertices and ends, emu %zu", (w * 64u + l) / inv,
                               (w * 64u + l) % inv, st, wt.size(), got[l][st].size());
                for (size_t k = 0; k < wt.size(); ++k) {
                    if (wt[k].cut != got[l][st][k].cut)
                        return bad("GS primitive %u stream %u: token %zu end interp %d emu %d", (w * 64u + l) / inv, st, k,
                                   wt[k].cut, got[l][st][k].cut);
                    if (!wt[k].cut) got[l][st][k].v = wt[k].v, vx.push_back(&got[l][st][k]);
                }
            }
            write_ring_vsharp(mem.p(cvt + kGcnVtxRingOff), gsvs + w * region, 0u, static_cast<uint32_t>(region), false, 0u, GcnGen::kVi);
            for (size_t b = 0; b < vx.size(); b += 64u) {
                auto c = wave(cp, cwo);
                c->s[0] = static_cast<uint32_t>(cvt), c->s[1] = 0, c->s[2] = static_cast<uint32_t>(ccb), c->s[3] = 0;
                c->s[4] = static_cast<uint32_t>(ctex), c->s[5] = 0, c->s[6] = 0;
                if (so.nbuf) {
                    const uint32_t n = vx.size() - b < 64u ? static_cast<uint32_t>(vx.size() - b) : 64u;
                    uint32_t widx = 0;
                    for (uint32_t l = 0; l < n; ++l) {
                        const uint32_t q = so_vertex(st, vx[b + l]->v);
                        if (!l) widx = q;
                    }
                    so_sgprs(*c, kGcnVsUserSgprs, st, n, widx);
                }
                for (uint32_t l = 0; l < 64u && b + l < vx.size(); ++l) {
                    const Tok& t = *vx[b + l];
                    c->exec |= 1ull << l;
                    c->V(0, int(l)) = st * gsp->gsvs_comps * maxv * 64u + (t.lane / 16u) * 16u * gsp->gsvs_comps * maxv + t.n * 16u + t.lane % 16u;
                }
                if (!c->run() || !c->done) return bad("copy: %s", c->err.c_str());
                for (uint32_t l = 0; l < 64u && b + l < vx.size(); ++l) {
                    const Tok& t = *vx[b + l];
                    char what[64];
                    std::snprintf(what, sizeof what, "GS prim %u stream %u vertex", (w * 64u + t.lane) / inv, st);
                    if (!cmp_vertex(what, t.n, cp, *c, int(l), gm, t.v)) return false;
                }
            }
        }
    }
    return !so.nbuf || so_compare();
}

// A geometry shader after the vertex shader: lists of the input primitive's vertices, the VS as ES
inline bool Run::run_gs_only() {
    using namespace fb::gcn;
    GcnDev* d = g_d;
    if (!vs_inputs_ok()) return false;
    if (resources(vs->m) || resources(gs->m)) return skip("resources");
    P::Shader *vsh = pipe_shader_create_hook(&d->base, vs->m), *gsh = pipe_shader_create_hook(&d->base, gs->m);
    struct Free {
        GcnDev* d;
        P::Shader* s[2];
        ~Free() { for (P::Shader* x : s) if (x) pipe_shader_destroy_hook(&d->base, x); }
    } fr{d, {vsh, gsh}};
    if (!vsh || !gsh) return bad("shader create: %s", d->base.pipe_reason ? d->base.pipe_reason : "?");
    gsp = gcn_sh(gsh);
    if (!gsp->gsi) return bad("geometry info");
    GcnPipeShader* es = es_for(d, gcn_sh(vsh), *gsp->gsi);
    if (!es) return bad("ES variant: %s", d->base.pipe_reason ? d->base.pipe_reason : "?");
    const uint32_t nin = gs_in_verts(gs->m.gs_in), np = 37u, nv = np * nin;
    EsOut eo;
    eo.m = &vs->m;
    if (!ref_vs(nv, eo.v)) return false;
    alloc_scratch({es, gsp, gsp->gsi->copy}, 1u);
    const uint64_t vt = vtab_vs(nv), vcb = cb_table(*vs), vtex = tex_table();
    const uint64_t bytes = (uint64_t{nv} + 64u) * gsp->esgs_slots * 16u + 1024u;
    esgs = mem.alloc(bytes);
    write_ring_vsharp(mem.p(vt + kGcnVtxRingOff), esgs, 0u, static_cast<uint32_t>(bytes), true, 3u, GcnGen::kVi);
    for (uint32_t b = 0, w = 0; b < nv; b += 64u, ++w) {
        auto e = wave(es, 8);
        e->s[0] = static_cast<uint32_t>(vt), e->s[1] = 0, e->s[2] = static_cast<uint32_t>(vcb), e->s[3] = 0;
        e->s[4] = static_cast<uint32_t>(vtex), e->s[5] = 0, e->s[6] = 0;
        const uint32_t es2gs = w * 64u * gsp->esgs_slots * 16u;
        e->s[7] = es2gs;
        for (uint32_t l = 0; l < 64u && b + l < nv; ++l) {
            e->exec |= 1ull << l, e->V(0, int(l)) = b + l, e->V(3, int(l)) = 0;
            eo.off.push_back(es2gs / 4u + l);
        }
        if (!e->run() || !e->done) return bad("ES: %s", e->err.c_str());
    }
    std::vector<std::vector<uint32_t>> prims(np);
    for (uint32_t p = 0; p < np; ++p)
        for (uint32_t k = 0; k < nin; ++k) prims[p].push_back(p * nin + k);
    return geometry(eo, prims);
}

// A vertex shader with stream output: its exports and the buffers
inline bool Run::run_vs_so() {
    using namespace fb::gcn;
    GcnDev* d = g_d;
    if (!vs_inputs_ok()) return false;
    if (resources(vs->m)) return skip("resources");
    P::Shader* vsh = pipe_shader_create_hook(&d->base, vs->m);
    struct Free {
        GcnDev* d;
        P::Shader* s;
        ~Free() { if (s) pipe_shader_destroy_hook(&d->base, s); }
    } fr{d, vsh};
    if (!vsh) return bad("shader create: %s", d->base.pipe_reason ? d->base.pipe_reason : "?");
    const P::State sst = so_state();
    GcnPipeShader* v = vs_for_stream(d, gcn_sh(vsh), sst);
    if (!v) return bad("stream output variant: %s", d->base.pipe_reason ? d->base.pipe_reason : "?");
    constexpr uint32_t nv = 150;
    std::vector<Vtx> out;
    if (!ref_vs(nv, out)) return false;
    alloc_scratch({v}, 1u);
    const uint64_t vt = vtab_vs(nv), vcb = cb_table(*vs), vtex = tex_table();
    const uint32_t verts[S::kMaxVertexStreams] = {nv};
    so_m = &vs->m;
    so_alloc(verts, vt);
    for (uint32_t b = 0; b < nv; b += 64u) {
        auto e = wave(v, kGcnVsUserSgprs + 2u + so.nbuf);
        e->s[0] = static_cast<uint32_t>(vt), e->s[1] = 0, e->s[2] = static_cast<uint32_t>(vcb), e->s[3] = 0;
        e->s[4] = static_cast<uint32_t>(vtex), e->s[5] = 0, e->s[6] = 0;
        const uint32_t n = nv - b < 64u ? nv - b : 64u;
        uint32_t widx = 0;
        for (uint32_t l = 0; l < n; ++l) {
            e->exec |= 1ull << l, e->V(0, int(l)) = b + l, e->V(3, int(l)) = 0;
            const uint32_t q = so_vertex(0, out[b + l]);
            if (!l) widx = q;
        }
        so_sgprs(*e, kGcnVsUserSgprs, 0, n, widx);
        if (!e->run() || !e->done) return bad("VS: %s", e->err.c_str());
        for (uint32_t l = 0; l < n; ++l)
            if (!cmp_vertex("vertex", b + l, v, *e, int(l), vs->m, out[b + l])) return false;
    }
    return so_compare();
}

// GCN_IRD_DIFF: the pipeline records (index stage 100) with a control or geometry shader
inline int diff_pipelines(const char* dir, uint32_t& n, uint32_t& ok, uint32_t& bad, uint32_t& skipped) {
    using namespace fb::gcn;
    const GcnGen g0 = g_d->gen;
    g_d->gen = GcnGen::kVi; // the emulator decodes GFX8
    const bool tess0 = g_d->tess;
    g_d->tess = true;
    GcnEmu::on_write = nullptr;
    FILE* ix = std::fopen((std::string(dir) + "/index.txt").c_str(), "r");
    if (!ix) return 2;
    char line[8192];
    while (std::fgets(line, sizeof line, ix)) {
        char hash[32], test[8000] = "";
        unsigned stage = 0;
        if (std::sscanf(line, "%31s %u %7999s", hash, &stage, test) < 2 || stage != 100u) continue;
        std::vector<uint8_t> r;
        if (!read_file(std::string(dir) + "/" + hash + ".ird", r) || r.size() < 52 || std::memcmp(r.data(), "KIRP", 4)) continue;
        ++n;
        uint64_t h[5];
        for (uint32_t k = 0; k < 5; ++k) h[k] = rd32(r, 12 + k * 8) | uint64_t{rd32(r, 16 + k * 8)} << 32;
        Rec rec[4];
        bool have[4] = {};
        bool loaded = true;
        for (uint32_t k = 0; k < 4; ++k) {
            if (!h[k]) continue;
            char hp[32];
            std::snprintf(hp, sizeof hp, "%016llx", static_cast<unsigned long long>(h[k]));
            have[k] = load(std::string(dir) + "/" + hp + ".ird", rec[k]);
            loaded &= have[k];
        }
        Run run;
        run.icp = rd32(r, 8);
        const uint32_t na = rd32(r, 52);
        for (uint32_t i = 0; i < na && i < 16u; ++i) {
            const uint32_t loc = rd32(r, 56 + i * 8), kind = rd32(r, 60 + i * 8);
            if (loc < 32u && (kind == P::kUint || kind == P::kSint)) run.int_locs |= 1u << loc;
        }
        // stream output
        size_t at = 56 + size_t{na} * 8;
        const uint32_t nbuf = rd32(r, at);
        at += 4;
        for (uint32_t b = 0; b < nbuf && b < abi::kPipeMaxStreamBuffers; ++b, at += 8)
            run.so.buf[b].stride = rd32(r, at), run.so.buf[b].stream = rd32(r, at + 4);
        run.so.nbuf = nbuf <= abi::kPipeMaxStreamBuffers ? nbuf : 0u;
        const uint32_t nd = rd32(r, at);
        at += 4;
        for (uint32_t i = 0; run.so.nbuf && i < nd && at + 28 <= r.size(); ++i, at += 28) {
            P::StreamDecl sd;
            sd.sem = static_cast<S::Sem>(rd32(r, at)), sd.index = static_cast<uint8_t>(rd32(r, at + 4));
            sd.first = static_cast<uint8_t>(rd32(r, at + 8)), sd.count = static_cast<uint8_t>(rd32(r, at + 12));
            sd.buffer = static_cast<uint8_t>(rd32(r, at + 16)), sd.offset = static_cast<uint16_t>(rd32(r, at + 20));
            sd.stream = static_cast<uint8_t>(rd32(r, at + 24));
            run.so_decl.push_back(sd);
        }
        run.so.ndecl = static_cast<uint32_t>(run.so_decl.size());
        run.vs = have[0] ? &rec[0] : nullptr, run.tcs = have[1] ? &rec[1] : nullptr;
        run.tes = have[2] ? &rec[2] : nullptr, run.gs = have[3] ? &rec[3] : nullptr;
        bool good = false;
        if (!loaded || !run.vs) run.skip("records");
        else if (run.tcs && run.tes && run.gs) {
            Run::EsOut eo;
            good = run.tess(&eo);
        } else if (run.tcs && run.tes) good = run.tess(nullptr);
        else if (run.gs) good = run.run_gs_only();
        else if (run.so.nbuf) good = run.run_vs_so();
        else run.skip("stages");
        const char* kind = run.tcs ? (run.gs ? "tess+gs" : "tess") : run.gs ? "gs" : "vs";
        char kb[32];
        if (run.so.nbuf) std::snprintf(kb, sizeof kb, "%s+xfb", kind), kind = kb;
        if (run.skipped) {
            ++skipped;
            std::printf("skip %s %s %s %s\n", run.why.c_str(), kind, hash, test);
        } else {
            good ? ++ok : ++bad;
            std::printf("%s %s %s %s (%u values)%s%s\n", good ? "match" : "MISMATCH", kind, hash, test, run.checked,
                        good ? "" : ": ", good ? "" : run.why.c_str());
        }
    }
    std::fclose(ix);
    g_d->gen = g0, g_d->tess = tess0;
    return 0;
}

} // namespace irdgeo
