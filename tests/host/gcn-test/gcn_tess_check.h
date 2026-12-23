// amd-gcn tessellation on the GFX8 emulator: LS, HS and TES variants run end to end with the driver's layout (LS
// and HS waves of a workgroup sharing LDS, the HS waves meeting at the barrier, the offchip and TF rings); the
// tess factors the HS stores give the same domain points through the sw tessellator as the levels it was meant to
// write, and the TES outputs at those points match the values worked out here
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "core/util/sw_tess.h"
#include "gcn_emu.h"
#include <cmath>
#include <memory>

namespace tesscheck {

namespace S = gpu::shader;

struct Vec4 {
    float c[4];
};
inline Vec4 vs_g0(uint32_t vid) { const float t = float(vid); return {{t, t * t, t + 0.5f, 1.0f}}; }
inline Vec4 vs_g1(uint32_t vid) { const float t = float(vid); return {{2.0f * t, -t, 3.0f, t * 0.5f}}; }

// VS: generic 0 and 1 from the vertex id, generic 3 the TCS does not read
inline S::Module vs_module() {
    S::Module m;
    m.stage = S::Stage::kVertex;
    const uint32_t vid = m.input(S::Sem::kVertexId, 0, S::Interp::kSmooth, 1);
    const uint32_t o0 = m.output(S::Sem::kGeneric, 0), o1 = m.output(S::Sem::kGeneric, 1), o3 = m.output(S::Sem::kGeneric, 3);
    const uint32_t opos = m.output(S::Sem::kPosition);
    const uint32_t t = m.temp(), u = m.temp();
    m.emit(S::Op::kI2F, S::rdst(t), S::isrc(vid, S::swz(0, 0, 0, 0)));
    m.emit(S::Op::kMul, S::rdst(u, 2), S::rsrc(t), S::rsrc(t));
    m.emit(S::Op::kAdd, S::rdst(u, 4), S::rsrc(t), S::msrc(m.imm_f(0.5f, 0.5f, 0.5f, 0.5f)));
    m.emit(S::Op::kMov, S::rdst(u, 1), S::rsrc(t));
    m.emit(S::Op::kMov, S::rdst(u, 8), S::msrc(m.imm_f(1, 1, 1, 1)));
    m.emit(S::Op::kMov, S::odst(o0), S::rsrc(u));
    m.emit(S::Op::kMul, S::odst(o1), S::rsrc(t), S::msrc(m.imm_f(2.0f, -1.0f, 0.0f, 0.5f)));
    m.emit(S::Op::kMov, S::odst(o1, 4), S::msrc(m.imm_f(3, 3, 3, 3)));
    m.emit(S::Op::kMov, S::odst(o3), S::msrc(m.imm_f(9, 9, 9, 9)));
    m.emit(S::Op::kMov, S::odst(opos), S::rsrc(u));
    m.emit(S::Op::kRet);
    return m;
}

// TCS: generic 0 of its own vertex from the input vertex min(invocation, inputs - 1) (relative), generic 1 from
// output vertex 0 after the barrier, generic 2 the TES does not read, patch 0 and the levels
inline S::Module tcs_module(uint32_t ocp, const float outer[4], const float inner[2]) {
    S::Module m;
    m.stage = S::Stage::kTessCtrl, m.patch_vertices = static_cast<uint8_t>(ocp);
    const uint32_t i0 = m.input(S::Sem::kGeneric, 0), i1 = m.input(S::Sem::kGeneric, 1);
    const uint32_t inv = m.input(S::Sem::kInvocationId, 0, S::Interp::kFlat, 1);
    const uint32_t pid = m.input(S::Sem::kPrimitiveId, 0, S::Interp::kFlat, 1);
    const uint32_t pv = m.input(S::Sem::kPatchVertices, 0, S::Interp::kFlat, 1);
    const uint32_t o0 = m.output(S::Sem::kGeneric, 0), o1 = m.output(S::Sem::kGeneric, 1), o2 = m.output(S::Sem::kGeneric, 2);
    const uint32_t op = m.output(S::Sem::kPatch, 0), oo = m.output(S::Sem::kTessOuter), oi = m.output(S::Sem::kTessInner, 0, 3);
    const uint32_t r = m.temp(), a = m.temp(), f = m.temp(), b = m.temp();
    const uint8_t xxxx = S::swz(0, 0, 0, 0);
    m.emit(S::Op::kISub, S::rdst(r, 1), S::isrc(pv, xxxx), S::msrc(m.imm_u(1, 1, 1, 1)));
    m.emit(S::Op::kIMin, S::rdst(r, 1), S::isrc(inv, xxxx), S::rsrc(r, xxxx));
    S::Src rel = S::gsrc(0, i0);
    rel.rel = r, rel.rel_comp = 0;
    m.emit(S::Op::kI2F, S::rdst(f), S::isrc(pid, xxxx));
    m.emit(S::Op::kMul, S::rdst(f), S::rsrc(f), S::msrc(m.imm_f(100, 100, 100, 100)));
    m.emit(S::Op::kMad, S::rdst(a), S::gsrc(0, i1), S::msrc(m.imm_f(0.25f, 0.25f, 0.25f, 0.25f)), S::rsrc(f));
    m.emit(S::Op::kAdd, S::odst(o0), rel, S::rsrc(a));
    m.emit(S::Op::kMov, S::odst(o2), S::msrc(m.imm_f(7, 7, 7, 7)));
    m.emit(S::Op::kBarrier);
    m.emit(S::Op::kI2F, S::rdst(b), S::isrc(inv, xxxx));
    m.emit(S::Op::kMad, S::odst(o1), S::vosrc(0, o0), S::msrc(m.imm_f(2, 2, 2, 2)), S::rsrc(b));
    m.emit(S::Op::kI2F, S::rdst(b, 3), S::isrc(pid, xxxx));
    m.emit(S::Op::kI2F, S::rdst(b, 2), S::isrc(pv, xxxx));
    m.emit(S::Op::kMov, S::rdst(b, 12), S::msrc(m.imm_f(5, 5, 5, 6)));
    m.emit(S::Op::kMov, S::odst(op), S::rsrc(b));
    m.emit(S::Op::kMov, S::odst(oo), S::msrc(m.imm_f(outer[0], outer[1], outer[2], outer[3])));
    m.emit(S::Op::kMov, S::odst(oi, 3), S::msrc(m.imm_f(inner[0], inner[1], 0, 0)));
    m.emit(S::Op::kRet);
    return m;
}

// TES: position from generic 0 of vertices 0 and 1 (relative), generic 1 of the last vertex and patch 0; the domain
// point, levels, patch id and inner levels as varyings
inline S::Module tes_module(S::Domain dom, S::Spacing sp, uint32_t ocp) {
    S::Module m;
    m.stage = S::Stage::kTessEval, m.domain = dom, m.spacing = sp, m.ccw = false;
    const uint32_t tc = m.input(S::Sem::kTessCoord, 0, S::Interp::kSmooth, 7);
    const uint32_t g1 = m.input(S::Sem::kGeneric, 1), g0 = m.input(S::Sem::kGeneric, 0);
    const uint32_t p0 = m.input(S::Sem::kPatch, 0), lo = m.input(S::Sem::kTessOuter);
    const uint32_t pid = m.input(S::Sem::kPrimitiveId, 0, S::Interp::kFlat, 1);
    const bool inner = dom != S::Domain::kIsolines;
    const uint32_t li = inner ? m.input(S::Sem::kTessInner, 0, S::Interp::kSmooth, 3) : 0u;
    const uint32_t opos = m.output(S::Sem::kPosition), o0 = m.output(S::Sem::kGeneric, 0), o1 = m.output(S::Sem::kGeneric, 1);
    const uint32_t o2 = inner ? m.output(S::Sem::kGeneric, 2) : 0u;
    const uint32_t a = m.temp(), r = m.temp(), q = m.temp();
    m.emit(S::Op::kMov, S::rdst(r, 1), S::msrc(m.imm_u(1, 1, 1, 1)));
    S::Src rel = S::gsrc(0, g0);
    rel.rel = r, rel.rel_comp = 0;
    m.emit(S::Op::kMad, S::rdst(a), S::gsrc(0, g0), S::isrc(tc, S::swz(0, 0, 0, 0)), S::isrc(p0));
    m.emit(S::Op::kMad, S::rdst(a), rel, S::isrc(tc, S::swz(1, 1, 1, 1)), S::rsrc(a));
    m.emit(S::Op::kMad, S::odst(opos), S::gsrc(ocp - 1u, g1), S::isrc(tc, S::swz(2, 2, 2, 2)), S::rsrc(a));
    m.emit(S::Op::kMov, S::odst(o0), S::isrc(tc));
    m.emit(S::Op::kI2F, S::rdst(q, 4), S::isrc(pid, S::swz(0, 0, 0, 0)));
    m.emit(S::Op::kMov, S::rdst(q, 3), S::isrc(lo));
    m.emit(S::Op::kMov, S::rdst(q, 8), S::isrc(p0, S::swz(1, 1, 1, 1)));
    m.emit(S::Op::kMov, S::odst(o1), S::rsrc(q));
    if (inner) m.emit(S::Op::kMov, S::odst(o2), S::isrc(li, S::swz(0, 1, 0, 1)));
    m.emit(S::Op::kRet);
    return m;
}

inline bool near(float got, float want) { return std::fabs(got - want) <= 1e-4f * (1.0f + std::fabs(want)); }

struct Case {
    S::Domain dom;
    S::Spacing sp;
    uint32_t icp, ocp, patches;
    float outer[4], inner[2];
};

// One draw of c.patches patches; err says what differs
inline bool run_case(GcnDev* d, const Case& c, std::string& err, uint32_t& points) {
    char buf[160];
    auto bad = [&](const char* fmt, auto... a) { std::snprintf(buf, sizeof buf, fmt, a...), err = buf; return false; };
    const S::Module vm = vs_module(), cm = tcs_module(c.ocp, c.outer, c.inner), em = tes_module(c.dom, c.sp, c.ocp);
    // the inputs keying the variants, as shader_upload takes them
    gpu::Vec<GcnGsIn> tcs_in, tes_vtx, tes_patch;
    for (const S::Io& in : cm.inputs)
        if (!S::prim_input(in.sem)) (void)tcs_in.push({in.sem, in.index});
    for (const S::Io& in : em.inputs) {
        if (S::patch_io(in.sem)) (void)tes_patch.push({in.sem, in.index});
        else if (!S::prim_input(in.sem)) (void)tes_vtx.push({in.sem, in.index});
    }
    GcnShaderProg lp, hp, ep;
    GcnPipeShader lm{}, hm{}, emt{};
    GcnCgOpts lo, ho;
    lo.ls = tcs_in.data(), lo.ls_slots = tcs_in.size();
    ho.hs = true, ho.tes_domain = static_cast<uint8_t>(c.dom);
    ho.tes_vtx = tes_vtx.data(), ho.tes_vtx_n = tes_vtx.size(), ho.tes_patch = tes_patch.data(), ho.tes_patch_n = tes_patch.size();
    if (!gcn_compile_pipe_shader(GcnGen::kVi, vm, lp, lm, lo)) return bad("LS compile");
    if (!gcn_compile_pipe_shader(GcnGen::kVi, cm, hp, hm, ho)) return bad("HS compile");
    if (!gcn_compile_pipe_shader(GcnGen::kVi, em, ep, emt)) return bad("TES compile");
    if (!lm.ls || !hm.hs || hm.lds_in_stride != lm.lds_in_stride || emt.tess_vtx_slots != hm.tess_vtx_slots ||
        emt.tess_patch_slots != hm.tess_patch_slots || !emt.tes_primid)
        return bad("variant meta");
    TessLayout tl;
    if (!tess_layout(d, &hm, c.icp, true, tl)) return bad("layout");
    const uint32_t np = tl.patches, wgs = (c.patches + np - 1u) / np, wgb = gcn_offchip_wg_bytes(d);
    if (tl.lds > 32768u || offchip_bytes(c.ocp, hm.tess_vtx_slots, hm.tess_patch_slots, np) > wgb)
        return bad("layout limits np %u", np);
    const uint32_t no = S::outer_levels(c.dom), ni = c.dom == S::Domain::kTriangles ? 1u : c.dom == S::Domain::kQuads ? 2u : 0u;
    const uint32_t tf_wg = (4u + np * (no + ni) * 4u + 15u) & ~15u;
    // memory: TES table at 0, tess table at 0x200, the TF ring at 0x1000, the offchip ring after it
    const uint32_t tf_at = 0x1000u, oc_at = (tf_at + wgs * tf_wg + 0xFFFu) & ~0xFFFu, oc_bytes = wgs * wgb;
    std::vector<uint8_t> mem(oc_at + oc_bytes, 0xCD);
    std::memset(mem.data(), 0, 0x1000u);
    write_ring_vsharp(reinterpret_cast<volatile uint32_t*>(&mem[kGcnVtxTessOff]), oc_at, 0u, oc_bytes, false, 0u, GcnGen::kVi);
    write_ring_vsharp(reinterpret_cast<volatile uint32_t*>(&mem[0x200]), oc_at, 0u, oc_bytes, false, 0u, GcnGen::kVi);
    write_ring_vsharp(reinterpret_cast<volatile uint32_t*>(&mem[0x210]), tf_at, 0u, wgs * tf_wg, false, 0u, GcnGen::kVi);
    auto code = [](const GcnShaderProg& p) { return std::vector<uint32_t>(p.code.data(), p.code.data() + p.count); };
    auto wave = [&](const GcnShaderProg& p, std::vector<uint8_t>* lds) {
        auto e = std::make_unique<GcnEmu>();
        e->code = code(p), e->memp = &mem, e->mc_base = 0, e->lds = lds;
        for (uint32_t& r : e->s) r = 0xBADC0DE5u;
        for (uint32_t& r : e->v) r = 0x7FBADBADu;
        e->exec = 0, e->pc = 0;
        return e;
    };
    for (uint32_t w = 0; w < wgs; ++w) {
        const uint32_t p0 = w * np, npw = c.patches - p0 < np ? c.patches - p0 : np;
        std::vector<uint8_t> lds(tl.lds, 0xA5);
        // LS: the patches' input vertices in order, RelAutoIndex their place in the workgroup
        const uint32_t nv = npw * c.icp;
        for (uint32_t b = 0; b < nv; b += 64u) {
            auto e = wave(lp, &lds);
            for (uint32_t k = 0; k < 7u; ++k) e->s[k] = 0u;
            e->s[7] = 0u;
            for (uint32_t l = 0; l < 64u && b + l < nv; ++l)
                e->exec |= 1ull << l, e->V(0, int(l)) = p0 * c.icp + b + l, e->V(1, int(l)) = b + l, e->V(2, int(l)) = 0u;
            if (!e->run() || !e->done) return bad("LS: %s", e->err.c_str());
        }
        // HS: the waves of the workgroup run to each barrier together
        const uint32_t nt = npw * c.ocp, waves = (nt + 63u) / 64u;
        std::vector<std::unique_ptr<GcnEmu>> hw;
        for (uint32_t i = 0; i < waves; ++i) {
            auto e = wave(hp, &lds);
            const uint32_t sg[15] = {0x200u, 0u, 0u, 0u, 0u, 0u, tl.hs[0], tl.hs[1], tl.hs[2], tl.hs[3], tl.hs[4], tl.hs[5],
                                     w * wgb, w * tf_wg, 0u};
            for (uint32_t k = 0; k < 15u; ++k) e->s[k] = sg[k];
            for (uint32_t l = 0; l < 64u && i * 64u + l < nt; ++l) {
                const uint32_t t = i * 64u + l;
                e->exec |= 1ull << l, e->V(0, int(l)) = p0 + t / c.ocp, e->V(1, int(l)) = t / c.ocp | (t % c.ocp) << 8;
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
        // the TF ring: the control word, then each patch's factors
        uint32_t cw;
        std::memcpy(&cw, &mem[tf_at + w * tf_wg], 4);
        if (cw != 0x80000000u) return bad("TF control word %08x", cw);
        for (uint32_t rp = 0; rp < npw; ++rp) {
            float f[6] = {};
            std::memcpy(f, &mem[tf_at + w * tf_wg + 4u + rp * (no + ni) * 4u], (no + ni) * 4u);
            float ou[4] = {}, in[2] = {};
            for (uint32_t k = 0; k < no; ++k) ou[k] = f[k];
            for (uint32_t k = 0; k < ni; ++k) in[k] = f[no + k];
            if (c.dom == S::Domain::kIsolines) std::swap(ou[0], ou[1]);
            gpu::tess::Patch got, want;
            if (!gpu::tess::tessellate(c.dom, c.sp, false, false, ou, in, got) ||
                !gpu::tess::tessellate(c.dom, c.sp, false, false, c.outer, c.inner, want))
                return bad("tessellate");
            if (got.points.size() != want.points.size() || got.index.size() != want.index.size()) return bad("TF points");
            for (uint32_t k = 0; k < got.points.size(); ++k)
                if (got.points[k].u != want.points[k].u || got.points[k].v != want.points[k].v) return bad("TF point %u", k);
            // TES: the patch's domain points, 64 per wave
            const uint32_t pid = p0 + rp;
            for (uint32_t b = 0; b < want.points.size(); b += 64u) {
                auto e = wave(ep, nullptr);
                const uint32_t sg[12] = {0u, 0u, 0u, 0u, 0u, 0u, tl.tes[0], tl.tes[1], tl.tes[2], tl.tes[3], w * wgb, 0u};
                for (uint32_t k = 0; k < 12u; ++k) e->s[k] = sg[k];
                for (uint32_t l = 0; l < 64u && b + l < want.points.size(); ++l) {
                    e->exec |= 1ull << l;
                    e->V(0, int(l)) = GcnEmu::u(want.points[b + l].u), e->V(1, int(l)) = GcnEmu::u(want.points[b + l].v);
                    e->V(2, int(l)) = rp, e->V(3, int(l)) = pid;
                }
                const uint64_t lanes = e->exec;
                if (!e->run() || !e->done) return bad("TES: %s", e->err.c_str());
                const GcnEmu::Export* x[4] = {};
                for (const GcnEmu::Export& xe : e->exports) {
                    if (xe.target == 12u) x[0] = &xe;
                    for (uint32_t k = 0; k < emt.num_params; ++k)
                        if (xe.target == 32u + k && emt.varyings[k].sem == S::Sem::kGeneric && emt.varyings[k].index < 3u)
                            x[1u + emt.varyings[k].index] = &xe;
                }
                if (!x[0] || !x[1] || !x[2] || (ni && !x[3])) return bad("TES exports");
                // the TCS outputs of the patch
                auto vid = [&](uint32_t j) { return pid * c.icp + j; };
                auto o0 = [&](uint32_t i, uint32_t k) {
                    const uint32_t j = i < c.icp - 1u ? i : c.icp - 1u;
                    return vs_g0(vid(j)).c[k] + vs_g1(vid(0)).c[k] * 0.25f + 100.0f * float(pid);
                };
                auto o1 = [&](uint32_t i, uint32_t k) { return 2.0f * o0(0, k) + float(i); };
                const float pt[4] = {float(pid), float(c.icp), 5.0f, 6.0f};
                for (uint32_t l = 0; l < 64u; ++l) {
                    if (!(lanes >> l & 1u)) continue;
                    const float u = want.points[b + l].u, v = want.points[b + l].v;
                    const float tz = c.dom == S::Domain::kTriangles ? 1.0f - u - v : 0.0f;
                    for (uint32_t k = 0; k < 4u; ++k) {
                        const float pos = o1(c.ocp - 1u, k) * tz + (o0(1, k) * v + (o0(0, k) * u + pt[k]));
                        const float tcw[4] = {u, v, tz, 0.0f};
                        const float v1[4] = {c.outer[0], c.outer[1], float(pid), pt[1]};
                        if (!near(GcnEmu::f(x[0]->val[k][l]), pos)) return bad("pos patch %u point %u c%u: %g, %g", pid, b + l, k, GcnEmu::f(x[0]->val[k][l]), pos);
                        if (!near(GcnEmu::f(x[1]->val[k][l]), tcw[k])) return bad("tess coord patch %u point %u", pid, b + l);
                        if (!near(GcnEmu::f(x[2]->val[k][l]), v1[k])) return bad("levels patch %u c%u: %g, %g", pid, k, GcnEmu::f(x[2]->val[k][l]), v1[k]);
                        if (ni && !near(GcnEmu::f(x[3]->val[k][l]), c.inner[k & 1u]))
                            return bad("inner patch %u", pid);
                    }
                }
                points += static_cast<uint32_t>(__builtin_popcountll(lanes));
            }
        }
    }
    return true;
}

} // namespace tesscheck

static void tess_emu_tests() {
    using namespace tesscheck;
    const GcnGen g0 = g_d->gen;
    g_d->gen = GcnGen::kCik; // Kabini's layout: one SE, 512-byte LDS granules
    const S::Domain doms[3] = {S::Domain::kTriangles, S::Domain::kQuads, S::Domain::kIsolines};
    const S::Spacing sps[3] = {S::Spacing::kEqual, S::Spacing::kFractionalOdd, S::Spacing::kFractionalEven};
    uint32_t points = 0, cases = 0;
    for (S::Domain dm : doms)
        for (S::Spacing sp : sps) {
            // 4 output vertices: 48 patches of 3 waves a workgroup, the last workgroup partly filled
            const Case cs[2] = {{dm, sp, 3u, 4u, 61u, {3.3f, 2.0f, 4.7f, 1.5f}, {2.5f, 3.2f}},
                                {dm, sp, 5u, 2u, 7u, {1.0f, 6.0f, 2.2f, 3.0f}, {1.0f, 4.4f}}};
            for (const Case& c : cs) {
                std::string err;
                const bool ok = run_case(g_d, c, err, points);
                if (!ok)
                    std::printf("tess dom %u spacing %u icp %u ocp %u: %s\n", unsigned(c.dom), unsigned(c.sp), c.icp, c.ocp,
                                err.c_str());
                CHECK(ok);
                cases += ok;
            }
        }
    std::printf("tessellation: %u cases, %u TES lanes\n", cases, points);
    g_d->gen = g0;
}
