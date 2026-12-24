// Host test of the vivante-gc draws: random scenes through the driver on the 3D pipe model, compared with the
// shared software pipe (gpu::sw::sw_pipe_draw)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <algorithm>

#include "drivers/vivante-gc/test/rig.h"
#include "core/util/sw_pipe.h"
#include "drivers/vivante-gc/draw.h"

namespace {

namespace S = gpu::shader;
constexpr uint32_t kW = 128, kH = 64; // powers of two: vertices stay on the 1/16 grid through the viewport
// Offsets in display memory; the reference buffer has the same vertices and indices, and linear targets
constexpr uint64_t kVb = 0x0, kVb2 = 0x8000, kIb = 0x10000, kColor = 0x20000, kDepth = 0x60000;
constexpr uint64_t kRefColor = 0x20000, kRefDepth = 0x60000;

struct Vtx {
    float pos[4], col[4];
};

struct Shaders {
    S::Module vs, fs;
    P::Shader *dvs = nullptr, *dfs = nullptr;
};

// VS: position and colour from attributes 0 and 1; FS: the colour, times a uniform when `scale`
void build(Shaders& s, bool flat, bool scale) {
    S::Module &vs = s.vs, &fs = s.fs;
    vs.stage = S::Stage::kVertex, fs.stage = S::Stage::kFragment;
    const uint32_t a0 = vs.input(S::Sem::kGeneric, 0), a1 = vs.input(S::Sem::kGeneric, 1);
    vs.emit(S::Op::kMov, S::odst(vs.output(S::Sem::kPosition)), S::isrc(a0));
    vs.emit(S::Op::kMov, S::odst(vs.output(S::Sem::kGeneric, 0)), S::isrc(a1));
    const uint32_t c = fs.input(S::Sem::kGeneric, 0, flat ? S::Interp::kFlat : S::Interp::kSmooth);
    const uint32_t o = fs.output(S::Sem::kColor, 0);
    if (scale) {
        S::ConstBuf cb;
        cb.binding = 0, cb.vec4s = 1;
        fs.cbufs.push(cb);
        fs.emit(S::Op::kMul, S::odst(o), S::isrc(c), S::csrc(0, 0));
    } else {
        fs.emit(S::Op::kMov, S::odst(o), S::isrc(c));
    }
}

struct Stats {
    uint32_t scenes = 0, declined = 0, pixels = 0, edge = 0, clipped = 0;
};

// A triangle drawn twice in another vertex rotation: the reference's depth planes are not rotation invariant,
// so the depth tie of the second pass is decided by rounding
bool repeats(const std::vector<uint16_t>& idx, abi::PipePrim prim, uint16_t restart) {
    std::vector<uint64_t> seen;
    uint32_t n = 0, a = 0, b = 0;
    for (const uint16_t i : idx) {
        if (i == restart) {
            n = 0;
            continue;
        }
        uint32_t t[3] = {a, b, i};
        const bool done = prim == abi::PipePrim::kTriangles ? n % 3 == 2 : n >= 2;
        if (prim == abi::PipePrim::kTriangles) a = n % 3 == 0 ? i : a, b = n % 3 == 1 ? i : b;
        else if (prim == abi::PipePrim::kTriangleFan) a = n == 0 ? i : a, b = i;
        else a = b, b = i;
        ++n;
        if (!done || t[0] == t[1] || t[1] == t[2] || t[0] == t[2]) continue;
        std::sort(t, t + 3);
        const uint64_t key = uint64_t{t[0]} << 32 | t[1] << 16 | t[2];
        if (std::find(seen.begin(), seen.end(), key) != seen.end()) return true;
        seen.push_back(key);
    }
    return false;
}

uint32_t cpp_of(F f) { return f == F::kB5G6R5Unorm || f == F::kZ16Unorm ? 2 : 4; }

// One random scene on one chip: both pipes clear, draw, and the results are compared
void scene(const Chip& chip, std::mt19937& rng, Stats& stats) {
    Rig r(chip);
    check(attach_draw(r.fb, r.d), "attach draw");
    auto rnd = [&](uint32_t n) { return static_cast<uint32_t>(rng() % n); };
    auto unit = [&]() { return static_cast<float>(rng() % 1024) / 1023.0f; };
    const F cfmt = rnd(3) == 0 ? F::kB5G6R5Unorm : rnd(2) ? F::kB8G8R8A8Unorm : F::kR8G8B8A8Unorm;
    const uint32_t zsel = rnd(3);
    const F zfmt = zsel == 0 ? F::kNone : zsel == 1 ? F::kZ16Unorm : F::kZ24UnormS8Uint;

    // Driver targets in display memory, reference targets linear
    fb::ColorSurf cs;
    cs.fmt = cfmt, cs.width = kW, cs.height = kH, cs.use = abi::kTexUseTarget;
    check(r.fb.color_layout(&r.fb, cs) && cs.bytes <= kDepth - kColor, "colour layout", cs.bytes);
    cs.vram_off = kColor;
    P::State st;
    st.color[0].mem = {kColor, cs.bytes}, st.color[0].fmt = cfmt, st.color[0].width = kW, st.color[0].height = kH;
    st.color[0].tiling = cs.tiling, st.color[0].pitch = cs.pitch, st.ncolor = 1;
    uint64_t zbytes = 0;
    if (zfmt != F::kNone) {
        zbytes = r.fb.pipe_zs_size(&r.fb, zfmt, kW, kH, kW * cpp_of(zfmt));
        check(zbytes && kDepth + zbytes <= kDisplayBytes, "depth layout", zbytes);
        st.zs.mem = {kDepth, zbytes}, st.zs.fmt = zfmt, st.zs.width = kW, st.zs.height = kH, st.zs.driver_zs = true;
    }
    std::vector<uint8_t> ref(kDisplayBytes, 0);
    P::State rs;

    // Raster, depth, stencil and blend state
    st.rs.flags = (rnd(2) ? abi::kPipeRsFrontCcw : 0u) | (rnd(4) == 0 ? abi::kPipeRsFlatFirst : 0u) |
                  (rnd(4) == 0 ? abi::kPipeRsClipHalfZ : 0u);
    st.rs.cull = static_cast<abi::PipeCull>(rnd(3));
    if (rnd(4) == 0) st.rs.flags |= abi::kPipeRsOffsetFill, st.rs.offset_factor = unit() * 2.0f, st.rs.offset_units = unit() * 4.0f;
    st.vp = {0, 0, static_cast<float>(kW), static_cast<float>(kH), 0.0f, 1.0f};
    if (rnd(4) == 0) st.vp.znear = unit() * 0.3f, st.vp.zfar = 1.0f - unit() * 0.3f;
    if (rnd(4) == 0) {
        st.scissor_en = true;
        st.scissor.x = rnd(kW / 2), st.scissor.y = rnd(kH / 2), st.scissor.w = 1 + rnd(kW), st.scissor.h = 1 + rnd(kH);
    }
    constexpr abi::PipeCompare kFuncs[] = {abi::PipeCompare::kLess, abi::PipeCompare::kLessEqual, abi::PipeCompare::kGreater,
                                           abi::PipeCompare::kAlways, abi::PipeCompare::kNotEqual, abi::PipeCompare::kGreaterEqual};
    if (zfmt != F::kNone) {
        st.ds.depth_test = rnd(4) != 0, st.ds.depth_write = rnd(4) != 0, st.ds.depth_func = kFuncs[rnd(6)];
        if (zfmt == F::kZ24UnormS8Uint && rnd(3) == 0) {
            st.ds.stencil = true;
            for (P::Stencil* s : {&st.ds.front, &st.ds.back}) {
                s->func = static_cast<abi::PipeCompare>(rnd(8));
                s->fail = static_cast<abi::PipeStencilOp>(rnd(8)), s->zfail = static_cast<abi::PipeStencilOp>(rnd(8));
                s->zpass = static_cast<abi::PipeStencilOp>(rnd(8));
                s->ref = static_cast<uint8_t>(rng()), s->mask = rnd(2) ? 0xff : static_cast<uint8_t>(rng());
                s->writemask = rnd(2) ? 0xff : static_cast<uint8_t>(rng());
            }
        }
    }
    P::Blend& b = st.blend[0];
    if (rnd(3) == 0) {
        b.enable = true;
        b.src_rgb = static_cast<abi::PipeBlendFactor>(rnd(15)), b.dst_rgb = static_cast<abi::PipeBlendFactor>(rnd(15));
        b.src_a = static_cast<abi::PipeBlendFactor>(rnd(15)), b.dst_a = static_cast<abi::PipeBlendFactor>(rnd(15));
        b.eq_rgb = static_cast<abi::PipeBlendEq>(rnd(5)), b.eq_a = static_cast<abi::PipeBlendEq>(rnd(5));
        // Blend factors are taken at 8 bits by the PE: constants on that grid
        for (float& k : st.blend_color) k = static_cast<float>(rnd(256)) / 255.0f;
    }
    if (rnd(5) == 0) b.color_mask = static_cast<uint8_t>(rnd(16));
    if (rnd(6) == 0) b.logic = true, b.logic_op = static_cast<abi::PipeLogicOp>(rnd(16));

    // Shaders
    Shaders sh;
    const bool flat = rnd(4) == 0, scale = rnd(3) == 0;
    build(sh, flat, scale);
    const float k[4] = {unit(), unit(), unit(), unit()};
    st.cb[P::kStageFs][0].cpu = reinterpret_cast<const uint8_t*>(k), st.cb[P::kStageFs][0].bytes = 16;
    sh.dvs = r.fb.pipe_shader_create(&r.fb, sh.vs), sh.dfs = r.fb.pipe_shader_create(&r.fb, sh.fs);
    check(sh.dvs && sh.dfs, "shaders compile");
    st.vs = sh.dvs, st.fs = sh.dfs, st.vs_ir = &sh.vs, st.fs_ir = &sh.fs;

    // Vertices on the 1/16 pixel grid inside the target, w a power of two; in some scenes beyond the depth range
    const uint32_t nv = 3 + rnd(24);
    const bool zclip = rnd(4) == 0, halfz = st.rs.flags & abi::kPipeRsClipHalfZ;
    // The slope of a polygon offset differs on the slivers that clipping leaves (per triangle in the model)
    if (zclip) st.rs.flags &= ~abi::kPipeRsOffsetFill;
    std::vector<Vtx> v(nv);
    for (Vtx& x : v) {
        const float w = static_cast<float>(1u << rnd(3));
        const float wx = static_cast<float>(rnd(kW * 16 + 1)) / 16.0f, wy = static_cast<float>(rnd(kH * 16 + 1)) / 16.0f;
        const float z = (zclip ? unit() * 2.2f - 1.1f : unit() * 1.8f - 0.9f) * (halfz ? 0.5f : 1.0f) + (halfz ? 0.5f : 0.0f);
        x.pos[0] = (wx / kW * 2.0f - 1.0f) * w, x.pos[1] = (wy / kH * 2.0f - 1.0f) * w, x.pos[2] = z * w, x.pos[3] = w;
        for (float& c : x.col) c = static_cast<float>(rnd(257)) / 256.0f; // exact in half floats
    }
    // The colour in one of the vertex formats, interleaved or from a second buffer, or the current value
    constexpr F kColFmts[] = {F::kR32G32B32A32Float, F::kR32G32B32Float, F::kR8G8B8A8Unorm, F::kR16G16B16A16Unorm,
                              F::kR8G8B8A8Snorm, F::kR16G16B16A16Float, F::kR16G16Float};
    const F colfmt = kColFmts[rnd(7)];
    const bool second = chip.streams > 1 && rnd(3) == 0, constant = rnd(10) == 0;
    const uint32_t csize = colfmt == F::kR32G32B32A32Float ? 16 : colfmt == F::kR32G32B32Float ? 12
                           : colfmt == F::kR16G16B16A16Unorm || colfmt == F::kR16G16B16A16Float ? 8 : 4;
    const uint32_t cstride = second ? csize + 4 * rnd(3) : 0;
    std::vector<uint8_t> col(nv * 16);
    for (uint32_t i = 0; i < nv; ++i) {
        uint8_t* o = col.data() + 16 * i;
        for (uint32_t c = 0; c < 4; ++c) {
            const float x = v[i].col[c];
            if (colfmt == F::kR32G32B32A32Float || colfmt == F::kR32G32B32Float) std::memcpy(o + 4 * c, &x, 4);
            if (colfmt == F::kR8G8B8A8Unorm) o[c] = static_cast<uint8_t>(x * 255.0f + 0.5f);
            if (colfmt == F::kR8G8B8A8Snorm) o[c] = static_cast<uint8_t>(static_cast<int8_t>(x * 254.0f - 127.0f));
            const uint16_t u16 = static_cast<uint16_t>(x * 65535.0f + 0.5f);
            if (colfmt == F::kR16G16B16A16Unorm) std::memcpy(o + 2 * c, &u16, 2);
            const _Float16 h = static_cast<_Float16>(x);
            if (colfmt == F::kR16G16B16A16Float || colfmt == F::kR16G16Float) std::memcpy(o + 2 * c, &h, 2);
        }
        if (!second) std::memcpy(v[i].col, o, 16);
    }
    std::memcpy(r.display.data() + kVb, v.data(), v.size() * sizeof(Vtx));
    std::memcpy(ref.data() + kVb, v.data(), v.size() * sizeof(Vtx));
    st.vb[0].mem = {kVb, v.size() * sizeof(Vtx)}, st.vb[0].stride = sizeof(Vtx);
    st.attrib[0] = {0, 0, F::kR32G32B32A32Float, 0}, st.attrib[1] = {1, 0, colfmt, 16}, st.nattrib = constant ? 1 : 2;
    if (second) {
        for (uint32_t i = 0; i < nv; ++i) {
            std::memcpy(r.display.data() + kVb2 + i * cstride, col.data() + 16 * i, csize);
            std::memcpy(ref.data() + kVb2 + i * cstride, col.data() + 16 * i, csize);
        }
        st.vb[1].mem = {kVb2, uint64_t{nv} * cstride}, st.vb[1].stride = cstride, st.attrib[1].slot = 1, st.attrib[1].offset = 0;
    }
    for (uint32_t c = 0; c < 4; ++c) {
        const float x = unit();
        std::memcpy(&st.attrib_value[1][c], &x, 4);
    }
    P::Draw dr;
    dr.prim = static_cast<abi::PipePrim>(static_cast<uint32_t>(abi::PipePrim::kTriangles) + rnd(3));
    dr.count = nv;
    if (rnd(2)) {
        std::vector<uint16_t> idx(nv + rnd(8));
        const bool restart = chip.halti >= 0 && rnd(2);
        do {
            for (uint16_t& i : idx) i = restart && rnd(8) == 0 ? 0xfffe : static_cast<uint16_t>(rnd(nv));
        } while (repeats(idx, dr.prim, 0xfffe));
        st.ib.index_bytes = 2, st.ib.restart = restart, st.ib.restart_index = 0xfffe;
        std::memcpy(r.display.data() + kIb, idx.data(), idx.size() * 2);
        std::memcpy(ref.data() + kIb, idx.data(), idx.size() * 2);
        st.ib.mem = {kIb, idx.size() * 2};
        dr.indexed = true, dr.count = static_cast<uint32_t>(idx.size()), dr.max_index = nv - 1;
    }

    // The same state with linear targets for the reference
    rs = st;
    rs.vs = rs.fs = nullptr;
    rs.color[0] = {};
    rs.color[0].mem = {kRefColor, uint64_t{kW} * kH * cpp_of(cfmt)}, rs.color[0].fmt = cfmt;
    rs.color[0].width = kW, rs.color[0].height = kH, rs.color[0].pitch = kW * cpp_of(cfmt);
    if (zfmt != F::kNone) {
        rs.zs = {};
        rs.zs.mem = {kRefDepth, uint64_t{kW} * kH * cpp_of(zfmt)}, rs.zs.fmt = zfmt;
        rs.zs.width = kW, rs.zs.height = kH, rs.zs.pitch = kW * cpp_of(zfmt);
    }

    // Clear both, all channels and the whole targets
    P::State cst = st, crs = rs;
    cst.scissor_en = crs.scissor_en = false, cst.blend[0].color_mask = crs.blend[0].color_mask = 0xf;
    P::Clear cl;
    cl.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearStencil | abi::kPipeClearNoMasks;
    for (float& c : cl.color) c = static_cast<float>(rnd(256)) / 255.0f;
    cl.depth = rnd(2) ? 1.0f : unit(), cl.stencil = static_cast<uint8_t>(rng());
    check(r.fb.pipe_clear(&r.fb, cst, cl), "driver clear");
    check(gpu::sw::sw_pipe_clear(ref.data(), ref.size(), crs, cl), "reference clear");

    ++stats.scenes;
    // Some scenes ask for what the PA cannot do: the driver declines them with a reason and draws nothing
    const uint32_t unsup = rnd(16), pass2 = rnd(5);
    bool twice = false;
    P::State ust = st;
    P::Draw udr = dr;
    if (unsup == 1) udr.prim = abi::PipePrim::kLines;
    if (unsup == 2) ust.rs.flags |= abi::kPipeRsDepthClamp;
    if (unsup == 3) ust.rs.flags |= abi::kPipeRsTwoSide;
    if (unsup == 4) ust.rs.poly_front = abi::PipePolyMode::kLine;
    r.fb.pipe_reason = nullptr;
    if (unsup >= 1 && unsup <= 4) {
        check(!r.fb.pipe_draw_supported(&r.fb, ust, udr) && r.fb.pipe_reason, "unsupported draw declined", unsup);
        check(!r.fb.pipe_draw(&r.fb, ust, udr), "declined draw not drawn", unsup);
        ++stats.declined;
    } else if (!r.fb.pipe_draw_supported(&r.fb, st, dr)) {
        check(false, "supported draw declined");
        std::printf("  %s declined: %s\n", chip.name, r.fb.pipe_reason ? r.fb.pipe_reason : "?");
    } else {
        check(r.fb.pipe_draw(&r.fb, st, dr), "driver draw");
        check(gpu::sw::sw_pipe_draw(ref.data(), ref.size(), rs, dr), "reference draw");
        // A second pass of the same vertices meets the first in depth ties, adding its colour where it passes
        twice = zfmt != F::kNone && st.ds.depth_test && rnd(3) == 0;
        if (twice) {
            constexpr abi::PipeCompare kTie[] = {abi::PipeCompare::kEqual, abi::PipeCompare::kLessEqual, abi::PipeCompare::kLess,
                                                 abi::PipeCompare::kGreaterEqual, abi::PipeCompare::kNotEqual};
            P::State* ps[2] = {&st, &rs};
            for (P::State* x : ps) {
                x->ds.depth_func = kTie[pass2 % 5], x->ds.depth_write = false;
                P::Blend& xb = x->blend[0];
                xb.enable = true, xb.logic = false, xb.eq_rgb = xb.eq_a = abi::PipeBlendEq::kAdd;
                xb.src_rgb = xb.dst_rgb = xb.src_a = xb.dst_a = abi::PipeBlendFactor::kOne;
            }
            check(r.fb.pipe_draw(&r.fb, st, dr), "driver second pass");
            check(gpu::sw::sw_pipe_draw(ref.data(), ref.size(), rs, dr), "reference second pass");
        }
    }

    // Compare colour within rounding, depth within a few units (clipped scenes: 1/512 of the range), stencil exactly
    const uint32_t cc = cpp_of(cfmt);
    std::vector<uint8_t> got(size_t{kW} * kH * cc);
    check(r.fb.color_read(&r.fb, cs, {0, 0, kW, kH}, got.data(), kW * cc), "colour read");
    std::vector<uint8_t> zgot;
    if (zfmt != F::kNone) {
        P::Texture t;
        t.fmt = zfmt, t.width = kW, t.height = kH, t.driver_zs = true, t.mem = st.zs.mem;
        zgot.resize(size_t{kW} * kH * cpp_of(zfmt));
        check(r.fb.pipe_tex_read(&r.fb, t, 0, 0, 0, 0, kW, kH, zgot.data()), "depth read");
    }
    uint32_t bad = 0, first = ~0u;
    for (uint32_t i = 0; i < kW * kH; ++i) {
        bool ok = true;
        if (cc == 4) {
            for (uint32_t ch = 0; ch < 4; ++ch) {
                const int dlt = int{got[i * 4 + ch]} - int{ref[kRefColor + i * 4 + ch]};
                ok &= dlt >= -2 && dlt <= 2;
            }
        } else {
            uint16_t a, e;
            std::memcpy(&a, &got[i * 2], 2), std::memcpy(&e, &ref[kRefColor + i * 2], 2);
            const int dr5 = (a >> 11) - (e >> 11), dg = (a >> 5 & 63) - (e >> 5 & 63), db = (a & 31) - (e & 31);
            ok &= dr5 >= -1 && dr5 <= 1 && dg >= -1 && dg <= 1 && db >= -1 && db <= 1;
        }
        if (zfmt == F::kZ24UnormS8Uint) {
            uint32_t a, e;
            std::memcpy(&a, &zgot[i * 4], 4), std::memcpy(&e, &ref[kRefDepth + i * 4], 4);
            const int64_t dz = int64_t{a & 0xffffff} - int64_t{e & 0xffffff}, tol = zclip ? 1 << 15 : 8;
            ok &= dz >= -tol && dz <= tol && (a >> 24) == (e >> 24);
        } else if (zfmt == F::kZ16Unorm) {
            uint16_t a, e;
            std::memcpy(&a, &zgot[i * 2], 2), std::memcpy(&e, &ref[kRefDepth + i * 2], 2);
            const int tol = zclip ? 1 << 7 : 1;
            ok &= a - e >= -tol && a - e <= tol;
        }
        if (!ok && first == ~0u) first = i;
        bad += !ok;
    }
    stats.pixels += kW * kH, stats.edge += bad;
    // Coverage is exact on the 1/16 grid. Vertices the depth clipping makes leave it: the model snaps them to
    // 1/16, the reference to 1/256 pixel, which moves edges and tilts the depth planes of slivers. Overlapping
    // triangles that share an edge meet in depth ties near it, which rounding decides
    const uint32_t allowed = zclip ? kW * kH / 25 : kW * kH / 256;
    stats.clipped += zclip;
    check(bad <= allowed, "scene matches the reference", bad, first);
    if (bad > allowed && first != ~0u) {
        uint32_t a = 0, e = 0;
        std::memcpy(&a, &got[first * cc], cc), std::memcpy(&e, &ref[kRefColor + first * cc], cc);
        uint32_t za = 0, ze = 0;
        if (zfmt != F::kNone) std::memcpy(&za, &zgot[first * cpp_of(zfmt)], cpp_of(zfmt)), std::memcpy(&ze, &ref[kRefDepth + first * cpp_of(zfmt)], cpp_of(zfmt));
        std::printf("  %s scene %u: %u pixels differ, first (%u, %u) colour 0x%x want 0x%x, depth 0x%x want 0x%x\n"
                    "    vertex colour fmt %u second buffer %u stride %u constant %u, second pass %u\n"
                    "    fmt %u zfmt %u prim %u indexed %u cull %u flags 0x%x blend %u mask 0x%x logic %u/%u stencil %u depth %u/%u/%u flat %u\n",
                    chip.name, stats.scenes, bad, first % kW, first / kW, a, e, za, ze, static_cast<uint32_t>(colfmt), second,
                    cstride, constant, twice, static_cast<uint32_t>(cfmt),
                    static_cast<uint32_t>(zfmt), static_cast<uint32_t>(dr.prim), dr.indexed, static_cast<uint32_t>(st.rs.cull),
                    st.rs.flags, b.enable, b.color_mask, b.logic, static_cast<uint32_t>(b.logic_op), st.ds.stencil, st.ds.depth_test, st.ds.depth_write,
                    static_cast<uint32_t>(st.ds.depth_func), flat);
        for (uint32_t i = 0; i < nv; ++i)
            std::printf("    v%u (%g, %g) z %g w %g\n", i, (v[i].pos[0] / v[i].pos[3] + 1.0f) * kW / 2,
                        (v[i].pos[1] / v[i].pos[3] + 1.0f) * kH / 2, v[i].pos[2] / v[i].pos[3], v[i].pos[3]);
        for (uint32_t i = 0; dr.indexed && i < dr.count; ++i) {
            uint16_t x;
            std::memcpy(&x, ref.data() + kIb + 2 * i, 2);
            std::printf("%s%u", i ? " " : "    indices ", x);
        }
        std::printf("\n");
    }
    r.fb.pipe_shader_destroy(&r.fb, sh.dvs), r.fb.pipe_shader_destroy(&r.fb, sh.dfs);
    r.errors(chip.name);
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t n = argc > 1 ? static_cast<uint32_t>(std::atoi(argv[1])) : 150;
    const Chip chips[] = {
        {"GC2000", 0x2000, 0x5108, 2, true, true, false, 0, 512, 8},
        {"GC880", 0x880, 0x5106, 1, false, true, false, -1, 256, 1},
        {"GC3000", 0x3000, 0x5450, 2, true, true, true, 1, 512, 16},
        {"GC600", 0x600, 0x4653, 1, false, false, false, -1, 256, 1},
    };
    std::mt19937 rng(argc > 2 ? static_cast<uint32_t>(std::atoi(argv[2])) : 11);
    Stats st;
    for (uint32_t i = 0; i < n; ++i)
        for (const Chip& c : chips) scene(c, rng, st);
    std::printf("vivante-gc draws: %u scenes (%u depth clipped, %u declined as asked), %u of %u pixels apart; %u checks, %u failed\n",
                st.scenes, st.clipped, st.declined, st.edge, st.pixels, g_checks, g_fails);
    return g_fails ? 1 : 0;
}
