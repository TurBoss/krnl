// sis-300: pipe hooks of both engines (caps, textures, clears, blits) and the triangles of the 300 engine
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/sis-300/state.h"

namespace fb::sis300 {

using abi::PipeTexTarget;

namespace {

void emit_ctx300(SisDev* d, const Draw300& c) {
    if (!d->ctx_valid || __builtin_memcmp(c.r, d->has300.r, sizeof c.r)) {
        // Buffers may have moved or been written by the CPU
        sis_out(d, kTEnable, c.r[kCTEnable] | kTeTexCacheClear);
        for (uint32_t i = 0; i < kCtx300Regs; ++i) sis_out(d, kCtx300Addr[i], c.r[i]);
        __builtin_memcpy(d->has300.r, c.r, sizeof c.r);
        d->ctx_valid = true;
    }
    // Textures every draw: the CPU may have written them since
    for (uint32_t s = 0; s < c.stages; ++s) {
        const Tex300& t = c.tex[s];
        const uint32_t base = s * kTex1;
        sis_out(d, kTEnable, c.r[kCTEnable] | kTeTexCacheClear);
        sis_out(d, kTEnable, c.r[kCTEnable]);
        sis_out(d, kTexSet + base, t.set);
        sis_out(d, kTexMip + base, t.mip);
        sis_out(d, kTexBorder + base, t.border);
        for (uint32_t i = 0; i < kTexLevels; ++i) {
            sis_out(d, kTexAddr0 + base + i * 4, t.addr[i]);
            if (!(i & 1)) sis_out(d, kTexPitch0 + base + i * 2, t.pitch[i] << 16 | t.pitch[i + 1]);
        }
    }
    if (!d->clip_valid || d->has300.clip_tb != c.clip_tb || d->has300.clip_lr != c.clip_lr) {
        sis_out(d, kClipTopBottom, c.clip_tb);
        sis_out(d, kClipLeftRight, c.clip_lr);
        d->has300.clip_tb = c.clip_tb, d->has300.clip_lr = c.clip_lr;
        d->clip_valid = true;
    }
}

struct V300 {
    float x, y, z, w;
    uint32_t argb, fs;
    float uv[2][2];
};

// One vertex of a triangle, the colour last: on c it starts the engine
void vertex300(SisDev* d, const Draw300& c, uint32_t k, const V300& v) {
    const uint32_t b = kVtx + k * kVtxStride;
    sis_out(d, b + kVX, fbits(v.x + kSubpixel));
    sis_out(d, b + kVY, fbits(v.y + kSubpixel));
    sis_out(d, b + kVZ, fbits(v.z));
    if (c.w) sis_out(d, b + kVW, fbits(v.w));
    if (c.fs) sis_out(d, b + kVFs, v.fs);
    if (c.stages > 0) sis_out(d, b + kVUa, fbits(v.uv[0][0])), sis_out(d, b + kVVa, fbits(v.uv[0][1]));
    if (c.stages > 1) sis_out(d, b + kVUb, fbits(v.uv[1][0])), sis_out(d, b + kVVb, fbits(v.uv[1][1]));
    sis_out(d, b + kVArgb, v.argb);
}

constexpr uint32_t kPrim300 = kPsTriangles | kPsFireC | kPsTex1FromB | kPsBumpFromC | kPsGouraud;

// A list of no vertices locks up the engine: the list starts and ends only around triangles
void end_list300(SisDev* d) {
    sis_out8(d, kEndPrimitiveList, 0xff);
    sis_out(d, kStipple0, 0xffffffff);
}

void quad300(SisDev* d, const Draw300& c, const pipe::Rect& r, float z, uint32_t argb) {
    const float x0 = static_cast<float>(r.x), y0 = static_cast<float>(r.y);
    const float x1 = static_cast<float>(r.x + r.w), y1 = static_cast<float>(r.y + r.h);
    const V300 v[4] = {{x0, y0, z, 1, argb, 0xff000000, {}}, {x1, y0, z, 1, argb, 0xff000000, {}},
                       {x0, y1, z, 1, argb, 0xff000000, {}}, {x1, y1, z, 1, argb, 0xff000000, {}}};
    sis_out(d, kPrimitiveSet, kPrim300);
    vertex300(d, c, 0, v[0]), vertex300(d, c, 1, v[1]), vertex300(d, c, 2, v[2]);
    vertex300(d, c, 0, v[1]), vertex300(d, c, 1, v[3]), vertex300(d, c, 2, v[2]);
    end_list300(d);
}

} // namespace

bool sis300_draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    SisDev* d = sis(self);
    if (d->hung) return pipe_decline(*self, "sis: engine locked up");
    Draw300 c;
    bool none;
    if (!build_300(d, st, c, none)) return false;
    if (none || b.verts < 3) return true;
    emit_ctx300(d, c);
    sis_out(d, kPrimitiveSet, kPrim300);
    bool q_differs = false;
    for (uint32_t i = 0; i + 3 <= b.verts && !d->hung; i += 3) {
        for (uint32_t k = 0; k < 3; ++k) {
            const tnl::Vertex& t = b.vertex(i + k);
            V300 v{t.x, t.y, t.z, t.rhw, c.alpha_one ? t.argb | 0xff000000u : t.argb, t.spec, {}};
            if (c.stages) {
                // The engine divides the interpolated u w by w: w = rhw q of the first stage, u = s / q
                const float* t0 = b.tex(i + k, c.unit[0]);
                const float q = t0[3] != 0.0f ? t0[3] : 1.0f;
                v.w = t.rhw * q;
                for (uint32_t s = 0; s < c.stages; ++s) {
                    const float* tc = b.tex(i + k, c.unit[s]);
                    if (s && tc[3] != t0[3]) q_differs = true;
                    v.uv[s][0] = tc[0] / q, v.uv[s][1] = tc[1] / q;
                }
                if (!(v.w > 0.0f)) v.w = 1.0f / 65536.0f;
            }
            vertex300(d, c, k, v);
        }
        ++d->triangles;
    }
    end_list300(d);
    if (q_differs) note(self, "projective texture coordinates of two units");
    return !d->hung;
}

// Colour, depth and stencil inside r by one quad: masked writes the 2D engine cannot do (sisDDClear)
bool sis300_clear_rect(SisDev* d, const pipe::Surface* color, const pipe::Surface* zs, const pipe::Rect& r, uint32_t argb, float z,
                       uint32_t planes, bool zwrite, uint32_t stencil, uint32_t smask) {
    Draw300 c;
    uint32_t coff, cpitch, dfmt, cpp;
    const pipe::Surface* dst = color ? color : zs;
    if (!dst) return true;
    if (color) {
        if (!target_format(color->fmt, dfmt, cpp) || !surface_at(d, *color, coff, cpitch)) return false;
    } else {
        // No colour buffer: the depth buffer as a masked off destination
        if (!surface_at(d, *zs, coff, cpitch)) return false;
        dfmt = uint32_t{zs->fmt == PipeFmt::kZ16Unorm ? sis::kDstRgb565 : sis::kDstArgb8888} << 16, planes = 0;
    }
    // Only the cleared buffers are written, without tests and blending (sis3DClear)
    uint32_t te = 0, te2 = kTe2ColorMask, zoff = coff, zpitch = cpitch, zfmt = kZ16, zmask = 0;
    const bool sclear = zs && zs->fmt == PipeFmt::kZ24UnormS8Uint && smask;
    if (zs && (zwrite || sclear)) {
        if (!surface_at(d, *zs, zoff, zpitch)) return false;
        zfmt = zs->fmt == PipeFmt::kZ24UnormS8Uint ? kZS8Z24 : kZ16;
        te |= kTeZWrite, te2 |= kTe2ZMask;
        if (zwrite) zmask = zfmt == kZ16 ? ~0u : 0x00ffffffu;
        if (sclear) zmask |= smask << 24;
    }
    if (sclear) {
        te |= kTeStencilBuffer | kTeStencilTest | kTeStencilWrite;
        c.r[kCStencilSet] = 0xff | stencil << 8 | 7u << 24 | kStencil8;
        c.r[kCStencilSet2] = zpitch >> 2 | 2u << 12 | 2u << 16 | 2u << 20 | smask << 24;
    } else {
        c.r[kCStencilSet] = kStencil8, c.r[kCStencilSet2] = zpitch >> 2;
    }
    c.r[kCTEnable] = te, c.r[kCTEnable2] = te2;
    c.r[kCZSet] = 7u << 16 | zfmt | zpitch >> 2;
    c.r[kCZMask] = zmask, c.r[kCZAddr] = zoff >> 2;
    c.r[kCDstSet] = uint32_t{sis::kRopCopy} << 24 | dfmt | cpitch >> 2;
    c.r[kCDstMask] = color ? planes : 0u;
    c.r[kCDstAddr] = coff >> 1;
    c.r[kCBlend] = 1;
    c.r[kCTexColor0] = kCombine300[0][kMCf], c.r[kCTexAlpha0] = kCombine300[0][kMAf];
    c.r[kCTexColor1] = kCombine300[1][kMCf], c.r[kCTexAlpha1] = kCombine300[1][kMAf];
    c.clip_tb = r.y << 13 | (r.y + r.h - 1), c.clip_lr = r.x << 13 | (r.x + r.w - 1);
    emit_ctx300(d, c);
    quad300(d, c, r, z, argb);
    return !d->hung;
}

namespace {

constexpr float kZMax16 = 65535.0f, kZMax24 = 16777215.0f;

uint32_t z_value(PipeFmt f, float depth) {
    const double z = static_cast<double>(fm::clamp(depth, 0.0f, 1.0f));
    return static_cast<uint32_t>(static_cast<int64_t>(z * (f == PipeFmt::kZ16Unorm ? kZMax16 : kZMax24) + 0.5));
}

// 2D fills, masked ones as two logic operations; what the 2D engine cannot reach by one quad
bool sis_pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& clr) {
    SisDev* d = sis(self);
    if (d->hung) return pipe_decline(*self, "sis: engine locked up");
    const bool all = clr.mask & abi::kPipeClearNoMasks;
    const pipe::Surface* color = nullptr;
    const pipe::Surface* zs = nullptr;
    uint32_t planes = ~0u, argb = 0, smask = 0;
    bool zwrite = false;
    pipe::Rect r;
    if (const pipe::Surface& s = st.color[0]; (clr.mask & abi::kPipeClearColor) && st.ncolor && s.valid()) {
        uint32_t off, pitch, dfmt, cpp;
        if (!target_format(s.fmt, dfmt, cpp) || !surface_at(d, s, off, pitch)) return pipe_decline(*self, "sis: clear target", static_cast<uint32_t>(s.fmt));
        const uint32_t channels = s.fmt == PipeFmt::kB5G6R5Unorm ? 7u : 15u, mask = all ? channels : st.blend[0].color_mask & channels;
        if (fixed::clip_rect(st, s.width, s.height, r) && mask) {
            const bool whole = mask == channels;
            const uint32_t px = pack_pixel(s.fmt, clr.color), argb8 = pack_constant(clr.color);
            const bool done = whole ? sis_fill(d, off, pitch, cpp, r.x, r.y, r.w, r.h, px)
                                    : sis_fill_masked(d, off, pitch, cpp, r.x, r.y, r.w, r.h, px, plane_mask(s.fmt, mask));
            if (!done && !whole && is6326(d)) {
                // No colour mask: AND keeps the other channels, then OR sets the cleared ones
                const uint32_t keep = plane_mask(PipeFmt::kB8G8R8A8Unorm, channels & ~mask), set = argb8 & plane_mask(PipeFmt::kB8G8R8A8Unorm, mask);
                if (!sis6326_clear_rect(d, &s, nullptr, r, keep, 0.0f, false, 0x8) || !sis6326_clear_rect(d, &s, nullptr, r, set, 0.0f, false, 0xe))
                    return pipe_decline(*self, "sis: clear");
            } else if (!done) {
                color = &s, planes = whole ? ~0u : plane_mask(s.fmt, mask), argb = argb8;
            }
        }
    }
    if (const pipe::Surface& s = st.zs; s.valid() && (clr.mask & (abi::kPipeClearDepth | abi::kPipeClearStencil))) {
        const bool z16 = s.fmt == PipeFmt::kZ16Unorm, z24 = s.fmt == PipeFmt::kZ24UnormS8Uint && !is6326(d);
        uint32_t off, pitch;
        if ((!z16 && !z24) || !surface_at(d, s, off, pitch)) return pipe_decline(*self, "sis: clear depth target", static_cast<uint32_t>(s.fmt));
        zwrite = (clr.mask & abi::kPipeClearDepth) && (all || st.ds.depth_write);
        smask = z24 && (clr.mask & abi::kPipeClearStencil) ? (all ? 0xffu : st.ds.front.writemask) : 0u;
        const uint32_t z = z_value(s.fmt, clr.depth);
        if ((zwrite || smask) && fixed::clip_rect(st, s.width, s.height, r)) {
            bool done = false;
            // S8Z24: Z 23:0, S 31:24 (Mesa 7.0 sis_clear.c:83, sis_reg.h:448)
            if (z16) done = sis_fill(d, off, pitch, 2, r.x, r.y, r.w, r.h, z);
            else if (zwrite && smask == 0xff) done = sis_fill(d, off, pitch, 4, r.x, r.y, r.w, r.h, uint32_t{clr.stencil} << 24 | z);
            else done = sis_fill_masked(d, off, pitch, 4, r.x, r.y, r.w, r.h, uint32_t{clr.stencil} << 24 | z, (zwrite ? 0x00ffffffu : 0u) | smask << 24);
            if (!done) zs = &s;
        }
    }
    if (!color && !zs) return !d->hung;
    const pipe::Surface& t = color ? *color : *zs;
    if (!fixed::clip_rect(st, t.width, t.height, r)) return true;
    const bool ok = is6326(d) ? sis6326_clear_rect(d, color, zs, r, argb, clr.depth, zwrite)
                              : sis300_clear_rect(d, color, zs, r, argb, clr.depth, planes, zwrite, clr.stencil, smask);
    return ok || pipe_decline(*self, "sis: clear");
}

uint64_t sis_pipe_tex_size(FbDev* self, const pipe::Texture& t) {
    SisDev* d = sis(self);
    if (t.depth != 1 || t.samples > 1 || (t.target != PipeTexTarget::k2D && t.target != PipeTexTarget::k1D)) return 0;
    if (t.fmt == PipeFmt::kZ16Unorm || (t.fmt == PipeFmt::kZ24UnormS8Uint && !is6326(d))) { // render targets only
        if (t.levels != 1 || t.width > kMaxDim || t.height > kMaxDim) return 0;
        return uint64_t{align_to(t.width * pipe::fmt_info(t.fmt).bytes, 16)} * t.height;
    }
    const uint32_t max = 1u << tex_max_log2(d->gen);
    Layout l;
    if (!texel_format(d->gen, t.fmt) || !pow2(t.width) || !pow2(t.height) || t.width > max || t.height > max ||
        t.levels > log2_floor(t.width > t.height ? t.width : t.height) + 1 || !l.init(d->gen, t.fmt, t.width, t.height, t.levels))
        return 0;
    return l.off[t.levels];
}

// Rows of a level by the CPU, after the engines finished
bool tex_rows(SisDev* d, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data,
              bool write) {
    const uint32_t cpp = pipe::fmt_info(t.fmt).bytes;
    uint32_t pitch, base = 0;
    if (t.pitch || !t.driver_layout) {
        pitch = t.pitch ? t.pitch : t.width * cpp;
    } else if (t.fmt == PipeFmt::kZ16Unorm || t.fmt == PipeFmt::kZ24UnormS8Uint) {
        pitch = align_to(t.width * cpp, 16);
    } else {
        Layout l;
        if (!l.init(d->gen, t.fmt, t.width, t.height, t.levels) || level >= t.levels) return false;
        pitch = l.pitch[level], base = l.off[level];
    }
    const uint64_t start = t.mem.vram + base;
    if (layer || !w || !h || start + uint64_t{y + h - 1} * pitch + uint64_t{x + w} * cpp > d->base.vram_bytes) return false;
    sis_wait_engine(d);
    uint8_t* vram = const_cast<uint8_t*>(reinterpret_cast<volatile uint8_t*>(d->base.pixels));
    for (uint32_t j = 0; j < h; ++j, data += w * cpp) {
        uint8_t* p = vram + start + uint64_t{y + j} * pitch + x * cpp;
        if (write) __builtin_memcpy(p, data, w * cpp);
        else __builtin_memcpy(data, p, w * cpp);
    }
    return true;
}

bool sis_pipe_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                        const void* data) {
    return tex_rows(sis(self), t, level, layer, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true);
}
bool sis_pipe_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                       void* data) {
    return tex_rows(sis(self), t, level, layer, x, y, w, h, static_cast<uint8_t*>(data), false);
}

// Copies of one format and size by the 2D engine; gpu-srv does the others
bool sis_pipe_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr, abi::PipeFilter,
                   bool mirror_x, bool mirror_y) {
    SisDev* d = sis(self);
    uint32_t doff, dpitch, soff, spitch;
    const uint32_t cpp = pipe::fmt_info(ds.fmt).bytes;
    if (mirror_x || mirror_y || ds.fmt != ss.fmt || dr.w != sr.w || dr.h != sr.h) return pipe_decline(*self, "blit: scaled, mirrored or converting");
    if (!surface_at(d, ds, doff, dpitch) || !surface_at(d, ss, soff, spitch)) return pipe_decline(*self, "blit: layout");
    if (!sis_copy(d, doff, dpitch, dr.x, dr.y, soff, spitch, sr.x, sr.y, sr.w, sr.h, cpp)) return pipe_decline(*self, "blit: 2D engine");
    return true;
}

void sis_pipe_caps(FbDev* self, abi::PipeCaps& c) {
    const SisDev* d = sis(self);
    const bool old = is6326(d);
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed);
    c.features = abi::kPipeFeatHw;
    c.max_tex_size = 1u << tex_max_log2(d->gen), c.max_fs_units = old ? 1 : 2, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(kMaxPointSize);
    c.env_ops = bit(abi::PipeEnvOp::kReplace) | bit(abi::PipeEnvOp::kModulate) | bit(abi::PipeEnvOp::kInterpolate);
    c.blend_src = blend_src_mask(d->gen), c.blend_dst = blend_dst_mask(d->gen);
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd);
    c.stencil_ops = old ? 0u : 0xffu;
    c.tex_wraps = bit(abi::PipeWrap::kRepeat) | bit(abi::PipeWrap::kMirroredRepeat) | bit(abi::PipeWrap::kClampToEdge) |
                  bit(abi::PipeWrap::kClampToBorder);
    c.fixed_flags = abi::kPipeFixedLogicOp | (old ? 0u : abi::kPipeFixedColorMask);
}

uint32_t sis_pipe_fmt_caps(FbDev* self, PipeFmt f) {
    const SisDev* d = sis(self);
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    uint32_t dfmt, cpp;
    if (texel_format(d->gen, f)) c |= abi::kFmtCapFilter | (pipe::fmt_texture_by_caps(f) ? abi::kFmtCapTexture : 0u);
    if (target_format(f, dfmt, cpp)) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    return f == PipeFmt::kZ16Unorm || (f == PipeFmt::kZ24UnormS8Uint && !is6326(d)) ? c | abi::kFmtCapRender : c;
}

} // namespace

// FbDev::fixed_exact: the notes of the state translation, except closest modes of common paths (docs/gpu-3d-interface.md)
bool sis_fixed_exact(FbDev* self, const pipe::State& st) {
    static const char* const kKept[] = {"GL_CLAMP with a linear filter", nullptr};
    SisDev* d = sis(self);
    return fixed_exact_by_notes(*self, [&] {
        bool none;
        if (is6326(d)) {
            Draw6326 c;
            build_6326(d, st, c, none);
        } else {
            Draw300 c;
            build_300(d, st, c, none);
        }
    }, kKept);
}

// FbDev::cpu_tex_view: levels in rows one after the other
bool sis_cpu_tex_view(FbDev* self, const pipe::Texture& t, uint32_t level, pipe::TexelView& v) {
    Layout l;
    if (!t.driver_layout || !l.init(sis(self)->gen, t.fmt, t.width, t.height, t.levels) || level >= t.levels) return false;
    v.off = t.mem.vram + l.off[level], v.pitch = l.pitch[level], v.slice = l.off[level + 1] - l.off[level], v.fmt = t.fmt;
    v.width = fm::max(t.width >> level, 1u), v.height = fm::max(t.height >> level, 1u);
    return v.off + v.slice <= self->vram_bytes;
}

void sis_init_pipe(SisDev* d) {
    FbDev& b = d->base;
    b.pipe_caps = sis_pipe_caps, b.pipe_fmt_caps = sis_pipe_fmt_caps;
    b.pipe_tex_size = sis_pipe_tex_size, b.pipe_tex_write = sis_pipe_tex_write, b.pipe_tex_read = sis_pipe_tex_read;
    b.pipe_clear = sis_pipe_clear, b.pipe_blit = sis_pipe_blit;
    b.draw_tris = is6326(d) ? sis6326_draw_tris : sis300_draw_tris;
    b.fixed_exact = sis_fixed_exact, b.cpu_tex_view = sis_cpu_tex_view;
}

} // namespace fb::sis300
