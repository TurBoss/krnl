// Intel Gen8 to Gen11 surface layouts: mip levels, array slices, 1D and 3D textures, separate stencil and hierarchical depth
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Vol 5 Memory Views (ICL: Memory Data Formats), Surface Layout: levels in MIPLAYOUT_BELOW, slices Surface QPitch rows apart,
// which RENDER_SURFACE_STATE (vol 2d) and the depth, stencil and hierarchical depth buffer commands (vol 2b, 2a) carry.

#include "drivers/intel-common/render.h"

namespace fb::gen8 {

namespace {

namespace P = gpu::pipe;

constexpr uint32_t kTileBytes = 128, kTileRows = 32; // Y tiles
constexpr uint32_t kTileW = 64;                      // W tiles: bytes and rows
constexpr uint32_t k1DAlign = 64;                    // SKL vol 5 1D Alignment Requirements, TRMODE_NONE
constexpr uint32_t kZsMaxPitch = 1u << 17;           // 3DSTATE_DEPTH_BUFFER and _STENCIL_BUFFER: [128B, 128KB]
constexpr uint32_t kHizAlign = 8;                    // vol 7 Hierarchical Depth Buffer: h_L with j = 8
constexpr uint32_t kLinearPad = 64;                  // vol 5 Buffer Padding Requirements: below linear surfaces

uint32_t align(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }
uint64_t align64(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }
uint32_t most(uint32_t a, uint32_t b) { return a > b ? a : b; }
uint32_t block(const P::Texture& t) { return P::fmt_info(t.fmt).compressed ? 4 : 1; }
bool is_3d(const P::Texture& t) { return t.target == abi::PipeTexTarget::k3D; }
bool is_cube(const P::Texture& t) { return t.target == abi::PipeTexTarget::kCube || t.target == abi::PipeTexTarget::kCubeArray; }
bool true_1d(const Device& d, const P::Texture& t, const TexLayout& y) { return d.gen9() && is_1d(t) && !y.tiled; }

// Pixels the levels are aligned to. Compressed: BDW one block (vol 5 Alignment Unit Size: i = j = 4 texels), SKL and later
// four blocks (SKL vol 5 2D Surfaces: w_L = i * p * ceil(W_L / (i * p)) with i = 4).
struct Unit {
    uint32_t i, j, bw;
    Unit(const Device& d, const P::Texture& t, const TexLayout& y) : bw(block(t)) {
        const uint32_t c = d.gen9() ? 4 * bw : bw;
        i = bw == 1 ? y.halign : c, j = bw == 1 ? y.valign : c;
    }
    uint32_t w(const P::Texture& t, uint32_t l) const { return align(minify(t.width, l), i); }
    uint32_t h(const P::Texture& t, uint32_t l) const { return align(minify(t.height, l), j); }
};

// Upper left pixel of a level in its slice
TexPos level_px(const P::Texture& t, const Unit& u, uint32_t level) {
    TexPos p;
    if (level) p.y = u.h(t, 0);
    if (level > 1) p.x = u.w(t, 1);
    for (uint32_t l = 2; l < level; ++l) p.y += u.h(t, l);
    return p;
}

void slice_px(const P::Texture& t, const Unit& u, uint32_t& w, uint32_t& h) {
    w = u.w(t, 0), h = u.h(t, 0);
    if (t.levels < 2) return;
    uint32_t right = 0;
    for (uint32_t l = 2; l < t.levels; ++l) right += u.h(t, l);
    w = most(w, u.w(t, 1) + (t.levels > 2 ? u.w(t, 2) : 0)), h += most(u.h(t, 1), right);
}

// BDW 3D: level L has 2^L of its D_L planes side by side in each row (vol 5 3D Surfaces, LOD_L,q)
uint32_t planes_across(const P::Texture& t, uint32_t l) { return minify(t.depth, l) < 1u << l ? minify(t.depth, l) : 1u << l; }
uint32_t plane_rows(const P::Texture& t, uint32_t l) { return (minify(t.depth, l) + (1u << l) - 1) >> l; }

void volume_px(const P::Texture& t, const Unit& u, uint32_t& w, uint32_t& h) {
    w = h = 0;
    for (uint32_t l = 0; l < t.levels; ++l) w = most(w, u.w(t, l) * planes_across(t, l)), h += u.h(t, l) * plane_rows(t, l);
}

TexPos volume_pos(const P::Texture& t, const Unit& u, uint32_t level, uint32_t q) {
    TexPos p;
    for (uint32_t l = 0; l < level; ++l) p.y += u.h(t, l) * plane_rows(t, l);
    p.x = (q & ((1u << level) - 1)) * u.w(t, level), p.y += (q >> level) * u.h(t, level);
    return p;
}

// Pitch, QPitch and bytes of y with its alignments and tiling; bytes 0 above max_pitch
TexLayout place(const Device& d, const P::Texture& t, TexLayout y, uint32_t bytes, uint32_t max_pitch) {
    const Unit u(d, t, y);
    uint32_t w, h;
    uint64_t rows;
    if (y.volume) { // Surface QPitch is not used by 3D surfaces
        volume_px(t, u, w, h);
        y.qpitch = u.h(t, 0) / u.bw, rows = h / u.bw;
    } else {
        slice_px(t, u, w, h);
        y.qpitch = align(h / u.bw, 4); // QPitch[16:2]; h is a multiple of VALIGN already
        if (is_3d(t) && y.tiled) y.qpitch = align(y.qpitch, kTileRows); // SKL vol 2d Surface QPitch: tiled 3D, tile height
        rows = uint64_t{y.qpitch} * (is_3d(t) ? t.depth : layer_count(t));
    }
    // vol 5 Buffer Padding Requirements: an even row of blocks, two more rows below cubes, one for 24, 48 and 96 bits
    const bool odd = u.bw == 1 && bytes % 3 == 0;
    rows = (u.bw > 1 ? align64(rows, 2) : rows) + (is_cube(t) ? 2 : 0) + (odd ? 1 : 0);
    if (y.w_tiled) {
        y.pitch = align(w, kTileW) * 2;
        y.bytes = align64(rows, kTileW) / 2 * y.pitch;
    } else if (y.tiled) {
        y.pitch = align(w / u.bw * bytes, kTileBytes);
        y.bytes = align64(rows, kTileRows) * y.pitch;
    } else {
        y.pitch = align(w / u.bw * bytes, 64);
        y.bytes = rows * y.pitch + kLinearPad + (odd ? 16 : 0);
    }
    if (y.pitch > max_pitch) y.bytes = 0;
    return y;
}

// Pixels, or the samples that multisampled depth interleaves (vol 5 Computing MIP Level Sizes)
struct SampleSize {
    uint32_t w, h;
    SampleSize(const P::Texture& t, uint32_t level) : w(minify(t.width, level)), h(minify(t.height, level)) {
        const auto n = static_cast<uint32_t>(__builtin_ctz(t.samples ? t.samples : 1));
        if (n) w = align(w, 2) << ((n + 1) / 2), h = align(h, 2) << (n / 2);
    }
};

// vol 7 Hierarchical Depth Buffer: HZ_QPitch = h_0 + max(h_1, h_2 + .. + h_m) and HZ_Width = ceil(Z_Width / 16) * 16
uint32_t hiz_qpitch(const P::Texture& t) {
    const auto h = [&](uint32_t l) { return align(SampleSize(t, l).h, kHizAlign); };
    uint32_t right = 0;
    for (uint32_t l = 2; l < t.levels; ++l) right += h(l);
    return h(0) + most(t.levels > 1 ? h(1) : 0, right);
}

uint32_t hiz_pitch(const P::Texture& t) { return align(align(SampleSize(t, 0).w, 16), kTileBytes); }

} // namespace

TexLayout tex_layout(const Device& d, const P::Texture& t) {
    TexLayout y;
    const uint32_t bytes = P::fmt_info(t.fmt).bytes;
    if (d.gen9() && is_1d(t)) { // SKL vol 5 1D Surfaces: levels side by side, QPitch in elements
        for (uint32_t l = 0; l < t.levels; ++l) y.qpitch += align(minify(t.width, l), k1DAlign);
        y.pitch = y.qpitch * bytes, y.bytes = uint64_t{y.pitch} * layer_count(t) + kLinearPad;
        return y;
    }
    y.volume = !d.gen9() && is_3d(t); // SKL and later: 3D slices are QPitch apart like array slices
    return place(d, t, y, bytes, ~0u);
}

TexImage tex_image(const Device& d, const P::Texture& t, const TexLayout& y, uint32_t level, uint32_t slice) {
    const TexPos p = native_pos(d, t, y, level, slice);
    return {uint64_t{p.y} * y.pitch + uint64_t{p.x} * P::fmt_info(t.fmt).bytes, y.pitch};
}

// Y tiles have 128 bytes x 32 rows, the W tiles of separate stencil 64 bytes x 64 rows with a pitch of two rows. 1D colour
// stays linear for images. Alignment Unit Size: D16_UNORM depth 8 x 4, other depth 4 x 4, stencil 8 x 8.
TexLayout native_layout(const Device& d, const P::Texture& t, ShadowKind kind, uint32_t bytes) {
    const bool color = kind != ShadowKind::kDepth && kind != ShadowKind::kStencil;
    if (color && is_1d(t)) return tex_layout(d, t);
    TexLayout y;
    y.tiled = true, y.w_tiled = kind == ShadowKind::kStencil, y.volume = !d.gen9() && is_3d(t);
    if (kind == ShadowKind::kDepth && bytes == 2) y.halign = 8;
    if (y.w_tiled) y.halign = y.valign = 8, bytes = 1;
    const uint32_t max = hw_caps(d).max_pitch;
    return place(d, t, y, bytes, color || max < kZsMaxPitch ? max : kZsMaxPitch);
}

TexPos native_pos(const Device& d, const P::Texture& t, const TexLayout& y, uint32_t level, uint32_t slice) {
    TexPos p;
    if (true_1d(d, t, y)) { // QPitch counts elements
        for (uint32_t k = 0; k < level; ++k) p.x += align(minify(t.width, k), k1DAlign);
        p.y = slice;
        return p;
    }
    const Unit u(d, t, y);
    p = y.volume ? volume_pos(t, u, level, slice) : level_px(t, u, level);
    p.x /= u.bw, p.y /= u.bw;
    if (!y.volume) p.y += slice * y.qpitch;
    return p;
}

// Layers of the driver's targets start at whole tiles, so that layer_of() can move the address to one
uint32_t target_rows(const Device&, ShadowKind kind, uint32_t height) {
    return align(height, kind == ShadowKind::kStencil ? kTileW : kTileRows);
}

// Textures and interleaved depth select the layer in the state, like their hierarchical depth; other layers of the driver's
// targets are surfaces of their own, also each sample slice of a multisampled colour layer.
HwSurf layer_of(HwSurf s, uint32_t layer) {
    if (s.native || s.interleaved) return s.layer += layer, s.depth = 1, s;
    const uint64_t rows = uint64_t{s.qpitch} * (s.samples > 1 ? s.samples : 1);
    s.addr += uint64_t{layer} * rows * (s.w_tiled ? s.pitch / 2 : s.pitch);
    if (s.depth) s.bytes /= s.depth;
    s.depth = 1;
    return s;
}

// HZ_Height = ceil((HZ_QPitch / 2) / 8) * 8 rows per layer in Y tiles. GL has no 3D depth textures.
uint64_t hiz_size(const Device&, const P::Texture& t) {
    if (is_3d(t)) return 0;
    return align64(uint64_t{align(hiz_qpitch(t) / 2, 8)} * layer_count(t), kTileRows) * hiz_pitch(t);
}

// All levels share the buffer, the hardware finds them by LOD. Operations cover blocks of 8 x 4 samples (vol 7 Depth Buffer
// Clear), which must not reach into the next level.
bool hiz_place(const Device&, const P::Texture& t, uint32_t level, HizSurf& out) {
    const SampleSize s(t, level);
    if (is_3d(t) || (level && (s.w % 8 || s.h % 4))) return false;
    out.addr = 0, out.pitch = hiz_pitch(t), out.qpitch = hiz_qpitch(t);
    return true;
}

} // namespace fb::gen8
