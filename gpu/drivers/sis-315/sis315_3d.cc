// SiS 315PRO fixed-function 3D: triangles of the shared T&L layer, clears, textures and blits of the pipe commands
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Stream layout of the vendor ICD as traced in mesa-remeber docs/sis315 (3D-NOTES, TRACE-NOTES) and its Mesa
// driver (sis315_stream.c, sis315_state.c, sis315_xtex.c).

#include "drivers/sis-315/sis315_internal.h"

namespace fb::sis315 {
namespace {

// --- Surfaces ---

struct Target {
    uint32_t off = 0, pitch = 0;
    PipeFmt fmt = PipeFmt::kNone;
};

// First pixel and pitch; a level of a texture in the driver layout has pitch 0
bool target(const FbDev* dev, const pipe::Surface& s, Target& t) {
    t.fmt = s.fmt, t.off = static_cast<uint32_t>(s.mem.vram), t.pitch = s.pitch;
    if (!s.pitch) {
        const Layout l(s.fmt, s.tex_width, s.tex_height);
        t.off += l.offset(s.level), t.pitch = l.pitch(s.level);
    }
    const bool ok = s.mem.vram + s.mem.size <= dev->vram_bytes && !(t.off & 15u) && !(t.pitch & 3u) && t.pitch / 4u <= 0xfffu &&
                    s.width <= kMaxTarget && s.height <= kMaxTarget && s.samples == 1 && s.layers == 1 && !s.tiling;
    return ok || pipe_decline(*dev, "target layout", s.width);
}

uint32_t z_code(PipeFmt f) { return f == PipeFmt::kZ24UnormS8Uint ? kZFmtZ24S8 : kZFmtZ16; }

// Colour and depth buffer registers; without a colour buffer the depth buffer stands in with no planes written
bool target_regs(const FbDev* dev, const pipe::Surface& color, const pipe::Surface& zs, Regs& r) {
    Target c, z;
    if (zs.valid()) {
        if (!depth_format(zs.fmt)) return pipe_decline(*dev, "depth format", static_cast<uint32_t>(zs.fmt));
        if (!target(dev, zs, z)) return false;
        r.set(kRZSet, kZSetBase | z_code(zs.fmt) << 20 | z.pitch / 4u), r.set(kRZAddr, z.off >> 2);
        c = z, c.fmt = zs.fmt == PipeFmt::kZ16Unorm ? PipeFmt::kB5G6R5Unorm : PipeFmt::kB8G8R8A8Unorm;
    } else {
        r.set(kRZSet, kZSetBase);
    }
    if (color.valid()) {
        if (!color_format(color.fmt)) return pipe_decline(*dev, "colour format", static_cast<uint32_t>(color.fmt));
        if (!target(dev, color, c)) return false;
    }
    r.set(kRDstSet, color_format(c.fmt) << 16 | c.pitch / 4u), r.set(kRDstAddr, c.off >> 1);
    return true;
}

void clip_regs(const pipe::Rect& c, Regs& r) {
    r.set(kRClipY, clip_range(c.y, c.y + c.h - 1u)), r.set(kRClipX, clip_range(c.x, c.x + c.w - 1u));
}

// --- Stream ---

// Sends what the card does not have yet
bool send_state(Sis315Dev& d, const Regs& to) {
    if (!q_room(d, 2u * kRegCount + 8u)) return false;
    Regs& has = d.pipe_regs;
    for (uint32_t i = 0; i < kRegCount; ++i) {
        if (!to.on[i] || (d.pipe_valid && has.on[i] && has.v[i] == to.v[i])) continue;
        q_reg(d, reg_addr(i), to.v[i]);
        has.v[i] = to.v[i], has.on[i] = true;
    }
    d.pipe_valid = true;
    d.en0 = to[kREn0], d.en1 = to[kREn1];
    return true;
}

// 3D work after 2D operations starts like a new primitive list (ICD clear: 968a0005, end of list, cache clear)
bool end_2d(Sis315Dev& d) {
    if (!d.after_2d) return true;
    if (!q_room(d, 2u * (kEndListCount + kCc8b00Count + 3u))) return false;
    q_end_list(d);
    return true;
}

void cache_clear(Sis315Dev& d) {
    q_reg(d, kEnable1, d.en1 | kCc8b04), q_reg(d, kEnable1, d.en1);
    for (uint32_t i = 0; i < kCc8b00Count; ++i) q_reg(d, kEnable0, d.en0 | kCc8b00);
    q_reg(d, kEnable0, d.en0);
}

constexpr uint32_t kCacheClearDwords = 2u * (kCc8b00Count + 3u), kEndDwords = 2u * kEndListCount + kCacheClearDwords + 2u;

// Vertices in bursts of whole triangles, each a list of its own; put(i) writes vertex i
template <typename Put> bool bursts(Sis315Dev& d, uint32_t verts, uint32_t vdw, uint32_t prim, Put&& put) {
    const uint32_t per = kBurstDwords / (3u * vdw) * 3u;
    for (uint32_t first = 0; first < verts;) {
        const uint32_t n = verts - first < per ? verts - first : per, dw = n * vdw;
        if (!q_room(d, dw + 6u + kEndDwords)) return false;
        q_reg(d, kPrim, prim); // each list starts with its primitive word (ICD, Mesa sis315_burst_next)
        q_even(d);
        q_put(d, kVertexData), q_put(d, pkt_len(dw));
        for (uint32_t i = 0; i < n; ++i) put(first + i);
        q_even(d);
        for (uint32_t i = 0; i < kEndListCount; ++i) q_reg(d, kEndList, 2);
        first += n, ++d.bursts;
    }
    cache_clear(d);
    return true;
}

// --- Clears ---

uint32_t pack_color(PipeFmt f, const float* c) {
    if (f != PipeFmt::kB5G6R5Unorm) return pack_constant(c);
    auto field = [c](uint32_t i, float max) { return static_cast<uint32_t>(fm::iround(fm::clamp(c[i], 0.0f, 1.0f) * max)); };
    return field(0, 31.0f) << 11 | field(1, 63.0f) << 5 | field(2, 31.0f);
}

// SiSClearRegion3D: a quad without tests, colour and depth/stencil through the masks
bool clear_quad(Sis315Dev& d, const pipe::Surface& color, uint32_t cmask, const pipe::Surface& zs, uint32_t zmask, const pipe::Rect& to,
                const pipe::Clear& c) {
    Regs r;
    if (!target_regs(&d.base, color, zs, r)) return false;
    const bool z = zmask != 0;
    const uint32_t en0 = z ? kEn0ZWrite | kEn0Stencil : 0u, en1 = kEn1Clear | (z && zmask != 0xffffffffu ? kEn1ZMask : 0u);
    if (!end_2d(d) || !q_room(d, 64u + 24u + kEndDwords)) return false;
    q_reg(d, kEnable0, en0), q_reg(d, kEnable1, en1);
    q_reg(d, kDstSet, kRopCopy << 24 | r[kRDstSet]), q_reg(d, kDstAddr, r[kRDstAddr]);
    if (z) q_reg(d, kZSet, r[kRZSet] | (d.pipe_regs[kRZSet] & 0x70000u)), q_reg(d, kZAddr, r[kRZAddr]);
    q_reg(d, kDstMask, color.valid() ? cmask : 0u);
    if (z) q_reg(d, kZMask, zmask), q_reg(d, kStencil, 0x07000000u | uint32_t{c.stencil} << 8 | 0xffu), q_reg(d, kStencilOp, 0x00222000u);
    q_reg(d, kClipY, clip_range(to.y, to.y + to.h - 1u)), q_reg(d, kClipX, clip_range(to.x, to.x + to.w - 1u));
    q_reg(d, kVtxMask, 0xf), q_reg(d, kVtxSlot0, 0x6210), q_reg(d, kPrim, kPrimClear), q_reg(d, kVtx8adc, 0x48), q_reg(d, kVtxStride, 4u << 20);
    d.en0 = en0, d.en1 = en1, d.pipe_valid = false;
    const float x0 = static_cast<float>(to.x), x1 = static_cast<float>(to.x + to.w), y0 = static_cast<float>(to.y), y1 = static_cast<float>(to.y + to.h);
    const float xy[6][2] = {{x1, y0}, {x0, y0}, {x0, y1}, {x1, y0}, {x1, y1}, {x0, y1}};
    const uint32_t argb = pack_constant(c.color);
    return bursts(d, 6, 4, kPrimClear, [&](uint32_t i) {
        q_put(d, fm::bits(xy[i][0])), q_put(d, fm::bits(xy[i][1])), q_put(d, fm::bits(fm::clamp(c.depth, 0.0f, 1.0f))), q_put(d, argb);
    });
}

bool fill_target(Sis315Dev& d, const pipe::Surface& s, const pipe::Rect& to, uint32_t px) {
    Target t;
    if (!target(&d.base, s, t)) return false;
    const Area a{t.off, t.pitch, to.x, to.y};
    return d.base.hw_fill_area(&d.base, a, to.w, to.h, pipe::fmt_info(s.fmt).bytes, px) || pipe_decline(d.base, "clear: 2D fill");
}

bool sis315_pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& c) {
    Sis315Dev& d = dev_of(self);
    const bool all = c.mask & abi::kPipeClearNoMasks;
    const pipe::Surface none{}, &color = st.ncolor && (c.mask & abi::kPipeClearColor) ? st.color[0] : none;
    pipe::Rect to;
    if (color.valid() && clip_rect(st, color.width, color.height, to)) {
        if (!color_format(color.fmt)) return pipe_decline(*self, "clear: colour format", static_cast<uint32_t>(color.fmt));
        const uint32_t cmask = color_mask(color.fmt, all ? 15u : st.blend[0].color_mask);
        const bool ok = cmask == 0xffffffffu ? fill_target(d, color, to, pack_color(color.fmt, c.color)) : !cmask || clear_quad(d, color, cmask, none, 0, to, c);
        if (!ok) return false;
    }
    const pipe::Surface& zs = st.zs;
    if (!(c.mask & (abi::kPipeClearDepth | abi::kPipeClearStencil)) || !zs.valid() || !clip_rect(st, zs.width, zs.height, to)) return true;
    const bool z = (c.mask & abi::kPipeClearDepth) && (all || st.ds.depth_write), z24 = zs.fmt == PipeFmt::kZ24UnormS8Uint;
    const uint32_t planes = z24 && (c.mask & abi::kPipeClearStencil) ? (all ? 255u : st.ds.front.writemask) : 0u;
    const float depth = fm::clamp(c.depth, 0.0f, 1.0f);
    if (!z24) return !z || fill_target(d, zs, to, static_cast<uint32_t>(depth * 65535.0f));
    const uint32_t zmask = (z ? 0x00ffffffu : 0u) | planes << 24;
    if (zmask == 0xffffffffu) return fill_target(d, zs, to, uint32_t{c.stencil} << 24 | z_e7m17(depth));
    return !zmask || clear_quad(d, none, 0, zs, zmask, to, c);
}

// --- Triangles ---

struct Draw {
    Regs regs;
    Stages stages;
    uint32_t vdw = 0;         // dwords per vertex
    bool spec = false;        // the specular slot: colour sum or fog factor
    int32_t stipple = -1;     // stage of the polygon stipple
    pipe::Rect clip;
    uint32_t height = 0;      // of the targets, for the stipple rows
};

void vertex_format(Draw& w) {
    uint32_t ids[16], n = 0;
    ids[n++] = kVcX, ids[n++] = kVcY, ids[n++] = kVcZ, ids[n++] = kVcRhw, ids[n++] = kVcDiffuse;
    if (w.spec) ids[n++] = kVcSpecular;
    const uint32_t stages = w.stages.n + (w.stipple >= 0 ? 1u : 0u);
    for (uint32_t s = 0; s < stages; ++s) ids[n++] = kVcS0 + 2u * s, ids[n++] = kVcT0 + 2u * s;
    uint32_t slot[2] = {};
    for (uint32_t i = 0; i < n; ++i) slot[i / 8] |= ids[i] << 4 * (i % 8);
    w.vdw = n;
    Regs& r = w.regs;
    r.set(kRPrim, kPrimTriangles), r.set(kR8adc, 0), r.set(kRVtxStride, n << 20), r.set(kRVtxMask, (1u << n) - 1u);
    r.set(kRVtxSlot0, slot[0]), r.set(kRVtxSlot1, slot[1]);
}

// False: nothing to draw, or with failed set nothing the hardware can do
bool prepare(Sis315Dev& d, const pipe::State& st, const tnl::Batch& b, Draw& w, bool& failed) {
    const FbDev* dev = &d.base;
    const pipe::Surface &zs = st.zs, none{}, &color = st.ncolor ? st.color[0] : none;
    failed = true;
    if (!color.valid() && !zs.valid()) return pipe_decline(*dev, "draw: no target");
    uint32_t wd = kMaxTarget, ht = kMaxTarget;
    if (color.valid()) wd = color.width, ht = color.height;
    if (zs.valid()) wd = wd < zs.width ? wd : zs.width, ht = ht < zs.height ? ht : zs.height;
    w.height = ht;
    if (!clip_rect(st, wd, ht, w.clip)) return failed = false;
    Regs& r = w.regs;
    base_regs(r);
    if (!target_regs(dev, color, zs, r)) return false;
    clip_regs(w.clip, r);
    failed = false;

    Stages& sg = w.stages;
    for (int32_t& u : sg.of_unit) u = -1;
    const uint32_t units = tnl::tex_units(st);
    for (uint32_t u = 0; u < abi::kPipeFixedUnits; ++u) {
        if (!(units >> u & 1u)) continue;
        const pipe::TexBinding& tb = st.tex[1][u];
        if (!texture_ok(tb.tex)) {
            note(dev, "texture of this size or format");
            continue;
        }
        if (sg.n == kTexStages) {
            note(dev, "another texture unit");
            break;
        }
        sg.of_unit[u] = static_cast<int32_t>(sg.n), sg.unit[sg.n] = u, ++sg.n;
    }
    const bool stipple = b.fill && (st.rs.flags & abi::kPipeRsPolyStipple);
    if (stipple && sg.n == kTexStages) note(dev, "polygon stipple with two textures");
    else if (stipple) w.stipple = static_cast<int32_t>(sg.n);
    const uint32_t stages = sg.n + (w.stipple >= 0 ? 1u : 0u);
    for (uint32_t s = 0; s < sg.n; ++s)
        texture_regs(dev, st.tex[1][sg.unit[s]], s, stages > 1 ? (s ? 0u : 1u) : 4u, r);
    if (sg.n) {
        combiner_regs(dev, st, sg, r);
        r.orr(kREn0, kEn0TexA | kEn0TexB | en0_stages(sg.n)), r.orr(kREn1, kEn1Texture);
    }
    if (w.stipple >= 0) { // A1R5G5B5 32x32 mask in the stage after the user textures (sis315_xtex.c)
        const uint32_t s = static_cast<uint32_t>(w.stipple);
        r.stage(s, kTexCtl, kTexA1R5G5B5 << 24 | (kWrapRepeat | kWrapRepeat << 1) << 16 | (stages > 1 ? 0u : 4u));
        r.stage(s, kTexFilter, 0), r.stage(s, kTexSize, 32u << 12 | 32u), r.stage(s, kTex0c, 0x80808080u), r.stage(s, kTex10, 0);
        r.stage(s, kTexBorder, 0), r.stage(s, tex_level(0), d.scratch), r.stage(s, tex_pitch(0), tex_pitch_code(64) << 16);
        r.set(kRComb0 + s, kPassColor), r.set(kRCombA0 + s, kPassAlpha);
        r.set(kREn0, (r[kREn0] & ~(kEn0TexA | en0_stages(7))) | kEn0TexB | en0_stages(s + 1u)), r.orr(kREn1, en1_mask_stage(s));
    }
    fragment_regs(dev, st, color.valid(), r);
    const pipe::Fixed& ff = *st.ff;
    w.spec = ff.fog != abi::PipeFog::kOff || pipe::color_sum(ff);
    vertex_format(w);
    return true;
}

// The stipple texture: texels of set bits opaque, the others with alpha 0 drop the fragment
bool load_stipple(Sis315Dev& d, const pipe::State& st, uint32_t height) {
    uint32_t rows[32];
    stipple_rows(st, height, rows);
    if (d.stipple_valid && !__builtin_memcmp(rows, d.stipple, sizeof(rows))) return true;
    if (!q_wait_idle(d)) return false;
    volatile uint32_t* px = d.base.pixels + d.scratch / 4u;
    for (uint32_t y = 0; y < 32; ++y)
        for (uint32_t x = 0; x < 32; x += 2) {
            const uint32_t lo = rows[y] >> (31 - x) & 1u ? 0xffffu : 0u, hi = rows[y] >> (30 - x) & 1u ? 0xffff0000u : 0u;
            px[y * 16 + x / 2] = abi::cpu_to_le32(lo | hi);
        }
    sis_mb();
    __builtin_memcpy(d.stipple, rows, sizeof(rows));
    d.stipple_valid = true;
    return true;
}

// Projective coordinates: rhw * q of unit 0 and s / q; two_q: the q of unit 1 is not in proportion to it in a triangle
bool projective(const Draw& w, const tnl::Batch& b, bool& two_q) {
    const uint32_t q_unit = w.stages.n ? w.stages.unit[0] : 0;
    bool any = false;
    for (uint32_t s = 0; s < w.stages.n && !any; ++s)
        for (uint32_t i = 0; i < b.verts && !any; ++i) any = b.tex(i, w.stages.unit[s])[3] != 1.0f;
    two_q = false;
    for (uint32_t i = 0; any && w.stages.n > 1 && !two_q && i + 3 <= b.verts; i += 3) {
        float k[3];
        for (uint32_t j = 0; j < 3; ++j) k[j] = b.tex(i + j, w.stages.unit[1])[3] / b.tex(i + j, q_unit)[3];
        two_q = k[0] != k[1] || k[0] != k[2];
    }
    return any;
}

bool sis315_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    Sis315Dev& d = dev_of(self);
    Draw w;
    bool failed;
    if (!b.verts) return true;
    if (!prepare(d, st, b, w, failed)) return !failed;
    if (w.stipple >= 0 && !load_stipple(d, st, w.height)) return false;

    const uint32_t q_unit = w.stages.n ? w.stages.unit[0] : 0;
    bool two_q;
    const bool projective = sis315::projective(w, b, two_q);
    if (two_q) note(self, "projective coordinates of two units");

    if (!end_2d(d) || !send_state(d, w.regs) || !q_room(d, kCacheClearDwords + 2u)) return false;
    cache_clear(d);
    const bool stip = w.stipple >= 0;
    const bool ok = bursts(d, b.verts, w.vdw, kPrimTriangles, [&](uint32_t i) {
        const tnl::Vertex& v = b.vertex(i);
        const float q = projective ? b.tex(i, q_unit)[3] : 1.0f;
        q_put(d, fm::bits(v.x - 0.5f)), q_put(d, fm::bits(v.y - 0.5f)), q_put(d, fm::bits(v.z)), q_put(d, fm::bits(v.rhw * q));
        q_put(d, v.argb);
        if (w.spec) q_put(d, v.spec);
        for (uint32_t s = 0; s < w.stages.n; ++s) {
            const float* t = b.tex(i, w.stages.unit[s]);
            q_put(d, fm::bits(t[0] / t[3])), q_put(d, fm::bits(t[1] / t[3]));
        }
        if (stip) q_put(d, fm::bits(v.x / 32.0f)), q_put(d, fm::bits(v.y / 32.0f)); // the mask stage interpolates without the divide
    });
    if (!ok) return pipe_decline(*self, "draw: the queue stopped");
    d.triangles += b.verts / 3u;
    return true;
}

// --- Textures ---

uint64_t sis315_tex_size(FbDev*, const pipe::Texture& t) {
    const bool flat = (t.target == PipeTexTarget::k2D || t.target == PipeTexTarget::k1D) && t.depth == 1 && t.samples == 1;
    if (!flat || !t.width || !t.height || t.width > kMaxTex || t.height > kMaxTex || t.levels > kTexLevels) return 0;
    if (depth_format(t.fmt)) return t.levels == 1 ? uint64_t{Layout(t).offset(1)} : 0;
    if (!tex_format(t.fmt) || ((!pow2(t.width) || !pow2(t.height)) && t.levels > 1)) return 0; // NPOT: render targets
    return Layout(t).offset(t.levels);
}

// Depth buffers in Z24S8 hold the depth as an unsigned float; Z16 stays linear
uint64_t sis315_zs_size(FbDev*, PipeFmt fmt, uint32_t, uint32_t h, uint32_t pitch) {
    return fmt == PipeFmt::kZ24UnormS8Uint && !(pitch & 15u) ? uint64_t{pitch} * h : 0;
}

uint32_t z24_to_hw(uint32_t v) { return (v & 0xff000000u) | z_e7m17(static_cast<float>(v & 0xffffffu) / 16777215.0f); }
uint32_t z24_from_hw(uint32_t v) {
    return (v & 0xff000000u) | static_cast<uint32_t>(fm::iround(e7m17_z(v) * 16777215.0f));
}

// Bytes through the aperture in whole words
void vram_bytes(Sis315Dev& d, uint64_t at, uint8_t* data, uint32_t n, bool write) {
    while (n) {
        const uint32_t k = static_cast<uint32_t>(at & 3u), part = n < 4u - k ? n : 4u - k;
        volatile uint32_t& word = d.base.pixels[at >> 2];
        uint8_t b[4] = {};
        if (!write || part < 4u) abi::wr_le32(b, word);
        __builtin_memcpy(write ? b + k : data, write ? data : b + k, part);
        if (write) word = abi::rd_le32(b);
        at += part, data += part, n -= part;
    }
}

bool tex_rows(Sis315Dev& d, const pipe::Texture& t, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    const Layout l(t);
    const bool z24 = t.fmt == PipeFmt::kZ24UnormS8Uint;
    const uint32_t block = l.block(), cpp = pipe::fmt_info(t.fmt).bytes;
    const uint32_t pitch = t.driver_zs ? (t.pitch ? t.pitch : t.width * cpp) : l.pitch(level);
    const uint32_t row = (w + block - 1u) / block * cpp, rows = (h + block - 1u) / block;
    const uint64_t base = t.mem.vram + (t.driver_zs ? 0u : l.offset(level));
    if (level >= t.levels || base + uint64_t{pitch} * ((y + h + block - 1u) / block) > d.base.vram_bytes) return false;
    x /= block, y /= block;
    if (!q_wait_idle(d)) return false;
    for (uint32_t j = 0; j < rows; ++j, data += row) {
        const uint64_t at = base + uint64_t{y + j} * pitch + x * cpp;
        if (!z24) {
            vram_bytes(d, at, data, row, write);
            continue;
        }
        for (uint32_t i = 0; i < w; ++i) {
            uint32_t v;
            __builtin_memcpy(&v, data + 4u * i, 4);
            if (write) v = z24_to_hw(v);
            vram_bytes(d, at + 4u * i, reinterpret_cast<uint8_t*>(&v), 4, write);
            if (!write) v = z24_from_hw(v), __builtin_memcpy(data + 4u * i, &v, 4);
        }
    }
    sis_mb();
    return true;
}

bool sis315_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                      const void* data) {
    return !layer && tex_rows(dev_of(self), t, level, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true);
}

bool sis315_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                     void* data) {
    return !layer && tex_rows(dev_of(self), t, level, x, y, w, h, static_cast<uint8_t*>(data), false);
}

// Copies of one format and size by the 2D engine; Z24 buffers hold no unorm depth to copy
bool sis315_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr, abi::PipeFilter,
                 bool mirror_x, bool mirror_y) {
    Target dt, st;
    if (mirror_x || mirror_y || ds.fmt != ss.fmt || dr.w != sr.w || dr.h != sr.h || ds.driver_zs || ss.driver_zs || pipe::fmt_info(ds.fmt).compressed)
        return pipe_decline(*self, "blit: scaled, mirrored, converting or depth");
    if (!target(self, ds, dt) || !target(self, ss, st)) return false;
    const Area to{dt.off, dt.pitch, dr.x, dr.y}, from{st.off, st.pitch, sr.x, sr.y};
    return self->hw_copy_area(self, to, from, sr.w, sr.h, pipe::fmt_info(ds.fmt).bytes) || pipe_decline(*self, "blit: 2D copy");
}

void sis315_caps(FbDev*, abi::PipeCaps& c) {
    auto bit = [](auto e) { return 1u << static_cast<uint32_t>(e); };
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed);
    c.features = abi::kPipeFeatHw | abi::kPipeFeatTexCompressed;
    c.max_tex_size = kMaxTex, c.max_fs_units = kTexStages, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(pipe::kMaxLineWidth);
    c.env_ops = 0xff;
    c.blend_src = 0x3ffu | bit(abi::PipeBlendFactor::kSrcAlphaSaturate), c.blend_dst = 0x3ff;
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd) | bit(abi::PipeBlendEq::kSubtract) | bit(abi::PipeBlendEq::kMin) | bit(abi::PipeBlendEq::kMax);
    c.stencil_ops = 0xff;
    c.tex_wraps = bit(abi::PipeWrap::kRepeat) | bit(abi::PipeWrap::kMirroredRepeat) | bit(abi::PipeWrap::kClampToEdge) | bit(abi::PipeWrap::kClampToBorder);
    c.fixed_flags = abi::kPipeFixedCrossbar | abi::kPipeFixedLogicOp | abi::kPipeFixedColorMask | abi::kPipeFixedPolyStipple;
}

uint32_t sis315_fmt_caps(FbDev*, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    if (tex_format(f)) c |= abi::kFmtCapFilter;
    if (color_format(f)) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    return depth_format(f) ? c | abi::kFmtCapRender : c;
}

// FbDev::fixed_exact: the notes of prepare, except closest modes of common paths (docs/gpu-3d-interface.md)
bool sis315_fixed_exact(FbDev* self, const pipe::State& st) {
    static const char* const kKept[] = {"GL_CLAMP with linear filtering", nullptr};
    return fixed_exact_by_notes(*self, [&] {
        Draw w;
        bool failed;
        prepare(dev_of(self), st, tnl::Batch{}, w, failed);
        self->fixed_batch_check = w.stages.n > 1;
    }, kKept);
}

// FbDev::fixed_batch_exact: the notes of the vertices of b
bool sis315_fixed_batch_exact(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    Draw w;
    bool failed, on = false, two_q = false;
    fixed_exact_by_notes(*self, [&] { on = prepare(dev_of(self), st, b, w, failed); });
    return !on || (sis315::projective(w, b, two_q), !two_q) || pipe_decline(*self, "projective coordinates of two units");
}

// Z24S8 depth of the hardware: an unsigned float E7M17 in bits 23:0, the stencil above
const pipe::DepthCodec kE7M17{z_e7m17, e7m17_z, 0xffffffu, 24, 8, true};

// FbDev::cpu_tex_view: levels in rows, Z24S8 depth as E7M17 words
bool sis315_cpu_tex_view(FbDev* self, const pipe::Texture& t, uint32_t level, pipe::TexelView& v) {
    const Layout l(t);
    const bool z24 = t.fmt == PipeFmt::kZ24UnormS8Uint;
    if (t.driver_zs) {
        if (!z24 || level) return false;
        v.pitch = t.pitch ? t.pitch : t.width * 4u, v.off = t.mem.vram, v.slice = uint64_t{v.pitch} * t.height;
    } else {
        if (!t.driver_layout || level >= t.levels || (!z24 && !texture_ok(t))) return false;
        v.pitch = l.pitch(level), v.off = t.mem.vram + l.offset(level), v.slice = uint64_t{v.pitch} * l.rows(level);
    }
    v.width = Layout::dim(t.width, level), v.height = Layout::dim(t.height, level), v.fmt = t.fmt, v.codec = z24 ? &kE7M17 : nullptr;
    return v.off + v.slice <= self->vram_bytes;
}

} // namespace

void sis315_init_pipe(FbDev& b) {
    b.pipe_caps = sis315_caps, b.pipe_fmt_caps = sis315_fmt_caps;
    b.pipe_tex_size = sis315_tex_size, b.pipe_tex_write = sis315_tex_write, b.pipe_tex_read = sis315_tex_read;
    b.pipe_zs_size = sis315_zs_size;
    b.pipe_clear = sis315_pipe_clear, b.pipe_blit = sis315_blit, b.draw_tris = sis315_draw_tris;
    b.fixed_exact = sis315_fixed_exact, b.fixed_batch_exact = sis315_fixed_batch_exact, b.cpu_tex_view = sis315_cpu_tex_view;
    b.hw_stencil = true;
    // tnl_coord_min/max stay unlimited: the ICD sends vertices off the target (trace fbsize320240), no limit is known
}

} // namespace fb::sis315
