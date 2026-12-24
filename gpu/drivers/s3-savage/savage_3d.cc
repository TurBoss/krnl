// S3 Savage family: fixed-function 3D through the BCI (PipeLevel::kFixed), tiled targets and textures
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/s3-savage/state.h"
#include "core/util/sw_tex.h"

namespace fb::savage {

namespace {

// --- the aperture, in words as it may swap their bytes ---
void vram_bytes(SavageDev* s, uint64_t at, uint8_t* data, uint32_t n, bool write) {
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

// Rows of a rectangle of a tiled surface, in pieces of tile rows; out rows are `pitch` apart
bool tiled_rows(SavageDev* s, uint64_t base, uint32_t spitch, uint32_t cpp, const pipe::Rect& r, uint8_t* out, uint32_t pitch, bool write) {
    if (base + tile_at(r.x + r.w - 1u, r.y + r.h - 1u, spitch, cpp) + cpp > s->base.vram_bytes) return false;
    for (uint32_t j = 0; j < r.h; ++j)
        for (uint32_t x = r.x, end = r.x + r.w; x < end;) {
            const uint32_t in_tile = (kTilePitch - x * cpp % kTilePitch) / cpp, n = end - x < in_tile ? end - x : in_tile;
            vram_bytes(s, base + tile_at(x, r.y + j, spitch, cpp), out + size_t{j} * pitch + (x - r.x) * cpp, n * cpp, write);
            x += n;
        }
    sav_mb();
    return true;
}

bool target_fmt(PipeFmt f) { return f == PipeFmt::kB8G8R8A8Unorm || f == PipeFmt::kB5G6R5Unorm; }
bool depth_fmt(const SavageDev* s, PipeFmt f) { return f == PipeFmt::kZ16Unorm || (f == PipeFmt::kZ24UnormS8Uint && !s->s3d()); }

// --- colour BOs in the tiled layout, the only one the 3D engine draws to ---
bool color_layout(FbDev* self, ColorSurf& c) {
    const SavageDev* s = dev_of(self);
    if (!target_fmt(c.fmt) || !c.width || !c.height || c.width > kMax3d || c.height > kMax3d) return false;
    const uint32_t cpp = pipe::fmt_info(c.fmt).bytes;
    c.tiling = kTilingDest, c.pitch = tile_pitch(c.width, cpp), c.align = 4096, c.bytes = tile_bytes(c.pitch, c.height);
    c.shows = s->family != Family::kSuperSavage && c.pitch <= 0x1fffu; // its tiled scanout is not done
    return true;
}

bool color_show(FbDev* self, const ColorSurf& c, bool vsync) {
    SavageDev* s = dev_of(self);
    const uint32_t cpp = pipe::fmt_info(c.fmt).bytes;
    if (cpp != self->bpp / 8u || c.width != self->width || c.height < self->height) return false;
    return savage_scanout(s, static_cast<uint32_t>(c.vram_off), c.tiling ? c.pitch : self->pitch, cpp, c.tiling != 0, vsync);
}

bool color_cpu_begin(FbDev* self, const ColorSurf& c, const pipe::Rect& r, bool keep, CpuRows& out) {
    SavageDev* s = dev_of(self);
    const uint32_t cpp = pipe::fmt_info(c.fmt).bytes;
    if (c.tiling != kTilingDest || !r.w || !r.h || !s->view.resize(size_t{r.w} * r.h * cpp)) return false;
    savage_wait_idle(self);
    if (keep && !tiled_rows(s, c.vram_off, c.pitch, cpp, r, s->view.data(), r.w * cpp, false)) return false;
    out.at = s->view.data(), out.pitch = r.w * cpp;
    return true;
}

void color_cpu_end(FbDev* self, const ColorSurf& c, const pipe::Rect& r, bool written) {
    SavageDev* s = dev_of(self);
    const uint32_t cpp = pipe::fmt_info(c.fmt).bytes;
    if (written && s->view.size() >= size_t{r.w} * r.h * cpp) tiled_rows(s, c.vram_off, c.pitch, cpp, r, s->view.data(), r.w * cpp, true);
}

bool color_read(FbDev* self, const ColorSurf& c, const pipe::Rect& r, uint8_t* out, uint32_t pitch) {
    SavageDev* s = dev_of(self);
    if (c.tiling != kTilingDest) return false;
    savage_wait_idle(self);
    return tiled_rows(s, c.vram_off, c.pitch, pipe::fmt_info(c.fmt).bytes, r, out, pitch, false);
}

// --- depth in the same tiles ---
uint64_t pipe_zs_size(FbDev* self, PipeFmt f, uint32_t w, uint32_t h, uint32_t) {
    const SavageDev* s = dev_of(self);
    if (!depth_fmt(s, f) || !w || !h || w > kMax3d || h > kMax3d) return 0;
    const uint32_t pitch = tile_pitch(w, pipe::fmt_info(f).bytes);
    return pitch / kTilePitch <= 63u ? tile_bytes(pitch, h) : 0; // ZBufOffset has 6 bits of tiles
}

// --- textures ---
bool tex_ok(const SavageDev* s, const pipe::Texture& t, TexFmt& f) {
    const bool flat = t.target == abi::PipeTexTarget::k2D || t.target == abi::PipeTexTarget::k1D;
    return flat && t.samples == 1 && t.depth == 1 && t.width && t.height && t.width <= 2048 && t.height <= 2048 && pow2(t.width) &&
           pow2(t.height) && t.levels <= 12 && tex_fmt(s, t.fmt, f);
}

uint64_t pipe_tex_size(FbDev* self, const pipe::Texture& t) {
    TexFmt f;
    return tex_ok(dev_of(self), t, f) ? tex_size(f, t) : 0;
}

bool tex_region(SavageDev* s, const pipe::Texture& t, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    if (t.driver_zs) {
        const uint32_t cpp = pipe::fmt_info(t.fmt).bytes;
        return tiled_rows(s, t.mem.vram, tile_pitch(t.width, cpp), cpp, {x, y, w, h}, data, w * cpp, write);
    }
    TexFmt f;
    if (!t.driver_layout || !tex_ok(s, t, f) || level >= t.levels) return false;
    const uint32_t pw = dim(t.width, level), ph = dim(t.height, level), b = f.block ? 4u : 1u;
    const uint64_t base = t.mem.vram + tex_level_offset(f, t, level);
    if (t.mem.vram + tex_size(f, t) > s->base.vram_bytes || x + w > pw || y + h > ph) return false;
    uint32_t copies[16];
    const uint32_t n = write ? tex_copies(f, pw, ph, copies, 16) : 1u;
    if (!write) copies[0] = 0;
    const uint32_t bw = (w + b - 1u) / b, bh = (h + b - 1u) / b;
    x /= b, y /= b;
    for (uint32_t j = 0; j < bh; ++j)
        for (uint32_t i = 0; i < bw; ++i) {
            const uint32_t at = tex_texel(f, pw, ph, x + i, y + j);
            for (uint32_t k = 0; k < n; ++k) vram_bytes(s, base + at + copies[k], data + (size_t{j} * bw + i) * f.bytes, f.bytes, write);
        }
    sav_mb();
    return true;
}

bool pipe_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data) {
    savage_wait_idle(self);
    return tex_region(dev_of(self), t, level, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true);
}

bool pipe_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, void* data) {
    savage_wait_idle(self);
    return tex_region(dev_of(self), t, level, x, y, w, h, static_cast<uint8_t*>(data), false);
}

// --- surfaces of the pipe ---
struct Target {
    uint32_t off = 0, pitch = 0, cpp = 0;
    bool tiled = false;
};
bool target(const pipe::Surface& s, Target& t) {
    if (!s.valid()) return false;
    t.cpp = pipe::fmt_info(s.fmt).bytes;
    if (s.tiling == kTilingDest) t.off = static_cast<uint32_t>(s.mem.vram), t.pitch = s.pitch, t.tiled = true;
    else if (s.driver_zs) t.off = static_cast<uint32_t>(s.mem.vram), t.pitch = tile_pitch(s.width, t.cpp), t.tiled = true;
    else if (s.pitch) t.off = static_cast<uint32_t>(s.mem.vram), t.pitch = s.pitch;
    else return false; // a level of a texture
    return true;
}

bool pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& c) {
    SavageDev* s = dev_of(self);
    const bool all = c.mask & abi::kPipeClearNoMasks;
    pipe::Rect r;
    Target t;
    if (const pipe::Surface& cs = st.color[0]; (c.mask & abi::kPipeClearColor) && st.ncolor && cs.valid()) {
        if (!target(cs, t) || !target_fmt(cs.fmt)) return pipe_decline(*self, "clear: colour layout", static_cast<uint32_t>(cs.fmt));
        uint32_t px = pack_constant(c.color);
        if (t.cpp == 2) {
            auto field = [&c](uint32_t i, uint32_t max) { return static_cast<uint32_t>(fm::iround(fm::clamp(c.color[i], 0.0f, 1.0f) * static_cast<float>(max))); };
            px = field(0, 31) << 11 | field(1, 63) << 5 | field(2, 31);
        }
        const uint32_t mask = plane_mask(cs.fmt, all ? 15u : st.blend[0].color_mask);
        if (mask && clip_rect(st, cs.width, cs.height, r) && !savage_fill(s, t.off, t.pitch, t.cpp, t.tiled, r.x, r.y, r.w, r.h, px, mask))
            return pipe_decline(*self, "clear: colour", t.pitch);
    }
    if (const pipe::Surface& zs = st.zs; (c.mask & (abi::kPipeClearDepth | abi::kPipeClearStencil)) && zs.valid()) {
        if (!target(zs, t)) return pipe_decline(*self, "clear: depth layout", zs.width);
        const bool z = (c.mask & abi::kPipeClearDepth) && (all || st.ds.depth_write), z16 = zs.fmt == PipeFmt::kZ16Unorm;
        const double d = static_cast<double>(fm::clamp(c.depth, 0.0f, 1.0f));
        const uint32_t sten = !z16 && (c.mask & abi::kPipeClearStencil) ? (all ? 255u : st.ds.front.writemask) : 0u;
        const auto zv = static_cast<uint32_t>(d * (z16 ? 65535.0 : 16777215.0) + 0.5);
        // Z 23:0, S 31:24 (Mesa 7.0 savagespan.c:129, :172; Mesa stores 1 - z with reversed compares, not a hardware rule)
        const uint32_t px = z16 ? zv : zv | uint32_t{c.stencil} << 24, mask = (z ? (z16 ? 0xffffu : 0xffffffu) : 0u) | sten << 24;
        if (mask && clip_rect(st, zs.width, zs.height, r) && !savage_fill(s, t.off, t.pitch, t.cpp, t.tiled, r.x, r.y, r.w, r.h, px, mask))
            return pipe_decline(*self, "clear: depth", t.pitch);
    }
    return true;
}

// Copies of one format and size with the 2D engine; depth in tiles and texture levels are not linear rows for gpu-srv
bool pipe_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr, abi::PipeFilter, bool mirror_x,
               bool mirror_y) {
    Target d, r;
    if (mirror_x || mirror_y || ds.fmt != ss.fmt || dr.w != sr.w || dr.h != sr.h) return pipe_decline(*self, "blit: scaled, mirrored or converting");
    if (ds.driver_zs || ss.driver_zs || !target(ds, d) || !target(ss, r)) return pipe_decline(*self, "blit: layout");
    if (!savage_copy(dev_of(self), d.off, d.pitch, d.tiled, dr.x, dr.y, r.off, r.pitch, r.tiled, sr.x, sr.y, sr.w, sr.h, d.cpp))
        return pipe_decline(*self, "blit: surfaces", d.pitch);
    return true;
}

// --- triangles ---
struct Draw {
    uint32_t reg[kRegCount] = {};
    uint64_t want = 0; // registers of this family
    Combine c;
    uint32_t skip = 0, words = 0; // of a vertex
    bool c1 = false, w = false;
    float zscale = 1.0f;
};
void put(Draw& d, uint32_t r, uint32_t v) { d.reg[r - kRegFirst] = v, d.want |= uint64_t{1} << (r - kRegFirst); }

// False: nothing to draw, or with `failed` set nothing the hardware can do
bool prepare(SavageDev* s, const pipe::State& st, Draw& d, bool& failed) {
    const FbDev* dev = &s->base;
    const pipe::Surface &cs = st.color[0], &zs = st.zs;
    const bool has_color = st.ncolor && cs.valid();
    Target ct, zt;
    failed = true;
    if (has_color && (!target(cs, ct) || !ct.tiled || !target_fmt(cs.fmt))) return pipe_decline(*dev, "draw: linear target", static_cast<uint32_t>(cs.fmt));
    if (zs.valid() && (!target(zs, zt) || !zt.tiled || !depth_fmt(s, zs.fmt))) return pipe_decline(*dev, "draw: linear depth", static_cast<uint32_t>(zs.fmt));
    if (!has_color && !zs.valid()) return pipe_decline(*dev, "draw: no target");
    uint32_t w = has_color ? cs.width : zs.width, h = has_color ? cs.height : zs.height;
    if (has_color && zs.valid()) w = w < zs.width ? w : zs.width, h = h < zs.height ? h : zs.height;
    if (w > kMax3d || h > kMax3d) return pipe_decline(*dev, "draw: target size", w);
    failed = false;
    pipe::Rect r;
    if (!clip_rect(st, w, h, r)) return false;

    const bool z24 = zs.valid() && zs.fmt == PipeFmt::kZ24UnormS8Uint;
    const bool ztest = st.ds.depth_test && zs.valid(), stencil = st.ds.stencil && z24;
    bool alpha = st.ff->alpha_func != abi::PipeCompare::kAlways;
    if (stencil && alpha) note(dev, "stencil with alpha test"), alpha = false; // the manual: stencil needs the alpha test off
    const bool draw = has_color;
    d.zscale = !zs.valid() ? 1.0f : z24 ? 16777215.0f / 16777216.0f : 65535.0f / 65536.0f;

    // textures and their stages
    uint32_t units = tnl::tex_units(st);
    for (uint32_t n = units; n; n &= n - 1) {
        const auto u = static_cast<uint32_t>(__builtin_ctz(n));
        TexFmt f;
        if (st.tex[1][u].tex.driver_layout && tex_ok(s, st.tex[1][u].tex, f)) continue;
        note(dev, "texture of this size or format"), units &= ~(1u << u);
    }
    d.c = combine(s, st, units);
    TexRegs tr[2];
    for (uint32_t i = 0; i < d.c.stages; ++i) tr[i] = texture_regs(s, st.tex[1][d.c.unit[i]]);

    // blending; a target without alpha reads one, as the Mesa driver has it
    uint32_t src, dst;
    bool reads_dst;
    blend_factors(dev, st, src, dst, reads_dst);
    if (has_color && cs.fmt == PipeFmt::kB5G6R5Unorm) {
        auto one = [](uint32_t f) { return f == 6 ? 1u : f == 7 ? 0u : f; };
        src = one(src), dst = one(dst);
    }
    const bool sum = pipe::color_sum(*st.ff), fog = st.ff->fog != abi::PipeFog::kOff;
    const uint32_t fogctl = fog ? (pack_constant(st.ff->fog_color) & 0xffffffu) | 1u << 28 | 1u << 29 : 0u;
    const uint32_t aref = st.ff->alpha_func == abi::PipeCompare::kNever ? 0u : unorm8(st.ff->alpha_ref);
    const uint32_t dest = (has_color ? ct.pitch : zt.pitch) / kTilePitch | kDestCtrlReserved7 | ((has_color ? ct.off : zt.off) / kTileBytes) << 8 |
                          (has_color && ct.cpp == 4 ? kDestCtrl8888 : 0u);
    const uint32_t zbase = zs.valid() ? zt.off : has_color ? ct.off : 0u, zpitch = (zs.valid() ? zt.pitch : ct.pitch) / kTilePitch;
    const uint32_t zoff = zbase / kTileBytes | (zpitch < 63u ? zpitch : 63u) << 25 | (z24 ? kZBufOffDepth24 : 0u);
    // the Z buffer stays on while nothing is drawn, and for the stencil
    const bool zon = ztest || stencil || !draw;
    const uint32_t zcmp = ztest ? cmp(st.ds.depth_func) : 7u, zupdate = ztest && st.ds.depth_write;
    if (st.ds.depth_test && ztest && st.ds.depth_func == abi::PipeCompare::kNever && !stencil) return false;

    if (s->s3d()) {
        put(d, kS3dTexXprClr, 0x26ae26aeu); // an improbable colour key, transparency is on for alpha tests and blending
        if (d.c.stages) put(d, kS3dTexAddr, tr[0].addr), put(d, kS3dTexDescr, tr[0].descr), put(d, kS3dTexCtrl, tr[0].ctl | 1u << 20);
        else put(d, kS3dTexAddr, 0), put(d, kS3dTexDescr, 0), put(d, kS3dTexCtrl, 1u << 20);
        put(d, kS3dFogCtrl, fogctl);
        put(d, kS3dDrawCtrl, 1u << 2 | (sum ? 1u << 6 : 0u) | dst << 7 | src << 10 | cmp(st.ff->alpha_func) << 14 | (alpha ? 1u << 17 : 0u) | aref << 18 |
                                 (d.c.stages ? d.c.s3d_mode : kS3dModulateAlpha) << 26 | (reads_dst ? 1u << 29 : 0u) | (ztest ? 1u << 30 : 0u));
        put(d, kS3dZBufCtrl, zcmp | (draw ? 1u << 3 : 0u) | zupdate << 4 | (zon ? 1u << 5 : 0u) | (alpha ? 1u << 16 : 0u));
        put(d, kS3dZBufOffset, zoff), put(d, kS3dDestCtrl, dest);
        put(d, kS3dScissorsStart, r.x | r.y << 16), put(d, kS3dScissorsEnd, (r.x + r.w - 1u) | (r.y + r.h - 1u) << 16);
        put(d, kS3dZWatermarks, kZWatermarkS3d), put(d, kS3dDestTexWatermarks, kDestTexWatermark);
        d.words = 8, d.skip = 0, d.c1 = d.w = true;
        return true;
    }

    const pipe::Stencil &sf = st.ds.front, &sb = st.ds.back;
    if (stencil && (sf.func != sb.func || sf.fail != sb.fail || sf.zfail != sb.zfail || sf.zpass != sb.zpass || sf.ref != sb.ref || sf.mask != sb.mask ||
                    sf.writemask != sb.writemask))
        note(dev, "two-sided stencil");
    put(d, kS4DrawLocalCtrl, dst | src << 4 | (alpha ? 1u << 25 : 0u) | (draw ? 1u << 26 : 0u) | zupdate << 27 | (sum ? 1u << 29 : 0u) |
                                 (reads_dst ? 1u << 30 : 0u) | (ztest ? 1u << 31 : 0u));
    constexpr uint32_t kIdle = 0x20f040u; // a unit without a texture, as the Mesa driver leaves it
    const uint32_t ett = 1u << 21;        // texture transparency, which the Mesa driver needs for alpha tests and blending
    uint32_t descr = 0;
    for (uint32_t i = 0; i < 2; ++i) {
        const bool on = i < d.c.stages;
        put(d, kS4TexCtrl0 + i, on ? tr[i].ctl | ett : kIdle);
        put(d, kS4TexAddr0 + i, on ? tr[i].addr : 0u);
        put(d, kS4TexBlend0 + i, on ? d.c.tbc[i] : i ? 0x00870407u : 0x00850405u); // NoTexMap, NoTexMap1
        if (on) descr |= tr[i].descr << (12 * i) | 1u << (25 + i);
    }
    if (d.c.stages == 2) descr |= 1u << 24; // texBLoopEn with the second unit
    put(d, kS4TexDescr, descr);
    put(d, kS4FogCtrl, fogctl);
    put(d, kS4StencilCtrl, stencil ? cmp(sf.func) | 1u << 3 | uint32_t{sf.mask} << 4 | uint32_t{sf.writemask} << 12 | static_cast<uint32_t>(sf.fail) << 20 |
                                         static_cast<uint32_t>(sf.zfail) << 23 | static_cast<uint32_t>(sf.zpass) << 26
                                   : 7u | 0xffu << 4 | 0xffu << 12);
    put(d, kS4ZBufCtrl, zcmp | (zon ? 1u << 5 : 0u) | (stencil ? uint32_t{sf.ref} << 16 : 0u) | 1u << 31);
    put(d, kS4ZBufOffset, zoff), put(d, kS4DestCtrl, dest);
    put(d, kS4DrawCtrl0, r.x | 1u << 11 | r.y << 12 | aref << 24);
    put(d, kS4DrawCtrl1, (r.x + r.w - 1u) | (r.y + r.h - 1u) << 12 | 1u << 26 | cmp(st.ff->alpha_func) << 28 | (alpha ? 1u << 31 : 0u));
    put(d, kS4ZWatermarks, kZWatermarkS4), put(d, kS4DestTexWatermarks, kDestTexWatermark);
    d.c1 = sum || fog, d.w = d.c.stages != 0;
    d.skip = (d.w ? 0u : kSkipW) | (d.c1 ? 0u : kSkipC1) | (d.c.stages > 0 ? 0u : kSkipS0 | kSkipT0) | (d.c.stages > 1 ? 0u : kSkipS1 | kSkipT1);
    d.words = 4u + (d.w ? 1u : 0u) + (d.c1 ? 1u : 0u) + 2u * d.c.stages;
    return true;
}

// Registers that differ from what the engine has, in runs; global ones wait for the 3D engine
void emit_regs(SavageDev* s, const Draw& d) {
    const uint32_t global = s->s3d() ? kS3dFogCtrl : kS4FogTable;
    uint64_t dirty = 0;
    for (uint32_t i = 0; i < kRegCount; ++i)
        if (d.want >> i & 1u && (!(s->hw_valid >> i & 1u) || s->hw[i] != d.reg[i])) dirty |= uint64_t{1} << i;
    // the texture registers of the Savage3D go together
    constexpr uint64_t kS3dTex = uint64_t{7} << (kS3dTexAddr - kRegFirst);
    if (s->s3d() && (dirty & kS3dTex)) dirty |= kS3dTex;
    if (!dirty) return;
    gpu::Vec<uint32_t>& cmd = s->cmd;
    cmd.clear();
    if (dirty >> (global - kRegFirst)) cmd.push(kCmdWait | kWait3d);
    for (uint32_t i = 0; i < kRegCount;) {
        if (!(dirty >> i & 1u)) {
            ++i;
            continue;
        }
        uint32_t n = 0;
        while (i + n < kRegCount && dirty >> (i + n) & 1u) ++n;
        cmd.push(set_regs(kRegFirst + i, n));
        for (uint32_t k = 0; k < n; ++k) cmd.push(d.reg[i + k]), s->hw[i + k] = d.reg[i + k];
        s->hw_valid |= ((uint64_t{1} << n) - 1u) << i;
        i += n;
    }
    savage_bci(s, cmd.data(), static_cast<uint32_t>(cmd.size()));
}

uint32_t fbits(float v) { return fm::bits(v); }

// Whether the q of the second unit is not in proportion to that of the first within a triangle: the divide is in w
bool two_q(const Draw& d, const tnl::Batch& b) {
    for (uint32_t i = 0; d.c.stages > 1 && i < b.verts / 3u * 3u; ++i) {
        const float q0 = b.tex(i, d.c.unit[0])[3], q = b.tex(i, d.c.unit[1])[3];
        if (fm::fabs(q * b.tex(i - i % 3u, d.c.unit[0])[3] - q0 * b.tex(i - i % 3u, d.c.unit[1])[3]) > 1e-6f * fm::fabs(q * q0)) return true;
    }
    return false;
}

bool draw_tris(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    SavageDev* s = dev_of(self);
    Draw d;
    bool failed;
    if (!prepare(s, st, d, failed)) return !failed;
    if (b.verts < 3) return true;
    savage_engine(s, Engine::k3d);
    emit_regs(s, d);
    const uint32_t per = kMaxDrawVerts / 3u * 3u;
    gpu::Vec<uint32_t>& cmd = s->cmd;
    if (two_q(d, b)) note(self, "projective coordinates on two units");
    for (uint32_t first = 0; first + 3 <= b.verts; first += per) {
        const uint32_t n = (b.verts - first) / 3u * 3u < per ? (b.verts - first) / 3u * 3u : per;
        cmd.clear();
        cmd.push(kCmdDrawPrim | kPrimList | n << 16 | d.skip);
        for (uint32_t i = first; i < first + n; ++i) {
            const tnl::Vertex& v = b.vertex(i);
            float q0 = 1.0f;
            if (d.c.stages) q0 = b.tex(i, d.c.unit[0])[3];
            cmd.push(fbits(v.x + kSubpixelX)), cmd.push(fbits(v.y + kSubpixelY)), cmd.push(fbits(v.z * d.zscale));
            // projective coordinates: the divide moves into w, which only the textures see
            if (d.w) cmd.push(fbits(v.rhw * q0));
            cmd.push(v.argb);
            if (d.c1) cmd.push(v.spec);
            for (uint32_t k = 0; k < d.c.stages; ++k) {
                const float* tc = b.tex(i, d.c.unit[k]);
                const float q = tc[3];
                cmd.push(fbits(tc[0] / q)), cmd.push(fbits(tc[1] / q));
            }
            if (s->s3d() && !d.c.stages) cmd.push(0), cmd.push(0);
        }
        savage_bci(s, cmd.data(), static_cast<uint32_t>(cmd.size()));
        s->triangles += n / 3u;
    }
    ++s->draws;
    return true;
}

void pipe_caps(FbDev* self, abi::PipeCaps& c) {
    const SavageDev* s = dev_of(self);
    auto bit = [](auto e) { return 1u << static_cast<uint32_t>(e); };
    c.level = static_cast<uint32_t>(abi::PipeLevel::kFixed), c.features = abi::kPipeFeatHw | (s->s3d() ? 0u : abi::kPipeFeatTexCompressed);
    c.max_tex_size = 2048, c.max_fs_units = s->s3d() ? 1 : 2, c.max_targets = 1, c.max_attribs = pipe::kMaxAttribs;
    c.max_point_size = c.max_line_width = fm::bits(64.0f);
    c.env_ops = bit(PipeEnvOp::kReplace) | bit(PipeEnvOp::kModulate) | bit(PipeEnvOp::kInterpolate) | (s->s3d() ? 0u : bit(PipeEnvOp::kAdd));
    c.blend_src = 0x3f3, c.blend_dst = 0x3cf; // the factors of blend_factors()
    c.blend_eqs = bit(abi::PipeBlendEq::kAdd), c.stencil_ops = s->s3d() ? 0u : 0xffu;
    c.tex_wraps = bit(abi::PipeWrap::kRepeat) | bit(abi::PipeWrap::kClampToEdge) | (s->s3d() ? 0u : bit(abi::PipeWrap::kMirroredRepeat));
    c.fixed_flags = 0, c.target_align = 0;
}

uint32_t pipe_fmt_caps(FbDev* self, PipeFmt f) {
    const SavageDev* s = dev_of(self);
    uint32_t c = pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u; // the CPU reads vertices
    TexFmt tf;
    if (tex_fmt(s, f, tf)) c |= abi::kFmtCapFilter;
    if (target_fmt(f)) c |= abi::kFmtCapRender | abi::kFmtCapBlend;
    return depth_fmt(s, f) ? c | abi::kFmtCapRender : c;
}

// FbDev::fixed_exact: the notes of prepare, except closest modes of common paths (docs/gpu-3d-interface.md)
bool fixed_exact(FbDev* self, const pipe::State& st) {
    static const char* const kKept[] = {"GL_CLAMP with a linear filter", nullptr};
    return fixed_exact_by_notes(*self, [&] {
        Draw d;
        bool failed;
        prepare(dev_of(self), st, d, failed);
        self->fixed_batch_check = d.c.stages > 1;
    }, kKept);
}

// FbDev::fixed_batch_exact: the notes of the vertices of b
bool fixed_batch_exact(FbDev* self, const pipe::State& st, const tnl::Batch& b) {
    Draw d;
    bool failed, on = false;
    fixed_exact_by_notes(*self, [&] { on = prepare(dev_of(self), st, d, failed); });
    return !on || !two_q(d, b) || pipe_decline(*self, "projective coordinates on two units");
}

// A texel of a level in the tiles of the DRI1 driver, or of a 4x4 block
void tile_texel(const pipe::TexelView& v, uint32_t x, uint32_t y, uint32_t, float out[4]) {
    const SavageDev* s = static_cast<const SavageDev*>(v.ctx);
    TexFmt f;
    tex_fmt(s, v.fmt, f);
    const uint32_t bx = f.block ? x / 4u : x, by = f.block ? y / 4u : y;
    const uint8_t* at = reinterpret_cast<const uint8_t*>(const_cast<const uint32_t*>(s->base.pixels)) + v.off + tex_texel(f, v.width, v.height, bx, by);
    if (!gpu::sw::texel_unpack(v.fmt, at, out, (y & 3u) * 4u + (x & 3u))) out[0] = out[1] = out[2] = 0.0f, out[3] = 1.0f;
}

// FbDev::cpu_tex_view: tiled levels, texel by texel
bool cpu_tex_view(FbDev* self, const pipe::Texture& t, uint32_t level, pipe::TexelView& v) {
    TexFmt f;
    if (!t.driver_layout || !tex_ok(dev_of(self), t, f) || level >= t.levels || t.mem.vram + tex_size(f, t) > self->vram_bytes) return false;
    v.off = t.mem.vram + tex_level_offset(f, t, level), v.width = dim(t.width, level), v.height = dim(t.height, level), v.fmt = t.fmt;
    v.slice = tex_size(f, t), v.texel = tile_texel, v.ctx = dev_of(self);
    return true;
}

} // namespace

void savage_init_pipe(FbDev& b) {
    b.pipe_caps = pipe_caps, b.pipe_fmt_caps = pipe_fmt_caps;
    b.pipe_tex_size = pipe_tex_size, b.pipe_tex_write = pipe_tex_write, b.pipe_tex_read = pipe_tex_read, b.pipe_zs_size = pipe_zs_size;
    b.pipe_clear = pipe_clear, b.pipe_blit = pipe_blit, b.draw_tris = draw_tris;
    b.fixed_exact = fixed_exact, b.fixed_batch_exact = fixed_batch_exact, b.cpu_tex_view = cpu_tex_view;
    b.color_layout = color_layout, b.color_show = color_show, b.color_cpu_begin = color_cpu_begin, b.color_cpu_end = color_cpu_end;
    b.color_read = color_read;
}

} // namespace fb::savage
