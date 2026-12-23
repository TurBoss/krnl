// Broadcom V3D binning and rendering control lists of a frame
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/bcm-v3d/cl.h"

// Frame structure after Mesa src/gallium/drivers/v3d/v3dx_rcl.c and v3dx_draw.c (start_binning), sizes after
// src/broadcom/common/v3d_util.c and v3d_limits.h.
namespace fb::v3d {

constexpr uint32_t kInitialBlockBytes = 128, kInitialBlockEnum = 1; // tile list block the binner starts each tile with
constexpr uint32_t kOverflowBlockEnum = 0;                          // 64-byte blocks after it
constexpr uint32_t kTileStateBytes = 256;                           // per tile and layer
constexpr uint32_t kMaxSupertiles = 256;
constexpr uint32_t kBinOverflowBytes = 256u * 1024u;                // binner memory handed out on OOM (Linux)

struct TileSize {
    uint32_t w = 0, h = 0;
};
constexpr uint32_t log2_tile(uint32_t s) { return s == 64 ? 3 : s == 32 ? 2 : s == 16 ? 1 : 0; }

// 4.2 by render target count, largest bpp class and MSAA or double buffering; 7.1 by the colour and depth bytes
// of a tile that fit the TLB (16 KiB colour, 16 KiB depth, 8 KiB auxiliary depth that frees the main one for colour)
inline TileSize choose_tile_size(uint32_t ver, uint32_t rts, uint32_t max_bpp, uint32_t color_bytes, bool msaa,
                                 bool double_buffer) {
    constexpr uint8_t kSizes[][2] = {{64, 64}, {64, 32}, {32, 32}, {32, 16}, {16, 16}, {16, 8}, {8, 8}};
    constexpr uint32_t kCount = sizeof(kSizes) / sizeof(kSizes[0]);
    uint32_t i = 0;
    if (ver >= 71) {
        const uint32_t color = color_bytes * (msaa ? 4 : 1), depth = 4u * (msaa ? 4 : 1);
        for (; i + 1 < kCount; ++i) {
            const uint32_t px = uint32_t{kSizes[i][0]} * kSizes[i][1];
            if ((px * depth <= 8192u && px * color <= 32768u) || (px * depth <= 16384u && px * color <= 16384u)) break;
        }
        i += double_buffer;
    } else {
        i = (rts > 4 ? 3 : rts > 2 ? 2 : rts > 1 ? 1 : 0) + (msaa ? 2 : double_buffer ? 1 : 0) + max_bpp;
    }
    if (i >= kCount) i = kCount - 1;
    return {kSizes[i][0], kSizes[i][1]};
}

struct BinMemory {
    uint32_t tile_alloc = 0, tile_state = 0; // bytes
};
// The binner takes the initial blocks, then 4 KiB chunks; two of them come before it can report OOM. A pool
// that grows with the draws keeps OOM rare (Mesa v3d_tile_alloc_sizes).
inline BinMemory bin_memory(uint32_t layers, uint32_t tiles_x, uint32_t tiles_y, uint32_t draws) {
    const uint32_t tiles = layers * tiles_x * tiles_y * kInitialBlockBytes;
    uint32_t pool = tiles * (draws ? draws : 1) / 2;
    if (pool > 512u * 1024u) pool = 512u * 1024u;
    const uint32_t bytes = ((tiles + 4095u) & ~4095u) + 8192u + pool;
    return {(bytes + 4095u) & ~4095u, layers * tiles_x * tiles_y * kTileStateBytes};
}

// Supertiles grow until the frame has fewer than 256 in each direction and at most 256 in all
inline cl::SupertileCfg supertiles(uint32_t tiles_x, uint32_t tiles_y) {
    cl::SupertileCfg c;
    c.tiles_w = tiles_x, c.tiles_h = tiles_y;
    for (;;) {
        c.frame_st_w = (tiles_x + c.st_w - 1) / c.st_w, c.frame_st_h = (tiles_y + c.st_h - 1) / c.st_h;
        if (c.frame_st_w < kMaxSupertiles && c.frame_st_h < kMaxSupertiles && c.frame_st_w * c.frame_st_h <= kMaxSupertiles)
            return c;
        if (c.st_w < c.st_h) ++c.st_w;
        else ++c.st_h;
    }
}

// A colour or depth/stencil surface of the frame with what happens to it per tile
struct Attachment {
    cl::TileIo io;        // buffer, address, memory format and image format; load and store use the same
    cl::RtCfg rt;         // colour only: internal format and clear colour
    uint32_t layer_stride = 0; // bytes from one layer to the next
    bool load = false, store = false, clear = false;
    bool load_src = false; // loads read src instead of io: a copy through the tile buffer
    cl::TileIo src;
};

struct Frame {
    uint32_t width = 0, height = 0, layers = 1;
    uint32_t rts = 0;
    const Attachment* color = nullptr; // rts of them
    const Attachment* zs = nullptr;
    uint32_t depth_type = cl::kDepth32f;
    float clear_z = 1.0f;
    uint32_t clear_stencil = 0;
    bool msaa = false, double_buffer = false;
    bool early_z = false, early_z_greater = false; // all draws test in one direction: GT/GE or LT/LE
    uint32_t draw_x0 = 0, draw_y0 = 0, draw_x1 = 0, draw_y1 = 0; // pixels rasterized, [x0, x1)
    bool rasterize = true;
    // Binner memory, GPU addresses
    uint32_t tile_alloc = 0, tile_alloc_bytes = 0, tile_state = 0;
    uint32_t occlusion = 0;
    uint32_t draws = 1;
};

struct FrameLayout {
    TileSize tile;
    uint32_t tiles_x = 0, tiles_y = 0, max_bpp = 0, color_bytes = 0;
    BinMemory mem;
};

inline uint32_t bpp_bytes(uint32_t bpp) { return 4u << bpp; }

inline FrameLayout frame_layout(uint32_t ver, const Frame& f) {
    FrameLayout l;
    for (uint32_t i = 0; i < f.rts; ++i) {
        if (f.color[i].rt.bpp > l.max_bpp) l.max_bpp = f.color[i].rt.bpp;
        l.color_bytes += bpp_bytes(f.color[i].rt.bpp);
    }
    if (!l.color_bytes) l.color_bytes = 4;
    l.tile = choose_tile_size(ver, f.rts ? f.rts : 1, l.max_bpp, l.color_bytes, f.msaa, f.double_buffer);
    l.tiles_x = (f.width + l.tile.w - 1) / l.tile.w, l.tiles_y = (f.height + l.tile.h - 1) / l.tile.h;
    l.mem = bin_memory(f.layers, l.tiles_x, l.tiles_y, f.draws);
    return l;
}

// Binning list up to its draws: the binner state for the frame, then Start Tile Binning
inline bool bcl_begin(cl::Writer& w, uint32_t ver, const Frame& f, const FrameLayout& l) {
    cl::number_of_layers(w, ver, f.layers); // before the binning mode, for layered frames
    cl::BinCfg b;
    b.width = f.width, b.height = f.height, b.rts = f.rts ? f.rts : 1, b.max_bpp = l.max_bpp;
    b.msaa = f.msaa, b.double_buffer = f.double_buffer;
    b.log2_tile_w = log2_tile(l.tile.w), b.log2_tile_h = log2_tile(l.tile.h);
    b.initial_block = kInitialBlockEnum, b.block = kOverflowBlockEnum;
    cl::tile_binning_mode_cfg(w, ver, b);
    cl::simple(w, ver, cl::kFlushVcdCache);
    cl::occlusion_query_counter(w, ver, f.occlusion); // 0 disables what an earlier job left
    cl::simple(w, ver, cl::kStartTileBinning);
    return w.ok();
}
// Flush caps the tile lists of the binner with their return
inline bool bcl_end(cl::Writer& w, uint32_t ver) {
    cl::simple(w, ver, cl::kFlush);
    return w.ok();
}

// Per-tile list in indirect memory: loads, the binned primitives, stores
inline cl::TileIo layer_io(const Attachment& a, uint32_t layer, bool load = false) {
    cl::TileIo io = load && a.load_src ? a.src : a.io;
    io.addr += layer * a.layer_stride;
    return io;
}

inline bool generic_tile_list(cl::Writer& t, uint32_t ver, const Frame& f, uint32_t layer, uint32_t& start, uint32_t& end) {
    start = t.here();
    cl::simple(t, ver, cl::kTileCoordinatesImplicit);
    for (uint32_t i = 0; i < f.rts; ++i)
        if (f.color[i].load) cl::tile_buffer_io(t, ver, false, layer_io(f.color[i], layer, true));
    if (f.zs && f.zs->load) cl::tile_buffer_io(t, ver, false, layer_io(*f.zs, layer));
    cl::simple(t, ver, cl::kEndOfLoads);
    cl::prim_list_format(t, ver, 2, false);
    cl::set_instance_id(t, ver, 0);
    cl::branch_implicit_tile(t, ver, 0);
    bool stored = false, clear = false;
    for (uint32_t i = 0; i < f.rts; ++i) {
        clear |= f.color[i].clear;
        if (!f.color[i].store) continue;
        cl::TileIo io = layer_io(f.color[i], layer);
        io.clear = false;
        cl::tile_buffer_io(t, ver, true, io), stored = true;
    }
    if (f.zs && f.zs->store) {
        cl::TileIo io = layer_io(*f.zs, layer);
        io.clear = false; // GFXH-1461/1689: the store's clear bit is broken for depth/stencil
        cl::tile_buffer_io(t, ver, true, io), stored = true;
    }
    if (f.zs) clear |= f.zs->clear;
    if (!stored) {
        cl::TileIo none;
        cl::tile_buffer_io(t, ver, true, none);
    }
    // Clears for the next tile; the 4.2 Z/S bit is broken, the colour bit clears Z/S as well (GFXH-1461)
    if (clear) cl::clear_tile_buffers(t, ver, true, true);
    cl::simple(t, ver, cl::kEndOfTileMarker);
    cl::simple(t, ver, cl::kReturn);
    end = t.here();
    return t.ok();
}

// Rendering list: tile buffer configuration, two dummy tiles that clear the buffers (GFXH-1742: the TLB format
// must settle before fragment shaders start), the per-tile list and the supertiles to render.
inline bool rcl(cl::Writer& w, cl::Writer& tiles, uint32_t ver, const Frame& f, const FrameLayout& l) {
    cl::RenderCfg c;
    c.width = f.width, c.height = f.height, c.rts = f.rts ? f.rts : 1, c.max_bpp = l.max_bpp;
    c.msaa = f.msaa, c.double_buffer = f.double_buffer, c.depth_type = f.depth_type;
    c.early_z_disable = !f.zs || !f.early_z, c.early_z_dir = f.early_z_greater;
    c.log2_tile_w = log2_tile(l.tile.w), c.log2_tile_h = log2_tile(l.tile.h);
    cl::rendering_common(w, ver, c);
    uint32_t base = 0; // 7.1: tile buffer offset of the render target, in 512-bit units
    for (uint32_t i = 0; i < f.rts; ++i) {
        cl::RtCfg rt = f.color[i].rt;
        if (ver >= 71) {
            rt.stride = l.tile.w * bpp_bytes(rt.bpp) / 4u / 2u; // 128-bit units over two rows
            rt.base = base;
            base += l.tile.h * rt.stride / 8u;
        }
        cl::rendering_rt(w, ver, i, rt);
    }
    if (ver >= 71 && !f.rts) {
        cl::RtCfg unused;
        unused.stride = 1; // a stride of one marks the render target unused (Mesa v3dv)
        cl::rendering_rt(w, ver, 0, unused);
    }
    if (ver < 71) {
        cl::RtCfg rts[4];
        for (uint32_t i = 0; i < f.rts && i < 4; ++i) rts[i] = f.color[i].rt;
        cl::rendering_color42(w, rts, f.rts);
    }
    cl::rendering_zs_clear(w, ver, f.clear_z, f.clear_stencil);
    cl::initial_block_size(w, ver, kInitialBlockEnum, true);
    const cl::SupertileCfg st = supertiles(l.tiles_x, l.tiles_y);
    for (uint32_t layer = 0; layer < f.layers; ++layer) {
        cl::tile_list_base(w, ver, f.tile_alloc + layer * l.tiles_x * l.tiles_y * kInitialBlockBytes, 0);
        cl::supertile_cfg(w, ver, st);
        cl::tile_coordinates(w, ver, 0, 0);
        for (uint32_t pass = 0; pass < 2; ++pass) {
            if (pass) cl::tile_coordinates(w, ver, 0, 0);
            cl::simple(w, ver, cl::kEndOfLoads);
            cl::TileIo none;
            cl::tile_buffer_io(w, ver, true, none);
            if (!pass || (f.double_buffer && l.tiles_x * l.tiles_y > 1)) cl::clear_tile_buffers(w, ver, true, true);
            cl::simple(w, ver, cl::kEndOfTileMarker);
        }
        cl::simple(w, ver, cl::kFlushVcdCache);
        uint32_t start = 0, end = 0;
        if (!generic_tile_list(tiles, ver, f, layer, start, end)) return false;
        cl::generic_tile_list(w, ver, start, end);
        if (!f.rasterize || f.draw_x1 <= f.draw_x0 || f.draw_y1 <= f.draw_y0) continue;
        const uint32_t sw = l.tile.w * st.st_w, sh = l.tile.h * st.st_h;
        for (uint32_t y = f.draw_y0 / sh; y <= (f.draw_y1 - 1) / sh; ++y)
            for (uint32_t x = f.draw_x0 / sw; x <= (f.draw_x1 - 1) / sw; ++x) cl::supertile_coords(w, ver, x, y);
    }
    cl::simple(w, ver, cl::kEndOfRendering);
    return w.ok() && tiles.ok();
}

} // namespace fb::v3d
