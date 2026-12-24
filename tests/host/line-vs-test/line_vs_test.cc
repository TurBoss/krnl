// Host test of the lines without a geometry stage (core/util/line_vs): random smooth and stippled lines drawn by the
// software pipe as lines, and as the instances of line_vs() / line_fs() it draws as triangles or its own lines
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/util/line_vs.h"
#include "core/util/sw_pipe.h"
#include "core/shader/interp.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

namespace {

namespace S = gpu::shader;
namespace P = gpu::pipe;
namespace U = gpu::core::util;
using F = abi::PipeFmt;

int g_fails = 0, g_checks = 0;
void check(bool ok, const char* what, uint32_t a = 0, uint32_t b = 0) {
    ++g_checks;
    if (!ok && g_fails++ < 20) std::printf("FAIL %s (%u, %u)\n", what, a, b);
}

constexpr uint32_t kW = 128, kH = 64;
constexpr uint64_t kVb = 0, kCorner = 0x4000, kIds = 0x4100, kInst = 0x4200, kColor = 0x10000, kDepth = 0x30000, kVram = 0x50000;

struct Vtx {
    float pos[4], col[4];
};

struct Stats {
    uint32_t scenes = 0, smooth = 0, stipple = 0, both = 0, clipped = 0, pixels = 0, differ = 0, worst = 0, declined = 0, instanced = 0;
};

// VS: position from attribute 0, colour from attribute 1 scaled by a uniform and a branch; FS: the colour, a flat
// second varying added
// ids: the vertex id's low bits add to the colour, the instance id moves the line by 4 pixels and adds to blue
void build(S::Module& vs, S::Module& fs, bool flat, bool ret, bool ids = false) {
    vs.stage = S::Stage::kVertex, fs.stage = S::Stage::kFragment;
    vs.cbuf(0, 1);
    const uint32_t a0 = vs.input(S::Sem::kGeneric, 0), a1 = vs.input(S::Sem::kGeneric, 1);
    const uint32_t pos = vs.output(S::Sem::kPosition), col = vs.output(S::Sem::kGeneric, 0), f = vs.output(S::Sem::kGeneric, 1);
    const uint32_t t = vs.temp(), c = vs.temp();
    vs.emit(S::Op::kMov, S::odst(pos), S::isrc(a0));
    if (ids) {
        const uint32_t vid = vs.input(S::Sem::kVertexId), iid = vs.input(S::Sem::kInstanceId), k = vs.temp();
        vs.emit(S::Op::kAnd, S::rdst(k, 0x1), S::isrc(vid, S::swz_rep(0)), S::msrc(vs.imm_u(7, 7, 7, 7)));
        vs.emit(S::Op::kMov, S::rdst(k, 0x2), S::isrc(iid, S::swz_rep(0)));
        vs.emit(S::Op::kI2F, S::rdst(k, 0x3), S::rsrc(k));
        vs.emit(S::Op::kMul, S::rdst(k, 0x3), S::rsrc(k), S::msrc(vs.imm_f(1.0f / 16, 0.0625f, 0.0f, 0.0f)));
        vs.emit(S::Op::kMul, S::rdst(k, 0x4), S::rsrc(k, S::swz_rep(1)), S::isrc(a0, S::swz_rep(3)));
        vs.emit(S::Op::kAdd, S::odst(pos, 0x1), S::isrc(a0, S::swz_rep(0)), S::rsrc(k, S::swz_rep(2)));
        vs.emit(S::Op::kMov, S::rdst(c, 0x3), S::rsrc(k));
    }
    vs.emit(S::Op::kMul, S::rdst(t), S::isrc(a1), S::csrc(0, 0));
    if (ids) vs.emit(S::Op::kAdd, S::rdst(t, 0x5), S::rsrc(t), S::rsrc(c, S::swz(0, 0, 1, 1)));
    vs.emit(S::Op::kSlt, S::rdst(c, 0x1), S::isrc(a1, S::swz_rep(0)), S::msrc(vs.imm_f(0.5f, 0.5f, 0.5f, 0.5f)));
    // f from a temp array at the index c.x ? 1 : 0, written and read relatively: both runs need arrays and indices of
    // their own
    const uint32_t arr = vs.temp(2), ix = vs.temp();
    vs.array(arr, 2);
    vs.emit(S::Op::kMul, S::rdst(arr), S::isrc(a1, S::swz(2, 0, 1, 3)), S::msrc(vs.imm_f(0.5f, 0.5f, 0.5f, 0.5f)));
    vs.emit(S::Op::kMov, S::rdst(arr + 1), S::isrc(a1, S::swz(2, 0, 1, 3)));
    vs.emit(S::Op::kSel, S::rdst(ix, 0x1), S::rsrc(c, S::swz_rep(0)), S::msrc(vs.imm_f(1.0f, 1.0f, 1.0f, 1.0f)), S::msrc(vs.imm_f(0.0f, 0.0f, 0.0f, 0.0f)));
    vs.emit(S::Op::kF2I, S::rdst(ix, 0x1), S::rsrc(ix, S::swz_rep(0)));
    S::Dst ad = S::rdst(arr);
    S::Src as = S::rsrc(arr);
    ad.rel = as.rel = ix;
    vs.emit(S::Op::kAdd, ad, as, S::msrc(vs.imm_f(0.25f, 0.25f, 0.25f, 0.25f)));
    vs.emit(S::Op::kMov, S::odst(f), as);
    vs.emit(S::Op::kMov, S::odst(col), S::rsrc(t));
    vs.emit(S::Op::kIf, {}, S::rsrc(c, S::swz_rep(0)));
    vs.emit(S::Op::kMul, S::odst(col, 0x7), S::rsrc(t), S::msrc(vs.imm_f(0.5f, 0.5f, 0.5f, 1.0f)));
    if (ret) vs.emit(S::Op::kRet);
    vs.emit(S::Op::kEndIf);
    vs.emit(S::Op::kAdd, S::odst(col, 0x1), S::rsrc(t), S::msrc(vs.imm_f(0.125f, 0.0f, 0.0f, 0.0f)));
    vs.emit(S::Op::kRet);
    const uint32_t ic = fs.input(S::Sem::kGeneric, 0), ifl = fs.input(S::Sem::kGeneric, 1, flat ? S::Interp::kFlat : S::Interp::kSmooth);
    const uint32_t o = fs.output(S::Sem::kColor, 0), u = fs.temp();
    fs.emit(S::Op::kMul, S::rdst(u), S::isrc(ifl), S::msrc(fs.imm_f(0.25f, 0.25f, 0.25f, 0.0f)));
    fs.emit(S::Op::kMad, S::odst(o), S::isrc(ic), S::msrc(fs.imm_f(0.75f, 0.75f, 0.75f, 1.0f)), S::rsrc(u));
}

// A directed scene: the primitive, smooth and stipple, and the clip positions of its vertices
struct Directed {
    abi::PipePrim prim;
    bool smooth, stipple;
    std::vector<std::array<float, 4>> pos;
};

void scene(std::mt19937& rng, Stats& stats, const Directed* dir = nullptr) {
    auto rnd = [&](uint32_t n) { return static_cast<uint32_t>(rng() % n); };
    auto unit = [&]() { return static_cast<float>(rng() % 1024) / 1023.0f; };
    std::vector<uint8_t> ref(kVram, 0), got(kVram, 0);
    P::State st;
    st.color[0].mem = {kColor, uint64_t{kW} * kH * 4}, st.color[0].fmt = F::kB8G8R8A8Unorm;
    st.color[0].width = kW, st.color[0].height = kH, st.color[0].pitch = kW * 4, st.ncolor = 1;
    const bool depth = rnd(2);
    if (depth) {
        st.zs.mem = {kDepth, uint64_t{kW} * kH * 4}, st.zs.fmt = F::kZ24UnormS8Uint, st.zs.width = kW, st.zs.height = kH;
        st.zs.pitch = kW * 4;
        st.ds.depth_test = true, st.ds.depth_write = true, st.ds.depth_func = rnd(2) ? abi::PipeCompare::kLess : abi::PipeCompare::kAlways;
    }
    st.vp = {0, 0, static_cast<float>(kW), static_cast<float>(kH), 0.0f, 1.0f};
    // a smaller viewport, or one beyond the target's top left (window positions below 0)
    const uint32_t vk = rnd(6);
    if (vk == 1) st.vp = {static_cast<float>(rnd(16)), static_cast<float>(rnd(16)), static_cast<float>(kW - 32), static_cast<float>(kH - 16), 0.0f, 1.0f};
    if (vk == 2) st.vp.x = -static_cast<float>(1 + rnd(16)), st.vp.y = -static_cast<float>(1 + rnd(16));
    // the quads end at the viewport's edges, the software pipe's smooth lines go on by half the width: both
    // scissored to the viewport
    const uint32_t x0 = st.vp.x > 0.0f ? static_cast<uint32_t>(st.vp.x) : 0u, y0 = st.vp.y > 0.0f ? static_cast<uint32_t>(st.vp.y) : 0u;
    st.scissor_en = vk == 1 || vk == 2;
    st.scissor = {x0, y0, static_cast<uint32_t>(st.vp.x + st.vp.w) - x0, static_cast<uint32_t>(st.vp.y + st.vp.h) - y0};
    st.rs.subpixel_bits = 4;
    st.rs.flags = (rnd(4) == 0 ? abi::kPipeRsFlatFirst : 0u) | (rnd(4) == 0 ? abi::kPipeRsClipHalfZ : 0u) |
                  (rnd(5) == 0 ? abi::kPipeRsDepthClamp : 0u);
    const uint32_t pk = rnd(3);
    const abi::PipePrim prim = dir ? dir->prim : pk == 0 ? abi::PipePrim::kLines : pk == 1 ? abi::PipePrim::kLineStrip : abi::PipePrim::kLineLoop;
    // smooth (lines, strips, loops), stippled (lines), both (lines)
    const uint32_t kind = prim == abi::PipePrim::kLines ? rnd(3) : 0;
    const bool smooth = dir ? dir->smooth : kind != 1, stipple = dir ? dir->stipple : kind != 0;
    // the quads' depth is off by up to 2^-7 where their corners snap: segments of a strip that fold back onto each
    // other would decide a depth test by it
    if (smooth && prim != abi::PipePrim::kLines) st.ds.depth_func = abi::PipeCompare::kAlways;
    st.rs.flags |= (smooth ? abi::kPipeRsLineSmooth : 0u) | (stipple ? abi::kPipeRsLineStipple : 0u);
    st.rs.line_width = smooth ? 0.25f + unit() * 6.75f : static_cast<float>(1 + rnd(5));
    st.rs.line_factor = static_cast<uint16_t>(1 + (rnd(2) ? rnd(3) : rnd(256))), st.rs.line_pattern = static_cast<uint16_t>(rng());
    if (rnd(3) == 0) st.rs.line_pattern = 0xf0f0;
    stats.smooth += smooth && !stipple, stats.stipple += stipple && !smooth, stats.both += smooth && stipple;
    P::Blend& b = st.blend[0];
    if (smooth && rnd(3)) {
        b.enable = true, b.src_rgb = b.src_a = abi::PipeBlendFactor::kSrcAlpha;
        b.dst_rgb = b.dst_a = abi::PipeBlendFactor::kOneMinusSrcAlpha;
    }
    const bool flat = rnd(3) == 0;
    // the ids in the VS, instances, the colour per instance
    const bool ids = !dir && rnd(3) == 0;
    const uint32_t ninst = ids ? rnd(4) : 1, binst = ids ? rnd(3) : 0, divisor = ids && rnd(2) ? 1 + rnd(2) : 0;
    stats.instanced += ninst > 1;
    S::Module vs, fs;
    build(vs, fs, flat, rnd(2), ids);
    const float k[4] = {0.5f + unit() * 0.5f, unit(), unit(), 1.0f};
    st.cb[0][0].cpu = reinterpret_cast<const uint8_t*>(k), st.cb[0][0].bytes = 16;
    st.vs_ir = &vs, st.fs_ir = &fs;

    // Vertices on the 1/16 grid of the viewport, some beyond it and beyond the depth range, w a power of two
    // a loop of two vertices draws the segment twice, depth fighting with itself
    const uint32_t nv = dir ? static_cast<uint32_t>(dir->pos.size()) : (prim == abi::PipePrim::kLineLoop ? 3 : 2) + rnd(12);
    const bool far = rnd(3) == 0;
    std::vector<Vtx> v(nv);
    // a loop of two draws its segment twice, back over itself in depth
    if (dir && nv == 2 && prim == abi::PipePrim::kLineLoop) st.ds.depth_func = abi::PipeCompare::kAlways;
    for (uint32_t i = 0; i < nv; ++i) {
        Vtx& x = v[i];
        const float w = static_cast<float>(1u << rnd(3));
        const float m = far ? 1.6f : 1.0f;
        const float nx = (static_cast<float>(rnd(1025)) / 512.0f - 1.0f) * m, ny = (static_cast<float>(rnd(1025)) / 512.0f - 1.0f) * m;
        const float z = (far ? unit() * 2.4f - 1.2f : unit() * 1.8f - 0.9f);
        x.pos[0] = nx * w, x.pos[1] = ny * w, x.pos[2] = z * w, x.pos[3] = w;
        if (dir) std::memcpy(x.pos, dir->pos[i].data(), sizeof(x.pos));
        for (float& c : x.col) c = unit();
    }
    stats.clipped += far;
    const uint32_t stride = sizeof(Vtx) + 4 * rnd(3);
    for (uint32_t i = 0; i < nv; ++i) std::memcpy(ref.data() + kVb + i * stride, &v[i], sizeof(Vtx));
    std::memcpy(got.data() + kVb, ref.data() + kVb, nv * stride);
    st.vb[0].mem = {kVb, uint64_t{nv} * stride}, st.vb[0].stride = stride;
    st.attrib[0] = {0, 0, F::kR32G32B32A32Float, 0}, st.attrib[1] = {1, 0, F::kR32G32B32A32Float, 16}, st.nattrib = 2;
    // the colour per instance from a buffer of its own
    if (divisor) {
        const uint32_t n = binst + ninst;
        for (uint32_t i = 0; i < n; ++i)
            for (uint32_t c = 0; c < 4; ++c) {
                const float x = unit();
                std::memcpy(ref.data() + kInst + 16 * i + 4 * c, &x, 4), std::memcpy(got.data() + kInst + 16 * i + 4 * c, &x, 4);
            }
        st.vb[1].mem = {kInst, uint64_t{n} * 16}, st.vb[1].stride = 16, st.vb[1].divisor = divisor;
        st.attrib[1] = {1, 1, F::kR32G32B32A32Float, 0};
    }
    // a vertex buffer of the floats 0, 1, 2, ... for the vertex ids
    for (uint32_t i = 0; i < 64; ++i) {
        const float x = static_cast<float>(i);
        std::memcpy(got.data() + kIds + 4 * i, &x, 4);
    }
    P::Draw dr;
    dr.prim = prim, dr.count = nv, dr.instances = ninst, dr.base_instance = binst;
    // some draws start further into the buffer
    if (ids && rnd(2)) dr.first = 1 + rnd(4), dr.count = nv > dr.first ? nv - dr.first : 0;

    P::Clear cl;
    cl.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks;
    for (float& c : cl.color) c = static_cast<float>(rnd(256)) / 255.0f;
    cl.depth = rnd(2) ? 1.0f : unit();
    check(gpu::sw::sw_pipe_clear(ref.data(), ref.size(), st, cl), "reference clear");
    check(gpu::sw::sw_pipe_clear(got.data(), got.size(), st, cl), "clear");
    check(gpu::sw::sw_pipe_draw(ref.data(), ref.size(), st, dr), "reference draw");

    // The instances: one per segment, the corners from a buffer of 0, 1, 2, 3
    P::State xs = st;
    U::LineVs lo;
    lo.quad = smooth, lo.halfz = st.rs.flags & abi::kPipeRsClipHalfZ, lo.zclip = !(st.rs.flags & abi::kPipeRsDepthClamp);
    lo.subpixel_bits = 4, lo.first = st.rs.flags & abi::kPipeRsFlatFirst, lo.binding = 1;
    // line_vs clips the segments: the quads go without near and far clipping, keeping the coverage past such ends
    lo.zclamped = true;
    lo.flat = flat ? 1u << 2 : 0u; // the VS's third output, generic 1
    lo.same = divisor ? 1u << 1 : 0u; // the second input, generic 1
    S::Module xvs, xfs;
    uint16_t fb = 0;
    if (!U::line_vs(vs, lo, xvs) || !U::line_fs(fs, smooth, stipple, xfs, &fb)) {
        check(false, "line modules");
        return;
    }
    check(S::validate(xvs) && S::validate(xfs), "line modules validate");
    uint32_t vp[U::kLineVsVec4s * 4], fp[20];
    U::line_vs_params(st.vp, st.rs.line_width, vp);
    U::line_fs_params(st.rs.line_factor, st.rs.line_pattern, st.rs.line_width, fp);
    xs.vs_ir = &xvs, xs.fs_ir = &xfs;
    xs.cb[0][1].cpu = reinterpret_cast<const uint8_t*>(vp), xs.cb[0][1].bytes = sizeof(vp);
    xs.cb[P::kStageFs][fb].cpu = reinterpret_cast<const uint8_t*>(fp), xs.cb[P::kStageFs][fb].bytes = sizeof(fp);
    xs.rs.flags &= ~(abi::kPipeRsLineSmooth | abi::kPipeRsLineStipple);
    if (smooth) xs.rs.flags |= abi::kPipeRsDepthClamp;
    const float corners[4] = {0.0f, 1.0f, 2.0f, 3.0f};
    std::memcpy(got.data() + kCorner, corners, sizeof(corners));
    const uint32_t seg = prim == abi::PipePrim::kLines ? 2 : 1, cnt = dr.count;
    const uint32_t nseg = prim == abi::PipePrim::kLines ? cnt / 2 : cnt > 1 ? cnt - 1 : 0;
    // buffers 0 / 1: start / end vertices, 2: corners, 3 / 4: start / end vertex ids, 5: the instance's colour
    auto bind = [&](uint32_t a, uint32_t bv, uint32_t n, uint32_t inst) {
        xs.vb[0].mem = {kVb + uint64_t{a} * stride, uint64_t{nv - a} * stride}, xs.vb[0].stride = seg * stride, xs.vb[0].divisor = 1;
        xs.vb[1].mem = {kVb + uint64_t{bv} * stride, uint64_t{nv - bv} * stride}, xs.vb[1].stride = n > 1 ? seg * stride : 0;
        xs.vb[1].divisor = 1;
        xs.vb[2].mem = {kCorner, sizeof(corners)}, xs.vb[2].stride = 4, xs.vb[2].divisor = 0;
        for (uint32_t e = 0; e < 2; ++e) {
            const uint32_t v0 = e ? bv : a;
            xs.vb[3 + e].mem = {kIds + 4 * uint64_t{v0}, 256 - 4 * uint64_t{v0}}, xs.vb[3 + e].stride = n > 1 ? 4 * seg : 0;
            xs.vb[3 + e].divisor = 1;
        }
        const uint64_t ie = binst + inst / (divisor ? divisor : 1);
        xs.vb[5].mem = {kInst + 16 * ie, 16}, xs.vb[5].stride = 0, xs.vb[5].divisor = 1;
        U::line_vs_params(st.vp, st.rs.line_width, vp, inst);
    };
    xs.attrib[2] = {0 | U::kLineEndLoc, 1, F::kR32G32B32A32Float, 0}, xs.attrib[3] = {1 | U::kLineEndLoc, 1, F::kR32G32B32A32Float, 16};
    xs.attrib[4] = {U::kLineCornerLoc, 2, F::kR32Float, 0};
    xs.attrib[5] = {U::kLineVidLoc, 3, F::kR32Float, 0}, xs.attrib[6] = {U::kLineVidLoc | U::kLineEndLoc, 4, F::kR32Float, 0};
    xs.nattrib = 7;
    if (divisor) xs.attrib[1] = {1, 5, F::kR32G32B32A32Float, 0}, xs.attrib[3] = xs.attrib[6], --xs.nattrib;
    P::Draw xd;
    xd.prim = smooth ? abi::PipePrim::kTriangleStrip : abi::PipePrim::kLines, xd.count = smooth ? 4 : 2;
    const uint32_t f0 = dr.first;
    for (uint32_t i = 0; i < ninst; ++i) {
        xd.instances = nseg;
        bind(f0, f0 + 1, nseg, i);
        if (nseg) check(gpu::sw::sw_pipe_draw(got.data(), got.size(), xs, xd), "instanced draw");
        if (prim == abi::PipePrim::kLineLoop && cnt >= 2) {
            xd.instances = 1;
            bind(f0 + cnt - 1, f0, 1, i);
            check(gpu::sw::sw_pipe_draw(got.data(), got.size(), xs, xd), "closing segment");
        }
    }

    // Colour within 2 (3 for the quads), depth within 2^-7 for them: their corners snap to the 1/16 grid where the reference's
    // stay at 1/256; a few pixels where a pixel's coverage is about 0 or segments of a strip meet in depth
    uint32_t bad = 0, first = ~0u;
    const int ctol = smooth ? 3 : 2;
    for (uint32_t i = 0; i < kW * kH; ++i) {
        bool ok = true;
        for (uint32_t c = 0; c < 4; ++c) {
            const int d = int{got[kColor + 4 * i + c]} - int{ref[kColor + 4 * i + c]};
            ok &= d >= -ctol && d <= ctol;
        }
        if (depth) {
            uint32_t a, e;
            std::memcpy(&a, &got[kDepth + 4 * i], 4), std::memcpy(&e, &ref[kDepth + 4 * i], 4);
            const int64_t dz = int64_t{a & 0xffffff} - int64_t{e & 0xffffff};
            const int64_t tol = smooth ? int64_t{1} << 17 : 64;
            ok &= dz >= -tol && dz <= tol;
        }
        if (!ok && first == ~0u) first = i;
        bad += !ok;
    }
    ++stats.scenes, stats.pixels += kW * kH, stats.differ += bad, stats.worst = std::max(stats.worst, bad);
    check(bad <= 4, "instances match the lines", bad, first);
    if (bad > 4 && g_fails <= 20)
        std::printf("  scene %u: prim %u smooth %u stipple %u width %g factor %u pattern 0x%x flat %u flags 0x%x, first (%u, %u)"
                    " got 0x%08x want 0x%08x\n",
                    stats.scenes, static_cast<uint32_t>(prim), smooth, stipple, st.rs.line_width, st.rs.line_factor,
                    st.rs.line_pattern, flat, st.rs.flags, first % kW, first / kW,
                    *reinterpret_cast<const uint32_t*>(&got[kColor + 4 * first]),
                    *reinterpret_cast<const uint32_t*>(&ref[kColor + 4 * first]));
}

// What the transforms refuse
void declines() {
    S::Module vs, fs, out;
    vs.stage = S::Stage::kVertex;
    const uint32_t id = vs.input(S::Sem::kPrimitiveId);
    vs.emit(S::Op::kMov, S::odst(vs.output(S::Sem::kPosition)), S::isrc(id));
    U::LineVs o;
    check(!U::line_vs(vs, o, out), "other system values declined");
    // generic inputs at the locations of the ids and the corner
    for (const uint8_t loc : {U::kLineVidLoc, U::kLineCornerLoc}) {
        S::Module g;
        g.stage = S::Stage::kVertex;
        g.emit(S::Op::kMov, S::odst(g.output(S::Sem::kPosition)), S::isrc(g.input(S::Sem::kGeneric, loc)));
        check(!U::line_vs(g, o, out), "inputs at the vertex id and corner locations declined", loc);
    }
    S::Module v2;
    v2.stage = S::Stage::kVertex;
    v2.emit(S::Op::kMov, S::odst(v2.output(S::Sem::kGeneric, 0)), S::isrc(v2.input(S::Sem::kGeneric, 0)));
    check(!U::line_vs(v2, o, out), "no position declined");
    S::Module v3;
    v3.stage = S::Stage::kVertex;
    v3.cbuf(0, 1);
    v3.emit(S::Op::kMov, S::odst(v3.output(S::Sem::kPosition)), S::isrc(v3.input(S::Sem::kGeneric, 0)));
    check(!U::line_vs(v3, o, out), "binding taken declined");
    o.binding = 2;
    check(U::line_vs(v3, o, out) && S::validate(out), "free binding");
    // a return inside a loop of the user's code
    S::Module v4;
    v4.stage = S::Stage::kVertex;
    v4.emit(S::Op::kMov, S::odst(v4.output(S::Sem::kPosition)), S::isrc(v4.input(S::Sem::kGeneric, 0)));
    v4.emit(S::Op::kLoop), v4.emit(S::Op::kRet), v4.emit(S::Op::kEndLoop);
    check(!U::line_vs(v4, o, out), "return in a loop declined");
    fs.stage = S::Stage::kFragment;
    fs.emit(S::Op::kMov, S::odst(fs.output(S::Sem::kColor, 0)), S::isrc(fs.input(S::Sem::kGeneric, U::kLineSegVarying)));
    uint16_t b = 0;
    check(!U::line_fs(fs, true, false, out, &b), "segment varying read declined");
    // a vertex module of position and n inputs, changed by f
    auto vs_of = [](uint32_t n, auto f) {
        S::Module m;
        m.stage = S::Stage::kVertex;
        const uint32_t p = m.output(S::Sem::kPosition);
        for (uint32_t i = 0; i < n; ++i) m.emit(S::Op::kMov, S::odst(p), S::isrc(m.input(S::Sem::kGeneric, static_cast<uint8_t>(i))));
        f(m, p);
        return m;
    };
    U::LineVs lo;
    auto none = [](S::Module&, uint32_t) {};
    check(U::line_vs(vs_of(1, none), lo, out), "plain module");
    check(!U::line_vs(vs_of(1, [](S::Module& m, uint32_t) { m.emit(S::Op::kEmit); }), lo, out), "emit declined");
    check(!U::line_vs(vs_of(1, [](S::Module& m, uint32_t) { m.emit(S::Op::kLdG, S::rdst(m.temp()), S::rsrc(0)); }), lo, out), "memory declined");
    for (S::Sem sem : {S::Sem::kLayer, S::Sem::kViewport, S::Sem::kClipDist, S::Sem::kCullDist})
        check(!U::line_vs(vs_of(1, [sem](S::Module& m, uint32_t) { m.emit(S::Op::kMov, S::odst(m.output(sem), 0x1), S::rsrc(0)); }), lo, out),
              "layer, viewport, clip and cull distance declined", static_cast<uint32_t>(sem));
    check(!U::line_vs(vs_of(1, [](S::Module& m, uint32_t) { m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kGeneric, U::kLineSegVarying)), S::rsrc(0)); }), lo, out),
          "segment varying written declined");
    check(!U::line_vs(vs_of(1, [](S::Module& m, uint32_t) {
              S::Src x = S::isrc(0);
              x.rel = m.temp();
              m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kGeneric, 0)), x);
          }), lo, out), "relative input declined");
    check(!U::line_vs(vs_of(1, [](S::Module& m, uint32_t p) { m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kGeneric, 0)), S::vosrc(0, p)); }), lo, out),
          "output read declined");
    check(!U::line_vs(vs_of(1, [](S::Module& m, uint32_t p) {
              S::Dst d = S::odst(p);
              d.rel = m.temp();
              m.emit(S::Op::kMov, d, S::isrc(0));
          }), lo, out), "relative output declined");
    check(!U::line_vs(vs_of(1, [](S::Module& m, uint32_t) { m.input(S::Sem::kGeneric, U::kLineCornerLoc); }), lo, out), "corner location declined");
    check(!U::line_vs(vs_of(1, [](S::Module& m, uint32_t) { m.stage = S::Stage::kFragment; }), lo, out), "fragment stage declined");
    // both ends' inputs and the corner, the outputs and the segment varying within kMaxIo
    const uint32_t ni = (S::kMaxIo - 1) / 2;
    check(U::line_vs(vs_of(ni, none), lo, out) && !U::line_vs(vs_of(ni + 1, none), lo, out), "inputs up to the limit");
    auto outs = [](uint32_t n) {
        return [n](S::Module& m, uint32_t) {
            for (uint32_t i = 1; i < n; ++i) m.emit(S::Op::kMov, S::odst(m.output(S::Sem::kGeneric, static_cast<uint8_t>(i))), S::rsrc(0));
        };
    };
    check(U::line_vs(vs_of(1, outs(S::kMaxIo - 1)), lo, out) && !U::line_vs(vs_of(1, outs(S::kMaxIo)), lo, out), "outputs up to the limit");
    // widths below 1 are 1
    uint32_t w[8];
    U::line_vs_params(P::Viewport{0, 0, 64, 32, 0, 1}, 0.5f, w);
    float hw;
    std::memcpy(&hw, &w[6], 4);
    check(hw == 0.5f, "line width at least 1");
    uint32_t fw[20];
    U::line_fs_params(0, 0x8001, 0.25f, fw);
    float f[20];
    std::memcpy(f, fw, sizeof(f));
    check(f[0] == 1.0f && f[1] == 0.0f && f[15] == 1.0f && f[16] == 1.0f && f[17] == 1.0f && f[18] == 0.5f, "stipple factor at least 1");
}

// Strips and loops of 0 to 2 vertices; segments passing outside a corner of the view volume, whose clip interval along
// one plane ends before it starts along the other (nothing drawn), and ones that just reach the view through the corner
void directed(std::mt19937& rng, Stats& stats) {
    using P4 = std::array<float, 4>;
    const std::vector<P4> few[] = {{}, {{0.2f, 0.3f, 0.1f, 1.0f}}, {{-0.5f, -0.25f, 0.0f, 1.0f}, {0.75f, 0.5f, 0.25f, 1.0f}}};
    // stippled strips and loops carry the counter on: only of one segment
    auto run = [&](abi::PipePrim prim, const std::vector<P4>& p) {
        const size_t segs = prim == abi::PipePrim::kLines ? 1 : prim == abi::PipePrim::kLineStrip ? p.size() - (p.size() > 0) : p.size() * (p.size() > 1);
        for (uint32_t k = 0; k < 3; ++k)
            if (k == 0 || segs <= 1) {
                const Directed d{prim, k != 1, k != 0, p};
                scene(rng, stats, &d);
            }
    };
    for (const abi::PipePrim prim : {abi::PipePrim::kLines, abi::PipePrim::kLineStrip, abi::PipePrim::kLineLoop})
        for (const std::vector<P4>& p : few) run(prim, p);
    // past the top left corner (x = -w, y = w), its far right one in w = 2, and the near and left planes
    const std::vector<P4> corner[] = {
        {{-1.5f, 0.8f, 0.0f, 1.0f}, {-0.8f, 1.5f, 0.0f, 1.0f}},
        {{-1.5f, 0.53125f, 0.0f, 1.0f}, {-0.53125f, 1.5f, 0.0f, 1.0f}},
        {{2.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 2.0f, 0.0f, 1.0f}, {-2.0f, 0.0625f, 0.0f, 1.0f}, {0.0f, -2.0f, 0.0f, 1.0f}},
        {{3.0f, -1.6f, 0.0f, 2.0f}, {1.6f, -3.0f, 0.0f, 2.0f}},
        {{-1.5f, 0.0f, 0.5f, 1.0f}, {-0.5f, 0.0f, -3.0f, 1.0f}},
        {{-1.5f, 0.4f, 0.0f, 1.0f}, {-0.5f, 1.4f, 0.0f, 1.0f}, {-1.5f, 0.75f, 0.0f, 1.0f}},
    };
    for (const std::vector<P4>& p : corner)
        for (const abi::PipePrim prim : {abi::PipePrim::kLines, abi::PipePrim::kLineStrip, abi::PipePrim::kLineLoop}) run(prim, p);
}

// Quads with near and far clipping: corners past an end on the far plane stay at it, inside the clip range, with the
// end's values; with depth clamp they go one pixel on, at the depth and values of their t (GL 4.6 equation 14.5)
void zcut_corners() {
    namespace I = gpu::shader::interp;
    S::Module vs;
    vs.stage = S::Stage::kVertex;
    const uint32_t a0 = vs.input(S::Sem::kGeneric, 0), a1 = vs.input(S::Sem::kGeneric, 1);
    vs.emit(S::Op::kMov, S::odst(vs.output(S::Sem::kPosition)), S::isrc(a0));
    vs.emit(S::Op::kMov, S::odst(vs.output(S::Sem::kGeneric, 0)), S::isrc(a1));
    uint32_t w[8];
    U::line_vs_params(P::Viewport{0, 0, 128, 64, 0, 1}, 2.0f, w);
    // (0, 32) to (128, 32), z from 0 to 2 at w 1: the far plane cuts it at x = 64, colour 0.5 there
    const float pa[4] = {-1, 0, 0, 1}, pb[4] = {1, 0, 2, 1}, ca[4] = {0, 0, 0, 0}, cb[4] = {1, 1, 1, 1};
    for (int clamped = 0; clamped < 2; ++clamped) {
        U::LineVs o;
        o.quad = true, o.zclamped = clamped, o.binding = 1;
        S::Module m;
        I::Program* p = U::line_vs(vs, o, m) ? I::create(m) : nullptr;
        check(p, "line module for the corners");
        if (!p) continue;
        I::Machine mc;
        mc.bind(p);
        mc.set_cbuf(1, reinterpret_cast<const uint8_t*>(w), sizeof(w));
        for (uint32_t i = 0; i < m.inputs.size(); ++i)
            for (uint32_t l = 0; l < 4; ++l)
                for (uint32_t c = 0; c < 4; ++c) {
                    const uint8_t ix = m.inputs[i].index;
                    const float v = ix == U::kLineCornerLoc ? (c ? 0.0f : static_cast<float>(l))
                                    : ix == 0 ? pa[c] : ix == 1 ? ca[c] : ix == (0 | U::kLineEndLoc) ? pb[c] : cb[c];
                    std::memcpy(&mc.in(i)->v[c][l], &v, 4);
                }
        mc.run(0xf, false);
        const uint32_t po = I::find_output(p, S::Sem::kPosition, 0), co = I::find_output(p, S::Sem::kGeneric, 0);
        for (uint32_t l = 1; l < 4; l += 2) {
            float q[4], c;
            for (uint32_t k = 0; k < 4; ++k) std::memcpy(&q[k], &mc.out(po)->v[k][l], 4);
            std::memcpy(&c, &mc.out(co)->v[0][l], 4);
            const float x = (q[0] / q[3] + 1.0f) * 64.0f, z = q[2] / q[3];
            const bool ok = clamped ? x == 65.0f && z > 1.0f && c > 0.5f : x == 64.0f && z <= 1.0f && c == 0.5f;
            check(ok, clamped ? "corner past the far plane with depth clamp" : "corner at the far plane", l, static_cast<uint32_t>(x * 16));
        }
        I::destroy(p);
    }
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t n = argc > 1 ? static_cast<uint32_t>(std::atoi(argv[1])) : 400;
    std::mt19937 rng(argc > 2 ? static_cast<uint32_t>(std::atoi(argv[2])) : 5);
    Stats st;
    declines();
    zcut_corners();
    for (uint32_t i = 0; i < n; ++i) scene(rng, st);
    directed(rng, st);
    std::printf("scenes %u (smooth %u, stippled %u, both %u, beyond the view %u, instanced %u): %u of %u pixels apart, at most %u\n",
                st.scenes, st.smooth, st.stipple, st.both, st.clipped, st.instanced, st.differ, st.pixels, st.worst);
    std::printf("%s: %d checks, %d failed\n", g_fails ? "FAIL" : "PASS", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
