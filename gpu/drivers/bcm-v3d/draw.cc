// Broadcom V3D draws: shader variants, uniform streams, vertex records and draw packets
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/bcm-v3d/draw.h"
#include "common/klog.h"
#include "core/mem.h"
#include "drivers/bcm-v3d/pipe.h"
#include "drivers/bcm-v3d/qpu.h"
#include "drivers/bcm-v3d/query.h"
#include "drivers/bcm-v3d/records.h"
#include "drivers/bcm-v3d/state.h"
#include "drivers/bcm-v3d/texture.h"

// Draw setup after Mesa src/gallium/drivers/v3d/v3dx_draw.c (shader state, attributes, draw packets) and
// v3d_uniforms.c (uniform streams); Broadcom published no manual of V3D 4.x/7.x.
namespace fb::v3d {

namespace P = gpu::pipe;
namespace S = gpu::shader;

namespace {

constexpr uint32_t kStageVs = 0, kStageFs = 1;
constexpr uint32_t kCodeSlack = 64; // past the last instruction: prefetch reach unknown (open question)

uint32_t fbits(float f) { return __builtin_bit_cast(uint32_t, f); }
uint32_t max1(uint32_t v, uint32_t s) { return (v >> s) ? (v >> s) : 1u; }
ShaderObj* obj(P::Shader* s) { return reinterpret_cast<ShaderObj*>(s); }

void log_fail(Device& d, const char* what, const char* why) {
    usr::KlogLine(*d.ring).s("bcm-v3d: ").s(what).s(": ").s(why ? why : "failed");
}

bool upload(Device& d, Variant& v) {
    const uint32_t words = static_cast<uint32_t>(v.prog.code.size());
    if (!words || !bo_alloc(d, words * 8u + kCodeSlack, v.code)) return false;
    uint64_t* dst = reinterpret_cast<uint64_t*>(v.code.cpu);
    for (uint32_t i = 0; i < words; ++i) qpu::store(dst + i, v.prog.code[i]);
    __builtin_memset(v.code.cpu + words * 8u, 0, kCodeSlack);
    return true;
}

void free_variant(Device& d, Variant* v) {
    if (!v) return;
    if (v->code.cpu) bo_free(d, v->code);
    gpu::destroy(v);
}

Variant* fs_variant(Device& d, ShaderObj& o, const S::Module& ir, const FsKey& k) {
    for (Variant* v : o.variants)
        if (!v->coord && !__builtin_memcmp(&v->fs, &k, sizeof k)) return v;
    Variant* v = gpu::make<Variant>();
    if (!v) return nullptr;
    __builtin_memcpy(static_cast<void*>(&v->fs), &k, sizeof k);
    const char* why = nullptr;
    if (!compile_fs(d.ver(), ir, k, v->prog, &why) || !upload(d, *v) || !o.variants.push(v)) {
        log_fail(d, "fragment shader", why);
        free_variant(d, v);
        return nullptr;
    }
    return v;
}

bool same_varyings(const Variant& v, const VsKey& k) {
    if (v.varyings.size() != k.num_varyings) return false;
    for (uint32_t i = 0; i < k.num_varyings; ++i) {
        const VaryingSlot &a = v.varyings[i], &b = k.varyings[i];
        if (a.sem != b.sem || a.index != b.index || a.comp != b.comp) return false;
    }
    return true;
}

Variant* vs_variant(Device& d, ShaderObj& o, const S::Module& ir, const VsKey& k, bool coord) {
    for (Variant* v : o.variants) {
        if (v->coord != coord || v->swap_rb != k.swap_rb || v->tex16 != k.tex16 || v->point_size != k.point_size) continue;
        if (!same_varyings(*v, k)) continue;
        if (__builtin_memcmp(v->attr_size, k.attr_size, sizeof k.attr_size) || v->attr_int != k.attr_int) continue;
        return v;
    }
    Variant* v = gpu::make<Variant>();
    if (!v) return nullptr;
    v->coord = coord, v->swap_rb = k.swap_rb, v->tex16 = k.tex16, v->point_size = k.point_size;
    __builtin_memcpy(v->attr_size, k.attr_size, sizeof k.attr_size), v->attr_int = k.attr_int;
    const char* why = nullptr;
    if (!v->varyings.append(k.varyings, k.num_varyings) || !compile_vs(d.ver(), ir, k, coord, v->prog, &why) ||
        !upload(d, *v) || !o.variants.push(v)) {
        log_fail(d, coord ? "coordinate shader" : "vertex shader", why);
        free_variant(d, v);
        return nullptr;
    }
    return v;
}

// Per draw: records of the texture units the streams reference, made on first use
struct Units {
    uint32_t tex[P::kMaxUnits] = {}, samp[P::kMaxUnits] = {};
};

struct Ctx {
    FbDev* self;
    Device& d;
    Arena& a;
    const P::State& st;
    const Batch& b;
    uint32_t ver;
    Units units[2];
};

bool unit_records(Ctx& c, uint32_t stage, uint32_t unit, uint32_t& tex_rec, uint32_t& samp_rec) {
    if (unit >= P::kMaxUnits) return false;
    Units& u = c.units[stage];
    if (!u.tex[unit]) {
        const P::TexBinding& tb = c.st.tex[stage][unit];
        Layout l;
        tex::State ts;
        tex::Sampler ss;
        const bool native = tb.tex.driver_layout || (tb.tex.tiling == kColorTiling && tb.tex.levels == 1);
        if (!tb.bound() || !native || !tex_layout(c.ver, tb.tex, l)) return false;
        if (!tex_state(c.ver, tb.tex, l, gpu_addr(tb.tex.mem.vram), ts)) return false;
        batch_uses(tb.tex.mem.vram, tb.tex.mem.size);
        sampler(c.ver, tb.samp, tb.tex, ss);
        uint8_t* cpu = nullptr;
        uint32_t gpu = 0;
        if (!c.a.alloc(c.d, 64, 32, cpu, gpu)) return false;
        __builtin_memset(cpu, 0, 64);
        tex::texture_state(cpu, c.ver, ts);
        tex::sampler_state(cpu + 32, ss);
        u.tex[unit] = gpu, u.samp[unit] = gpu + 32;
    }
    tex_rec = u.tex[unit], samp_rec = u.samp[unit];
    return true;
}

// Constant buffer word or the buffer's GPU address; constants given as CPU data go to per-job memory
bool cbuf_word(Ctx& c, uint32_t stage, uint32_t binding, uint32_t off, uint32_t& out) {
    out = 0;
    if (binding >= P::kMaxCbufs) return false;
    const P::CBuf& cb = c.st.cb[stage][binding];
    const uint8_t* src = cb.cpu;
    uint64_t bytes = cb.cpu ? cb.bytes : cb.mem.size;
    if (!src && cb.mem.size) src = c.self->hw_sys_cpu(c.self, cb.mem.vram, cb.mem.size);
    if (src && off + 4 <= bytes) __builtin_memcpy(&out, src + off, 4);
    return true;
}

bool cbuf_addr(Ctx& c, uint32_t stage, uint32_t binding, uint32_t& out) {
    if (binding >= P::kMaxCbufs) return false;
    const P::CBuf& cb = c.st.cb[stage][binding];
    if (!cb.cpu && cb.mem.size) return batch_uses(cb.mem.vram, cb.mem.size), out = gpu_addr(cb.mem.vram), true;
    const uint32_t bytes = cb.bytes ? (cb.bytes + 15u) & ~15u : 16u;
    uint8_t* cpu = nullptr;
    if (!c.a.alloc(c.d, bytes, 16, cpu, out)) return false;
    __builtin_memset(cpu, 0, bytes);
    if (cb.cpu) __builtin_memcpy(cpu, cb.cpu, cb.bytes);
    return true;
}

bool uniforms(Ctx& c, const Program& p, uint32_t stage, uint32_t& addr) {
    const uint32_t n = static_cast<uint32_t>(p.uniforms.size());
    uint8_t* cpu = nullptr;
    if (!c.a.alloc(c.d, (n ? n : 1) * 4u, 16, cpu, addr)) return false;
    uint32_t* out = reinterpret_cast<uint32_t*>(cpu);
    const float gran = c.ver >= 71 ? 64.0f : 256.0f;
    const P::Viewport& vp = c.st.vp;
    for (uint32_t i = 0; i < n; ++i) {
        const Uniform& u = p.uniforms[i];
        uint32_t v = u.value, t = 0, s = 0;
        const P::Texture& tx = c.st.tex[stage][u.a < P::kMaxUnits ? u.a : 0].tex;
        switch (u.kind) {
        case UniformKind::kConstant: break;
        case UniformKind::kCbufWord: if (!cbuf_word(c, stage, u.a, u.b, v)) return false; break;
        case UniformKind::kCbufAddr: if (!cbuf_addr(c, stage, u.a, v)) return false; break;
        case UniformKind::kTexConfigP0: if (!unit_records(c, stage, u.a, t, s)) return false; v = t | u.value; break;
        case UniformKind::kTexConfigP1: if (!unit_records(c, stage, u.a, t, s)) return false; v = s | u.value; break;
        case UniformKind::kTexWidth: v = max1(tx.width, tx.base_level); break;
        case UniformKind::kTexHeight: v = max1(tx.height, tx.base_level); break;
        case UniformKind::kTexDepth: v = max1(tx.depth, tx.base_level); break;
        case UniformKind::kTexLayers:
            v = P::view_layers(tx);
            if (tx.target == abi::PipeTexTarget::kCubeArray) v /= 6;
            break;
        case UniformKind::kTexLevels: {
            const uint32_t top = tx.levels - 1 < tx.max_level ? tx.levels - 1 : tx.max_level;
            v = top >= tx.base_level ? top - tx.base_level + 1 : 1;
            break;
        }
        case UniformKind::kViewportXScale: v = fbits(vp.w * 0.5f * gran); break;
        case UniformKind::kViewportYScale: v = fbits(vp.h * 0.5f * gran); break;
        case UniformKind::kViewportZScale: { float o; v = fbits(viewport_z(c.st, o)); break; }
        case UniformKind::kViewportZOffset: { float o; viewport_z(c.st, o); v = fbits(o); break; }
        case UniformKind::kFragCoordYScale:
        case UniformKind::kFragCoordYOffset: {
            const P::CoordRows r = P::coord_rows(c.st.rs.flags, c.st.rs.coord_row, c.b.frame.height);
            v = fbits(u.kind == UniformKind::kFragCoordYScale ? r.scale : r.offset);
            break;
        }
        default: return false;
        }
        out[i] = v;
    }
    return true;
}

uint8_t tex16_units(const P::State& st, uint32_t stage) {
    uint8_t m = 0;
    for (uint32_t i = 0; i < 8; ++i) {
        const P::TexBinding& tb = st.tex[stage][i];
        if (tb.bound() && tex::view_format(tb.tex.fmt, tb.tex.stencil).return_bits == 16) m |= static_cast<uint8_t>(1u << i);
    }
    return m;
}

RtWrite rt_write(abi::PipeFmt f) {
    const RtFormat r = rt_format(f);
    return r.type == k32F || r.num == kSint || r.num == kUint ? RtWrite::kF32 : RtWrite::kF16;
}

// Mesa's reduced primitive: polygon modes keep the facing of their triangles
bool lines_or_points(abi::PipePrim p) {
    using abi::PipePrim;
    return p == PipePrim::kPoints || p == PipePrim::kLines || p == PipePrim::kLineLoop || p == PipePrim::kLineStrip;
}

// The attributes in location order, as the vertex fetch hands them to the coordinate and vertex shaders
struct Attrs {
    rec::Attr r[kMaxVsAttribs];
    bool bound[kMaxVsAttribs] = {};
    uint32_t n = 0; // records: locations 0 .. highest read one
};

bool attr_formats(const P::State& st, VsKey& k, Attrs& at) {
    for (uint32_t i = 0; i < st.nattrib; ++i) {
        const P::Attrib& a = st.attrib[i];
        if (a.location >= kMaxVsAttribs || a.slot >= P::kMaxVertexBuffers) return false;
        rec::Attr& r = at.r[a.location];
        if (!rec::attr_format(a.fmt, r)) return false;
        const P::VertexBuffer& vb = st.vb[a.slot];
        const P::FmtInfo& fi = P::fmt_info(a.fmt);
        r.addr = gpu_addr(vb.mem.vram + a.offset), r.stride = vb.stride, r.divisor = vb.divisor;
        batch_uses(vb.mem.vram, vb.mem.size);
        const uint64_t elem = fi.bytes, size = vb.mem.size;
        r.max_index = size >= a.offset + elem ? (vb.stride ? static_cast<uint32_t>((size - a.offset - elem) / vb.stride) : 0) : 0;
        at.bound[a.location] = true;
        k.attr_size[a.location] = static_cast<uint8_t>(r.size);
        if (r.as_int) k.attr_int |= static_cast<uint16_t>(1u << a.location);
        if (fi.bgra) k.swap_rb |= 1u << a.location;
    }
    return true;
}

// Locations without a bound attribute read their constant value; locations nobody reads point at it too
bool attr_records(Ctx& c, const Program& cs, const Program& vs, Attrs& at, uint8_t* out, uint32_t& count) {
    uint32_t last = 0;
    bool any = false;
    for (uint32_t l = 0; l < kMaxVsAttribs; ++l)
        if (vs.vattr_sizes[l]) last = l, any = true;
    uint8_t* consts = nullptr;
    uint32_t consts_gpu = 0;
    if (!c.a.alloc(c.d, kMaxVsAttribs * 16u, 16, consts, consts_gpu)) return false;
    __builtin_memcpy(consts, c.st.attrib_value, kMaxVsAttribs * 16u);
    const bool builtins = cs.uses_vid || cs.uses_iid || cs.uses_biid;
    bool cs_any = false;
    count = any ? last + 1 : 1;
    for (uint32_t l = 0; l < count; ++l) {
        rec::Attr r = at.r[l];
        if (!at.bound[l] || !any) {
            r = rec::Attr{};
            r.addr = consts_gpu + 16u * l, r.size = 4, r.type = rec::kFloat; // float fetch copies the bits
        }
        r.cs_reads = any ? cs.vattr_sizes[l] : 1, r.vs_reads = any ? vs.vattr_sizes[l] : 1;
        cs_any |= r.cs_reads != 0;
        // GFXH-1602: attribute 0 active when the coordinate shader reads builtins; GFXH-930: one read by both
        if (l == 0 && builtins && !cs_any) r.cs_reads = 1, cs_any = true;
        else if (l == count - 1 && !cs_any) r.cs_reads = 1, cs_any = true;
        rec::attr(out + l * rec::kAttrBytes, r);
    }
    return true;
}

// Flat shading, noperspective and centroid flags of the fragment shader inputs, 24 per packet
void varying_flags(ClStream& s, uint32_t ver, const P::State& st, const Program& fs) {
    const uint32_t n = static_cast<uint32_t>(fs.fs_inputs.size());
    const bool flat_colors = st.rs.flags & abi::kPipeRsFlatShade;
    struct Kind {
        cl::Op set, zero;
    };
    const Kind kinds[3] = {{cl::kFlatShadeFlags, cl::kZeroAllFlatShadeFlags},
                           {cl::kNoperspectiveFlags, cl::kZeroAllNoperspectiveFlags},
                           {cl::kCentroidFlags, cl::kZeroAllCentroidFlags}};
    for (uint32_t k = 0; k < 3; ++k) {
        bool emitted = false;
        for (uint32_t base = 0; base < n; base += 24) {
            uint32_t flags = 0;
            for (uint32_t i = base; i < n && i < base + 24; ++i) {
                const VaryingSlot& v = fs.fs_inputs[i];
                const bool color = v.sem == S::Sem::kColor || v.sem == S::Sem::kBackColor;
                const bool on = k == 0 ? v.interp == S::Interp::kFlat || (flat_colors && color)
                              : k == 1 ? v.interp == S::Interp::kNoPerspective : v.centroid;
                if (on) flags |= 1u << (i - base);
            }
            if (!flags) continue;
            // Mesa emit_varying_flags: the first packet zeroes the others, later ones leave them
            const uint32_t lower = emitted || base == 0 ? 0u : 1u, higher = emitted ? 0u : 1u;
            cl::varying_flags(s.w(), ver, kinds[k].set, base / 24, lower, higher, flags);
            emitted = true;
        }
        if (!emitted) s.w().emit(ver, kinds[k].zero);
    }
}

void stage_of(rec::Stage& s, const Variant& v, uint32_t uniforms, uint32_t ver) {
    const Program& p = v.prog;
    s.code = v.code.gpu, s.uniforms = uniforms;
    s.four_thread = p.threads == 4, s.start_final = p.single_seg, s.nans = ver < 71;
    s.out_seg = p.vpm_output_size;
    s.in_seg = ver < 71 && !p.separate_segments ? 1u : p.vpm_input_size;
    s.separate_vpm = p.separate_segments;
    s.min_in = 1, s.min_out = 0;
    s.vertex_id = p.uses_vid, s.instance_id = p.uses_iid, s.base_instance = p.uses_biid;
}

uint32_t index_type(uint32_t bytes) { return bytes == 1 ? 0u : bytes == 2 ? 1u : 2u; }

bool supported(const P::State& st, const P::Draw& dr, uint32_t ver) {
    uint32_t prim = 0;
    if (!st.vs || !st.fs || !st.vs_ir || !st.fs_ir || st.gs || st.tcs || st.ff) return false;
    if (!prim_of(dr.prim, prim) || !state_supported(ver, st)) return false;
    if (st.so.nbuf || st.count_prims || st.count_stats || st.gfx_stores) return false;
    if (P::target_samples(st) != 1) return false;
    if (dr.indexed) {
        const uint32_t ib = st.ib.index_bytes;
        if (ib != 1 && ib != 2 && ib != 4) return false;
    }
    return true;
}

uint32_t all_ones(uint32_t bytes) { return bytes == 4 ? 0xffffffffu : (1u << (8 * bytes)) - 1u; }

uint32_t index_at(const uint8_t* p, uint32_t bytes, uint32_t i) {
    if (bytes == 1) return p[i];
    uint32_t v = 0;
    __builtin_memcpy(&v, p + i * bytes, bytes); // little endian, as the GPU reads them
    return v;
}

// The hardware restarts on the all-ones index of the index size only (Mesa v3d_draw_vbo): other restart indices
// become all-ones in a copy, of the next wider size when all-ones is a vertex of the draw
struct Indices {
    uint32_t addr = 0, size = 0, first = 0, bytes = 0;
    bool restart = false;
};

bool indices(FbDev* self, Arena& a, const P::IndexBuffer& ib, const P::Draw& dr, Indices& out) {
    const uint32_t n = ib.index_bytes;
    out = {gpu_addr(ib.mem.vram), static_cast<uint32_t>(ib.mem.size), dr.first * n, n, ib.restart};
    const uint32_t ones = all_ones(n);
    if (!ib.restart || ib.restart_index == ones) return true;
    out.restart = ib.restart_index < ones;
    if (!out.restart) return true; // no index matches
    if (uint64_t{dr.first + dr.count} * n > ib.mem.size) return false;
    // The GPU writes no buffers in the draws it takes: the indices are those of the client
    const uint8_t* src = self->hw_sys_cpu(self, ib.mem.vram + uint64_t{dr.first} * n, uint64_t{dr.count} * n);
    if (!src) return false;
    uint32_t w = n;
    for (uint32_t i = 0; i < dr.count && w == n; ++i)
        if (index_at(src, n, i) == ones) w = n * 2;
    if (w > 4) return false; // vertex 0xffffffff next to another restart index: no wider type
    const uint32_t wide = all_ones(w);
    uint8_t* cpu = nullptr;
    uint32_t gpu = 0;
    if (!a.alloc(*g_pipe.dev, dr.count * w, 4, cpu, gpu)) return false;
    for (uint32_t i = 0; i < dr.count; ++i) {
        const uint32_t v = index_at(src, n, i);
        const uint32_t o = v == ib.restart_index ? wide : v;
        __builtin_memcpy(cpu + i * w, &o, w);
    }
    out = {gpu, dr.count * w, 0, w, true};
    return true;
}

// Vertex attributes the records can fetch, as attr_formats() needs them for the draw
bool attrs_fetchable(const P::State& st) {
    for (uint32_t i = 0; i < st.nattrib; ++i) {
        const P::Attrib& a = st.attrib[i];
        rec::Attr r;
        if (a.location >= kMaxVsAttribs || a.slot >= P::kMaxVertexBuffers || !rec::attr_format(a.fmt, r)) return false;
    }
    return true;
}

bool draw_supported(FbDev* self, const P::State& st, const P::Draw& dr) {
    display_sync(self);
    return supported(st, dr, g_pipe.dev->ver()) && state_reachable(st, dr.indexed) && attrs_fetchable(st);
}

bool draw(FbDev* self, P::State& st, const P::Draw& dr) {
    Device& d = *g_pipe.dev;
    const uint32_t ver = d.ver();
    display_sync(self);
    if (!supported(st, dr, ver) || !state_reachable(st, dr.indexed)) return false;
    if (!dr.count || !dr.instances) return true;
    Batch& b = g_pipe.batch;
    Arena& a = g_pipe.arena;
    if (!batch_use(d, g_pipe.queue, a, b, st)) return false;
    Indices ix;
    if (dr.indexed && !indices(self, a, st.ib, dr, ix)) return false;

    FsKey fk;
    __builtin_memset(static_cast<void*>(&fk), 0, sizeof fk); // memcmp keys: padding zeroed too
    for (uint32_t i = 0; i < b.rts; ++i)
        if (b.color_key[i].addr) fk.rt[i] = rt_write(b.color_key[i].fmt);
    fk.tex16 = tex16_units(st, kStageFs);
    fk.is_points = dr.prim == abi::PipePrim::kPoints;
    fk.is_lines = !fk.is_points && lines_or_points(dr.prim);
    fk.point_coord_upper_left = !(st.rs.flags & abi::kPipeRsPointSpriteLowerLeft);
    fk.two_side = st.rs.flags & abi::kPipeRsTwoSide;
    fk.clamp_color = st.rs.flags & abi::kPipeRsClampFragColor;
    Variant* fv = fs_variant(d, *obj(st.fs), *st.fs_ir, fk);
    if (!fv) return false;

    VsKey vk;
    Attrs at;
    if (!attr_formats(st, vk, at)) return false;
    vk.tex16 = tex16_units(st, kStageVs);
    vk.point_size = fk.is_points && (st.rs.flags & abi::kPipeRsProgPointSize);
    VsKey ck = vk;
    vk.varyings = fv->prog.fs_inputs.data(), vk.num_varyings = static_cast<uint32_t>(fv->prog.fs_inputs.size());
    Variant* vv = vs_variant(d, *obj(st.vs), *st.vs_ir, vk, false);
    Variant* cv = vv ? vs_variant(d, *obj(st.vs), *st.vs_ir, ck, true) : nullptr;
    if (!cv) return false;
    const uint32_t vcm_bin = vcm_cache_size(d.id.vpm_bytes, cv->prog.vpm_input_size, cv->prog.vpm_output_size);
    const uint32_t vcm = vcm_cache_size(d.id.vpm_bytes, vv->prog.vpm_input_size, vv->prog.vpm_output_size);
    if (!vcm_bin || !vcm) return log_fail(d, "vertex shader", "VPM segments too large"), false;

    Ctx c{self, d, a, st, b, ver, {}};
    uint32_t fs_u = 0, vs_u = 0, cs_u = 0;
    if (!uniforms(c, fv->prog, kStageFs, fs_u) || !uniforms(c, vv->prog, kStageVs, vs_u) ||
        !uniforms(c, cv->prog, kStageVs, cs_u))
        return false;

    // Shader state record with the attribute records behind it
    uint8_t* cpu = nullptr;
    uint32_t rec_gpu = 0;
    const uint32_t rec_bytes = (rec::shader_state_bytes(ver) + kMaxVsAttribs * rec::kAttrBytes + 15u) & ~15u;
    if (!a.alloc(d, rec_bytes + 256u, rec::kShaderStateAlign, cpu, rec_gpu)) return false;
    __builtin_memset(cpu, 0, rec_bytes + 256u);
    rec::ShaderState r;
    stage_of(r.fs, *fv, fs_u, ver), stage_of(r.vs, *vv, vs_u, ver), stage_of(r.cs, *cv, cs_u, ver);
    const Program& fp = fv->prog;
    r.point_size = vv->prog.point_size_in_vpm, r.clipping = true;
    r.fs_writes_z = fp.writes_z, r.no_early_z = fp.disable_ez, r.centre_w = fp.uses_center_w;
    r.prim_id = r.prim_id_varying = fp.uses_pid;
    r.scoreboard_first_thrsw = fp.lock_scoreboard_on_first_thrsw;
    r.no_implicit_varyings = !fp.uses_implicit_point_line_varyings;
    r.varyings = static_cast<uint32_t>(fp.fs_inputs.size());
    // 4.2 default attribute values: 16 vec4 (0, 0, 0, 1) behind the attribute records; the shaders build the
    // missing components themselves (VsKey::attr_size)
    const uint32_t defaults = rec_gpu + rec_bytes;
    for (uint32_t l = 0; l < kMaxVsAttribs; ++l) {
        const uint32_t one = vk.attr_int >> l & 1u ? 1u : fbits(1.0f);
        __builtin_memcpy(cpu + rec_bytes + 16u * l + 12u, &one, 4);
    }
    r.default_attrs = defaults;
    rec::shader_state(cpu, ver, r, rec::has_draw_index(ver, d.id.rev));
    uint32_t nattr = 0;
    if (!attr_records(c, cv->prog, vv->prog, at, cpu + rec::shader_state_bytes(ver), nattr)) return false;

    ClStream& s = b.bcl;
    DrawBounds bounds;
    const bool ez = batch_early_z(b, st, fp.writes_z || fp.disable_ez);
    if (!emit_state(s, ver, st, b, lines_or_points(dr.prim), ez, bounds)) return false;
    varying_flags(s, ver, st, fp);
    const uint32_t oq = st.count_samples ? g_pipe.oq_addr : 0;
    if (oq != b.oq) cl::occlusion_query_counter(s.w(), ver, oq), b.oq = oq;
    cl::vcm_cache_size(s.w(), ver, vcm_bin, vcm);
    cl::gl_shader_state(s.w(), ver, rec_gpu, nattr);

    uint32_t prim = 0;
    prim_of(dr.prim, prim);
    // Base vertex and instance apply to the next draw only (Mesa v3d_draw_vbo)
    if ((dr.indexed && dr.base_vertex) || dr.base_instance)
        cl::base_vertex_base_instance(s.w(), ver, dr.indexed ? static_cast<uint32_t>(dr.base_vertex) : 0u, dr.base_instance);
    if (dr.indexed) {
        cl::index_buffer_setup(s.w(), ver, ix.addr, ix.size);
        batch_uses(st.ib.mem.vram, st.ib.mem.size);
        if (dr.instances > 1)
            cl::indexed_instanced(s.w(), ver, prim, index_type(ix.bytes), dr.count, ix.restart, dr.instances, ix.first);
        else
            cl::indexed_prims(s.w(), ver, prim, index_type(ix.bytes), dr.count, ix.restart, ix.first);
    } else if (dr.instances > 1) {
        cl::vertex_array_instanced(s.w(), ver, prim, dr.count, dr.instances, dr.first);
    } else {
        cl::vertex_array_prims(s.w(), ver, prim, dr.count, dr.first);
    }
    if (!s.ok()) return false;
    targets_used(st);
    ++b.draws;
    return true;
}

P::Shader* shader_create(FbDev*, const S::Module& ir) {
    if (ir.stage != S::Stage::kVertex && ir.stage != S::Stage::kFragment) return nullptr;
    ShaderObj* o = gpu::make<ShaderObj>();
    if (!o) return nullptr;
    o->stage = ir.stage;
    return reinterpret_cast<P::Shader*>(o);
}

void shader_destroy(FbDev*, P::Shader* sh) {
    ShaderObj* o = obj(sh);
    if (!o) return;
    for (Variant* v : o->variants) free_variant(*g_pipe.dev, v);
    gpu::destroy(o);
}

void caps(FbDev*, abi::PipeCaps& c) {
    const Device& d = *g_pipe.dev;
    c.level = c.hw_level = static_cast<uint32_t>(abi::PipeLevel::kSm3);
    c.features = abi::kPipeFeatHw | abi::kPipeFeatVertexHw | abi::kPipeFeatFlowControl | abi::kPipeFeatVsTexture |
                 abi::kPipeFeatNpot | abi::kPipeFeatInstancing | abi::kPipeFeatIndepBlend | abi::kPipeFeatIndepEnable;
    // Mesa v3d_screen.c: 4096 on 4.2, 8192 on 7.1 (V3D_MAX_IMAGE_DIMENSION)
    c.max_tex_size = c.max_cube_size = d.ver() >= 71 ? 8192 : 4096;
    c.max_tex3d_size = 2048, c.max_layers = 2048;
    c.max_fs_units = c.max_vs_units = 16, c.max_targets = max_rts(d.ver()), c.max_attribs = kMaxVsAttribs;
    c.max_varyings = kMaxFsInputs / 4, c.max_cbuf_vec4s = 4096;
    c.max_vs_insts = c.max_fs_insts = c.max_temps = 0;
    c.max_point_size = fbits(512.0f), c.max_line_width = fbits(32.0f); // Mesa V3D_MAX_POINT_SIZE, V3D_MAX_LINE_WIDTH
    c.sample_counts = 1;
    c.samples_bits = 32;
}

} // namespace

void targets_used(const P::State& st) {
    for (uint32_t i = 0; i < st.ncolor; ++i) batch_uses(st.color[i].mem.vram, st.color[i].mem.size);
    batch_uses(st.zs.mem.vram, st.zs.mem.size);
}

bool draw_state(FbDev* self, P::State& st, const P::Draw& dr) { return draw(self, st, dr); }
P::Shader* shader_new(FbDev* self, const S::Module& ir) { return shader_create(self, ir); }
void shader_free(FbDev* self, P::Shader* sh) { shader_destroy(self, sh); }

void attach_draw(FbDev& fb) {
    fb.pipe_caps = caps;
    fb.pipe_fmt_caps = [](FbDev*, abi::PipeFmt f) { return fmt_caps(f); };
    fb.pipe_shader_create = shader_create, fb.pipe_shader_destroy = shader_destroy;
    fb.pipe_draw = draw, fb.pipe_draw_supported = draw_supported, fb.pipe_clear = clear_hook;
    attach_queries(fb);
    fb.pipe_blit = blit_hook;
}

} // namespace fb::v3d
