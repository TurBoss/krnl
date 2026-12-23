// Control and evaluation shaders of Gfx7.5 against the IR interpreter: the entry of the patch after its threads, which end in
// every order and take turns after each message, the semaphore, the release of the input vertices, and the vertices
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/shader/spirv.h"

using ir::Domain;
using ir::Spacing;

static uint32_t g_hs_barriers, g_hs_patches, g_ds_vertices, g_hs_reads, g_hs_writes, g_hs_orders, g_hs_fixed, g_ds_reads;

static uint32_t patch_at(const eu::PatchLayout& l, const ir::Io& io, uint32_t vertex) {
    const bool whole = ir::patch_io(io.sem);
    const auto& s = whole ? l.patch : l.vertex;
    for (uint32_t k = 0; k < s.size(); ++k)
        if (s[k].sem == io.sem && s[k].index == io.index) return 2 + k + (whole ? 0 : uint32_t(l.patch.size()) + vertex * uint32_t(l.vertex.size()));
    return ~0u;
}
// Haswell PRM, Patch Header DW0-7: dword of a level, ~0 without one
static uint32_t level_dword(Domain d, Sem sem, uint32_t c) {
    if (d == Domain::kIsolines) return sem == Sem::kTessOuter && c < 2 ? 6 + c : ~0u;
    if (sem == Sem::kTessOuter) return c < (d == Domain::kQuads ? 4 : 3) ? 7 - c : ~0u;
    return d == Domain::kQuads ? c < 2 ? 3 - c : ~0u : c ? ~0u : 4;
}

static bool compile_tess(const char* name, const Module& m, eu::CgOptions cg, eu::Program& prog, std::vector<eu::Inst>& insts) {
    const char* err = nullptr;
    CHECK(ir::validate(m, &err), "%s: invalid module: %s", name, err);
    if (err) return false;
    gpu::Vec<eu::Inst> list;
    cg.optimize = g_optimize, cg.gen = g_gen;
    if (g_max_grfs) cg.max_grfs = g_max_grfs;
    err = eu::cg::compile_width(m, cg, 8, prog, &list);
    CHECK(!err, "%s: compile failed: %s", name, err);
    if (err) return false;
    ++g_programs, g_insts += prog.insts, g_spilled += prog.spilled != 0;
    scratch_entry(name, m, prog);
    std::vector<uint32_t> code(prog.code.begin(), prog.code.end());
    const bool ok = mesa_validate(name, code);
    CHECK(ok, "%s: Mesa validator", name);
    if (hash_only()) return ok;
    if (getenv("XE_CG_DUMP") && !std::strcmp(getenv("XE_CG_DUMP"), name)) {
        std::vector<char> txt(1 << 20);
        disasm(code, txt);
        std::printf("--- %s\n%s", name, txt.data());
    }
    insts.assign(list.begin(), list.end());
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


struct HsOpts {
    Domain domain = Domain::kTriangles;
    Spacing spacing = Spacing::kFractionalOdd;
    bool ones = false; // levels of 1 and around it, whatever the program writes
};

// Control shader m for a patch of nv vertices
static bool diff_hs(const char* name, const Module& m, uint32_t nv, const HsOpts& h, unsigned trials, const RunOpts& o,
                    const std::vector<uint8_t>* cbufs = nullptr, eu::Program* info = nullptr) {
    gpu::Vec<eu::VueSlot> vue;
    for (size_t i = m.inputs.size(); i-- > 0;) {
        const ir::Io& io = m.inputs[i];
        if (io.sem == Sem::kPosition || io.sem == Sem::kPointSize || ir::prim_input(io.sem)) continue;
        vue.push({io.sem, io.index}), vue.push({Sem::kFog, uint8_t(i + 40)});
    }
    eu::CgOptions cg = o.cg;
    cg.prev_vue = &vue, cg.patch_vertices = nv, cg.domain = h.domain, cg.spacing = h.spacing;
    eu::Program prog;
    std::vector<eu::Inst> insts;
    if (!compile_tess(name, m, cg, prog, insts)) return false;
    const uint32_t no = uint32_t(m.outputs.size()), ni = uint32_t(m.inputs.size()), n = m.patch_vertices, nt = (n + 1) / 2;
    const eu::PatchLayout& lay = prog.patch;
    const bool fix = h.domain == Domain::kQuads && h.spacing == Spacing::kEqual;
    bool ok = true;
    CHECK(prog.gs_invocations == nt && lay.vertices == n && prog.gs_entry_rows == (lay.owords() + 3) / 4, "%s: entry of %u rows", name, prog.gs_entry_rows);
    CHECK(prog.grf_start == 5, "%s: grf_start %u", name, prog.grf_start);
    ir::interp::Program* ip = ir::interp::create(m);
    CHECK(ip, "%s: interp", name);
    const auto cb = tess_cbufs(m, cbufs);
    g_hw.m = &m, g_hw.fs = false, g_vec4 = false, g_hw.rect = prog.rect_mask;
    Rng rng{0x51ed270b7ull ^ uint64_t(std::strlen(name)) * 0x100000001b3ull};
    uint32_t orders = 1; // all of them for up to four threads
    for (uint32_t k = 2; k <= nt && nt <= 4; ++k) orders *= k;
    const uint32_t patches = trials > 2 * orders ? trials : 2 * orders;
    for (unsigned trial = 0; trial < patches && ok; ++trial) {
        std::vector<uint32_t> in(ni * 32 * 4);
        auto V = [&](uint32_t i, uint32_t v, uint32_t c) -> uint32_t& { return in[(i * 32 + v) * 4 + c]; };
        eusim::Hull hull;
        std::vector<eusim::Machine> th(nt);
        hull.instances = nt, hull.entry.assign(prog.gs_entry_rows * 16, 0xdeadbeefu), hull.set.assign(prog.gs_entry_rows * 16, false);
        hull.released.assign(nv, 0), hull.vin.resize(nv);
        const uint32_t prim = rng.next() & 0xffff, barrier = rng.next() & 15, sem = rng.next() & 255;
        for (uint32_t i = 0; i < ni; ++i)
            for (uint32_t v = 0; v < nv; ++v)
                for (uint32_t c = 0; c < 4; ++c)
                    V(i, v, c) = m.inputs[i].sem == Sem::kPointSize && c ? 0 : m.inputs[i].index == 7 ? rng.next() % nv : U(h.ones ? float(rng.next() % 5) * 0.5f : rng.f(-2, 2));
        for (uint32_t v = 0; v < nv; ++v) {
            auto& u = hull.vin[v];
            u.assign((2 + vue.size()) * 4, 0x7fc0dead);
            for (uint32_t i = 0; i < ni; ++i) {
                const ir::Io& io = m.inputs[i];
                if (ir::prim_input(io.sem)) continue;
                if (io.sem == Sem::kPointSize) {
                    u[3] = V(i, v, 0);
                    continue;
                }
                uint32_t s = 0;
                while (io.sem != Sem::kPosition && (vue[s].sem != io.sem || vue[s].index != io.index)) ++s;
                s = io.sem == Sem::kPosition ? 1 : s + 2;
                for (uint32_t c = 0; c < 4; ++c) u[s * 4 + c] = V(i, v, c);
            }
        }
        eusim::Compute mem;
        MemState hw = MemState::now();
        hw.swap(), storage(m, mem), hw.swap();
        for (uint32_t t = 0; t < nt; ++t) {
            eusim::Machine& sm = th[t];
            sm.gfx7 = true, sm.hull = &hull, sm.cs = &mem, sm.dispatch = 0xff, sm.tex = hw_tex, sm.step = trial & 1;
            for (uint32_t l = 0; l < 8; ++l) sm.set(0, l, 0x55aa0000u + l);
            sm.set(0, 0, 0xabcd0000u | eusim::Hull::kPatch), sm.set(0, 1, prim), sm.set(0, 2, sem << 24 | t << 17 | barrier << 13 | 0x1abcu);
            sm.scratch_space(g_scratch[3], prog.scratch, 256, g_scratch[3].next_id()); // different for all that run together
            for (uint32_t v = 0; v < 32; ++v) sm.set(1 + v / 8, v % 8, v < nv ? eusim::Hull::vertex(v) : 0x66660666u);
            tess_consts(sm, m, prog, cb);
            sm.start(insts);
        }
        // Even trials run each thread to the next barrier or its end, odd ones take turns after each message
        std::vector<uint32_t> order(nt);
        for (uint32_t t = 0; t < nt; ++t) order[t] = t;
        uint32_t nth = trial / 2 % orders;
        for (uint32_t t = nt; t > 1; --t) {
            const uint32_t pick = nt <= 4 ? nth % t : rng.next() % t;
            nth /= t, std::swap(order[t - 1], order[pick]);
        }
        ++g_hs_orders;
        std::vector<uint8_t> state(nt, 0); // 1: waits at the barrier, 2: ended
        for (bool more = true; more && ok;) {
            std::vector<uint32_t> run;
            for (const uint32_t t : order)
                if (!state[t]) run.push_back(t);
            if (run.empty()) {
                more = false;
                for (uint8_t& s : state) more |= s == 1, s = s == 1 ? 0 : s;
                for (const uint8_t s : state) CHECK(!more || !s, "%s: a thread ended before a barrier", name);
                continue;
            }
            const uint32_t t = trial & 1 ? run[rng.next() % run.size()] : run[0];
            eusim::Machine& sm = th[t];
            sm.stepped = false;
            if (sm.resume(insts)) state[t] = 2;
            else if (!sm.stepped) state[t] = 1, ++g_hs_barriers;
            CHECK(sm.error.empty(), "%s trial %u thread %u: simulator: %s", name, trial, t, sm.error.c_str());
            ok &= sm.error.empty();
        }
        if (!ok) break;
        ++g_hs_patches, g_hs_reads += hull.reads + hull.vertex_reads, g_hs_writes += hull.writes;
        bool once = hull.ended == nt && hull.counted == (nt > 1 ? nt : 0);
        for (const uint32_t r : hull.released) once &= r == 1;
        for (const uint32_t s : hull.sem) once &= !s;
        CHECK(once, "%s trial %u: %u threads ended, %u counted, vertices or semaphores not free", name, trial, hull.ended, hull.counted);
        ok &= once;

        std::vector<uint32_t> want(n * no * 4, 0xdeadbeefu);
        std::vector<ir::interp::Machine> im(nt); // a thread each, for votes
        std::vector<bool> fin(im.size());
        for (uint32_t q = 0; q < im.size(); ++q) {
            im[q].bind(ip), im[q].set_tex(ir_tex, nullptr), im[q].set_mem(ir_mem, nullptr);
            for (size_t b = 0; b < m.cbufs.size(); ++b) im[q].set_cbuf(m.cbufs[b].binding, cb[b].data(), cb[b].size());
            uint32_t ids[4];
            for (uint32_t k = 0; k < 4; ++k) ids[k] = q * 2 + (k & 1);
            im[q].set_patch(want.data(), ids, 4);
            for (uint32_t i = 0; i < ni; ++i)
                for (uint32_t v = 0; v < (ir::prim_input(m.inputs[i].sem) ? 1 : nv); ++v)
                    for (uint32_t c = 0; c < 4; ++c)
                        for (uint32_t k = 0; k < 4; ++k) {
                            const Sem s = m.inputs[i].sem;
                            im[q].in(i, v)->v[c][k] = s == Sem::kInvocationId ? ids[k] : s == Sem::kPrimitiveId ? prim : s == Sem::kPatchVertices ? nv : V(i, v, c);
                        }
            im[q].start(n - q * 2 >= 2 ? 3 : 1, false, true);
        }
        for (bool more = true; more;) {
            more = false;
            for (uint32_t q = 0; q < im.size(); ++q)
                if (!fin[q]) fin[q] = im[q].resume(), more |= !fin[q];
        }
        CHECK(hw.same(), "%s trial %u: memory differs", name, trial);
        g_store_msgs += mem.writes + mem.atomics;
        auto bad = [&](uint32_t oi, uint32_t v, uint32_t c, uint32_t w, uint32_t got, const char* where) {
            CHECK(false, "%s trial %u: %s %u.%c of vertex %u in the %s: ir %08x hw %08x", name, trial, sem_name(m.outputs[oi].sem), m.outputs[oi].index,
                  "xyzw"[c], v, where, w, got);
            ok = false;
        };
        uint32_t header[8] = {}, owner[8], comp[8] = {};
        for (uint32_t& x : owner) x = ~0u;
        for (uint32_t oi = 0; oi < no && ok; ++oi)
            for (uint32_t v = 0; v < (ir::patch_io(m.outputs[oi].sem) ? 1 : n); ++v)
                for (uint32_t c = 0; c < 4 && ok; ++c) {
                    const uint32_t w = want[(v * no + oi) * 4 + c], s = patch_at(lay, m.outputs[oi], v);
                    const bool level = m.outputs[oi].sem == Sem::kTessOuter || m.outputs[oi].sem == Sem::kTessInner;
                    const uint32_t d = level ? level_dword(h.domain, m.outputs[oi].sem, c) : ~0u;
                    if (d != ~0u) header[d] = w, owner[d] = oi, comp[d] = c;
                    if (s == ~0u && (d != ~0u || w == 0xdeadbeefu)) continue;
                    if (s == ~0u) bad(oi, v, c, w, 0, "layout");
                    else if (!close_bits(w, hull.entry[s * 4 + c], o.rel, o.exact)) bad(oi, v, c, w, hull.entry[s * 4 + c], "patch");
                }
        const uint32_t first = h.domain == Domain::kQuads ? 2 : h.domain == Domain::kTriangles ? 4 : 6;
        if (fix && ok) { // the PRM's condition; a factor up to 2 gives two segments
            bool any = false, one = false;
            for (uint32_t d = 2; d < 8; ++d) any |= F(hull.entry[d]) > 1.0f, any |= owner[d] != ~0u && F(header[d]) > 1.0f;
            for (uint32_t d = 2; d < 4 && any && owner[d] != ~0u; ++d) one |= F(header[d]) < 2.0f, header[d] = F(header[d]) < 2.0f ? U(2.0f) : header[d];
            g_hs_fixed += one;
        }
        for (uint32_t d = 0; d < first; ++d) CHECK(!hull.entry[d] && hull.set[d], "%s trial %u: reserved dword %u is %08x", name, trial, d, hull.entry[d]);
        for (uint32_t d = first; d < 8 && ok; ++d)
            if (owner[d] != ~0u && !close_bits(header[d], hull.entry[d], o.rel, o.exact)) bad(owner[d], 0, comp[d], header[d], hull.entry[d], "header");
    }
    if (!o.quiet && !g_max_grfs && g_optimize)
        std::printf("  %-28s hs     insts %4u push %2u rows %3u %u to %u vertices%s\n", name, prog.insts, prog.push_regs, prog.gs_entry_rows, nv, n,
                    ok ? "" : "  MISMATCH");
    ir::interp::destroy(ip);
    if (info) *info = static_cast<eu::Program&&>(prog);
    return ok;
}

// own: levels have slots among the values of the patch, too
static bool diff_ds(const char* name, const Module& m, uint32_t nv, unsigned trials, const RunOpts& o, const std::vector<uint8_t>* cbufs = nullptr,
                    eu::Program* info = nullptr, bool own = false) {
    eu::PatchLayout lay;
    lay.vertices = nv;
    for (size_t i = m.inputs.size(); i-- > 0;) {
        const ir::Io& io = m.inputs[i];
        if ((!own && (io.sem == Sem::kTessOuter || io.sem == Sem::kTessInner)) || (ir::prim_input(io.sem) && !ir::patch_io(io.sem))) continue;
        auto& to = ir::patch_io(io.sem) ? lay.patch : lay.vertex;
        to.push({io.sem, io.index}), to.push({Sem::kFog, uint8_t(i + 40)});
    }
    eu::CgOptions cg = o.cg;
    cg.prev_patch = &lay;
    eu::Program prog;
    std::vector<eu::Inst> insts;
    if (!compile_tess(name, m, cg, prog, insts)) return false;
    CHECK(prog.grf_start == 2, "%s: grf_start %u", name, prog.grf_start);
    ir::interp::Program* ip = ir::interp::create(m);
    ir::interp::Machine im;
    CHECK(ip && im.bind(ip), "%s: interp bind", name);
    im.set_tex(ir_tex, nullptr), im.set_mem(ir_mem, nullptr);
    const auto cb = tess_cbufs(m, cbufs);
    for (size_t b = 0; b < m.cbufs.size(); ++b) im.set_cbuf(m.cbufs[b].binding, cb[b].data(), cb[b].size());
    g_hw.m = &m, g_hw.fs = false, g_vec4 = false, g_hw.rect = prog.rect_mask;
    const uint32_t ni = uint32_t(m.inputs.size()), no = uint32_t(m.outputs.size());
    Rng rng{0x7a3d99b1ull ^ uint64_t(std::strlen(name)) * 0x100000001b3ull};
    bool ok = true;
    for (unsigned trial = 0; trial < trials && ok; ++trial) {
        const uint32_t lanes = trial & 1 ? 0xff : 0x0f; // the second vertex may be missing
        eusim::Machine sm;
        sm.gfx7 = true, sm.dispatch = lanes, sm.tex = hw_tex;
        for (uint32_t l = 0; l < 8; ++l) sm.set(0, l, l < 2 ? 0x500 + l : 0x55aa0000u + l);
        const uint32_t prim = rng.next() & 0xffff;
        sm.scratch_space(g_scratch[4], prog.scratch, 280, g_scratch[4].next_id());
        sm.ds_patch.assign((lay.owords() + 3) / 4 * 16, 0x7fc0dead);
        float uvw[3][2];
        const bool tri = m.domain == Domain::kTriangles;
        for (uint32_t k = 0; k < 2; ++k) {
            for (uint32_t c = 0; c < 2; ++c) uvw[c][k] = rng.f(0, 0.5f);
            uvw[2][k] = tri ? 1 - uvw[0][k] - uvw[1][k] : 0;
            for (uint32_t c = 0; c < 3; ++c) sm.set(1, k * 4 + c, !tri && c == 2 ? 0x7fc0dead : U(uvw[c][k]));
        }
        sm.set(1, 3, eusim::Hull::kDomain), sm.set(1, 7, prim);
        for (uint32_t i = 0; i < ni; ++i) {
            const ir::Io& io = m.inputs[i];
            const bool one = ir::prim_input(io.sem), level = io.sem == Sem::kTessOuter || io.sem == Sem::kTessInner;
            for (uint32_t v = 0; v < (one ? 1 : nv); ++v)
                for (uint32_t c = 0; c < 4; ++c) {
                    uint32_t x = io.sem == Sem::kPrimitiveId ? prim : io.sem == Sem::kPatchVertices ? nv : io.index == 7 ? rng.next() % nv : U(rng.f(-2, 2));
                    const uint32_t d = level ? level_dword(m.domain, io.sem, c) : ~0u, s = patch_at(lay, io, v);
                    if (level && !own && d == ~0u) x = 0;
                    for (uint32_t l = 0; l < 4; ++l) im.in(i, v)->v[c][l] = x;
                    if (d != ~0u) sm.ds_patch[d] = own ? 0x7fc0dead : x;
                    if (s != ~0u) sm.ds_patch[s * 4 + c] = x;
                }
        }
        for (uint32_t k = 0; k < prog.urb_read_regs * 8; ++k)
            sm.set(prog.grf_start + prog.push_regs + k / 8, k % 8, k < sm.ds_patch.size() ? sm.ds_patch[k] : 0x7fc0dead);
        tess_consts(sm, m, prog, cb);
        std::vector<uint32_t> want(no * 4 * 2);
        eusim::Compute mem;
        MemState hw = MemState::now();
        hw.swap(), sm.cs = storage(m, mem), hw.swap();
        for (uint32_t i = 0; i < ni; ++i)
            for (uint32_t c = 0; c < 4 && m.inputs[i].sem == Sem::kTessCoord; ++c)
                for (uint32_t l = 0; l < 4; ++l) im.in(i, 0)->v[c][l] = c < 3 ? U(uvw[c][l & 1]) : 0;
        im.run(lanes == 0xff ? 3 : 1, false);
        for (uint32_t oi = 0; oi < no; ++oi)
            for (uint32_t c = 0; c < 4; ++c)
                for (uint32_t k = 0; k < 2; ++k) want[(oi * 4 + c) * 2 + k] = im.out(oi)->v[c][k];
        sm.run(insts);
        CHECK(hw.same(), "%s trial %u: memory differs", name, trial);
        g_store_msgs += mem.writes + mem.atomics, g_ds_reads += sm.patch_reads;
        CHECK(sm.error.empty(), "%s trial %u: simulator: %s", name, trial, sm.error.c_str());
        ok &= sm.error.empty();
        for (uint32_t k = 0; k < 2 && ok && lanes >> (k * 4); ++k) {
            ++g_ds_vertices;
            for (uint32_t oi = 0; oi < no; ++oi) {
                const ir::Io& io = m.outputs[oi];
                const bool one = io.sem == Sem::kPointSize || io.sem == Sem::kLayer || io.sem == Sem::kViewport;
                uint32_t slot = 0, at = 0;
                if (io.sem == Sem::kPosition) slot = 1;
                else if (one) at = io.sem == Sem::kLayer ? 1 : io.sem == Sem::kViewport ? 2 : 3;
                else if (io.sem == Sem::kClipDist) slot = 2 + io.index;
                else {
                    while (slot < prog.vue.size() && (prog.vue[slot].sem != io.sem || prog.vue[slot].index != io.index)) ++slot;
                    slot += 2;
                }
                for (uint32_t c = 0; c < (one ? 1 : 4); ++c) {
                    if (!(io.mask >> c & 1)) continue;
                    const uint32_t w = want[(oi * 4 + c) * 2 + k], got = sm.vue[k * 4][slot][at + c];
                    if (close_bits(w, got, o.rel, o.exact)) continue;
                    CHECK(false, "%s trial %u vertex %u: %s %u.%c: ir %08x hw %08x", name, trial, k, sem_name(io.sem), io.index, "xyzw"[c], w, got);
                    ok = false;
                }
            }
        }
    }
    if (!o.quiet && !g_max_grfs && g_optimize)
        std::printf("  %-28s ds     insts %4u push %2u patch %2u slots %u, %u vertices%s\n", name, prog.insts, prog.push_regs, prog.urb_read_regs,
                    prog.vue_slots, nv, ok ? "" : "  MISMATCH");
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
static std::string g_dir; // of the test, where build.sh leaves them
static std::vector<std::string> g_files; // others, by argument
static void tess_spirv(const RunOpts& o) {
    static const char* const hs[] = {"levels", "patch", "big"};
    static const char* const ds[] = {"big", "fill_quad", "fill_tri", "lines", "patch", "pt_even", "pt_odd", "pt_quad", "pt_tri", "size"};
    auto load = [&](const std::string& f, Stage stage, Module& m) {
        std::vector<uint32_t> w;
        if (FILE* s = std::fopen(f.find('/') == f.npos ? (g_dir + "/tess_" + f + ".spv").c_str() : f.c_str(), "rb")) {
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
    for (const std::string& f : g_files) {
        Module m;
        const uint32_t before = g_spilled;
        if (f.ends_with(".vert.spv") && load(f, Stage::kVertex, m)) diff_run(f.c_str(), m, gen_default, 64, o);
        else if (f.ends_with(".tesc.spv") && load(f, Stage::kTessCtrl, m)) diff_hs(f.c_str(), m, 32, {Domain::kQuads, Spacing::kEqual}, 64, o);
        else if (f.ends_with(".tese.spv") && load(f, Stage::kTessEval, m)) diff_ds(f.c_str(), m, 4, 64, o);
        std::printf("%s: %s\n", f.c_str(), g_spilled > before ? "values in scratch memory" : "no values in scratch memory");
    }
    if (!g_files.empty()) return;
    for (const char* n : hs) {
        Module m;
        const std::string f = std::string(n) + ".tesc";
        if (load(f, Stage::kTessCtrl, m))
            for (const uint32_t nv : {3u, 4u, 32u}) // some read the input vertex with their own number
                if (nv >= m.patch_vertices || f == "patch.tesc") diff_hs(f.c_str(), m, nv, {Domain::kQuads, Spacing::kEqual}, 8, o);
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

// Levels straight from the input vertices: one vertex for each
static Module hs_levels(uint8_t n) {
    Module m;
    m.stage = Stage::kTessCtrl, m.patch_vertices = n;
    const uint32_t p = m.input(Sem::kPosition), a = m.input(Sem::kGeneric, 2);
    m.emit(Op::kMov, ir::odst(m.output(Sem::kTessOuter)), vsrc(ir::isrc(p), 0));
    m.emit(Op::kMov, ir::odst(m.output(Sem::kTessInner), 3), vsrc(ir::isrc(a), 0));
    return m;
}

static void tess_stores(const RunOpts& o) {
    g_sbuf[0].assign(300, 0), g_sbuf[3].assign(24, 0); // the last ones write beyond the end
    for (uint32_t u : {0u, 2u}) g_img[u].texel.assign((TestImage::kHeight - 1) * TestImage::kRow + TestImage::kWidth, 0);
    const uint32_t before = g_store_msgs;
    for (const bool fence : {false, true})
        for (const uint8_t n : {19, 20}) {
            Module h = hs_pass(n, false, true);
            const uint32_t t = h.temp(6);
            h.emit(Op::kAnd, ir::rdst(t), rep(ir::isrc(h.input(Sem::kInvocationId)), 0), immu(h, 31, 3, 0, 0));
            tess_store_body(h, t, t + 1, fence);
            h.emit(Op::kMov, ir::odst(h.output(Sem::kGeneric, 9)), ir::rsrc(t + 3));
            diff_hs(fence ? "hs_stores_fence" : "hs_stores", h, 20, {}, 8, o);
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

// Invocations, also across a barrier, and vertices vote with the other one of their thread
static Module hs_vote(uint8_t n) {
    Module m;
    m.stage = Stage::kTessCtrl, m.patch_vertices = n;
    const uint32_t a = m.input(Sem::kGeneric, 1), id = m.input(Sem::kInvocationId), o = m.output(Sem::kGeneric, 0), r = m.temp(), t = m.temp(), u = m.temp();
    m.emit(Op::kMov, ir::rdst(r, 1), ir::isrc(id));
    vote_body(m, vsrc(ir::isrc(a), 0, r, 0), t);
    m.emit(Op::kMov, ir::odst(o), ir::rsrc(t));
    m.emit(Op::kBarrier);
    m.emit(Op::kMul, ir::rdst(u), vsrc(osrc(o), 0), imm4(m, 0.01f, 0.01f, 0.01f, 0.01f));
    m.emit(Op::kAdd, ir::rdst(u), ir::rsrc(u), vsrc(ir::isrc(a), 0, r, 0));
    vote_body(m, ir::rsrc(u), t);
    m.emit(Op::kBarrier);
    m.emit(Op::kMov, ir::odst(o), ir::rsrc(t));
    return m;
}

static Module ds_vote() {
    Module m;
    m.stage = Stage::kTessEval, m.domain = Domain::kTriangles;
    const uint32_t a = m.input(Sem::kGeneric, 1), tc = m.input(Sem::kTessCoord), op = m.output(Sem::kPosition), t = m.temp(), u = m.temp();
    m.emit(Op::kMad, ir::rdst(u), ir::isrc(tc), imm4(m, 6, 6, -6, 3), vsrc(ir::isrc(a), 1));
    vote_body(m, ir::rsrc(u), t);
    m.emit(Op::kMov, ir::odst(op), ir::rsrc(t));
    return m;
}

static void tessellation(const RunOpts& o, const std::vector<uint8_t>* cb) {
    char n[48];
    eu::Program p;
    tess_stores(o);
    const uint32_t fixed = g_hs_fixed;
    for (const Domain d : {Domain::kTriangles, Domain::kQuads, Domain::kIsolines})
        for (const Spacing s : {Spacing::kEqual, Spacing::kFractionalOdd}) {
            for (const uint32_t v : {1u, 2u, 3u, 4u, 7u, 8u, 16u, 31u, 32u})
                for (const bool split : {false, true}) {
                    std::snprintf(n, sizeof(n), "hs_pass%u_%u%u%s", v, unsigned(d), unsigned(s), split ? "_split" : "");
                    diff_hs(n, hs_pass(uint8_t(v), split, v & 1), v, {d, s}, 8, o, nullptr, &p);
                    CHECK(p.gs_prim_id && p.patch.patch.size() == (d == Domain::kQuads ? 1u + (s == Spacing::kEqual) : 3u) && p.patch.vertex.size() == 3 && !p.barrier,
                          "%s info: %zu values", n, size_t(p.patch.patch.size()));
                }
            for (const uint32_t v : {1u, 2u, 3u, 8u}) {
                std::snprintf(n, sizeof(n), "hs_levels%u_%u%u", v, unsigned(d), unsigned(s));
                diff_hs(n, hs_levels(uint8_t(v)), 3, {d, s, true}, 64, o);
            }
        }
    CHECK(g_hs_fixed - fixed > 100, "%u patches with corrected levels", g_hs_fixed - fixed);
    diff_hs("hs_pass_wide", hs_pass(5, false, true), 9, {}, 8, o);
    for (const Domain d : {Domain::kTriangles, Domain::kQuads, Domain::kIsolines})
        for (const uint32_t v : {1u, 2u, 3u, 4u, 5u, 8u, 32u}) {
            std::snprintf(n, sizeof(n), "hs_exchange%u_%u", v, unsigned(d));
            diff_hs(n, hs_exchange(uint8_t(v), 3), 3, {d, Spacing::kEqual}, 8, o, nullptr, &p);
            CHECK(p.barrier == (v > 2), "%s info", n);
        }
    diff_hs("hs_dynamic", hs_dynamic(4), 6, {}, 16, o, cb);
    diff_hs("hs_dynamic32", hs_dynamic(3), 32, {}, 16, o, cb);
    for (const Domain d : {Domain::kTriangles, Domain::kQuads, Domain::kIsolines})
        for (const bool own : {false, true})
            for (const unsigned extra : {0u, 1u, 5u}) {
                std::snprintf(n, sizeof(n), "ds_corners%u_%u%s", unsigned(d), extra, own ? "_own" : "");
                diff_ds(n, ds_corners(d, 4, extra), 4, 8, o, cb, &p, own);
                CHECK(p.gs_prim_id && p.point_size && p.clip_mask == 5 && p.urb_read_regs, "%s info", n);
            }
    const uint32_t reads = g_ds_reads;
    diff_ds("ds_corners_32", ds_corners(Domain::kTriangles, 32, 1), 32, 4, o, cb);
    CHECK(g_ds_reads > reads, "no values beyond the payload");
    diff_ds("ds_dynamic", ds_dynamic(), 5, 16, o);
    for (const uint32_t v : {1u, 2u, 3u, 4u, 8u}) {
        std::snprintf(n, sizeof(n), "hs_vote%u", v);
        diff_hs(n, hs_vote(uint8_t(v)), 32, {}, 32, o);
    }
    diff_ds("ds_vote", ds_vote(), 2, 64, o);
    tess_spirv(o);
    CHECK(g_hs_barriers && g_hs_patches && g_ds_vertices, "nothing ran");
    if (!g_max_grfs && g_optimize)
        std::printf("  tessellation: %u patches, %u waits at barriers, %u URB reads, %u URB writes, %u corrected levels, %u vertices\n", g_hs_patches,
                    g_hs_barriers, g_hs_reads, g_hs_writes, g_hs_fixed, g_ds_vertices);
}
