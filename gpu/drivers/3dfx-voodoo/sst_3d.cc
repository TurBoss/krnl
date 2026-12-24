// 3dfx Voodoo Graphics and Voodoo2: the three buffers of the mode as BOs, their 3D engine through the state of the
// shared Voodoo 3D code, textures through the texture port
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The buffers are fixed per mode (spec 5.96): colour buffers 0 and 1 exchange the front role with swapbufferCMD, the
// aux buffer is buffer 2. gpu-srv places BOs of at most the screen's size on them (hw_bo_place) and shows a colour BO
// by the buffer it is (color_show). The CPU reaches a buffer through the LFB by lfbMode, TMU memory only by writes
// through the texture port (spec 10): sampled textures live in the GPU-only heap, in every TMU at the same address,
// written by packet 5 with the texture state of Glide's download (mesa-remeber tdfx_emit_texload).

#include "drivers/3dfx-voodoo/voodoo_internal.h"

namespace fb::voodoo {

namespace {

constexpr uint32_t kNone = ~0u;

uint32_t slot_of(uint64_t off) {
    for (uint32_t b = 0; b < 3; ++b)
        if (off == sst_slot(b)) return b;
    return kNone;
}

bool fits_mode(const VoodooDev* d, uint32_t w, uint32_t h) { return w && h && w <= d->sst.mode.hdisplay && h <= d->sst.mode.vdisplay; }
uint64_t buf_bytes(const VoodooDev* d) { return uint64_t{d->sst.mem_offset} * 4096u; }

// Bytes of TMU memory every TMU has
uint32_t tex_mem(const VoodooDev* d) {
    uint32_t m = d->sst.tmu_size[0];
    for (uint32_t t = 1; t < d->tmus; ++t) m = d->sst.tmu_size[t] < m ? d->sst.tmu_size[t] : m;
    return m;
}

// The colour buffer of a surface: a BO on buffer 0 or 1, or the LFB view of buffer 0 (the screen)
uint32_t color_buf(const VoodooDev* d, const pipe::Surface& s) {
    if (s.fmt != PipeFmt::kB5G6R5Unorm || s.samples > 1 || !fits_mode(d, s.width, s.height)) return kNone;
    if (s.tiling == kSstTiling) {
        const uint32_t b = slot_of(s.mem.vram);
        return b < 2 ? b : kNone;
    }
    return !s.tiling && !s.driver_zs && s.mem.vram == 0 && s.pitch == kSstLfbStride ? 0u : kNone;
}

bool aux_surface(const VoodooDev* d, const pipe::Surface& s) {
    return s.fmt == PipeFmt::kZ16Unorm && s.driver_zs && s.samples <= 1 && s.mem.vram == sst_slot(2) && fits_mode(d, s.width, s.height);
}

// fastfillCMD in the clip rectangle r: colour1 into the colour buffer of fbz, the depth of zaColor into aux
bool fastfill(VoodooDev* d, uint32_t fbz, const pipe::Rect& r, uint32_t color1, uint32_t depth) {
    Regs g{d, {}, 0};
    g.put(kFbi, kFbzMode, kFbzClip | fbz);
    g.put(kFbi, kClipLeftRight, r.x << 16 | (r.x + r.w));
    g.put(kFbi, kClipBottomTop, r.y << 16 | (r.y + r.h));
    if (fbz & kFbzRgbMask) g.put(kFbi, kColor1, color1);
    if (fbz & kFbzAuxMask) g.put(kFbi, kZaColor, depth);
    g.raw(pkt1(kFastfillCmd, 1), 0);
    return g.send();
}

// --- the buffers as BOs ---

bool sst_color_layout(FbDev* self, ColorSurf& c) {
    const VoodooDev* d = dev_of(self);
    if (c.fmt != PipeFmt::kB5G6R5Unorm || !fits_mode(d, c.width, c.height)) return false;
    c.tiling = kSstTiling, c.pitch = d->sst.tiles * 64u, c.align = 4096, c.bytes = buf_bytes(d);
    c.shows = c.width == d->sst.mode.hdisplay && c.height == d->sst.mode.vdisplay;
    return true;
}

// A BO that may be shown takes the displayed colour buffer first: GL clients draw into their second one first
bool sst_bo_place(FbDev* self, const BoPlace& q, uint64_t& off) {
    VoodooDev* d = dev_of(self);
    SstState& s = d->sst;
    if (self->hw_lost || !s.mode.hdisplay || !fits_mode(d, q.width, q.height) || q.bytes > kSstSlotSpan) return false;
    uint32_t b = kNone;
    if (q.kind == BoKind::kColor && q.color && q.color->tiling == kSstTiling) {
        const uint32_t front = s.front, back = front ^ 1u;
        b = q.scanout && !(s.placed >> front & 1u) ? front : !(s.placed >> back & 1u) ? back : kNone;
    } else if (q.kind == BoKind::kDepth && (!q.pitch || q.pitch <= q.width * 2u) && !(s.placed & 4u)) {
        b = 2;
    }
    if (b == kNone) return false;
    s.placed |= 1u << b, off = sst_slot(b);
    return true;
}

// The last BO of the buffers given back (also at a client's close or exit): the monitor back to the VGA card
void sst_bo_unplace(FbDev* self, uint64_t off, uint64_t) {
    VoodooDev* d = dev_of(self);
    const uint32_t b = slot_of(off);
    if (b == kNone || !(d->sst.placed >> b & 1u)) return;
    d->sst.placed &= ~(1u << b);
    if (!d->sst.placed) sst_relay_release(d);
}

bool sst_color_show(FbDev* self, const ColorSurf& c, bool vsync) {
    const uint32_t b = slot_of(c.vram_off);
    if (c.tiling != kSstTiling || b > 1) return false;
    sst_relay_take(dev_of(self));
    return sst_show(dev_of(self), b, vsync);
}

// The screen back to buffer 0: the client gave it back
bool sst_set_scanout(FbDev* self, uint32_t off, bool vsync) {
    VoodooDev* d = dev_of(self);
    if (off || !d->sst.mode.hdisplay || !sst_show(d, 0, vsync)) return false;
    sst_relay_release(d);
    return true;
}

// Buffer b in the LFB: CPU writes are done before lfbMode changes, the LFB bypasses the command FIFO
bool sst_color_cpu_begin(FbDev* self, const ColorSurf& c, const pipe::Rect& r, bool, CpuRows& out) {
    VoodooDev* d = dev_of(self);
    const uint32_t b = slot_of(c.vram_off);
    if (c.tiling != kSstTiling || b > 1 || self->hw_lost || !fits_mode(d, r.x + r.w, r.y + r.h)) return false;
    vd_wait_idle(self);
    sst_lfb_view(d, b, true);
    out.at = reinterpret_cast<uint8_t*>(const_cast<uint32_t*>(self->pixels)) + size_t{r.y} * kSstLfbStride + size_t{r.x} * 2u;
    out.pitch = kSstLfbStride;
    return true;
}

void sst_color_cpu_end(FbDev* self, const ColorSurf&, const pipe::Rect&, bool written) {
    VoodooDev* d = dev_of(self);
    if (written) vd_mb(), vd_wait_idle(self);
    sst_lfb_view(d, 0, true);
}

uint64_t sst_zs_size(FbDev* self, PipeFmt f, uint32_t w, uint32_t h, uint32_t) {
    const VoodooDev* d = dev_of(self);
    return f == PipeFmt::kZ16Unorm && fits_mode(d, w, h) ? buf_bytes(d) : 0;
}

// A new BO on a buffer: the GPU clears the whole buffer
bool sst_vram_clear(FbDev* self, uint64_t off, uint64_t bytes) {
    VoodooDev* d = dev_of(self);
    const uint32_t b = slot_of(off);
    if (b == kNone || bytes > kSstSlotSpan || self->hw_lost) return false;
    const pipe::Rect r{0, 0, d->sst.mode.hdisplay, d->sst.mode.vdisplay};
    return fastfill(d, b == 2 ? kFbzAuxMask : kFbzRgbMask | sst_role(d, b) << kSstFbzDrawShift, r, 0, 0);
}

// The aux buffer through the LFB: depth reads of read buffer 2, writes in the ZZ format
bool zs_rows(VoodooDev* d, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    if (d->base.hw_lost || !fits_mode(d, x + w, y + h)) return false;
    vd_wait_idle(&d->base);
    sst_lfb_mode(d, (write ? kSstLfbZZ : kSstLfb565) | kSstBufAux << kSstLfbRdBufShift, true);
    auto* lfb = reinterpret_cast<volatile uint8_t*>(d->base.pixels);
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t i = 0; i < w; ++i) px_io(lfb + size_t{y + j} * kSstLfbStride + size_t{x + i} * 2u, data + (size_t{j} * w + i) * 2u, 2, write);
    if (write) vd_mb(), vd_wait_idle(&d->base);
    sst_lfb_view(d, 0, true);
    return true;
}

// --- textures through the texture port ---

// The download state of one level and rows of it, a packet 5 per row and TMU (Glide grTexDownloadMipMapLevelPartial)
struct Download {
    VoodooDev* d;
    uint32_t lod = 0, mode = 0, tlod = 0, base = 0, s_shift = 2; // s_shift: of the word in the address, 3 for 8-bit texels in even words
    bool state(uint32_t t) {
        const uint32_t c[4] = {pkt4(kTextureMode, 0xb, kChipOf[kTmu0 + t]), mode, tlod, base};
        if (!ring_begin(d, Engine::k3d, 4)) return false;
        ring_write(d, c, 4);
        d->shadow_valid[kTmu0 + t][kTextureMode >> 6] &= ~(0xfull << (kTextureMode & 63u)); // the draws send theirs again
        return true;
    }
    // Words first .. first + n - 1 of row T; byte disables of the first and the last word
    bool row(uint32_t t, uint32_t T, uint32_t first, const uint32_t* w, uint32_t n, uint32_t off_first, uint32_t off_last) {
        if (s_shift != 2) { // words at every other address: one packet each
            for (uint32_t i = 0; i < n; ++i)
                if (!row2(t, T, first + i, w + i, 1, 0, 0)) return false;
            return true;
        }
        return row2(t, T, first, w, n, off_first, off_last);
    }
    bool row2(uint32_t t, uint32_t T, uint32_t first, const uint32_t* w, uint32_t n, uint32_t off_first, uint32_t off_last) {
        if (n == 1) off_first = off_last = off_first | off_last;
        const uint32_t h[2] = {kCvgPkt5Tex | n << kCvgPkt5WordsShift | kCvgPkt5 | off_first << kCvgPkt5FirstOffShift | off_last << kCvgPkt5LastOffShift,
                               t << kSstTexTmuShift | lod << kSstTexLodShift | T << kSstTexTShift | first << s_shift};
        if (!ring_begin(d, Engine::k3d, 2 + n)) return false;
        ring_write(d, h, 2);
        ring_write(d, w, n);
        return true;
    }
};

bool tex_address(const VoodooDev* d, const pipe::Texture& t, const TexLayout& o, uint64_t& at) {
    if (t.mem.vram < kSstTexBase + kSstTexReserve || t.mem.size < o.size) return false;
    at = t.mem.vram - kSstTexBase;
    return at + o.size <= tex_mem(d);
}

// GL texels x .. x + w of rows y .. y + h of a level; stored stretched levels repeat each texel and row
bool tex_upload(VoodooDev* d, const pipe::Texture& t, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t* data) {
    TexLayout o;
    uint64_t at;
    if (!sst_tex_layout(t, o) || level >= (t.levels ? t.levels : 1u) || !tex_address(d, t, o, at)) return false;
    const LevelGeom g = level_geom(t, o, level);
    if (!w || !h || (x + w) * g.rep_x > g.width || (y + h) * g.rep_y > g.height) return false;
    const uint32_t cpp = o.cpp, per = 4u / cpp, l = o.large - level;
    const bool seq8 = cpp == 1 && is_cvg(d); // Voodoo Graphics: 8-bit texels at even word addresses (spec 10)
    Download dl{d};
    dl.lod = 8u - l, dl.s_shift = cpp == 1 && !seq8 ? 3u : 2u;
    dl.mode = tex_format(t.fmt, false) << kTmFmtShift | (seq8 ? kSstTmSeq8 : 0u);
    dl.tlod = dl.lod << 2 | 32u << kLodMaxShift | o.aspect << kLodAspectShift | (o.s_wider ? kLodSWider : 0u);
    dl.base = static_cast<uint32_t>((static_cast<int64_t>(at) + o.base) >> 3) & kSstTexBaseMask;
    const uint32_t s0 = x * g.rep_x, s1 = (x + w) * g.rep_x, first = s0 / per, last = (s1 - 1u) / per, n = last - first + 1u;
    gpu::Vec<uint32_t>& words = d->vtx_buf;
    if (words.size() < n && !words.resize(n)) return false;
    // byte disables of the texels outside s0 .. s1 in the first and last word
    uint32_t off_first = 0, off_last = 0;
    for (uint32_t k = 0; k < per; ++k) {
        const uint32_t lanes = (cpp == 2 ? 3u : 1u) << (k * cpp);
        if (first * per + k < s0) off_first |= lanes;
        if (last * per + k >= s1) off_last |= lanes;
    }
    // Voodoo Graphics writes whole words only; texels beyond a narrow level's width are inhibited (spec 10)
    if (!is_cvg(d) && (off_first || (off_last && s1 < g.width))) return false;
    if (!is_cvg(d)) off_first = off_last = 0;
    for (uint32_t tmu = 0; tmu < d->tmus; ++tmu)
        if (!dl.state(tmu)) return false;
    for (uint32_t row = 0; row < h; ++row) {
        const uint8_t* src = data + size_t{row} * w * cpp;
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t v = 0;
            for (uint32_t k = 0; k < per; ++k) {
                const uint32_t s = (first + i) * per + k;
                if (s < s0 || s >= s1) continue;
                const uint8_t* px = src + size_t{(s - s0) / g.rep_x} * cpp;
                v |= (cpp == 2 ? uint32_t{px[0]} | uint32_t{px[1]} << 8 : uint32_t{px[0]}) << (k * cpp * 8u);
            }
            words[i] = v;
        }
        for (uint32_t tmu = 0; tmu < d->tmus; ++tmu)
            for (uint32_t r = 0; r < g.rep_y; ++r)
                if (!dl.row(tmu, (y + row) * g.rep_y + r, first, words.data(), n, off_first, off_last)) return false;
    }
    return true;
}

bool sst_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data) {
    VoodooDev* d = dev_of(self);
    const auto* px = static_cast<const uint8_t*>(data);
    if (d->base.hw_lost || layer) return false;
    if (t.driver_zs) return !level && t.fmt == PipeFmt::kZ16Unorm && t.mem.vram == sst_slot(2) && zs_rows(d, x, y, w, h, const_cast<uint8_t*>(px), true);
    return tex_upload(d, t, level, x, y, w, h, px);
}

// Texture memory is write only (spec 10): depth alone reads back
bool sst_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, void* data) {
    VoodooDev* d = dev_of(self);
    return t.driver_zs && !level && !layer && t.fmt == PipeFmt::kZ16Unorm && t.mem.vram == sst_slot(2) && zs_rows(d, x, y, w, h, static_cast<uint8_t*>(data), false);
}

uint64_t sst_tex_size(FbDev*, const pipe::Texture& t) {
    TexLayout o;
    return sst_tex_layout(t, o) ? o.size : 0;
}

// With two banks of TMU memory a texture stays in one (spec 10): power of two alignments up to its size
uint64_t sst_tex_align(FbDev* self, const pipe::Texture& t) {
    TexLayout o;
    uint64_t a = 4096;
    if (sst_tex_layout(t, o) && tex_mem(dev_of(self)) > kCvgBank)
        while (a < o.size) a <<= 1;
    return a;
}

// Zeros into a range of the heap: rows of 512 bytes of a 256x256 RGB565 level 0 at each 128 KiB
bool sst_high_write(FbDev* self, uint64_t off, const void* src, uint32_t bytes) {
    VoodooDev* d = dev_of(self);
    if (src || off < kSstTexBase || off - kSstTexBase + bytes > tex_mem(d) || (off | bytes) & 511u || d->base.hw_lost) return false;
    constexpr uint32_t kRow = 512, kLevel = 128u << 10;
    gpu::Vec<uint32_t>& zero = d->vtx_buf;
    if (zero.size() < kRow / 4 && !zero.resize(kRow / 4)) return false;
    for (uint32_t i = 0; i < kRow / 4; ++i) zero[i] = 0;
    Download dl{d};
    dl.mode = kTexRgb565 << kTmFmtShift, dl.tlod = kLodSWider;
    for (uint64_t a = off - kSstTexBase, end = a + bytes; a < end;) {
        const uint64_t level = a & ~uint64_t{kLevel - 1u};
        dl.base = static_cast<uint32_t>(level >> 3);
        for (uint32_t t = 0; t < d->tmus; ++t) {
            if (!dl.state(t)) return false;
            for (uint64_t r = a; r < end && r < level + kLevel; r += kRow)
                if (!dl.row(t, static_cast<uint32_t>((r - level) / kRow), 0, zero.data(), kRow / 4, 0, 0)) return false;
        }
        a = level + kLevel < end ? level + kLevel : end;
    }
    return true;
}

bool sst_high_read(FbDev*, uint64_t, void*, uint32_t) { return false; }

// --- clears and copies ---

bool sst_pipe_clear(FbDev* self, pipe::State& st, const pipe::Clear& c) {
    VoodooDev* d = dev_of(self);
    const bool all = c.mask & abi::kPipeClearNoMasks;
    pipe::Rect r;
    if (const pipe::Surface& cs = st.color[0]; (c.mask & abi::kPipeClearColor) && st.ncolor && cs.valid()) {
        const uint32_t b = color_buf(d, cs);
        if (b == kNone) return pipe_decline(*self, "clear: colour target", cs.width);
        sst_relay_take(d);
        const uint32_t cm = (all ? 15u : st.blend[0].color_mask) & 7u;
        if (cm && cm != 7u) note(self, "colour mask of single channels");
        auto field = [&c](uint32_t i, uint32_t max) { return static_cast<uint32_t>(gpu::fmath::iround(gpu::fmath::clamp(c.color[i], 0.0f, 1.0f) * static_cast<float>(max))); };
        const uint32_t v = expand565(field(0, 31) << 11 | field(1, 63) << 5 | field(2, 31));
        if (cm && clip_rect(st, cs.width, cs.height, r) && !fastfill(d, kFbzRgbMask | sst_role(d, b) << kSstFbzDrawShift, r, v, 0))
            return pipe_decline(*self, "clear: engine reset");
    }
    if (const pipe::Surface& zs = st.zs; (c.mask & abi::kPipeClearDepth) && zs.valid() && (all || st.ds.depth_write)) {
        if (!aux_surface(d, zs)) return pipe_decline(*self, "clear: depth target", zs.width);
        const auto v = static_cast<uint32_t>(static_cast<double>(gpu::fmath::clamp(c.depth, 0.0f, 1.0f)) * 65535.0 + 0.5);
        if (clip_rect(st, zs.width, zs.height, r) && !fastfill(d, kFbzAuxMask, r, 0, v)) return pipe_decline(*self, "clear: engine reset");
    }
    return true;
}

// Copies between the colour buffers by the blitter; nothing else reaches them
bool sst_pipe_blit(FbDev* self, const pipe::Surface& ds, const pipe::Rect& dr, const pipe::Surface& ss, const pipe::Rect& sr, abi::PipeFilter, bool mirror_x,
                   bool mirror_y) {
    VoodooDev* d = dev_of(self);
    const uint32_t db = color_buf(d, ds), sb = color_buf(d, ss);
    if (!is_cvg(d) || db == kNone || sb == kNone || mirror_x || mirror_y || dr.w != sr.w || dr.h != sr.h || !dr.w || !dr.h || self->hw_lost)
        return pipe_decline(*self, "blit: the colour buffers alike");
    sst_relay_take(d);
    return sst_blt_copy(d, db, dr.x, dr.y, sb, sr.x, sr.y, sr.w, sr.h);
}

} // namespace

// The buffers of a draw and the draw buffer of fbzMode; without colour the back role takes the draw
bool sst_targets(VoodooDev* d, const pipe::State& st, Draw3d& p, DrawTargets& t, bool& failed) {
    const FbDev* dev = &d->base;
    t.color = st.ncolor && st.color[0].valid(), t.z = st.zs.valid();
    const uint32_t b = t.color ? color_buf(d, st.color[0]) : d->sst.front ^ 1u;
    if (t.color && b == kNone) return pipe_decline(*dev, "draw: colour target", st.color[0].width);
    if (t.z && !aux_surface(d, st.zs)) return pipe_decline(*dev, "draw: depth target", st.zs.width);
    if (!t.color && !t.z) return pipe_decline(*dev, "draw: no target");
    failed = false;
    const pipe::Surface& main = t.color ? st.color[0] : st.zs;
    t.w = main.width, t.h = main.height, t.cpp = t.zcpp = 2;
    if (t.color && t.z) t.w = t.w < st.zs.width ? t.w : st.zs.width, t.h = t.h < st.zs.height ? t.h : st.zs.height;
    t.fbz = sst_role(d, b) << kSstFbzDrawShift;
    if (t.color) p.target_off = st.color[0].mem.vram, p.target_bytes = st.color[0].mem.size;
    if (t.z) p.aux_off = st.zs.mem.vram, p.aux_bytes = st.zs.mem.size;
    return true;
}

bool sst_sampled(const VoodooDev* d, const pipe::Texture& t) {
    TexLayout o;
    uint64_t at;
    return t.driver_layout && !t.tiling && sst_tex_layout(t, o) && tex_address(d, t, o, at);
}

bool sst_tex_regs(VoodooDev* d, const pipe::TexBinding& b, uint32_t tc, uint32_t tca, TmuRegs& r) {
    TexLayout o;
    uint64_t at;
    if (!sst_tex_layout(b.tex, o) || !tex_address(d, b.tex, o, at)) return false;
    r.base = static_cast<uint32_t>((static_cast<int64_t>(at) + o.base) >> 3) & kSstTexBaseMask; // may wrap below zero (spec 10)
    tmu_sampling(&d->base, b, o, false, false, tc, tca, r);
    return true;
}

// The idle TMU samples the 1x1 RGB565 level at TMU address 0 and passes nothing on
TmuRegs sst_idle_tmu(const VoodooDev*) {
    TmuRegs t;
    t.mode = kTmPersp | kTmClampW | kTexRgb565 << kTmFmtShift | tex_combine(kCuZero, kCuZero);
    t.lod = 32u | 32u << kLodMaxShift | kLodSWider;
    t.base = static_cast<uint32_t>(-(sst_level_offset(8, 0, 2) >> 3)) & kSstTexBaseMask;
    return t;
}

// Colour buffer buf in the front role: a swap through the FIFO unless it is there; the LFB keeps buffer 0
bool sst_show(VoodooDev* d, uint32_t buf, bool vsync) {
    SstState& s = d->sst;
    if (buf == s.front) return true;
    if (d->base.hw_lost) return false;
    const uint32_t c[2] = {pkt1(kSwapbufferCmd, 1, kChipFbi), vsync ? kSwapVsync : 0u};
    if (!ring_begin(d, Engine::k3d, 2)) return false;
    ring_write(d, c, 2);
    s.front ^= 1u, s.lfbmode = ~0u;
    sst_lfb_view(d, 0, false);
    return true;
}

void sst_init_pipe(VoodooDev* d) {
    FbDev& b = d->base;
    b.pipe_clear = sst_pipe_clear, b.pipe_blit = sst_pipe_blit, b.cpu_tex_view = nullptr;
    b.pipe_tex_size = sst_tex_size, b.pipe_tex_align = sst_tex_align, b.pipe_tex_write = sst_tex_write, b.pipe_tex_read = sst_tex_read;
    b.color_layout = sst_color_layout, b.color_show = sst_color_show, b.color_cpu_begin = sst_color_cpu_begin, b.color_cpu_end = sst_color_cpu_end;
    b.color_read = nullptr, b.color_2d = nullptr, b.pipe_zs_size = sst_zs_size, b.tile_scanout = true;
    b.hw_bo_place = sst_bo_place, b.hw_bo_unplace = sst_bo_unplace, b.bo_place_kinds = kBoPlaceAll, b.hw_vram_clear = sst_vram_clear;
    b.high_start = kSstTexBase + kSstTexReserve, b.high_end = kSstTexBase + tex_mem(d), b.high_write = sst_high_write, b.high_read = sst_high_read;
    b.hw_set_scanout = sst_set_scanout, b.hw_3d_accel = true;
}

} // namespace fb::voodoo
