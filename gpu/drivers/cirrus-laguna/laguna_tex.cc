// Cirrus Logic CL-GD5465 (Laguna3D): textures in rectangles of the tiled frame buffer, their heap, uploads and the Z16 layout
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The engine finds a texture by line and byte of the frame buffer (0x4124: y in 16 line, x in 32 byte steps) and steps
// the global pitch between its rows, so textures share lines: shelves of a heap the driver takes from gpu-srv's memory.
// mesa-remeber lg_texheap.c and lg_texmem.c: levels below 16 texels are scaled up or padded, rows 32 byte aligned.

#include "drivers/cirrus-laguna/laguna.h"

#include "common/klog.h"
#include "core/shader/fmath.h"
#include "drivers/common/fixed_util.h"

namespace fb::laguna {

namespace fm = gpu::fmath;
using abi::PipeTexTarget;

namespace {

constexpr uint32_t kMinTex = 1u << kMinTexLog2, kMaxTex = 1u << kMaxTexLog2;
constexpr uint32_t kXAlign = 64;           // a level can be a render target (vendor: 64 byte aligned)
constexpr uint64_t kPageAlign = 16 * 4096; // 16 lines of any global pitch
constexpr uint64_t kPageBytes = 256 * 1024;

uint32_t ceil_pow2(uint32_t v) { return v <= 1 ? 1u : 1u << (fixed::log2_floor(v - 1) + 1); }

volatile uint8_t* aperture(LgDev* d) { return reinterpret_cast<volatile uint8_t*>(d->base.pixels); }

} // namespace

uint32_t texel_format(PipeFmt fmt) {
    switch (fmt) {
    case PipeFmt::kB8G8R8A8Unorm: return kTf8888;
    case PipeFmt::kB5G6R5Unorm: return kTf565;
    case PipeFmt::kB5G5R5A1Unorm: return kTf1555;
    case PipeFmt::kB4G4R4A4Unorm: return kTf4444;
    default: return ~0u;
    }
}

// Levels in columns as high as the largest level, left to right; all in one column where they do not fit the pitch
bool TexLayout::init(PipeFmt fmt, PipeTexTarget target, uint32_t width, uint32_t height, uint32_t n, uint32_t pitch) {
    *this = {};
    if (texel_format(fmt) == ~0u || !width || !height || !n || n > kMaxLevels || !pitch) return false;
    if (target != PipeTexTarget::k2D && target != PipeTexTarget::k1D && target != PipeTexTarget::kRect) return false;
    if ((target == PipeTexTarget::k1D && height != 1) || (target == PipeTexTarget::kRect && n != 1)) return false;
    cpp = pipe::fmt_info(fmt).bytes, levels = n;
    for (uint32_t l = 0; l < n; ++l) {
        lw[l] = fm::max(width >> l, 1u), lh[l] = fm::max(height >> l, 1u);
        sw[l] = fm::max(ceil_pow2(lw[l]), kMinTex), sh[l] = fm::max(ceil_pow2(lh[l]), kMinTex);
    }
    if (sw[0] > kMaxTex || sh[0] > kMaxTex || (cpp == 4 && sw[0] == kMaxTex)) return false; // 512 texels of 32 bits: no
    const uint32_t col_h = fm::max(sh[0], n > 1 ? sh[1] : 0u);
    uint32_t cx = 0, cw = 0, cy = 0;
    for (uint32_t l = 0; l < n; ++l) {
        const uint32_t bw = fixed::align_to(sw[l] * cpp, kXAlign);
        if (l && cy + sh[l] > col_h) cx += cw, cy = 0, cw = 0;
        x[l] = cx, y[l] = cy, cy += sh[l], cw = fm::max(cw, bw);
    }
    w = cx + cw, h = col_h;
    if (w <= pitch) return true;
    h = 0, w = fixed::align_to(sw[0] * cpp, kXAlign);
    for (uint32_t l = 0; l < n; ++l) x[l] = 0, y[l] = h, h += sh[l];
    return w <= pitch;
}

namespace {

// --- the heap: pages of whole lines, shelves of lines in them, free byte spans of the shelves ---

bool new_page(LgDev* d, uint32_t rows, uint32_t& index) {
    const uint64_t bytes = ((uint64_t{rows} * d->pitch > kPageBytes ? uint64_t{rows} * d->pitch : kPageBytes) + kPageAlign - 1) & ~(kPageAlign - 1);
    uint64_t off;
    if (!d->base.vram_take || !d->base.vram_take(&d->base, bytes, kPageAlign, off)) return false;
    Page p;
    p.off = off, p.rows = static_cast<uint32_t>(bytes / d->pitch), p.live = true;
    for (uint32_t i = 0; i < d->pages.size(); ++i)
        if (!d->pages[i].live) return d->pages[i] = p, index = i, true;
    if (!d->pages.push(p)) return d->base.vram_give(&d->base, off, bytes), false;
    index = static_cast<uint32_t>(d->pages.size() - 1);
    return true;
}

bool new_shelf(LgDev* d, uint32_t page, uint32_t h, uint32_t& index) {
    Page& p = d->pages[page];
    Shelf s;
    s.page = page, s.y = p.used, s.h = h;
    uint32_t i = 0;
    while (i < d->shelves.size() && d->shelves[i].h) ++i;
    if (i == d->shelves.size() && !d->shelves.push(s)) return false;
    if (!d->spans.push({i, 0, d->pitch})) return false;
    d->shelves[i] = s, p.used += h, index = i;
    return true;
}

// The span of a shelf of at least h and at most twice h lines, else a new shelf, else a new page
bool heap_alloc(LgDev* d, uint32_t w, uint32_t h, uint32_t& shelf, uint32_t& x) {
    for (int pass = 0; pass < 3; ++pass) {
        uint32_t best = ~0u;
        for (uint32_t i = 0; i < d->spans.size(); ++i) {
            const Span& sp = d->spans[i];
            const Shelf& s = d->shelves[sp.shelf];
            if (sp.w >= w && s.h >= h && s.h <= 2 * h && (best == ~0u || d->shelves[d->spans[best].shelf].h > s.h)) best = i;
        }
        if (best != ~0u) {
            Span& sp = d->spans[best];
            shelf = sp.shelf, x = sp.x;
            sp.x += w, sp.w -= w;
            if (!sp.w) sp = d->spans[d->spans.size() - 1], d->spans.pop();
            ++d->shelves[shelf].live;
            return true;
        }
        if (pass == 0) {
            for (uint32_t i = 0; i < d->pages.size(); ++i)
                if (d->pages[i].live && d->pages[i].used + h <= d->pages[i].rows && new_shelf(d, i, h, shelf)) break;
        } else if (pass == 1) {
            uint32_t page;
            if (!new_page(d, h, page) || !new_shelf(d, page, h, shelf)) return false;
        }
    }
    return false;
}

// Back into the free spans of the shelf, merged with its neighbours; the last shelf of a page gives its lines back
void heap_free(LgDev* d, uint32_t shelf, uint32_t x, uint32_t w) {
    Span sp{shelf, x, w};
    for (uint32_t i = 0; i < d->spans.size();) {
        Span& o = d->spans[i];
        if (o.shelf == shelf && (o.x + o.w == sp.x || sp.x + sp.w == o.x)) {
            sp.x = fm::min(sp.x, o.x), sp.w += o.w;
            o = d->spans[d->spans.size() - 1], d->spans.pop();
        } else {
            ++i;
        }
    }
    (void)d->spans.push(sp);
    Shelf& s = d->shelves[shelf];
    if (--s.live) return;
    // empty shelves at the top of the page go, with their spans
    for (bool more = true; more;) {
        more = false;
        for (uint32_t i = 0; i < d->shelves.size(); ++i) {
            Shelf& t = d->shelves[i];
            Page& p = d->pages[t.page];
            if (!t.h || t.live || t.y + t.h != p.used) continue;
            p.used = t.y, t.h = 0, more = true;
            for (uint32_t k = 0; k < d->spans.size();)
                if (d->spans[k].shelf == i) d->spans[k] = d->spans[d->spans.size() - 1], d->spans.pop();
                else ++k;
        }
    }
}

void drop_entry(LgDev* d, uint32_t i) {
    TexEntry& e = d->tex[i];
    heap_free(d, e.shelf, e.sx, e.lay.w);
    e = d->tex[d->tex.size() - 1], d->tex.pop();
}

bool same(const TexEntry& e, PipeFmt fmt, PipeTexTarget target, uint32_t w, uint32_t h, uint32_t levels) {
    return e.fmt == fmt && e.target == target && e.width == w && e.height == h && e.levels == levels;
}

TexEntry* find_or_make(LgDev* d, uint64_t bo, PipeFmt fmt, PipeTexTarget target, uint32_t w, uint32_t h, uint32_t levels, bool create) {
    for (uint32_t i = 0; i < d->tex.size(); ++i) {
        if (d->tex[i].bo != bo) continue;
        if (same(d->tex[i], fmt, target, w, h, levels)) return &d->tex[i];
        drop_entry(d, i); // a new texture in the memory of a freed one
        break;
    }
    if (!create || !d->pitch) return nullptr;
    TexEntry e;
    e.bo = bo, e.fmt = fmt, e.target = target, e.width = w, e.height = h, e.levels = levels;
    if (!e.lay.init(fmt, target, w, h, levels, d->pitch) || !heap_alloc(d, e.lay.w, e.lay.h, e.shelf, e.sx)) return nullptr;
    const Shelf& s = d->shelves[e.shelf];
    e.x = e.sx, e.y = static_cast<uint32_t>(d->pages[s.page].off / d->pitch) + s.y;
    if (!d->tex.push(e)) return heap_free(d, e.shelf, e.sx, e.lay.w), nullptr;
    return &d->tex[d->tex.size() - 1];
}

} // namespace

TexEntry* tex_find(LgDev* d, const pipe::Texture& t, bool create) {
    if (!t.driver_layout || t.depth != 1 || t.samples > 1) return nullptr;
    return find_or_make(d, t.mem.vram, t.fmt, t.target, t.width, t.height, t.levels, create);
}
TexEntry* tex_of_surface(LgDev* d, const pipe::Surface& s) {
    if (s.pitch || s.tiling || s.driver_zs || s.layer || s.samples > 1) return nullptr;
    return find_or_make(d, s.mem.vram, s.fmt, s.target, s.tex_width, s.tex_height, s.levels, true);
}

// gpu-srv frees a BO: textures that lived in it go
void tex_drop(LgDev* d, uint64_t off, uint64_t bytes) {
    for (uint32_t i = 0; i < d->tex.size();)
        if (d->tex[i].bo >= off && d->tex[i].bo < off + bytes) drop_entry(d, i);
        else ++i;
}

// Empty pages back to gpu-srv
bool heap_reclaim(LgDev* d) {
    bool any = false;
    for (Page& p : d->pages)
        if (p.live && !p.used) {
            d->base.vram_give(&d->base, p.off, uint64_t{p.rows} * d->pitch);
            p.live = false, any = true;
        }
    return any;
}

// Texels of a level in the frame buffer, scaled up or padded to its stored size (writes) or as they are (reads)
namespace {

void level_rows(LgDev* d, const TexEntry& e, uint32_t l, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    const TexLayout& t = e.lay;
    const uint32_t cpp = t.cpp, kx = t.kx(l), ky = t.ky(l);
    volatile uint8_t* const base = aperture(d) + size_t{e.y + t.y[l]} * d->pitch + e.x + t.x[l];
    if (!write) {
        for (uint32_t j = 0; j < h; ++j)
            for (uint32_t i = 0; i < w; ++i)
                for (uint32_t b = 0; b < cpp; ++b) data[(size_t{j} * w + i) * cpp + b] = base[size_t{(y + j) * ky} * d->pitch + (x + i) * kx * cpp + b];
        return;
    }
    // the last column and row repeat into the padding of a level that is not a power of two
    for (uint32_t j = 0; j < h; ++j) {
        const uint32_t ty = y + j, y0 = ty * ky, y1 = ty == t.lh[l] - 1 && ky == 1 ? t.sh[l] : y0 + ky;
        for (uint32_t i = 0; i < w; ++i) {
            const uint32_t tx = x + i, x0 = tx * kx, x1 = tx == t.lw[l] - 1 && kx == 1 ? t.sw[l] : x0 + kx;
            const uint8_t* px = data + (size_t{j} * w + i) * cpp;
            for (uint32_t sy = y0; sy < y1; ++sy)
                for (uint32_t sx = x0; sx < x1; ++sx)
                    for (uint32_t b = 0; b < cpp; ++b) base[size_t{sy} * d->pitch + sx * cpp + b] = px[b];
        }
    }
    d->tex_bytes += uint64_t{w} * h * cpp;
}

// Depth in rows of the global pitch from the start of its BO
bool zs_rows(LgDev* d, uint64_t off, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    if (!d->pitch || (x + w) * 2 > d->pitch || off + uint64_t{y + h} * d->pitch > d->vram) return false;
    volatile uint8_t* const base = aperture(d) + off;
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t i = 0; i < w * 2; ++i) {
            volatile uint8_t& v = base[size_t{y + j} * d->pitch + x * 2 + i];
            if (write) v = data[size_t{j} * w * 2 + i];
            else data[size_t{j} * w * 2 + i] = v;
        }
    return true;
}

bool tex_rows(LgDev* d, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint8_t* data, bool write) {
    if (layer || !w || !h || d->dead) return false;
    lg_wait_idle(&d->base);
    if (t.fmt == PipeFmt::kZ16Unorm && (t.driver_zs || t.driver_layout) && !level) return zs_rows(d, t.mem.vram, x, y, w, h, data, write);
    TexEntry* e = tex_find(d, t, write);
    if (!e) {
        if (write) return false;
        // never written: what the BO holds, as gpu-srv cleared it
        for (size_t i = 0; i < size_t{w} * h * pipe::fmt_info(t.fmt).bytes; ++i) data[i] = 0;
        return true;
    }
    if (level >= e->lay.levels || x + w > e->lay.lw[level] || y + h > e->lay.lh[level]) return false;
    if (e->dirty_pad && write) tex_repad(d, *e), lg_wait_idle(&d->base);
    level_rows(d, *e, level, x, y, w, h, data, write);
    return true;
}

bool lg_tex_write(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const void* data) {
    return tex_rows(dev_of(self), t, level, layer, x, y, w, h, const_cast<uint8_t*>(static_cast<const uint8_t*>(data)), true);
}
bool lg_tex_read(FbDev* self, const pipe::Texture& t, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, uint32_t w, uint32_t h, void* data) {
    return tex_rows(dev_of(self), t, level, layer, x, y, w, h, static_cast<uint8_t*>(data), false);
}

// Textures live in the driver's heap; the BO only names them, at the size of the linear layout
uint64_t lg_tex_size(FbDev* self, const pipe::Texture& t) {
    const LgDev* d = dev_of(self);
    if (t.depth != 1 || t.samples > 1 || !d->pitch) return 0;
    if (t.fmt == PipeFmt::kZ16Unorm) // render targets only, in lines of the global pitch
        return t.levels == 1 && t.target == PipeTexTarget::k2D && t.width * 2 <= d->pitch && t.height <= kMaxCoord ? zs_bytes(d, t.height) : 0;
    TexLayout l;
    if (!l.init(t.fmt, t.target, t.width, t.height, t.levels, d->pitch)) return 0;
    return pipe::linear_size(t.fmt, t.target, t.width, t.height, 1, t.levels);
}

uint64_t lg_zs_size(FbDev* self, PipeFmt fmt, uint32_t width, uint32_t height, uint32_t) {
    const LgDev* d = dev_of(self);
    if (fmt != PipeFmt::kZ16Unorm || !d->pitch || width * 2 > d->pitch || width > kMaxCoord || height > kMaxCoord) return 0;
    return zs_bytes(d, height);
}

} // namespace

uint64_t zs_bytes(const LgDev* d, uint32_t height) { return uint64_t{d->pitch} * height; }

// The padding of levels that are not a power of two from their last column and row, by copies that double each time
bool tex_repad(LgDev* d, TexEntry& e) {
    const TexLayout& t = e.lay;
    for (uint32_t l = 0; l < t.levels; ++l) {
        const uint32_t lx = e.x + t.x[l], ly = e.y + t.y[l], cpp = t.cpp;
        if (t.kx(l) == 1)
            for (uint32_t have = 1; t.lw[l] - 1 + have < t.sw[l]; have *= 2) {
                const uint32_t n = fm::min(have, t.sw[l] - (t.lw[l] - 1 + have));
                if (!copy_rect(d, lx + (t.lw[l] - 1 + have) * cpp, ly, lx + (t.lw[l] - 1) * cpp, ly, n * cpp, t.lh[l])) return false;
            }
        if (t.ky(l) == 1)
            for (uint32_t have = 1; t.lh[l] - 1 + have < t.sh[l]; have *= 2) {
                const uint32_t n = fm::min(have, t.sh[l] - (t.lh[l] - 1 + have));
                if (!copy_rect(d, lx, ly + t.lh[l] - 1 + have, lx, ly + t.lh[l] - 1, t.sw[l] * cpp, n)) return false;
            }
    }
    e.dirty_pad = false;
    return true;
}

// A change of the global pitch moves every byte: the stored levels go to the CPU and into a new heap
bool tex_save(LgDev* d, gpu::Vec<uint8_t>& out) {
    out.clear();
    lg_wait_idle(&d->base);
    for (const TexEntry& e : d->tex)
        for (uint32_t l = 0; l < e.lay.levels; ++l)
            for (uint32_t y = 0; y < e.lay.sh[l]; ++y) {
                const size_t at = out.size(), n = size_t{e.lay.sw[l]} * e.lay.cpp;
                if (!out.resize(at + n)) return false;
                for (size_t i = 0; i < n; ++i) out[at + i] = aperture(d)[size_t{e.y + e.lay.y[l] + y} * d->pitch + e.x + e.lay.x[l] + i];
            }
    return true;
}

void tex_restore(LgDev* d, uint32_t old_pitch, const gpu::Vec<uint8_t>& saved) {
    gpu::Vec<TexEntry> old;
    old.swap(d->tex);
    const uint32_t pitch = d->pitch;
    d->pitch = old_pitch;
    for (Page& p : d->pages)
        if (p.live) d->base.vram_give(&d->base, p.off, uint64_t{p.rows} * old_pitch);
    d->pitch = pitch;
    d->pages.clear(), d->shelves.clear(), d->spans.clear();
    size_t at = 0;
    for (const TexEntry& o : old) {
        TexEntry* e = find_or_make(d, o.bo, o.fmt, o.target, o.width, o.height, o.levels, true);
        if (!e && d->ring) usr::KlogLine(*d->ring).s("[laguna] texture lost at the change of the pitch");
        for (uint32_t l = 0; l < o.lay.levels; ++l)
            for (uint32_t y = 0; y < o.lay.sh[l]; ++y) {
                const size_t n = size_t{o.lay.sw[l]} * o.lay.cpp;
                if (e && at + n <= saved.size())
                    for (size_t i = 0; i < n; ++i) aperture(d)[size_t{e->y + e->lay.y[l] + y} * pitch + e->x + e->lay.x[l] + i] = saved[at + i];
                at += n;
            }
    }
}

void init_tex(FbDev& b) {
    b.pipe_tex_size = lg_tex_size, b.pipe_tex_write = lg_tex_write, b.pipe_tex_read = lg_tex_read, b.pipe_zs_size = lg_zs_size;
}

} // namespace fb::laguna
