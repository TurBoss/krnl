// PowerVR PCX2 textures: the client's levels stay in their own format in host memory (hw_sys_take) or video memory of
// the display; placed maps (variants of format, blend modification, wrap placement and size) are built from them into
// local memory when drawn, updated in place where only boxes changed, evicted least recently used first
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/powervr-pcx/pcx_internal.h"

#include "core/shader/fmath.h"
#include "drivers/common/fixed_util.h"
#include "drivers/common/tnl.h"

namespace fb::pcx {

namespace fm = gpu::fmath;
using abi::PipeFmt;
using abi::PipeWrap;

bool fmt_alpha(const pipe::Texture& t) {
    if (t.swizzle[3] == abi::kPipeSwz1) return false;
    if (t.swizzle[3] == abi::kPipeSwz0) return true;
    const PipeFmt f = t.fmt;
    const bool a = f == PipeFmt::kB8G8R8A8Unorm || f == PipeFmt::kR8G8B8A8Unorm || f == PipeFmt::kB5G5R5A1Unorm || f == PipeFmt::kB4G4R4A4Unorm;
    return t.swizzle[3] == abi::kPipeSwzA ? a : f == PipeFmt::kR8Unorm || f == PipeFmt::kR8G8Unorm || a;
}

namespace {

constexpr uint32_t kMaxTexSize = 1u << kMaxTexLog2;

constexpr uint32_t vkey(uint32_t fmt, uint32_t mod, uint32_t ref, uint32_t ps, uint32_t pt, uint32_t flip, bool mip, uint32_t l2, bool white) {
    return fmt | mod << 3 | ref << 6 | ps << 14 | pt << 17 | flip << 20 | uint32_t{mip} << 22 | l2 << 23 | uint32_t{white} << 27;
}

uint32_t level_w(const pipe::Texture& t, uint32_t l) { return mx<uint32_t>(t.width >> l, 1u); }
uint32_t level_h(const pipe::Texture& t, uint32_t l) { return t.target == abi::PipeTexTarget::k1D ? 1u : mx<uint32_t>(t.height >> l, 1u); }

struct VParams {
    TexFmt fmt;
    TexMod mod;
    uint8_t ref;
    uint8_t place_s, place_t;
    uint32_t log2;
    bool mipmap, alpha_only;
    uint32_t border;
    uint32_t gw, gh; // base image
    uint32_t w2, h2; // its power of two size (rescaled)
    uint32_t base, last;
};

// RGBA8 of a texel of the source format, then the swizzle
void decode(PipeFmt f, const uint8_t* p, const uint8_t* swz, uint8_t* o) {
    auto x = [](uint32_t v, uint32_t max) { return static_cast<uint8_t>((v * 255 + max / 2) / max); };
    uint8_t c[6] = {0, 0, 0, 255, 0, 255};
    const uint32_t v = p[0] | (f == PipeFmt::kB2G3R3Unorm || f == PipeFmt::kR8Unorm ? 0u : uint32_t{p[1]} << 8);
    switch (f) {
    case PipeFmt::kB8G8R8A8Unorm: c[0] = p[2], c[1] = p[1], c[2] = p[0], c[3] = p[3]; break;
    case PipeFmt::kR8G8B8A8Unorm: c[0] = p[0], c[1] = p[1], c[2] = p[2], c[3] = p[3]; break;
    case PipeFmt::kB5G6R5Unorm: c[0] = x(v >> 11, 31), c[1] = x(v >> 5 & 63, 63), c[2] = x(v & 31, 31); break;
    case PipeFmt::kB5G5R5A1Unorm: c[0] = x(v >> 10 & 31, 31), c[1] = x(v >> 5 & 31, 31), c[2] = x(v & 31, 31), c[3] = v >> 15 ? 255 : 0; break;
    case PipeFmt::kB4G4R4A4Unorm: c[0] = x(v >> 8 & 15, 15), c[1] = x(v >> 4 & 15, 15), c[2] = x(v & 15, 15), c[3] = x(v >> 12, 15); break;
    case PipeFmt::kB2G3R3Unorm: c[0] = x(v >> 5, 7), c[1] = x(v >> 2 & 7, 7), c[2] = x(v & 3, 3); break;
    case PipeFmt::kR8Unorm: c[0] = p[0]; break;
    case PipeFmt::kR8G8Unorm: c[0] = p[0], c[1] = p[1]; break;
    default: break;
    }
    for (uint32_t i = 0; i < 4; ++i) o[i] = c[swz[i] < 6 ? swz[i] : i];
}

// 444 / 332 / 1555 maps keep the sources of those sizes exact

TexFmt choose_fmt(const PcxDev* d, const pipe::Texture& t, bool opaque, bool mip, TexMod mod) {
    const bool alpha = mod == kModAdd || mod == kModAddAlpha || mod == kModModulate || mod == kModModulateInv || fmt_alpha(t);
    const bool tex1555 = d->chip->tex_1555_444;
    if (alpha && !opaque) return tex1555 && t.fmt == PipeFmt::kB5G5R5A1Unorm ? kTf1555 : kTf4444;
    if (t.fmt == PipeFmt::kB2G3R3Unorm && !mip) return kTf332;
    if (tex1555 && t.fmt == PipeFmt::kB4G4R4A4Unorm) return kTf444;
    return kTf555;
}

void drop_variant(PcxDev* d, TexSource& s, uint32_t i) {
    TexVariant& v = s.var[i];
    lmem_retire(d, v.off, v.bytes, v.mirror, v.scene_gen);
    s.var[i] = s.var[--s.nvar];
}

bool var_push(TexSource& s, const TexVariant& v) {
    if (s.nvar == s.cap) {
        const uint32_t cap = s.cap ? 2 * s.cap : 2;
        auto* n = static_cast<TexVariant*>(usr::malloc(cap * sizeof(TexVariant)));
        if (!n) return false;
        if (s.nvar) __builtin_memcpy(n, s.var, s.nvar * sizeof(TexVariant));
        usr::free(s.var);
        s.var = n, s.cap = cap;
    }
    s.var[s.nvar++] = v;
    return true;
}

TexSource* source_of(PcxDev* d, const pipe::Texture& t, bool make) {
    for (size_t i = 0; i < d->tex.size(); ++i)
        if (d->tex[i].mem == t.mem.vram) {
            TexSource& s = d->tex[i];
            if (s.serial != t.serial || s.size != t.mem.size) {
                while (s.nvar) drop_variant(d, s, s.nvar - 1);
                s.serial = t.serial, s.size = t.mem.size, s.written_seq = kick_writes(d, s.mem, s.size) ? d->seq_kicked : 0;
            }
            return &s;
        }
    if (!make || !d->tex.push(TexSource{})) return nullptr;
    TexSource& s = d->tex.back();
    s.mem = t.mem.vram, s.size = t.mem.size, s.serial = t.serial;
    if (kick_writes(d, s.mem, s.size)) s.written_seq = d->seq_kicked;
    return &s;
}

// Bytes per bank of a chain: MIP chains have the odd levels at the same offset in the other bank
uint32_t bank_bytes(const TexLayout& l) { return fixed::align_to(l.span * 2, l.mipmap ? 4096u : 64u); }

uint32_t variant_bank(const VParams& p, uint32_t drop, bool& mirror) {
    TexLayout l;
    tex_layout(l, p.log2 - drop, p.mipmap, p.fmt);
    mirror = l.mipmap;
    return bank_bytes(l);
}

// Local memory without a render: free, then (evict) the least recently used variants, then what renders in flight hold
uint32_t alloc_try(PcxDev* d, uint32_t bytes, bool mirror, bool evict) {
    for (;;) {
        const uint32_t off = d->heap.alloc(bytes, kLmemUnit, d->lmem_bytes, mirror);
        if (off != ~0u) return off;
        if (!d->pending.empty() && d->running) {
            wait_render(d, d->seq_kicked);
            lmem_reclaim(d);
            continue;
        }
        if (!evict || !tex_evict(d, mirror ? 2 * bytes : bytes)) return ~0u;
    }
}

// A variant's memory: smaller variants (top levels dropped down to the minimum size), a render of the open scene only
// as the last resort (it loses the depth of the geometry so far)
uint32_t alloc_variant(PcxDev* d, const VParams& p, uint32_t& drop, uint32_t& bytes, bool& mirror) {
    const uint32_t maxd = p.log2 > kMinTexLog2 ? p.log2 - kMinTexLog2 : 0;
    drop = 0;
    bytes = variant_bank(p, 0, mirror);
    uint32_t off = alloc_try(d, bytes, mirror, true);
    if (off != ~0u) return off;
    for (uint32_t k = 1; k <= maxd; ++k) {
        bool m;
        const uint32_t b = variant_bank(p, k, m);
        off = alloc_try(d, b, m, false);
        if (off != ~0u) return drop = k, bytes = b, mirror = m, ++d->stats.tex_reduced, off;
    }
    if (d->scene_open && !d->scene.empty()) {
        render_scene(d, false);
        ++d->stats.tex_enospc;
        tex_evict(d, 0);
        off = alloc_try(d, bytes, mirror, true);
        scene_open(d);
    }
    return off;
}

// RGBA8 copy of level base + k (gw x gh) at the power of two size tw x th (other sizes rescaled), or the box filter of
// the previous level where the chain ends
bool level_copy(PcxDev* d, const pipe::Texture& t, const VParams& p, uint32_t k, uint32_t gw, uint32_t gh, uint32_t tw, uint32_t th,
                const uint8_t* prev, uint32_t pw, uint32_t ph, gpu::Vec<uint8_t>& out) {
    if (!out.resize(size_t{tw} * th * 4)) return false;
    const uint32_t l = p.base + k;
    if ((k == 0 || l <= p.last) && level_w(t, l) == gw && level_h(t, l) == gh) {
        SrcLayout sl;
        (void)sl.init(t);
        const uint32_t cpp = pipe::fmt_info(t.fmt).bytes;
        const uint8_t* src = cpu_of(d, t.mem.vram + sl.off[l], uint64_t{gw} * gh * cpp);
        if (!src) return false;
        gpu::Vec<uint8_t>& tmp = gw == tw && gh == th ? out : d->tex_tmp;
        if (!tmp.resize(size_t{gw} * gh * 4)) return false;
        for (uint32_t i = 0; i < gw * gh; ++i) decode(t.fmt, src + i * cpp, t.swizzle, &tmp[4 * i]);
        if (&tmp != &out) tex_resample(tmp.data(), gw, gh, gw * 4, out.data(), tw, th);
        return true;
    }
    if (k == 0 || !prev) return false;
    tex_box(prev, pw, ph, pw * 4, out.data());
    return true;
}

// Builds the variant v.drop levels below the full size at v.off, or into new local memory (which may set the drop)
bool build_variant(PcxDev* d, const pipe::Texture& t, const VParams& p, TexVariant& v) {
    if (!v.bytes) {
        uint32_t drop, bytes;
        bool mirror;
        const uint32_t off = alloc_variant(d, p, drop, bytes, mirror);
        if (off == ~0u) return false;
        v.off = off, v.bytes = bytes, v.mirror = mirror, v.drop = drop, v.scene_gen = 0;
    }
    const uint32_t dr = v.drop, log2 = p.log2 - dr, n = 1u << log2;
    TexLayout l;
    tex_layout(l, log2, p.mipmap, p.fmt);
    const uint32_t bank = kLmemBank;
    if (!d->tex_words.resize(size_t{n} * n)) return false;
    gpu::Vec<uint8_t> cur, prev;
    uint32_t pw = 0, ph = 0;
    const uint32_t levels = l.mipmap ? log2 + 1 : 1;
    for (uint32_t k = 0; k < levels; ++k) {
        const uint32_t nk = n >> k, lk = log2 - k;
        const uint32_t cw = mx<uint32_t>(p.w2 >> (k + dr), 1u), ch = mx<uint32_t>(p.h2 >> (k + dr), 1u);
        bool ok = level_copy(d, t, p, k + dr, mx<uint32_t>(p.gw >> (k + dr), 1u), mx<uint32_t>(p.gh >> (k + dr), 1u), cw, ch, prev.data(), pw, ph, cur);
        if (!ok && k == 0 && dr) ok = level_copy(d, t, p, 0, p.gw, p.gh, cw, ch, nullptr, 0, 0, cur); // the base image resampled
        if (!ok) {
            lmem_retire(d, v.off, v.bytes, v.mirror, 0);
            v.bytes = 0;
            return false;
        }
        if (p.alpha_only) // the fragment's colour passes, texels are white
            for (uint32_t i = 0; i < cw * ch; ++i) cur[4 * i] = cur[4 * i + 1] = cur[4 * i + 2] = 255;
        TexPlace pl{mn(cw, nk), mn(ch, nk), nk, p.place_s, p.place_t, p.border};
        tex_build_level(pl, cur.data(), cw * 4, p.fmt, p.mod, p.ref, d->tex_words.data());
        const uint32_t count = p.fmt == kTf332 ? nk * nk / 2 : nk * nk;
        const uint32_t off = v.off + (l.mipmap && l.level_bank[lk] ? bank : 0) + l.level_off[lk] * 2;
        auto* dst = reinterpret_cast<volatile uint32_t*>(d->lmem + (off & ~3u));
        if (l.mipmap && (l.level_off[lk] & 1)) *dst = abi::cpu_to_le32(d->tex_words[0]); // the 1 x 1 level: low half word
        else tex_pack_dwords(d->tex_words.data(), count, dst);
        d->stats.tex_bytes += mx<uint32_t>(count * 2, 4u);
        prev.swap(cur);
        pw = cw, ph = ch;
    }
    ++d->stats.tex_builds;
    v.texword = tex_control(l, v.off >> 1);
    v.mipmap = l.mipmap, v.log2 = log2;
    return true;
}

// The dirty boxes of an idle variant converted in place: aligned blocks of up to 8 x 8 texels, each a contiguous
// twiddled range; only maps the levels fill exactly (square power of two, repeat, every level present, 16 bit texels)
bool update_in_place(PcxDev* d, const pipe::Texture& t, const VParams& p, TexVariant& v) {
    const uint32_t n = 1u << p.log2, levels = v.mipmap ? p.log2 + 1 : 1;
    if (v.dirty_all || p.fmt == kTf332 || p.place_s != kPlaceRepeat || p.place_t != kPlaceRepeat || p.gw != n || p.gh != n ||
        t.target != abi::PipeTexTarget::k2D || (v.mipmap && p.base + p.log2 > p.last))
        return false;
    for (uint32_t k = 0; k < levels; ++k)
        if (level_w(t, p.base + k) != mx<uint32_t>(n >> k, 1u) || level_h(t, p.base + k) != mx<uint32_t>(n >> k, 1u)) return false;
    TexLayout l;
    tex_layout(l, p.log2, v.mipmap, p.fmt);
    SrcLayout sl;
    (void)sl.init(t);
    const uint32_t cpp = pipe::fmt_info(t.fmt).bytes;
    uint16_t words[64];
    uint8_t rgba[64 * 4];
    for (uint32_t k = 0; k < levels; ++k) {
        if (!(v.dirty_levels >> k & 1)) continue;
        const uint32_t nk = mx<uint32_t>(n >> k, 1u), lk = p.log2 - k, b = mn<uint32_t>(nk, 8u);
        const int x0 = cl(int{v.box[k][0]}, 0, static_cast<int>(nk)) & ~static_cast<int>(b - 1);
        const int y0 = cl(int{v.box[k][1]}, 0, static_cast<int>(nk)) & ~static_cast<int>(b - 1);
        const int x1 = static_cast<int>(fixed::align_to(static_cast<uint32_t>(cl(int{v.box[k][2]}, 0, static_cast<int>(nk))), b));
        const int y1 = static_cast<int>(fixed::align_to(static_cast<uint32_t>(cl(int{v.box[k][3]}, 0, static_cast<int>(nk))), b));
        if (x0 >= x1 || y0 >= y1) continue;
        const uint8_t* src = cpu_of(d, t.mem.vram + sl.off[p.base + k], uint64_t{nk} * nk * cpp);
        if (!src) return false;
        const uint32_t off0 = v.off + (l.mipmap && l.level_bank[lk] ? kLmemBank : 0) + l.level_off[lk] * 2;
        for (int by = y0; by < y1; by += static_cast<int>(b))
            for (int bx = x0; bx < x1; bx += static_cast<int>(b)) {
                for (uint32_t y = 0; y < b; ++y)
                    for (uint32_t x = 0; x < b; ++x)
                        decode(t.fmt, src + ((by + y) * nk + bx + x) * cpp, t.swizzle, &rgba[4 * (y * b + x)]);
                tex_build_block(rgba, b * 4, b, p.fmt, p.mod, p.ref, p.alpha_only, words);
                if (l.mipmap && (l.level_off[lk] & 1))
                    *reinterpret_cast<volatile uint32_t*>(d->lmem + (off0 & ~3u)) = abi::cpu_to_le32(words[0]);
                else
                    tex_pack_dwords(words, b * b, reinterpret_cast<volatile uint32_t*>(d->lmem + off0 + 2 * twiddle(bx, by)));
                d->stats.tex_bytes += mx<uint32_t>(b * b * 2, 4u);
            }
    }
    ++d->stats.tex_inplace;
    return true;
}

bool variant_idle(const PcxDev* d, const TexVariant& v) {
    return !v.scene_gen || (v.scene_gen <= d->gen_done && !(d->scene_open && v.scene_gen == d->scene_gen));
}

// A variant with image changes: in place when no scene and no render uses it, else rebuilt into other memory (the old
// waits until idle)
bool update_variant(PcxDev* d, const pipe::Texture& t, const VParams& p, TexVariant& v) {
    const bool idle = variant_idle(d, v);
    if (!idle || v.drop || !update_in_place(d, t, p, v)) {
        TexVariant nv = v;
        if (!idle || v.drop) nv.bytes = 0, nv.drop = 0, ++d->stats.tex_renames;
        if (!build_variant(d, t, p, nv)) {
            if (v.bytes && nv.bytes == 0 && (!idle || v.drop)) lmem_retire(d, v.off, v.bytes, v.mirror, v.scene_gen);
            v.bytes = 0;
            return false;
        }
        if (nv.off != v.off || nv.bytes != v.bytes) lmem_retire(d, v.off, v.bytes, v.mirror, v.scene_gen);
        v = nv;
        v.scene_gen = 0;
    }
    v.dirty_all = false, v.dirty_levels = 0;
    return true;
}

enum Dir { kDirRepeat, kDirMirror, kDirClamp, kDirBorder, kDirClampHalf };

Dir wrap_class(PipeWrap w, bool linear) {
    switch (w) {
    case PipeWrap::kRepeat: return kDirRepeat;
    case PipeWrap::kMirroredRepeat: return kDirMirror;
    case PipeWrap::kClampToBorder: return kDirBorder;
    case PipeWrap::kClamp: return linear ? kDirClampHalf : kDirClamp; // reaches the border colour half way
    default: return kDirClamp;
    }
}
bool is_clamp(Dir d) { return d == kDirClamp || d == kDirBorder || d == kDirClampHalf; }
uint8_t pad_place(Dir d) { return d == kDirBorder ? kPlaceBorder : d == kDirClampHalf ? kPlaceEdgeHalf : kPlaceEdge; }

} // namespace

bool SrcLayout::init(const pipe::Texture& t) {
    const uint32_t cpp = pipe::fmt_info(t.fmt).bytes;
    levels = t.levels;
    if (!cpp || !levels || levels > kMaxTexLog2 + 1) return false;
    uint64_t at = 0;
    for (uint32_t l = 0; l < levels; ++l) off[l] = at, at = fixed::align_to(at + uint64_t{level_w(t, l)} * level_h(t, l) * cpp, 4);
    bytes = at;
    return true;
}

bool tex_format_ok(PipeFmt f) {
    switch (f) {
    case PipeFmt::kB8G8R8A8Unorm:
    case PipeFmt::kR8G8B8A8Unorm:
    case PipeFmt::kB5G6R5Unorm:
    case PipeFmt::kB5G5R5A1Unorm:
    case PipeFmt::kB4G4R4A4Unorm:
    case PipeFmt::kB2G3R3Unorm:
    case PipeFmt::kR8Unorm:
    case PipeFmt::kR8G8Unorm: return true;
    default: return false;
    }
}

uint8_t* cpu_of(PcxDev* d, uint64_t off, uint64_t bytes) {
    const FbDev* fb = d->fb;
    if (off + bytes <= fb->vram_bytes && fb->pixels) return const_cast<uint8_t*>(reinterpret_cast<const volatile uint8_t*>(fb->pixels)) + off;
    for (size_t i = 0; i < d->sys.size(); ++i)
        if (off >= d->sys[i].off && off + bytes <= d->sys[i].off + d->sys[i].bytes) return d->sys[i].cpu + (off - d->sys[i].off);
    return d->disp.hw_sys_cpu ? d->disp.hw_sys_cpu(fb, off, bytes) : nullptr;
}

// Memory renders may still read goes back once the scene of gen is closed and its renders ended
void lmem_retire(PcxDev* d, uint32_t off, uint32_t bytes, bool mirror, uint64_t gen) {
    if (!bytes) return;
    const bool busy = gen && (gen > d->gen_done || (d->scene_open && gen == d->scene_gen));
    if (!busy || !d->pending.push({off, bytes, mirror, gen})) {
        if (busy) wait_render(d, d->seq_kicked); // no room for the record: the renders end first
        d->heap.release(off, bytes, mirror);
    }
}

void lmem_reclaim(PcxDev* d) {
    size_t j = 0;
    for (size_t i = 0; i < d->closing.size(); ++i)
        if (d->closing[i].seq <= d->seq_done) d->gen_done = mx(d->gen_done, d->closing[i].gen);
        else d->closing[j++] = d->closing[i];
    d->closing.resize(j);
    j = 0;
    for (size_t i = 0; i < d->pending.size(); ++i) {
        const PcxDev::Pending& p = d->pending[i];
        if (p.gen <= d->gen_done && !(d->scene_open && p.gen == d->scene_gen)) d->heap.release(p.off, p.bytes, p.mirror);
        else d->pending[j++] = p;
    }
    d->pending.resize(j);
}

// Variants the open scene does not list, least recently used sources first; bytes 0: all of them
bool tex_evict(PcxDev* d, uint32_t bytes) {
    uint64_t freed = 0;
    for (;;) {
        TexSource* lru = nullptr;
        for (size_t i = 0; i < d->tex.size(); ++i) {
            TexSource& s = d->tex[i];
            if (&s == d->tex_busy || !s.nvar || s.evict_pass == d->evict_pass) continue;
            if (!lru || s.used < lru->used) lru = &s;
        }
        if (!lru) break;
        lru->evict_pass = d->evict_pass;
        for (uint32_t i = 0; i < lru->nvar;) {
            TexVariant& v = lru->var[i];
            if (d->scene_open && v.scene_gen == d->scene_gen) {
                ++i;
                continue;
            }
            freed += v.bytes * (v.mirror ? 2u : 1u);
            ++d->stats.tex_evicts;
            drop_variant(d, *lru, i);
        }
        if (bytes && freed >= bytes) break;
    }
    ++d->evict_pass;
    lmem_reclaim(d);
    return freed > 0;
}

void tex_written(PcxDev* d, const pipe::Texture& t, uint32_t level, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    TexSource* s = source_of(d, t, false);
    if (!s) return;
    const int k = static_cast<int>(level) - static_cast<int>(mn(t.base_level, t.levels - 1));
    for (uint32_t i = 0; i < s->nvar; ++i) {
        TexVariant& v = s->var[i];
        if (k < 0 || k > static_cast<int>(kMaxTexLog2)) {
            v.dirty_all |= k >= 0;
            continue;
        }
        const int16_t b[4] = {static_cast<int16_t>(x), static_cast<int16_t>(y), static_cast<int16_t>(x + w), static_cast<int16_t>(y + h)};
        if (!(v.dirty_levels >> k & 1)) {
            for (uint32_t j = 0; j < 4; ++j) v.box[k][j] = b[j];
            v.dirty_levels = static_cast<uint16_t>(v.dirty_levels | 1u << k);
        } else {
            v.box[k][0] = mn(v.box[k][0], b[0]), v.box[k][1] = mn(v.box[k][1], b[1]);
            v.box[k][2] = mx(v.box[k][2], b[2]), v.box[k][3] = mx(v.box[k][3], b[3]);
        }
    }
    s->dirty = true;
}

// Renders write [mem, mem + bytes): the variants of textures there are stale once they ended
void tex_rendered(PcxDev* d, uint64_t mem, uint64_t bytes) {
    for (size_t i = 0; i < d->tex.size(); ++i) {
        TexSource& s = d->tex[i];
        if (s.mem >= mem + bytes || mem >= s.mem + s.size) continue;
        for (uint32_t k = 0; k < s.nvar; ++k) s.var[k].dirty_all = true;
        s.dirty = true, s.written_seq = d->seq_kicked;
    }
}

void tex_forget(PcxDev* d, uint64_t mem, uint64_t bytes) {
    for (size_t i = 0; i < d->tex.size();) {
        TexSource& s = d->tex[i];
        if (s.mem >= mem + bytes || mem >= s.mem + mx(s.size, uint64_t{1})) {
            ++i;
            continue;
        }
        while (s.nvar) drop_variant(d, s, s.nvar - 1);
        usr::free(s.var);
        d->tex[i] = d->tex.back();
        d->tex.pop();
    }
}

// Texture state of unit 0 into ps: false when the texture cannot be placed in local memory (drawn untextured)
bool tex_use(PcxDev* d, const pipe::State& st, TexMod mod, uint8_t ref, bool opaque, bool alpha_only, State& ps) {
    const pipe::Texture& t = st.tex[1][0].tex;
    const pipe::Sampler& sm = st.tex[1][0].samp;
    SrcLayout sl;
    if (!t.driver_layout || !tex_format_ok(t.fmt) || !sl.init(t) || sl.bytes > t.mem.size) return false;
    VParams p{};
    p.base = mn(t.base_level, t.levels - 1);
    p.last = mx(mn(t.max_level, t.levels - 1), p.base);
    p.gw = level_w(t, p.base), p.gh = level_h(t, p.base);
    // other sizes rescaled to the next power of two, 256 at most
    const uint32_t w = mn(fixed::pow2(p.gw) ? p.gw : 2u << fixed::log2_floor(p.gw), kMaxTexSize);
    const uint32_t h = mn(fixed::pow2(p.gh) ? p.gh : 2u << fixed::log2_floor(p.gh), kMaxTexSize);
    p.w2 = w, p.h2 = h;
    const bool mip_filter = sm.mip != abi::PipeMipFilter::kNone && sm.max_lod > 0.0f;
    p.mipmap = mip_filter && (p.last > p.base || (w == 1 && h == 1));
    p.fmt = choose_fmt(d, t, opaque && mod != kModAtestOpaque, p.mipmap, mod);
    if (p.fmt == kTf332) p.mipmap = false;
    p.mod = mod, p.alpha_only = alpha_only;
    p.ref = mod == kModAtest || mod == kModAtestOpaque ? ref : 0;
    const bool linear = sm.mag == abi::PipeFilter::kLinear || fb::tnl::min_filter(sm) == abi::PipeFilter::kLinear;
    const Dir dir_s = wrap_class(sm.wrap[0], linear);
    const Dir dir_t = t.target == abi::PipeTexTarget::k1D ? kDirRepeat : wrap_class(sm.wrap[1], linear);
    bool pad_s = is_clamp(dir_s) && 2 * w <= kMaxTexSize, pad_t = is_clamp(dir_t) && 2 * h <= kMaxTexSize;
    const bool shrink_s = is_clamp(dir_s) && !pad_s, shrink_t = is_clamp(dir_t) && !pad_t;
    const uint32_t ns = pad_s ? 2 * w : w, nt = pad_t ? 2 * h : h;
    p.log2 = mn(fixed::log2_floor(mx<uint32_t>(mx(ns, nt), 1u << kMinTexLog2)), kMaxTexLog2);
    // mirrored repeat: replicated mirror where it fits, else the hardware flip
    bool flip_s = false, flip_t = false;
    p.place_s = pad_s ? pad_place(dir_s) : uint8_t{kPlaceRepeat};
    p.place_t = pad_t ? pad_place(dir_t) : uint8_t{kPlaceRepeat};
    if (dir_s == kDirMirror) {
        if (2 * w <= 1u << p.log2) p.place_s = kPlaceMirror;
        else flip_s = p.log2 < kMaxTexLog2;
    }
    if (dir_t == kDirMirror) {
        if (2 * h <= 1u << p.log2) p.place_t = kPlaceMirror;
        else flip_t = p.log2 < kMaxTexLog2;
    }
    uint8_t bc[4];
    for (uint32_t i = 0; i < 4; ++i) bc[i] = static_cast<uint8_t>(fixed::unorm8(sm.border[i]));
    p.border = bc[0] | bc[1] << 8 | bc[2] << 16 | uint32_t{bc[3]} << 24;
    const uint32_t key = vkey(p.fmt, p.mod, p.ref, p.place_s, p.place_t, uint32_t{flip_s} | uint32_t{flip_t} << 1, p.mipmap, p.log2, p.alpha_only);

    TexSource* s = source_of(d, t, true);
    if (!s) return false;
    if (s->written_seq > d->seq_done) wait_render(d, s->written_seq); // rendered into: the CPU reads it after the render
    d->tex_busy = s;
    if (s->dirty) { // changed variants other than this one go: rebuilt when used again
        for (uint32_t i = 0; i < s->nvar;) {
            const TexVariant& u = s->var[i];
            if ((u.dirty_all || u.dirty_levels) && (u.key != key || u.border != p.border || u.base != p.base || u.last != p.last)) drop_variant(d, *s, i);
            else ++i;
        }
        s->dirty = false;
    }
    TexVariant* v = nullptr;
    for (uint32_t i = 0; i < s->nvar && !v; ++i)
        if (s->var[i].key == key && s->var[i].border == p.border && s->var[i].base == p.base && s->var[i].last == p.last) v = &s->var[i];
    if (v && (v->dirty_all || v->dirty_levels) && !update_variant(d, t, p, *v)) {
        *v = s->var[--s->nvar]; // drawn untextured; the variant is gone
        ++d->stats.tex_fail;
        d->tex_busy = nullptr;
        return false;
    }
    if (v && v->drop && v->try_gen != d->scene_gen) { // the full variant once local memory has room, no eviction for it
        bool mirror;
        const uint32_t bytes = variant_bank(p, 0, mirror);
        TexVariant nv = *v;
        v->try_gen = d->scene_gen;
        const uint32_t off = alloc_try(d, bytes, mirror, false);
        if (off != ~0u) {
            nv.off = off, nv.bytes = bytes, nv.mirror = mirror, nv.drop = 0;
            if (build_variant(d, t, p, nv)) {
                lmem_retire(d, v->off, v->bytes, v->mirror, v->scene_gen);
                nv.scene_gen = 0;
                *v = nv;
                ++d->stats.tex_restored;
            }
        }
    }
    if (!v) {
        TexVariant nv{};
        if (!build_variant(d, t, p, nv)) {
            ++d->stats.tex_fail;
            d->tex_busy = nullptr;
            return false;
        }
        nv.key = key, nv.border = p.border, nv.base = static_cast<uint8_t>(p.base), nv.last = static_cast<uint8_t>(p.last);
        if (!var_push(*s, nv)) {
            lmem_retire(d, nv.off, nv.bytes, nv.mirror, 0);
            d->tex_busy = nullptr;
            return false;
        }
        v = &s->var[s->nvar - 1];
    }
    const float n = static_cast<float>(1u << v->log2);
    const uint32_t wd = mx<uint32_t>(w >> v->drop, 1u), hd = mx<uint32_t>(h >> v->drop, 1u);
    ps.us = shrink_s ? (static_cast<float>(wd) - 1.0f) / n : static_cast<float>(wd) / n;
    ps.uo = shrink_s ? 0.5f / n : 0.0f;
    ps.vs = shrink_t ? (static_cast<float>(hd) - 1.0f) / n : static_cast<float>(hd) / n;
    ps.vo = shrink_t ? 0.5f / n : 0.0f;
    // clamps by the pad reach as far as it, shrunk maps to the edge
    auto reach = [&](bool pad, bool shrink, uint8_t place, uint32_t size, uint32_t k) {
        const float r = pad ? static_cast<float>(n - static_cast<float>(size >> v->drop)) / static_cast<float>(mx<uint32_t>(size >> v->drop, 1u)) : 0.0f;
        d->tc_lo[k] = pad || shrink ? (place == kPlaceBorder ? -r : -0.5f * r) : -fm::inf();
        d->tc_hi[k] = pad || shrink ? 1.0f + (place == kPlaceBorder ? r : 0.5f * r) : fm::inf();
    };
    reach(pad_s, shrink_s, p.place_s, w, 0), reach(pad_t, shrink_t, p.place_t, h, 1);
    ps.rebase_s = dir_s == kDirRepeat || p.place_s == kPlaceMirror ? 1 : flip_s ? 2 : 0;
    ps.rebase_t = dir_t == kDirRepeat || p.place_t == kPlaceMirror ? 1 : flip_t ? 2 : 0;
    ps.ctrl |= (flip_s ? kTspFlipU : 0u) | (flip_t ? kTspFlipV : 0u);
    ps.tex_size = n;
    ps.texword = v->texword;
    ps.mipmap = v->mipmap;
    ps.mip_bias = fm::iround(sm.lod_bias);
    ps.lod_centroid = true;
    v->scene_gen = d->scene_open ? d->scene_gen : 0;
    s->used = ++d->tex_clock;
    d->tex_filter = static_cast<int>(linear ? kFilterBilinear : kFilterPoint);
    d->cur_var = v;
    d->tex_busy = nullptr;
    return true;
}

} // namespace fb::pcx
