// S3 ViRGE family: fixed-function 3D (PipeLevel::kFixed) with the triangle registers, textures in squares
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Triangle setup after the DRI driver of mesa-remeber (s3v_draw_triangle), whose fixed-point formats and pixel rules
// were measured on a ViRGE/DX; register formats from the databook (section 19).

#include "drivers/s3-virge/state.h"

namespace fb::virge {

namespace {

// --- the aperture, in words ---
void vram_bytes(VirgeDev* s, uint64_t at, uint8_t* data, uint32_t n, bool write) {
    while (n) {
        const uint32_t k = static_cast<uint32_t>(at & 3u), part = n < 4u - k ? n : 4u - k;
        volatile uint32_t& word = s->base.pixels[at >> 2];
        uint8_t b[4] = {};
        if (!write || part < 4u) abi::wr_le32(b, word);
        __builtin_memcpy(write ? b + k : data, write ? data : b + k, part);
        if (write) word = abi::rd_le32(b);
        at += part, data += part, n -= part;
    }
}
uint32_t vram_r32(VirgeDev* s, uint64_t at) {
    uint8_t b[4];
    vram_bytes(s, at, b, 4, false);
    return abi::rd_le32(b);
}
void vram_w32(VirgeDev* s, uint64_t at, uint32_t v) {
    uint8_t b[4];
    abi::wr_le32(b, v);
    vram_bytes(s, at, b, 4, true);
}

bool target_fmt(PipeFmt f) { return f == PipeFmt::kB5G5R5A1Unorm || f == PipeFmt::kB8G8R8Unorm; }

// --- depth: Z16 in rows of 8-byte multiples, as Z_STRIDE takes them ---
uint32_t z_pitch(uint32_t w) { return align_to(w * 2u, 8); }
uint64_t pipe_zs_size(FbDev*, PipeFmt f, uint32_t w, uint32_t h, uint32_t) {
    if (f != PipeFmt::kZ16Unorm || !w || !h || w > kMaxCoord || h > kMaxCoord || z_pitch(w) > kMaxStride) return 0;
    return uint64_t{z_pitch(w)} * h;
}

// --- textures ---
bool tex_ok(const pipe::Texture& t, TexFmt& f) {
    const bool flat = t.target == abi::PipeTexTarget::k2D || t.target == abi::PipeTexTarget::k1D;
    return flat && t.samples == 1 && t.depth == 1 && t.width && t.height && t.width <= 512 && t.height <= 512 && pow2(t.width) && pow2(t.height) &&
           t.levels <= kMaxTexLog2 + 1u && tex_fmt(t.fmt, f);
}

uint64_t pipe_tex_size(FbDev*, const pipe::Texture& t) {
    TexFmt f;
    return tex_ok(t, f) ? tex_size(f, t) : 0;
}

struct Pad {
    uint32_t mode = 0, border = 0;
    bool repeat() const { return mode & kPadRepeat; }
};
Pad pad_of(VirgeDev* s, const TexFmt& f, const pipe::Texture& t) {
    const uint64_t at = t.mem.vram + tex_level_offset(f, t, t.levels);
    Pad p{vram_r32(s, at), vram_r32(s, at + 4u)};
    if ((p.mode & kPadMask) != kPadMagic) p = Pad{kPadMagic | kPadRepeat, 0}, vram_w32(s, at, p.mode), vram_w32(s, at + 4u, 0); // a new texture
    return p;
}

// Texels of a region of a level and their copies in the padding of its square
bool tex_region(VirgeDev* s, const pipe::Texture& t, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    if (t.driver_zs) {
        const uint32_t zp = z_pitch(t.width);
        if (t.mem.vram + uint64_t{zp} * t.height > s->base.vram_bytes || x + w > t.width || y + h > t.height) return false;
        for (uint32_t j = 0; j < h; ++j) vram_bytes(s, t.mem.vram + uint64_t{y + j} * zp + x * 2u, data + size_t{j} * w * 2u, w * 2u, write);
        vir_mb();
        return true;
    }
    TexFmt f;
    if (!t.driver_layout || !tex_ok(t, f) || level >= t.levels) return false;
    const uint32_t pw = dim(t.width, level), ph = dim(t.height, level), sq = square_log2(f, pw, ph), size = 1u << sq, pitch = f.bytes << sq;
    const uint64_t base = t.mem.vram + tex_level_offset(f, t, level);
    if (t.mem.vram + tex_size(f, t) > s->base.vram_bytes || x + w > pw || y + h > ph) return false;
    const bool copies = write && pad_of(s, f, t).repeat();
    const uint32_t nx = copies ? size / pw : 1u, ny = copies ? size / ph : 1u;
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t cy = 0; cy < ny; ++cy)
            for (uint32_t cx = 0; cx < nx; ++cx)
                vram_bytes(s, base + uint64_t{y + j + cy * ph} * pitch + (x + cx * pw) * f.bytes, data + size_t{j} * w * f.bytes, w * f.bytes, write);
    vir_mb();
    return true;
}

// The padding for a wrap mode and border colour: copies of the image or the border texel
void repad(VirgeDev* s, const TexFmt& f, const pipe::Texture& t, const Pad& want) {
    virge_wait_idle(&s->base);
    gpu::Vec<uint8_t> row;
    for (uint32_t l = 0; l < t.levels; ++l) {
        const uint32_t pw = dim(t.width, l), ph = dim(t.height, l), sq = square_log2(f, pw, ph), size = 1u << sq, pitch = f.bytes << sq;
        if (pw == size && ph == size) continue;
        const uint64_t base = t.mem.vram + tex_level_offset(f, t, l);
        if (!row.resize(pitch)) return;
        uint8_t b[4];
        abi::wr_le32(b, want.border);
        for (uint32_t y = 0; y < size; ++y) {
            // a row of the square from a row of the image, or of the border
            const bool image = y < ph || want.repeat();
            if (image) vram_bytes(s, base + uint64_t{y % ph} * pitch, row.data(), pw * f.bytes, false);
            for (uint32_t x = image ? pw : 0u; x < size; ++x)
                __builtin_memcpy(row.data() + x * f.bytes, want.repeat() ? row.data() + (x % pw) * f.bytes : b, f.bytes);
            const uint32_t from = y < ph ? pw : 0u; // the image stays
            vram_bytes(s, base + uint64_t{y} * pitch + from * f.bytes, row.data() + from * f.bytes, (size - from) * f.bytes, true);
        }
    }
    const uint64_t at = t.mem.vram + tex_level_offset(f, t, t.levels);
    vram_w32(s, at, want.mode), vram_w32(s, at + 4u, want.border);
    vir_mb();
}

bool pipe_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data) {
    virge_wait_idle(self);
    return tex_region(dev_of(self), t, level, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true);
}

bool pipe_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, void* data) {
    virge_wait_idle(self);
    return tex_region(dev_of(self), t, level, x, y, w, h, static_cast<uint8_t*>(data), false);
}

// --- surfaces of the pipe: linear rows the engine reaches ---
struct Target {
    uint32_t off = 0, pitch = 0, cpp = 0;
};
bool target(const VirgeDev* s, const pipe::Surface& sf, Target& t) {
    if (!sf.valid()) return false;
    t.cpp = pipe::fmt_info(sf.fmt).bytes;
    t.off = static_cast<uint32_t>(sf.mem.vram), t.pitch = sf.driver_zs ? z_pitch(sf.width) : sf.pitch;
    if (sf.tiling || !t.pitch || t.pitch % 8u || t.pitch > kMaxStride || t.off % 8u || sf.width > kMaxCoord || sf.height > kMaxCoord) return false;
    return t.off + uint64_t{t.pitch} * sf.height <= s->base.vram_bytes;
}

uint32_t pack_target(PipeFmt f, const float* c) {
    auto q = [&](uint32_t i, uint32_t max) { return static_cast<uint32_t>(fm::iround(fm::clamp(c[i], 0.0f, 1.0f) * static_cast<float>(max))); };
    return f == PipeFmt::kB5G5R5A1Unorm ? q(0, 31) << 10 | q(1, 31) << 5 | q(2, 31) : q(0, 255) << 16 | q(1, 255) << 8 | q(2, 255);
}

bool pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& c) {
    VirgeDev* s = dev_of(self);
    const bool all = c.mask & abi::kPipeClearNoMasks;
    pipe::Rect r;
    Target t;
    if (const pipe::Surface& cs = st.color[0]; (c.mask & abi::kPipeClearColor) && st.ncolor && cs.valid()) {
        if (!target(s, cs, t) || !target_fmt(cs.fmt)) return pipe_decline(*self, "clear: colour layout", static_cast<uint32_t>(cs.fmt));
        if (!all && (st.blend[0].color_mask & 7u) != 7u && (st.blend[0].color_mask & 7u)) return pipe_decline(*self, "clear: colour mask");
        if ((all || (st.blend[0].color_mask & 7u)) && clip_rect(st, cs.width, cs.height, r) &&
            !virge_fill(s, t.off, t.pitch, t.cpp, r.x, r.y, r.w, r.h, pack_target(cs.fmt, c.color)))
            return pipe_decline(*self, "clear: colour", t.pitch);
    }
    if (const pipe::Surface& zs = st.zs; (c.mask & abi::kPipeClearDepth) && zs.valid() && (all || st.ds.depth_write)) {
        if (!target(s, zs, t) || zs.fmt != PipeFmt::kZ16Unorm) return pipe_decline(*self, "clear: depth layout", zs.width);
        // plain 16-bit depth (Mesa 7.0 s3v_span.c:132, s3v_state.c:250)
        const auto zv = static_cast<uint32_t>(static_cast<double>(fm::clamp(c.depth, 0.0f, 1.0f)) * 65535.0 + 0.5);
        if (clip_rect(st, zs.width, zs.height, r) && !virge_fill(s, t.off, t.pitch, 2, r.x, r.y, r.w, r.h, zv))
            return pipe_decline(*self, "clear: depth", t.pitch);
    }
    return true;
}

// Copies of one format and size with the BitBLT engine
bool pipe_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr, abi::PipeFilter, bool mirror_x,
               bool mirror_y) {
    VirgeDev* s = dev_of(self);
    Target d, r;
    if (mirror_x || mirror_y || ds.fmt != ss.fmt || dr.w != sr.w || dr.h != sr.h) return pipe_decline(*self, "blit: scaled, mirrored or converting");
    if (ds.driver_zs || ss.driver_zs || !target(s, ds, d) || !target(s, ss, r) || d.cpp > 3) return pipe_decline(*self, "blit: layout");
    if (!virge_copy(s, d.off, d.pitch, dr.x, dr.y, r.off, r.pitch, sr.x, sr.y, sr.w, sr.h, d.cpp)) return pipe_decline(*self, "blit: surfaces", d.pitch);
    return true;
}

// --- triangles ---
struct Draw {
    uint32_t state[kTriStateRegs] = {}; // Z_BASE to CMD_SET, without the texture level
    Stage st;
    uint32_t unit = 0, first = 0, last = 0; // texture unit, levels
    TexFmt f;
    uint32_t tex_base = 0; // of the texture
    float c_thresh = 0.0f;
    bool wrap = false, fog = false, sum = false, mip = false, one_row = false;
    abi::PipeFilter mag = abi::PipeFilter::kNearest, min = abi::PipeFilter::kNearest;
    float bias = 0.0f, min_lod = 0.0f, max_lod = 0.0f;
    uint32_t tw = 0, th = 0; // base level
};

enum : uint32_t { kZBase, kDstBase, kClipLr, kClipTb, kStride, kZStride, kTexBase, kTexBorder, kFog, kColor0, kColor1, kCmd };

// False: nothing to draw, or with `failed` set nothing the hardware can do; query: the padding stays as it is
bool prepare(VirgeDev* s, const pipe::State& st, Draw& d, bool& failed, bool query = false) {
    const FbDev* dev = &s->base;
    const pipe::Surface &cs = st.color[0], &zs = st.zs;
    Target ct, zt;
    failed = true;
    if (!st.ncolor || !cs.valid()) return pipe_decline(*dev, "draw: no colour target");
    if (!target(s, cs, ct) || !target_fmt(cs.fmt)) return pipe_decline(*dev, "draw: target", static_cast<uint32_t>(cs.fmt));
    const bool depth = zs.valid();
    if (depth && (!target(s, zs, zt) || zs.fmt != PipeFmt::kZ16Unorm)) return pipe_decline(*dev, "draw: depth", static_cast<uint32_t>(zs.fmt));
    uint32_t w = cs.width, h = cs.height;
    if (depth) w = w < zs.width ? w : zs.width, h = h < zs.height ? h : zs.height;
    failed = false;
    pipe::Rect r;
    if (!clip_rect(st, w, h, r)) return false;

    const bool ztest = st.ds.depth_test && depth;
    if (ztest && st.ds.depth_func == abi::PipeCompare::kNever) return false; // compare mode 000 turns the Z buffer off
    if (st.ff->alpha_func == abi::PipeCompare::kNever) return false;
    if (st.ff->alpha_func != abi::PipeCompare::kAlways) note(dev, "alpha test");
    if (st.ds.stencil) note(dev, "stencil");
    if ((st.blend[0].color_mask & 7u) != 7u) note(dev, "colour mask");
    if (st.blend[0].logic && st.blend[0].logic_op != abi::PipeLogicOp::kCopy) note(dev, "logic operation");

    // blending: the source alpha over the target, nothing else
    using F = abi::PipeBlendFactor;
    const pipe::Blend& bl = st.blend[0];
    bool blend = false;
    if (bl.enable && !bl.logic) {
        const bool over = bl.src_rgb == F::kSrcAlpha && bl.dst_rgb == F::kOneMinusSrcAlpha && bl.eq_rgb == abi::PipeBlendEq::kAdd;
        const bool none = bl.src_rgb == F::kOne && bl.dst_rgb == F::kZero && bl.eq_rgb == abi::PipeBlendEq::kAdd;
        if (over) blend = true;
        else if (!none) note(dev, bl.eq_rgb != abi::PipeBlendEq::kAdd ? "blend equation" : "blend factor");
    }

    // the texture of one unit
    uint32_t units = tnl::tex_units(st);
    if (units) {
        const auto u = static_cast<uint32_t>(__builtin_ctz(units));
        if (units & (units - 1u)) note(dev, "another texture unit");
        const pipe::TexBinding& b = st.tex[1][u];
        if (!b.tex.driver_layout || !tex_ok(b.tex, d.f)) {
            note(dev, "texture of this size or format");
        } else {
            const abi::PipeTexEnv& e = st.ff->unit[u].env;
            if (e.shift_rgb || e.shift_a) note(dev, "texture environment scale");
            if (!stage(Env{e, u}, d.st)) note(dev, "texture environment"), d.st = Stage{kDoLit, kBlendModulate, true, true, true};
            d.unit = u;
        }
    }
    const pipe::TexBinding& b = st.tex[1][d.unit];
    uint32_t cmd = kCmd3d | kCmdAutoexec | kCmdHwClip | dest_fmt(ct.cpp);
    if (d.st.tex) {
        const pipe::Texture& t = b.tex;
        const pipe::Sampler& m = b.samp;
        const uint32_t top = t.levels - 1u;
        d.first = t.base_level < top ? t.base_level : top;
        d.last = t.max_level < top ? t.max_level : top;
        d.last = d.last > d.first ? d.last : d.first;
        d.mip = m.mip != abi::PipeMipFilter::kNone && d.last > d.first;
        d.mag = m.mag, d.min = tnl::min_filter(m), d.bias = m.lod_bias, d.min_lod = m.min_lod, d.max_lod = m.max_lod;
        d.tw = dim(t.width, d.first), d.th = dim(t.height, d.first);
        // GL 1.2 3.8.8: c = 0.5 for a linear magnification and a nearest minification filter between levels
        d.c_thresh = m.mag == abi::PipeFilter::kLinear && d.mip && m.min == abi::PipeFilter::kNearest ? 0.5f : 0.0f;
        if (d.mip && m.mip == abi::PipeMipFilter::kLinear) note(dev, "linear filter between levels");
        if (m.max_aniso > 1) note(dev, "anisotropic filter");
        const abi::PipeWrap ws = m.wrap[0], wt = m.wrap[1];
        // other clamps as clamp to the border; GL_CLAMP differs beyond the edges
        if (ws != abi::PipeWrap::kRepeat && ws != abi::PipeWrap::kClampToBorder) note(dev, "texture wrap mode");
        if ((ws == abi::PipeWrap::kRepeat) != (wt == abi::PipeWrap::kRepeat)) note(dev, "different wrap modes for s and t");
        d.wrap = ws == abi::PipeWrap::kRepeat;
        if (!d.wrap && d.f.cmd == kTexArgb8888 && m.border[3] < 1.0f) note(dev, "texture border alpha"); // bits 31-24 are reserved
        d.one_row = t.target == abi::PipeTexTarget::k1D;
        d.tex_base = static_cast<uint32_t>(t.mem.vram);
        // the padding of non-square levels follows the wrap mode and border colour
        const Pad want{kPadMagic | (d.wrap ? kPadRepeat : 0u), border_texel(d.f, m.border)};
        const Pad have = pad_of(s, d.f, t);
        if (!query && (have.mode != want.mode || (!d.wrap && have.border != want.border))) repad(s, d.f, t, want);
        cmd |= d.f.cmd | (d.wrap ? kTexWrap : 0u) | d.st.blend;
        d.state[kTexBorder] = d.f.cmd == kTexArgb8888 ? want.border & 0xffffffu : want.border; // the texels of the padding have its alpha
    }
    d.sum = pipe::color_sum(*st.ff);
    if (d.sum) note(dev, "secondary colour per vertex");
    // fog from the vertex alpha: textured triangles whose blending does not take it (databook 15.4.8.4)
    if (st.ff->fog != abi::PipeFog::kOff) {
        d.fog = d.st.tex && (!blend || (d.st.alpha_tex && !d.st.lit));
        if (!d.fog) note(dev, "fog");
    }
    if (blend) cmd |= d.st.tex && d.st.alpha_tex ? kAlphaTex : kAlphaSrc;
    if (d.fog) cmd |= kFogOn;
    cmd |= ztest ? zcmp(st.ds.depth_func) | kZOn | (st.ds.depth_write ? kZUpdate : 0u) : kZOff;
    d.state[kZBase] = depth ? zt.off : 0u, d.state[kZStride] = depth ? zt.pitch : 8u;
    d.state[kDstBase] = ct.off;
    d.state[kClipLr] = r.x << 16 | (r.x + r.w - 1u), d.state[kClipTb] = r.y << 16 | (r.y + r.h - 1u);
    d.state[kStride] = ct.pitch << 16;
    const float fc[4] = {st.ff->fog_color[0], st.ff->fog_color[1], st.ff->fog_color[2], 1.0f};
    d.state[kFog] = pack_constant(fc) & 0xffffffu; // RGB888 (databook 19-28)
    d.state[kCmd] = cmd;
    return true;
}

// Saturating conversion: extreme 1/w values exceed the fixed-point range
int32_t fixed32(double f, bool& range) {
    if (f >= 2147483647.0) return range = false, INT32_MAX;
    if (f <= -2147483648.0) return range = false, INT32_MIN;
    return static_cast<int32_t>(f);
}
uint32_t u32(int32_t v) { return static_cast<uint32_t>(v); }
int32_t near(double v) { return v >= 32767.0 ? 32767 : v <= -32768.0 ? -32768 : static_cast<int32_t>(fm::floor_d(v + 0.5)); } // colours rounded, less drift across a row
uint32_t pack_delta(int32_t hi, int32_t lo) { return (u32(hi) << 16 & 0xffff0000u) | (u32(lo) & 0xffffu); }

// Level of a triangle (GL 1.2 3.8.5-3.8.8 at its centroid) and whether the minification filter applies
uint32_t pick_level(const Draw& d, const float (&x)[3], const float (&y)[3], const double (&u)[3], const double (&v)[3], const double (&q)[3], bool& minify) {
    minify = false;
    const double x1 = x[1] - x[0], y1 = y[1] - y[0], x2 = x[2] - x[0], y2 = y[2] - y[0], area = x1 * y2 - x2 * y1;
    const double qc = (q[0] + q[1] + q[2]) / 3.0;
    if (area == 0.0 || !(qc > 0.0)) return d.first;
    const double uc = (u[0] + u[1] + u[2]) / 3.0 / qc, vc = (v[0] + v[1] + v[2]) / 3.0 / qc, ia = 1.0 / area;
    const double dqdx = ((q[1] - q[0]) * y2 - (q[2] - q[0]) * y1) * ia, dqdy = ((q[2] - q[0]) * x1 - (q[1] - q[0]) * x2) * ia;
    const double dudx = (((u[1] - u[0]) * y2 - (u[2] - u[0]) * y1) * ia - uc * dqdx) / qc;
    const double dudy = (((u[2] - u[0]) * x1 - (u[1] - u[0]) * x2) * ia - uc * dqdy) / qc;
    const double dvdx = (((v[1] - v[0]) * y2 - (v[2] - v[0]) * y1) * ia - vc * dqdx) / qc;
    const double dvdy = (((v[2] - v[0]) * x1 - (v[1] - v[0]) * x2) * ia - vc * dqdy) / qc;
    const double rx = dudx * dudx + dvdx * dvdx, ry = dudy * dudy + dvdy * dvdy, rho2 = rx > ry ? rx : ry;
    float lambda = rho2 > 0.0 ? 0.5f * fm::log2(static_cast<float>(rho2)) : -1e30f;
    lambda = fm::clamp(lambda + d.bias, d.min_lod, d.max_lod);
    if (!(lambda > d.c_thresh)) return d.first;
    minify = true;
    if (!d.mip || !(lambda > 0.5f)) return d.first;
    const float n = static_cast<float>(d.last - d.first);
    const uint32_t i = lambda < n + 0.5f ? static_cast<uint32_t>(fm::ceil(lambda + 0.5f)) - 1u : d.last - d.first;
    return d.first + i;
}

struct Vert {
    float x, y, z;
    double wq, s, t; // 1/w with q, coordinates after the divide by q
    double c[4];     // A R G B
};

// The register block of one triangle; false: no rows to draw
bool setup(const Draw& d, const Vert* const (&vv)[3], uint32_t level, uint32_t* out, uint32_t& n, bool& affine, bool& range) {
    // sort by y, the engine draws rows upwards from the lowest vertex
    const Vert* v[3] = {vv[0], vv[1], vv[2]};
    for (int i = 0; i < 2; ++i)
        for (int j = 0; j < 2 - i; ++j)
            if (v[j]->y < v[j + 1]->y) {
                const Vert* t = v[j];
                v[j] = v[j + 1], v[j + 1] = t;
            }
    double x[3], z[3];
    float fy[3];
    int32_t y[3];
    for (int i = 0; i < 3; ++i) {
        x[i] = (static_cast<double>(v[i]->x) - 0.5) * 1048576.0; // S11.20, the left corner of the pixel
        fy[i] = v[i]->y;
        y[i] = static_cast<int32_t>(fm::ceil(fy[i] - 0.5f)) - 1; // the lowest row whose centre lies above the vertex
        const double zv = static_cast<double>(v[i]->z) * 65535.0 + 0.5; // the engine truncates: rounded to 16 bits
        z[i] = (zv < 65535.99 ? zv : 65535.99) * 32768.0;
    }
    const int32_t dy02 = y[0] - y[2], dy01 = y[0] - y[1], dy12 = y[1] - y[2];
    if (dy02 <= 0) return false;
    const double fd02 = fy[0] - fy[2], fd01 = fy[0] - fy[1], fd12 = fy[1] - fy[2], ydiff = fy[0] - (y[0] + 0.5);
    const double delt02 = (x[2] - x[0]) / fd02, delt01 = fd01 > 0.0 ? (x[1] - x[0]) / fd01 : 0.0, delt12 = fd12 > 0.0 ? (x[2] - x[1]) / fd12 : 0.0;
    // width at the middle vertex; its sign is the scan direction
    double width = x[1] - (fd01 * delt02 + x[0]);
    uint32_t lr = 0;
    if (width > 0.0) lr = 0x80000000u;
    else width = -width;
    const double wpx = width / 1048576.0;
    // derivatives along the rows are stepped from the second row on, edges after their first one: unused ones may saturate
    bool unused = true;
    bool& ry = dy02 > 1 ? range : unused;
    bool& rx = wpx >= 1.0 ? range : unused; // narrower than a pixel: the steepest step is the closest
    n = 0;
    if (d.st.tex) {
        const uint32_t pw = dim(d.tw, level - d.first);
        const uint32_t ph = dim(d.th, level - d.first), sq = square_log2(d.f, pw, ph);
        const double size = static_cast<double>(1u << sq);
        double su[3], sv[3], ru[3], rv[3], rw[3], baseu = 0, basev = 0, scale = 1;
        for (int i = 0; i < 3; ++i) su[i] = v[i]->s * pw, sv[i] = v[i]->t * ph;
        auto min3 = [](const double (&a)[3]) { return a[0] < a[1] ? (a[0] < a[2] ? a[0] : a[2]) : (a[1] < a[2] ? a[1] : a[2]); };
        const double umin = min3(su), vmin = min3(sv);
        auto fl = [](double a) { return fm::floor_d(a); };
        // affine commands when all vertices share w, while U = texel * 2^(27 - s) fits
        affine = v[0]->wq == v[1]->wq && v[0]->wq == v[2]->wq;
        uint32_t tbu = 0, tbv = 0;
        if (affine) {
            // without wrapping the engine samples the texture at 8 to 9 widths (measured)
            baseu = d.wrap ? fl(umin / size) * size : -8.0 * size, basev = d.wrap ? fl(vmin / size) * size : -8.0 * size;
            scale = static_cast<double>(1u << (27u - sq));
            for (int i = 0; i < 3; ++i)
                if ((su[i] - baseu) * scale >= 2147483647.0 || (sv[i] - basev) * scale >= 2147483647.0) affine = false;
            for (int i = 0; i < 3; ++i) rw[i] = 1.0;
        }
        if (!affine) {
            double wmax = v[0]->wq;
            for (int i = 1; i < 3; ++i) wmax = v[i]->wq > wmax ? v[i]->wq : wmax;
            baseu = d.wrap ? fl(umin) : 0.0, basev = d.wrap ? fl(vmin) : 0.0;
            auto tex_base = [sq](double b) {
                const int32_t sz = 1 << sq, t = ((static_cast<int32_t>(b) % sz) + sz) % sz;
                return static_cast<uint32_t>(t) << (16u - sq);
            };
            tbu = d.wrap ? tex_base(baseu) : 8u << 16, tbv = d.wrap ? tex_base(basev) : 8u << 16;
            // U*W / W = texel / 128, levels below 8x8 addressed as 8x8 (measured); W relative to the nearest vertex
            scale = static_cast<double>(1u << (20u + (sq > 3u ? sq : 3u) - sq));
            for (int i = 0; i < 3; ++i) rw[i] = v[i]->wq / wmax;
        }
        for (int i = 0; i < 3; ++i) ru[i] = (su[i] - baseu) * rw[i] * scale, rv[i] = (sv[i] - basev) * rw[i] * scale, rw[i] *= 134217728.0;
        const double duy = (ru[2] - ru[0]) / fd02, dvy = (rv[2] - rv[0]) / fd02, dwy = (rw[2] - rw[0]) / fd02;
        double dux = 0, dvx = 0, dwx = 0;
        if (wpx > 0.0) dux = (ru[1] - (fd01 * duy + ru[0])) / wpx, dvx = (rv[1] - (fd01 * dvy + rv[0])) / wpx, dwx = (rw[1] - (fd01 * dwy + rw[0])) / wpx;
        out[n++] = tbv, out[n++] = tbu;
        out[n++] = u32(fixed32(dwx, rx)), out[n++] = u32(fixed32(dwy, ry)), out[n++] = u32(fixed32(rw[0] + ydiff * dwy, range));
        out[n++] = 0; // no interpolation between levels
        out[n++] = u32(fixed32(dvx, rx)), out[n++] = u32(fixed32(dux, rx)), out[n++] = 0;
        out[n++] = u32(fixed32(dvy, ry)), out[n++] = u32(fixed32(duy, ry)), out[n++] = 0;
        out[n++] = u32(fixed32(rv[0] + ydiff * dvy, range)), out[n++] = u32(fixed32(ru[0] + ydiff * duy, range));
    }
    int32_t cy[4], cx[4] = {};
    for (int i = 0; i < 4; ++i) {
        cy[i] = near(static_cast<double>((v[2]->c[i] - v[0]->c[i]) * 128) / fd02);
        if (wpx > 0.0) cx[i] = near((v[1]->c[i] * 128 - (fd01 * cy[i] + v[0]->c[i] * 128)) / wpx);
    }
    auto start = [&](int i) { return near(ydiff * cy[i] + v[0]->c[i] * 128); };
    out[n++] = pack_delta(cx[2], cx[3]), out[n++] = pack_delta(cx[0], cx[1]);
    out[n++] = pack_delta(cy[2], cy[3]), out[n++] = pack_delta(cy[0], cy[1]);
    out[n++] = (u32(start(2)) << 16 & 0x7fff0000u) | (u32(start(3)) & 0x7fffu);
    out[n++] = (u32(start(0)) << 16 & 0x7fff0000u) | (u32(start(1)) & 0x7fffu);
    const double dzy = (z[2] - z[0]) / fd02, dzx = wpx > 0.0 ? (z[1] - (fd01 * dzy + z[0])) / wpx : 0.0;
    out[n++] = u32(fixed32(dzx, rx)), out[n++] = u32(fixed32(dzy, ry)), out[n++] = u32(fixed32(dzy * ydiff + z[0], range));
    out[n++] = u32(fixed32(delt12, dy12 > 1 ? range : unused)), out[n++] = u32(fixed32(x[1] + (fy[1] - (y[1] + 0.5)) * delt12, dy12 ? range : unused));
    out[n++] = u32(fixed32(delt01, dy01 > 1 ? range : unused)), out[n++] = u32(fixed32(x[0] + ydiff * delt01, dy01 ? range : unused));
    out[n++] = u32(fixed32(delt02, ry)), out[n++] = u32(fixed32(x[0] + ydiff * delt02, range));
    out[n++] = u32(y[0]);
    out[n++] = (u32(dy01) & 0x7ffu) << 16 | (u32(dy12) & 0x7ffu) | lr;
    return true;
}

// Colour steps have 7 fraction bits: triangles with colours across more than kSplit pixels are halved at their longest
// edge, screen linear as the engine interpolates, coordinates linear with w
constexpr float kSplit = 256.0f;
void emit(VirgeDev* s, const Draw& d, const uint32_t (&base)[kTriStateRegs], uint32_t level, const Vert (&t)[3], uint32_t depth, bool& range) {
    bool flat = true;
    for (int i = 0; i < 4; ++i) flat &= t[0].c[i] == t[1].c[i] && t[0].c[i] == t[2].c[i];
    int e = 0;
    float longest = 0.0f;
    for (int i = 0; i < 3; ++i) {
        const Vert &a = t[i], &b = t[(i + 1) % 3];
        const float l = fm::max(fm::fabs(a.x - b.x), fm::fabs(a.y - b.y));
        if (l > longest) longest = l, e = i;
    }
    if (!flat && longest > kSplit && depth < 12) {
        const Vert &a = t[e], &b = t[(e + 1) % 3], &o = t[(e + 2) % 3];
        Vert m;
        m.x = (a.x + b.x) * 0.5f, m.y = (a.y + b.y) * 0.5f, m.z = (a.z + b.z) * 0.5f, m.wq = (a.wq + b.wq) * 0.5;
        m.s = (a.s * a.wq + b.s * b.wq) * 0.5 / m.wq, m.t = (a.t * a.wq + b.t * b.wq) * 0.5 / m.wq;
        for (int i = 0; i < 4; ++i) m.c[i] = (a.c[i] + b.c[i]) * 0.5;
        const Vert h0[3] = {a, m, o}, h1[3] = {m, b, o};
        emit(s, d, base, level, h0, depth + 1, range), emit(s, d, base, level, h1, depth + 1, range);
        return;
    }
    uint32_t block[kTriTexDwords], state[kTriStateRegs], n = 0;
    bool affine = false;
    const Vert* vv[3] = {&t[0], &t[1], &t[2]};
    if (!setup(d, vv, level, block, n, affine, range) || !s) return;
    __builtin_memcpy(state, base, sizeof state);
    state[kCmd] |= do_cmd(!d.st.tex ? kDoGouraud : affine ? d.st.cmd - 4u : d.st.cmd);
    if (!s->tri_valid || __builtin_memcmp(state, s->tri_state, sizeof state)) {
        virge_regs(s, kTriZBase, state, kTriStateRegs);
        __builtin_memcpy(s->tri_state, state, sizeof state), s->tri_valid = true;
    }
    virge_regs(s, d.st.tex ? kTriTex : kTriGouraud, block, n);
    ++s->triangles;
}

// The triangles of b, false when a value is beyond the range of the engine; s null: only that answer
bool triangles(VirgeDev* s, const Draw& d, const pipe::State& st, const tnl::Batch& b) {
    bool range = true;
    Vert vert[3];
    for (uint32_t first = 0; first + 3 <= b.verts; first += 3) {
        float xs[3], ys[3];
        double us[3], vs[3], qs[3];
        for (uint32_t k = 0; k < 3; ++k) {
            const tnl::Vertex& tv = b.vertex(first + k);
            Vert& o = vert[k];
            o.x = tv.x, o.y = tv.y, o.z = tv.z;
            const uint32_t argb = d.sum ? tnl::color_with_spec(tv) : tv.argb;
            o.c[0] = d.fog ? tv.spec >> 24 : argb >> 24;
            o.c[1] = argb >> 16 & 255, o.c[2] = argb >> 8 & 255, o.c[3] = argb & 255;
            o.wq = tv.rhw, o.s = o.t = 0;
            if (d.st.tex && d.unit < b.units) {
                const float* tc = b.tex(first + k, d.unit);
                o.wq = static_cast<double>(tv.rhw) * tc[3], o.s = static_cast<double>(tc[0]) / tc[3], o.t = static_cast<double>(tc[1]) / tc[3];
                if (d.one_row) o.t = 0.5; // the centre of the one row
            }
            xs[k] = o.x, ys[k] = o.y, us[k] = o.s * d.tw * o.wq, vs[k] = o.t * d.th * o.wq, qs[k] = o.wq;
        }
        uint32_t level = d.first, state[kTriStateRegs];
        __builtin_memcpy(state, d.state, sizeof state);
        if (d.st.tex) {
            bool minify = false;
            level = pick_level(d, xs, ys, us, vs, qs, minify);
            const uint32_t pw = dim(d.tw, level - d.first), ph = dim(d.th, level - d.first), sq = square_log2(d.f, pw, ph);
            const abi::PipeFilter filt = minify ? d.min : d.mag;
            state[kTexBase] = d.tex_base + tex_level_offset(d.f, st.tex[1][d.unit].tex, level);
            state[kStride] |= d.f.bytes << sq;
            state[kCmd] |= sq << 8 | (filt == abi::PipeFilter::kLinear ? kFilterLinear : kFilterNearest);
        }
        emit(s, d, state, level, vert, 0, range);
    }
    return range;
}

bool draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    VirgeDev* s = dev_of(self);
    Draw d;
    bool failed;
    if (!prepare(s, st, d, failed)) return !failed;
    if (b.verts < 3) return true;
    if (!triangles(s, d, st, b)) note(self, "texture coordinate range");
    s->dirty_3d = true, ++s->draws;
    return true;
}

void pipe_caps(FbDev*, abi::PipeCaps& c) {
    auto bit = [](auto e) { return 1u << static_cast<uint32_t>(e); };
    using F = abi::PipeBlendFactor;
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed), c.features = abi::kPipeFeatHw;
    c.max_tex_size = 1u << kMaxTexLog2, c.max_fs_units = 1, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(64.0f);
    c.env_ops = bit(PipeEnvOp::kReplace) | bit(PipeEnvOp::kModulate) | bit(PipeEnvOp::kAdd);
    c.blend_src = bit(F::kOne) | bit(F::kSrcAlpha), c.blend_dst = bit(F::kZero) | bit(F::kOneMinusSrcAlpha);
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd), c.stencil_ops = 0;
    c.tex_wraps = bit(abi::PipeWrap::kRepeat) | bit(abi::PipeWrap::kClampToBorder);
    c.fixed_flags = 0, c.target_align = 0;
}

uint32_t pipe_fmt_caps(FbDev*, PipeFmt f) {
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    TexFmt tf;
    if (tex_fmt(f, tf)) c |= abi::kFmtCapFilter;
    if (target_fmt(f)) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    return f == PipeFmt::kZ16Unorm ? c | abi::kFmtCapRender : c;
}

// FbDev::fixed_exact: the notes of prepare, except closest modes of common paths (docs/gpu-3d-interface.md)
bool fixed_exact(FbDev* self, const pipe::State& st) {
    static const char* const kKept[] = {"linear filter between levels", "texture wrap mode", "different wrap modes for s and t", nullptr};
    return fixed_exact_by_notes(*self, [&] {
        Draw d;
        bool failed;
        prepare(dev_of(self), st, d, failed, true);
        self->fixed_batch_check = true;
    }, kKept);
}

// FbDev::fixed_batch_exact: whether the values of the triangles of b are within the engine's range
bool fixed_batch_exact(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    Draw d;
    bool failed, on = false;
    fixed_exact_by_notes(*self, [&] { on = prepare(dev_of(self), st, d, failed, true); });
    return !on || b.verts < 3 || triangles(nullptr, d, st, b) || pipe_decline(*self, "texture coordinate range");
}

// FbDev::cpu_tex_view: a level is the top left of its square, in rows
bool cpu_tex_view(FbDev* self, const pipe::Texture& t, uint32_t level, pipe::TexelView& v) {
    TexFmt f;
    if (t.driver_zs || !t.driver_layout || !tex_ok(t, f) || level >= t.levels || t.mem.vram + tex_size(f, t) > self->vram_bytes) return false;
    const uint32_t pw = dim(t.width, level), ph = dim(t.height, level), sq = square_log2(f, pw, ph);
    v.off = t.mem.vram + tex_level_offset(f, t, level), v.pitch = f.bytes << sq, v.slice = square_bytes(f, sq);
    v.width = pw, v.height = ph, v.fmt = t.fmt;
    return true;
}

} // namespace

void virge_init_pipe(FbDev& b) {
    b.pipe_caps = pipe_caps, b.pipe_fmt_caps = pipe_fmt_caps;
    b.pipe_tex_size = pipe_tex_size, b.pipe_tex_write = pipe_tex_write, b.pipe_tex_read = pipe_tex_read, b.pipe_zs_size = pipe_zs_size;
    b.pipe_clear = pipe_clear, b.pipe_blit = pipe_blit, b.draw_tris = draw_tris;
    b.fixed_exact = fixed_exact, b.fixed_batch_exact = fixed_batch_exact, b.cpu_tex_view = cpu_tex_view;
    b.tex_pitch_align = 8;
    // S11.20 x and 11-bit rows from the top: tnl keeps vertices on the target's side of the origin
    b.tnl_coord_min = 0.0f, b.tnl_coord_max = static_cast<float>(kMaxCoord - 1u);
}

} // namespace fb::virge
