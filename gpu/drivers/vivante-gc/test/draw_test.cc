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
bool g_lines = false; // "lines": only scenes of smooth or stippled lines

struct Vtx {
    float pos[4], col[4];
};

struct Shaders {
    S::Module vs, fs;
    P::Shader *dvs = nullptr, *dfs = nullptr;
};

// VS: position and colour from attributes 0 and 1; FS: the colour, times a uniform when `scale`. Face 1: the colour
// is a front colour, the back colour its .zxyw, for two-sided colour; face 2: halved on back faces (FrontFace).
// Extra: more varyings, the colour scaled by (k + 1) / (extra + 1), summed into the output with weight 1 / (2 extra).
// Psize: the VS writes a point size of the position's w times it; sprite: the FS takes .xy from the point coordinate.
// Zout: the FS writes the depth, the colour's x.
void build(Shaders& s, bool flat, bool scale, uint32_t face, uint32_t extra = 0, float psize = 0.0f, bool sprite = false,
           bool zout = false) {
    S::Module &vs = s.vs, &fs = s.fs;
    vs.stage = S::Stage::kVertex, fs.stage = S::Stage::kFragment;
    const uint32_t a0 = vs.input(S::Sem::kGeneric, 0), a1 = vs.input(S::Sem::kGeneric, 1);
    const S::Sem sem = face == 1 ? S::Sem::kColor : S::Sem::kGeneric;
    vs.emit(S::Op::kMov, S::odst(vs.output(S::Sem::kPosition)), S::isrc(a0));
    vs.emit(S::Op::kMov, S::odst(vs.output(sem, 0)), S::isrc(a1));
    if (face == 1) vs.emit(S::Op::kMov, S::odst(vs.output(S::Sem::kBackColor, 0)), S::isrc(a1, S::swz(2, 0, 1, 3)));
    if (psize > 0.0f)
        vs.emit(S::Op::kMul, S::odst(vs.output(S::Sem::kPointSize), 0x1), S::isrc(a0, S::swz(3, 3, 3, 3)), S::msrc(vs.imm_f(psize, psize, psize, psize)));
    const uint32_t c = fs.input(sem, 0, flat ? S::Interp::kFlat : S::Interp::kSmooth);
    const uint32_t o = fs.output(S::Sem::kColor, 0);
    if (extra) {
        const uint32_t t = fs.temp();
        fs.emit(S::Op::kMul, S::rdst(t), S::isrc(c), S::msrc(fs.imm_f(0.5f, 0.5f, 0.5f, 0.5f)));
        for (uint32_t k = 0; k < extra; ++k) {
            const float f = static_cast<float>(k + 1) / static_cast<float>(extra + 1), w = 0.5f / static_cast<float>(extra);
            vs.emit(S::Op::kMul, S::odst(vs.output(S::Sem::kGeneric, static_cast<uint8_t>(k + 1))), S::isrc(a1), S::msrc(vs.imm_f(f, f, f, f)));
            const uint32_t in = fs.input(S::Sem::kGeneric, static_cast<uint8_t>(k + 1));
            fs.emit(S::Op::kMad, S::rdst(t), S::isrc(in), S::msrc(fs.imm_f(w, w, w, w)), S::rsrc(t));
        }
        fs.emit(S::Op::kMov, S::odst(o), S::rsrc(t));
    } else if (sprite) {
        fs.emit(S::Op::kMov, S::odst(o), S::isrc(c));
        fs.emit(S::Op::kMov, S::odst(o, 0x3), S::isrc(fs.input(S::Sem::kPointCoord)));
    } else if (face == 2) {
        const uint32_t ff = fs.input(S::Sem::kFrontFace), t = fs.temp();
        fs.emit(S::Op::kMul, S::rdst(t), S::isrc(c), S::msrc(fs.imm_f(0.5f, 0.5f, 0.5f, 0.5f)));
        fs.emit(S::Op::kSel, S::odst(o), S::isrc(ff, S::swz(0, 0, 0, 0)), S::isrc(c), S::rsrc(t));
    } else if (scale) {
        S::ConstBuf cb;
        cb.binding = 0, cb.vec4s = 1;
        fs.cbufs.push(cb);
        fs.emit(S::Op::kMul, S::odst(o), S::isrc(c), S::csrc(0, 0));
    } else {
        fs.emit(S::Op::kMov, S::odst(o), S::isrc(c));
    }
    if (zout) fs.emit(S::Op::kMov, S::odst(fs.output(S::Sem::kDepth, 0), 0x1), S::isrc(c, S::swz(0, 0, 0, 0)));
}

struct Stats {
    uint32_t scenes = 0, declined = 0, pixels = 0, edge = 0, clipped = 0, textured = 0, tex_drawn = 0, tex_edge = 0, tex_worst = 0, vid_drawn = 0, vid_pixels = 0, masked_clears = 0, quad_clears = 0, faced = 0, many_varyings = 0, points = 0, lines = 0, smooth = 0, lower_left = 0, zout = 0, zclamp = 0, stipple = 0, instanced = 0, inst_far = 0, vid_far = 0, inst_id = 0, mrt_drawn = 0, mrt_targets = 0;
    uint32_t tex_kinds[8] = {};
    uint32_t tex_depth = 0, tex_compare = 0, tex_zs = 0, tex_ops[7] = {}, tex_rect = 0, tex_unnorm = 0, tex_border = 0, tex_border_lod = 0, tex_mirror = 0, level_targets = 0, focused = 0, split_levels = 0, split_sampled = 0, msaa[2] = {};
    uint32_t smooth_lines = 0, stippled_lines = 0, line_declined = 0, line_reuse = 0, few_lines = 0, vid_lines = 0, inst_lines = 0, idx_lines = 0;
    uint32_t vid_idx_lines = 0, wide_restart = 0, rel_drawn = 0, rel_pixels = 0, clip_drawn = 0, clip_pixels = 0;
};

// Textured scenes: both filter in float, the 8-bit rounding of a result differs by 1 at most. Coordinates are
// interpolated in double (model) or float (reference): under nearest filtering a pixel centre within that rounding
// of a texel edge picks another texel, which happens to about one pixel in a thousand scenes
constexpr int kTexTol = 1;
constexpr uint32_t kTexAllowed = 2;

// A triangle drawn twice in another vertex rotation: the reference's depth planes are not rotation invariant,
// so the depth tie of the second pass is decided by rounding
bool repeats(const std::vector<uint16_t>& idx, abi::PipePrim prim, uint16_t restart) {
    std::vector<uint64_t> seen;
    // Lines: a segment twice, possibly reversed, ends at other places and in other depth planes
    if (prim == abi::PipePrim::kLines || prim == abi::PipePrim::kLineStrip || prim == abi::PipePrim::kLineLoop) {
        std::vector<uint16_t> run;
        auto segs = [&]() {
            const size_t n = run.size();
            for (size_t k = 0; k + 1 < n || (prim == abi::PipePrim::kLineLoop && n >= 2 && k < n); k += prim == abi::PipePrim::kLines ? 2 : 1) {
                if (prim == abi::PipePrim::kLines && k + 1 >= n) break;
                const uint16_t a = run[k], b = run[(k + 1) % n];
                const uint64_t key = uint64_t{std::min(a, b)} << 16 | std::max(a, b);
                if (std::find(seen.begin(), seen.end(), key) != seen.end()) return true;
                seen.push_back(key);
            }
            return false;
        };
        for (const uint16_t i : idx) {
            if (i != restart) {
                run.push_back(i);
                continue;
            }
            if (segs()) return true;
            run.clear();
        }
        return segs();
    }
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
    // Some scenes render into an image of a level of textures in the driver's layout: 2D, an array layer or a 3D
    // slice; two pixel pipes without SINGLE_BUFFER draw in a split copy, declined where the RS cannot copy whole rows
    using T = abi::PipeTexTarget;
    const bool in_tex = rnd(4) == 0;
    const uint32_t lvl = rnd(3);
    P::Texture ctex, ztex;
    uint32_t clayer = 0, zlayer = 0;
    bool copyable = true;
    auto level_target = [&](P::Texture& t, F fmt, P::Surface& s, uint32_t& layer) {
        constexpr T kKinds[] = {T::k2D, T::k2DArray, T::k3D};
        t.fmt = fmt, t.target = kKinds[rnd(3)], t.driver_layout = true, t.use = abi::kTexUseSampled | abi::kTexUseTarget;
        // some levels wider than the compared kW x kH, with rows the RS cannot fill
        const uint32_t lw = kW + 4 * rnd(3);
        // rows of supertiles, or of 4x4 tiles: a multiple of 16 pixels for the RS
        copyable &= (chip.super && chip.super_tex) || lw % 16 == 0;
        t.width = (lw << lvl) + rnd(1u << lvl), t.height = (kH << lvl) + rnd(1u << lvl), t.levels = lvl + 1 + rnd(2);
        t.depth = t.target == T::k2D ? 1 : t.target == T::k3D ? (1 + rnd(3)) << lvl : 1 + rnd(4);
        const uint64_t bytes = r.fb.pipe_tex_size(&r.fb, t);
        check(bytes != 0, "target texture in the driver's layout");
        uint8_t* cpu = nullptr;
        t.mem = {r.take(bytes, cpu), bytes};
        for (uint64_t i = 0; i < bytes; ++i) cpu[i] = static_cast<uint8_t>(rng());
        layer = rnd(t.target == T::k3D ? std::max(t.depth >> lvl, 1u) : t.depth);
        s = {};
        s.mem = t.mem, s.fmt = fmt, s.width = lw, s.height = kH, s.target = t.target, s.level = lvl, s.layer = layer;
        s.tex_width = t.width, s.tex_height = t.height, s.depth = t.depth, s.levels = t.levels, s.use = t.use;
    };
    if (in_tex) level_target(ctex, cfmt, st.color[0], clayer);
    const bool zin_tex = zfmt != F::kNone && (in_tex ? rnd(2) : rnd(8) == 0);
    if (zin_tex) level_target(ztex, zfmt, st.zs, zlayer);
    const bool split_tex = (in_tex || zin_tex) && chip.pipes > 1 && !chip.single;
    stats.split_levels += split_tex && copyable;
    if (split_tex && !copyable) {
        P::Clear cl;
        cl.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearNoMasks;
        check(!r.fb.pipe_clear(&r.fb, st, cl) && r.fb.pipe_reason, "texture levels the RS cannot copy declined");
        ++stats.scenes, ++stats.declined;
        return;
    }
    stats.level_targets += in_tex || zin_tex;
    std::vector<uint8_t> ref(kDisplayBytes, 0);
    P::State rs;

    // Some scenes draw points or lines
    const uint32_t pk = g_lines ? 1 + rnd(3) : rnd(10);
    const abi::PipePrim prim = pk == 0 ? abi::PipePrim::kPoints : pk == 1 ? abi::PipePrim::kLines : pk == 2 ? abi::PipePrim::kLineStrip
                               : pk == 3 ? (chip.line_loop ? abi::PipePrim::kLineLoop : abi::PipePrim::kLineStrip)
                               : static_cast<abi::PipePrim>(static_cast<uint32_t>(abi::PipePrim::kTriangles) + rnd(3));
    const bool tri = pk > 3;

    // Raster, depth, stencil and blend state
    st.rs.flags = (rnd(2) ? abi::kPipeRsFrontCcw : 0u) | (rnd(4) == 0 ? abi::kPipeRsFlatFirst : 0u) |
                  (rnd(4) == 0 ? abi::kPipeRsClipHalfZ : 0u);
    st.rs.cull = static_cast<abi::PipeCull>(rnd(4)); // front and back culls polygons only
    // Polygon stipple, its rows from the top or the bottom
    if (rnd(6) == 0) {
        st.rs.flags |= abi::kPipeRsPolyStipple | (rnd(2) ? abi::kPipeRsFragCoordLowerLeft : 0u);
        for (uint32_t& row : st.rs.poly_stipple) row = static_cast<uint32_t>(rng()) | (rnd(4) == 0 ? 0xf0f0f0f0u : 0u);
        stats.stipple += tri;
    }
    if (rnd(4) == 0) st.rs.flags |= abi::kPipeRsOffsetFill, st.rs.offset_factor = unit() * 2.0f, st.rs.offset_units = unit() * 4.0f;
    st.vp = {0, 0, static_cast<float>(kW), static_cast<float>(kH), 0.0f, 1.0f};
    if (rnd(4) == 0) st.vp.znear = unit() * 0.3f, st.vp.zfar = 1.0f - unit() * 0.3f;
    if (rnd(8) == 0) std::swap(st.vp.znear, st.vp.zfar);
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
    const uint32_t face = rnd(5) == 0 ? 1 + rnd(2) : 0;
    if (face == 1) st.rs.flags |= abi::kPipeRsTwoSide | (rnd(2) ? abi::kPipeRsFlatShade : 0u);
    // Some scenes use all varyings of the core
    const uint32_t extra = !face && rnd(6) == 0 ? r.d.id.varyings_count - 1 - rnd(3) : 0;
    // Point and line sizes keep the corners on the 1/16 grid; widths round to whole pixels
    st.rs.point_size = static_cast<float>(8 + rnd(40)) / 8.0f;
    st.rs.line_width = chip.wide_line && !chip.wideline_emu && rnd(2) ? static_cast<float>(8 + rnd(40)) / 8.0f : 1.0f;
    const float psize = prim == abi::PipePrim::kPoints && rnd(2) ? static_cast<float>(8 + rnd(24)) / 8.0f : 0.0f;
    if (psize > 0.0f) st.rs.flags |= abi::kPipeRsProgPointSize;
    const bool sprite = prim == abi::PipePrim::kPoints && !extra && rnd(2);
    // Sprite coordinates from the bottom; smooth points (without sprite coordinates)
    if (sprite && rnd(2)) st.rs.flags |= abi::kPipeRsPointSpriteLowerLeft;
    const bool smooth = prim == abi::PipePrim::kPoints && !sprite && !extra && rnd(3) == 0;
    if (smooth) st.rs.flags |= abi::kPipeRsPointSmooth;
    else if (prim == abi::PipePrim::kPoints) st.rs.flags |= abi::kPipeRsPointSprite; // the PA draws sprites, as Mesa etnaviv
    stats.smooth += smooth, stats.lower_left += sprite && (st.rs.flags & abi::kPipeRsPointSpriteLowerLeft);
    // Some scenes write the depth in the FS; depth clamp (no z clipping, the FS writes the clamped depth)
    const bool zout = zfmt != F::kNone && rnd(6) == 0;
    if (!extra && rnd(5) == 0) {
        st.rs.flags |= abi::kPipeRsDepthClamp;
        if (rnd(2)) st.vp.znear = 0.1f + unit() * 0.3f, st.vp.zfar = 0.9f - unit() * 0.3f;
    }
    stats.zout += zout, stats.zclamp += (st.rs.flags & abi::kPipeRsDepthClamp) != 0;
    // Smooth lines of any width, stippled lines, or both: segments as instances (GL_LINES restart the counter)
    const uint32_t lk = !tri && prim != abi::PipePrim::kPoints && !extra ? (g_lines ? 1 + rnd(3) : rnd(4)) : 0;
    const bool lsmooth = lk & 1, lstipple = lk & 2;
    if (lsmooth) st.rs.flags |= abi::kPipeRsLineSmooth, st.rs.line_width = static_cast<float>(8 + rnd(56)) / 8.0f;
    // logic ops turn the coverage's rounding of alpha into other bits
    if (lsmooth) b.logic = false;
    if (lstipple) {
        st.rs.flags |= abi::kPipeRsLineStipple, st.rs.line_pattern = rnd(3) ? static_cast<uint16_t>(rng()) : 0xf0f0;
        st.rs.line_factor = static_cast<uint16_t>(1 + (rnd(2) ? rnd(4) : rnd(256)));
    }
    build(sh, flat, scale, face, extra, psize, sprite, zout);
    stats.points += prim == abi::PipePrim::kPoints, stats.lines += !tri && prim != abi::PipePrim::kPoints;
    stats.many_varyings += extra > 7;
    stats.faced += face != 0;
    const float k[4] = {unit(), unit(), unit(), unit()};
    st.cb[P::kStageFs][0].cpu = reinterpret_cast<const uint8_t*>(k), st.cb[P::kStageFs][0].bytes = 16;
    sh.dvs = r.fb.pipe_shader_create(&r.fb, sh.vs), sh.dfs = r.fb.pipe_shader_create(&r.fb, sh.fs);
    check(sh.dvs && sh.dfs, "shaders compile");
    st.vs = sh.dvs, st.fs = sh.dfs, st.vs_ir = &sh.vs, st.fs_ir = &sh.fs;

    // Vertices on the 1/16 pixel grid inside the target, w a power of two; in some scenes beyond the depth range
    const uint32_t nv = 3 + rnd(24);
    const bool zclamp = st.rs.flags & abi::kPipeRsDepthClamp;
    const bool zclip = rnd(zclamp ? 2 : 4) == 0, halfz = st.rs.flags & abi::kPipeRsClipHalfZ;
    // Depth clamp has no near and far planes to clip at
    const bool clipping = zclip && !zclamp;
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
    // Per-instance colours 4 KiB or more apart (HALTI2): the instances are draws of their own then
    const bool far = second && !constant && chip.halti >= 2 && rnd(4) == 0;
    const uint32_t cstride = far ? 0x1000 + 4 * rnd(64) : second ? csize + 4 * rnd(3) : 0;
    const uint32_t ncol = far ? static_cast<uint32_t>((kIb - kVb2 - csize) / cstride + 1) : nv; // elements that fit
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
    // a visible vertex behind the last: segments past the draw's would show it
    if (lk) {
        const Vtx past = {{0.0f, 0.0f, 0.0f, 1.0f}, {1.0f, 1.0f, 1.0f, 1.0f}};
        std::memcpy(r.display.data() + kVb + v.size() * sizeof(Vtx), &past, sizeof(Vtx));
    }
    st.vb[0].mem = {kVb, v.size() * sizeof(Vtx)}, st.vb[0].stride = sizeof(Vtx);
    st.attrib[0] = {0, 0, F::kR32G32B32A32Float, 0}, st.attrib[1] = {1, 0, colfmt, 16}, st.nattrib = constant ? 1 : 2;
    if (second) {
        for (uint32_t i = 0; i < nv && i < ncol; ++i) {
            std::memcpy(r.display.data() + kVb2 + i * cstride, col.data() + 16 * i, csize);
            std::memcpy(ref.data() + kVb2 + i * cstride, col.data() + 16 * i, csize);
        }
        st.vb[1].mem = {kVb2, far ? kIb - kVb2 : uint64_t{nv} * cstride}, st.vb[1].stride = cstride, st.attrib[1].slot = 1;
        st.attrib[1].offset = 0;
    }
    for (uint32_t c = 0; c < 4; ++c) {
        const float x = unit();
        std::memcpy(&st.attrib_value[1][c], &x, 4);
    }
    P::Draw dr;
    dr.prim = prim;
    dr.count = nv;
    // Strips and loops of 0 to 2 vertices, lists of 0 or 1 (or one segment)
    const bool few = !tri && prim != abi::PipePrim::kPoints && rnd(8) == 0;
    if (few) dr.count = rnd(3), stats.few_lines += lk != 0;
    // a loop of 2 vertices draws its segment back over itself, in depth planes that differ by rounding
    if (prim == abi::PipePrim::kLineLoop && dr.count == 2) st.ds.depth_func = abi::PipeCompare::kAlways;
    // Instances of the same vertices, their colour per instance from the second buffer
    if (far || (second && !constant && rnd(3) == 0)) {
        st.vb[1].divisor = 1 + rnd(2), dr.instances = 2 + rnd(2);
        dr.base_instance = rnd(std::min(nv, ncol) - (dr.instances - 1) / st.vb[1].divisor);
        ++stats.instanced, stats.inst_far += far;
        // the later instances of the same vertices pass the depth test too, which shows their colours
        if (st.ds.depth_test && st.ds.depth_func == abi::PipeCompare::kLess) st.ds.depth_func = abi::PipeCompare::kLessEqual;
    }
    // Lines of few vertices rarely draw no segment twice: those few tries stay non-indexed
    std::vector<uint16_t> idx(nv + rnd(8));
    const bool restart = chip.halti >= 0 && rnd(2);
    // some restart indices past 16 bits, whose low half is a vertex of the draw: they match no index, so no restart
    const bool wide = restart && idx.size() % 3 == 0;
    // expanded lines decline indexed draws before HALTI2: few of them there
    bool indexed = few ? false : lk ? rnd(chip.halti >= 2 ? 2 : 4) == 0 : rnd(2);
    for (uint32_t tries = 0; indexed; ++tries) {
        for (uint16_t& i : idx) i = restart && rnd(8) == 0 ? static_cast<uint16_t>(wide ? nv - 1 : 0xfffe) : static_cast<uint16_t>(rnd(nv));
        if (!repeats(idx, dr.prim, 0xfffe)) break;
        indexed = tri || tries < 64;
    }
    if (indexed) {
        // some draws start further into the buffer, behind indices out of range
        const uint32_t skip = rnd(3) == 0 ? 1 + rnd(6) : 0;
        std::vector<uint16_t> buf(skip, static_cast<uint16_t>(nv + 100));
        buf.insert(buf.end(), idx.begin(), idx.end());
        st.ib.index_bytes = 2, st.ib.restart = restart, st.ib.restart_index = wide ? 0x10000u | (nv - 1) : 0xfffe;
        stats.wide_restart += wide;
        // expanded lines read the indices from their dwords: some buffers start in the middle of one
        const uint64_t ib = kIb + (lk && chip.halti >= 2 ? 2 * rnd(2) : 0);
        std::memcpy(r.display.data() + ib, buf.data(), buf.size() * 2);
        std::memcpy(ref.data() + ib, buf.data(), buf.size() * 2);
        st.ib.mem = {ib, buf.size() * 2};
        dr.indexed = true, dr.first = skip, dr.count = static_cast<uint32_t>(idx.size()), dr.max_index = nv - 1;
    }

    // The same state with linear targets for the reference, polygon vertices on the model's 1/16 grid after clipping
    rs = st;
    rs.vs = rs.fs = nullptr;
    rs.rs.subpixel_bits = 4;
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
    // Some scenes clear again inside a scissor with the write masks of the scene: a quad where the RS cannot
    if (rnd(3) == 0) {
        P::State mst = st, mrs = rs;
        mst.scissor_en = mrs.scissor_en = rnd(4) != 0;
        mst.scissor.x = rnd(kW), mst.scissor.y = rnd(kH), mst.scissor.w = 1 + rnd(kW), mst.scissor.h = 1 + rnd(kH);
        mrs.scissor = mst.scissor;
        mst.ds.front.writemask = mrs.ds.front.writemask = rnd(2) ? 0xff : static_cast<uint8_t>(rng());
        mst.ds.depth_write = mrs.ds.depth_write = rnd(3) != 0;
        P::Clear mc;
        mc.mask = (rnd(2) ? abi::kPipeClearColor : 0u) | (rnd(2) ? abi::kPipeClearDepth : 0u) | (rnd(2) ? abi::kPipeClearStencil : 0u);
        for (float& c : mc.color) c = static_cast<float>(rnd(256)) / 255.0f;
        mc.depth = unit(), mc.stencil = static_cast<uint8_t>(rng());
        const uint64_t draws = r.g.draws;
        check(r.fb.pipe_clear(&r.fb, mst, mc), "scissored and masked clear");
        r.fb.hw_wait_idle(&r.fb);
        stats.quad_clears += r.g.draws != draws;
        if (r.fb.pipe_reason && !r.g.errors.empty()) std::printf("  %s: %s\n", chip.name, r.fb.pipe_reason);
        check(gpu::sw::sw_pipe_clear(ref.data(), ref.size(), mrs, mc), "reference scissored and masked clear");
        ++stats.masked_clears;
    }

    ++stats.scenes;
    // Expanded lines keep their shaders by the options: a check with other options before must not hand its shaders on
    if (lk && rnd(2)) {
        P::State wst = st;
        // the colour per vertex or per instance alone, else raster options
        if (second && !constant && rnd(2)) {
            wst.vb[1].divisor = wst.vb[1].divisor ? 0 : 1;
        } else if (dr.indexed && !constant && rnd(2)) {
            // indexed: the colour's format, which the VS decodes
            wst.attrib[1].fmt = colfmt == F::kR8G8B8A8Unorm ? F::kR8G8B8A8Snorm : F::kR8G8B8A8Unorm;
        } else {
            for (uint32_t f : {abi::kPipeRsClipHalfZ, abi::kPipeRsDepthClamp, abi::kPipeRsFlatFirst, abi::kPipeRsFlatShade})
                wst.rs.flags ^= rnd(2) ? f : 0u;
            if (lk != 3 && rnd(2)) wst.rs.flags ^= abi::kPipeRsLineSmooth | abi::kPipeRsLineStipple;
        }
        r.fb.pipe_draw_supported(&r.fb, wst, dr);
        ++stats.line_reuse;
    }
    // Some scenes ask for what the PA cannot do: the driver declines them with a reason and draws nothing
    const uint32_t unsup = rnd(16), pass2 = rnd(5);
    bool twice = false;
    P::State ust = st;
    P::Draw udr = dr;
    if (unsup == 1 || (unsup == 4 && !tri)) udr.prim = abi::PipePrim::kQuads;
    // Wide lines where the blob emulates them with triangles; smooth and stippled lines
    const bool emu = unsup == 5 && chip.wideline_emu && !lk;
    if (emu) udr.prim = abi::PipePrim::kLines, ust.rs.line_width = 3.0f;
    // Segment instances need no index pass, no instances of their own and no counter over the segments before; two
    // streams per vertex buffer and the corner's
    // indexed: the corner and the positions of both ends, the VS reads the per-vertex attributes (HALTI2)
    const uint32_t lstreams = 3 + (second && !constant ? (st.vb[1].divisor ? 1 : dr.indexed ? 0 : 2) : 0);
    const bool lidx = dr.indexed && (chip.halti < 2 || (st.ib.restart_fits() && prim != abi::PipePrim::kLineStrip));
    const bool ldecl = lk && (lidx || (lstipple && prim != abi::PipePrim::kLines) || chip.streams < lstreams);
    stats.smooth_lines += lsmooth && !ldecl, stats.stippled_lines += lstipple && !ldecl, stats.line_declined += ldecl;
    stats.inst_lines += lk && !ldecl && dr.instances > 1, stats.idx_lines += lk && !ldecl && dr.indexed;
    // what indexed expanded lines decline: unaligned vertex data, indices past the buffer, restarted lists and loops
    if (lk && !ldecl && dr.indexed) {
        P::State bst = st;
        bst.vb[0].stride += 2;
        check(!r.fb.pipe_draw_supported(&r.fb, bst, dr) && r.fb.pipe_reason, "unaligned vertex data of indexed lines declined");
        P::Draw bdr = dr;
        bdr.count = static_cast<uint32_t>(st.ib.mem.size / 2) - dr.first + 1;
        check(!r.fb.pipe_draw_supported(&r.fb, st, bdr) && r.fb.pipe_reason, "indices past the buffer declined");
        // and a strip's shaders for and without restarts are not the same
        bst = st, bst.ib.restart = !st.ib.restart;
        check(r.fb.pipe_draw_supported(&r.fb, bst, dr) == (prim == abi::PipePrim::kLineStrip || !bst.ib.restart_fits()), "restarted lists and loops declined");
        r.fb.pipe_reason = nullptr;
    }
    if (unsup == 2) ust.rs.flags |= abi::kPipeRsDiscard;
    if (unsup == 3) ust.rs.flags |= abi::kPipeRsDiscard | abi::kPipeRsPolyStipple;
    if (unsup == 4) ust.rs.poly_front = abi::PipePolyMode::kLine;
    r.fb.pipe_reason = nullptr;
    // Restarted lists whose last primitive is partial: the primitive count of the draw commands misses the indices
    // that restarts shift into whole primitives
    const uint32_t per = dr.prim == abi::PipePrim::kLines ? 2 : dr.prim == abi::PipePrim::kTriangles ? 3 : 1;
    const bool partial = dr.indexed && st.ib.restart_fits() && dr.count % per && chip.halti < 2;
    if ((unsup >= 1 && unsup <= 4) || emu || ldecl || partial) {
        check(!r.fb.pipe_draw_supported(&r.fb, ust, udr) && r.fb.pipe_reason, "unsupported draw declined", unsup);
        check(!r.fb.pipe_draw(&r.fb, ust, udr), "declined draw not drawn", unsup);
        // expanded lines of no instance decline as well
        P::Draw zdr = udr;
        zdr.instances = 0;
        if (lk) check(!r.fb.pipe_draw(&r.fb, ust, zdr), "declined draw of no instance not drawn", unsup);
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
            // another stipple pattern with the same first row
            for (uint32_t y = 1; y < 32; ++y) st.rs.poly_stipple[y] = rs.rs.poly_stipple[y] = static_cast<uint32_t>(rng());
            check(r.fb.pipe_draw(&r.fb, st, dr), "driver second pass");
            check(gpu::sw::sw_pipe_draw(ref.data(), ref.size(), rs, dr), "reference second pass");
        }
    }

    // Compare colour within rounding, depth within a few units (clipped scenes: 1/512 of the range), stencil exactly
    const uint32_t cc = cpp_of(cfmt);
    std::vector<uint8_t> got(size_t{kW} * kH * cc);
    if (in_tex) check(r.fb.pipe_tex_read(&r.fb, ctex, lvl, clayer, 0, 0, kW, kH, got.data()), "colour read from the texture");
    else check(r.fb.color_read(&r.fb, cs, {0, 0, kW, kH}, got.data(), kW * cc), "colour read");
    std::vector<uint8_t> zgot;
    if (zfmt != F::kNone) {
        P::Texture t;
        t.fmt = zfmt, t.width = kW, t.height = kH, t.driver_zs = true, t.mem = st.zs.mem;
        zgot.resize(size_t{kW} * kH * cpp_of(zfmt));
        if (zin_tex) check(r.fb.pipe_tex_read(&r.fb, ztex, lvl, zlayer, 0, 0, kW, kH, zgot.data()), "depth read from the texture");
        else check(r.fb.pipe_tex_read(&r.fb, t, 0, 0, 0, 0, kW, kH, zgot.data()), "depth read");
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
            const int64_t dz = int64_t{a & 0xffffff} - int64_t{e & 0xffffff}, tol = lsmooth ? 1 << 17 : clipping ? 1 << 15 : 8;
            ok &= dz >= -tol && dz <= tol && (a >> 24) == (e >> 24);
        } else if (zfmt == F::kZ16Unorm) {
            uint16_t a, e;
            std::memcpy(&a, &zgot[i * 2], 2), std::memcpy(&e, &ref[kRefDepth + i * 2], 2);
            const int tol = lsmooth ? 1 << 9 : clipping ? 1 << 7 : 1;
            ok &= a - e >= -tol && a - e <= tol;
        }
        if (!ok && first == ~0u) first = i;
        bad += !ok;
    }
    stats.pixels += kW * kH, stats.edge += bad;
    // Coverage is exact on the 1/16 grid, vertices and line ends the depth clipping makes snapped to it in both; their
    // depth is not (slivers tilt with float rounding of the clipped vertices). Triangles that share an edge meet in
    // depth ties near it. The quads of smooth lines have their corners on the 1/16 grid, the reference's on 1/256: their
    // depth planes tilt by up to 2^-7
    const uint32_t allowed = kW * kH / 256;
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

// Texture formats of the textured scenes and whether the chip samples them (Mesa eil_format_table.yaml gates)
constexpr F kTexFmts[] = {F::kB8G8R8A8Unorm, F::kR8G8B8A8Unorm, F::kB5G6R5Unorm, F::kB4G4R4A4Unorm, F::kB5G5R5A1Unorm,
                          F::kR8Unorm, F::kR8G8Unorm, F::kR10G10B10A2Unorm, F::kR8Snorm, F::kR8G8Snorm, F::kR8G8B8A8Snorm,
                          F::kB8G8R8A8Srgb, F::kR8G8B8A8Srgb, F::kBc1Unorm, F::kBc2Unorm, F::kBc3Unorm, F::kBc1Srgb,
                          F::kBc3Srgb, F::kEtc2Rgb8Unorm, F::kEtc2Rgb8A1Unorm, F::kEtc2Rgba8Unorm, F::kEtc2Rgb8Srgb,
                          F::kEacR11Unorm, F::kEacRg11Unorm, F::kEacR11Snorm, F::kEacRg11Snorm, F::kZ16Unorm,
                          F::kZ24UnormS8Uint};
bool samples(const Chip& c, F f) {
    switch (f) {
    case F::kB8G8R8A8Unorm: case F::kR8G8B8A8Unorm: case F::kB5G6R5Unorm: case F::kB4G4R4A4Unorm: case F::kB5G5R5A1Unorm:
    case F::kZ16Unorm: case F::kZ24UnormS8Uint:
        return true;
    case F::kR8Snorm: case F::kR8G8Snorm: case F::kR8G8B8A8Snorm: case F::kEacR11Snorm: case F::kEacRg11Snorm:
        return c.halti >= 1;
    case F::kBc1Unorm: case F::kBc2Unorm: case F::kBc3Unorm: return c.dxt;
    case F::kBc1Srgb: case F::kBc3Srgb: return c.dxt && c.halti >= 0;
    default: return c.halti >= 0;
    }
}

constexpr uint64_t kTexTarget = 0x60000, kRefTex = 0x80000;

struct TexVtx {
    float pos[4], coord[4], lod[4], dx[4], dy[4];
};

// IR target of a texture target, plain or shadow
S::TexTarget ir_target(abi::PipeTexTarget t, bool shadow) {
    using T = abi::PipeTexTarget;
    using TT = S::TexTarget;
    switch (t) {
    case T::k1D: return shadow ? TT::kShadow1D : TT::k1D;
    case T::k3D: return TT::k3D;
    case T::kCube: return shadow ? TT::kShadowCube : TT::kCube;
    case T::k1DArray: return shadow ? TT::kShadow1DArray : TT::k1DArray;
    case T::k2DArray: return shadow ? TT::kShadow2DArray : TT::k2DArray;
    case T::kRect: return shadow ? TT::kShadowRect : TT::kRect;
    default: return shadow ? TT::kShadow2D : TT::k2D;
    }
}

// Directed textured scenes: a target and operation, all levels with a deeper one fetched or queried (3D depth and
// array layers that minify or not), magnification and minification filters apart with LODs below 0
struct TexFocus {
    int tgt = -1, op = -1;
    bool deep = false, split = false;
};

// One textured scene: a quad whose texture coordinates give a chosen LOD, sampled in the fragment shader (TEX, TXB,
// TXL, TXP) or the vertex shader, from a texture in the driver's layout (1D, 2D, 3D, cube map, 1D or 2D array), a
// colour target or a depth target; depth textures with or without comparison
void tex_scene(const Chip& chip, std::mt19937& rng, Stats& stats, const TexFocus& fc = {}) {
    using T = abi::PipeTexTarget;
    Rig r(chip);
    check(attach_draw(r.fb, r.d), "attach draw");
    auto rnd = [&](uint32_t n) { return static_cast<uint32_t>(rng() % n); };
    auto frand = [&]() { return static_cast<float>(rng() % 1000003) / 1000003.0f; };
    const F cfmt = rnd(2) ? F::kB8G8R8A8Unorm : F::kR8G8B8A8Unorm;
    fb::ColorSurf cs;
    cs.fmt = cfmt, cs.width = kW, cs.height = kH, cs.use = abi::kTexUseTarget;
    check(r.fb.color_layout(&r.fb, cs) && cs.bytes <= kTexTarget - kColor, "colour layout", cs.bytes);
    cs.vram_off = kColor;
    P::State st;
    st.color[0].mem = {kColor, cs.bytes}, st.color[0].fmt = cfmt, st.color[0].width = kW, st.color[0].height = kH;
    st.color[0].tiling = cs.tiling, st.color[0].pitch = cs.pitch, st.ncolor = 1;
    st.vp = {0, 0, static_cast<float>(kW), static_cast<float>(kH), 0.0f, 1.0f};
    std::vector<uint8_t> ref(kDisplayBytes, 0);

    // Format caps against the formats the chip samples
    for (const F f : kTexFmts)
        check(!(r.fb.pipe_fmt_caps(&r.fb, f) & abi::kFmtCapTexture) == !samples(chip, f), "texture format caps", static_cast<uint32_t>(f));

    // The texture: a colour or depth target (single level, the target's tiling) or one in the driver's layout
    const bool target = fc.tgt < 0 && rnd(4) == 0, zs_target = target && rnd(3) == 0;
    T tgt = T::k2D;
    if (!target) {
        constexpr T kTargets[] = {T::k2D, T::k2D, T::k2D, T::k1D, T::k3D, T::kCube, T::k2DArray, T::k1DArray, T::kRect};
        tgt = kTargets[rnd(9)];
        if (fc.tgt >= 0) tgt = static_cast<T>(fc.tgt);
    }
    const bool cube = tgt == T::kCube, vol = tgt == T::k3D, arr = tgt == T::k1DArray || tgt == T::k2DArray;
    const bool rect = tgt == T::kRect;
    const bool one_d = tgt == T::k1D || tgt == T::k1DArray;
    F tf = kTexFmts[rnd(sizeof(kTexFmts) / sizeof(kTexFmts[0]))];
    if (rnd(4) == 0) tf = rnd(2) ? F::kZ16Unorm : F::kZ24UnormS8Uint;
    if (target) tf = rnd(2) ? F::kB8G8R8A8Unorm : rnd(2) ? F::kR8G8B8A8Unorm : F::kB5G6R5Unorm;
    if (zs_target) tf = rnd(2) ? F::kZ16Unorm : F::kZ24UnormS8Uint;
    while (!samples(chip, tf)) tf = kTexFmts[rnd(5)];
    const bool depth_fmt = tf == F::kZ16Unorm || tf == F::kZ24UnormS8Uint;
    const bool npot = chip.npot && rnd(3) == 0;
    auto dim = [&](uint32_t max_log) { return npot ? 1 + rnd(1u << max_log) : 1u << rnd(max_log + 1); };
    P::Texture t;
    t.fmt = tf, t.target = tgt;
    const bool small = vol || tgt == T::k2DArray;
    t.width = dim(small ? 5 : cube ? 6 : 7), t.height = one_d ? 1 : cube ? t.width : dim(small ? 5 : 6);
    t.depth = vol ? dim(4) : cube ? 6 : arr ? 1 + rnd(tgt == T::k1DArray ? 8 : 6) : 1;
    if (target) t.width = std::max(t.width, 8u), t.height = std::max(t.height, 8u);
    if (fc.deep && (vol || arr)) t.depth = std::max(t.depth, vol ? 4u : 2u);
    if (fc.split) t.width = std::max(t.width, 16u), t.height = one_d ? 1 : std::max(t.height, 16u);
    uint32_t full = 1;
    while ((std::max({t.width, t.height, vol ? t.depth : 1u}) >> full) != 0) ++full;
    t.levels = target || rect ? 1 : rnd(3) == 0 ? 1 : rnd(2) ? full : 1 + rnd(full);
    if (fc.deep && !rect) t.levels = full;
    if (!target && t.levels > 1 && rnd(4) == 0) t.base_level = rnd(t.levels), t.max_level = t.base_level + rnd(t.levels);
    if (fc.deep && t.levels > 1) t.base_level = rnd(t.levels - 1), t.max_level = P::Texture{}.max_level;
    if (rnd(3) == 0)
        for (uint8_t& z : t.swizzle) z = static_cast<uint8_t>(rnd(6));
    const P::FmtInfo& fi = P::fmt_info(tf);
    const uint32_t bw = fi.compressed ? 4 : 1;
    P::Texture rt = t;
    rt.mem = {kRefTex, P::linear_size(tf, t.target, t.width, t.height, t.depth, t.levels)};
    check(kRefTex + rt.mem.size <= kDisplayBytes, "reference texture fits", static_cast<uint32_t>(rt.mem.size));
    fb::ColorSurf ts;
    if (zs_target) {
        const uint64_t bytes = r.fb.pipe_zs_size(&r.fb, tf, t.width, t.height, 0);
        check(bytes && kTexTarget + bytes <= kRefTex, "depth texture target layout", static_cast<uint32_t>(bytes));
        t.mem = {kTexTarget, bytes}, t.driver_zs = true;
    } else if (target) {
        ts.fmt = tf, ts.width = t.width, ts.height = t.height, ts.use = abi::kTexUseTarget | abi::kTexUseSampled;
        check(r.fb.color_layout(&r.fb, ts) && kTexTarget + ts.bytes <= kRefTex, "texture target layout", ts.bytes);
        t.mem = {kTexTarget, ts.bytes}, t.tiling = ts.tiling;
    } else {
        t.driver_layout = true;
        const uint64_t bytes = r.fb.pipe_tex_size(&r.fb, t);
        check(bytes != 0, "texture in the driver's layout", static_cast<uint32_t>(tf));
        uint8_t* cpu = nullptr;
        t.mem = {r.take(bytes, cpu), bytes};
    }
    // Every image of every level in up to four rectangles split on whole blocks, read back whole; some colour targets
    // are fast-cleared instead, so that the draw has to resolve their tile status
    const bool cleared = target && !zs_target && rnd(3) == 0;
    for (uint32_t l = 0; l < t.levels && !cleared; ++l) {
        const uint32_t lw = std::max(t.width >> l, 1u), lh = std::max(t.height >> l, 1u);
        const uint32_t images = vol ? std::max(t.depth >> l, 1u) : t.depth;
        const uint32_t row = (lw + bw - 1) / bw * fi.bytes, rows = (lh + bw - 1) / bw, cols = (lw + bw - 1) / bw;
        for (uint32_t layer = 0; layer < images; ++layer) {
            std::vector<uint8_t> data(size_t{row} * rows), back(data.size());
            for (uint8_t& x : data) x = static_cast<uint8_t>(rng());
            // depth at 0 and 1 for the clamped reference
            for (size_t i = 0; depth_fmt && i + fi.bytes <= data.size(); i += fi.bytes)
                if (rnd(4) == 0) std::memset(&data[i], rnd(2) ? 0xff : 0, fi.bytes);
            std::memcpy(ref.data() + kRefTex + P::linear_offset(rt, l, layer), data.data(), data.size());
            const uint32_t sx = cols > 1 ? (1 + rnd(cols - 1)) * bw : lw, sy = rows > 1 ? (1 + rnd(rows - 1)) * bw : lh;
            for (uint32_t part = 0; part < 4; ++part) {
                const uint32_t x = part & 1 ? sx : 0, y = part & 2 ? sy : 0;
                const uint32_t w = part & 1 ? lw - std::min(sx, lw) : std::min(sx, lw), h = part & 2 ? lh - std::min(sy, lh) : std::min(sy, lh);
                if (!w || !h) continue;
                const uint32_t rw = (w + bw - 1) / bw * fi.bytes, rh = (h + bw - 1) / bw;
                std::vector<uint8_t> rect(size_t{rw} * rh);
                for (uint32_t j = 0; j < rh; ++j) std::memcpy(&rect[size_t{j} * rw], &data[size_t{y / bw + j} * row + x / bw * fi.bytes], rw);
                check(r.fb.pipe_tex_write(&r.fb, t, l, layer, x, y, w, h, rect.data()), "texture write", l, layer);
            }
            check(r.fb.pipe_tex_read(&r.fb, t, l, layer, 0, 0, lw, lh, back.data()) && back == data, "texture read back", l, layer);
        }
    }
    if (cleared) {
        P::State ts_st;
        ts_st.color[0].mem = t.mem, ts_st.color[0].fmt = tf, ts_st.color[0].width = t.width, ts_st.color[0].height = t.height;
        ts_st.color[0].tiling = ts.tiling, ts_st.color[0].pitch = ts.pitch, ts_st.ncolor = 1;
        P::State rts = ts_st;
        rts.color[0] = {};
        rts.color[0].mem = rt.mem, rts.color[0].fmt = tf, rts.color[0].width = t.width, rts.color[0].height = t.height;
        rts.color[0].pitch = t.width * fi.bytes;
        P::Clear tcl;
        tcl.mask = abi::kPipeClearColor | abi::kPipeClearNoMasks;
        for (float& x : tcl.color) x = static_cast<float>(rnd(256)) / 255.0f;
        check(r.fb.pipe_clear(&r.fb, ts_st, tcl), "texture target clear");
        check(gpu::sw::sw_pipe_clear(ref.data(), ref.size(), rts, tcl), "reference texture clear");
    }

    // Views: a range of the layers of an array, or one layer of a 2D array as a 2D texture
    T vtgt = tgt;
    if (arr && t.depth > 1 && !fc.deep && rnd(3) == 0) {
        t.first_layer = rnd(t.depth), t.layers = 1 + rnd(t.depth - t.first_layer);
        if (tgt == T::k2DArray && rnd(2)) vtgt = T::k2D, t.layers = 1;
        t.target = vtgt, rt.first_layer = t.first_layer, rt.layers = t.layers, rt.target = vtgt;
    }

    // Sampler: wraps the state TE has and those the shader emulates (border colour, GL_CLAMP, mirror-clamp), filters,
    // LOD range and bias on the 1/32 grid away from the level switches; cube maps seamless or face by face
    P::Sampler sm;
    const bool pot = !(t.width & (t.width - 1)) && !(t.height & (t.height - 1)) && (!vol || !(t.depth & (t.depth - 1)));
    for (abi::PipeWrap& w : sm.wrap) w = static_cast<abi::PipeWrap>(rnd(4) == 0 ? 3 + rnd(3) : chip.npot || pot ? rnd(3) : 2);
    for (float& x : sm.border) x = static_cast<float>(rnd(256)) / 255.0f;
    // Rectangles clamp (to the edge, the border or GL_CLAMP); some 1D and 2D textures take unnormalized coordinates
    if (rect)
        for (uint32_t k = 0; k < 2; ++k) sm.wrap[k] = static_cast<abi::PipeWrap>(rnd(3) == 0 ? (rnd(2) ? 3 : 5) : 2);
    sm.unnormalized = (tgt == T::k2D || tgt == T::k1D) && !target && rnd(8) == 0;
    sm.min = static_cast<abi::PipeFilter>(rnd(2)), sm.mag = static_cast<abi::PipeFilter>(rnd(2));
    sm.mip = chip.npot || pot ? static_cast<abi::PipeMipFilter>(rnd(3)) : abi::PipeMipFilter::kNone;
    sm.cube_faces = cube && rnd(2);
    auto grid = [&](int lo, int hi) {
        int v;
        do v = lo + static_cast<int>(rnd(static_cast<uint32_t>(hi - lo + 1))); while (v % 16 == 0 && v != 0);
        return static_cast<float>(v) / 32.0f;
    };
    if (rnd(3) == 0) sm.lod_bias = grid(-64, 64);
    if (rnd(3) == 0) sm.min_lod = grid(-32, 96);
    if (rnd(3) == 0) sm.max_lod = std::max(sm.min_lod, grid(-16, 160));
    if (fc.split) {
        for (abi::PipeWrap& w : sm.wrap) w = abi::PipeWrap::kClampToEdge;
        sm.min_lod = P::Sampler{}.min_lod, sm.max_lod = P::Sampler{}.max_lod;
        sm.mag = sm.min == abi::PipeFilter::kLinear ? abi::PipeFilter::kNearest : abi::PipeFilter::kLinear;
    }
    // Depth textures compare, or sample with a shadow sampler that does not; the shader compares one texel before
    // HALTI2 (nearest filters and levels), which the reference gets as its sampler
    const bool shadow = depth_fmt && !vol && rnd(4) != 0;
    if (shadow && rnd(5) != 0) sm.compare = rnd(8);
    // Unnormalized coordinates as Vulkan has them: clamped, one filter, no mipmaps, no comparison
    if (sm.unnormalized) {
        for (abi::PipeWrap& w : sm.wrap) w = abi::PipeWrap::kClampToEdge;
        sm.mag = sm.min, sm.mip = abi::PipeMipFilter::kNone, sm.compare = abi::kPipeNone;
    }
    P::Sampler rsm = sm;
    if (sm.compare != abi::kPipeNone && chip.halti < 2) {
        rsm.min = rsm.mag = abi::PipeFilter::kNearest;
        if (rsm.mip == abi::PipeMipFilter::kLinear) rsm.mip = abi::PipeMipFilter::kNearest;
    }

    // Shaders: VS position, texture coordinate and LOD; the FS samples (or outputs what the VS sampled)
    const uint32_t vs_units = chip.halti >= 1 ? 16 : chip.model == 0x400 ? 0 : 4;
    const bool vs_tex = fc.op < 0 && vs_units && rnd(5) == 0;
    // TEX, TXB, TXL, TXP (not on arrays and shadow cube maps, the reference is in .w), TXD; in the fragment shader
    // TXF (not on cube maps and shadow samplers) and TXS, which need HALTI2
    const uint32_t fs_ops = vtgt == T::k1DArray || vtgt == T::k2DArray || (shadow && cube) ? 3 : 4;
    S::Op op = vs_tex ? (rnd(2) ? S::Op::kTex : S::Op::kTxl) : static_cast<S::Op>(static_cast<uint32_t>(S::Op::kTex) + rnd(fs_ops));
    const uint32_t pick = rnd(chip.halti >= 2 ? 4 : 9);
    if (pick == 0) op = S::Op::kTxd;
    else if (pick == 1 && !vs_tex && !cube && !shadow) op = S::Op::kTxf;
    else if (pick == 2 && !vs_tex) op = S::Op::kTxs;
    if (fc.op >= 0 && !(static_cast<S::Op>(fc.op) == S::Op::kTxf && (cube || shadow))) op = static_cast<S::Op>(fc.op);
    const bool fetch = op == S::Op::kTxf, query = op == S::Op::kTxs;
    const uint8_t unit = static_cast<uint8_t>(rnd(vs_tex ? vs_units : chip.halti >= 1 ? 16 : 8));
    S::Module vs, fs;
    vs.stage = S::Stage::kVertex, fs.stage = S::Stage::kFragment;
    const S::TexTarget tt = ir_target(vtgt, shadow);
    const uint32_t a0 = vs.input(S::Sem::kGeneric, 0), a1 = vs.input(S::Sem::kGeneric, 1), a2 = vs.input(S::Sem::kGeneric, 2);
    const uint32_t a3 = vs.input(S::Sem::kGeneric, 3), a4 = vs.input(S::Sem::kGeneric, 4);
    vs.emit(S::Op::kMov, S::odst(vs.output(S::Sem::kPosition)), S::isrc(a0));
    const uint32_t o0 = vs.output(S::Sem::kGeneric, 0), o1 = vs.output(S::Sem::kGeneric, 1);
    const uint32_t c = fs.input(S::Sem::kGeneric, 0), o = fs.output(S::Sem::kColor, 0);
    // TXF texel coordinates and TXF / TXS LODs: F2I of the varyings, which stay off the integers
    auto sample = [&](S::Module& m, uint32_t dst, uint32_t in, uint32_t lod, uint32_t dx, uint32_t dy) {
        m.sampler(unit, tt);
        if (fetch || query) {
            const uint32_t ti = m.temp(3);
            m.emit(S::Op::kF2I, S::rdst(ti), S::isrc(in));
            m.emit(S::Op::kF2I, S::rdst(ti + 1), S::isrc(lod));
            S::Inst& i = fetch ? m.emit(op, S::rdst(ti + 2), S::rsrc(ti), S::rsrc(ti + 1, S::swz(0, 0, 0, 0)))
                               : m.emit(op, S::rdst(ti + 2), S::rsrc(ti + 1, S::swz(0, 0, 0, 0)));
            i.unit = unit, i.target = tt;
            if (fetch) m.emit(S::Op::kMov, S::odst(dst), S::rsrc(ti + 2));
            else {
                m.emit(S::Op::kI2F, S::rdst(ti), S::rsrc(ti + 2));
                m.emit(S::Op::kMul, S::odst(dst), S::rsrc(ti), S::msrc(m.imm_f(1.0f / 128, 1.0f / 128, 1.0f / 128, 1.0f / 128)));
            }
            return;
        }
        S::Inst& i = op == S::Op::kTxd ? m.emit(op, S::odst(dst), S::isrc(in), S::isrc(dx), S::isrc(dy))
                                       : m.emit(op, S::odst(dst), S::isrc(in), S::isrc(lod, S::swz(0, 0, 0, 0)));
        i.unit = unit, i.target = tt;
    };
    if (vs_tex) {
        sample(vs, o0, a1, a2, a3, a4);
        fs.emit(S::Op::kMov, S::odst(o), S::isrc(c));
    } else {
        const uint32_t o2 = vs.output(S::Sem::kGeneric, 2), o3 = vs.output(S::Sem::kGeneric, 3);
        vs.emit(S::Op::kMov, S::odst(o0), S::isrc(a1));
        vs.emit(S::Op::kMov, S::odst(o1), S::isrc(a2));
        vs.emit(S::Op::kMov, S::odst(o2), S::isrc(a3));
        vs.emit(S::Op::kMov, S::odst(o3), S::isrc(a4));
        sample(fs, o, c, fs.input(S::Sem::kGeneric, 1), fs.input(S::Sem::kGeneric, 2), fs.input(S::Sem::kGeneric, 3));
    }
    P::Shader* dvs = r.fb.pipe_shader_create(&r.fb, vs);
    P::Shader* dfs = r.fb.pipe_shader_create(&r.fb, fs);
    ++stats.scenes, ++stats.textured, stats.focused += fc.tgt >= 0;
    // 3D and array textures need HALTI0, TXF and TXS HALTI2: the compiler declines them before
    const bool varr = vtgt == T::k1DArray || vtgt == T::k2DArray;
    if (((vol || varr) && chip.halti < 0) || ((fetch || query) && chip.halti < 2)) {
        check(!(vs_tex ? dvs : dfs), "3D and array textures before HALTI0, TXF and TXS before HALTI2 declined");
        ++stats.declined;
        if (dvs) r.fb.pipe_shader_destroy(&r.fb, dvs);
        if (dfs) r.fb.pipe_shader_destroy(&r.fb, dfs);
        r.errors(chip.name);
        return;
    }
    check(dvs && dfs, "textured shaders compile", static_cast<uint32_t>(op));
    st.vs = dvs, st.fs = dfs, st.vs_ir = &vs, st.fs_ir = &fs;
    const uint32_t stage = vs_tex ? 0 : P::kStageFs;
    st.tex[stage][unit] = {t, sm};

    // A quad over a random rectangle: texels per pixel 2^lx and 2^ly, the LOD (fractions away from the level
    // switches at 0 and .5) minus the bias; TXB / TXL add or set the LOD, TXP divides by .w. 3D textures change r
    // along the minor axis, below the LOD; cube maps map face coordinates of a face to directions (they may reach
    // the neighbours); array layers change by 1/8 a pixel, centres 3/32 off the rounding points
    const float lod = static_cast<float>(static_cast<int>(rnd(fc.split ? 3 : 8)) - 3) + (rnd(2) ? 0.15f : 0.65f) + 0.2f * frand();
    const float extra = op == S::Op::kTxb || op == S::Op::kTxl ? grid(-48, 48) : 0.0f;
    const float base = op == S::Op::kTxl ? 0.0f : lod - sm.lod_bias - extra;
    const uint32_t bl = std::min(t.base_level, t.levels - 1);
    const float bw0 = static_cast<float>(std::max(t.width >> bl, 1u)), bh0 = static_cast<float>(std::max(t.height >> bl, 1u));
    const float bd0 = static_cast<float>(std::max(t.depth >> bl, 1u));
    const bool xmajor = one_d || rnd(2);
    const float ds = std::exp2(xmajor ? base : base - 1.0f - frand()) / bw0, dt = std::exp2(xmajor ? base - 1.0f - frand() : base) / bh0;
    const float drr = vol ? std::exp2(base - 1.0f - frand()) / bd0 : 0.0f;
    const float x0 = static_cast<float>(rnd(kW / 2)), y0 = static_cast<float>(rnd(kH / 2));
    // Inside the viewport: vertices the PA makes by clipping leave the 1/16 grid and tilt the coordinate planes
    const float x1 = std::min(x0 + 16 + static_cast<float>(rnd(kW / 2)), static_cast<float>(kW));
    const float y1 = std::min(y0 + 16 + static_cast<float>(rnd(kH / 2)), static_cast<float>(kH));
    const float s0 = cube ? frand() * 1.6f - 0.3f : frand() * 4.0f - 2.0f, t0 = cube ? frand() * 1.6f - 0.3f : frand() * 4.0f - 2.0f;
    const float r0 = frand() * 4.0f - 2.0f, q = op == S::Op::kTxp ? 0.5f + 2.0f * frand() : 1.0f;
    const uint32_t face = rnd(6);
    const float ma = 0.5f + 1.5f * frand();
    const float l0 = static_cast<float>(static_cast<int>(rnd(P::view_layers(t) + 2)) - 1) + 1.0f / 32.0f;
    const float dl = arr ? static_cast<float>(static_cast<int>(rnd(3)) - 1) / 8.0f : 0.0f;
    const float zl = op == S::Op::kTxl ? lod - sm.lod_bias : extra;
    // The reference: after the coordinates and the layer, from -0.25 to 1.25 over the quad
    const uint32_t refc = vtgt == T::k1D ? 1 : vtgt == T::k2D || vtgt == T::k1DArray ? 2 : 3;
    const float ref0 = frand() * 1.5f - 0.25f, dref = (frand() * 1.5f - 0.25f - ref0) / static_cast<float>(kW);
    TexVtx quad[4];
    const float px[4] = {x0, x1, x0, x1}, py[4] = {y0, y0, y1, y1};
    for (uint32_t i = 0; i < 4; ++i) {
        quad[i].pos[0] = px[i] / kW * 2.0f - 1.0f, quad[i].pos[1] = py[i] / kH * 2.0f - 1.0f;
        quad[i].pos[2] = 0.0f, quad[i].pos[3] = 1.0f;
        const float ss = s0 + ds * (px[i] - x0), tc = one_d ? 0.0f : t0 + dt * (py[i] - y0);
        const float rr = r0 + drr * (xmajor ? py[i] - y0 : px[i] - x0);
        float cc[3] = {ss, tc, rr};
        if (cube) {
            const float a = (2.0f * ss - 1.0f) * ma, b = (2.0f * tc - 1.0f) * ma;
            const float dirs[6][3] = {{ma, -b, -a}, {-ma, -b, a}, {a, ma, b}, {a, -ma, -b}, {a, -b, ma}, {-a, -b, -ma}};
            for (uint32_t k = 0; k < 3; ++k) cc[k] = dirs[face][k];
        }
        if (tgt == T::k1DArray) cc[1] = l0 + dl * (py[i] - y0);
        if (vtgt == T::k2DArray) cc[2] = l0 + dl * (px[i] - x0);
        float c4[4] = {cc[0], cc[1], cc[2], 1.0f};
        if (shadow) c4[refc] = ref0 + dref * (px[i] - x0 + py[i] - y0);
        for (uint32_t k = 0; k < 3; ++k) quad[i].coord[k] = c4[k] * q;
        quad[i].coord[3] = refc == 3 && shadow ? c4[3] : q;
        quad[i].lod[0] = zl, quad[i].lod[1] = quad[i].lod[2] = 0.0f, quad[i].lod[3] = 1.0f;
        // Rectangles and unnormalized samplers take texels
        if (rect || sm.unnormalized) quad[i].coord[0] *= bw0, quad[i].coord[1] *= rect ? bh0 : 1.0f;
    }
    // TXD: the derivatives of the coordinates, by 1/2, 1 or 2
    const float gf = std::exp2(static_cast<float>(static_cast<int>(rnd(3)) - 1));
    for (uint32_t i = 0; i < 4; ++i)
        for (uint32_t k = 0; k < 4; ++k) {
            quad[i].dx[k] = gf * (quad[1].coord[k] - quad[0].coord[k]) / (x1 - x0);
            quad[i].dy[k] = gf * (quad[2].coord[k] - quad[0].coord[k]) / (y1 - y0);
        }
    // TXF: texels of a level at 2^-k a pixel from its corner, a constant layer or slice; TXF and TXS: level + 1/2
    const uint32_t avail = std::min(std::max(t.max_level, bl), t.levels - 1) - bl + 1;
    const uint32_t flv = fc.deep && avail > 1 ? 1 + rnd(avail - 1) : rnd(avail);
    if (fetch || query) {
        const uint32_t lw = std::max(t.width >> (bl + flv), 1u), lh = std::max(t.height >> (bl + flv), 1u);
        const uint32_t ld = std::max(t.depth >> (bl + flv), 1u);
        auto step = [](uint32_t n, float span) {
            float a = 1.0f;
            while (span * a > static_cast<float>(n)) a *= 0.5f;
            return a;
        };
        const float ax = step(lw, x1 - x0), ay = step(lh, y1 - y0);
        const float lay = static_cast<float>(rnd(vol ? ld : P::view_layers(t))) + 0.5f;
        for (uint32_t i = 0; i < 4; ++i) {
            const float fx = (px[i] - x0) * ax, fy = (py[i] - y0) * ay;
            quad[i].coord[0] = fx, quad[i].coord[1] = one_d ? (vtgt == T::k1DArray ? lay : 0.5f) : fy;
            quad[i].coord[2] = vol || vtgt == T::k2DArray ? lay : 0.5f, quad[i].coord[3] = 0.5f;
            quad[i].lod[0] = static_cast<float>(flv) + 0.5f;
        }
    }
    std::memcpy(r.display.data() + kVb, quad, sizeof(quad));
    std::memcpy(ref.data() + kVb, quad, sizeof(quad));
    st.vb[0].mem = {kVb, sizeof(quad)}, st.vb[0].stride = sizeof(TexVtx);
    st.attrib[0] = {0, 0, F::kR32G32B32A32Float, 0}, st.attrib[1] = {1, 0, F::kR32G32B32A32Float, 16};
    st.attrib[2] = {2, 0, F::kR32G32B32A32Float, 32}, st.attrib[3] = {3, 0, F::kR32G32B32A32Float, 48};
    st.attrib[4] = {4, 0, F::kR32G32B32A32Float, 64}, st.nattrib = 5;
    P::Draw dr;
    dr.prim = abi::PipePrim::kTriangleStrip, dr.count = 4;

    P::State rs = st;
    rs.vs = rs.fs = nullptr;
    rs.color[0] = {};
    rs.color[0].mem = {kRefColor, uint64_t{kW} * kH * 4}, rs.color[0].fmt = cfmt;
    rs.color[0].width = kW, rs.color[0].height = kH, rs.color[0].pitch = kW * 4;
    rs.tex[stage][unit] = {rt, rsm};
    P::Clear cl;
    cl.mask = abi::kPipeClearColor | abi::kPipeClearNoMasks;
    for (float& x : cl.color) x = static_cast<float>(rnd(256)) / 255.0f;
    check(r.fb.pipe_clear(&r.fb, st, cl), "driver clear");
    check(gpu::sw::sw_pipe_clear(ref.data(), ref.size(), rs, cl), "reference clear");

    // What the TE cannot read is declined: split colour targets, rows of 16 without TEXTURE_HALIGN, supertiles
    // without SUPERTILED_TEXTURE, seamless cube filtering without SEAMLESS_CUBE_MAP; and the border colour it does not have
    bool can = true;
    if (target) {
        // depth targets: tiled or supertiled, split over two pixel pipes without SINGLE_BUFFER
        // split ones through a copy: supertiled where the TE reads that, else tiled
        const uint32_t tl = zs_target ? (chip.pipes > 1 && !chip.single ? 4u : 0u) | (chip.super ? 2u : 0u) : ts.tiling & 0xffu;
        const bool tiled_ok = (t.width + 15) / 16 * 16 == (t.width + 3) / 4 * 4 || chip.tex_halign;
        can = (tl & 4u) ? ((tl & 2u) && chip.super_tex) || tiled_ok : (tl & 2u) ? chip.super_tex : tiled_ok;
        stats.split_sampled += can && (tl & 4u);
    }
    if (cube && !sm.cube_faces && (rsm.min == abi::PipeFilter::kLinear || rsm.mag == abi::PipeFilter::kLinear) && !chip.seamless)
        can = false;
    // Views of layers whose images do not start 64-byte aligned in some level
    const bool sup = chip.super && chip.super_tex && !fi.compressed && t.width >= 64 && t.height >= 64;
    for (uint32_t l = t.base_level; t.first_layer && l < t.levels && l <= std::max(t.max_level, t.base_level); ++l) {
        const uint32_t lw = std::max(t.width >> l, 1u), lh = std::max(t.height >> l, 1u), a = sup ? 64 : 4;
        const uint64_t image = fi.compressed ? uint64_t{(lw + 3) / 4} * ((lh + 3) / 4) * fi.bytes
                                             : uint64_t{(lw + a - 1) / a * a} * ((lh + a - 1) / a * a) * fi.bytes;
        can &= image * t.first_layer % 64 == 0;
    }
    // The shader's border colour, with its own LOD, levels and filters where they change; not on separate cube faces;
    // mirror-clamp not with a bias (implicit LODs become TEXLDD), not on separate cube faces
    const bool lmin = rsm.min == abi::PipeFilter::kLinear, lmag = rsm.mag == abi::PipeFilter::kLinear;
    bool border = false, mirror = false;
    for (uint32_t k = 0; k < (one_d ? 1u : vol ? 3u : 2u); ++k) {
        border |= sm.wrap[k] == abi::PipeWrap::kClampToBorder || (sm.wrap[k] == abi::PipeWrap::kClamp && (lmin || lmag));
        mirror |= sm.wrap[k] == abi::PipeWrap::kMirrorClampToEdge;
    }
    if (cube && !sm.cube_faces) border = mirror = false;
    const uint32_t last = std::max(std::min(t.max_level, t.levels - 1), t.base_level);
    bool emulated = true;
    if (cube) emulated = !border && !mirror;
    const bool own_lod = border && !cube && (lmin != lmag || (sm.mip != abi::PipeMipFilter::kNone && last > t.base_level));
    if (mirror && op == S::Op::kTxb && !cube && !own_lod) emulated = false;
    if (fetch || query) border = mirror = false;
    r.fb.pipe_reason = nullptr;
    if (!can || !emulated) {
        const bool declined = !r.fb.pipe_draw_supported(&r.fb, st, dr) && r.fb.pipe_reason;
        check(declined, "texture the TE cannot sample declined");
        if (!declined)
            std::printf("  %s: target %u tiling 0x%x width %u target %u emulated %u\n", chip.name, target, ts.tiling, t.width,
                        static_cast<uint32_t>(tgt), emulated);
        ++stats.declined;
    } else if (!r.fb.pipe_draw_supported(&r.fb, st, dr)) {
        check(false, "textured draw declined");
        std::printf("  %s textured draw declined: %s\n", chip.name, r.fb.pipe_reason ? r.fb.pipe_reason : "?");
    } else {
        check(r.fb.pipe_draw(&r.fb, st, dr), "textured draw");
        check(gpu::sw::sw_pipe_draw(ref.data(), ref.size(), rs, dr), "textured reference draw");
        r.fb.hw_wait_idle(&r.fb);
        check(r.g.texels != 0 || query, "the model sampled the texture");
        ++stats.tex_drawn;
        stats.tex_kinds[static_cast<uint32_t>(tgt)]++;
        stats.tex_depth += depth_fmt, stats.tex_compare += sm.compare != abi::kPipeNone, stats.tex_zs += zs_target;
        stats.tex_ops[static_cast<uint32_t>(op) - static_cast<uint32_t>(S::Op::kTex)]++;
        stats.tex_rect += rect, stats.tex_unnorm += sm.unnormalized, stats.tex_border += border, stats.tex_border_lod += border && own_lod, stats.tex_mirror += mirror;
    }

    std::vector<uint8_t> got(size_t{kW} * kH * 4);
    check(r.fb.color_read(&r.fb, cs, {0, 0, kW, kH}, got.data(), kW * 4), "colour read");
    uint32_t bad = 0, first = ~0u;
    for (uint32_t i = 0; i < kW * kH; ++i) {
        bool ok = true;
        for (uint32_t ch = 0; ch < 4; ++ch) {
            const int dlt = int{got[i * 4 + ch]} - int{ref[kRefColor + i * 4 + ch]};
            ok &= dlt >= -kTexTol && dlt <= kTexTol;
        }
        if (!ok && first == ~0u) first = i;
        bad += !ok;
    }
    stats.pixels += kW * kH, stats.edge += bad, stats.tex_edge += bad, stats.tex_worst = std::max(stats.tex_worst, bad);
    check(bad <= kTexAllowed, "textured scene matches the reference", bad, first);
    if (bad > kTexAllowed) {
        uint32_t a = 0, e = 0;
        std::memcpy(&a, &got[first * 4], 4), std::memcpy(&e, &ref[kRefColor + first * 4], 4);
        std::printf("  %s textured scene %u: %u pixels differ, first (%u, %u) 0x%08x want 0x%08x\n"
                    "    fmt %u %ux%ux%u target %u levels %u base %u max %u swz %u%u%u%u colour target %u op %u vs %u unit %u\n"
                    "    wrap %u/%u/%u min %u mag %u mip %u faces %u bias %g lod [%g, %g] lod %g extra %g q %g ds %g dt %g\n",
                    chip.name, stats.scenes, bad, first % kW, first / kW, a, e, static_cast<uint32_t>(tf), t.width, t.height,
                    t.depth, static_cast<uint32_t>(tgt), t.levels, t.base_level, t.max_level, t.swizzle[0], t.swizzle[1],
                    t.swizzle[2], t.swizzle[3], target, static_cast<uint32_t>(op), vs_tex, unit,
                    static_cast<uint32_t>(sm.wrap[0]), static_cast<uint32_t>(sm.wrap[1]), static_cast<uint32_t>(sm.wrap[2]),
                    static_cast<uint32_t>(sm.min), static_cast<uint32_t>(sm.mag), static_cast<uint32_t>(sm.mip), sm.cube_faces,
                    sm.lod_bias, sm.min_lod, sm.max_lod, lod, extra, q, ds, dt);
    }
    r.fb.pipe_shader_destroy(&r.fb, dvs), r.fb.pipe_shader_destroy(&r.fb, dfs);
    r.errors(chip.name);
}

// Several render targets (with holes) of random formats, sharing a blend state and mask that some scenes break for
// one target, or the constant colour across R/B orders, or with an output the FS does not write: those are declined.
// Each target gets the colour rotated by its index; full and scissored masked clears (quads of one FS per count)
void mrt_scene(const Chip& chip, std::mt19937& rng, Stats& stats) {
    Rig r(chip);
    check(attach_draw(r.fb, r.d), "attach draw");
    auto rnd = [&](uint32_t n) { return static_cast<uint32_t>(rng() % n); };
    auto unit = [&]() { return static_cast<float>(rng() % 1024) / 1023.0f; };
    const uint32_t rts = chip.halti >= 2 ? 8 : chip.halti >= 0 ? 4 : 1;
    const uint32_t n = 2 + rnd(rts > 1 ? rts - 1 : 3);
    // Some targets larger than the others: the draw covers the smallest
    constexpr uint64_t kRefMrt = 0xa0000, kRefMrtStep = 0xc000;
    const bool sizes = rnd(3) == 0;
    uint32_t tw[P::kMaxTargets] = {}, th[P::kMaxTargets] = {}, mw = 0, mh = 0;
    std::vector<uint8_t> ref(kDisplayBytes, 0);
    P::State st, rs;
    fb::ColorSurf cs[P::kMaxTargets];
    F fmt[P::kMaxTargets] = {};
    bool valid[P::kMaxTargets] = {};
    uint32_t nvalid = 0;
    for (uint32_t i = 0; i < n; ++i) {
        valid[i] = rnd(6) != 0 || (i == n - 1 && !nvalid);
        if (!valid[i]) continue;
        ++nvalid;
        fmt[i] = rnd(3) == 0 ? F::kB5G6R5Unorm : rnd(2) ? F::kB8G8R8A8Unorm : F::kR8G8B8A8Unorm;
        tw[i] = sizes && rnd(2) ? kW + 4 * (1 + rnd(4)) : kW, th[i] = sizes && rnd(2) ? kH + 2 * (1 + rnd(4)) : kH;
        mw = std::max(mw, tw[i]), mh = std::max(mh, th[i]);
        cs[i].fmt = fmt[i], cs[i].width = tw[i], cs[i].height = th[i], cs[i].use = abi::kTexUseTarget;
        check(r.fb.color_layout(&r.fb, cs[i]), "colour layout", cs[i].bytes);
        uint8_t* cpu = nullptr;
        cs[i].vram_off = r.take(cs[i].bytes, cpu);
        P::Surface& s = st.color[i];
        s.mem = {cs[i].vram_off, cs[i].bytes}, s.fmt = fmt[i], s.width = tw[i], s.height = th[i], s.tiling = cs[i].tiling;
        s.pitch = cs[i].pitch;
        P::Surface& t = rs.color[i];
        t.mem = {kRefMrt + i * kRefMrtStep, uint64_t{tw[i]} * th[i] * cpp_of(fmt[i])}, t.fmt = fmt[i], t.width = tw[i];
        t.height = th[i], t.pitch = tw[i] * cpp_of(fmt[i]);
    }
    st.ncolor = rs.ncolor = n;
    const bool depth = rnd(2);
    if (depth) {
        const uint64_t zb = r.fb.pipe_zs_size(&r.fb, F::kZ24UnormS8Uint, kW, kH, kW * 4);
        check(zb && kDepth + zb <= kDisplayBytes, "depth layout", zb);
        st.zs.mem = {kDepth, zb}, st.zs.fmt = F::kZ24UnormS8Uint, st.zs.width = kW, st.zs.height = kH, st.zs.driver_zs = true;
        rs.zs.mem = {kRefDepth, uint64_t{kW} * kH * 4}, rs.zs.fmt = F::kZ24UnormS8Uint, rs.zs.width = kW, rs.zs.height = kH;
        rs.zs.pitch = kW * 4;
        st.ds.depth_test = st.ds.depth_write = true, st.ds.depth_func = abi::PipeCompare::kLess;
    }
    st.vp = {0, 0, static_cast<float>(mw), static_cast<float>(mh), 0.0f, 1.0f};
    P::Blend b;
    if (rnd(2)) {
        b.enable = true;
        b.src_rgb = static_cast<abi::PipeBlendFactor>(rnd(15)), b.dst_rgb = static_cast<abi::PipeBlendFactor>(rnd(15));
        b.src_a = static_cast<abi::PipeBlendFactor>(rnd(15)), b.dst_a = static_cast<abi::PipeBlendFactor>(rnd(15));
        b.eq_rgb = static_cast<abi::PipeBlendEq>(rnd(5)), b.eq_a = static_cast<abi::PipeBlendEq>(rnd(5));
        for (float& k : st.blend_color) k = static_cast<float>(rnd(256)) / 255.0f;
    }
    if (rnd(4) == 0) b.color_mask = static_cast<uint8_t>(rnd(16));
    if (rnd(6) == 0) b.logic = true, b.logic_op = static_cast<abi::PipeLogicOp>(rnd(16));
    for (P::Blend& x : st.blend) x = b;
    // One target with another state; R/B mixed masks and constant colours
    const uint32_t odd = rnd(5) == 0 ? rnd(n) : P::kMaxTargets;
    if (odd < n) {
        const uint32_t how = rnd(3);
        if (how == 2 && b.enable && !b.logic) st.blend[odd].src_rgb = static_cast<abi::PipeBlendFactor>((static_cast<uint32_t>(b.src_rgb) + 1 + rnd(14)) % 15);
        else if (how) st.blend[odd].enable = !b.enable;
        else st.blend[odd].color_mask = static_cast<uint8_t>(b.color_mask ^ (1u << rnd(4)));
    }
    auto pe_mask = [](uint32_t m, bool swap) { return swap ? (m & 0xau) | (m & 1u) << 2 | (m & 4u) >> 2 : m; };
    using B = abi::PipeBlendFactor;
    auto konst = [](B f) { return f == B::kConstColor || f == B::kOneMinusConstColor; };
    bool apart = false;
    int32_t first = -1;
    for (uint32_t i = 0; i < n; ++i) {
        if (!valid[i]) continue;
        if (first < 0) {
            first = static_cast<int32_t>(i);
            continue;
        }
        const P::Blend &a = st.blend[first], &x = st.blend[i];
        const bool sa = fmt[first] == F::kR8G8B8A8Unorm, sx = fmt[i] == F::kR8G8B8A8Unorm;
        apart |= a.enable != x.enable || pe_mask(a.color_mask, sa) != pe_mask(x.color_mask, sx);
        apart |= a.enable && !a.logic && a.src_rgb != x.src_rgb;
        apart |= a.enable && !a.logic && (konst(a.src_rgb) || konst(a.dst_rgb)) && sa != sx && st.blend_color[0] != st.blend_color[2];
    }
    // The FS writes the colour rotated by the output index; some scenes leave one target's output out
    // (with one target only it keeps its output: that slot would be undefined rather than declined)
    uint32_t missing = rnd(8) == 0 ? rnd(n) : P::kMaxTargets;
    if (missing < n && valid[missing] && nvalid == 1) missing = P::kMaxTargets;
    Shaders sh;
    S::Module &vs = sh.vs, &fs = sh.fs;
    vs.stage = S::Stage::kVertex, fs.stage = S::Stage::kFragment;
    const uint32_t a0 = vs.input(S::Sem::kGeneric, 0), a1 = vs.input(S::Sem::kGeneric, 1);
    vs.emit(S::Op::kMov, S::odst(vs.output(S::Sem::kPosition)), S::isrc(a0));
    vs.emit(S::Op::kMov, S::odst(vs.output(S::Sem::kGeneric, 0)), S::isrc(a1));
    // outputs beyond [0, 1] in some scenes, which the PS saturates for unorm targets
    const uint32_t c = fs.input(S::Sem::kGeneric, 0);
    const bool wide = rnd(3) == 0;
    for (uint32_t i = 0; i < n; ++i)
        if (i != missing)
            fs.emit(wide ? S::Op::kMad : S::Op::kMov, S::odst(fs.output(S::Sem::kColor, static_cast<uint8_t>(i))),
                    S::isrc(c, S::swz(i % 4, (i + 1) % 4, (i + 2) % 4, (i + 3) % 4)), S::msrc(fs.imm_f(2.0f, 2.0f, 2.0f, 2.0f)),
                    S::msrc(fs.imm_f(-0.5f, -0.5f, -0.5f, -0.5f)));
    const bool lacks = missing < n && valid[missing];
    sh.dvs = r.fb.pipe_shader_create(&r.fb, vs), sh.dfs = r.fb.pipe_shader_create(&r.fb, fs);
    ++stats.scenes;
    // Outputs past the core's targets do not compile, more targets are declined
    uint32_t outs = 0;
    for (const S::Io& o : fs.outputs) outs = std::max(outs, o.index + 1u);
    if (rts < n) {
        check(rts < outs ? !sh.dfs : sh.dvs && sh.dfs, "outputs beyond the render targets declined");
        if (sh.dvs && sh.dfs) {
            st.vs = sh.dvs, st.fs = sh.dfs, st.vs_ir = &vs, st.fs_ir = &fs;
            P::Draw dr;
            dr.prim = abi::PipePrim::kTriangles, dr.count = 3;
            check(!r.fb.pipe_draw_supported(&r.fb, st, dr) && r.fb.pipe_reason, "render targets beyond the core declined");
        }
        ++stats.declined;
        if (sh.dvs) r.fb.pipe_shader_destroy(&r.fb, sh.dvs);
        if (sh.dfs) r.fb.pipe_shader_destroy(&r.fb, sh.dfs);
        r.errors(chip.name);
        return;
    }
    check(sh.dvs && sh.dfs, "shaders compile");
    st.vs = sh.dvs, st.fs = sh.dfs, st.vs_ir = &vs, st.fs_ir = &fs;
    const uint32_t nv = 3 * (1 + rnd(6));
    std::vector<Vtx> v(nv);
    for (Vtx& x : v) {
        const float wx = static_cast<float>(rnd(mw * 16 + 1)) / 16.0f, wy = static_cast<float>(rnd(mh * 16 + 1)) / 16.0f;
        x.pos[0] = wx / static_cast<float>(mw) * 2.0f - 1.0f, x.pos[1] = wy / static_cast<float>(mh) * 2.0f - 1.0f;
        x.pos[2] = unit() * 1.8f - 0.9f, x.pos[3] = 1.0f;
        for (float& k : x.col) k = static_cast<float>(rnd(257)) / 256.0f;
    }
    // Targets of several sizes: a first triangle over the whole viewport reaches past the smallest
    if (sizes) v[0].pos[0] = v[0].pos[1] = v[1].pos[1] = v[2].pos[0] = -1.0f, v[1].pos[0] = v[2].pos[1] = 1.0f;
    std::memcpy(r.display.data() + kVb, v.data(), v.size() * sizeof(Vtx));
    std::memcpy(ref.data() + kVb, v.data(), v.size() * sizeof(Vtx));
    st.vb[0].mem = {kVb, v.size() * sizeof(Vtx)}, st.vb[0].stride = sizeof(Vtx);
    st.attrib[0] = {0, 0, F::kR32G32B32A32Float, 0}, st.attrib[1] = {1, 0, F::kR32G32B32A32Float, 16}, st.nattrib = 2;
    P::Draw dr;
    dr.prim = abi::PipePrim::kTriangles, dr.count = nv;
    const P::State base = rs;
    rs = st;
    rs.vs = rs.fs = nullptr;
    for (uint32_t i = 0; i < n; ++i) rs.color[i] = base.color[i];
    rs.zs = base.zs;

    P::State cst = st, crs = rs;
    for (uint32_t i = 0; i < n; ++i) cst.blend[i].color_mask = crs.blend[i].color_mask = 0xf;
    P::Clear cl;
    cl.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearNoMasks;
    for (float& x : cl.color) x = static_cast<float>(rnd(256)) / 255.0f;
    cl.depth = unit();
    check(r.fb.pipe_clear(&r.fb, cst, cl), "driver clear");
    check(gpu::sw::sw_pipe_clear(ref.data(), ref.size(), crs, cl), "reference clear");
    if (rnd(3) == 0) {
        // a scissored colour clear with the shared mask: a quad over all targets
        P::State mst = cst, mrs = crs;
        mst.scissor_en = mrs.scissor_en = true;
        mst.scissor = {rnd(kW / 2), rnd(kH / 2), 1 + rnd(kW / 2), 1 + rnd(kH / 2)}, mrs.scissor = mst.scissor;
        for (uint32_t i = 0; i < n; ++i) mst.blend[i].color_mask = mrs.blend[i].color_mask = 0xf;
        P::Clear mc;
        mc.mask = abi::kPipeClearColor;
        for (float& x : mc.color) x = static_cast<float>(rnd(256)) / 255.0f;
        const uint64_t draws = r.g.draws;
        check(r.fb.pipe_clear(&r.fb, mst, mc), "scissored clear of all targets");
        if (r.fb.pipe_reason) std::printf("  %s: %s\n", chip.name, r.fb.pipe_reason);
        r.fb.hw_wait_idle(&r.fb);
        check(r.g.draws == draws + 1, "scissored clear drawn as a quad");
        check(gpu::sw::sw_pipe_clear(ref.data(), ref.size(), mrs, mc), "reference scissored clear");
    }
    r.fb.pipe_reason = nullptr;
    if (apart || lacks) {
        check(!r.fb.pipe_draw_supported(&r.fb, st, dr) && r.fb.pipe_reason, "render targets the PE cannot share declined");
        ++stats.declined;
    } else if (!r.fb.pipe_draw_supported(&r.fb, st, dr)) {
        check(false, "render targets draw declined");
        std::printf("  %s: %s\n", chip.name, r.fb.pipe_reason ? r.fb.pipe_reason : "?");
    } else {
        check(r.fb.pipe_draw(&r.fb, st, dr), "render targets draw");
        check(gpu::sw::sw_pipe_draw(ref.data(), ref.size(), rs, dr), "reference render targets draw");
        r.fb.hw_wait_idle(&r.fb);
        ++stats.mrt_drawn, stats.mrt_targets += nvalid;
    }
    for (uint32_t i = 0; i < n; ++i) {
        if (!valid[i]) continue;
        const uint32_t cc = cpp_of(fmt[i]), np = tw[i] * th[i];
        std::vector<uint8_t> got(size_t{np} * cc);
        check(r.fb.color_read(&r.fb, cs[i], {0, 0, tw[i], th[i]}, got.data(), tw[i] * cc), "colour read");
        const uint8_t* e = ref.data() + rs.color[i].mem.vram;
        uint32_t bad = 0, at = ~0u;
        for (uint32_t p = 0; p < np; ++p) {
            bool ok = true;
            if (cc == 4) {
                for (uint32_t ch = 0; ch < 4; ++ch) ok &= std::abs(int{got[p * 4 + ch]} - int{e[p * 4 + ch]}) <= 2;
            } else {
                uint16_t x, y;
                std::memcpy(&x, &got[p * 2], 2), std::memcpy(&y, &e[p * 2], 2);
                ok = std::abs((x >> 11) - (y >> 11)) <= 1 && std::abs((x >> 5 & 63) - (y >> 5 & 63)) <= 1 && std::abs((x & 31) - (y & 31)) <= 1;
            }
            if (!ok && at == ~0u) at = p;
            bad += !ok;
        }
        stats.pixels += np, stats.edge += bad;
        check(bad <= np / 256, "render target matches the reference", bad, i);
        if (bad > np / 256)
            std::printf("  %s render target %u of %u fmt %u: %u pixels differ, first (%u, %u) 0x%08x want 0x%08x, blend %u mask 0x%x logic %u depth %u\n",
                        chip.name, i, n, static_cast<uint32_t>(fmt[i]), bad, at % tw[i], at / tw[i],
                        got[at * cc] | got[at * cc + 1] << 8 | (cc == 4 ? got[at * cc + 2] << 16 | uint32_t{got[at * cc + 3]} << 24 : 0u),
                        e[at * cc] | e[at * cc + 1] << 8 | (cc == 4 ? e[at * cc + 2] << 16 | uint32_t{e[at * cc + 3]} << 24 : 0u),
                        b.enable, b.color_mask, b.logic, depth);
        for (uint32_t k = 0; k < n && bad > np / 256; ++k)
            std::printf("    target %u valid %u fmt %u mask 0x%x enable %u missing %u factors %u %u %u %u eq %u %u k %g %g %g %g\n", k, valid[k], static_cast<uint32_t>(fmt[k]), st.blend[k].color_mask, st.blend[k].enable, missing,
                        static_cast<uint32_t>(st.blend[k].src_rgb), static_cast<uint32_t>(st.blend[k].dst_rgb), static_cast<uint32_t>(st.blend[k].src_a), static_cast<uint32_t>(st.blend[k].dst_a),
                        static_cast<uint32_t>(st.blend[k].eq_rgb), static_cast<uint32_t>(st.blend[k].eq_a), st.blend_color[0], st.blend_color[1], st.blend_color[2], st.blend_color[3]);
    }
    r.fb.pipe_shader_destroy(&r.fb, sh.dvs), r.fb.pipe_shader_destroy(&r.fb, sh.dfs);
    r.errors(chip.name);
}

// Draws without vertex buffers: a vertex shader of the vertex id only places vertices on a 4 × 4 grid and colours
// them by the id (HALTI2, where the cores have integers; earlier cores decline it), and one without any input
void vid_scene(const Chip& chip, std::mt19937& rng, Stats& stats) {
    Rig r(chip);
    check(attach_draw(r.fb, r.d), "attach draw");
    auto rnd = [&](uint32_t n) { return static_cast<uint32_t>(rng() % n); };
    fb::ColorSurf cs;
    cs.fmt = F::kB8G8R8A8Unorm, cs.width = kW, cs.height = kH, cs.use = abi::kTexUseTarget;
    check(r.fb.color_layout(&r.fb, cs), "colour layout");
    cs.vram_off = kColor;
    P::State st;
    st.color[0].mem = {kColor, cs.bytes}, st.color[0].fmt = cs.fmt, st.color[0].width = kW, st.color[0].height = kH;
    st.color[0].tiling = cs.tiling, st.color[0].pitch = cs.pitch, st.ncolor = 1;
    st.vp = {0, 0, static_cast<float>(kW), static_cast<float>(kH), 0.0f, 1.0f};
    std::vector<uint8_t> ref(kDisplayBytes, 0);
    const bool none = rnd(4) == 0; // no input at all: every vertex at the same place
    // smooth or stippled lines (stippled GL_LINES): segments as instances, a draw of them per instance
    const uint32_t lk = g_lines || rnd(4) == 0 ? 1 + rnd(3) : 0;
    // HALTI2: some instances take their colour from a buffer 4 KiB or more apart, drawn one by one
    const bool far = !none && chip.halti >= 2 && rnd(3) == 0;
    S::Module vs, fs;
    vs.stage = S::Stage::kVertex, fs.stage = S::Stage::kFragment;
    const uint32_t pos = vs.output(S::Sem::kPosition), col = vs.output(S::Sem::kGeneric, 0);
    S::ConstBuf cb;
    cb.binding = 0, cb.vec4s = 3;
    vs.cbufs.push(cb);
    if (none) {
        vs.emit(S::Op::kMov, S::odst(pos), S::csrc(0, 1));
        vs.emit(S::Op::kMov, S::odst(col), S::csrc(0, 0));
    } else {
        const uint32_t vid = vs.input(S::Sem::kVertexId), t = vs.temp(2);
        const uint32_t k3 = vs.imm_u(3, 3, 7, 7), sh = vs.imm_u(0, 2, 0, 3);
        const uint8_t xxxx = S::swz(0, 0, 0, 0);
        vs.emit(S::Op::kUShr, S::rdst(t), S::isrc(vid, xxxx), S::msrc(sh));
        vs.emit(S::Op::kAnd, S::rdst(t), S::rsrc(t), S::msrc(k3));
        vs.emit(S::Op::kI2F, S::rdst(t + 1), S::rsrc(t));
        // instances move the grid by whole pixels
        const uint32_t iid = vs.input(S::Sem::kInstanceId), u = vs.temp(2);
        vs.emit(S::Op::kMad, S::rdst(u), S::rsrc(t + 1, S::swz(0, 1, 0, 1)), S::csrc(0, 0), S::csrc(0, 1));
        vs.emit(S::Op::kI2F, S::rdst(u + 1), S::isrc(iid, xxxx));
        vs.emit(S::Op::kMad, S::odst(pos), S::rsrc(u + 1), S::csrc(0, 2), S::rsrc(u));
        // the colour shows the low bits of the instance id
        const uint32_t w = vs.temp(1);
        vs.emit(S::Op::kAnd, S::rdst(w), S::isrc(iid, xxxx), S::msrc(vs.imm_u(7, 7, 7, 7)));
        vs.emit(S::Op::kI2F, S::rdst(w), S::rsrc(w));
        vs.emit(S::Op::kMul, S::rdst(u), S::rsrc(t + 1, S::swz(2, 3, 2, 3)), S::msrc(vs.imm_f(1.0f / 7, 1.0f / 7, 0.5f, 1.0f)));
        if (far) vs.emit(S::Op::kMov, S::odst(col), S::isrc(vs.input(S::Sem::kGeneric, 0)));
        else vs.emit(S::Op::kMad, S::odst(col), S::rsrc(w, xxxx), S::msrc(vs.imm_f(0.0f, 0.125f, 0.0f, 0.0f)), S::rsrc(u));
    }
    const uint32_t c = fs.input(S::Sem::kGeneric, 0), o = fs.output(S::Sem::kColor, 0);
    fs.emit(S::Op::kMov, S::odst(o), S::isrc(c));
    r.fb.pipe_reason = nullptr;
    P::Shader* dvs = r.fb.pipe_shader_create(&r.fb, vs);
    ++stats.scenes;
    if (!none && chip.halti < 2) {
        check(!dvs && r.fb.pipe_reason, "vertex id before HALTI2 declined");
        ++stats.declined;
        return r.errors(chip.name);
    }
    P::Shader* dfs = r.fb.pipe_shader_create(&r.fb, fs);
    check(dvs && dfs, "vertex id shaders created");
    st.vs = dvs, st.fs = dfs, st.vs_ir = &vs, st.fs_ir = &fs;
    // Grid steps and origin in whole pixels: positions stay on the 1/16 grid
    const float a = static_cast<float>(8 + rnd(24)), b = static_cast<float>(rnd(16));
    const float ay = static_cast<float>(4 + rnd(12)), by = static_cast<float>(rnd(8));
    // some more instances than a command batch holds, which stay in place (their offsets would leave the 1/16 grid)
    const bool inst = far || rnd(2), many = inst && !far && !lk && rnd(16) == 0;
    const uint32_t ninst = many ? 3000 + rnd(1000) : inst ? rnd(4) : 1, binst = inst ? rnd(4) : 0;
    float ix = many ? 0.0f : static_cast<float>(rnd(9)) - 4.0f, iy = many ? 0.0f : static_cast<float>(rnd(9)) - 4.0f;
    // every instance stays on the target: the model clips to the view volume, the reference to its guard band
    if (const float m = static_cast<float>(binst + ninst) - 1.0f; m > 0.0f) {
        ix = std::min(std::max(ix, -std::floor(b / m)), std::floor((kW - b - 3 * a) / m));
        iy = std::min(std::max(iy, -std::floor(by / m)), std::floor((kH - by - 3 * ay) / m));
    }
    const float k[12] = {a * 2 / kW, ay * 2 / kH, 0.0f, 0.0f, b * 2 / kW - 1, by * 2 / kH - 1, 0.25f, 1.0f,
                         ix * 2 / kW, iy * 2 / kH, 0.0f, 0.0f};
    st.cb[0][0].cpu = reinterpret_cast<const uint8_t*>(k), st.cb[0][0].bytes = sizeof(k);
    P::Draw dr;
    dr.prim = static_cast<abi::PipePrim>(static_cast<uint32_t>(abi::PipePrim::kTriangles) + rnd(3));
    dr.first = rnd(12), dr.count = 3 + rnd(24);
    if (lk) {
        dr.prim = (lk & 2) ? abi::PipePrim::kLines : static_cast<abi::PipePrim>(static_cast<uint32_t>(abi::PipePrim::kLines) + rnd(3));
        st.rs.flags |= (lk & 1 ? abi::kPipeRsLineSmooth : 0u) | (lk & 2 ? abi::kPipeRsLineStipple : 0u);
        st.rs.line_width = lk & 1 ? static_cast<float>(8 + rnd(24)) / 8.0f : 1.0f, st.rs.line_pattern = static_cast<uint16_t>(rng());
        st.rs.line_factor = static_cast<uint16_t>(1 + rnd(3));
    }
    // expanded lines read the indices in the VS (HALTI2), the vertex id the index plus the base vertex
    if ((!lk || chip.halti >= 2) && rnd(2)) {
        std::vector<uint16_t> idx(dr.count);
        for (uint16_t& i : idx) i = static_cast<uint16_t>(rnd(40));
        std::memcpy(r.display.data() + kIb, idx.data(), idx.size() * 2);
        std::memcpy(ref.data() + kIb, idx.data(), idx.size() * 2);
        st.ib.index_bytes = 2, st.ib.mem = {kIb, idx.size() * 2};
        dr.indexed = true, dr.first = 0, dr.base_vertex = static_cast<int32_t>(rnd(20)), dr.max_index = 39;
    }
    dr.instances = ninst, dr.base_instance = binst;
    if (far) {
        const uint32_t stride = 0x1000 + 4 * rnd(64), div = 1 + rnd(3);
        for (uint32_t e = 0; e < binst + ninst; ++e) {
            float c4[4];
            for (float& x : c4) x = static_cast<float>(rnd(256)) / 255.0f;
            std::memcpy(r.display.data() + kVb2 + e * stride, c4, 16), std::memcpy(ref.data() + kVb2 + e * stride, c4, 16);
        }
        st.vb[0].mem = {kVb2, kIb - kVb2}, st.vb[0].stride = stride, st.vb[0].divisor = div;
        st.attrib[0] = {0, 0, F::kR32G32B32A32Float, 0}, st.nattrib = 1;
        stats.vid_far += ninst > 1;
    }
    stats.inst_id += !none && dr.instances > 1;
    stats.vid_idx_lines += lk && dr.indexed;
    stats.vid_lines += lk && !none && chip.halti >= 2, stats.inst_lines += lk && dr.instances > 1 && (none || chip.halti >= 2);
    P::State rs = st;
    rs.vs = rs.fs = nullptr;
    rs.color[0] = {};
    rs.color[0].mem = {kRefColor, uint64_t{kW} * kH * 4}, rs.color[0].fmt = cs.fmt;
    rs.color[0].width = kW, rs.color[0].height = kH, rs.color[0].pitch = kW * 4;
    P::Clear cl;
    cl.mask = abi::kPipeClearColor | abi::kPipeClearNoMasks;
    check(r.fb.pipe_clear(&r.fb, st, cl), "driver clear");
    check(gpu::sw::sw_pipe_clear(ref.data(), ref.size(), rs, cl), "reference clear");
    r.fb.pipe_reason = nullptr;
    {
        check(r.fb.pipe_draw_supported(&r.fb, st, dr), "draw without vertex buffers supported");
        if (r.fb.pipe_reason) std::printf("  %s: %s\n", chip.name, r.fb.pipe_reason);
        const uint64_t before = r.g.draws, before_inst = r.g.instances, before_cmd = r.g.instanced;
        check(r.fb.pipe_draw(&r.fb, st, dr), "draw without vertex buffers");
        check(gpu::sw::sw_pipe_draw(ref.data(), ref.size(), rs, dr), "reference draw without vertex buffers");
        r.fb.hw_wait_idle(&r.fb);
        // expanded lines: a draw of segment instances per instance (and per closing segment), before HALTI2 a draw per
        // segment
        const uint32_t one = dr.instances ? 1 : 0;
        const uint32_t segs = dr.prim == abi::PipePrim::kLines ? dr.count / 2 : dr.count - 1;
        const uint32_t per = (chip.halti >= 2 ? (segs ? 1 : 0) : segs) + (dr.prim == abi::PipePrim::kLineLoop ? 1 : 0);
        if (lk) check(r.g.draws == before + dr.instances * per, "a draw of the segments per instance", static_cast<uint32_t>(r.g.draws - before));
        else check(r.g.instances == before_inst + dr.instances, "the model drew each instance");
        // HALTI2 draws the instances with one DRAW_INSTANCED, earlier cores with a draw each
        if (lk) {
        } else if (chip.halti >= 2 && !far) check(r.g.draws == before + one && r.g.instanced == before_cmd + one, "one instanced draw");
        else if (far) check(r.g.draws == before + dr.instances && r.g.instanced == before_cmd + dr.instances, "DRAW_INSTANCED per instance");
        else check(r.g.draws == before + dr.instances, "a draw per instance");
        ++stats.vid_drawn;
    }
    std::vector<uint8_t> got(size_t{kW} * kH * 4);
    check(r.fb.color_read(&r.fb, cs, {0, 0, kW, kH}, got.data(), kW * 4), "colour read");
    uint32_t bad = 0, first = ~0u;
    // the quads' coverage rounds alpha within 3
    const int ctol = lk & 1 ? 3 : 2;
    for (uint32_t i = 0; i < kW * kH * 4; ++i) {
        const int dlt = int{got[i]} - int{ref[kRefColor + i]};
        if ((dlt < -ctol || dlt > ctol) && !bad++) first = i / 4;
        stats.vid_pixels += i % 4 == 3 && ref[kRefColor + i] != 0;
    }
    stats.pixels += kW * kH, stats.edge += bad;
    // Exact coverage on the grid; overlapping triangles of the same plane meet only in colour at shared edges
    check(bad <= kW * kH / 256, "vertex id scene matches the reference", bad, first);
    r.fb.pipe_shader_destroy(&r.fb, dvs), r.fb.pipe_shader_destroy(&r.fb, dfs);
    r.errors(chip.name);
}

// Relative addressing in a vertex shader: an index per vertex from a float attribute (floor, then F2I as ARB's ARL),
// a relative write into a temp array, relative reads of it and of a constant buffer in one instruction; indices
// run past both ends, where reads give 0 and writes are dropped
void rel_scene(const Chip& chip, std::mt19937& rng, Stats& stats) {
    Rig r(chip);
    check(attach_draw(r.fb, r.d), "attach draw");
    auto rnd = [&](uint32_t n) { return static_cast<uint32_t>(rng() % n); };
    fb::ColorSurf cs;
    cs.fmt = F::kB8G8R8A8Unorm, cs.width = kW, cs.height = kH, cs.use = abi::kTexUseTarget;
    check(r.fb.color_layout(&r.fb, cs), "colour layout");
    cs.vram_off = kColor;
    P::State st;
    st.color[0].mem = {kColor, cs.bytes}, st.color[0].fmt = cs.fmt, st.color[0].width = kW, st.color[0].height = kH;
    st.color[0].tiling = cs.tiling, st.color[0].pitch = cs.pitch, st.ncolor = 1;
    st.vp = {0, 0, static_cast<float>(kW), static_cast<float>(kH), 0.0f, 1.0f};
    std::vector<uint8_t> ref(kDisplayBytes, 0);
    constexpr uint32_t kCb = 8, kArr = 3;
    S::Module vs, fs;
    vs.stage = S::Stage::kVertex, fs.stage = S::Stage::kFragment;
    const uint32_t in = vs.input(S::Sem::kGeneric, 0);
    const uint32_t pos = vs.output(S::Sem::kPosition), col = vs.output(S::Sem::kGeneric, 0);
    S::ConstBuf cb;
    cb.binding = 0, cb.vec4s = kCb;
    vs.cbufs.push(cb);
    const uint32_t t = vs.temp(1), idx = vs.temp(1), arr = vs.temp(kArr);
    vs.array(arr, kArr);
    vs.emit(S::Op::kMov, S::odst(pos), S::msrc(vs.imm_f(0, 0, 0, 1)));
    vs.emit(S::Op::kMov, S::odst(pos, 0x3), S::isrc(in));
    vs.emit(S::Op::kFloor, S::rdst(t, 0x1), S::isrc(in, S::swz(2, 2, 2, 2)));
    vs.emit(S::Op::kF2I, S::rdst(idx, 0x1), S::rsrc(t, S::swz(0, 0, 0, 0)));
    for (uint32_t k = 0; k < kArr; ++k) vs.emit(S::Op::kMov, S::rdst(arr + k), S::csrc(0, 5 + k));
    auto rel = [&](S::Src x) { return x.rel = idx, x.rel_comp = 0, x; };
    S::Dst w = S::rdst(arr);
    w.rel = idx, w.rel_comp = 0;
    vs.emit(S::Op::kMov, w, S::csrc(0, 0));
    vs.emit(S::Op::kMul, S::rdst(t), rel(S::rsrc(arr)), S::msrc(vs.imm_f(0.5f, 0.5f, 0.5f, 0.5f)));
    vs.emit(S::Op::kMad, S::odst(col), rel(S::csrc(0, 1)), S::msrc(vs.imm_f(0.5f, 0.5f, 0.5f, 0.5f)), S::rsrc(t));
    const uint32_t c = fs.input(S::Sem::kGeneric, 0), o = fs.output(S::Sem::kColor, 0);
    fs.emit(S::Op::kMov, S::odst(o), S::isrc(c));
    r.fb.pipe_reason = nullptr;
    P::Shader* dvs = r.fb.pipe_shader_create(&r.fb, vs);
    P::Shader* dfs = r.fb.pipe_shader_create(&r.fb, fs);
    ++stats.scenes;
    check(dvs && dfs, "relative addressing shaders created");
    if (!dvs || !dfs) {
        if (r.fb.pipe_reason) std::printf("  %s: %s\n", chip.name, r.fb.pipe_reason);
        return r.errors(chip.name);
    }
    st.vs = dvs, st.fs = dfs, st.vs_ir = &vs, st.fs_ir = &fs;
    float k[kCb * 4];
    for (float& x : k) x = static_cast<float>(rnd(256)) / 255.0f;
    st.cb[0][0].cpu = reinterpret_cast<const uint8_t*>(k), st.cb[0][0].bytes = sizeof(k);
    // vertices on whole pixels, the index of each from -3 to 9 with fractions
    const uint32_t nv = 3 * (1 + rnd(6));
    for (uint32_t v = 0; v < nv; ++v) {
        const float p[4] = {static_cast<float>(rnd(kW + 1)) * 2 / kW - 1, static_cast<float>(rnd(kH + 1)) * 2 / kH - 1,
                            static_cast<float>(rnd(13 * 4)) / 4.0f - 3.0f, 1.0f};
        std::memcpy(r.display.data() + kVb2 + v * 16, p, 16), std::memcpy(ref.data() + kVb2 + v * 16, p, 16);
    }
    st.vb[0].mem = {kVb2, uint64_t{nv} * 16}, st.vb[0].stride = 16;
    st.attrib[0] = {0, 0, F::kR32G32B32A32Float, 0}, st.nattrib = 1;
    P::Draw dr;
    dr.prim = abi::PipePrim::kTriangles, dr.first = 0, dr.count = nv;
    P::State rs = st;
    rs.vs = rs.fs = nullptr;
    rs.color[0] = {};
    rs.color[0].mem = {kRefColor, uint64_t{kW} * kH * 4}, rs.color[0].fmt = cs.fmt;
    rs.color[0].width = kW, rs.color[0].height = kH, rs.color[0].pitch = kW * 4;
    P::Clear cl;
    cl.mask = abi::kPipeClearColor | abi::kPipeClearNoMasks;
    check(r.fb.pipe_clear(&r.fb, st, cl), "driver clear");
    check(gpu::sw::sw_pipe_clear(ref.data(), ref.size(), rs, cl), "reference clear");
    check(r.fb.pipe_draw(&r.fb, st, dr), "relative addressing draw");
    check(gpu::sw::sw_pipe_draw(ref.data(), ref.size(), rs, dr), "reference relative addressing draw");
    r.fb.hw_wait_idle(&r.fb);
    std::vector<uint8_t> got(size_t{kW} * kH * 4);
    check(r.fb.color_read(&r.fb, cs, {0, 0, kW, kH}, got.data(), kW * 4), "colour read");
    uint32_t bad = 0, first = ~0u;
    for (uint32_t i = 0; i < kW * kH * 4; ++i) {
        const int dlt = int{got[i]} - int{ref[kRefColor + i]};
        if ((dlt < -2 || dlt > 2) && !bad++) first = i / 4;
        stats.rel_pixels += i % 4 == 3 && ref[kRefColor + i] != 0;
    }
    stats.pixels += kW * kH, stats.edge += bad, ++stats.rel_drawn;
    check(bad <= kW * kH / 256, "relative addressing scene matches the reference", bad, first);
    r.fb.pipe_shader_destroy(&r.fb, dvs), r.fb.pipe_shader_destroy(&r.fb, dfs);
    r.errors(chip.name);
}

// Clip distances: the VS writes eight of them as dot products of the position with planes, a draw enables some;
// no core clips by them, the FS kills where one interpolates below 0 against the reference's geometric clipping.
// Some FS read distances themselves.
void clip_scene(const Chip& chip, std::mt19937& rng, Stats& stats) {
    Rig r(chip);
    check(attach_draw(r.fb, r.d), "attach draw");
    auto rnd = [&](uint32_t n) { return static_cast<uint32_t>(rng() % n); };
    abi::PipeCaps caps{};
    r.fb.pipe_caps(&r.fb, caps);
    check(caps.max_clip_distances == 8, "eight clip distances", caps.max_clip_distances);
    fb::ColorSurf cs;
    cs.fmt = F::kB8G8R8A8Unorm, cs.width = kW, cs.height = kH, cs.use = abi::kTexUseTarget;
    check(r.fb.color_layout(&r.fb, cs), "colour layout");
    cs.vram_off = kColor;
    P::State st;
    st.color[0].mem = {kColor, cs.bytes}, st.color[0].fmt = cs.fmt, st.color[0].width = kW, st.color[0].height = kH;
    st.color[0].tiling = cs.tiling, st.color[0].pitch = cs.pitch, st.ncolor = 1;
    st.vp = {0, 0, static_cast<float>(kW), static_cast<float>(kH), 0.0f, 1.0f};
    std::vector<uint8_t> ref(kDisplayBytes, 0);
    S::Module vs, fs;
    vs.stage = S::Stage::kVertex, fs.stage = S::Stage::kFragment;
    const uint32_t in = vs.input(S::Sem::kGeneric, 0);
    const uint32_t pos = vs.output(S::Sem::kPosition), col = vs.output(S::Sem::kGeneric, 0);
    const uint32_t cd[2] = {vs.output(S::Sem::kClipDist, 0), vs.output(S::Sem::kClipDist, 1)};
    S::ConstBuf cb;
    cb.binding = 0, cb.vec4s = 8;
    vs.cbufs.push(cb);
    vs.emit(S::Op::kMov, S::odst(pos), S::isrc(in));
    for (uint8_t k = 0; k < 8; ++k) vs.emit(S::Op::kDp4, S::odst(cd[k / 4], static_cast<uint8_t>(1u << k % 4)), S::isrc(in), S::csrc(0, k));
    const uint32_t half = vs.imm_f(0.5f, 0.5f, 0.5f, 0.5f);
    vs.emit(S::Op::kMad, S::odst(col), S::isrc(in), S::msrc(half), S::msrc(half));
    const bool reads = rnd(3) == 0;
    const uint32_t c = fs.input(S::Sem::kGeneric, 0), o = fs.output(S::Sem::kColor, 0);
    if (reads) {
        const uint32_t d = fs.input(S::Sem::kClipDist, static_cast<uint8_t>(rnd(2)));
        const uint32_t q = fs.imm_f(0.125f, 0.125f, 0.125f, 0.125f);
        fs.emit(S::Op::kMad, S::odst(o), S::isrc(d), S::msrc(q), S::isrc(c));
    } else {
        fs.emit(S::Op::kMov, S::odst(o), S::isrc(c));
    }
    r.fb.pipe_reason = nullptr;
    P::Shader* dvs = r.fb.pipe_shader_create(&r.fb, vs);
    P::Shader* dfs = r.fb.pipe_shader_create(&r.fb, fs);
    ++stats.scenes;
    check(dvs && dfs, "clip distance shaders created");
    if (!dvs || !dfs) {
        if (r.fb.pipe_reason) std::printf("  %s: %s\n", chip.name, r.fb.pipe_reason);
        return r.errors(chip.name);
    }
    st.vs = dvs, st.fs = dfs, st.vs_ir = &vs, st.fs_ir = &fs;
    st.rs.clip_mask = 1 + rnd(255);
    // planes through the target in random directions, off the pixel centres: there the reference's clipped edges fall
    // to the top-left rule, the kill keeps d = 0
    float k[8 * 4];
    for (uint32_t i = 0; i < 8; ++i) {
        const float a = static_cast<float>(rnd(17)) / 8.0f - 1.0f, b = static_cast<float>(rnd(17)) / 8.0f - 1.0f;
        k[i * 4] = a, k[i * 4 + 1] = b, k[i * 4 + 2] = 0.0f, k[i * 4 + 3] = static_cast<float>(rnd(9)) / 8.0f - 0.25f + 0.001f;
    }
    st.cb[0][0].cpu = reinterpret_cast<const uint8_t*>(k), st.cb[0][0].bytes = sizeof(k);
    // vertices 5/16 pixel off the pixel grid (on the model's 1/16 one): edges between them rarely meet pixel centres,
    // where the reference's clipped vertices, rounded, would turn the top-left rule's ties
    const uint32_t nv = 3 * (1 + rnd(4));
    for (uint32_t v = 0; v < nv; ++v) {
        const float p[4] = {(static_cast<float>(rnd(kW)) + 0.3125f) * 2 / kW - 1, (static_cast<float>(rnd(kH)) + 0.3125f) * 2 / kH - 1,
                            static_cast<float>(rnd(9)) / 10.0f - 0.4f, 1.0f};
        std::memcpy(r.display.data() + kVb2 + v * 16, p, 16), std::memcpy(ref.data() + kVb2 + v * 16, p, 16);
    }
    st.vb[0].mem = {kVb2, uint64_t{nv} * 16}, st.vb[0].stride = 16;
    st.attrib[0] = {0, 0, F::kR32G32B32A32Float, 0}, st.nattrib = 1;
    P::Draw dr;
    dr.prim = rnd(4) ? abi::PipePrim::kTriangles : abi::PipePrim::kPoints, dr.first = 0, dr.count = nv;
    st.rs.point_size = static_cast<float>(1 + rnd(6));
    P::State rs = st;
    rs.vs = rs.fs = nullptr;
    rs.color[0] = {};
    rs.color[0].mem = {kRefColor, uint64_t{kW} * kH * 4}, rs.color[0].fmt = cs.fmt;
    rs.color[0].width = kW, rs.color[0].height = kH, rs.color[0].pitch = kW * 4;
    P::Clear cl;
    cl.mask = abi::kPipeClearColor | abi::kPipeClearNoMasks;
    check(r.fb.pipe_clear(&r.fb, st, cl), "driver clear");
    check(gpu::sw::sw_pipe_clear(ref.data(), ref.size(), rs, cl), "reference clear");
    r.fb.pipe_reason = nullptr;
    const bool drawn = r.fb.pipe_draw(&r.fb, st, dr);
    check(drawn, "clip distance draw");
    if (!drawn && r.fb.pipe_reason) std::printf("  %s: %s\n", chip.name, r.fb.pipe_reason);
    check(gpu::sw::sw_pipe_draw(ref.data(), ref.size(), rs, dr), "reference clip distance draw");
    r.fb.hw_wait_idle(&r.fb);
    std::vector<uint8_t> got(size_t{kW} * kH * 4);
    check(r.fb.color_read(&r.fb, cs, {0, 0, kW, kH}, got.data(), kW * 4), "colour read");
    uint32_t bad = 0, first = ~0u;
    for (uint32_t i = 0; i < kW * kH * 4; ++i) {
        const int dlt = int{got[i]} - int{ref[kRefColor + i]};
        if ((dlt < -2 || dlt > 2) && !bad++) first = i / 4;
        stats.clip_pixels += i % 4 == 3 && ref[kRefColor + i] != 0;
    }
    stats.pixels += kW * kH, stats.edge += bad, ++stats.clip_drawn;
    check(bad <= kW * kH / 256, "clip distance scene matches the reference", bad, first);
    if (bad > kW * kH / 256)
        std::printf("  %s: prim %u, %u vertices, mask 0x%x, FS reads %u, first at (%u, %u) 0x%08x want 0x%08x\n", chip.name,
                    static_cast<uint32_t>(dr.prim), nv, st.rs.clip_mask, reads, first % kW, first / kW,
                    got[first * 4] | got[first * 4 + 1] << 8 | got[first * 4 + 2] << 16 | uint32_t{got[first * 4 + 3]} << 24,
                    ref[kRefColor + first * 4] | ref[kRefColor + first * 4 + 1] << 8 | ref[kRefColor + first * 4 + 2] << 16 |
                        uint32_t{ref[kRefColor + first * 4 + 3]} << 24);
    r.fb.pipe_shader_destroy(&r.fb, dvs), r.fb.pipe_shader_destroy(&r.fb, dfs);
    r.errors(chip.name);
}

// Multisampled targets on MSAA cores: a 2x or 4x colour texture, some with a multisampled depth texture, cleared,
// triangles drawn, resolved by pipe_blit_region into a colour BO. 4x samples lie at the reference's standard
// locations; 2x ones at (2, 2) and (10, 10) / 16 against the standard (12, 12) and (4, 4): edge pixels differ there
// (up to 177 of 8192 in 300 scenes)
void msaa_scene(const Chip& chip, std::mt19937& rng, Stats& stats) {
    Rig r(chip);
    check(attach_draw(r.fb, r.d), "attach draw");
    auto rnd = [&](uint32_t n) { return static_cast<uint32_t>(rng() % n); };
    auto unit = [&]() { return static_cast<float>(rng() % 1024) / 1023.0f; };
    abi::PipeCaps caps{};
    r.fb.pipe_caps(&r.fb, caps);
    check(caps.sample_counts == (!chip.msaa ? 1u : chip.small_msaa ? 5u : 7u), "sample counts of the core", caps.sample_counts);
    check(chip.msaa == ((r.fb.pipe_fmt_caps(&r.fb, F::kB8G8R8A8Unorm) & abi::kFmtCapMultisample) != 0), "multisample format caps");
    if (!chip.msaa) return r.errors(chip.name);
    ++stats.scenes;
    const uint32_t n = rnd(2) ? 4 : 2;
    const F cfmt = rnd(3) ? F::kB8G8R8A8Unorm : F::kB5G6R5Unorm, zfmt = rnd(2) ? F::kNone : rnd(2) ? F::kZ16Unorm : F::kZ24UnormS8Uint;
    const uint32_t ccpp = cpp_of(cfmt);
    // Targets up to the viewport's size, so that the draw reaches past the smaller ones
    const uint32_t tw = rnd(2) ? kW : kW - 4 * (1 + rnd(8)), th = rnd(2) ? kH : kH - 2 * (1 + rnd(8));
    std::vector<uint8_t> ref(kDisplayBytes, 0);
    constexpr uint64_t kRefMs = 0x20000, kRefOut = 0x40000, kRefMsZ = 0x60000;
    P::Texture ctex;
    auto ms_target = [&](F fmt, P::Surface& s, P::Surface& rsurf, uint64_t at) {
        P::Texture t;
        t.fmt = fmt, t.target = abi::PipeTexTarget::k2D, t.width = tw, t.height = th, t.samples = n, t.driver_layout = true;
        t.use = abi::kTexUseTarget | abi::kTexUseSampled;
        const uint64_t bytes = r.fb.pipe_tex_size(&r.fb, t);
        check(bytes != 0, "multisampled texture in the driver's layout", n);
        uint8_t* cpu = nullptr;
        t.mem = {r.take(bytes, cpu), bytes};
        s = {};
        s.mem = t.mem, s.fmt = fmt, s.width = tw, s.height = th, s.tex_width = tw, s.tex_height = th, s.samples = n;
        s.use = t.use;
        rsurf = {};
        rsurf.mem = {at, uint64_t{tw} * th * cpp_of(fmt) * n}, rsurf.fmt = fmt, rsurf.width = tw, rsurf.height = th;
        rsurf.pitch = tw * cpp_of(fmt), rsurf.samples = n, rsurf.sample_stride = uint64_t{tw} * th * cpp_of(fmt);
        return t;
    };
    P::State st, rs;
    ctex = ms_target(cfmt, st.color[0], rs.color[0], kRefMs);
    st.ncolor = rs.ncolor = 1;
    // No CPU access to the samples
    std::vector<uint8_t> rows(size_t{tw} * 4);
    check(!r.fb.pipe_tex_write(&r.fb, ctex, 0, 0, 0, 0, tw, 1, rows.data()), "multisampled texture not written by the CPU");
    if (zfmt != F::kNone) {
        ms_target(zfmt, st.zs, rs.zs, kRefMsZ);
        st.ds.depth_test = st.ds.depth_write = true, st.ds.depth_func = rnd(2) ? abi::PipeCompare::kLess : abi::PipeCompare::kGreaterEqual;
    }
    st.vp = {0, 0, static_cast<float>(kW), static_cast<float>(kH), 0.0f, 1.0f};
    if (rnd(4) == 0) {
        st.scissor_en = true;
        st.scissor.x = rnd(kW / 2), st.scissor.y = rnd(kH / 2), st.scissor.w = 1 + rnd(kW), st.scissor.h = 1 + rnd(kH);
    }
    if (rnd(4) == 0) st.ms.mask = rnd(1u << n);
    // Some without multisample rasterization: every sample covered as the pixel centre, lines and points too
    const bool ms_raster = rnd(4) != 0;
    if (ms_raster) st.rs.flags |= abi::kPipeRsMultisample;
    if (rnd(3) == 0) {
        P::Blend& b = st.blend[0];
        b.enable = true, b.src_rgb = b.src_a = abi::PipeBlendFactor::kSrcAlpha, b.dst_rgb = b.dst_a = abi::PipeBlendFactor::kOneMinusSrcAlpha;
    }
    Shaders sh;
    S::Module &vs = sh.vs, &fs = sh.fs;
    vs.stage = S::Stage::kVertex, fs.stage = S::Stage::kFragment;
    const uint32_t a0 = vs.input(S::Sem::kGeneric, 0), a1 = vs.input(S::Sem::kGeneric, 1);
    vs.emit(S::Op::kMov, S::odst(vs.output(S::Sem::kPosition)), S::isrc(a0));
    vs.emit(S::Op::kMov, S::odst(vs.output(S::Sem::kGeneric, 0)), S::isrc(a1));
    fs.emit(S::Op::kMov, S::odst(fs.output(S::Sem::kColor, 0)), S::isrc(fs.input(S::Sem::kGeneric, 0)));
    sh.dvs = r.fb.pipe_shader_create(&r.fb, vs), sh.dfs = r.fb.pipe_shader_create(&r.fb, fs);
    check(sh.dvs && sh.dfs, "shaders compile");
    st.vs = sh.dvs, st.fs = sh.dfs, st.vs_ir = &vs, st.fs_ir = &fs;
    // The colour a linear function of the position, under half a step per pixel: the samples, which the reference
    // shades at their positions, and the pixel centre, where the PS runs once, differ by less than a step
    const uint32_t nv = 3 * (1 + rnd(4));
    std::vector<Vtx> v(nv);
    float c0[4], cx[4], cy[4];
    for (uint32_t k = 0; k < 4; ++k) c0[k] = unit() * 0.5f + 0.25f, cx[k] = (unit() - 0.5f) * 0.4f, cy[k] = (unit() - 0.5f) * 0.4f;
    for (Vtx& x : v) {
        const float wx = static_cast<float>(rnd(kW * 16 + 1)) / 16.0f, wy = static_cast<float>(rnd(kH * 16 + 1)) / 16.0f;
        x.pos[0] = wx / kW * 2.0f - 1.0f, x.pos[1] = wy / kH * 2.0f - 1.0f, x.pos[2] = unit() * 1.8f - 0.9f, x.pos[3] = 1.0f;
        for (uint32_t k = 0; k < 4; ++k) x.col[k] = c0[k] + cx[k] * wx / kW + cy[k] * wy / kH;
    }
    std::memcpy(r.display.data() + kVb, v.data(), v.size() * sizeof(Vtx));
    std::memcpy(ref.data() + kVb, v.data(), v.size() * sizeof(Vtx));
    st.vb[0].mem = {kVb, v.size() * sizeof(Vtx)}, st.vb[0].stride = sizeof(Vtx);
    st.attrib[0] = {0, 0, F::kR32G32B32A32Float, 0}, st.attrib[1] = {1, 0, F::kR32G32B32A32Float, 16}, st.nattrib = 2;
    const P::State base = rs;
    rs = st;
    rs.vs = rs.fs = nullptr, rs.color[0] = base.color[0], rs.zs = base.zs, rs.rs.subpixel_bits = 4;
    P::Draw dr;
    dr.prim = abi::PipePrim::kTriangles, dr.count = nv;
    auto declined = [&](const P::State& s, const P::Draw& d, const char* why) {
        r.fb.pipe_reason = nullptr;
        return !r.fb.pipe_draw_supported(&r.fb, s, d) && r.fb.pipe_reason && std::strstr(r.fb.pipe_reason, why);
    };
    // 2x on SMALL_MSAA, sampled multisampled textures and targets of other sample counts are declined
    if (n == 2 && chip.small_msaa) {
        check(declined(st, dr, "SMALL_MSAA"), "2x on SMALL_MSAA declined");
        ++stats.declined;
        r.fb.pipe_shader_destroy(&r.fb, sh.dvs), r.fb.pipe_shader_destroy(&r.fb, sh.dfs);
        return r.errors(chip.name);
    }
    {
        S::Module fs2;
        fs2.stage = S::Stage::kFragment;
        const uint32_t in = fs2.input(S::Sem::kGeneric, 0);
        fs2.sampler(0, S::TexTarget::k2D, S::TexRet::kFloat);
        S::Inst& i = fs2.emit(S::Op::kTex, S::odst(fs2.output(S::Sem::kColor, 0)), S::isrc(in), S::isrc(in, S::swz(0, 0, 0, 0)));
        i.unit = 0, i.target = S::TexTarget::k2D;
        P::Shader* dfs2 = r.fb.pipe_shader_create(&r.fb, fs2);
        check(dfs2 != nullptr, "texturing shader compiles");
        P::State s2 = st;
        s2.fs = dfs2, s2.fs_ir = &fs2, s2.tex[P::kStageFs][0] = {ctex, P::Sampler{}};
        if (dfs2) check(declined(s2, dr, "multisampled texture"), "sampled multisampled texture declined");
        if (dfs2) r.fb.pipe_shader_destroy(&r.fb, dfs2);
    }
    if (chip.halti >= 0) {
        fb::ColorSurf one;
        one.fmt = cfmt, one.width = tw, one.height = th, one.use = abi::kTexUseTarget;
        check(r.fb.color_layout(&r.fb, one), "colour layout");
        uint8_t* cpu = nullptr;
        one.vram_off = r.take(one.bytes, cpu);
        P::State s2 = st;
        P::Surface& o = s2.color[1];
        o.mem = {one.vram_off, one.bytes}, o.fmt = cfmt, o.width = tw, o.height = th, o.tiling = one.tiling, o.pitch = one.pitch;
        s2.ncolor = 2, s2.blend[1] = st.blend[0];
        check(declined(s2, dr, "other sample counts"), "targets of other sample counts declined");
    }
    P::Clear cl;
    cl.mask = abi::kPipeClearColor | abi::kPipeClearDepth | abi::kPipeClearNoMasks;
    for (float& x : cl.color) x = static_cast<float>(rnd(256)) / 255.0f;
    cl.depth = unit();
    P::State cst = st, crs = rs;
    cst.scissor_en = crs.scissor_en = false;
    check(r.fb.pipe_clear(&r.fb, cst, cl), "driver clear of multisampled targets");
    check(gpu::sw::sw_pipe_clear(ref.data(), ref.size(), crs, cl), "reference clear");
    // Lines and points are declined with multisample rasterization, else drawn as on one sample
    P::Draw dl = dr;
    dl.prim = rnd(2) ? abi::PipePrim::kLines : abi::PipePrim::kPoints, dl.count = 2;
    r.fb.pipe_reason = nullptr;
    check(r.fb.pipe_draw_supported(&r.fb, st, dl) != ms_raster, "multisampled lines and points declined", ms_raster);
    if (!ms_raster && rnd(2)) dr.prim = rnd(2) ? abi::PipePrim::kLines : abi::PipePrim::kPoints, dr.count = nv - nv % 2;
    if (dr.prim == abi::PipePrim::kPoints) st.rs.flags |= abi::kPipeRsPointSprite, rs.rs.flags |= abi::kPipeRsPointSprite;
    r.fb.pipe_reason = nullptr;
    check(r.fb.pipe_draw(&r.fb, st, dr), "multisampled draw", r.fb.pipe_reason ? 1u : 0u);
    if (r.fb.pipe_reason) std::printf("  %s: %s\n", chip.name, r.fb.pipe_reason);
    check(gpu::sw::sw_pipe_draw(ref.data(), ref.size(), rs, dr), "reference draw");
    r.fb.hw_wait_idle(&r.fb);
    // The caps report the 2x positions the draw programmed
    if (n == 2 && ms_raster)
        check((r.g.st(0x0e10) & 0xffffu) == (uint32_t{caps.sample_pos[0][0]} | uint32_t{caps.sample_pos[0][1]} << 8), "2x positions as the caps report them",
              r.g.st(0x0e10));
    // The resolve into a colour BO
    fb::ColorSurf cs;
    cs.fmt = cfmt, cs.width = tw, cs.height = th, cs.use = abi::kTexUseTarget;
    check(r.fb.color_layout(&r.fb, cs), "colour layout");
    cs.vram_off = kColor;
    P::Surface out;
    out.mem = {kColor, cs.bytes}, out.fmt = cfmt, out.width = tw, out.height = th, out.tiling = cs.tiling, out.pitch = cs.pitch;
    P::Surface rout;
    rout.mem = {kRefOut, uint64_t{tw} * th * ccpp}, rout.fmt = cfmt, rout.width = tw, rout.height = th, rout.pitch = tw * ccpp;
    P::Blit b;
    b.src[2] = b.dst[2] = static_cast<int32_t>(tw), b.src[3] = b.dst[3] = static_cast<int32_t>(th), b.clip = {0, 0, tw, th};
    // Some destinations hold cleared tiles, which the resolve has to replace
    if (rnd(2)) {
        P::State ost;
        ost.color[0] = out, ost.ncolor = 1;
        P::Clear oc;
        oc.mask = abi::kPipeClearColor | abi::kPipeClearNoMasks;
        oc.color[0] = oc.color[3] = 1.0f;
        check(r.fb.pipe_clear(&r.fb, ost, oc), "clear of the resolve destination");
    }
    const uint64_t rs_before = r.g.rs_runs;
    check(r.fb.pipe_blit_region(&r.fb, out, st.color[0], b), "resolve by the RS");
    check(gpu::sw::sw_pipe_blit_region(ref.data(), ref.size(), rout, rs.color[0], b), "reference resolve");
    r.fb.hw_wait_idle(&r.fb);
    check(r.g.rs_runs > rs_before, "the RS resolved");
    // Partial resolves are not done here
    P::Blit part = b;
    const uint32_t how = rnd(3);
    (how == 1 ? part.dst : part.src)[2 + rnd(2)] -= 2 + static_cast<int32_t>(rnd(8));
    if (how == 2) part = b, part.dst[0] = part.src[0] = 2;
    check(!r.fb.pipe_blit_region(&r.fb, out, st.color[0], part), "partial resolve declined");
    std::vector<uint8_t> got(size_t{tw} * th * ccpp);
    check(r.fb.color_read(&r.fb, cs, {0, 0, tw, th}, got.data(), tw * ccpp), "colour read");
    // Components a step apart at most: the averages round on both sides
    uint32_t bad = 0, first = ~0u;
    for (uint32_t i = 0; i < tw * th; ++i) {
        const uint8_t* g = got.data() + i * ccpp;
        const uint8_t* e = ref.data() + kRefOut + i * ccpp;
        bool off = false;
        if (ccpp == 4) {
            for (uint32_t c = 0; c < 4; ++c) off |= std::abs(int{g[c]} - int{e[c]}) > 1;
        } else {
            const uint32_t gv = g[0] | g[1] << 8, ev = e[0] | e[1] << 8;
            constexpr uint32_t kSh[3] = {0, 5, 11}, kMask[3] = {31, 63, 31};
            for (uint32_t c = 0; c < 3; ++c) off |= std::abs(int(gv >> kSh[c] & kMask[c]) - int(ev >> kSh[c] & kMask[c])) > 1;
        }
        if (off && !bad++) first = i;
    }
    stats.pixels += tw * th, stats.edge += bad;
    ++stats.msaa[n == 4];
    // 2x differs on the pixels that edges cross (at most |dx| + |dy| + 1 each)
    uint32_t edges = 0;
    for (uint32_t t = 0; t + 2 < nv; t += 3)
        for (uint32_t e = 0; e < 3; ++e) {
            const Vtx &p0 = v[t + e], &p1 = v[t + (e + 1) % 3];
            edges += static_cast<uint32_t>(std::fabs(p1.pos[0] - p0.pos[0]) * kW / 2 + std::fabs(p1.pos[1] - p0.pos[1]) * kH / 2) + 2;
        }
    check(bad <= (n == 2 && ms_raster ? edges : 0), "resolved multisampled scene matches the reference", bad, first);
    r.fb.pipe_shader_destroy(&r.fb, sh.dvs), r.fb.pipe_shader_destroy(&r.fb, sh.dfs);
    r.errors(chip.name);
}

} // namespace

int main(int argc, char** argv) {
    const uint32_t n = argc > 1 ? static_cast<uint32_t>(std::atoi(argv[1])) : 150;
    const Chip chips[] = {
        {"GC2000", 0x2000, 0x5108, 2, true, true, false, 0, 512, 8, true, true, true, false, false, false, false, false, true},
        // MSAA on GC880: a model configuration for one-piece tiled multisampled targets
        {"GC880", 0x880, 0x5106, 1, false, true, false, -1, 256, 1, true, false, false, false, false, false, false, false, true},
        // Wide lines, line loops and seamless cube maps: model configurations of GC3000 and HALTI2, not features known of the parts
        {"GC3000", 0x3000, 0x5450, 2, true, true, true, 1, 512, 16, true, true, true, true, true, true, false, true, true},
        {"GC600", 0x600, 0x4653, 1, false, false, false, -1, 256, 1, false, false, false, false},
        // A HALTI2 configuration of the model (integers, the 0x14600 streams, SMALL_MSAA), not a part of known features
        {"HALTI2", 0x3000, 0x5450, 2, true, true, true, 2, 512, 16, true, true, true, true, true, false, true, true, true, true},
    };
    std::mt19937 rng(argc > 2 ? static_cast<uint32_t>(std::atoi(argv[2])) : 11);
    Stats st;
    g_lines = argc > 3 && !std::strcmp(argv[3], "lines");
    const bool only_rel = argc > 3 && !std::strcmp(argv[3], "rel"); // relative addressing and clip distance scenes only
    for (uint32_t i = 0; i < n && g_lines; ++i)
        for (const Chip& c : chips) scene(c, rng, st), vid_scene(c, rng, st);
    for (uint32_t i = 0; i < n && !g_lines && !only_rel; ++i)
        for (const Chip& c : chips)
            scene(c, rng, st), tex_scene(c, rng, st), vid_scene(c, rng, st), mrt_scene(c, rng, st), msaa_scene(c, rng, st);
    // its own sequence, so that the other scenes stay the same
    std::mt19937 rel_rng(argc > 2 ? static_cast<uint32_t>(std::atoi(argv[2])) ^ 0x5e1u : 11u ^ 0x5e1u);
    for (uint32_t i = 0; i < std::max(n / 4, 1u) && !g_lines; ++i)
        for (const Chip& c : chips) rel_scene(c, rel_rng, st), clip_scene(c, rel_rng, st);
    using T = abi::PipeTexTarget;
    for (uint32_t i = 0; i < std::max(n / 10, 1u) && !g_lines && !only_rel; ++i)
        for (const Chip& c : chips) {
            for (const T tgt : {T::k3D, T::k1DArray, T::k2DArray})
                for (const S::Op op : {S::Op::kTxs, S::Op::kTxf})
                    if (c.halti >= 2) tex_scene(c, rng, st, {static_cast<int>(tgt), static_cast<int>(op), true, false});
            tex_scene(c, rng, st, {static_cast<int>(T::kRect), static_cast<int>(S::Op::kTxd), false, true});
        }
    std::printf("vivante-gc draws: %u scenes (%u textured (%u directed), %u of them drawn, %u without vertex buffers drawn on %u pixels, %u with several render targets drawn (%u targets), %u depth clipped, %u depth clamped, %u writing the depth, %u stippled, %u instanced (%u of strides past 4 KiB, %u by the instance id, %u of them past 4 KiB), %u into texture levels (%u through split copies), %u split targets sampled through copies, %u multisampled (%u of 4x) resolved, %u declined as asked, %u scissored or masked clears, %u of them drawn, %u two-sided or front face, %u with more than 8 varyings, %u of points (%u smooth, %u sprites from the bottom), %u of lines; textured drawn 1D %u, 2D %u, 3D %u, cube %u, 1D array %u, 2D array %u; depth %u, %u of them compared, %u depth targets; rectangles %u, unnormalized %u, border colour %u (%u with the shader's levels or filters), mirror-clamp %u; TEX %u, TXB %u, TXL %u, TXP %u, TXD %u, TXF %u, TXS %u), %u of %u pixels apart (textured %u, at most %u in a scene); %u checks, %u failed\n",
                st.scenes, st.textured, st.focused, st.tex_drawn, st.vid_drawn, st.vid_pixels, st.mrt_drawn, st.mrt_targets, st.clipped, st.zclamp, st.zout, st.stipple, st.instanced, st.inst_far, st.inst_id, st.vid_far, st.level_targets, st.split_levels, st.split_sampled, st.msaa[0] + st.msaa[1], st.msaa[1], st.declined, st.masked_clears, st.quad_clears, st.faced, st.many_varyings, st.points, st.smooth, st.lower_left, st.lines, st.tex_kinds[0], st.tex_kinds[1], st.tex_kinds[2], st.tex_kinds[3], st.tex_kinds[4], st.tex_kinds[5], st.tex_depth, st.tex_compare, st.tex_zs, st.tex_rect, st.tex_unnorm, st.tex_border, st.tex_border_lod, st.tex_mirror, st.tex_ops[0], st.tex_ops[1], st.tex_ops[2], st.tex_ops[3], st.tex_ops[4], st.tex_ops[5], st.tex_ops[6], st.edge, st.pixels, st.tex_edge, st.tex_worst, g_checks, g_fails);
    std::printf("vivante-gc lines: %u smooth, %u stippled drawn, %u declined as predicted, %u after checks with other options, %u of 0 to 2"
                " vertices, %u by the vertex id, %u instanced, %u indexed (%u by the vertex id)\n", st.smooth_lines, st.stippled_lines, st.line_declined, st.line_reuse,
                st.few_lines, st.vid_lines, st.inst_lines, st.idx_lines, st.vid_idx_lines);
    std::printf("vivante-gc relative addressing: %u scenes drawn on %u pixels; clip distances: %u scenes drawn on %u pixels; %u restart indices"
                " past 16 bits\n", st.rel_drawn, st.rel_pixels, st.clip_drawn, st.clip_pixels, st.wide_restart);
    return g_fails ? 1 : 0;
}
