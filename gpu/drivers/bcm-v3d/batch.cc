// Broadcom V3D batches: the draws to one set of render targets, binned together and rendered at flush
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/bcm-v3d/batch.h"
#include "drivers/bcm-v3d/texture.h"

namespace fb::v3d {

namespace P = gpu::pipe;

void (*g_batch_submitted)(uint64_t seq) = nullptr;

// Linear rows, or a level/layer of a texture in the driver's layout (tiling.h); single sample
bool key_of(uint32_t ver, const P::Surface& s, TargetKey& k) {
    k = {};
    if (!s.valid()) return true;
    if (s.samples != 1 || (s.tiling && s.tiling != kColorTiling)) return false;
    if (s.pitch && !s.driver_zs && !s.tiling) {
        // V3D keeps the stencil of D24S8 in the low byte, krnl's kZ24UnormS8Uint in the high one: driver layout only
        if (s.layers != 1 || s.fmt == abi::PipeFmt::kZ24UnormS8Uint) return false;
        k = {gpu_addr(s.mem.vram), s.pitch, s.width, s.height, s.fmt, cl::kRaster};
        return true;
    }
    P::Texture t;
    t.fmt = s.fmt, t.target = s.target, t.width = s.tex_width, t.height = s.tex_height, t.depth = s.depth;
    t.levels = s.levels, t.use = s.use;
    if (s.driver_zs) t.target = abi::PipeTexTarget::k2D, t.width = s.width, t.height = s.height, t.depth = 1, t.levels = 1;
    Layout l;
    const bool ok = s.tiling ? color_layout_of(ver, s.fmt, s.width, s.height, l) : tex_layout(ver, t, l);
    if (s.layers != 1 || !ok || s.level >= l.levels) return false;
    const Level& lv = l.level[s.level];
    const uint32_t off = layer_offset(l, s.level, s.layer);
    if (off + lv.size > s.mem.size) return false;
    const bool uif = lv.tiling == Tiling::UifNoXor || lv.tiling == Tiling::UifXor;
    const uint32_t ub = uif ? lv.padded_h / ub_h(l.cpp) : lv.tiling == Tiling::Raster ? lv.stride : 0;
    k = {gpu_addr(s.mem.vram + off), ub, s.width, s.height, s.fmt, static_cast<uint8_t>(lv.tiling)};
    return true;
}

namespace {

cl::TileIo raster_io(uint32_t buffer, const TargetKey& k, uint32_t out_fmt, bool rb_swap, bool reverse = false) {
    cl::TileIo io;
    io.buffer = buffer, io.format = k.tiling, io.image_format = out_fmt, io.rb_swap = rb_swap, io.channel_reverse = reverse;
    io.height_in_ub_or_stride = k.pitch, io.addr = k.addr;
    return io;
}

bool begin(Device& d, Arena& a, Batch& b, const TargetKey* color, uint32_t rts, const TargetKey& zs) {
    const uint32_t ver = d.ver();
    b = {};
    uint32_t w = 0, h = 0;
    auto size = [&](const TargetKey& k) {
        if (!k.addr) return;
        w = w ? (k.w < w ? k.w : w) : k.w, h = h ? (k.h < h ? k.h : h) : k.h;
    };
    for (uint32_t i = 0; i < rts; ++i) size(color[i]);
    size(zs);
    if (!w || !h) return false;
    for (uint32_t i = 0; i < rts; ++i) {
        b.color_key[i] = color[i];
        Attachment& at = b.color[i];
        if (!color[i].addr) continue; // a hole: the render target exists, nothing is loaded or stored
        const RtFormat r = rt_format(color[i].fmt);
        at.io = raster_io(cl::kRt0 + i, color[i], r.out, r.rb_swap, r.reverse);
        at.rt = rt_cfg(ver, r);
        at.load = at.store = true;
    }
    b.zs_key = zs;
    Frame& f = b.frame;
    if (zs.addr) {
        const ZsFormat z = zs_format(zs.fmt);
        b.zs.io = raster_io(z.stencil ? cl::kZs : cl::kZ, zs, z.out, false);
        b.zs.load = b.zs.store = true;
        f.zs = &b.zs, f.depth_type = z.depth_type;
    }
    b.rts = rts;
    f.width = w, f.height = h, f.rts = rts, f.color = b.color;
    b.layout = frame_layout(ver, f);
    uint8_t* cpu = nullptr;
    uint32_t ta = 0, ts = 0;
    if (!a.alloc(d, b.layout.mem.tile_alloc, pte::kPage, cpu, ta) || !a.alloc(d, b.layout.mem.tile_state, pte::kPage, cpu, ts))
        return false;
    f.tile_alloc = ta, f.tile_alloc_bytes = b.layout.mem.tile_alloc, f.tile_state = ts;
    if (!b.bcl.begin(d, a, ver) || !bcl_begin(b.bcl.w(), ver, f, b.layout)) return false;
    b.open = true;
    return true;
}

} // namespace

bool batch_targets(uint32_t ver, const P::State& st, TargetKey* color, uint32_t& rts, TargetKey& zs) {
    rts = st.ncolor;
    if (rts > max_rts(ver)) return false;
    for (uint32_t i = 0; i < rts; ++i)
        if (!key_of(ver, st.color[i], color[i]) || (color[i].addr && !rt_format(color[i].fmt).ok())) return false;
    if (P::stencil_target(st).valid() && st.stencil.valid()) return false; // separate stencil: not yet
    return key_of(ver, st.zs, zs) && (!zs.addr || zs_format(zs.fmt).ok);
}

bool batch_use(Device& d, Queue& q, Arena& a, Batch& b, const P::State& st) {
    TargetKey color[kMaxRts], zs;
    uint32_t rts = 0;
    if (!batch_targets(d.ver(), st, color, rts, zs)) return false;
    if (b.open) {
        bool same = rts == b.rts && zs == b.zs_key;
        for (uint32_t i = 0; same && i < rts; ++i) same = color[i] == b.color_key[i];
        if (same) return true;
        if (!batch_flush(d, q, a, b)) return false;
    }
    return begin(d, a, b, color, rts, zs);
}

bool batch_clear(Device& d, Queue& q, Arena& a, Batch& b, const P::State& st, const P::Clear& c) {
    const bool masks = !(c.mask & abi::kPipeClearNoMasks);
    TargetKey color[kMaxRts], zs;
    uint32_t rts = 0;
    if (st.views > 1 || !batch_targets(d.ver(), st, color, rts, zs)) return false;
    uint32_t w = ~0u, h = ~0u;
    for (uint32_t i = 0; i < rts; ++i)
        if (color[i].addr) w = color[i].w < w ? color[i].w : w, h = color[i].h < h ? color[i].h : h;
    if (zs.addr) w = zs.w < w ? zs.w : w, h = zs.h < h ? zs.h : h;
    // The tile buffer clear covers whole buffers: a part of them, or of their channels, is drawn
    if (st.scissor_en && (st.scissor.x || st.scissor.y || st.scissor.w < w || st.scissor.h < h)) return false;
    const bool clear_color = c.mask & abi::kPipeClearColor;
    for (uint32_t i = 0; clear_color && i < rts; ++i)
        if (color[i].addr && ((masks && st.blend[i].color_mask != 0xf) || rt_format(color[i].fmt).keep)) return false;
    const bool depth = c.mask & abi::kPipeClearDepth, stencil = c.mask & abi::kPipeClearStencil;
    const bool clear_zs = zs.addr && (depth || stencil);
    if (clear_zs) {
        const bool has_stencil = zs_format(zs.fmt).stencil;
        if (!depth || (masks && !st.ds.depth_write)) return false;
        if (has_stencil && (!stencil || (masks && st.ds.front.writemask != 0xff))) return false;
    }
    if (!batch_use(d, q, a, b, st)) return false;
    // Clears come before the draws of a batch
    if (b.draws && (!batch_flush(d, q, a, b) || !batch_use(d, q, a, b, st))) return false;
    for (uint32_t i = 0; clear_color && i < b.rts; ++i) {
        if (!b.color_key[i].addr) continue;
        ::fb::v3d::clear_color(rt_format(b.color_key[i].fmt), c.color, c.color_bits, b.color[i].rt.clear);
        b.color[i].clear = true, b.color[i].load = false, b.cleared_color[i] = true;
    }
    if (clear_zs) {
        b.frame.clear_z = c.depth, b.frame.clear_stencil = c.stencil;
        b.zs.clear = true, b.zs.load = false, b.cleared_zs = true;
    }
    return true;
}

bool batch_copy(Device& d, Queue& q, Arena& a, Batch& b, const TargetKey& dst, const TargetKey& src, const P::Rect& r) {
    const uint32_t ver = d.ver();
    const RtFormat rd = rt_format(dst.fmt), rs = rt_format(src.fmt);
    if (!rd.ok() || !rs.ok() || rd.out != rs.out || rd.type != rs.type || rd.bpp != rs.bpp || !r.w || !r.h) return false;
    // The frame covers what both images hold, as the TLB load must not read past the source
    TargetKey k = dst;
    k.w = dst.w < src.w ? dst.w : src.w, k.h = dst.h < src.h ? dst.h : src.h;
    if (r.x >= k.w || r.y >= k.h || r.w > k.w - r.x || r.h > k.h - r.y) return false;
    // The render list names supertiles: each one rendered stores all its tiles
    const TileSize t = choose_tile_size(ver, 1, rd.bpp, bpp_bytes(rd.bpp), false, false);
    const cl::SupertileCfg st = supertiles((k.w + t.w - 1) / t.w, (k.h + t.h - 1) / t.h);
    auto aligned = [](uint32_t at, uint32_t n, uint32_t unit, uint32_t edge) {
        return !(at % unit) && (!(n % unit) || at + n == edge);
    };
    if (!aligned(r.x, r.w, t.w * st.st_w, dst.w) || !aligned(r.y, r.h, t.h * st.st_h, dst.h)) return false;
    if (!batch_flush(d, q, a, b) || !begin(d, a, b, &k, 1, TargetKey{})) return false;
    b.color[0].load_src = true, b.color[0].src = raster_io(cl::kRt0, src, rs.out, rs.rb_swap, rs.reverse);
    b.x0 = r.x, b.y0 = r.y, b.x1 = r.x + r.w, b.y1 = r.y + r.h;
    return batch_flush(d, q, a, b);
}

bool batch_early_z(Batch& b, const P::State& st, bool fs_z) {
    using abi::PipeCompare;
    if (b.first_ez == Batch::kEzDisabled) return false;
    if (!b.ez_decided) {
        b.ez_decided = true;
        // GFXH-1918: depth loaded into a frame of odd width or height gives wrong early Z values
        const bool load = st.ds.depth_test && b.zs.load;
        if (!b.zs_key.addr || (load && ((b.frame.width & 1) || (b.frame.height & 1))))
            return b.first_ez = b.ez = Batch::kEzDisabled, false;
    }
    Batch::Ez want = Batch::kEzUndecided;
    if (st.ds.depth_test) {
        switch (st.ds.depth_func) {
        case PipeCompare::kLess: case PipeCompare::kLessEqual: want = Batch::kEzLtLe; break;
        case PipeCompare::kGreater: case PipeCompare::kGreaterEqual: want = Batch::kEzGtGe; break;
        case PipeCompare::kNever: case PipeCompare::kEqual: break;
        default: want = Batch::kEzDisabled;
        }
        // Stencil updates on a failed depth test or a stencil test that can fail go against early Z
        auto stencil_ez = [](const P::Stencil& t) { return t.zfail == abi::PipeStencilOp::kKeep && t.func == PipeCompare::kAlways; };
        if (st.ds.stencil && !(stencil_ez(st.ds.front) && stencil_ez(st.ds.back))) want = Batch::kEzDisabled;
    }
    if (want == Batch::kEzDisabled) b.ez = Batch::kEzDisabled;
    else if (want != Batch::kEzUndecided && b.ez != Batch::kEzDisabled)
        b.ez = b.ez == Batch::kEzUndecided || b.ez == want ? want : Batch::kEzDisabled;
    if (fs_z) b.ez = Batch::kEzDisabled;
    if (b.first_ez == Batch::kEzUndecided && (b.ez != Batch::kEzDisabled || !b.draws)) b.first_ez = b.ez;
    return b.ez != Batch::kEzDisabled;
}

bool batch_flush(Device& d, Queue& q, Arena& a, Batch& b, uint64_t* seq) {
    if (seq) *seq = 0;
    if (!b.open) return true;
    b.open = false;
    const uint32_t ver = d.ver();
    Frame& f = b.frame;
    f.draws = b.draws ? b.draws : 1;
    f.draw_x0 = b.x0, f.draw_y0 = b.y0, f.draw_x1 = b.x1 < f.width ? b.x1 : f.width, f.draw_y1 = b.y1 < f.height ? b.y1 : f.height;
    f.early_z = b.ez_decided && b.first_ez != Batch::kEzDisabled, f.early_z_greater = b.first_ez == Batch::kEzGtGe;
    auto dropped = [] {
        if (g_batch_submitted) g_batch_submitted(0);
        return false;
    };
    if (!bcl_end(b.bcl.w(), ver) || !b.bcl.ok()) return dropped();
    // Room for the configuration, the dummy tiles and every supertile of every layer
    const uint32_t rcl_bytes = 1024u + f.layers * (256u + 3u * kMaxSupertiles);
    const uint32_t tile_bytes = f.layers * (128u + 2u * 13u * (kMaxRts + 1u));
    uint8_t *rcpu = nullptr, *tcpu = nullptr;
    uint32_t rgpu = 0, tgpu = 0;
    if (!a.alloc(d, rcl_bytes, 16, rcpu, rgpu) || !a.alloc(d, tile_bytes, 16, tcpu, tgpu)) return dropped();
    cl::Writer rw(rcpu, rgpu, rcl_bytes), tw(tcpu, tgpu, tile_bytes);
    if (!rcl(rw, tw, ver, f, b.layout)) return dropped();
    Job j;
    j.bin_start = b.bcl.start(), j.bin_end = b.bcl.end();
    j.tile_alloc = f.tile_alloc, j.tile_alloc_bytes = f.tile_alloc_bytes, j.tile_state = f.tile_state;
    j.render_start = rw.start(), j.render_end = rw.here();
    const uint64_t s = submit(d, q, j);
    if (g_batch_submitted) g_batch_submitted(s);
    if (!s) return false;
    a.retire(s);
    if (seq) *seq = s;
    return true;
}

} // namespace fb::v3d
