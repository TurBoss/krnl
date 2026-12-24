// Vivante GC resolve engine: copies between layouts, clears and tile status fast clears
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/vivante-gc/cmd.h"
#include "drivers/vivante-gc/hwdb.h"
#include "drivers/vivante-gc/tiling.h"

namespace fb::viv {

// An image the RS reads or writes: GPU addresses of both pipe halves (the second only for split layouts)
struct RsImage {
    uint32_t gpu = 0, gpu1 = 0;
    Tiling tiling = Tiling::kLinear;
    uint32_t stride = 0;
    uint32_t fmt = rs::kFmtA8r8g8b8;
};

// Tile status of a source image: unwritten tiles read as the clear value
struct RsTs {
    uint32_t status = 0, surface = 0;
    uint64_t clear = 0;
};

struct RsOp {
    RsImage src, dst;
    uint32_t width = 0, height = 0; // multiples of rs::kWidthAlign and rs::kHeightAlign
    bool clear = false;
    uint64_t fill = 0;              // clear: the pixel value, replicated to 32 bits for 16-bit pixels
    uint32_t clear_bits = 0xffff;   // clear: byte lanes written
    const RsTs* ts = nullptr;       // copy: source tile status
    bool down_x = false, down_y = false; // copy: averages 2x1 or 2x2 source pixels; the window counts source pixels
};

// Raw RS format of a pixel size (Mesa etnaviv_rs.c etna_compatible_rs_format); ~0u: none
constexpr uint32_t rs_raw_format(uint32_t cpp) { return cpp == 2 ? rs::kFmtA4r4g4b4 : cpp == 4 ? rs::kFmtA8r8g8b8 : ~0u; }

inline uint32_t rs_stride(const RsImage& i) {
    return (tiled(i.tiling) ? i.stride << 2 : i.stride) | (super(i.tiling) ? rs::kStrideTiling : 0u) |
           (multi(i.tiling) ? rs::kStrideMulti : 0u);
}

// One resolve, after the PE caches are written back (Mesa etnaviv_rs.c etna_try_rs_blit, etna_submit_rs_state).
// With two pixel pipes writing their own halves the second pipe takes the lower half of the window (UNVERIFIED).
inline bool rs_emit(Cmds& c, const Ident& id, const RsOp& o) {
    if (!o.width || !o.height || o.width % rs::kWidthAlign || o.height % rs::kHeightAlign) return false;
    if (o.width > 0xffffu || o.height > 0xffffu) return false;
    c.state(gl::kFlushCache, gl::kFlushColor | gl::kFlushDepth);
    c.stall(sync::kRa, sync::kPe);
    if (o.ts && !o.clear) {
        c.state(ts::kFlushCache, ts::kFlush);
        c.state(ts::kMemConfig, ts::kColorFastClear);
        c.state(ts::kColorStatusBase, o.ts->status);
        c.state(ts::kColorSurfaceBase, o.ts->surface);
        c.state(ts::kColorClearValue, static_cast<uint32_t>(o.ts->clear));
        c.state(ts::kColorClearValueExt, static_cast<uint32_t>(o.ts->clear >> 32));
    } else {
        c.state(ts::kMemConfig, 0);
    }
    const RsImage& s = o.clear ? o.dst : o.src;
    uint32_t cfg = rs::config(s.fmt, o.dst.fmt) | (tiled(s.tiling) ? rs::kSourceTiled : 0u) |
                   (tiled(o.dst.tiling) ? rs::kDestTiled : 0u) | (o.down_x ? rs::kDownsampleX : 0u) |
                   (o.down_y ? rs::kDownsampleY : 0u);
    const uint32_t pipes = id.pixel_pipes;
    // Both pipes take half of the window from 8 rows, from 16 when the rows are averaged (Mesa etnaviv_rs.c:148-154)
    const bool dual = pipes > 1 && !id.has(Feat::kSingleBuffer) && !(o.height & (o.down_y ? 15u : 7u));
    c.state(rs::kConfig, cfg);
    c.state(rs::kSourceStride, rs_stride(s));
    c.state(rs::kDestStride, rs_stride(o.dst));
    if (pipes > 1 || id.has(Feat::kRsNewBaseAddr)) {
        const uint32_t src1 = multi(s.tiling) ? s.gpu1 : s.gpu, dst1 = multi(o.dst.tiling) ? o.dst.gpu1 : o.dst.gpu;
        const uint32_t srcs[2] = {s.gpu, src1}, dsts[2] = {o.dst.gpu, dst1};
        c.states(rs::pipe_source(0), srcs, multi(s.tiling) ? 2 : 1);
        c.states(rs::pipe_dest(0), dsts, multi(o.dst.tiling) ? 2 : 1);
        const uint32_t offs[2] = {0, dual ? (o.height / 2) << 16 : 0};
        c.states(rs::pipe_offset(0), offs, 2);
    } else {
        c.state(rs::kSourceAddr, s.gpu);
        c.state(rs::kDestAddr, o.dst.gpu);
    }
    c.state(rs::kWindowSize, (dual ? o.height / 2 : o.height) << 16 | o.width);
    const uint32_t dither[2] = {0xffffffffu, 0xffffffffu};
    c.states(rs::dither(0), dither, 2);
    c.state(rs::kClearControl, o.clear ? rs::kClearEnabled1 | (o.clear_bits & 0xffffu) : rs::kClearDisabled);
    const uint32_t lo = static_cast<uint32_t>(o.fill), hi = static_cast<uint32_t>(o.fill >> 32);
    const uint32_t fill[4] = {lo, hi, lo, hi};
    c.states(rs::fill(0), fill, 4);
    c.state(rs::kExtraConfig, 0);
    c.state(rs::kKicker, rs::kKick);
    return !c.full();
}

// Fills the tile status of an image with a status word: the RS writes it as rows of 16 32-bit pixels
// (Mesa etnaviv_rs.c etna_rs_gen_ts_clear_cmd)
inline bool rs_ts_fill(Cmds& c, const Ident& id, uint32_t ts_gpu, uint64_t ts_size, uint32_t status) {
    RsOp o;
    o.dst = {ts_gpu, 0, Tiling::kTiled, 0x40, rs::kFmtA8r8g8b8};
    o.width = 16, o.height = align_up(static_cast<uint32_t>(ts_size / 0x40), 4);
    o.clear = true, o.fill = status | uint64_t{status} << 32;
    return ts_size % 0x100 == 0 && rs_emit(c, id, o);
}

// Marks every tile of an image cleared
inline bool rs_ts_clear(Cmds& c, const Ident& id, uint32_t ts_gpu, uint64_t ts_size) {
    return rs_ts_fill(c, id, ts_gpu, ts_size, id.ts_clear_value());
}

} // namespace fb::viv
