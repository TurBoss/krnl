// Apple AGX (G13) image layouts: GPU tiling, twiddled and linear miptrees, compression metadata, tile buffer
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/apple-agx/layout.h"

#include "drivers/apple-agx/format.h"

namespace fb::apple_agx::layout {

namespace {

uint32_t minify(uint32_t v, uint32_t l) { return v >> l ? v >> l : 1u; }
uint32_t npot(uint32_t v) { return v <= 1 ? 1u : 1u << (32 - __builtin_clz(v - 1)); }
uint32_t ceil_div(uint32_t a, uint32_t b) { return (a + b - 1) / b; }
uint64_t align(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }
uint32_t ilog2(uint32_t v) { return 31u - static_cast<uint32_t>(__builtin_clz(v)); }

// Largest tile of one 16 KiB page for an element size (layout.c:41)
bool max_tile(uint32_t bytes, uint32_t& w, uint32_t& h) {
    if (!bytes || (bytes & (bytes - 1)) || bytes > 64) return false;
    const uint32_t lg = ilog2(bytes); // tile area is 16384 / bytes elements, width first
    w = 1u << (7 - lg / 2);
    h = 1u << (7 - (lg + 1) / 2);
    return true;
}

// Interleaves the bits of v to the even positions (layout.h:253)
uint32_t spread(uint32_t v) {
    uint32_t r = 0;
    for (uint32_t i = 0; i < 16; ++i) r |= (v >> i & 1u) << (2 * i);
    return r;
}

uint32_t eff_w(uint32_t w, uint32_t s) { return w * (s == 4 ? 2u : 1u); } // samples side by side (layout.h:306)
uint32_t eff_h(uint32_t h, uint32_t s) { return h * (s >= 2 ? 2u : 1u); }

uint32_t blk_x(const Desc& d, uint32_t px) { return ceil_div(px, d.block_w); }
uint32_t blk_y(const Desc& d, uint32_t px) { return ceil_div(px, d.block_h); }

void make_linear(Layout& l) {
    const Desc& d = l.d;
    l.linear_stride = d.linear_stride ? d.linear_stride : static_cast<uint32_t>(align(uint64_t(d.width) * d.bytes, kCacheLine));
    l.layer_stride = align(uint64_t(l.linear_stride) * d.height, kCacheLine);
    l.level_offset[1] = uint64_t(l.linear_stride) * d.height;
    l.stride_el[0] = d.width;
    l.size = l.layer_stride * d.depth;
}

void make_gpu(Layout& l) {
    const Desc& d = l.d;
    const uint32_t B = d.bytes * d.samples;
    const uint32_t w_el = blk_x(d, d.width), h_el = blk_y(d, d.height);
    const bool bc = d.block_w > 1 || d.block_h > 1;
    uint32_t tw, th;
    max_tile(B, tw, th);
    const uint32_t stx = ceil_div(w_el, tw), sty = ceil_div(h_el, th), sarea = stx * sty;
    // Levels with at least one whole tile in both directions keep the large tiles (layout.c:96)
    uint32_t pot_level = 0;
    for (uint32_t pw = d.block_w * w_el, ph = d.block_h * h_el;; ++pot_level) {
        if (blk_x(d, pw) < tw || blk_y(d, ph) < th) break;
        pw = minify(pw, 1), ph = minify(ph, 1);
    }
    uint64_t off = 0;
    const uint32_t large = pot_level < l.levels ? pot_level : l.levels;
    for (uint32_t lv = 0; lv < large; ++lv) {
        const uint32_t mask = (1u << lv) - 1;
        const bool pad_left = stx & mask, pad_bottom = sty & mask;
        uint32_t tiles = sarea >> (2 * lv);
        if (pad_left) tiles += sty >> lv;
        if (pad_bottom) tiles += stx >> lv;
        if (pad_left && pad_bottom) tiles += 1;
        l.level_offset[lv] = off;
        off = align(off + uint64_t(B) * tiles * tw * th, kCacheLine);
        l.stride_el[lv] = blk_x(d, minify(d.width, lv)) + (bc && pad_left ? 1u : 0u);
        l.tile_w[lv] = tw, l.tile_h[lv] = th;
    }
    // Then power-of-two levels, each with the largest square tile that fits (layout.c:140)
    uint32_t potw = bc ? minify(npot(w_el), pot_level) : npot(minify(w_el, pot_level));
    uint32_t poth = bc ? minify(npot(h_el), pot_level) : npot(minify(h_el, pot_level));
    for (uint32_t lv = pot_level; lv < l.levels; ++lv) {
        l.level_offset[lv] = off;
        off = align(off + uint64_t(B) * potw * poth, kCacheLine);
        const uint32_t t = bc ? npot(potw < poth ? potw : poth) : npot(minify(w_el < h_el ? w_el : h_el, lv));
        l.tile_w[lv] = l.tile_h[lv] = t;
        l.stride_el[lv] = blk_x(d, minify(d.width, lv));
        potw = minify(potw, 1), poth = minify(poth, 1);
    }
    l.level_offset[l.levels] = off;
    l.mip_tail_first = large;
    bool pal = l.levels != 1 && off > kPage;
    if (d.depth == 1 && !d.zs) pal = false;
    pal |= d.writeable || (d.renderable && d.depth > 1);
    l.page_aligned_layers = pal;
    l.layer_stride = pal ? align(off, kPage) : off;
    l.size = l.layer_stride * d.depth;
}

void make_twiddled(Layout& l) {
    const Desc& d = l.d;
    const uint32_t B = d.bytes * d.samples;
    const uint32_t w_el = blk_x(d, d.width), h_el = blk_y(d, d.height);
    const bool bc = d.block_w > 1 || d.block_h > 1;
    uint64_t off = 0;
    for (uint32_t lv = 0; lv < l.levels; ++lv) {
        const uint32_t aw = minify(npot(w_el), lv), ah = minify(npot(h_el), lv);
        const uint32_t lw = bc ? aw : npot(minify(w_el, lv)), lh = bc ? ah : npot(minify(h_el, lv));
        l.level_offset[lv] = off;
        off = align(off + uint64_t(B) * aw * ah, kCacheLine);
        l.stride_el[lv] = lw;
        l.tile_w[lv] = l.tile_h[lv] = lw < lh ? lw : lh;
    }
    l.level_offset[l.levels] = off;
    l.page_aligned_layers = true;
    l.layer_stride = align(off, kPage);
    l.size = l.layer_stride * d.depth;
}

// 8 bytes of metadata per 16x16 sample tile, twiddled over power-of-two sizes (layout.c:255)
void make_metadata(Layout& l) {
    const Desc& d = l.d;
    uint32_t ws = static_cast<uint32_t>(align(eff_w(d.width, d.samples), 16));
    uint32_t hs = static_cast<uint32_t>(align(eff_h(d.height, d.samples), 16));
    const uint32_t major = ws > hs ? ws : hs;
    l.metadata_offset = l.size;
    uint64_t cb = 0;
    for (uint32_t lv = 0; lv < l.levels && minify(major, lv) >= 16; ++lv) {
        l.metadata_level_offset[lv] = cb;
        cb += align(uint64_t(ceil_div(npot(ws), 16)) * ceil_div(npot(hs), 16) * 8, kCacheLine);
        ws = ceil_div(ws, 2), hs = ceil_div(hs, 2);
    }
    l.metadata_layer_stride = cb;
    l.size += cb * d.depth;
}

} // namespace

bool make(const Desc& d, Layout& l) {
    l = Layout{};
    l.d = d;
    if (!d.width || !d.height || !d.depth || !d.levels || !d.bytes || !d.samples || !d.block_w || !d.block_h) return false;
    if (d.width > 16384 || d.height > 16384) return false;
    const bool bc = d.block_w > 1 || d.block_h > 1;
    if (d.samples != 1 && (bc || (d.samples != 2 && d.samples != 4))) return false;
    if (d.compressed && (bc || d.writeable || d.tiling == Tiling::kLinear || !can_compress(d.width, d.height, d.samples)))
        return false;
    if (d.tiling == Tiling::kLinear) {
        if (d.levels != 1 || d.samples != 1 || bc || (d.linear_stride & 15)) return false;
    } else {
        uint32_t tw, th;
        if (d.linear_stride || !max_tile(d.bytes * d.samples, tw, th)) return false;
    }
    l.levels = d.levels;
    if (d.levels > 1) { // the hardware derives strides from the full chain (layout.c:340)
        uint32_t major = d.width > d.height ? d.width : d.height;
        if (d.mipmapped_z && d.depth > major) major = d.depth;
        l.levels = ilog2(major) + 1;
    }
    if (l.levels > kMaxLevels) return false;
    if (d.tiling == Tiling::kLinear) make_linear(l);
    else if (d.tiling == Tiling::kGpu) make_gpu(l);
    else make_twiddled(l);
    if (d.compressed) make_metadata(l);
    l.size = align(l.size, kCacheLine);
    return true;
}

uint32_t el_w(const Layout& l, uint32_t level) { return blk_x(l.d, minify(l.d.width, level)); }
uint32_t el_h(const Layout& l, uint32_t level) { return blk_y(l.d, minify(l.d.height, level)); }

uint64_t tiled_offset(const Layout& l, uint32_t level, uint32_t x, uint32_t y) {
    const uint32_t tw = l.tile_w[level], th = l.tile_h[level];
    const uint32_t per_row = ceil_div(l.stride_el[level], tw);
    const uint64_t tile = uint64_t(y / th) * per_row + x / tw;
    const uint32_t in = spread(x & (tw - 1)) | spread(y & (th - 1)) << 1; // layout.c memcpy_small space masks
    return (tile * tw * th + in) * (uint64_t(l.d.bytes) * l.d.samples);
}

uint64_t offset(const Layout& l, uint32_t layer, uint32_t level, uint32_t x, uint32_t y) {
    const uint64_t base = layer * l.layer_stride + l.level_offset[level];
    if (l.d.tiling == Tiling::kLinear) return base + uint64_t(y) * l.linear_stride + uint64_t(x) * l.d.bytes;
    return base + tiled_offset(l, level, x, y);
}

void tile(const Layout& l, uint8_t* image, uint32_t layer, uint32_t level, const uint8_t* src, uint32_t src_pitch,
          uint32_t x0, uint32_t y0, uint32_t w, uint32_t h) {
    const uint32_t B = l.d.bytes * l.d.samples;
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x)
            __builtin_memcpy(image + offset(l, layer, level, x0 + x, y0 + y), src + uint64_t(y) * src_pitch + uint64_t(x) * B, B);
}

void detile(const Layout& l, const uint8_t* image, uint32_t layer, uint32_t level, uint8_t* dst, uint32_t dst_pitch,
            uint32_t x0, uint32_t y0, uint32_t w, uint32_t h) {
    const uint32_t B = l.d.bytes * l.d.samples;
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x)
            __builtin_memcpy(dst + uint64_t(y) * dst_pitch + uint64_t(x) * B, image + offset(l, layer, level, x0 + x, y0 + y), B);
}

bool can_compress(uint32_t w, uint32_t h, uint32_t samples) {
    return eff_w(w, samples) >= 16 && eff_h(h, samples) >= 16;
}

bool level_compressed(const Layout& l, uint32_t level) {
    const uint32_t ws = eff_w(l.d.width, l.d.samples), hs = eff_h(l.d.height, l.d.samples);
    return l.d.compressed && minify(ws < hs ? ws : hs, level) >= 16; // layout.h:353
}

bool tilebuffer(const abi::PipeFmt* fmts, uint32_t n, uint32_t samples, Tib& t) {
    t = Tib{};
    t.samples = samples;
    if (n > kMaxRts || (samples != 1 && samples != 2 && samples != 4)) return false;
    fmt::Info inf[kMaxRts];
    uint32_t order[kMaxRts];
    for (uint32_t i = 0; i < n; ++i) {
        order[i] = i;
        if (fmts[i] == abi::PipeFmt::kNone) continue;
        if (!fmt::info(fmts[i], inf[i]) || !inf[i].renderable) return false;
    }
    // Descending alignment, stable, so that no padding is needed (agx_tilebuffer.c:40)
    for (uint32_t i = 1; i < n; ++i)
        for (uint32_t j = i; j > 0 && inf[order[j - 1]].tib_align < inf[order[j]].tib_align; --j) {
            const uint32_t s = order[j];
            order[j] = order[j - 1], order[j - 1] = s;
        }
    uint32_t off = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t rt = order[i];
        if (fmts[rt] == abi::PipeFmt::kNone) continue;
        const uint32_t next = off + inf[rt].tib_bytes;
        if (next <= 64 && align(next, 8) * 256 * samples <= 32767) t.offset[rt] = static_cast<uint8_t>(off), off = next;
        else t.spilled[rt] = true;
    }
    if (samples > 1 && !off) off = 1;
    t.sample_bytes = static_cast<uint32_t>(align(off, 8));
    const uint32_t px = t.sample_bytes * samples;
    t.tile_px = px * 1024 <= 32767 ? 32 * 32 : px * 512 <= 32767 ? 32 * 16 : 16 * 16;
    return true;
}

} // namespace fb::apple_agx::layout
