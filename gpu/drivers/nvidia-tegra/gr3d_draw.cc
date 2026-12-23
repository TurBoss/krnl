// NVIDIA Tegra20/30 GR3D pipe state: shaders, render targets, draws, the order against the 2D engine
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// The state is sent in the order of the grate driver (grate_state.c grate_emit_state): render targets, viewport and
// scissor, rasterizer, depth/stencil, attributes, vertex constants, textures, programs and the linker. Register
// values follow the grate documentation, tgr_3d.xml.h and the Ouya handover; the code is our own.

#include "drivers/nvidia-tegra/gr3d_draw.h"
#include "common/mem.h"
#include "drivers/nvidia-tegra/accel2d.h"
#include "drivers/nvidia-tegra/layout.h"

namespace fb::tegra::gr3d {

namespace P = gpu::pipe;
namespace S = gpu::shader;
using abi::PipeFmt;
using abi::PipePrim;

Gr3d g_gr3d;

namespace {

constexpr uint32_t f2u(float f) { return __builtin_bit_cast(uint32_t, f); }
constexpr float fabs(float v) { return v < 0.0f ? -v : v; }
float floor_f(float v) {
    const float t = static_cast<float>(static_cast<int64_t>(v));
    return t > v ? t - 1.0f : t;
}
float ceil_f(float v) {
    const float t = static_cast<float>(static_cast<int64_t>(v));
    return t < v ? t + 1.0f : t;
}
uint32_t clamp_px(float v, uint32_t hi) { return v <= 0.0f ? 0u : v >= static_cast<float>(hi) ? hi : static_cast<uint32_t>(v); }
constexpr uint32_t minify(uint32_t v, uint32_t l) { return v >> l ? v >> l : 1u; }

const uint8_t* cbuf_cpu(const P::CBuf& c, uint32_t& bytes) {
    bytes = c.bytes;
    if (c.cpu) return c.cpu;
    if (!c.mem.size) return bytes = 0, nullptr;
    if (bytes > c.mem.size || !bytes) bytes = static_cast<uint32_t>(c.mem.size);
    return g_gr3d.drv->cpu(c.mem.vram);
}

uint32_t compare_hw(abi::PipeCompare c) { return static_cast<uint32_t>(c) & 7u; } // GL order (tgr_3d.xml.h:88-95)

uint32_t stencil_op(abi::PipeStencilOp o) {
    switch (o) {
    case abi::PipeStencilOp::kZero: return kOpZero;
    case abi::PipeStencilOp::kReplace: return kOpReplace;
    case abi::PipeStencilOp::kIncrSat: return kOpIncr;
    case abi::PipeStencilOp::kDecrSat: return kOpDecr;
    case abi::PipeStencilOp::kInvert: return kOpInvert;
    case abi::PipeStencilOp::kIncrWrap: return kOpIncrWrap;
    case abi::PipeStencilOp::kDecrWrap: return kOpDecrWrap;
    default: return kOpKeep;
    }
}

bool stencil_writes(const P::Stencil& s) {
    using O = abi::PipeStencilOp;
    return s.writemask && (s.fail != O::kKeep || s.zfail != O::kKeep || s.zpass != O::kKeep);
}

bool tri_prim(PipePrim p) {
    return p == PipePrim::kTriangles || p == PipePrim::kTriangleStrip || p == PipePrim::kTriangleFan ||
           p == PipePrim::kQuads || p == PipePrim::kQuadStrip || p == PipePrim::kPolygon;
}
bool line_prim(PipePrim p) { return p == PipePrim::kLines || p == PipePrim::kLineLoop || p == PipePrim::kLineStrip; }

// Fill mode of the drawn faces: -1 when front and back differ (grate_draw.c unfilled_mode)
int unfilled_mode(const P::Raster& rs) {
    if (rs.cull == abi::PipeCull::kBack) return static_cast<int>(rs.poly_front);
    if (rs.cull == abi::PipeCull::kFront) return static_cast<int>(rs.poly_back);
    return rs.poly_front == rs.poly_back ? static_cast<int>(rs.poly_front) : -1;
}

// ---- index lists ----

uint32_t read_index(const uint8_t* p, uint32_t size, uint32_t i) {
    if (size == 1) return p[i];
    if (size == 2) return static_cast<uint32_t>(p[i * 2u] | p[i * 2u + 1u] << 8);
    return static_cast<uint32_t>(p[i * 4u]) | static_cast<uint32_t>(p[i * 4u + 1u]) << 8 |
           static_cast<uint32_t>(p[i * 4u + 2u]) << 16 | static_cast<uint32_t>(p[i * 4u + 3u]) << 24;
}

struct Source {
    const uint8_t* idx = nullptr; // indexed: the draw's first index
    uint32_t size = 0;            // 0: vertex first + i
    uint32_t first = 0;
    bool restart = false;
    uint32_t restart_index = ~0u;
    uint32_t at(uint32_t i) const { return size ? read_index(idx, size, i) : first + i; }
    bool is_restart(uint32_t i) const { return size && restart && read_index(idx, size, i) == restart_index; }
};

// Primitives of a segment as outlines (vertex positions in the draw) with the position of the provoking vertex;
// the outline keeps the orientation of the primitive (GL 2.1 2.6.1, ARB_provoking_vertex table 2.11a)
template <class F> void outlines(PipePrim p, uint32_t s0, uint32_t n, bool last, F&& f) {
    uint32_t o[4];
    switch (p) {
    case PipePrim::kPoints:
        for (uint32_t i = 0; i < n; ++i) o[0] = s0 + i, f(o, 1u, 0u);
        break;
    case PipePrim::kLines:
        for (uint32_t i = 0; i + 1u < n; i += 2) o[0] = s0 + i, o[1] = s0 + i + 1u, f(o, 2u, last ? 1u : 0u);
        break;
    case PipePrim::kLineStrip: case PipePrim::kLineLoop:
        for (uint32_t i = 0; i + 1u < n; ++i) o[0] = s0 + i, o[1] = s0 + i + 1u, f(o, 2u, last ? 1u : 0u);
        if (p == PipePrim::kLineLoop && n > 2) o[0] = s0 + n - 1u, o[1] = s0, f(o, 2u, last ? 1u : 0u);
        break;
    case PipePrim::kTriangles:
        for (uint32_t i = 0; i + 2u < n; i += 3) o[0] = s0 + i, o[1] = s0 + i + 1u, o[2] = s0 + i + 2u, f(o, 3u, last ? 2u : 0u);
        break;
    case PipePrim::kTriangleStrip:
        for (uint32_t i = 0; i + 2u < n; ++i) {
            const bool odd = i & 1u;
            o[0] = s0 + i + (odd ? 1u : 0u), o[1] = s0 + i + (odd ? 0u : 1u), o[2] = s0 + i + 2u;
            f(o, 3u, last ? 2u : odd ? 1u : 0u);
        }
        break;
    case PipePrim::kTriangleFan:
        for (uint32_t i = 1; i + 1u < n; ++i) o[0] = s0, o[1] = s0 + i, o[2] = s0 + i + 1u, f(o, 3u, last ? 2u : 1u);
        break;
    case PipePrim::kQuads:
        for (uint32_t i = 0; i + 3u < n; i += 4)
            o[0] = s0 + i, o[1] = s0 + i + 1u, o[2] = s0 + i + 2u, o[3] = s0 + i + 3u, f(o, 4u, last ? 3u : 0u);
        break;
    case PipePrim::kQuadStrip:
        for (uint32_t i = 0; i + 3u < n; i += 2)
            o[0] = s0 + i, o[1] = s0 + i + 1u, o[2] = s0 + i + 3u, o[3] = s0 + i + 2u, f(o, 4u, last ? 2u : 0u);
        break;
    default: break;
    }
}

// Converted draw: a list of points, lines or triangles in indices relative to `base`
struct Converted {
    gpu::Vec<uint32_t> idx;
    uint32_t prim = kPrimTriangles;
};

bool convert(const Source& src, PipePrim p, uint32_t count, bool last, int fill, const P::EdgeFlags* edge,
             const Driver& drv, Converted& out) {
    out.idx.clear();
    const bool polygon = p == PipePrim::kPolygon;
    const bool tris = tri_prim(p);
    out.prim = !tris ? (p == PipePrim::kPoints ? kPrimPoints : kPrimLines)
                     : fill == static_cast<int>(abi::PipePolyMode::kPoint) ? kPrimPoints
                     : fill == static_cast<int>(abi::PipePolyMode::kLine)  ? kPrimLines : kPrimTriangles;
    bool ok = true;
    auto vert = [&](uint32_t pos) { ok &= out.idx.push(src.at(pos)); };
    auto flag = [&](uint32_t pos) {
        if (!edge || !edge->on) return true;
        return drv.cpu(edge->mem.vram)[uint64_t{src.at(pos)} * edge->stride] != 0;
    };
    auto emit = [&](const uint32_t* o, uint32_t n, uint32_t pv) {
        if (!tris || out.prim == kPrimTriangles) {
            if (n <= 3) {
                for (uint32_t k = 0; k < n; ++k) vert(o[k]);
                return;
            }
            // fan around the provoking vertex at the end (last) or the start (first)
            uint32_t r[4];
            for (uint32_t k = 0; k < n; ++k) r[k] = o[(pv + (last ? 1u : 0u) + k) % n];
            for (uint32_t k = 1; k + 1u < n; ++k) {
                if (last) vert(r[k - 1u]), vert(r[k]), vert(r[n - 1u]);
                else vert(r[0]), vert(r[k]), vert(r[k + 1u]);
            }
            return;
        }
        for (uint32_t k = 0; k < n; ++k) {
            if (!flag(o[k])) continue;
            vert(o[k]);
            if (out.prim == kPrimLines) vert(o[(k + 1u) % n]);
        }
    };
    uint32_t s0 = 0;
    for (uint32_t i = 0; i <= count && ok; ++i) {
        if (i < count && !src.is_restart(i)) continue;
        const uint32_t n = i - s0;
        if (polygon) {
            // a polygon: one outline, provoking vertex first in both conventions
            gpu::Vec<uint32_t> o;
            for (uint32_t k = 0; k < n && ok; ++k) ok &= o.push(s0 + k);
            if (ok && n >= 3) {
                if (out.prim == kPrimTriangles)
                    for (uint32_t k = 1; k + 1u < n; ++k) {
                        if (last) vert(o[k]), vert(o[k + 1u]), vert(o[0]);
                        else vert(o[0]), vert(o[k]), vert(o[k + 1u]);
                    }
                else
                    for (uint32_t k = 0; k < n; ++k) {
                        if (!flag(o[k])) continue;
                        vert(o[k]);
                        if (out.prim == kPrimLines) vert(o[(k + 1u) % n]);
                    }
            }
        } else {
            outlines(p, s0, n, last, emit);
        }
        s0 = i + 1u;
    }
    return ok;
}

// A piece the hardware draws in one DRAW_PRIMITIVES
struct Piece {
    uint32_t prim, mode, iova, count;
    int64_t vertex_offset;
};

// Pieces of at most kMaxDrawCount; strips restart at even vertices to keep the winding (grate_draw.c grate_split_draw)
template <class F> bool split(uint32_t prim, uint32_t count, F&& f) {
    uint32_t step, len;
    switch (prim) {
    case kPrimPoints: step = len = kMaxDrawCount; break;
    case kPrimLines: step = len = kMaxDrawCount & ~1u; break;
    case kPrimTriangles: step = len = kMaxDrawCount - kMaxDrawCount % 3u; break;
    case kPrimLineStrip: step = kMaxDrawCount - 1u, len = kMaxDrawCount; break;
    case kPrimTriangleStrip: step = (kMaxDrawCount - 2u) & ~1u, len = step + 2u; break;
    default:
        // loops and fans of up to kMaxDrawCount only
        if (count > kMaxDrawCount) return false;
        return f(0u, count);
    }
    const uint32_t min = prim == kPrimPoints ? 1u : prim == kPrimTriangles || prim == kPrimTriangleStrip ? 3u : 2u;
    for (uint32_t at = 0; at < count; at += step) {
        const uint32_t n = count - at < len ? count - at : len;
        if (n < min) break;
        if (!f(at, n)) return false;
        if (n < len) break;
    }
    return true;
}

// Targets the fragment program applies logic ops to as GL does
bool logic_target(PipeFmt f) {
    switch (f) {
    case PipeFmt::kB8G8R8A8Unorm: case PipeFmt::kR8G8B8A8Unorm: case PipeFmt::kR8Unorm: case PipeFmt::kR8G8Unorm: return true;
    default: return P::fmt_info(f).kind == P::kFloat;
    }
}

uint32_t hw_prim(PipePrim p) {
    switch (p) {
    case PipePrim::kPoints: return kPrimPoints;
    case PipePrim::kLines: return kPrimLines;
    case PipePrim::kLineLoop: return kPrimLineLoop;
    case PipePrim::kLineStrip: return kPrimLineStrip;
    case PipePrim::kTriangles: return kPrimTriangles;
    case PipePrim::kTriangleStrip: return kPrimTriangleStrip;
    case PipePrim::kTriangleFan: return kPrimTriangleFan;
    default: return ~0u;
    }
}

// ---- state of one draw ----

struct DrawCtx {
    const P::State* st = nullptr;
    ShaderObj* vs = nullptr;
    Variant* fs = nullptr;
    Rt color[P::kMaxTargets];
    bool has_color[P::kMaxTargets] = {};
    Rt depth, stencil;
    bool has_depth = false, has_stencil = false;
    uint32_t fb_w = 0, fb_h = 0;
    uint32_t prim_class = 2; // 0 points, 1 lines, 2 triangles
    bool unfilled = false;
    uint32_t cull = kCullNone;
    Link link;
    FpConstCtx consts;
    TexDesc tex[fp::kNumSamplers];
    uint32_t tex_iova[fp::kNumSamplers] = {};
    uint32_t units = 0;
    uint32_t base_instance = 0;
};


bool depth_test(const DrawCtx& c) { return c.has_depth && c.st->ds.depth_test; }
bool stencil_test(const DrawCtx& c) { return c.has_stencil && c.st->ds.stencil; }

void emit_targets(Gr3d& g, Job& j, const DrawCtx& c) {
    job_emit(j, kDither, 0);
    uint32_t enable = 0;
    auto bind = [&](uint32_t rt, const Rt& r) {
        job_emit(j, rt_params(rt), r.params);
        job_emit(j, rt_ptr(rt), r.iova);
    };
    for (uint32_t i = 0; i < c.st->ncolor && i < fp::kMaxRts; ++i)
        if (c.has_color[i]) bind(fp::color_rt(i), c.color[i]), enable |= 1u << fp::color_rt(i);
    if (c.has_depth) bind(kRtDepth, c.depth);
    if (c.has_stencil) bind(kRtStencil, c.stencil);
    // the register spill buffers, one per pixel unit under the unit write mask (libardrv)
    if (g.spill[0].valid()) {
        if (!j.rt_set) {
            job_reg(j, rt_params(kRtSpill), rt_params_val(kSpillFormat, kSpillPitch));
            for (uint32_t u = 0; u < 2; ++u) {
                job_reg(j, kUnitMask, 1u << u);
                job_regs(j, rt_ptr(kRtSpill), &g.spill[u].iova, 1);
            }
            job_reg(j, kUnitMask, kUnitBoth);
            j.forget(rt_ptr(kRtSpill), 1);
        }
        enable |= 1u << kRtSpill;
    }
    j.rt_set = true;
    if (depth_test(c)) enable |= 1u << kRtDepth | kRtEnableDepth;
    if (stencil_test(c)) enable |= 1u << kRtStencil;
    job_emit(j, kRtEnable, enable);
}

// The guardband rasterizes past the viewport: the scissor clips to it (grate_state.c emit_scissor)
bool emit_viewport(Job& j, const DrawCtx& c) {
    const P::State& st = *c.st;
    const P::Viewport& v = st.vp;
    const float sx = v.w * 0.5f, sy = v.h * 0.5f, tx = v.x + sx, ty = v.y + sy;
    float sz, tz;
    if (st.rs.flags & abi::kPipeRsClipHalfZ) sz = v.zfar - v.znear, tz = v.znear;
    else sz = (v.zfar - v.znear) * 0.5f, tz = (v.zfar + v.znear) * 0.5f;
    constexpr float kZeps = 1.0f / 2097152.0f;
    constexpr uint32_t kDepthScale = 0xfffffu;
    const uint32_t xy[4] = {f2u(tx * 16.0f), f2u(ty * 16.0f), f2u(sx * 16.0f), f2u(sy * 16.0f)};
    const float asx = fabs(sx) > 0.0f ? fabs(sx) : 1.0f, asy = fabs(sy) > 0.0f ? fabs(sy) : 1.0f;
    const uint32_t gb[3] = {f2u((3967.0f - fabs(tx)) / asx), f2u((3967.0f - fabs(ty)) / asy), f2u(1.0f)};
    bool xy_written = false;
    // NVIDIA's order (libGLESv2_tegra): x/y then the guardband, the depth range before the viewport z
    if (!j.held(kViewportXBias, xy, 2) || !j.held(kViewportXBias + 3u, xy + 2, 2) || !j.held(kGuardbandWidth, gb, 3)) {
        job_mask(j, kViewportXBias, 0x1b, xy);
        job_regs(j, kGuardbandWidth, gb, 3);
        xy_written = true;
    }
    auto depth = [&](float d) {
        const float s = d * static_cast<float>(kDepthScale);
        return s <= 0.0f ? 0u : s >= static_cast<float>(kDepthScale) ? kDepthScale : static_cast<uint32_t>(s);
    };
    uint32_t range[2] = {depth(tz - sz), depth(tz + sz)};
    // the range is half open: an empty one would clip everything (grate)
    if (range[1] <= range[0]) {
        if (range[0] >= kDepthScale) range[0] = kDepthScale - 1u;
        range[1] = range[0] + 1u;
    }
    const uint32_t z[2] = {f2u(tz - kZeps), f2u(sz - kZeps)};
    if (!j.held(kDepthRangeNear, range, 2) || !j.held(kViewportZBias, z, 1) || !j.held(kViewportZBias + 3u, z + 1, 1)) {
        job_regs(j, kDepthRangeNear, range, 2);
        job_mask(j, kViewportZBias, 0x9, z);
    }
    uint32_t minx = 0, miny = 0, maxx = c.fb_w, maxy = c.fb_h;
    if (st.scissor_en) {
        const uint64_t ex = uint64_t{st.scissor.x} + st.scissor.w, ey = uint64_t{st.scissor.y} + st.scissor.h;
        maxx = ex < maxx ? static_cast<uint32_t>(ex) : maxx, maxy = ey < maxy ? static_cast<uint32_t>(ey) : maxy;
        minx = st.scissor.x < maxx ? st.scissor.x : maxx, miny = st.scissor.y < maxy ? st.scissor.y : maxy;
    }
    const uint32_t vx1 = clamp_px(ceil_f(tx + fabs(sx)), maxx), vy1 = clamp_px(ceil_f(ty + fabs(sy)), maxy);
    const uint32_t vx0 = clamp_px(floor_f(tx - fabs(sx)), maxx), vy0 = clamp_px(floor_f(ty - fabs(sy)), maxy);
    maxx = vx1 < maxx ? vx1 : maxx, maxy = vy1 < maxy ? vy1 : maxy;
    minx = vx0 > minx ? vx0 : minx, miny = vy0 > miny ? vy0 : miny;
    minx = minx < maxx ? minx : maxx, miny = miny < maxy ? miny : maxy;
    const uint32_t sc[2] = {minx << 16 | maxx, miny << 16 | maxy};
    if (xy_written) job_regs(j, kScissorHoriz, sc, 2);
    else xy_written = job_emit_regs(j, kScissorHoriz, sc, 2);
    return xy_written;
}

void emit_raster(Job& j, const DrawCtx& c) {
    const P::Raster& rs = c.st->rs;
    const bool per_vertex = (rs.flags & abi::kPipeRsProgPointSize) && c.vs->vp.writes_psize;
    const uint32_t point[2] = {per_vertex ? 0x1401u : 0x1001u, f2u(rs.point_size * 0.5f)};
    job_emit_regs(j, kPointParams, point, 2);
    const bool upper = !(rs.flags & abi::kPipeRsPointSpriteLowerLeft);
    const uint32_t range[4] = {f2u(1.0f), f2u(upper ? 1.0f : 0.0f), f2u(0.0f), f2u(upper ? 0.0f : 1.0f)};
    job_emit_regs(j, kPointCoordRange, range, 4);
    // GL lines and points have no polygon offset; polygons drawn as lines or points take that mode's
    bool offset = c.prim_class == 2 && !c.unfilled ? (rs.flags & abi::kPipeRsOffsetFill) != 0 : false;
    if (c.unfilled)
        offset = (rs.flags & (rs.poly_front == abi::PipePolyMode::kLine ? abi::kPipeRsOffsetLine : abi::kPipeRsOffsetPoint)) != 0;
    const float u = offset ? rs.offset_units * 16.0f : 0.0f;
    const int32_t units = u <= -2097152.0f ? -2097152 : u >= 2097151.0f ? 2097151 : static_cast<int32_t>(u);
    const uint32_t po[2] = {static_cast<uint32_t>(units) & 0x3fffffu, f2u(offset ? rs.offset_factor : 0.0f)};
    job_emit_regs(j, kPolygonOffsetUnits, po, 2);
    job_emit(j, kHalfLineWidth, f2u(rs.line_width * 0.5f));
}

// Changed test or stencil enables are followed by 0x40c, changes and scissor writes by the fragment data cache
// setup; a program change writes them again (libardrv SetZOperation, grate_state.c emit_zsa_state)
void emit_zsa(Job& j, const DrawCtx& c, bool program_changed, bool scissor_written, bool t30) {
    const P::DepthStencil& ds = c.st->ds;
    const bool depth = depth_test(c), stencil = stencil_test(c);
    const fp::Program& fp = c.fs->prog;
    const uint32_t dt = compare_hw(ds.depth_func) << 4 | kDepthUnk | (depth ? kDepthTest : 0u) |
                        (depth && ds.depth_write && !fp.late_depth ? kDepthWrite : 0u);
    bool test = program_changed;
    if (program_changed) job_reg(j, kDepthTestParams, dt);
    else test = job_emit(j, kDepthTestParams, dt);
    if (test) job_reg(j, kZsUpdate, 6);
    const P::Stencil* face[2] = {&ds.front, &ds.back};
    uint32_t s1[2], s2[2];
    for (uint32_t f = 0; f < 2; ++f) {
        s1[f] = face[f]->mask | compare_hw(face[f]->func) << 8;
        s2[f] = stencil_op(face[f]->fail) | stencil_op(face[f]->zfail) << 3 | stencil_op(face[f]->zpass) << 6 |
                uint32_t{face[f]->writemask} << 9 | uint32_t{face[f]->ref} << 17;
    }
    const uint32_t sp = (stencil ? kStencilTest : 0u) | (!fp.discards ? kStencilWriteEarly : 0u) | kStencilUnk;
    bool zs = job_emit_regs(j, kStencilFront1, s1, 2) || test;
    if (program_changed || !j.held(kStencilParams, &sp, 1)) {
        job_reg(j, kStencilParams, sp);
        job_reg(j, kZsUpdate, 6);
        zs = true;
    }
    zs |= job_emit_regs(j, kStencilFront2, s2, 2);
    if (zs || scissor_written) {
        const uint32_t fdc[6] = {0x1ff, 0x1ff, 0x1ff, 0x30, 0x20, t30 ? 0x30u : 0x1ffu};
        job_regs(j, kFdcControl + 2u, fdc, 6);
        job_reg(j, kFdcControl, 0xe00);
        job_reg(j, kFdcControl + 8u, 0x100);
    }
}

bool emit_attribs(Gr3d& g, Job& j, const DrawCtx& c, int64_t vertex_offset, uint32_t instance) {
    const P::State& st = *c.st;
    const vp::Program& vp = c.vs->vp;
    Device& d = g.drv->dev;
    uint32_t bound = 0;
    for (uint32_t i = 0; i < st.nattrib; ++i) {
        const P::Attrib& a = st.attrib[i];
        if (a.location >= vp::kAttribs || !(vp.attribs >> a.location & 1u) || a.slot >= P::kMaxVertexBuffers) continue;
        const P::VertexBuffer& vb = st.vb[a.slot];
        uint32_t type = 0, comps = 0;
        if (!attrib_format(a.fmt, type, comps)) return false;
        const P::FmtInfo& fi = P::fmt_info(a.fmt);
        if (vp.int_attribs >> a.location & 1u) type &= ~kAttribNorm;
        if (fi.kind == P::kUint || fi.kind == P::kSint) type &= ~kAttribNorm;
        uint64_t off = vb.mem.vram + a.offset;
        uint32_t stride = vb.stride;
        if (vb.divisor) off += (uint64_t{c.base_instance} + instance / vb.divisor) * stride, stride = 0;
        else off += static_cast<uint64_t>(vertex_offset) * stride;
        const uint32_t w[2] = {g.drv->iova(off), attrib_mode_val(type, comps, stride)};
        job_emit_regs(j, attrib_ptr(a.location), w, 2);
        bound |= 1u << a.location;
    }
    // locations without a binding read the current value, a stride 0 attribute
    for (uint32_t loc = 0; loc < vp::kAttribs; ++loc) {
        if (!(vp.attribs >> loc & 1u) || bound >> loc & 1u) continue;
        uint8_t* cpu = nullptr;
        uint32_t iova = 0;
        if (!j.arena.alloc(d, d.gr3d, 16, 16, cpu, iova)) return false;
        for (uint32_t k = 0; k < 4; ++k) {
            const uint32_t v = st.attrib_value[loc][k];
            cpu[k * 4u] = static_cast<uint8_t>(v), cpu[k * 4u + 1u] = static_cast<uint8_t>(v >> 8);
            cpu[k * 4u + 2u] = static_cast<uint8_t>(v >> 16), cpu[k * 4u + 3u] = static_cast<uint8_t>(v >> 24);
        }
        const uint32_t type = vp.int_attribs >> loc & 1u ? kAttribUint + kAttribSigned : kAttribFloat32;
        const uint32_t w[2] = {iova, attrib_mode_val(type, 4, 0)};
        job_emit_regs(j, attrib_ptr(loc), w, 2);
    }
    // the fetch reads attribute 0 even without inputs: never a stale pointer (grate)
    if (!vp.attribs) {
        const uint32_t w[2] = {g.dummy.iova + kDummyAttribOffset, attrib_mode_val(kAttribUbyte, 1, 0)};
        job_emit_regs(j, attrib_ptr(0), w, 2);
    }
    return true;
}

void emit_textures(Gr3d& g, Job& j, const DrawCtx& c) {
    for (uint32_t u = 0; u < fp::kNumSamplers; ++u) {
        if (!(c.units >> u & 1u)) continue;
        const uint32_t w[2] = {c.tex[u].desc1, c.tex[u].desc2};
        job_emit(j, texture_pointer(u), c.tex_iova[u]);
        job_emit_regs(j, texture_desc1(u), w, 2);
        job_emit(j, texture_desc3(u), c.tex[u].desc3);
    }
    (void)g;
}

// Upper bound of the words of the state of a draw
uint32_t state_words(const DrawCtx& c) {
    return 64u + 12u + 40u + 40u + 16u * 3u + 2u * vp::kAttribs * 2u + 4u + c.vs->vp.consts.size() * 4u +
           fp::kNumSamplers * 7u + vp_words(c.vs->vp) + fp_emit_words(c.fs->prog) + kMaxLinks * 2u + 8u;
}
constexpr uint32_t kPieceWords = 2u + 2u + 2u + 2u + 2u + 1u + 2u;

bool emit_state(Gr3d& g, Job& j, DrawCtx& c, int64_t vertex_offset, uint32_t instance) {
    const bool t30 = g.drv->dev.soc.t30();
    const bool program_changed = j.fs_id != c.fs->id || c.fs->prog.num_chunks > 1;
    emit_targets(g, j, c);
    const bool scissor = emit_viewport(j, c);
    emit_raster(j, c);
    emit_zsa(j, c, program_changed, scissor, t30);
    if (!emit_attribs(g, j, c, vertex_offset, instance)) return false;
    if (!vp_consts(c.vs->vp, c.st->cb[0], cbuf_cpu, instance, g.consts)) return false;
    if (!g.consts.empty()) emit_vp_consts(j, g.consts);
    emit_textures(g, j, c);
    if (j.vs_id != c.vs->id) emit_vp(j, c.vs->vp), j.vs_id = c.vs->id;
    FpEmit e;
    e.id = c.fs->id, e.t30 = t30, e.stencil = stencil_test(c), e.consts = &c.consts;
    if (c.fs->prog.num_chunks > 1) {
        Device& d = g.drv->dev;
        for (uint32_t u = 0; u < 2; ++u)
            if (!g.pixel_spill[u].valid()) {
                if (!bo_alloc(d, kPixelSpillBytes, g.pixel_spill[u])) return false;
                __builtin_memset(g.pixel_spill[u].cpu, 0, kPixelSpillBytes);
            }
        e.pixel_spill[0] = g.pixel_spill[0].iova, e.pixel_spill[1] = g.pixel_spill[1].iova;
    }
    if (!emit_fp(j, c.fs->prog, e)) return false;
    emit_linker(j, c.link, c.cull << 16 | ((c.st->rs.flags & abi::kPipeRsFrontCcw) ? kFrontCw : 0u),
                c.fs->prog.num_tram_rows);
    job_emit(j, kVpAttribInOutSelect, uint32_t{c.vs->vp.attribs} << 16 | c.vs->vp.exports_written);
    return !j.s.overflow;
}

// Cull bits: CCW 1 / CW 2 of the face to cull with krnl's front_ccw read as gallium's (grate_state.c)
uint32_t cull_bits(const P::Raster& rs) {
    const bool ccw = !(rs.flags & abi::kPipeRsFrontCcw);
    switch (rs.cull) {
    case abi::PipeCull::kFront: return ccw ? kCullCcw : kCullCw;
    case abi::PipeCull::kBack: return ccw ? kCullCw : kCullCcw;
    case abi::PipeCull::kFrontAndBack: return kCullBoth;
    default: return kCullNone;
    }
}

// The targets are constant within a job, other ones start a new job (grate_state.c emit_render_targets)
bool rt_changed(const Job& j, const DrawCtx& c) {
    if (!j.open || !j.rt_set) return false;
    auto differs = [&](uint32_t rt, const Rt& r) {
        return !j.held(rt_params(rt), &r.params, 1) || !j.held(rt_ptr(rt), &r.iova, 1);
    };
    for (uint32_t i = 0; i < c.st->ncolor && i < fp::kMaxRts; ++i)
        if (c.has_color[i] && differs(fp::color_rt(i), c.color[i])) return true;
    return (c.has_depth && differs(kRtDepth, c.depth)) || (c.has_stencil && differs(kRtStencil, c.stencil));
}

// The table of a logic op function in the sampler layout, made once
const Bo* logic_table(Gr3d& g, abi::PipeLogicOp op, const TexLayout& l) {
    Bo& t = g.logic_table[static_cast<uint32_t>(op) & 15u];
    if (t.valid()) return &t;
    gpu::Vec<uint8_t> rows;
    if (!rows.resize(size_t{kLogicTableSize} * kLogicTableSize)) return nullptr;
    for (uint32_t y = 0; y < kLogicTableSize; ++y)
        for (uint32_t x = 0; x < kLogicTableSize; ++x)
            rows[size_t{y} * kLogicTableSize + x] = logic_op(op, static_cast<uint8_t>(x), static_cast<uint8_t>(y));
    Bo bo;
    if (l.bytes > UINT32_MAX || !bo_alloc(g.drv->dev, static_cast<uint32_t>(l.bytes), bo)) return nullptr;
    tex_rows(l, bo.cpu, 0, 0, 0, 0, kLogicTableSize, kLogicTableSize, rows.data(), kLogicTableSize, false);
    t = bo;
    return &t;
}

bool texture_setup(Gr3d& g, const P::State& st, DrawCtx& c, const char** why) {
    const uint32_t used = c.fs->prog.samplers_used;
    TexLayout l[fp::kNumSamplers];
    bool npot_draw = false;
    for (uint32_t u = 0; u < fp::kNumSamplers; ++u) {
        if (!(used >> u & 1u)) continue;
        const P::TexBinding& b = st.tex[1][u];
        if (!b.bound()) continue;
        if (!b.tex.driver_layout || b.tex.driver_zs || !tex_layout(b.tex, l[u])) return *why = "texture layout", false;
        if (!l[u].cube && tex_npot(b, l[u])) npot_draw = true;
    }
    c.units = used;
    for (uint32_t u = 0; u < fp::kNumSamplers; ++u) {
        if (!(used >> u & 1u)) continue;
        if (u == fp::kLogicOpUnit && c.fs->key.logicop) {
            const P::TexBinding tb = logic_table_binding();
            TexLayout tl;
            const Bo* t = tex_layout(tb.tex, tl) ? logic_table(g, abi::PipeLogicOp(c.fs->key.logicop_func), tl) : nullptr;
            if (!t || !tex_desc(tb, tl, npot_draw, c.tex[u])) return *why = "logic op table", false;
            c.tex_iova[u] = t->iova + static_cast<uint32_t>(c.tex[u].offset);
            c.consts.tex_size[u][0] = c.consts.tex_size[u][1] = static_cast<float>(kLogicTableSize);
            c.consts.tex_desc_size[u][0] = c.consts.tex_desc_size[u][1] = static_cast<float>(kLogicTableSize);
            continue;
        }
        const P::TexBinding& b = st.tex[1][u];
        if (!b.bound()) {
            c.tex[u] = {};
            c.tex[u].desc1 = desc1_format(kFmtRGBA8888), c.tex[u].desc2 = kDesc2MipmapDisable;
            c.tex_iova[u] = g.dummy.iova + kDummyTexOffset;
            c.consts.tex_size[u][0] = c.consts.tex_size[u][1] = 1.0f;
            c.consts.tex_desc_size[u][0] = c.consts.tex_desc_size[u][1] = 1.0f;
            continue;
        }
        if (!tex_desc(b, l[u], npot_draw, c.tex[u])) return *why = "texture descriptor", false;
        c.tex_iova[u] = g.drv->iova(b.tex.mem.vram + c.tex[u].offset);
        const uint32_t base = b.tex.base_level < l[u].levels ? b.tex.base_level : l[u].levels - 1u;
        c.consts.tex_size[u][0] = static_cast<float>(minify(l[u].width, base));
        c.consts.tex_size[u][1] = static_cast<float>(minify(l[u].height, base));
        c.consts.tex_desc_size[u][0] = static_cast<float>(minify(l[u].width, c.tex[u].desc_level));
        c.consts.tex_desc_size[u][1] = static_cast<float>(minify(l[u].height, c.tex[u].desc_level));
    }
    return true;
}

bool targets_setup(Gr3d& g, const P::State& st, DrawCtx& c, const char** why) {
    c.fb_w = 0x3fff, c.fb_h = 0x3fff;
    bool any = false;
    auto size = [&](uint32_t w, uint32_t h) {
        c.fb_w = w < c.fb_w ? w : c.fb_w, c.fb_h = h < c.fb_h ? h : c.fb_h, any = true;
    };
    for (uint32_t i = 0; i < st.ncolor; ++i) {
        if (!st.color[i].valid()) continue;
        if (i >= fp::kMaxRts || !color_rt(*g.drv, st.color[i], c.color[i])) return *why = "colour target", false;
        c.has_color[i] = true;
        size(c.color[i].width, c.color[i].height);
    }
    if (st.stencil.valid()) return *why = "separate stencil target", false;
    if (st.zs.valid()) {
        if (!zs_rt(*g.drv, st.zs, c.depth, c.stencil, c.has_stencil)) return *why = "depth target", false;
        c.has_depth = true;
        size(c.depth.width, c.depth.height);
    }
    if (!any) c.fb_w = c.fb_h = 0;
    return true;
}

} // namespace

bool attrib_format(PipeFmt f, uint32_t& type, uint32_t& comps) {
    const P::FmtInfo& fi = P::fmt_info(f);
    switch (f) {
    case PipeFmt::kB5G6R5Unorm: case PipeFmt::kB4G4R4A4Unorm: case PipeFmt::kB5G5R5A1Unorm:
    case PipeFmt::kR10G10B10A2Unorm: case PipeFmt::kR10G10B10A2Uint: case PipeFmt::kR11G11B10Float:
    case PipeFmt::kR9G9B9E5Float: case PipeFmt::kB2G3R3Unorm: case PipeFmt::kB8G8R8Unorm: case PipeFmt::kX8B8G8R8Unorm:
        return false;
    default: break;
    }
    if (fi.bgra || fi.compressed || fi.kind == P::kDepth || !fi.comps || fi.bytes % fi.comps) return false;
    const uint32_t size = fi.bytes / fi.comps;
    comps = fi.comps;
    if (fi.kind == P::kFloat) {
        if (size != 2 && size != 4) return false;
        type = size == 2 ? kAttribFloat16 : kAttribFloat32;
        return true;
    }
    if (size != 1 && size != 2 && size != 4) return false;
    type = size == 1 ? kAttribUbyte : size == 2 ? kAttribUshort : kAttribUint;
    if (fi.kind == P::kSnorm || fi.kind == P::kSint || fi.kind == P::kSscaled) type += kAttribSigned;
    if (fi.kind == P::kUnorm || fi.kind == P::kSnorm) type += kAttribNorm;
    return true;
}

uint64_t new_id(Gr3d& g) { return ++g.next_id; }

bool color_rt(const Driver& drv, const P::Surface& s, Rt& r) {
    r = {};
    if (s.samples > 1 || s.layers > 1 || !rt_format(s.fmt, s.tex_width != 0, r.hw, r.swizzle)) return false;
    const uint32_t cpp = P::fmt_info(s.fmt).bytes;
    r.width = s.width, r.height = s.height;
    r.s2d.cpp = cpp, r.s2d.width = s.width, r.s2d.height = s.height;
    if (s.tex_width && !s.pitch) {
        TexLayout l;
        if (!tex_layout(surface_texture(s), l) || s.level >= l.levels || s.layer >= l.layers || l.compressed) return false;
        const uint64_t off = s.mem.vram + l.offset(s.level, s.layer);
        r.iova = drv.iova(off);
        r.params = rt_params_val(r.hw, l.pitch[s.level]);
        if (l.layout == Layout::kTiled) r.params |= kRtTiled;
        if (l.layout == Layout::kBlocked) r.params |= kRtBlocked | (l.tiles(s.level) ? kRtTiled : 0u);
        r.width = minify(l.width, s.level), r.height = minify(l.height, s.level);
        if (l.layout != Layout::kBlocked && l.fmt != PipeFmt::kB5G5R5A1Unorm)
            r.s2d.iova = r.iova, r.s2d.pitch = l.pitch[s.level], r.s2d.tiled = l.layout == Layout::kTiled;
        r.s2d.width = r.width, r.s2d.height = r.height;
        return true;
    }
    r.iova = drv.iova(s.mem.vram);
    r.params = rt_params_val(r.hw, s.pitch);
    if (s.tiling == kTilingTiled) r.params |= kRtTiled;
    else if (s.tiling) return false;
    r.s2d.iova = r.iova, r.s2d.pitch = s.pitch, r.s2d.tiled = s.tiling == kTilingTiled;
    return true;
}

bool zs_rt(const Driver& drv, const P::Surface& s, Rt& d, Rt& st, bool& has_stencil) {
    d = {}, st = {};
    has_stencil = false;
    if (s.samples > 1 || s.layers > 1) return false;
    TexLayout l;
    uint64_t base = s.mem.vram;
    if (s.driver_zs) {
        if (!zs_layout(s.fmt, s.width, s.height, l)) return false;
    } else if (s.tex_width && !s.pitch) {
        if (!tex_layout(surface_texture(s), l) || !l.depth || s.level || s.layer) return false;
    } else {
        // linear rows of gpu-srv: Z16 only
        if (s.fmt != PipeFmt::kZ16Unorm) return false;
        d.iova = drv.iova(base), d.params = rt_params_val(kFmtD16Linear, s.pitch), d.width = s.width, d.height = s.height;
        d.s2d = {d.iova, s.pitch, s.width, s.height, 2, false};
        return true;
    }
    const bool tiled = l.layout == Layout::kTiled;
    d.iova = drv.iova(base), d.params = rt_params_val(kFmtD16Linear, l.pitch[0]) | (tiled ? kRtTiled : 0u);
    d.width = l.width, d.height = l.height;
    d.s2d = {d.iova, l.pitch[0], l.width, l.height, 2, tiled};
    if (l.stencil) {
        has_stencil = true;
        const uint64_t so = base + align_up(static_cast<uint32_t>(l.color_bytes), kTiledPitchAlign);
        st.iova = drv.iova(so), st.params = rt_params_val(kFmtS8, l.s_pitch) | (tiled ? kRtTiled : 0u);
        st.width = l.width, st.height = l.height;
        st.s2d = {st.iova, l.s_pitch, l.width, l.height, 1, tiled};
    }
    return true;
}

void build_key(const P::State& st, const ShaderObj& vs, const ShaderObj& fs, PipePrim prim, fp::Key& key) {
    key = fp::Key{};
    key.nr_cbufs = static_cast<uint8_t>(st.ncolor < 1 ? 1 : st.ncolor > fp::kMaxRts ? fp::kMaxRts : st.ncolor);
    for (uint32_t i = 0; i < key.nr_cbufs; ++i) {
        fp::Rt& rt = key.rt[i];
        if (i >= st.ncolor || !st.color[i].valid()) continue;
        uint32_t hw;
        if (!rt_format(st.color[i].fmt, st.color[i].tex_width != 0, hw, rt.swizzle)) continue;
        rt.fmt = st.color[i].fmt;
        const P::Blend& b = st.blend[i];
        rt.colormask = b.color_mask;
        rt.blend = b.enable && !b.logic; // an enabled logic op disables blending
        if (b.enable) {
            rt.eq_rgb = static_cast<uint8_t>(b.eq_rgb), rt.src_rgb = static_cast<uint8_t>(b.src_rgb);
            rt.dst_rgb = static_cast<uint8_t>(b.dst_rgb), rt.eq_a = static_cast<uint8_t>(b.eq_a);
            rt.src_a = static_cast<uint8_t>(b.src_a), rt.dst_a = static_cast<uint8_t>(b.dst_a);
        }
    }
    for (uint32_t u = 0; u < fp::kNumSamplers; ++u) {
        const P::TexBinding& b = st.tex[1][u];
        if (!b.bound()) continue;
        tex_key_swizzle(b.tex, key.tex_swizzle[u]);
        for (uint32_t axis = 0; axis < 2; ++axis) key.tex_wrap[u][axis] = static_cast<uint8_t>(tex_wrap(b, axis));
        key.tex_lod_bias[u] = b.samp.lod_bias;
        if (P::fmt_info(b.tex.fmt).kind == P::kDepth) key.tex_depth |= static_cast<uint16_t>(1u << u);
        key.tex_compare[u] = static_cast<uint8_t>(b.samp.compare != abi::kPipeNone ? b.samp.compare
                                                                                  : static_cast<uint32_t>(abi::PipeCompare::kAlways));
        if (key.tex_wrap[u][0] >= static_cast<uint8_t>(fp::Wrap::kBorder) ||
            key.tex_wrap[u][1] >= static_cast<uint8_t>(fp::Wrap::kBorder)) {
            float border[4];
            P::fmt_border(b.tex.fmt, b.samp.border, border);
            for (uint32_t k = 0; k < 4; ++k) {
                const uint8_t s = b.tex.swizzle[k];
                key.tex_border[u][k] = s < 4 ? border[s] : s == abi::kPipeSwz1 ? 1.0f : 0.0f;
            }
            if (b.samp.mag == abi::PipeFilter::kLinear || key.tex_wrap[u][0] == static_cast<uint8_t>(fp::Wrap::kClamp) ||
                key.tex_wrap[u][1] == static_cast<uint8_t>(fp::Wrap::kClamp))
                key.tex_border_linear |= static_cast<uint16_t>(1u << u);
        }
    }
    key.clamped_colors = vs.colors_clamped;
    if (st.blend[0].logic && st.blend[0].logic_op != abi::PipeLogicOp::kCopy)
        key.logicop = true, key.logicop_func = static_cast<uint8_t>(st.blend[0].logic_op);
    key.flat_colors = (st.rs.flags & abi::kPipeRsFlatShade) != 0;
    key.two_side = (st.rs.flags & abi::kPipeRsTwoSide) != 0;
    key.point_smooth = (st.rs.flags & abi::kPipeRsPointSmooth) && prim == PipePrim::kPoints;
    key.ucp_enables = static_cast<uint8_t>(st.rs.clip_mask);
    // discarding programs store depth and stencil themselves
    if (fs.kills || key.ucp_enables) {
        const bool depth = st.zs.valid(), stencil = depth && P::fmt_has_stencil(st.zs.fmt);
        key.late_depth = depth && st.ds.depth_test && st.ds.depth_write;
        key.late_stencil = stencil && st.ds.stencil && (stencil_writes(st.ds.front) || stencil_writes(st.ds.back));
    }
}

Variant* fs_variant(Gr3d& g, const P::State& st, ShaderObj& fs, PipePrim prim, const char** why) {
    fp::Key key;
    build_key(st, *obj(st.vs), fs, prim, key);
    for (size_t i = 0; i < fs.variants.size(); ++i)
        if (fs.variants[i]->key == key) return fs.variants[i];
    if (!st.fs_ir) return *why = "no fragment IR", nullptr;
    Variant* v = usr::make<Variant>();
    if (!v) return *why = "out of memory", nullptr;
    v->key = key, v->id = new_id(g);
    v->ok = fp::compile(*st.fs_ir, key, v->prog, &v->why);
    if (!fs.variants.push(v)) {
        usr::destroy(v);
        return *why = "out of memory", nullptr;
    }
    return v;
}

void sync_before_2d(Gr3d& g) {
    if (!g.pending3d) return;
    g.pending3d = false;
    Job& j = g.job;
    (void)job_submit(j);
    Device& d = g.drv->dev;
    const uint32_t f3 = d.gr3d.fence;
    if (syncpt_passed(syncpt_read(d.host, d.gr3d.syncpt), f3)) return;
    (void)gr2d_flush(*g.drv);
    Stream s;
    uint32_t fence = 0;
    if (!stream_begin(d, s, 8)) {
        (void)wait_fence(d, d.gr3d, f3);
        return;
    }
    s.push(op::setclass(kClassHost1x, kHostWaitSyncpt, 1));
    s.push(wait_syncpt(d.gr3d.syncpt, f3));
    s.push(op::setclass(kClassGr2d));
    (void)stream_submit(d, d.gr2d, kClassGr2d, s, fence);
}

void sync_before_3d(Gr3d& g) {
    if (!g.pending2d) return;
    g.pending2d = false;
    Device& d = g.drv->dev;
    const uint32_t f2 = gr2d_flush(*g.drv);
    if (!syncpt_passed(syncpt_read(d.host, d.gr2d.syncpt), f2)) job_wait(g.job, d.gr2d.syncpt, f2);
}

bool idle(Gr3d& g) {
    const bool ok = job_idle(g.job);
    g.pending3d = false;
    const bool ok2 = gr2d_idle(*g.drv);
    g.pending2d = false;
    return ok && ok2;
}

bool draw_supported(Gr3d& g, const P::State& st, const P::Draw& d, const char** why, uint32_t& val) {
    (void)g;
    val = FbDev::kPipeNoReasonVal;
    ShaderObj* vs = obj(st.vs);
    ShaderObj* fs = obj(st.fs);
    if (!vs || !fs || vs->stage != S::Stage::kVertex || fs->stage != S::Stage::kFragment) return *why = "shaders", false;
    if (st.gs || st.tcs || st.tes || st.ff) return *why = "stage", false;
    if (!vs->ok) return *why = vs->why ? vs->why : "vertex program", false;
    if (st.so.nbuf || (st.rs.flags & abi::kPipeRsDiscard)) return *why = "stream output", false;
    if (st.views > 1) return *why = "viewports", false;
    if (st.rs.flags & (abi::kPipeRsLineStipple | abi::kPipeRsPolyStipple)) return *why = "stipple", false;
    if (st.rs.flags & abi::kPipeRsLineSmooth) return *why = "smooth lines", false;
    if (target_samples(st) > 1) return *why = "multisample", false;
    if (st.gfx_stores) return *why = "storage", false;
    if (st.ds.bounds) return *why = "depth bounds", false;
    if (d.prim > PipePrim::kPolygon) return *why = "primitive", val = static_cast<uint32_t>(d.prim), false;
    // clip distances: the program discards on the exported distances
    if (st.rs.clip_mask) {
        bool exported = false;
        for (size_t e = 0; e < vs->vp.exports.size(); ++e) exported |= vs->vp.exports[e].sem == S::Sem::kClipDist;
        if (!exported || st.rs.clip_mask > 0xffu) return *why = "clip planes", false;
    }
    // the program applies logic ops to 8 bit unorm targets; float targets ignore them (GL 4.6 "Logical Operation")
    const bool logic = st.blend[0].logic && st.blend[0].logic_op != abi::PipeLogicOp::kCopy;
    for (uint32_t i = 0; i < st.ncolor; ++i) {
        const P::Blend& b = st.blend[i];
        if (logic && st.color[i].valid() && !logic_target(st.color[i].fmt)) return *why = "logic op format", false;
        if (b.dual_source()) return *why = "dual source blend", false;
    }
    if (tri_prim(d.prim)) {
        const int fill = unfilled_mode(st.rs);
        const bool any_unfilled = st.rs.poly_front != abi::PipePolyMode::kFill || st.rs.poly_back != abi::PipePolyMode::kFill;
        if (any_unfilled && st.rs.cull != abi::PipeCull::kFrontAndBack) {
            if (fill < 0 || st.rs.cull != abi::PipeCull::kNone) return *why = "polygon modes", false;
            if (fill != static_cast<int>(abi::PipePolyMode::kFill) && (st.rs.flags & abi::kPipeRsFlatShade))
                return *why = "flat unfilled polygons", false;
        }
    }
    for (uint32_t i = 0; i < st.nattrib; ++i) {
        uint32_t t, c;
        if (st.attrib[i].location < vp::kAttribs && (vs->vp.attribs >> st.attrib[i].location & 1u) &&
            !attrib_format(st.attrib[i].fmt, t, c))
            return *why = "attribute format", val = static_cast<uint32_t>(st.attrib[i].fmt), false;
        if (st.vb[st.attrib[i].slot].stride > kMaxAttribStride) return *why = "attribute stride", false;
    }
    for (uint32_t u = fp::kNumSamplers; u < P::kMaxUnits; ++u)
        if (st.tex[1][u].bound()) return *why = "texture unit", val = u, false;
    for (uint32_t u = 0; u < P::kMaxUnits; ++u)
        if (st.tex[0][u].bound()) return *why = "vertex texture", false;
    for (uint32_t u = 0; u < fp::kNumSamplers; ++u) {
        const P::TexBinding& b = st.tex[1][u];
        if (!b.bound()) continue;
        TexFmt tf;
        if (!b.tex.driver_layout || !tex_format(b.tex.fmt, tf)) return *why = "texture format", val = u, false;
        if (b.tex.first_layer || b.tex.layers || b.samp.unnormalized || b.tex.stencil) return *why = "texture view", false;
        for (uint32_t a = 0; a < 2; ++a)
            if (b.samp.wrap[a] == abi::PipeWrap::kMirrorClampToEdge) return *why = "mirror clamp", false;
    }
    return true;
}

bool draw(Gr3d& g, P::State& st, const P::Draw& d, const char** why) {
    uint32_t val = 0;
    if (!d.supported && !draw_supported(g, st, d, why, val)) return false;
    if (!d.count || !d.instances) return true;
    // both faces culled: no triangle is drawn
    const bool tris = tri_prim(d.prim);
    if (tris && st.rs.cull == abi::PipeCull::kFrontAndBack) return true;
    DrawCtx c;
    c.st = &st;
    c.vs = obj(st.vs);
    c.fs = fs_variant(g, st, *obj(st.fs), d.prim, why);
    c.base_instance = d.base_instance;
    if (!c.fs) return false;
    if (!c.fs->ok) return *why = c.fs->why ? c.fs->why : "fragment program", false;
    if (!targets_setup(g, st, c, why) || !texture_setup(g, st, c, why)) return false;
    link(c.fs->prog, c.vs->vp, c.fs->key.flat_colors, c.link);
    if (c.link.overflow) return *why = "linker", false;
    const int fill = unfilled_mode(st.rs);
    c.unfilled = tris && fill != static_cast<int>(abi::PipePolyMode::kFill) && fill >= 0;
    c.prim_class = d.prim == PipePrim::kPoints ? 0u : line_prim(d.prim) ? 1u : 2u;
    c.cull = tris && !c.unfilled ? cull_bits(st.rs) : kCullNone;
    // FragCoord rows of the bound targets
    const P::CoordRows rows = P::coord_rows(st.rs.flags, st.rs.coord_row, c.fb_h);
    c.consts.frag_y[0] = rows.scale, c.consts.frag_y[1] = rows.offset + 0.5f * rows.scale;
    for (uint32_t k = 0; k < 4; ++k) c.consts.blend[k] = st.blend_color[k];
    c.consts.cb = cbuf_cpu(st.cb[1][0], c.consts.cb_bytes);
    if (c.fs->prog.spill_rows && !g.spill[0].valid()) {
        Device& dev = g.drv->dev;
        for (uint32_t u = 0; u < 2; ++u)
            if (!bo_alloc(dev, kSpillPitch * kSpillRows, g.spill[u])) return *why = "spill buffer", false;
        g.job.rt_set = false;
    }

    // indices: the hardware's, or a converted list
    Source src;
    src.first = d.first;
    if (d.indexed) {
        if (!st.ib.index_bytes) return *why = "index buffer", false;
        src.size = st.ib.index_bytes;
        src.idx = g.drv->cpu(st.ib.mem.vram) + uint64_t{d.first} * src.size;
        src.restart = st.ib.restart, src.restart_index = st.ib.restart_index;
    }
    const bool last = !(st.rs.flags & abi::kPipeRsFlatFirst);
    uint32_t prim = hw_prim(d.prim);
    bool restart_used = false;
    if (src.size && src.restart)
        for (uint32_t i = 0; i < d.count && !restart_used; ++i) restart_used = src.is_restart(i);
    const bool conv = prim == ~0u || c.unfilled || restart_used ||
                      ((prim == kPrimLineLoop || prim == kPrimTriangleFan) && d.count > kMaxDrawCount);
    uint32_t min = 0, max = 0;
    if (src.size) {
        min = ~0u;
        for (uint32_t i = 0; i < d.count; ++i) {
            if (src.is_restart(i)) continue;
            const uint32_t v = src.at(i);
            min = v < min ? v : min, max = v > max ? v : max;
        }
        if (min > max) return true;
    }
    const bool rebase = src.size && (d.base_vertex < 0 || conv);
    if (rebase && int64_t{d.base_vertex} + min < 0) return *why = "negative index", false;

    Converted cv;
    uint32_t out_size = src.size, out_mode = src.size == 1 ? kIndexU8 : src.size == 2 ? kIndexU16 : src.size ? kIndexU32 : kIndexNone;
    uint32_t total = d.count;
    int64_t voff = src.size ? d.base_vertex : d.first;
    if (conv) {
        if (!convert(src, d.prim, d.count, last, c.unfilled ? fill : 0, &st.edge, *g.drv, cv)) return *why = "out of memory", false;
        if (cv.idx.empty()) return true;
        prim = cv.prim, total = static_cast<uint32_t>(cv.idx.size());
        const uint32_t lo = src.size ? min : d.first;
        uint32_t hi = 0;
        for (size_t i = 0; i < cv.idx.size(); ++i) hi = cv.idx[i] > hi ? cv.idx[i] : hi;
        out_size = hi - lo > 0xffffu ? 4u : 2u, out_mode = out_size == 4 ? kIndexU32 : kIndexU16;
        voff = (src.size ? int64_t{d.base_vertex} : 0) + lo;
        for (size_t i = 0; i < cv.idx.size(); ++i) cv.idx[i] -= lo;
    } else if (rebase) {
        if (!cv.idx.resize(d.count)) return *why = "out of memory", false;
        for (uint32_t i = 0; i < d.count; ++i) cv.idx[i] = src.at(i) - min;
        out_size = max - min > 0xffffu ? 4u : 2u, out_mode = out_size == 4 ? kIndexU32 : kIndexU16;
        voff = int64_t{d.base_vertex} + min;
    }
    const bool upload = conv || rebase;

    Job& j = g.job;
    Device& dev = g.drv->dev;
    const uint32_t words = state_words(c) + kPieceWords;
    uint32_t index_iova = src.size ? g.drv->iova(st.ib.mem.vram + uint64_t{d.first} * src.size) : 0u;
    bool ok = true;
    auto start_job = [&]() -> bool {
        if (!job_room(j, words)) return false;
        g.pending3d = true;
        sync_before_3d(g);
        return true;
    };
    if (rt_changed(j, c)) (void)job_submit(j);
    if (!start_job()) return *why = "command stream", false;
    uint32_t serial = j.serial;
    if (upload) {
        uint8_t* cpu = nullptr;
        const uint32_t bytes = total * out_size;
        if (!j.arena.alloc(dev, dev.gr3d, bytes, 64, cpu, index_iova)) return *why = "index memory", false;
        for (uint32_t i = 0; i < total; ++i)
            for (uint32_t b = 0; b < out_size; ++b) cpu[i * out_size + b] = static_cast<uint8_t>(cv.idx[i] >> (8u * b));
    }
    for (uint32_t inst = 0; inst < d.instances && ok; ++inst) {
        bool state = false;
        ok = split(prim, total, [&](uint32_t at, uint32_t n) {
            const int64_t vo = out_mode == kIndexNone ? voff + at : voff;
            // non-indexed pieces move the attribute pointers to their first vertex
            const bool emit = !state || out_mode == kIndexNone;
            const uint32_t need = emit ? words : kPieceWords;
            if (!j.open || j.s.room() < need + 8u || j.draws >= kMaxJobDraws) {
                if (!start_job()) return false;
                if (upload) j.arena.hold(index_iova);
            }
            if (emit || j.serial != serial) {
                if (!emit_state(g, j, c, vo, inst)) return false;
                state = true, serial = j.serial;
            }
            if (out_mode != kIndexNone) job_reg(j, kIndexPtr, index_iova + at * out_size);
            job_reg(j, kDrawParams, draw_params(out_mode, last, prim));
            job_sync(j, kCondRdDone);
            job_reg(j, kDrawPrimitives, draw_primitives(n));
            job_reg(j, kTexCacheCtl, 2);
            job_sync(j, kCondOpDone);
            ++j.draws;
            return !j.s.overflow;
        });
    }
    if (!ok) {
        *why = "command stream";
        return false;
    }
    return true;
}

} // namespace fb::tegra::gr3d
