// NVIDIA GF100 and Kepler block-linear texture layout, VM kind aliases and storage image slots (nv-fermi, nv-kepler)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/nv-fermi/cg/sm20_cg.h"

#include "core/pipe.h"
#include "drivers/nv-common/g80_state.h"
#include "drivers/nv-common/img_fmt.h"
#include "drivers/nv-common/vm_gf100.h"

namespace fb::nv::gf100 {

namespace P = gpu::pipe;

inline uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }
inline uint32_t mip(uint32_t v, uint32_t l) { return (v >> l) ? v >> l : 1; }

// ---- block-linear layout (nvc0_miptree_init_layout_tiled) ----

inline uint32_t tile_mode(uint32_t ny, uint32_t nz, bool l3d) {
    uint32_t t = ny > 64 ? 0x40 : ny > 32 ? 0x30 : ny > 16 ? 0x20 : ny > 8 ? 0x10 : 0;
    if (!l3d) return t;
    if (t > 0x20) t = 0x20;
    if (nz > 16 && t < 0x20) return t | 0x500;
    if (nz > 8) return t | 0x400;
    if (nz > 4) return t | 0x300;
    if (nz > 2) return t | 0x200;
    if (nz > 1) return t | 0x100;
    return t;
}

struct Level {
    uint64_t off = 0;
    uint32_t pitch = 0, tile = 0, nbx = 0, nby = 0, depth = 1, width = 0, height = 0;
};

struct Layout {
    uint32_t cpp = 0, layers = 1, tile0 = 0;
    bool l3d = false;
    uint64_t layer_stride = 0, size = 0;
};

// Layout of the whole texture and, when `want` < levels, of that level.
inline Layout tex_layout(abi::PipeFmt fmt, abi::PipeTexTarget target, uint32_t w0, uint32_t h0, uint32_t d0, uint32_t levels,
                  uint32_t want = ~0u, Level* out = nullptr) {
    const P::FmtInfo& fi = P::fmt_info(fmt);
    Layout ly;
    ly.cpp = fi.bytes;
    ly.l3d = target == abi::PipeTexTarget::k3D;
    ly.layers = ly.l3d ? 1 : d0;
    uint64_t total = 0;
    for (uint32_t l = 0; l < levels; ++l) {
        Level lv;
        lv.width = mip(w0, l), lv.height = mip(h0, l), lv.depth = ly.l3d ? mip(d0, l) : 1;
        lv.nbx = fi.compressed ? (lv.width + 3) / 4 : lv.width;
        lv.nby = fi.compressed ? (lv.height + 3) / 4 : lv.height;
        lv.tile = tile_mode(lv.nby, lv.depth, ly.l3d);
        lv.pitch = static_cast<uint32_t>(align_up(uint64_t{lv.nbx} * ly.cpp, 64));
        lv.off = total;
        if (!l) ly.tile0 = lv.tile;
        if (l == want && out) *out = lv;
        total += uint64_t{lv.pitch} * align_up(lv.nby, 8u << ((lv.tile >> 4) & 0xf)) *
                 align_up(lv.depth, 1u << ((lv.tile >> 8) & 0xf));
    }
    const uint32_t t = ly.tile0;
    ly.layer_stride = ly.layers > 1 ? align_up(total, 512ull << ((t + (t >> 4) + (t >> 8)) & 0xf)) : total;
    ly.size = ly.layer_stride * ly.layers;
    return ly;
}

// Multisampled images are block-linear images of (w << sx) x (h << sy) samples per layer, sample s of pixel (x, y)
// at ((x << sx) + (s & 1 | s >> 1 & 2), (y << sy) + (s >> 1 & 1)): envytools g80-surface MS2 2x1, MS4 2x2, MS8 4x2.
// mode is MULTISAMPLE_MODE and the TIC MULTI_SAMPLE_COUNT (g80_msaa_mode); 0 for other counts.
struct MsShape {
    uint32_t sx = 0, sy = 0, mode = 0;
};
inline MsShape ms_shape(uint32_t samples) {
    return samples == 2 ? MsShape{1, 0, 1} : samples == 4 ? MsShape{1, 1, 2} : samples == 8 ? MsShape{2, 1, 3} : MsShape{};
}

inline Layout tex_layout(const P::Texture& t, uint32_t want = ~0u, Level* out = nullptr) {
    const MsShape m = ms_shape(t.samples);
    return tex_layout(t.fmt, t.target, t.width << m.sx, t.height << m.sy, t.depth, t.levels, want, out);
}

// Storage image slot of a bound image (Sm20 contract, Mesa nvc0_validate_suf / nvc0_set_surface_info): the
// IMAGE(k) method words, the c[0] info words and the compile key; va is the VM address of the texture memory.
// raw: the format has no rt format, the slot only gives the texel size (loads and atomics, no stores).
struct ImgSlot {
    uint32_t words[6] = {};
    uint32_t info[nvf::kSm20ImgInfoStride / 4] = {};
    nvf::Sm20Image key;
    bool raw = false;
};
// va: the texture in the kVmBlBase view, a buffer in the kVmBase view (img_va)
inline bool img_slot(const P::Image& im, uint64_t va, ImgSlot& s) {
    using abi::PipeFmt;
    using T = abi::PipeTexTarget;
    const P::Texture& t = im.tex;
    s = ImgSlot{};
    s.key.fmt = nv::img_fmt(t.fmt);
    const uint32_t bytes = s.key.fmt.bytes();
    if (t.target == T::kBuffer) { // the shader addresses texels linearly; no surface slot
        if (!s.key.fmt.bits[0] || P::fmt_info(t.fmt).bytes != bytes || !t.width || uint64_t{t.width} * bytes > t.mem.size ||
            (va & (bytes - 1)))
            return false;
        s.info[0] = t.width, s.info[1] = s.info[2] = 1;
        s.info[8] = static_cast<uint32_t>(va), s.info[9] = static_cast<uint32_t>(va >> 32);
        s.words[4] = 0x14000; // unbound
        return true;
    }
    if (!s.key.fmt.bits[0] || im.level >= t.levels || t.samples > 1 || t.target == T::k2DMS ||
        t.target == T::k2DMSArray || P::fmt_info(t.fmt).bytes != bytes || (im.slice && t.target != T::k3D))
        return false;
    Level lv;
    const Layout ly = tex_layout(t, im.level, &lv);
    if (ly.size > t.mem.size || (ly.size >> 32)) return false; // shader offsets are 32 bits
    // sRGB is encoded by the shader into the linear format
    const PipeFmt lin = t.fmt == PipeFmt::kR8G8B8A8Srgb ? PipeFmt::kR8G8B8A8Unorm : t.fmt == PipeFmt::kB8G8R8A8Srgb ? PipeFmt::kB8G8R8A8Unorm : t.fmt;
    uint32_t rt = nv::g80::rt_fmt(lin);
    if (!rt) { // R8 / R16 / R32 / RG32 / RGBA32 UINT of the texel size
        rt = bytes == 1 ? 0xf6 : bytes == 2 ? 0xf1 : bytes == 4 ? 0xe4 : bytes == 8 ? 0xcd : 0xc2;
        s.raw = true;
    }
    uint64_t a = va + lv.off;
    uint32_t w = lv.width, h = lv.height;
    uint32_t* in = s.info;
    in[0] = lv.width, in[1] = lv.height;
    if (ly.l3d) { // the z blocks side by side: (pitch << tz) bytes wide, rows of the level per z block
        const uint32_t tz = (lv.tile >> 8) & 0xf, rows = static_cast<uint32_t>(align_up(lv.nby, 8u << ((lv.tile >> 4) & 0xf)));
        s.key.l3d = true;
        w = lv.pitch / bytes << tz;
        h = rows * static_cast<uint32_t>(align_up(lv.depth, 1u << tz) >> tz);
        in[2] = im.slice ? 1 : lv.depth, in[4] = im.slice ? t.first_layer : 0, in[5] = tz, in[6] = rows;
        if (im.slice && t.first_layer >= lv.depth) return false;
    } else {
        a += uint64_t{t.first_layer} * ly.layer_stride;
        in[2] = P::view_layers(t), in[3] = static_cast<uint32_t>(ly.layer_stride >> 8);
    }
    if (h > 0xffff || (a & 0xff)) return false;
    // global path: block geometry and strides in bytes (block rows of GOBs, layers or rows of z blocks)
    const uint32_t ty = (lv.tile >> 4) & 0xf, tz = (lv.tile >> 8) & 0xf;
    const uint64_t row = uint64_t{lv.pitch} << (3 + ty + tz), brows = align_up(lv.nby, 8u << ty) >> (3 + ty);
    const uint64_t zs = ly.l3d ? row * brows : ly.layer_stride;
    if ((row >> 32) || (zs >> 32)) return false;
    in[7] = ty, in[8] = static_cast<uint32_t>(a), in[9] = static_cast<uint32_t>(a >> 32);
    in[10] = static_cast<uint32_t>(row), in[11] = static_cast<uint32_t>(zs), in[12] = 9 + ty, in[13] = 9 + ty + tz;
    s.words[0] = static_cast<uint32_t>(a >> 32), s.words[1] = static_cast<uint32_t>(a), s.words[2] = w, s.words[3] = h;
    s.words[4] = rt << 4 | 0x14u << 12, s.words[5] = lv.tile & 0xff; // colour format, zeta 0x14 as Mesa; no Z tiling
    return true;
}

} // namespace fb::nv::gf100
