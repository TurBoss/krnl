// Tessellation shaders of the intel-xe compiler host test: the patch URB entries and the vertices against the IR interpreter
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/spirv.h"

using ir::Domain;

struct HsLayout {
    eu::PatchLayout l;
    uint32_t slot(const ir::Io& io, uint32_t vertex) const {
        if (io.sem == Sem::kTessOuter) return 0;
        if (io.sem == Sem::kTessInner) return 1;
        const bool whole = ir::patch_io(io.sem);
        const auto& s = whole ? l.patch : l.vertex;
        for (uint32_t k = 0; k < s.size(); ++k)
            if (s[k].sem == io.sem && s[k].index == io.index) return 2 + k + (whole ? 0 : uint32_t(l.patch.size()) + vertex * uint32_t(l.vertex.size()));
        return ~0u;
    }
};

static bool compile_tess(const char* name, const Module& m, eu::CgOptions cg, eu::Program& prog, std::vector<eu::Inst>& insts) {
    const char* err = nullptr;
    CHECK(ir::validate(m, &err), "%s: invalid module: %s", name, err);
    if (err) return false;
    gpu::Vec<eu::Inst> list;
    cg.optimize = g_optimize;
    if (g_max_grfs) cg.max_grfs = g_max_grfs;
    err = eu::cg::compile_width(m, cg, 8, prog, &list);
    CHECK(!err, "%s: compile failed: %s", name, err);
    if (err) return false;
    ++g_programs, g_insts += prog.insts, g_spilled += prog.spilled != 0;
    std::vector<uint32_t> code(prog.code.begin(), prog.code.end());
    const bool ok = mesa_validate(name, code);
    CHECK(ok, "%s: Mesa validator", name);
    if (getenv("XE_CG_DUMP") && !std::strcmp(getenv("XE_CG_DUMP"), name)) {
        std::vector<char> txt(1 << 20);
        brwcheck_disasm(code.data(), code.size() * 4, txt.data(), txt.size());
        std::printf("--- %s\n%s", name, txt.data());
    }
    insts.assign(list.begin(), list.end());
    bool loops = false;
    for (const eu::Inst& i : list) loops |= i.op == eu::Op::kWhile;
    if (!loops) {
        ++g_hazard_checked;
        std::string why;
        const bool hz = hazard_check(list, why);
        CHECK(hz, "%s: SWSB hazard: %s", name, why.c_str());
    }
    return ok;
}

static std::vector<std::vector<uint8_t>> tess_cbufs(const Module& m, const std::vector<uint8_t>* cbufs) {
    std::vector<std::vector<uint8_t>> cb(m.cbufs.size());
    for (size_t b = 0; b < m.cbufs.size(); ++b) {
        cb[b].assign(m.cbufs[b].vec4s * 16, 0);
        if (cbufs && cbufs[b].size()) std::memcpy(cb[b].data(), cbufs[b].data(), std::min(cb[b].size(), cbufs[b].size()));
    }
    return cb;
}
static void tess_consts(eusim::Machine& sm, const Module& m, const eu::Program& prog, const std::vector<std::vector<uint8_t>>& cb) {
    for (size_t k = 0; k < prog.push.size(); ++k)
        for (uint32_t c = 0; c < 4 && prog.push[k].binding == eu::kDriverCb; ++c)
            sm.set(prog.grf_start + uint32_t(k / 2), uint32_t(k % 2 * 4 + c), image_word(prog.push[k], c));
    for (size_t b = 0; b < m.cbufs.size(); ++b) {
        for (size_t k = 0; k < prog.push.size(); ++k)
            if (m.cbufs[b].binding == prog.push[k].binding)
                std::memcpy(sm.g + (prog.grf_start + k / 2) * 32 + k % 2 * 16, cb[b].data() + prog.push[k].vec4 * 16, 16);
        for (size_t k = 0; k < prog.pull.size(); ++k)
            if (m.cbufs[b].binding == prog.pull[k]) sm.buf[k] = cb[b];
    }
}

static uint32_t g_hs_barriers, g_hs_patches, g_ds_vertices, g_hs_reads, g_hs_writes;

// Control shader m for patches of nv vertices: a patch in each channel, a thread per invocation, switching at barriers
static bool diff_hs(const char* name, const Module& m, uint32_t nv, bool isolines, unsigned trials, const RunOpts& o,
                    const std::vector<uint8_t>* cbufs = nullptr, eu::Program* info = nullptr) {
    gpu::Vec<eu::VueSlot> vue;
    for (size_t i = m.inputs.size(); i-- > 0;) {
        const ir::Io& io = m.inputs[i];
        if (io.sem == Sem::kPosition || io.sem == Sem::kPointSize || ir::prim_input(io.sem)) continue;
        vue.push({io.sem, io.index}), vue.push({Sem::kFog, uint8_t(i + 40)});
    }
    eu::CgOptions cg = o.cg;
    cg.prev_vue = &vue, cg.patch_vertices = nv, cg.domain = isolines ? ir::Domain::kIsolines : ir::Domain::kTriangles;
    eu::Program prog;
    std::vector<eu::Inst> insts;
    if (!compile_tess(name, o.hw ? *o.hw : m, cg, prog, insts)) return false;
    const uint32_t no = uint32_t(m.outputs.size()), ni = uint32_t(m.inputs.size()), n = m.patch_vertices;
    HsLayout lay;
    for (const eu::VueSlot& s : prog.patch.patch) lay.l.patch.push(s);
    for (const eu::VueSlot& s : prog.patch.vertex) lay.l.vertex.push(s);
    lay.l.vertices = prog.patch.vertices;
    bool ok = true;
    CHECK(prog.gs_invocations == n && lay.l.vertices == n && prog.gs_entry_rows == (lay.l.owords() + 3) / 4, "%s: entry of %u rows", name, prog.gs_entry_rows);
    ir::interp::Program* ip = ir::interp::create(m);
    CHECK(ip, "%s: interp", name);
    const auto cb = tess_cbufs(m, cbufs);
    g_hw.m = &m, g_hw.fs = false;
    Rng rng{0x51ed270b7ull ^ uint64_t(std::strlen(name)) * 0x100000001b3ull};
    for (unsigned trial = 0; trial < trials && ok; ++trial) {
        const uint32_t lanes = trial & 1 ? 0xff : trial & 2 ? 0x2d : 0x01;
        std::vector<uint32_t> in(ni * 32 * 4 * 8), prim(8);
        auto V = [&](uint32_t i, uint32_t v, uint32_t c, uint32_t l) -> uint32_t& { return in[((i * 32 + v) * 4 + c) * 8 + l]; };
        std::vector<eusim::Machine> th(n);
        for (uint32_t& p : prim) p = rng.next() & 0xffff;
        for (uint32_t i = 0; i < ni; ++i)
            for (uint32_t v = 0; v < nv; ++v)
                for (uint32_t c = 0; c < 4; ++c)
                    for (uint32_t l = 0; l < 8; ++l)
                        V(i, v, c, l) = m.inputs[i].sem == Sem::kPointSize && c ? 0 : m.inputs[i].index == 7 ? rng.next() % nv : U(rng.f(-2, 2));
        const uint32_t barrier = rng.next() & 0x7f;
        for (uint32_t t = 0; t < n; ++t) {
            eusim::Machine& sm = th[t];
            sm.gs = true, sm.hs_threads = n, sm.dispatch = lanes, sm.tex = hw_tex;
            for (uint32_t l = 0; l < 8; ++l) sm.set(0, l, 0x55aa0000u + l), sm.set(1, l, 0x100 + l), sm.set(2, l, prim[l]);
            sm.set(0, 2, 1u << 31 | barrier << 24 | 1u << 23 | t << 16 | 0xbeefu);
            sm.set(0, 3, 0xabcd0005u), sm.set(0, 5, eusim::Machine::kScratchAt | 0x2au);
            sm.scratch.assign(prog.scratch, 0xcc);
            const uint32_t first = 2 + prog.gs_prim_id;
            CHECK(prog.grf_start == first + nv, "%s: grf_start %u", name, prog.grf_start);
            for (uint32_t v = 0; v < nv; ++v)
                for (uint32_t l = 0; l < 8; ++l) {
                    sm.set(first + v, l, 0x200 + v * 8 + l);
                    auto& u = sm.vin[v][l];
                    u.assign((2 + vue.size()) * 4, 0x7fc0dead);
                    for (uint32_t i = 0; i < ni; ++i) {
                        const ir::Io& io = m.inputs[i];
                        if (ir::prim_input(io.sem)) continue;
                        uint32_t s = 0;
                        if (io.sem == Sem::kPointSize) {
                            u[3] = V(i, v, 0, l);
                            continue;
                        }
                        if (io.sem == Sem::kPosition) s = 1;
                        else {
                            while (vue[s].sem != io.sem || vue[s].index != io.index) ++s;
                            s += 2;
                        }
                        for (uint32_t c = 0; c < 4; ++c) u[s * 4 + c] = V(i, v, c, l);
                    }
                }
            tess_consts(sm, m, prog, cb);
        }
        eusim::Compute none;
        MemState hw = MemState::now();
        hw.swap(), storage(m, none), hw.swap();
        std::vector<uint32_t> entry[8];
        std::vector<bool> set[8];
        for (uint32_t l = 0; l < 8; ++l) entry[l].assign(prog.gs_entry_rows * 16, 0xdeadbeefu), set[l].assign(prog.gs_entry_rows * 16, false);
        std::vector<bool> done(n);
        for (eusim::Machine& sm : th) sm.cs = &none, sm.start(insts);
        uint32_t phases = 0;
        for (bool more = true; more && ok; ++phases) {
            more = false;
            for (uint32_t k = 0; k < n && ok; ++k) { // threads run in another order after each barrier
                const uint32_t t = phases & 1 ? n - 1 - k : k;
                if (done[t]) continue;
                eusim::Machine& sm = th[t];
                for (uint32_t l = 0; l < 8; ++l) sm.entry[l].swap(entry[l]), sm.entry_set[l].swap(set[l]);
                done[t] = sm.resume(insts);
                for (uint32_t l = 0; l < 8; ++l) sm.entry[l].swap(entry[l]), sm.entry_set[l].swap(set[l]);
                more |= !done[t];
                CHECK(sm.error.empty(), "%s trial %u invocation %u: simulator: %s", name, trial, t, sm.error.c_str());
                ok &= sm.error.empty();
                g_hs_barriers += !done[t];
                CHECK(done[t] || sm.fences[0] >= sm.barriers, "%s: barrier without fence", name);
            }
        }
        for (eusim::Machine& sm : th) g_hs_reads += sm.urb_reads, g_hs_writes += sm.urb_writes;
        for (uint32_t l = 0; l < 8 && ok; ++l) {
            if (!(lanes >> l & 1)) {
                bool any = false;
                for (const bool b : set[l]) any |= b;
                CHECK(!any, "%s: patch %u is off but written", name, l);
                continue;
            }
            ++g_hs_patches;
            std::vector<uint32_t> mem(n * no * 4, 0xdeadbeefu);
            std::vector<ir::interp::Machine> im((n + 3) / 4);
            std::vector<bool> fin(im.size());
            for (uint32_t q = 0; q < im.size(); ++q) {
                im[q].bind(ip), im[q].set_tex(ir_tex, nullptr), im[q].set_mem(ir_mem, nullptr);
                for (size_t b = 0; b < m.cbufs.size(); ++b) im[q].set_cbuf(m.cbufs[b].binding, cb[b].data(), cb[b].size());
                uint32_t ids[4];
                for (uint32_t k = 0; k < 4; ++k) ids[k] = q * 4 + k;
                im[q].set_patch(mem.data(), ids, 4);
                for (uint32_t i = 0; i < ni; ++i)
                    for (uint32_t v = 0; v < (ir::prim_input(m.inputs[i].sem) ? 1 : nv); ++v)
                        for (uint32_t c = 0; c < 4; ++c)
                            for (uint32_t k = 0; k < 4; ++k) {
                                const Sem s = m.inputs[i].sem;
                                im[q].in(i, v)->v[c][k] = s == Sem::kInvocationId ? ids[k] : s == Sem::kPrimitiveId ? prim[l] : s == Sem::kPatchVertices ? nv : V(i, v, c, l);
                            }
                im[q].start(n - q * 4 >= 4 ? 0xf : (1u << (n - q * 4)) - 1, false, true);
            }
            for (bool more = true; more;) {
                more = false;
                for (uint32_t q = 0; q < im.size(); ++q)
                    if (!fin[q]) fin[q] = im[q].resume(), more |= !fin[q];
            }
            if (l == 31 - uint32_t(__builtin_clz(lanes))) CHECK(hw.same(), "%s trial %u: memory differs", name, trial);
            if (l == 31 - uint32_t(__builtin_clz(lanes))) g_store_msgs += none.writes + none.atomics;
            for (uint32_t oi = 0; oi < no && ok; ++oi)
                for (uint32_t v = 0; v < (ir::patch_io(m.outputs[oi].sem) ? 1 : n); ++v)
                    for (uint32_t c = 0; c < 4; ++c) {
                        const bool outer = m.outputs[oi].sem == Sem::kTessOuter;
                        const uint32_t dw = lay.slot(m.outputs[oi], v) * 4 + (isolines && outer && c < 2 ? 1 - c : c);
                        const uint32_t w = mem[(v * no + oi) * 4 + c], h = entry[l][dw];
                        if (dw == 6 || close_bits(w, h, o.rel, o.exact)) continue; // the last write of a thread goes there
                        CHECK(false, "%s trial %u patch %u: %s %u.%c of vertex %u: ir %08x hw %08x", name, trial, l, sem_name(m.outputs[oi].sem),
                              m.outputs[oi].index, "xyzw"[c], v, w, h);
                        ok = false;
                    }
        }
    }
    if (!o.quiet && !g_max_grfs && g_optimize)
        std::printf("  %-28s hs     insts %4u push %2u rows %3u %u to %u vertices%s\n", name, prog.insts, prog.push_regs, prog.gs_entry_rows, nv, n,
                    ok ? "" : "  MISMATCH");
    ir::interp::destroy(ip);
    if (info) *info = static_cast<eu::Program&&>(prog);
    return ok;
}

static bool diff_ds(const char* name, const Module& m, uint32_t nv, unsigned trials, const RunOpts& o, const std::vector<uint8_t>* cbufs = nullptr,
                    eu::Program* info = nullptr) {
    HsLayout lay;
    lay.l.vertices = nv;
    for (size_t i = m.inputs.size(); i-- > 0;) {
        const ir::Io& io = m.inputs[i];
        if (io.sem == Sem::kTessOuter || io.sem == Sem::kTessInner || (ir::prim_input(io.sem) && io.sem != Sem::kPatch)) continue;
        auto& to = io.sem == Sem::kPatch ? lay.l.patch : lay.l.vertex;
        to.push({io.sem, io.index}), to.push({Sem::kFog, uint8_t(i + 40)});
    }
    eu::CgOptions cg = o.cg;
    cg.prev_patch = &lay.l;
    eu::Program prog;
    std::vector<eu::Inst> insts;
    if (!compile_tess(name, o.hw ? *o.hw : m, cg, prog, insts)) return false;
    CHECK(prog.grf_start == 5, "%s: grf_start %u", name, prog.grf_start);
    ir::interp::Program* ip = ir::interp::create(m);
    ir::interp::Machine im;
    CHECK(ip && im.bind(ip), "%s: interp bind", name);
    im.set_tex(ir_tex, nullptr), im.set_mem(ir_mem, nullptr);
    const auto cb = tess_cbufs(m, cbufs);
    for (size_t b = 0; b < m.cbufs.size(); ++b) im.set_cbuf(m.cbufs[b].binding, cb[b].data(), cb[b].size());
    g_hw.m = &m, g_hw.fs = false;
    const uint32_t ni = uint32_t(m.inputs.size()), no = uint32_t(m.outputs.size());
    Rng rng{0x7a3d99b1ull ^ uint64_t(std::strlen(name)) * 0x100000001b3ull};
    bool ok = true;
    for (unsigned trial = 0; trial < trials && ok; ++trial) {
        const uint32_t lanes = trial & 1 ? 0xff : trial & 2 ? 0x6d : 0x01;
        eusim::Machine sm;
        sm.gs = true, sm.dispatch = lanes, sm.tex = hw_tex;
        for (uint32_t l = 0; l < 8; ++l) sm.set(0, l, 0x55aa0000u + l), sm.set(4, l, 0x100 + l);
        const uint32_t prim = rng.next() & 0xffff;
        sm.set(0, 0, 0x300), sm.set(0, 1, prim), sm.set(0, 3, 0xabcd0005u), sm.set(0, 5, eusim::Machine::kScratchAt | 0x2au);
        sm.scratch.assign(prog.scratch, 0xcc);
        sm.ds_patch.assign(lay.l.owords() * 4, 0x7fc0dead);
        float uvw[3][8];
        for (uint32_t l = 0; l < 8; ++l) {
            for (uint32_t c = 0; c < 2; ++c) uvw[c][l] = rng.f(0, 0.5f);
            uvw[2][l] = m.domain == Domain::kTriangles ? 1 - uvw[0][l] - uvw[1][l] : 0;
            for (uint32_t c = 0; c < 3; ++c) sm.set(1 + c, l, m.domain != Domain::kTriangles && c == 2 ? 0x7fc0dead : U(uvw[c][l]));
        }
        for (uint32_t i = 0; i < ni; ++i) {
            const ir::Io& io = m.inputs[i];
            const bool one = ir::prim_input(io.sem);
            for (uint32_t v = 0; v < (one ? 1 : nv); ++v)
                for (uint32_t c = 0; c < 4; ++c) {
                    const uint32_t x = io.sem == Sem::kPrimitiveId ? prim : io.sem == Sem::kPatchVertices ? nv : io.index == 7 ? rng.next() % nv : U(rng.f(-2, 2));
                    for (uint32_t l = 0; l < 4; ++l) im.in(i, v)->v[c][l] = x;
                    if (one && !ir::patch_io(io.sem)) continue;
                    const bool flip = m.domain == Domain::kIsolines && io.sem == Sem::kTessOuter && c < 2;
                    sm.ds_patch[lay.slot(io, v) * 4 + (flip ? 1 - c : c)] = x;
                }
        }
        tess_consts(sm, m, prog, cb);
        for (uint32_t l = 0; l < 8; ++l) sm.entry[l].assign(prog.vue_slots * 4, 0xdeadbeefu), sm.entry_set[l].assign(prog.vue_slots * 4, false);
        std::vector<uint32_t> want(no * 4 * 8);
        eusim::Compute mem;
        MemState hw = MemState::now();
        hw.swap(), sm.cs = storage(m, mem), hw.swap();
        for (uint32_t q = 0; q < 2; ++q) {
            for (uint32_t i = 0; i < ni; ++i)
                for (uint32_t c = 0; c < 4 && m.inputs[i].sem == Sem::kTessCoord; ++c)
                    for (uint32_t l = 0; l < 4; ++l) im.in(i, 0)->v[c][l] = c < 3 ? U(uvw[c][q * 4 + l]) : 0;
            im.run(lanes >> (q * 4) & 0xf, false);
            for (uint32_t oi = 0; oi < no; ++oi)
                for (uint32_t c = 0; c < 4; ++c)
                    for (uint32_t l = 0; l < 4; ++l) want[(oi * 4 + c) * 8 + q * 4 + l] = im.out(oi)->v[c][l];
        }
        sm.run(insts);
        CHECK(hw.same(), "%s trial %u: memory differs", name, trial);
        g_store_msgs += mem.writes + mem.atomics;
        CHECK(sm.error.empty(), "%s trial %u: simulator: %s", name, trial, sm.error.c_str());
        ok &= sm.error.empty();
        for (uint32_t l = 0; l < 8 && ok; ++l) {
            if (!(lanes >> l & 1)) continue;
            ++g_ds_vertices;
            ok &= check_dists(name, m, prog, [&](uint32_t i, uint32_t c) { return want[(i * 4 + c) * 8 + l]; }, sm.entry[l].data(), o);
            for (uint32_t oi = 0; oi < no; ++oi) {
                const ir::Io& io = m.outputs[oi];
                const bool one = io.sem == Sem::kPointSize || io.sem == Sem::kLayer || io.sem == Sem::kViewport;
                uint32_t slot = 0, at = 0;
                if (io.sem == Sem::kPosition) slot = 1;
                else if (one) at = io.sem == Sem::kLayer ? 1 : io.sem == Sem::kViewport ? 2 : 3;
                else {
                    while (slot < prog.vue.size() && (prog.vue[slot].sem != io.sem || prog.vue[slot].index != io.index)) ++slot;
                    slot += 2;
                }
                for (uint32_t c = 0; c < (one ? 1 : 4); ++c) {
                    if (!(io.mask >> c & 1)) continue;
                    const uint32_t w = want[(oi * 4 + c) * 8 + l], h = sm.entry[l][slot * 4 + at + c];
                    if (close_bits(w, h, o.rel, o.exact)) continue;
                    CHECK(false, "%s trial %u lane %u: %s %u.%c: ir %08x hw %08x", name, trial, l, sem_name(io.sem), io.index, "xyzw"[c], w, h);
                    ok = false;
                }
            }
        }
    }
    if (!o.quiet && !g_max_grfs && g_optimize)
        std::printf("  %-28s ds     insts %4u push %2u slots %u, %u vertices%s\n", name, prog.insts, prog.push_regs, prog.vue_slots, nv, ok ? "" : "  MISMATCH");
    ir::interp::destroy(ip);
    if (info) *info = static_cast<eu::Program&&>(prog);
    return ok;
}

static ir::Src vsrc(ir::Src s, uint32_t vertex, uint32_t rel = ir::kNoRel, uint8_t comp = 0) {
    s.buf = uint16_t(vertex), s.rel = rel, s.rel_comp = comp;
    return s;
}
static ir::Src osrc(uint32_t o) { return {File::kOutput, ir::kSwzId, false, false, 0, 0, o, ir::kNoRel}; }

// Own vertex passed on, levels from the patch by one invocation, each component alone or all at once
static Module hs_pass(uint8_t n, bool split, bool points) {
    Module m;
    m.stage = Stage::kTessCtrl, m.patch_vertices = n;
    const uint32_t p = m.input(Sem::kPosition), a = m.input(Sem::kGeneric, 2), ps = m.input(Sem::kPointSize), id = m.input(Sem::kInvocationId);
    const uint32_t pr = m.input(Sem::kPrimitiveId), pv = m.input(Sem::kPatchVertices), t = m.temp(3);
    const uint32_t op = m.output(Sem::kPosition), oa = m.output(Sem::kGeneric, 2), os = m.output(Sem::kPointSize);
    const uint32_t lo = m.output(Sem::kTessOuter), li = m.output(Sem::kTessInner), od = m.output(Sem::kPatch, 3);
    m.emit(Op::kMov, ir::rdst(t, 1), ir::isrc(id));
    m.emit(Op::kMov, ir::odst(op), vsrc(ir::isrc(p), 0, t));
    m.emit(Op::kMul, ir::odst(oa, 7), vsrc(ir::isrc(a), 0, t), imm4(m, 2, 3, 4, 5));
    m.emit(Op::kMov, ir::odst(oa, 8), vsrc(ir::isrc(p), 0));
    if (points) m.emit(Op::kMov, ir::odst(os, 1), vsrc(ir::isrc(ps), 0, t));
    m.emit(Op::kIEq, ir::rdst(t + 1, 1), rep(ir::isrc(id), 0), immu(m, n - 1u, 0, 0, 0));
    m.emit(Op::kIf, {}, rep(ir::rsrc(t + 1), 0));
    for (uint32_t c = 0; c < 4; ++c) {
        if (!split && c) break;
        ir::Dst d = ir::odst(lo, split ? uint8_t(1u << c) : uint8_t(0xf));
        d.sat = c == 2;
        m.emit(Op::kMad, d, vsrc(ir::isrc(a), 0), imm4(m, 1, 2, 3, 4), imm4(m, 0.5f, 0.25f, 0.125f, 1));
        if (c < 2) m.emit(Op::kAdd, ir::odst(li, split ? uint8_t(1u << c) : uint8_t(3)), vsrc(ir::isrc(p), 0), imm4(m, 1, 2, 3, 4));
    }
    m.emit(Op::kIAdd, ir::odst(od, 5), rep(ir::isrc(pr), 0), rep(ir::isrc(pv), 0));
    m.emit(Op::kEndIf);
    return m;
}

// Every invocation reads the outputs of another one after a barrier, and the levels it has written
static Module hs_exchange(uint8_t n, unsigned rounds) {
    Module m;
    m.stage = Stage::kTessCtrl, m.patch_vertices = n;
    const uint32_t a = m.input(Sem::kGeneric, 1), id = m.input(Sem::kInvocationId), t = m.temp(5);
    const uint32_t o0 = m.output(Sem::kGeneric, 0), o1 = m.output(Sem::kGeneric, 1), lo = m.output(Sem::kTessOuter), od = m.output(Sem::kPatch, 0);
    m.emit(Op::kMov, ir::rdst(t, 1), ir::isrc(id));
    m.emit(Op::kIAdd, ir::rdst(t, 2), rep(ir::isrc(id), 0), immu(m, 1, 1, 1, 1));
    m.emit(Op::kUMod, ir::rdst(t, 2), ir::rsrc(t), immu(m, n, n, n, n));
    m.emit(Op::kU2F, ir::rdst(t + 1), rep(ir::isrc(id), 0));
    m.emit(Op::kAdd, ir::odst(o0), vsrc(ir::isrc(a), 0), ir::rsrc(t + 1));
    m.emit(Op::kMov, ir::odst(o1), ir::rsrc(t + 1));
    m.emit(Op::kIEq, ir::rdst(t + 2, 1), rep(ir::isrc(id), 0), immu(m, 0, 0, 0, 0));
    m.emit(Op::kIf, {}, rep(ir::rsrc(t + 2), 0));
    m.emit(Op::kMov, ir::odst(lo), vsrc(ir::isrc(a), 0)), m.emit(Op::kMov, ir::odst(od), imm4(m, 0.5f, 0.25f, 1, 0));
    m.emit(Op::kEndIf);
    for (unsigned r = 0; r < rounds; ++r) {
        m.emit(Op::kBarrier);
        m.emit(Op::kAdd, ir::rdst(t + 3), vsrc(osrc(o0), 0, t, 1), vsrc(osrc(o0), n - 1u));
        m.emit(Op::kMad, ir::rdst(t + 3), osrc(lo), osrc(od), ir::rsrc(t + 3));
        m.emit(Op::kBarrier);
        m.emit(Op::kMov, ir::odst(o0, r & 1 ? 0xd : 0xf), ir::rsrc(t + 3));
        m.emit(Op::kAdd, ir::odst(o1), vsrc(osrc(o1), 0, t), vsrc(osrc(o0), 0, t)); // own outputs, just written
    }
    return m;
}

// Input vertices chosen by another input, constants, and a loop that stores in steps
static Module hs_dynamic(uint8_t n) {
    Module m;
    m.stage = Stage::kTessCtrl, m.patch_vertices = n;
    m.cbuf(0, 4);
    const uint32_t a = m.input(Sem::kGeneric, 1), k = m.input(Sem::kGeneric, 7), id = m.input(Sem::kInvocationId), t = m.temp(4);
    const uint32_t o0 = m.output(Sem::kGeneric, 0), od = m.output(Sem::kPatch, 5);
    m.emit(Op::kMov, ir::rdst(t), vsrc(ir::isrc(k), 0));
    m.emit(Op::kMov, ir::odst(o0), vsrc(ir::isrc(a), 0, t, 1));
    m.emit(Op::kMov, ir::rdst(t + 1), immu(m, 0, 0, 0, 0)), m.emit(Op::kMov, ir::rdst(t + 3, 1), ir::isrc(id));
    m.emit(Op::kLoop);
    m.emit(Op::kUGe, ir::rdst(t + 2, 1), rep(ir::rsrc(t + 1), 0), rep(ir::rsrc(t), 2));
    m.emit(Op::kIf, {}, rep(ir::rsrc(t + 2), 0)), m.emit(Op::kBreak), m.emit(Op::kEndIf);
    m.emit(Op::kMad, ir::odst(o0, 6), vsrc(ir::isrc(a), 0, t + 1, 0), ir::csrc(0, 1), vsrc(osrc(o0), 0, t + 3, 0));
    m.emit(Op::kIAdd, ir::rdst(t + 1, 1), ir::rsrc(t + 1), immu(m, 1, 1, 1, 1));
    m.emit(Op::kEndLoop);
    m.emit(Op::kIEq, ir::rdst(t + 2, 1), rep(ir::isrc(id), 0), immu(m, 0, 0, 0, 0));
    m.emit(Op::kIf, {}, rep(ir::rsrc(t + 2), 0)), m.emit(Op::kMov, ir::odst(od), ir::csrc(0, 3)), m.emit(Op::kRet), m.emit(Op::kEndIf);
    m.emit(Op::kMov, ir::odst(o0, 1), imm4(m, 5, 5, 5, 5));
    return m;
}

// Position from the corners, values of the patch, levels and ids
static Module ds_corners(Domain d, uint32_t nv, unsigned extra) {
    Module m;
    m.stage = Stage::kTessEval, m.domain = d;
    m.cbuf(0, 2);
    const uint32_t tc = m.input(Sem::kTessCoord), p = m.input(Sem::kPosition), t = m.temp(3);
    const uint32_t lo = m.input(Sem::kTessOuter), li = m.input(Sem::kTessInner), pd = m.input(Sem::kPatch, 2), pr = m.input(Sem::kPrimitiveId);
    const uint32_t pv = m.input(Sem::kPatchVertices), op = m.output(Sem::kPosition), o0 = m.output(Sem::kGeneric, 0), o1 = m.output(Sem::kGeneric, 1);
    const uint32_t o2 = m.output(Sem::kGeneric, 2), os = m.output(Sem::kPointSize), oc = m.output(Sem::kClipDist);
    m.emit(Op::kMov, ir::rdst(t), ir::csrc(0, 1));
    for (uint32_t v = 0; v < nv && v < 3; ++v) m.emit(Op::kMad, ir::rdst(t), vsrc(ir::isrc(p), v), rep(ir::isrc(tc), v), ir::rsrc(t));
    for (unsigned e = 0; e < extra; ++e) {
        const uint32_t g = m.input(Sem::kGeneric, uint8_t(e + 10));
        for (uint32_t v = 0; v < nv; ++v) m.emit(Op::kAdd, ir::rdst(t), vsrc(ir::isrc(g), v), ir::rsrc(t));
    }
    m.emit(Op::kMov, ir::odst(op), ir::rsrc(t));
    m.emit(Op::kAdd, ir::odst(o0), ir::isrc(lo), rep(ir::isrc(tc), 0));
    m.emit(Op::kMul, ir::odst(o1, 3), ir::isrc(li), ir::isrc(tc));
    m.emit(Op::kAdd, ir::odst(o1, 12), ir::isrc(pd), ir::isrc(tc));
    m.emit(Op::kIAdd, ir::odst(o2), rep(ir::isrc(pr), 0), rep(ir::isrc(pv), 0));
    m.emit(Op::kMov, ir::odst(os, 1), rep(ir::isrc(pd), 1));
    m.emit(Op::kMov, ir::odst(oc, 5), ir::rsrc(t));
    m.outputs[oc].mask = 5;
    return m;
}

static Module ds_dynamic() {
    Module m;
    m.stage = Stage::kTessEval, m.domain = Domain::kQuads;
    const uint32_t k = m.input(Sem::kGeneric, 7), a = m.input(Sem::kGeneric, 1), p = m.input(Sem::kPosition), tc = m.input(Sem::kTessCoord), t = m.temp(1);
    const uint32_t op = m.output(Sem::kPosition), o = m.output(Sem::kGeneric, 3);
    m.emit(Op::kMov, ir::rdst(t), vsrc(ir::isrc(k), 1));
    m.emit(Op::kMul, ir::odst(op), vsrc(ir::isrc(p), 0, t, 2), rep(ir::isrc(tc), 1));
    m.emit(Op::kMad, ir::odst(o), vsrc(ir::isrc(a), 0, t, 0), vsrc(ir::isrc(a), 0, t, 1), vsrc(ir::isrc(p), 2));
    return m;
}

// The shaders of vksuite, as the SPIR-V front end translates them
static void tess_spirv(const RunOpts& o) {
    static const char* const hs[] = {"levels", "patch", "big"};
    static const char* const ds[] = {"big", "fill_quad", "fill_tri", "lines", "patch", "pt_even", "pt_odd", "pt_quad", "pt_tri", "size"};
    auto load = [&](const std::string& f, Stage stage, Module& m) {
        std::vector<uint32_t> w;
        if (FILE* s = std::fopen(("objs/host/xe-cg-test/tess_" + f + ".spv").c_str(), "rb")) {
            for (uint32_t x; std::fread(&x, 4, 1, s) == 1;) w.push_back(x);
            std::fclose(s);
        }
        ir::SpirvOptions so;
        ir::SpirvReflection r;
        ir::SpirvError e;
        so.stage = stage;
        const bool good = ir::spirv_to_ir(w.data(), w.size(), so, m, &r, &e);
        CHECK(good, "%s: %s", f.c_str(), e.msg);
        return good;
    };
    for (const char* n : hs) {
        Module m;
        const std::string f = std::string(n) + ".tesc";
        if (load(f, Stage::kTessCtrl, m))
            for (const uint32_t nv : {3u, 4u, 32u}) // some read the input vertex with their own number
                if (nv >= m.patch_vertices || f == "patch.tesc") diff_hs(f.c_str(), m, nv, false, 8, o);
    }
    for (const char* n : ds) {
        Module m;
        const std::string f = std::string(n) + ".tese";
        if (load(f, Stage::kTessEval, m)) diff_ds(f.c_str(), m, 4, 8, o);
    }
}

// Buffers and images of both stages. Invocations share places, so all write what follows from the place or add
static void tess_store_body(Module& m, uint32_t at, uint32_t t, bool fence) {
    m.sbuf(0, true), m.sbuf(3, true), m.image(0, TexTarget::k2D, ir::TexRet::kUint, true), m.image(2, TexTarget::k2D, ir::TexRet::kUint, true);
    const ir::Dst none{ir::File::kNone, 15, false, 0, 0, ir::kNoRel};
    m.emit(Op::kShl, ir::rdst(t, 3), rep(ir::rsrc(at), 0), immu(m, 4, 2, 0, 0));
    m.emit(Op::kIAdd, ir::rdst(t + 1), rep(ir::rsrc(at), 0), immu(m, 3, 5, 7, 11));
    m.emit(Op::kStG, none, rep(ir::rsrc(t), 0), ir::rsrc(t + 1)).unit = 0;
    ir::Inst& a = m.emit(Op::kAtomG, ir::rdst(t + 4, 1), rep(ir::rsrc(t), 1), rep(ir::rsrc(t + 1), 0), rep(ir::rsrc(t + 1), 0));
    a.unit = 3, a.atom = ir::AtomOp::kAdd;
    on_image(m, Op::kStImg, none, ir::rsrc(at), ir::rsrc(t + 1), 0);
    on_image(m, Op::kAtomImg, ir::rdst(t + 4, 1), ir::rsrc(at), rep(ir::rsrc(t + 1), 1), 2).atom = ir::AtomOp::kAdd;
    m.emit(fence ? Op::kMemBar : Op::kBarrier);
    m.emit(Op::kLdG, ir::rdst(t + 2), rep(ir::rsrc(t), 0)).unit = 0;
    on_image(m, Op::kLdImg, ir::rdst(t + 3, 1), ir::rsrc(at), {}, 0);
    m.emit(Op::kIAdd, ir::rdst(t + 2), ir::rsrc(t + 2), rep(ir::rsrc(t + 3), 0));
    m.emit(Op::kU2F, ir::rdst(t + 2), ir::rsrc(t + 2));
}
static void tess_stores(const RunOpts& o) {
    g_sbuf[0].assign(300, 0), g_sbuf[3].assign(24, 0); // the last ones write beyond the end
    for (uint32_t u : {0u, 2u}) g_img[u].texel.assign((TestImage::kHeight - 1) * TestImage::kRow + TestImage::kWidth, 0);
    const uint32_t before = g_store_msgs;
    for (const bool fence : {false, true}) {
        Module h = hs_pass(20, false, true);
        const uint32_t t = h.temp(6);
        h.emit(Op::kAnd, ir::rdst(t), rep(ir::isrc(h.input(Sem::kInvocationId)), 0), immu(h, 31, 3, 0, 0));
        tess_store_body(h, t, t + 1, fence);
        h.emit(Op::kMov, ir::odst(h.output(Sem::kGeneric, 9)), ir::rsrc(t + 3));
        diff_hs(fence ? "hs_stores_fence" : "hs_stores", h, 20, false, 8, o);
    }
    Module d = ds_corners(Domain::kTriangles, 4, 0);
    const uint32_t t = d.temp(6);
    d.emit(Op::kMul, ir::rdst(t), ir::isrc(d.input(Sem::kTessCoord)), imm4(d, 30, 30, 0, 0)); // 0 to 14
    d.emit(Op::kF2I, ir::rdst(t), ir::rsrc(t));
    tess_store_body(d, t, t + 1, true);
    d.emit(Op::kMov, ir::odst(d.output(Sem::kGeneric, 9)), ir::rsrc(t + 3));
    diff_ds("ds_stores", d, 4, 8, o);
    CHECK(g_store_msgs - before > 200, "%u messages that store", g_store_msgs - before);
    g_sbuf[0].clear(), g_sbuf[3].clear(), g_img[0].texel.clear(), g_img[2].texel.clear();
}

static void tessellation(const RunOpts& o, const std::vector<uint8_t>* cb) {
    char n[48];
    eu::Program p;
    tess_stores(o);
    for (const uint32_t v : {1u, 2u, 3u, 4u, 16u, 32u})
        for (const bool iso : {false, true})
            for (const bool split : {false, true}) {
                std::snprintf(n, sizeof(n), "hs_pass%u%s%s", v, iso ? "_iso" : "", split ? "_split" : "");
                diff_hs(n, hs_pass(uint8_t(v), split, v & 1), v, iso, 8, o, nullptr, &p);
                CHECK(p.gs_prim_id && p.patch.patch.size() == 1 && p.patch.vertex.size() == 3 && !p.barrier, "%s info", n);
            }
    diff_hs("hs_pass_wide", hs_pass(5, false, true), 9, false, 8, o);
    for (const uint32_t v : {1u, 2u, 5u, 32u}) {
        std::snprintf(n, sizeof(n), "hs_exchange%u", v);
        diff_hs(n, hs_exchange(uint8_t(v), 3), 3, false, 8, o, nullptr, &p);
        CHECK(p.barrier == (v > 1), "%s info", n);
    }
    diff_hs("hs_dynamic", hs_dynamic(4), 6, false, 16, o, cb);
    diff_hs("hs_dynamic32", hs_dynamic(3), 32, false, 16, o, cb);
    for (const Domain d : {Domain::kTriangles, Domain::kQuads, Domain::kIsolines})
        for (const unsigned extra : {0u, 1u, 5u}) {
            std::snprintf(n, sizeof(n), "ds_corners%u_%u", unsigned(d), extra);
            diff_ds(n, ds_corners(d, 4, extra), 4, 8, o, cb, &p);
            CHECK(p.gs_prim_id && p.point_size && p.clip_mask == 5, "%s info", n);
        }
    diff_ds("ds_corners_32", ds_corners(Domain::kTriangles, 32, 1), 32, 4, o, cb);
    diff_ds("ds_dynamic", ds_dynamic(), 5, 16, o);
    tess_spirv(o);
    CHECK(g_hs_barriers && g_hs_patches && g_ds_vertices, "nothing ran");
    if (!g_max_grfs && g_optimize)
        std::printf("  tessellation: %u patches, %u waits at barriers, %u URB reads, %u URB writes, %u vertices\n", g_hs_patches, g_hs_barriers, g_hs_reads,
                    g_hs_writes, g_ds_vertices);
}
