// Host test of the AGX geometry shader lowering against the IR interpreter
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Each geometry shader runs on the interpreter as itself (EmitVertex/EndPrimitive callbacks, sw_pipe_geom.cc emit()
// assembly) and as the lowered compute step on a byte buffer holding the vertex step's layout and stale data; the
// stored vertices, the primitives the index regions draw as strips with restart index 0 and the draw's vertex shader
// must match.

#include "drivers/apple-agx/gs.h"
#include "core/shader/interp.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace usr {
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
} // namespace usr

namespace sh = gpu::shader;
namespace ip = gpu::shader::interp;
namespace gs = fb::apple_agx::gs;
using sh::Op;

namespace {

int g_pass = 0, g_fail = 0;
void check(const char* what, bool ok) {
    ok ? ++g_pass : ++g_fail;
    if (!ok) std::printf("FAIL %s\n", what);
}

uint32_t u(float f) {
    uint32_t v;
    std::memcpy(&v, &f, 4);
    return v;
}

sh::Src rs(uint32_t t, uint8_t s = sh::kSwzId) { return sh::rsrc(t, s); }
sh::Src in(uint32_t i, uint16_t vertex, uint8_t s = sh::kSwzId) {
    sh::Src r = sh::isrc(i, s);
    r.buf = vertex;
    return r;
}

// Input vertex word c of input slot k of vertex j of primitive p of instance i
uint32_t in_word(uint32_t i, uint32_t p, uint32_t j, uint32_t k, uint32_t c) {
    return u(float(i * 1000 + p * 100 + j * 10 + k) + 0.25f * float(c));
}

using Vertex = std::vector<uint32_t>; // nout vec4s
struct Thread {
    std::vector<Vertex> verts;          // emitted, at most maxv
    std::vector<std::vector<int>> prims; // vertex numbers per primitive
};

// sw_pipe_geom.cc emit(): the strip assembly of EmitVertex/EndPrimitive
struct RefCtx {
    ip::Machine* m;
    const sh::Module* gs;
    Thread* t;
    uint32_t gn = 0;
    bool flat_first;
};
void ref_emit(void* user, uint32_t lanes, bool end, uint32_t) {
    RefCtx& r = *static_cast<RefCtx*>(user);
    if (!(lanes & 1)) return;
    if (end) return void(r.gn = 0);
    Thread& t = *r.t;
    if (t.verts.size() >= r.gs->gs_max_vertices) return;
    Vertex v;
    for (uint32_t o = 0; o < r.gs->outputs.size(); ++o)
        for (uint32_t c = 0; c < 4; ++c) v.push_back((r.gs->outputs[o].mask >> c & 1) ? r.m->out(o)->v[c][0] : 0);
    const int s = static_cast<int>(t.verts.size());
    t.verts.push_back(v);
    const uint32_t gn = r.gn++;
    switch (r.gs->gs_out) {
    case sh::GsPrim::kPoints: t.prims.push_back({s}); break;
    case sh::GsPrim::kLines:
        if (gn) t.prims.push_back({s - 1, s});
        break;
    default:
        if (gn < 2) break;
        if (!(gn & 1)) t.prims.push_back({s - 2, s - 1, s});
        else if (r.flat_first) t.prims.push_back({s - 2, s, s - 1});
        else t.prims.push_back({s - 1, s - 2, s});
    }
}

// The draw of one index region: GL strips with restart index 0, entries vertex slot + 1
std::vector<std::vector<int>> strips(const uint32_t* idx, uint32_t n, sh::GsPrim out, bool flat_first, uint32_t base) {
    std::vector<std::vector<int>> prims;
    std::vector<int> run;
    auto flush = [&]() {
        for (size_t k = 0; k < run.size(); ++k) {
            if (out == sh::GsPrim::kPoints) prims.push_back({run[k]});
            else if (out == sh::GsPrim::kLines) {
                if (k) prims.push_back({run[k - 1], run[k]});
            } else if (k >= 2) {
                const int a = run[k - 2], b = run[k - 1], c = run[k];
                if (!(k & 1)) prims.push_back({a, b, c});
                else if (flat_first) prims.push_back({a, c, b});
                else prims.push_back({b, a, c});
            }
        }
        run.clear();
    };
    for (uint32_t k = 0; k < n; ++k) {
        if (!idx[k]) flush();
        else run.push_back(static_cast<int>(idx[k] - 1 - base));
    }
    flush();
    return prims;
}

struct Mem {
    std::vector<uint8_t>* buf;
    uint8_t unit;
    bool bad = false;
};
void mem_access(void* user, const ip::MemReq& q) {
    Mem& m = *static_cast<Mem*>(user);
    if (q.unit != m.unit || (q.op != Op::kLdG && q.op != Op::kStG)) return void(m.bad = true);
    for (uint32_t l = 0; l < ip::kLanes; ++l) {
        if (!(q.lanes >> l & 1)) continue;
        const uint32_t a = q.src[0]->v[0][l];
        for (uint32_t c = 0; c < 4; ++c) {
            if (!(q.mask >> c & 1)) continue;
            if (uint64_t{a} + 4 * c + 4 > m.buf->size()) return void(m.bad = true);
            uint8_t* p = m.buf->data() + a + 4 * c;
            if (q.op == Op::kLdG) std::memcpy(&q.dst->v[c][l], p, 4);
            else std::memcpy(p, &q.src[1]->v[c][l], 4);
        }
    }
}

// Stream output of the capture step: two buffers, declarations of parts of outputs, one the shader does not write
struct CapCase {
    uint32_t stride[2];
    uint32_t room; // primitives that fit
    bool dynamic_prefix;
};
void run_capture(const char* name, const sh::Module& g, const gs::Layout& l, const std::vector<Thread>& ref, std::vector<uint8_t> buf,
                 uint32_t total, bool flat_first, const CapCase& cc);

void run_case(const char* name, const sh::Module& g, uint32_t prims, uint32_t instances, bool flat_first,
              const CapCase* cc = nullptr) {
    sh::Module cs, vs;
    gs::Layout l;
    const char* err = gs::lower(g, cs, vs, l);
    if (err) std::printf("  %s: %s\n", name, err);
    check(name, !err);
    if (err) return;
    const char* verr = nullptr;
    check("geometry shader valid", sh::validate(g, &verr));
    // reference: the shader itself per primitive and invocation
    ip::Program* gp = ip::create(g);
    check("reference program", gp);
    if (!gp) return;
    const uint32_t threads = prims * l.inv, total = threads * instances;
    std::vector<Thread> ref(total);
    ip::Machine gm;
    gm.bind(gp);
    for (uint32_t i = 0; i < instances; ++i)
        for (uint32_t p = 0; p < prims; ++p)
            for (uint32_t q = 0; q < l.inv; ++q) {
                Thread& t = ref[i * threads + p * l.inv + q];
                RefCtx rc{&gm, &g, &t, 0, flat_first};
                gm.set_emit(ref_emit, &rc);
                for (uint32_t k = 0, slot = 0; k < g.inputs.size(); ++k) {
                    const sh::Io& io = g.inputs[k];
                    for (uint32_t j = 0; j < l.vpp; ++j)
                        for (uint32_t c = 0; c < 4; ++c)
                            gm.in(k, j)->v[c][0] = io.sem == sh::Sem::kPrimitiveId ? p : io.sem == sh::Sem::kInvocationId ? q
                                                                                                                    : in_word(i, p, j, slot, c);
                    slot += !sh::prim_input(io.sem);
                }
                gm.run(1, false);
            }
    ip::destroy(gp);

    // lowered compute step on a buffer with stale data
    const uint32_t in_off = gs::kParamWords * 4, in_bytes = instances * prims * l.vpp * l.nin * 16;
    const uint32_t vtx_off = in_off + in_bytes, vtx_bytes = total * l.maxv * l.nout * 16;
    const uint32_t idx_off = vtx_off + vtx_bytes, idx_bytes = total * gs::index_slots(l) * 4;
    const uint32_t cnt_off = idx_off + idx_bytes;
    std::vector<uint8_t> buf(cnt_off + total * 4, 0xa5);
    const uint32_t prm[gs::kParamWords] = {prims, threads, in_off, vtx_off, idx_off, cnt_off, total};
    std::memcpy(buf.data(), prm, sizeof(prm));
    for (uint32_t i = 0; i < instances; ++i)
        for (uint32_t p = 0; p < prims; ++p)
            for (uint32_t j = 0; j < l.vpp; ++j)
                for (uint32_t k = 0; k < l.nin; ++k)
                    for (uint32_t c = 0; c < 4; ++c) {
                        const uint32_t w = in_word(i, p, j, k, c);
                        std::memcpy(buf.data() + in_off + (((i * prims + p) * l.vpp + j) * l.nin + k) * 16 + 4 * c, &w, 4);
                    }
    ip::Program* cp = ip::create(cs);
    check("compute program", cp);
    if (!cp) return;
    ip::Machine cm;
    cm.bind(cp);
    Mem mem{&buf, gs::kBinding};
    cm.set_mem(mem_access, &mem);
    const uint32_t gid = 0;
    // a whole workgroup's threads, those past the threads leave at once
    for (uint32_t i = 0; i < instances; ++i)
        for (uint32_t x = 0; x < (threads + 3) / 4 * 4; x += 4) {
            for (uint32_t ln = 0; ln < 4; ++ln) cm.in(gid)->v[0][ln] = x + ln, cm.in(gid)->v[1][ln] = i, cm.in(gid)->v[2][ln] = 0;
            cm.start(0xf, false, false);
            while (!cm.resume()) {
            }
        }
    ip::destroy(cp);
    check("compute memory accesses", !mem.bad);

    uint32_t bad_prims = 0, bad_verts = 0, bad_tail = 0, bad_cnt = 0, bad_static = 0;
    for (uint32_t t = 0; t < total; ++t) {
        const uint32_t* idx = reinterpret_cast<const uint32_t*>(buf.data() + idx_off + t * gs::index_slots(l) * 4);
        const auto got = strips(idx, gs::index_slots(l), l.out, flat_first, t * l.maxv);
        bad_prims += got != ref[t].prims;
        if (got != ref[t].prims) std::printf("  %s thread %u: %zu primitives, want %zu\n", name, t, got.size(), ref[t].prims.size());
        for (size_t n = 0; n < ref[t].verts.size(); ++n) {
            const uint8_t* v = buf.data() + vtx_off + (t * l.maxv + n) * l.nout * 16;
            for (uint32_t o = 0; o < l.nout; ++o)
                for (uint32_t c = 0; c < 4; ++c) {
                    uint32_t w;
                    std::memcpy(&w, v + o * 16 + 4 * c, 4);
                    bad_verts += (g.outputs[o].mask >> c & 1) && w != ref[t].verts[n][o * 4 + c];
                }
        }
        for (uint32_t k = static_cast<uint32_t>(ref[t].verts.size()) * 2; k < gs::index_slots(l); ++k) bad_tail += idx[k] != 0;
        uint32_t cnt;
        std::memcpy(&cnt, buf.data() + cnt_off + 4 * t, 4);
        bad_cnt += cnt != ref[t].prims.size();
        bad_static += l.prims != gs::kDynamic && l.prims != ref[t].prims.size();
    }
    check("primitive count words", !bad_cnt);
    check("static primitive counts", !bad_static);
    check("primitives of the index regions", !bad_prims);
    check("stored vertices", !bad_verts);
    if (bad_verts) std::printf("  %s: %u words differ\n", name, bad_verts);
    check("index regions zeroed after their entries", !bad_tail);

    // the draw's vertex shader loads vertex slot + 1 - 1
    ip::Program* vp = ip::create(vs);
    check("draw vertex program", vp);
    if (!vp) return;
    ip::Machine vm;
    vm.bind(vp);
    Mem vmem{&buf, 0};
    vm.set_mem(mem_access, &vmem);
    uint32_t bad_vs = 0;
    for (uint32_t t = 0; t < total; ++t)
        for (size_t n = 0; n < ref[t].verts.size(); ++n) {
            vm.in(0)->v[0][0] = static_cast<uint32_t>(t * l.maxv + n + 1);
            vm.run(1, false);
            for (uint32_t o = 0; o < l.nout; ++o)
                for (uint32_t c = 0; c < 4; ++c) bad_vs += (g.outputs[o].mask >> c & 1) && vm.out(o)->v[c][0] != ref[t].verts[n][o * 4 + c];
        }
    ip::destroy(vp);
    check("draw vertex shader outputs", !bad_vs && !vmem.bad);
    if (cc) run_capture(name, g, l, ref, buf, total, flat_first, *cc);
}

void run_capture(const char* name, const sh::Module& g, const gs::Layout& l, const std::vector<Thread>& ref, std::vector<uint8_t> buf,
                 uint32_t total, bool flat_first, const CapCase& cc) {
    // buffer 0: output 0 .xyzw at 0 and output 1 .yz at 16; buffer 1: output 1 .x at 4, an unwritten output at 8
    std::vector<gpu::pipe::StreamDecl> decls;
    decls.push_back({g.outputs[0].sem, g.outputs[0].index, 0, 4, 0, 0});
    decls.push_back({g.outputs[1].sem, g.outputs[1].index, 1, 2, 0, 16});
    decls.push_back({g.outputs[1].sem, g.outputs[1].index, 0, 1, 1, 4});
    decls.push_back({sh::Sem::kGeneric, 30, 0, 2, 1, 8});
    sh::Module cap;
    const char* err = gs::lower_capture(l, decls.data(), static_cast<uint32_t>(decls.size()), 2, cap);
    if (err) std::printf("  %s capture: %s\n", name, err);
    check("capture lowered", !err);
    if (err) return;
    // the prefix sums the CPU writes over the counts for a dynamic count
    gs::Layout dl;
    const gs::Layout* lp = &l;
    uint32_t prm[gs::kParamWords];
    std::memcpy(prm, buf.data(), sizeof(prm));
    if (cc.dynamic_prefix && l.prims != gs::kDynamic) {
        for (const sh::Io& o : l.outs) dl.outs.push(o);
        dl.nout = l.nout, dl.maxv = l.maxv, dl.out = l.out, dl.prims = gs::kDynamic;
        lp = &dl;
        err = gs::lower_capture(dl, decls.data(), static_cast<uint32_t>(decls.size()), 2, cap);
        check("dynamic capture lowered", !err);
        if (err) return;
    }
    uint64_t generated = 0;
    for (uint32_t t = 0; t < total; ++t) {
        uint32_t n;
        std::memcpy(&n, buf.data() + prm[gs::kCntOff] + 4 * t, 4);
        const uint32_t at = static_cast<uint32_t>(generated);
        std::memcpy(buf.data() + prm[gs::kCntOff] + 4 * t, &at, 4);
        generated += n;
    }
    if (lp->prims != gs::kDynamic) std::memset(buf.data() + prm[gs::kCntOff], 0x5a, total * 4); // unread
    const uint32_t vpp = gs::out_vpp(l), written = static_cast<uint32_t>(generated < cc.room ? generated : cc.room);
    prm[gs::kWritten] = written, prm[gs::kFlatFirst] = flat_first, prm[gs::kStride0] = cc.stride[0], prm[gs::kStride0 + 1] = cc.stride[1];
    std::memcpy(buf.data(), prm, sizeof(prm));
    std::vector<uint8_t> so[2];
    for (uint32_t b = 0; b < 2; ++b) so[b].assign(size_t{cc.room} * vpp * cc.stride[b], 0xee);
    struct CapMem {
        std::vector<uint8_t>* buf;
        std::vector<uint8_t>* so;
        bool bad = false;
    } cm{&buf, so};
    ip::Program* cp = ip::create(cap);
    check("capture program", cp);
    if (!cp) return;
    ip::Machine m;
    m.bind(cp);
    m.set_mem([](void* user, const ip::MemReq& q) {
        CapMem& c = *static_cast<CapMem*>(user);
        std::vector<uint8_t>* v = q.unit == gs::kBinding ? c.buf : q.unit == gs::kCapBinding ? &c.so[0] : q.unit == gs::kCapBinding + 1 ? &c.so[1] : nullptr;
        if (!v || (q.op != Op::kLdG && q.op != Op::kStG) || (q.op == Op::kStG) == (q.unit == gs::kBinding)) return void(c.bad = true);
        for (uint32_t ln = 0; ln < ip::kLanes; ++ln) {
            if (!(q.lanes >> ln & 1)) continue;
            const uint32_t a = q.src[0]->v[0][ln];
            for (uint32_t k = 0; k < 4; ++k) {
                if (!(q.mask >> k & 1)) continue;
                if (uint64_t{a} + 4 * k + 4 > v->size()) return void(c.bad = true);
                if (q.op == Op::kLdG) std::memcpy(&q.dst->v[k][ln], v->data() + a + 4 * k, 4);
                else std::memcpy(v->data() + a + 4 * k, &q.src[1]->v[k][ln], 4);
            }
        }
    }, &cm);
    const uint32_t gid = 0;
    for (uint32_t x = 0; x < (total + 3) / 4 * 4 + 4; x += 4) {
        for (uint32_t ln = 0; ln < 4; ++ln) m.in(gid)->v[0][ln] = x + ln, m.in(gid)->v[1][ln] = m.in(gid)->v[2][ln] = 0;
        m.start(0xf, false, false);
        while (!m.resume()) {
        }
    }
    ip::destroy(cp);
    check("capture memory accesses", !cm.bad);
    // reference: sw_pipe_geom.cc capture() of the primitives in thread order while they fit
    uint32_t gp = 0, bad = 0;
    for (uint32_t t = 0; t < total; ++t)
        for (const auto& pr : ref[t].prims) {
            const bool in = gp < written;
            for (uint32_t j = 0; j < vpp; ++j) {
                const Vertex& vx = ref[t].verts[pr[j]];
                const uint32_t vi = gp * vpp + j;
                auto word = [&](uint32_t b, uint32_t off) {
                    uint32_t w = 0xeeeeeeee;
                    if (size_t{vi} * cc.stride[b] + off + 4 <= so[b].size()) std::memcpy(&w, so[b].data() + size_t{vi} * cc.stride[b] + off, 4);
                    return w;
                };
                if (!in) continue;
                const uint8_t m0 = g.outputs[0].mask, m1 = g.outputs[1].mask; // unwritten components are undefined
                for (uint32_t c = 0; c < 4; ++c) bad += (m0 >> c & 1) && word(0, 4 * c) != vx[c];
                for (uint32_t c = 0; c < 2; ++c) bad += (m1 >> (1 + c) & 1) && word(0, 16 + 4 * c) != vx[4 + 1 + c];
                bad += (m1 & 1) && word(1, 4) != vx[4];
                bad += word(1, 8) != 0 || word(1, 12) != 0;
                bad += word(1, 0) != 0xeeeeeeee; // not declared
            }
            ++gp;
        }
    // nothing past the primitives written
    for (uint32_t b = 0; b < 2; ++b)
        for (size_t k = size_t{written} * vpp * cc.stride[b]; k < so[b].size(); ++k) bad += so[b][k] != 0xee;
    check("captured primitives", !bad);
    if (bad) std::printf("  %s capture: %u words differ (%u written of %llu)\n", name, bad, written, (unsigned long long)generated);
}

// Triangles to a strip of their vertices, a second strip cut by max_vertices; ids in a varying
sh::Module gs_triangles(uint8_t inv) {
    sh::Module m;
    m.stage = sh::Stage::kGeometry;
    m.gs_in = sh::GsPrim::kTriangles, m.gs_out = sh::GsPrim::kTriangles, m.gs_max_vertices = 5, m.gs_invocations = inv;
    m.temp(2); // the lowered temps start above the shader's own
    const uint32_t pos = m.input(sh::Sem::kPosition), gen = m.input(sh::Sem::kGeneric, 0);
    const uint32_t pid = m.input(sh::Sem::kPrimitiveId), iid = m.input(sh::Sem::kInvocationId);
    const uint32_t op = m.output(sh::Sem::kPosition), og = m.output(sh::Sem::kGeneric, 0), oi = m.output(sh::Sem::kGeneric, 1, 0x3);
    const uint32_t k = m.imm_f(0.5f, 1.0f, 2.0f, 4.0f);
    for (uint16_t v = 0; v < 3; ++v) {
        m.emit(Op::kAdd, sh::odst(op), in(pos, v), sh::msrc(k));
        m.emit(Op::kMul, sh::odst(og), in(gen, v), sh::msrc(k, sh::swz_rep(2)));
        sh::Src rd;
        rd.file = sh::File::kOutput, rd.index = og;
        m.emit(Op::kAdd, sh::odst(og, 0x5), rd, sh::msrc(k)); // reads the output back
        m.emit(Op::kMov, sh::odst(oi, 0x1), in(pid, 0, sh::swz_rep(0)));
        m.emit(Op::kMov, sh::odst(oi, 0x2), in(iid, 0, sh::swz_rep(0)));
        m.emit(Op::kEmit);
    }
    m.emit(Op::kEndPrim);
    for (uint16_t v = 0; v < 3; ++v) {
        m.emit(Op::kMov, sh::odst(op), in(pos, 2 - v));
        m.emit(Op::kMov, sh::odst(og), in(gen, v, sh::swz(3, 2, 1, 0)));
        m.emit(Op::kMov, sh::odst(oi, 0x3), in(iid, 0, sh::swz_rep(0)));
        m.emit(Op::kEmit);
    }
    return m;
}

// Lines to a line strip in a loop over a relative vertex index, EndPrimitive inside it, then early return on odd
// primitives, twice EndPrimitive in a row
sh::Module gs_lines() {
    sh::Module m;
    m.stage = sh::Stage::kGeometry;
    m.gs_in = sh::GsPrim::kLines, m.gs_out = sh::GsPrim::kLines, m.gs_max_vertices = 8;
    const uint32_t pos = m.input(sh::Sem::kPosition), col = m.input(sh::Sem::kColor, 0);
    const uint32_t pid = m.input(sh::Sem::kPrimitiveId);
    const uint32_t op = m.output(sh::Sem::kPosition), oc = m.output(sh::Sem::kColor, 0);
    const uint32_t i = m.temp(), t = m.temp();
    const uint32_t k = m.imm_u(0, 1, 4, 3);
    // a vertex, then more EndPrimitives than the index region has entries: one restart only
    m.emit(Op::kMov, sh::odst(op), in(pos, 0));
    m.emit(Op::kMov, sh::odst(oc), in(col, 1));
    m.emit(Op::kEmit);
    for (int e = 0; e < 20; ++e) m.emit(Op::kEndPrim);
    m.emit(Op::kMov, sh::rdst(i, 0x1), sh::msrc(k, sh::swz_rep(0)));
    m.emit(Op::kLoop);
    m.emit(Op::kIGe, sh::rdst(t, 0x1), rs(i, sh::swz_rep(0)), sh::msrc(k, sh::swz_rep(2)));
    m.emit(Op::kIf, {}, rs(t, sh::swz_rep(0)));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    m.emit(Op::kAnd, sh::rdst(t, 0x2), rs(i, sh::swz_rep(0)), sh::msrc(k, sh::swz_rep(1)));
    m.emit(Op::kI2F, sh::rdst(t, 0x4), rs(i, sh::swz_rep(0)));
    sh::Src p = in(pos, 0), c = in(col, 0);
    p.rel = c.rel = t, p.rel_comp = c.rel_comp = 1;
    m.emit(Op::kMul, sh::odst(op), p, rs(t, sh::swz_rep(2)));
    m.emit(Op::kMov, sh::odst(oc), c);
    m.emit(Op::kEmit);
    m.emit(Op::kIEq, sh::rdst(t, 0x8), rs(i, sh::swz_rep(0)), sh::msrc(k, sh::swz_rep(1)));
    m.emit(Op::kIf, {}, rs(t, sh::swz_rep(3)));
    m.emit(Op::kEndPrim);
    m.emit(Op::kEndPrim);
    m.emit(Op::kEndIf);
    m.emit(Op::kIAdd, sh::rdst(i, 0x1), rs(i, sh::swz_rep(0)), sh::msrc(k, sh::swz_rep(1)));
    m.emit(Op::kEndLoop);
    m.emit(Op::kAnd, sh::rdst(t, 0x1), in(pid, 0, sh::swz_rep(0)), sh::msrc(k, sh::swz_rep(1)));
    m.emit(Op::kIf, {}, rs(t, sh::swz_rep(0)));
    m.emit(Op::kRet);
    m.emit(Op::kEndIf);
    m.emit(Op::kMov, sh::odst(op), in(pos, 1));
    m.emit(Op::kMov, sh::odst(oc), in(col, 0));
    m.emit(Op::kEmit);
    m.emit(Op::kEmit);
    return m;
}

// Points to invocation + 1 points each, EndPrimitive between them, more than max_vertices in the last invocation
sh::Module gs_points() {
    sh::Module m;
    m.stage = sh::Stage::kGeometry;
    m.gs_in = sh::GsPrim::kPoints, m.gs_out = sh::GsPrim::kPoints, m.gs_max_vertices = 3, m.gs_invocations = 4;
    const uint32_t pos = m.input(sh::Sem::kPosition), sz = m.input(sh::Sem::kPointSize);
    const uint32_t iid = m.input(sh::Sem::kInvocationId);
    const uint32_t op = m.output(sh::Sem::kPosition), os = m.output(sh::Sem::kPointSize, 0, 0x1);
    const uint32_t i = m.temp(), t = m.temp();
    const uint32_t k = m.imm_u(0, 1, 0, 0);
    m.emit(Op::kMov, sh::rdst(i, 0x1), sh::msrc(k, sh::swz_rep(0)));
    m.emit(Op::kLoop);
    m.emit(Op::kILt, sh::rdst(t, 0x1), in(iid, 0, sh::swz_rep(0)), rs(i, sh::swz_rep(0)));
    m.emit(Op::kIf, {}, rs(t, sh::swz_rep(0)));
    m.emit(Op::kBreak);
    m.emit(Op::kEndIf);
    m.emit(Op::kI2F, sh::rdst(t, 0x2), rs(i, sh::swz_rep(0)));
    m.emit(Op::kAdd, sh::odst(op), in(pos, 0), rs(t, sh::swz_rep(1)));
    m.emit(Op::kMov, sh::odst(os, 0x1), in(sz, 0, sh::swz_rep(1)));
    m.emit(Op::kEmit);
    m.emit(Op::kEndPrim);
    m.emit(Op::kIAdd, sh::rdst(i, 0x1), rs(i, sh::swz_rep(0)), sh::msrc(k, sh::swz_rep(1)));
    m.emit(Op::kEndLoop);
    return m;
}

// Adjacency input: lines with adjacency to the line of their inner vertices and one of the outer ones; triangles with
// adjacency to their triangle and the one of the adjacent vertices, ids in a varying
sh::Module gs_adjacency(bool tris) {
    sh::Module m;
    m.stage = sh::Stage::kGeometry;
    m.gs_in = tris ? sh::GsPrim::kTrianglesAdj : sh::GsPrim::kLinesAdj;
    m.gs_out = tris ? sh::GsPrim::kTriangles : sh::GsPrim::kLines, m.gs_max_vertices = 6;
    const uint32_t pos = m.input(sh::Sem::kPosition), col = m.input(sh::Sem::kColor, 0);
    const uint32_t pid = m.input(sh::Sem::kPrimitiveId);
    const uint32_t op = m.output(sh::Sem::kPosition), oc = m.output(sh::Sem::kGeneric, 3);
    const uint16_t lines[4] = {1, 2, 0, 3}, tri[6] = {0, 2, 4, 1, 3, 5};
    const uint32_t n = tris ? 6 : 4;
    for (uint32_t k = 0; k < n; ++k) {
        const uint16_t v = tris ? tri[k] : lines[k];
        m.emit(Op::kMov, sh::odst(op), in(pos, v));
        m.emit(Op::kMov, sh::odst(oc, 0x7), in(col, v));
        m.emit(Op::kMov, sh::odst(oc, 0x8), in(pid, 0, sh::swz_rep(0)));
        m.emit(Op::kEmit);
        if (k + 1 == n / 2) m.emit(Op::kEndPrim);
    }
    return m;
}

// Odd primitives return before any vertex: their count word is 0, not left as it was
sh::Module gs_skip_odd() {
    sh::Module m;
    m.stage = sh::Stage::kGeometry;
    m.gs_in = sh::GsPrim::kTriangles, m.gs_out = sh::GsPrim::kTriangles, m.gs_max_vertices = 3;
    const uint32_t pos = m.input(sh::Sem::kPosition), col = m.input(sh::Sem::kColor, 0), pid = m.input(sh::Sem::kPrimitiveId);
    const uint32_t op = m.output(sh::Sem::kPosition), oc = m.output(sh::Sem::kColor, 0);
    const uint32_t t = m.temp(), k = m.imm_u(1, 0, 0, 0);
    m.emit(Op::kAnd, sh::rdst(t, 0x1), in(pid, 0, sh::swz_rep(0)), sh::msrc(k, sh::swz_rep(0)));
    m.emit(Op::kIf, {}, rs(t, sh::swz_rep(0)));
    m.emit(Op::kRet);
    m.emit(Op::kEndIf);
    for (uint16_t v = 0; v < 3; ++v) {
        m.emit(Op::kMov, sh::odst(op), in(pos, v));
        m.emit(Op::kMov, sh::odst(oc), in(col, v));
        m.emit(Op::kEmit);
    }
    return m;
}

// A strip of five vertices: odd triangles in both provoking orders
sh::Module gs_strip5() {
    sh::Module m;
    m.stage = sh::Stage::kGeometry;
    m.gs_in = sh::GsPrim::kTriangles, m.gs_out = sh::GsPrim::kTriangles, m.gs_max_vertices = 5;
    const uint32_t pos = m.input(sh::Sem::kPosition), col = m.input(sh::Sem::kColor, 0);
    const uint32_t op = m.output(sh::Sem::kPosition), oc = m.output(sh::Sem::kColor, 0);
    for (uint16_t v = 0; v < 5; ++v) {
        m.emit(Op::kAdd, sh::odst(op), in(pos, v % 3), sh::msrc(m.imm_f(float(v), 0, 0, 0)));
        m.emit(Op::kMov, sh::odst(oc), in(col, v % 3));
        m.emit(Op::kEmit);
    }
    return m;
}

} // namespace

int main() {
    const CapCase all{{32, 20}, 1000, false}, cut{{24, 16}, 7, false}, cut_dyn{{28, 16}, 9, true};
    run_case("triangle strips", gs_triangles(1), 5, 2, false, &cut);
    run_case("triangle strips, provoking first, invocations", gs_triangles(3), 4, 2, true, &cut_dyn);
    run_case("line strips", gs_lines(), 6, 2, false, &cut);
    run_case("line strips, all captured", gs_lines(), 6, 2, false, &all);
    run_case("points", gs_points(), 3, 3, false, &cut);
    run_case("lines with adjacency", gs_adjacency(false), 5, 2, false, &cut_dyn);
    run_case("triangles with adjacency", gs_adjacency(true), 4, 2, true, &all);
    run_case("triangles with adjacency, cut", gs_adjacency(true), 4, 2, false, &cut);
    run_case("odd primitives return first", gs_skip_odd(), 4, 2, false, &cut_dyn);
    run_case("strips of five", gs_strip5(), 3, 2, false, &all);
    run_case("strips of five, provoking first", gs_strip5(), 3, 2, true, &cut);
    check("static counts: fixed", gs::static_prims(gs_triangles(1)) == 1 && gs::static_prims(gs_adjacency(true)) == 2 &&
                                      gs::static_prims(gs_strip5()) == 3);
    sh::Module ret = gs_strip5();
    std::vector<sh::Inst> code(ret.code.begin(), ret.code.end());
    ret.code.clear();
    for (size_t i = 0; i < code.size(); ++i) {
        if (i == 3) ret.emit(Op::kRet);
        ret.code.push(code[i]);
    }
    check("static counts: return before a vertex", gs::static_prims(ret) == gs::kDynamic);
    check("static counts: loops", gs::static_prims(gs_lines()) == gs::kDynamic && gs::static_prims(gs_points()) == gs::kDynamic);
    // declined
    sh::Module cs, vs;
    gs::Layout l;
    sh::Module two = gs_points();
    two.code[9].unit = 1;
    check("vertex streams declined", gs::lower(two, cs, vs, l) != nullptr);
    std::printf("gs_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
