// Host test of the V3D control list encoder (cl.h) and decoder/validator (cl_decode.h)
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include "drivers/bcm-v3d/cl_decode.h"

namespace usr {
void* malloc(size_t n) { return ::malloc(n); }
void free(void* p) { ::free(p); }
void* realloc(void* p, size_t n) { return ::realloc(p, n); }
} // namespace usr

using namespace fb::v3d::cl;

namespace {

int failures = 0;
uint64_t checks = 0;
bool verbose = false;

struct Rng {
    uint64_t s = 0x9e3779b97f4a7c15ull;
    uint64_t next() {
        s ^= s << 13, s ^= s >> 7, s ^= s << 17;
        return s;
    }
    uint32_t bits(uint32_t n) { return n >= 32 ? static_cast<uint32_t>(next()) : static_cast<uint32_t>(next() & ((1ull << n) - 1)); }
    uint32_t range(uint32_t lo, uint32_t hi) { return lo + static_cast<uint32_t>(next() % (uint64_t{hi} - lo + 1)); }
    bool coin() { return next() & 1; }
    // Finite float with random bits
    float fl() {
        uint32_t b = bits(32);
        if (((b >> 23) & 0xff) == 0xff) b ^= 1u << 30;
        float f;
        memcpy(&f, &b, 4);
        return f;
    }
    // Float whose low 16 bits are zero, exact in the f187 fields
    float f187() {
        uint32_t b = bits(32) & 0xffff0000u;
        if (((b >> 23) & 0xff) == 0xff) b ^= 1u << 30;
        float f;
        memcpy(&f, &b, 4);
        return f;
    }
};

uint32_t fbits(float f) {
    uint32_t b;
    memcpy(&b, &f, 4);
    return b;
}

void fail(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void fail(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "FAIL: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    ++failures;
}

void eq(uint32_t ver, const char* pkt, const char* what, uint64_t got, uint64_t want) {
    ++checks;
    if (got != want)
        fail("v%u %s.%s: decoded 0x%llx, encoded 0x%llx", ver, pkt, what, static_cast<unsigned long long>(got),
             static_cast<unsigned long long>(want));
}
void eqf(uint32_t ver, const char* pkt, const char* what, float got, float want) {
    eq(ver, pkt, what, fbits(got), fbits(want));
}

// One packet built by an encoder: checks its length and that it is the only packet
struct One {
    uint8_t buf[64] = {};
    Writer w{buf, 0x1000, sizeof buf};
    const uint8_t* p = buf;
    bool done(uint32_t ver, const char* name, uint32_t packets = 1) {
        uint32_t n = 0;
        const WalkResult r = walk(ver, buf, w.used(), [&](const Packet&) { return ++n, true; });
        ++checks;
        if (!w.ok() || r.status != WalkStatus::kEnd || n != packets) {
            fail("v%u %s: %u packets of %u bytes, walk status %d", ver, name, n, w.used(), static_cast<int>(r.status));
            return false;
        }
        return true;
    }
};

uint64_t fv(uint32_t ver, const uint8_t* p, const char* name) {
    FieldValue v;
    if (!field(ver, p, name, v)) {
        fail("v%u %s: no field %s", ver, packet_name(ver, p), name);
        return ~0ull;
    }
    return v.u;
}
float ff(uint32_t ver, const uint8_t* p, const char* name) {
    FieldValue v;
    if (!field(ver, p, name, v)) fail("v%u %s: no field %s", ver, packet_name(ver, p), name);
    return v.f;
}

// Round trip of every packet function of cl.h through the decoders
void round_trip(uint32_t ver, Rng& rng, uint32_t iterations) {
    const uint32_t start_checks = static_cast<uint32_t>(checks);
    for (uint32_t it = 0; it < iterations; ++it) {
        {
            BinCfg c, d;
            c.width = rng.range(1, 65536), c.height = rng.range(1, 65536), c.rts = rng.range(1, 16);
            c.max_bpp = rng.bits(2), c.msaa = rng.coin(), c.double_buffer = rng.coin();
            c.log2_tile_w = rng.bits(3), c.log2_tile_h = rng.bits(3), c.initial_block = rng.bits(2), c.block = rng.bits(2);
            One o;
            tile_binning_mode_cfg(o.w, ver, c);
            if (o.done(ver, "bin cfg") && decode(ver, o.p, d)) {
                eq(ver, "bin", "width", d.width, c.width), eq(ver, "bin", "height", d.height, c.height);
                eq(ver, "bin", "initial_block", d.initial_block, c.initial_block), eq(ver, "bin", "block", d.block, c.block);
                if (ver >= 71) {
                    eq(ver, "bin", "log2_tile_w", d.log2_tile_w, c.log2_tile_w);
                    eq(ver, "bin", "log2_tile_h", d.log2_tile_h, c.log2_tile_h);
                } else {
                    eq(ver, "bin", "rts", d.rts, c.rts), eq(ver, "bin", "max_bpp", d.max_bpp, c.max_bpp);
                    eq(ver, "bin", "msaa", d.msaa, c.msaa), eq(ver, "bin", "double_buffer", d.double_buffer, c.double_buffer);
                }
            }
        }
        {
            const uint32_t layers = rng.range(1, 256);
            One o;
            number_of_layers(o.w, ver, layers);
            if (o.done(ver, "layers")) eq(ver, "layers", "layers", fv(ver, o.p, "layers"), layers);
        }
        {
            const uint32_t a = rng.bits(32);
            One o;
            occlusion_query_counter(o.w, ver, a);
            if (o.done(ver, "occlusion")) eq(ver, "occlusion", "addr", fv(ver, o.p, "addr"), a);
            for (Op op : {kBranchAutoChain, kBranch, kBranchSubList}) {
                One b;
                branch(b.w, ver, op, a);
                if (b.done(ver, "branch")) eq(ver, packet_name(ver, b.p), "addr", fv(ver, b.p, "addr"), a);
            }
        }
        {
            RenderCfg c, d;
            c.width = rng.bits(16), c.height = rng.bits(16), c.rts = rng.range(1, 16), c.max_bpp = rng.bits(2);
            c.msaa = rng.coin(), c.double_buffer = rng.coin(), c.depth_type = rng.bits(4);
            c.early_z_disable = rng.coin(), c.early_z_dir = rng.coin(), c.early_zs_clear = rng.coin();
            c.depth_disable = rng.coin(), c.log2_tile_w = rng.bits(3), c.log2_tile_h = rng.bits(3);
            One o;
            rendering_common(o.w, ver, c);
            if (o.done(ver, "common") && decode(ver, o.p, d)) {
                eq(ver, "common", "width", d.width, c.width), eq(ver, "common", "height", d.height, c.height);
                eq(ver, "common", "rts", d.rts, c.rts), eq(ver, "common", "msaa", d.msaa, c.msaa);
                eq(ver, "common", "double_buffer", d.double_buffer, c.double_buffer);
                eq(ver, "common", "depth_type", d.depth_type, c.depth_type);
                eq(ver, "common", "early_z_disable", d.early_z_disable, c.early_z_disable);
                eq(ver, "common", "early_z_dir", d.early_z_dir, c.early_z_dir);
                eq(ver, "common", "early_zs_clear", d.early_zs_clear, c.early_zs_clear);
                if (ver >= 71) {
                    eq(ver, "common", "depth_disable", d.depth_disable, c.depth_disable);
                    eq(ver, "common", "log2_tile_w", d.log2_tile_w, c.log2_tile_w);
                    eq(ver, "common", "log2_tile_h", d.log2_tile_h, c.log2_tile_h);
                } else {
                    eq(ver, "common", "max_bpp", d.max_bpp, c.max_bpp);
                }
            }
        }
        if (ver < 71) {
            RtCfg rt[4], d[4];
            for (auto& r : rt) r.bpp = rng.bits(2), r.type = rng.bits(4), r.clamp = rng.bits(2);
            const uint32_t n = rng.range(1, 4);
            One o;
            rendering_color42(o.w, rt, n);
            if (o.done(ver, "color42") && decode_color42(o.p, d)) {
                for (uint32_t i = 0; i < 4; ++i) {
                    eq(ver, "color42", "bpp", d[i].bpp, i < n ? rt[i].bpp : 0);
                    eq(ver, "color42", "type", d[i].type, i < n ? rt[i].type : 0);
                    eq(ver, "color42", "clamp", d[i].clamp, i < n ? rt[i].clamp : 0);
                }
            }
        }
        {
            RtCfg rt, d;
            const uint32_t i = ver >= 71 ? rng.bits(3) : rng.bits(4);
            rt.bpp = rng.bits(2) % 3, rt.type = rng.bits(5), rt.base = rng.bits(11), rt.stride = rng.range(1, 128);
            rt.uif_pad = rng.coin() ? rng.bits(13) : 0, rt.height_or_stride = rng.bits(16);
            for (auto& c : rt.clear) c = rng.bits(32);
            One o;
            rendering_rt(o.w, ver, i, rt);
            const uint32_t parts = 1 + (rt.bpp >= kBpp64) + (rt.bpp >= kBpp128 || (ver < 71 && rt.uif_pad));
            if (o.done(ver, "rt", parts)) {
                uint32_t want[4] = {};
                walk(ver, o.buf, o.w.used(), [&](const Packet& pk) {
                    uint32_t index = 99;
                    if (!decode_rt(ver, pk.p, index, d)) fail("v%u rt: decode_rt refused %s", ver, packet_name(ver, pk.p));
                    eq(ver, "rt", "index", index, i);
                    return true;
                });
                const uint32_t* c = rt.clear;
                if (ver >= 71) {
                    eq(ver, "rt", "base", d.base, rt.base), eq(ver, "rt", "stride", d.stride, rt.stride);
                    eq(ver, "rt", "bpp", d.bpp, rt.bpp), eq(ver, "rt", "type", d.type, rt.type);
                    want[0] = c[0];
                    if (rt.bpp >= kBpp64) want[1] = c[1], want[2] = c[2] & 0xff;
                    if (rt.bpp >= kBpp128) want[2] = c[2], want[3] = c[3];
                } else {
                    want[0] = c[0], want[1] = c[1] & 0xffffff;
                    if (rt.bpp >= kBpp64) want[1] = c[1], want[2] = c[2], want[3] = c[3] & 0xffff;
                    if (rt.bpp >= kBpp128 || rt.uif_pad) {
                        want[3] |= c[3] & 0xffff0000u;
                        eq(ver, "rt", "uif_pad", d.uif_pad, rt.uif_pad);
                        eq(ver, "rt", "height_or_stride", d.height_or_stride, rt.height_or_stride);
                    }
                }
                for (uint32_t k = 0; k < 4; ++k) eq(ver, "rt", "clear", d.clear[k], want[k]);
            }
        }
        {
            const float z = rng.fl();
            const uint32_t st = rng.bits(8);
            ZsClear d;
            One o;
            rendering_zs_clear(o.w, ver, z, st);
            if (o.done(ver, "zs") && decode(ver, o.p, d)) eqf(ver, "zs", "z", d.z, z), eq(ver, "zs", "stencil", d.stencil, st);
        }
        {
            const uint32_t size = rng.bits(2);
            const bool chained = rng.coin();
            InitialBlock d;
            One o;
            initial_block_size(o.w, ver, size, chained);
            if (o.done(ver, "initial block") && decode(ver, o.p, d))
                eq(ver, "initial", "size", d.size, size), eq(ver, "initial", "chained", d.chained, chained);
        }
        {
            const uint32_t a = rng.bits(32) & ~63u, set = rng.bits(4);
            TileListBase d;
            One o;
            tile_list_base(o.w, ver, a, set);
            if (o.done(ver, "tile list base") && decode(ver, o.p, d))
                eq(ver, "base", "addr", d.addr, a), eq(ver, "base", "set", d.set, set);
        }
        {
            SupertileCfg c, d;
            c.st_w = rng.range(1, 256), c.st_h = rng.range(1, 256), c.frame_st_w = rng.bits(8), c.frame_st_h = rng.bits(8);
            c.tiles_w = rng.bits(12), c.tiles_h = rng.bits(12), c.multicore = rng.coin(), c.raster_order = rng.coin();
            c.bin_lists = rng.range(1, 8);
            One o;
            supertile_cfg(o.w, ver, c);
            if (o.done(ver, "supertile cfg") && decode(ver, o.p, d)) {
                eq(ver, "stcfg", "st_w", d.st_w, c.st_w), eq(ver, "stcfg", "st_h", d.st_h, c.st_h);
                eq(ver, "stcfg", "frame_st_w", d.frame_st_w, c.frame_st_w);
                eq(ver, "stcfg", "frame_st_h", d.frame_st_h, c.frame_st_h);
                eq(ver, "stcfg", "tiles_w", d.tiles_w, c.tiles_w), eq(ver, "stcfg", "tiles_h", d.tiles_h, c.tiles_h);
                eq(ver, "stcfg", "multicore", d.multicore, c.multicore);
                eq(ver, "stcfg", "raster_order", d.raster_order, c.raster_order);
                eq(ver, "stcfg", "bin_lists", d.bin_lists, c.bin_lists);
            }
        }
        {
            const uint32_t x = rng.bits(12), y = rng.bits(12), sx = rng.bits(8), sy = rng.bits(8);
            Coords d, e;
            One o, s;
            tile_coordinates(o.w, ver, x, y);
            supertile_coords(s.w, ver, sx, sy);
            if (o.done(ver, "tile coords") && decode(ver, o.p, d)) eq(ver, "coords", "x", d.x, x), eq(ver, "coords", "y", d.y, y);
            if (s.done(ver, "supertile coords") && decode(ver, s.p, e))
                eq(ver, "stcoords", "x", e.x, sx), eq(ver, "stcoords", "y", e.y, sy);
        }
        {
            const uint32_t a = rng.bits(32), b = rng.bits(32), set = rng.bits(8);
            GenericTileList d;
            One o, i;
            generic_tile_list(o.w, ver, a, b);
            branch_implicit_tile(i.w, ver, set);
            if (o.done(ver, "generic") && decode(ver, o.p, d)) eq(ver, "generic", "start", d.start, a), eq(ver, "generic", "end", d.end, b);
            if (i.done(ver, "implicit")) eq(ver, "implicit", "set", fv(ver, i.p, "set"), set);
        }
        {
            const uint32_t type = rng.bits(6), id = rng.bits(32);
            const bool sf = rng.coin();
            PrimListFormat d;
            One o, s;
            prim_list_format(o.w, ver, type, sf);
            set_instance_id(s.w, ver, id);
            if (o.done(ver, "plf") && decode(ver, o.p, d)) eq(ver, "plf", "type", d.type, type), eq(ver, "plf", "strip_fan", d.strip_fan, sf);
            if (s.done(ver, "instance id")) eq(ver, "instance", "id", fv(ver, s.p, "id"), id);
        }
        {
            const bool rts = rng.coin(), zs = rng.coin();
            ClearTiles d;
            One o;
            clear_tile_buffers(o.w, ver, rts, zs);
            if (o.done(ver, "clear") && decode(ver, o.p, d)) {
                eq(ver, "clear", "rts", d.rts, ver >= 71 ? true : rts);
                eq(ver, "clear", "zs", d.zs, ver >= 71 ? false : zs);
            }
        }
        for (bool store : {false, true}) {
            TileIo t, d;
            t.buffer = rng.bits(4), t.format = rng.bits(3), t.flip_y = rng.coin(), t.dither = store ? rng.bits(2) : 0;
            t.decimate = rng.bits(2), t.image_format = rng.bits(6), t.clear = rng.coin(), t.channel_reverse = rng.coin();
            t.rb_swap = rng.coin(), t.height_in_ub_or_stride = rng.bits(20), t.height = rng.bits(16), t.addr = rng.bits(32);
            d.dither = 0;
            bool st = !store;
            One o;
            tile_buffer_io(o.w, ver, store, t);
            if (o.done(ver, "tile io") && decode(ver, o.p, d, &st)) {
                const char* n = store ? "store" : "load";
                eq(ver, n, "store", st, store), eq(ver, n, "buffer", d.buffer, t.buffer), eq(ver, n, "format", d.format, t.format);
                eq(ver, n, "flip_y", d.flip_y, t.flip_y), eq(ver, n, "dither", d.dither, t.dither);
                eq(ver, n, "decimate", d.decimate, t.decimate), eq(ver, n, "image_format", d.image_format, t.image_format);
                eq(ver, n, "clear", d.clear, t.clear), eq(ver, n, "channel_reverse", d.channel_reverse, t.channel_reverse);
                eq(ver, n, "rb_swap", d.rb_swap, t.rb_swap);
                eq(ver, n, "ub_or_stride", d.height_in_ub_or_stride, t.height_in_ub_or_stride);
                eq(ver, n, "height", d.height, t.height), eq(ver, n, "addr", d.addr, t.addr);
            }
        }
        {
            CfgBits c, d;
            c.front = rng.coin(), c.back = rng.coin(), c.clockwise = rng.coin(), c.depth_offset = rng.coin();
            c.line_raster = rng.bits(ver >= 71 ? 1 : 2), c.oversample = rng.bits(2), c.wireframe = rng.coin();
            c.depth_func = rng.bits(3), c.z_updates = rng.coin(), c.early_z = rng.coin(), c.early_z_updates = rng.coin();
            c.stencil = rng.coin(), c.blend = rng.coin(), c.point_fill = rng.coin(), c.d3d_provoking = rng.coin();
            c.depth_bounds = rng.coin(), c.z_clamp = rng.coin(), c.z_clip = rng.bits(2);
            One o;
            cfg_bits(o.w, ver, c);
            if (o.done(ver, "cfg bits") && decode(ver, o.p, d)) {
                eq(ver, "cfg", "front", d.front, c.front), eq(ver, "cfg", "back", d.back, c.back);
                eq(ver, "cfg", "clockwise", d.clockwise, c.clockwise), eq(ver, "cfg", "depth_offset", d.depth_offset, c.depth_offset);
                eq(ver, "cfg", "line_raster", d.line_raster, c.line_raster), eq(ver, "cfg", "oversample", d.oversample, c.oversample);
                eq(ver, "cfg", "wireframe", d.wireframe, c.wireframe), eq(ver, "cfg", "depth_func", d.depth_func, c.depth_func);
                eq(ver, "cfg", "z_updates", d.z_updates, c.z_updates), eq(ver, "cfg", "stencil", d.stencil, c.stencil);
                eq(ver, "cfg", "blend", d.blend, c.blend), eq(ver, "cfg", "point_fill", d.point_fill, c.point_fill);
                eq(ver, "cfg", "d3d_provoking", d.d3d_provoking, c.d3d_provoking);
                if (ver >= 71) {
                    eq(ver, "cfg", "depth_bounds", d.depth_bounds, c.depth_bounds), eq(ver, "cfg", "z_clamp", d.z_clamp, c.z_clamp);
                    eq(ver, "cfg", "z_clip", d.z_clip, c.z_clip);
                } else {
                    eq(ver, "cfg", "early_z", d.early_z, c.early_z), eq(ver, "cfg", "early_z_updates", d.early_z_updates, c.early_z_updates);
                }
            }
        }
        {
            // Multiples of 1/256 pixel are exact in the fine fields
            const float x = static_cast<float>(static_cast<int32_t>(rng.bits(21)) - (1 << 20)) / 256.0f;
            const float y = static_cast<float>(static_cast<int32_t>(rng.bits(21)) - (1 << 20)) / 256.0f;
            ViewportOffset d;
            One o;
            viewport_offset(o.w, ver, x, y);
            if (o.done(ver, "viewport") && decode(ver, o.p, d)) eqf(ver, "viewport", "x", d.x, x), eqf(ver, "viewport", "y", d.y, y);
        }
        {
            const float hw = static_cast<float>(rng.bits(19)) / 64.0f, hh = static_cast<float>(rng.bits(19)) / 64.0f;
            ClipperXy d;
            One o;
            clipper_xy(o.w, ver, hw, hh);
            if (o.done(ver, "clipper xy") && decode(ver, o.p, d)) eqf(ver, "clipxy", "half_w", d.half_w, hw), eqf(ver, "clipxy", "half_h", d.half_h, hh);
        }
        {
            const float sc = rng.fl(), of = rng.fl(), mn = rng.fl(), mx = rng.fl();
            const bool ng = rng.coin();
            ClipperZ d;
            ZMinMax e;
            One o, m;
            clipper_z(o.w, ver, sc, of, ng);
            clipper_z_minmax(m.w, ver, mn, mx);
            if (o.done(ver, "clipper z") && decode(ver, o.p, d)) {
                eqf(ver, "clipz", "scale", d.scale, sc), eqf(ver, "clipz", "offset", d.offset, of);
                eq(ver, "clipz", "no_guardband", d.no_guardband, ver >= 71 && ng);
            }
            if (m.done(ver, "z min max") && decode(ver, m.p, e)) eqf(ver, "zminmax", "min", e.min, mn), eqf(ver, "zminmax", "max", e.max, mx);
        }
        {
            const uint32_t x = rng.bits(16), y = rng.bits(16), w = rng.bits(16), h = rng.bits(16);
            ClipWindow d;
            One o;
            clip_window(o.w, ver, x, y, w, h);
            if (o.done(ver, "clip window") && decode(ver, o.p, d)) {
                eq(ver, "clip", "x", d.x, x), eq(ver, "clip", "y", d.y, y), eq(ver, "clip", "w", d.w, w), eq(ver, "clip", "h", d.h, h);
            }
        }
        {
            const float ps = rng.fl(), lw = rng.fl();
            One o, l;
            point_size(o.w, ver, ps);
            line_width(l.w, ver, lw);
            if (o.done(ver, "point size")) eqf(ver, "point", "size", ff(ver, o.p, "size"), ps);
            if (l.done(ver, "line width")) eqf(ver, "line", "width", ff(ver, l.p, "width"), lw);
        }
        {
            const float fa = rng.f187(), un = rng.f187(), li = rng.fl();
            DepthOffset d;
            One o;
            depth_offset(o.w, ver, fa, un, li);
            if (o.done(ver, "depth offset") && decode(ver, o.p, d)) {
                eqf(ver, "depth_offset", "factor", d.factor, fa), eqf(ver, "depth_offset", "units", d.units, un);
                eqf(ver, "depth_offset", "limit", d.limit, li);
            }
        }
        {
            const uint32_t mask = rng.bits(8), wm = rng.bits(32);
            One o, c;
            blend_enables(o.w, ver, mask);
            color_write_masks(c.w, ver, wm);
            if (o.done(ver, "blend enables")) eq(ver, "blend_enables", "mask", fv(ver, o.p, "mask"), mask);
            if (c.done(ver, "write masks")) eq(ver, "write_masks", "mask", fv(ver, c.p, "mask"), wm);
        }
        {
            Blend bl, d;
            bl.alpha_mode = rng.bits(4), bl.alpha_src = rng.bits(4), bl.alpha_dst = rng.bits(4);
            bl.color_mode = rng.bits(4), bl.color_src = rng.bits(4), bl.color_dst = rng.bits(4);
            bl.rt_mask = rng.bits(ver >= 71 ? 8 : 4);
            One o;
            blend_cfg(o.w, ver, bl);
            if (o.done(ver, "blend cfg") && decode(ver, o.p, d)) {
                eq(ver, "blend", "alpha_mode", d.alpha_mode, bl.alpha_mode), eq(ver, "blend", "alpha_src", d.alpha_src, bl.alpha_src);
                eq(ver, "blend", "alpha_dst", d.alpha_dst, bl.alpha_dst), eq(ver, "blend", "color_mode", d.color_mode, bl.color_mode);
                eq(ver, "blend", "color_src", d.color_src, bl.color_src), eq(ver, "blend", "color_dst", d.color_dst, bl.color_dst);
                eq(ver, "blend", "rt_mask", d.rt_mask, bl.rt_mask);
            }
        }
        {
            const uint16_t c[4] = {static_cast<uint16_t>(rng.bits(16)), static_cast<uint16_t>(rng.bits(16)),
                                   static_cast<uint16_t>(rng.bits(16)), static_cast<uint16_t>(rng.bits(16))};
            One o;
            blend_constant(o.w, ver, c);
            if (o.done(ver, "blend constant")) {
                eq(ver, "blend_constant", "r", fv(ver, o.p, "r"), c[0]), eq(ver, "blend_constant", "g", fv(ver, o.p, "g"), c[1]);
                eq(ver, "blend_constant", "b", fv(ver, o.p, "b"), c[2]), eq(ver, "blend_constant", "a", fv(ver, o.p, "a"), c[3]);
            }
        }
        {
            Stencil s, d;
            s.ref = rng.bits(8), s.test_mask = rng.bits(8), s.func = rng.bits(3), s.sfail = rng.bits(3);
            s.zfail = rng.bits(3), s.pass = rng.bits(3), s.write_mask = rng.bits(8), s.front = rng.coin(), s.back = rng.coin();
            One o;
            stencil_cfg(o.w, ver, s);
            if (o.done(ver, "stencil") && decode(ver, o.p, d)) {
                eq(ver, "stencil", "ref", d.ref, s.ref), eq(ver, "stencil", "test_mask", d.test_mask, s.test_mask);
                eq(ver, "stencil", "func", d.func, s.func), eq(ver, "stencil", "sfail", d.sfail, s.sfail);
                eq(ver, "stencil", "zfail", d.zfail, s.zfail), eq(ver, "stencil", "pass", d.pass, s.pass);
                eq(ver, "stencil", "write_mask", d.write_mask, s.write_mask);
                eq(ver, "stencil", "front", d.front, s.front), eq(ver, "stencil", "back", d.back, s.back);
            }
        }
        for (Op op : {kCentroidFlags, kFlatShadeFlags, kNoperspectiveFlags}) {
            const uint32_t off = rng.bits(4), lo = rng.bits(2), hi = rng.bits(2), fl = rng.bits(24);
            VaryingFlags d;
            One o;
            varying_flags(o.w, ver, op, off, lo, hi, fl);
            if (o.done(ver, "varying flags") && decode(ver, o.p, d)) {
                eq(ver, "varying", "offset", d.offset, off), eq(ver, "varying", "lower", d.lower, lo);
                eq(ver, "varying", "higher", d.higher, hi), eq(ver, "varying", "flags", d.flags, fl);
            }
        }
        {
            const uint32_t mask = rng.bits(4), bin = rng.bits(4), ren = rng.bits(4);
            const float cov = rng.f187();
            SampleState d;
            VcmCacheSize e;
            One o, v;
            sample_state(o.w, ver, mask, cov);
            vcm_cache_size(v.w, ver, bin, ren);
            if (o.done(ver, "sample state") && decode(ver, o.p, d))
                eq(ver, "sample", "mask", d.mask, mask), eqf(ver, "sample", "coverage", d.coverage, cov);
            if (v.done(ver, "vcm") && decode(ver, v.p, e)) eq(ver, "vcm", "bin", e.bin, bin), eq(ver, "vcm", "render", e.render, ren);
        }
        {
            const uint32_t a = rng.bits(32) & ~31u, n = rng.bits(5);
            ShaderState d;
            One o;
            gl_shader_state(o.w, ver, a, n);
            if (o.done(ver, "shader state") && decode(ver, o.p, d)) eq(ver, "shader", "addr", d.addr, a), eq(ver, "shader", "attrs", d.attrs, n);
        }
        {
            const uint32_t mode = rng.bits(8), count = rng.bits(32), first = rng.bits(32), inst = rng.bits(32);
            Draw d, e;
            One o, i;
            vertex_array_prims(o.w, ver, mode, count, first);
            vertex_array_instanced(i.w, ver, mode, count, inst, first);
            if (o.done(ver, "vertex array") && decode(ver, o.p, d)) {
                eq(ver, "array", "mode", d.mode, mode), eq(ver, "array", "count", d.count, count), eq(ver, "array", "first", d.first, first);
            }
            if (i.done(ver, "vertex array inst") && decode(ver, i.p, e)) {
                eq(ver, "array_inst", "mode", e.mode, mode), eq(ver, "array_inst", "count", e.count, count);
                eq(ver, "array_inst", "instances", e.instances, inst), eq(ver, "array_inst", "first", e.first, first);
            }
        }
        {
            const uint32_t mode = rng.bits(6), type = rng.bits(2), count = rng.bits(31), off = rng.bits(32), inst = rng.bits(32);
            const bool rs = rng.coin();
            Draw d, e;
            One o, i;
            indexed_prims(o.w, ver, mode, type, count, rs, off);
            indexed_instanced(i.w, ver, mode, type, count, rs, inst, off);
            if (o.done(ver, "indexed") && decode(ver, o.p, d)) {
                eq(ver, "indexed", "mode", d.mode, mode), eq(ver, "indexed", "type", d.index_type, type);
                eq(ver, "indexed", "count", d.count, count), eq(ver, "indexed", "restart", d.restart, rs);
                eq(ver, "indexed", "offset", d.first, off);
            }
            if (i.done(ver, "indexed inst") && decode(ver, i.p, e)) {
                eq(ver, "indexed_inst", "mode", e.mode, mode), eq(ver, "indexed_inst", "type", e.index_type, type);
                eq(ver, "indexed_inst", "count", e.count, count), eq(ver, "indexed_inst", "restart", e.restart, rs);
                eq(ver, "indexed_inst", "instances", e.instances, inst), eq(ver, "indexed_inst", "offset", e.first, off);
            }
        }
        {
            const uint32_t a = rng.bits(32), sz = rng.bits(32), bv = rng.bits(32), bi = rng.bits(32);
            IndexBuffer d;
            BaseVertex e;
            One o, b;
            index_buffer_setup(o.w, ver, a, sz);
            base_vertex_base_instance(b.w, ver, bv, bi);
            if (o.done(ver, "index buffer") && decode(ver, o.p, d)) eq(ver, "ib", "addr", d.addr, a), eq(ver, "ib", "size", d.size, sz);
            if (b.done(ver, "base vertex") && decode(ver, b.p, e))
                eq(ver, "base_vertex", "base_vertex", e.base_vertex, bv), eq(ver, "base_vertex", "base_instance", e.base_instance, bi);
        }
    }
    // Packets without fields
    for (Op op : {kHalt, kNop, kFlush, kFlushAllState, kStartTileBinning, kIncrementSemaphore, kWaitSemaphore,
                  kWaitPrevFrame, kEndOfRendering, kReturn, kFlushVcdCache, kEndOfLoads, kEndOfTileMarker,
                  kTfFlushAndCount, kFlushTfData, kZeroAllCentroidFlags, kZeroAllFlatShadeFlags,
                  kZeroAllNoperspectiveFlags, kTileCoordinatesImplicit}) {
        One o;
        simple(o.w, ver, op);
        const PacketDesc* d = describe(ver, o.p);
        ++checks;
        if (!o.done(ver, "simple") || !d || d->nfields) fail("v%u simple op %u", ver, op);
    }
    printf("round trip v%u: %u field checks\n", ver, static_cast<uint32_t>(checks) - start_checks);
}

// Mesa's v3d_packet.xml, parsed for the packet lengths and field layouts
struct XmlField {
    std::string name, type;
    uint32_t start = 0, size = 0;
    bool minus_one = false;
    int def = -1;
};
struct XmlPacket {
    uint32_t code = 0, min_ver = 0, max_ver = 255;
    char cl = 0;
    std::string name;
    std::vector<XmlField> fields;
    bool valid(uint32_t ver) const { return ver >= min_ver && ver <= max_ver; }
};

std::map<std::string, std::string> attrs(const std::string& tag) {
    std::map<std::string, std::string> a;
    size_t i = tag.find(' ');
    while (i != std::string::npos && i < tag.size()) {
        const size_t eqp = tag.find('=', i);
        if (eqp == std::string::npos) break;
        size_t k = i;
        while (k < eqp && tag[k] == ' ') ++k;
        const std::string key = tag.substr(k, eqp - k);
        const size_t q1 = tag.find('"', eqp), q2 = tag.find('"', q1 + 1);
        if (q1 == std::string::npos || q2 == std::string::npos) break;
        a[key] = tag.substr(q1 + 1, q2 - q1 - 1);
        i = q2 + 1;
    }
    return a;
}

bool parse_xml(const std::string& path, std::vector<XmlPacket>& out) {
    std::ifstream f(path);
    if (!f) return false;
    std::stringstream ss;
    ss << f.rdbuf();
    const std::string s = ss.str();
    bool in_packet = false, in_struct = false;
    for (size_t i = s.find('<'); i != std::string::npos; i = s.find('<', i + 1)) {
        if (s.compare(i, 4, "<!--") == 0) {
            i = s.find("-->", i);
            if (i == std::string::npos) break;
            continue;
        }
        const size_t e = s.find('>', i);
        if (e == std::string::npos) break;
        std::string tag = s.substr(i + 1, e - i - 1);
        for (char& c : tag)
            if (c == '\n' || c == '\t' || c == '\r') c = ' ';
        const bool closed = !tag.empty() && tag.back() == '/';
        if (closed) tag.pop_back();
        if (tag.rfind("packet ", 0) == 0) {
            auto a = attrs(tag);
            XmlPacket p;
            p.code = std::stoul(a["code"]), p.name = a["name"];
            if (a.count("min_ver")) p.min_ver = std::stoul(a["min_ver"]);
            if (a.count("max_ver")) p.max_ver = std::stoul(a["max_ver"]);
            if (a.count("cl")) p.cl = a["cl"][0];
            out.push_back(p);
            in_packet = !closed;
        } else if (tag == "/packet") {
            in_packet = false;
        } else if (tag.rfind("struct ", 0) == 0) {
            in_struct = !closed;
        } else if (tag == "/struct") {
            in_struct = false;
        } else if (tag.rfind("field ", 0) == 0 && in_packet && !in_struct) {
            auto a = attrs(tag);
            XmlField fl;
            fl.name = a["name"], fl.type = a["type"], fl.size = std::stoul(a["size"]);
            std::string st = a["start"];
            fl.start = st.back() == 'b' ? std::stoul(st.substr(0, st.size() - 1)) * 8 : std::stoul(st);
            fl.minus_one = a["minus_one"] == "true";
            if (a.count("default")) fl.def = std::stoi(a["default"]);
            out.back().fields.push_back(fl);
        }
    }
    return true;
}

Kind xml_kind(const XmlField& f) {
    if (f.minus_one) return Kind::kMinus1;
    if (f.type == "address") return Kind::kAddr;
    if (f.type == "float") return Kind::kFloat;
    if (f.type == "f187") return Kind::kF187;
    if (f.type == "int") return Kind::kInt;
    if (f.type == "bool") return Kind::kBool;
    if (f.type == "u14.8") return Kind::kFix8;
    return Kind::kUint;
}

bool is_pad(const std::string& n) {
    std::string l;
    for (char c : n) l += static_cast<char>(tolower(c));
    return l == "pad" || l == "unused" || l == "reserved";
}

std::string mesa_dir() {
    if (const char* d = getenv("MESA_DIR")) return d;
    const char* h = getenv("HOME");
    return std::string(h ? h : "") + "/src/mesa";
}

// length() and the descriptor table against the XML
void xml_check() {
    std::vector<XmlPacket> xml;
    const std::string path = mesa_dir() + "/src/broadcom/cle/v3d_packet.xml";
    if (!parse_xml(path, xml)) {
        printf("xml check: SKIP, %s not found\n", path.c_str());
        return;
    }
    uint32_t lengths = 0, variants = 0, fields = 0;
    for (uint32_t ver : {42u, 71u}) {
        for (uint32_t op = 0; op < 256; ++op) {
            uint32_t want = 0;
            for (const XmlPacket& p : xml) {
                if (p.code != op || !p.valid(ver)) continue;
                uint32_t end = 0;
                for (const XmlField& f : p.fields) end = std::max(end, f.start + f.size);
                const uint32_t len = 1 + (end + 7) / 8;
                if (want && want != len) fail("xml v%u op %u: variants of %u and %u bytes", ver, op, want, len);
                want = len;
            }
            ++lengths, ++checks;
            if (length(ver, static_cast<uint8_t>(op)) != want)
                fail("length(v%u, %u) = %u, v3d_packet.xml gives %u", ver, op, length(ver, static_cast<uint8_t>(op)), want);
        }
        size_t nd = 0;
        const PacketDesc* descs = packet_descs(&nd);
        std::set<const PacketDesc*> matched;
        for (const XmlPacket& p : xml) {
            if (!p.valid(ver)) continue;
            uint8_t pkt[16] = {static_cast<uint8_t>(p.code)};
            for (const XmlField& f : p.fields)
                if (f.name == "sub-id" && f.def >= 0) pkt[1] = static_cast<uint8_t>(f.def);
            const PacketDesc* d = describe(ver, pkt);
            ++variants, ++checks;
            if (!d) {
                fail("xml v%u %s (%u): no descriptor", ver, p.name.c_str(), p.code);
                continue;
            }
            matched.insert(d);
            if (d->cl != p.cl) fail("xml v%u %s: cl '%c', descriptor '%c'", ver, p.name.c_str(), p.cl ? p.cl : '-', d->cl ? d->cl : '-');
            std::set<std::tuple<uint32_t, uint32_t, int>> want, have;
            for (const XmlField& f : p.fields)
                if (!is_pad(f.name)) want.insert({f.start, f.size, static_cast<int>(xml_kind(f))});
            for (uint32_t i = 0; i < d->nfields; ++i)
                have.insert({d->fields[i].start, d->fields[i].width, static_cast<int>(d->fields[i].kind)});
            fields += static_cast<uint32_t>(want.size());
            if (want != have) {
                fail("xml v%u %s: field layout differs", ver, p.name.c_str());
                for (auto& [st, sz, k] : want)
                    if (!have.count({st, sz, k})) fprintf(stderr, "  xml only: start %u size %u kind %d\n", st, sz, k);
                for (auto& [st, sz, k] : have)
                    if (!want.count({st, sz, k})) fprintf(stderr, "  table only: start %u size %u kind %d\n", st, sz, k);
            }
        }
        for (size_t i = 0; i < nd; ++i)
            if (ver >= descs[i].min_ver && ver <= descs[i].max_ver && !matched.count(&descs[i]))
                fail("v%u descriptor %s (%u) not in the xml", ver, descs[i].name, descs[i].op);
    }
    printf("xml check: %u opcode lengths, %u packet variants, %u fields compared\n", lengths, variants, fields);
}

#ifdef CL_MESA_CHECK
} // namespace

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#define restrict __restrict
struct MesaAddr {
    uint32_t a;
};
#define __gen_user_data void
#define __gen_address_type MesaAddr
#define __gen_address_offset(r) ((r)->a)
#define __gen_emit_reloc(d, r) ((void)(d), (void)(r))
#include "cle/v3d_packet_helpers.h"
[[maybe_unused]] static inline MesaAddr __gen_unpack_address(const uint8_t* cl, uint32_t s, uint32_t e) {
    return {static_cast<uint32_t>(__gen_unpack_uint(cl, s, e))};
}
namespace m42 {
#include "v3d_packet_v42_pack.h"
}
namespace m71 {
#include "v3d_packet_v71_pack.h"
}

namespace {

struct MesaStats {
    std::set<std::string> kinds;
    uint32_t packets = 0, bytes = 0, mismatches = 0;
};
MesaStats ms;

// Encodes with cl.h and packs with Mesa's generated function, then compares the bytes
template <class Enc, class Mesa> void cmp(uint32_t ver, const char* name, Enc&& enc, Mesa&& mesa) {
    uint8_t a[64] = {}, b[64] = {};
    Writer w(a, 0, sizeof a);
    enc(w, ver);
    const uint32_t n = mesa(b);
    ms.kinds.insert(std::string(name) + "/" + std::to_string(ver));
    ++ms.packets, ++checks;
    if (!w.ok() || w.used() != n || memcmp(a, b, n)) {
        ++ms.mismatches;
        fail("mesa v%u %s: cl.h %u bytes, Mesa %u bytes", ver, name, w.used(), n);
        fprintf(stderr, "  cl.h:");
        for (uint32_t i = 0; i < w.used(); ++i) fprintf(stderr, " %02x", a[i]);
        fprintf(stderr, "\n  mesa:");
        for (uint32_t i = 0; i < n; ++i) fprintf(stderr, " %02x", b[i]);
        fprintf(stderr, "\n");
        return;
    }
    ms.bytes += n;
}

#define MESA_PACK(V, NAME, out, ...)                                                                                   \
    [&] {                                                                                                              \
        m##V::V3D##V##_##NAME v = {V3D##V##_##NAME##_header};                                                         \
        (__VA_ARGS__)(v);                                                                                              \
        m##V::V3D##V##_##NAME##_pack(nullptr, out, &v);                                                               \
        return static_cast<uint32_t>(V3D##V##_##NAME##_length);                                                        \
    }()
#define CMP1(V, NAME, enc, ...) cmp(V, #NAME, enc, [&](uint8_t* o) { return MESA_PACK(V, NAME, o, __VA_ARGS__); })
#define CMP2(NAME, enc, ...) (CMP1(42, NAME, enc, __VA_ARGS__), CMP1(71, NAME, enc, __VA_ARGS__))

MesaAddr ma(uint32_t a) { return {a}; }

void mesa_check(Rng& rng, uint32_t iterations) {
    for (uint32_t it = 0; it < iterations; ++it) {
        {
            BinCfg c;
            c.width = rng.range(1, 65536), c.height = rng.range(1, 65536), c.rts = rng.range(1, 16), c.max_bpp = rng.bits(2);
            c.msaa = rng.coin(), c.double_buffer = rng.coin(), c.log2_tile_h = rng.bits(2) % 3;
            c.log2_tile_w = c.log2_tile_h + rng.bits(1);
            c.initial_block = rng.bits(2) % 3, c.block = rng.bits(2) % 3;
            auto enc = [&](Writer& w, uint32_t ver) { tile_binning_mode_cfg(w, ver, c); };
            CMP1(42, TILE_BINNING_MODE_CFG, enc, [&](auto& v) {
                v.width_in_pixels = c.width, v.height_in_pixels = c.height, v.number_of_render_targets = c.rts;
                v.maximum_bpp_of_all_render_targets = static_cast<decltype(v.maximum_bpp_of_all_render_targets)>(c.max_bpp);
                v.multisample_mode_4x = c.msaa, v.double_buffer_in_non_ms_mode = c.double_buffer;
                v.tile_allocation_initial_block_size = c.initial_block, v.tile_allocation_block_size = c.block;
            });
            CMP1(71, TILE_BINNING_MODE_CFG, enc, [&](auto& v) {
                v.width_in_pixels = c.width, v.height_in_pixels = c.height;
                v.log2_tile_width = c.log2_tile_w, v.log2_tile_height = c.log2_tile_h;
                v.tile_allocation_initial_block_size = c.initial_block, v.tile_allocation_block_size = c.block;
            });
        }
        {
            const uint32_t layers = rng.range(1, 256), a = rng.bits(32);
            CMP2(NUMBER_OF_LAYERS, [&](Writer& w, uint32_t ver) { number_of_layers(w, ver, layers); },
                 [&](auto& v) { v.number_of_layers = layers; });
            CMP2(OCCLUSION_QUERY_COUNTER, [&](Writer& w, uint32_t ver) { occlusion_query_counter(w, ver, a); },
                 [&](auto& v) { v.address = ma(a); });
            CMP2(BRANCH_TO_AUTO_CHAINED_SUB_LIST, [&](Writer& w, uint32_t ver) { branch(w, ver, kBranchAutoChain, a); },
                 [&](auto& v) { v.address = ma(a); });
            CMP2(BRANCH, [&](Writer& w, uint32_t ver) { branch(w, ver, kBranch, a); }, [&](auto& v) { v.address = ma(a); });
            CMP2(BRANCH_TO_SUB_LIST, [&](Writer& w, uint32_t ver) { branch(w, ver, kBranchSubList, a); },
                 [&](auto& v) { v.address = ma(a); });
        }
        {
            RenderCfg c;
            c.width = rng.bits(16), c.height = rng.bits(16), c.rts = rng.range(1, 16), c.max_bpp = rng.bits(2) % 3;
            c.msaa = rng.coin(), c.double_buffer = rng.coin(), c.depth_type = rng.bits(2) % 3;
            c.early_z_disable = rng.coin(), c.early_z_dir = rng.coin(), c.early_zs_clear = rng.coin();
            c.depth_disable = rng.coin(), c.log2_tile_h = rng.bits(2) % 3;
            c.log2_tile_w = c.log2_tile_h + rng.bits(1);
            auto enc = [&](Writer& w, uint32_t ver) { rendering_common(w, ver, c); };
            auto common = [&](auto& v) {
                v.image_width_pixels = c.width, v.image_height_pixels = c.height, v.number_of_render_targets = c.rts;
                v.multisample_mode_4x = c.msaa, v.double_buffer_in_non_ms_mode = c.double_buffer;
                v.internal_depth_type = static_cast<decltype(v.internal_depth_type)>(c.depth_type);
                v.early_z_disable = c.early_z_disable, v.early_z_test_and_update_direction = c.early_z_dir;
                v.early_depth_stencil_clear = c.early_zs_clear;
            };
            CMP1(42, TILE_RENDERING_MODE_CFG_COMMON, enc, [&](auto& v) {
                common(v);
                v.maximum_bpp_of_all_render_targets = static_cast<decltype(v.maximum_bpp_of_all_render_targets)>(c.max_bpp);
            });
            CMP1(71, TILE_RENDERING_MODE_CFG_COMMON, enc, [&](auto& v) {
                common(v);
                v.depth_buffer_disable = c.depth_disable, v.log2_tile_width = c.log2_tile_w, v.log2_tile_height = c.log2_tile_h;
            });
        }
        {
            RtCfg rt[4];
            for (auto& r : rt) r.bpp = rng.bits(2) % 3, r.type = rng.bits(4), r.clamp = rng.bits(2);
            CMP1(42, TILE_RENDERING_MODE_CFG_COLOR, [&](Writer& w, uint32_t) { rendering_color42(w, rt, 4); }, [&](auto& v) {
                using B = decltype(v.render_target_0_internal_bpp);
                using T = decltype(v.render_target_0_internal_type);
                using C = decltype(v.render_target_0_clamp);
                v.render_target_0_internal_bpp = B(rt[0].bpp), v.render_target_0_internal_type = T(rt[0].type);
                v.render_target_0_clamp = C(rt[0].clamp);
                v.render_target_1_internal_bpp = B(rt[1].bpp), v.render_target_1_internal_type = T(rt[1].type);
                v.render_target_1_clamp = C(rt[1].clamp);
                v.render_target_2_internal_bpp = B(rt[2].bpp), v.render_target_2_internal_type = T(rt[2].type);
                v.render_target_2_clamp = C(rt[2].clamp);
                v.render_target_3_internal_bpp = B(rt[3].bpp), v.render_target_3_internal_type = T(rt[3].type);
                v.render_target_3_clamp = C(rt[3].clamp);
            });
        }
        {
            // Clear colours: the parts Mesa's emit_rcl writes for a render target of each bpp
            RtCfg rt;
            const uint32_t i4 = rng.bits(2), i8 = rng.bits(3);
            rt.bpp = rng.bits(2) % 3, rt.type = rng.bits(4), rt.base = rng.bits(11), rt.stride = rng.range(1, 128);
            rt.uif_pad = rng.coin() ? rng.bits(13) : 0, rt.height_or_stride = rng.bits(16);
            for (auto& c : rt.clear) c = rng.bits(32);
            const uint32_t* c = rt.clear;
            cmp(42, "TILE_RENDERING_MODE_CFG_CLEAR_COLORS", [&](Writer& w, uint32_t ver) { rendering_rt(w, ver, i4, rt); },
                [&](uint8_t* o) {
                    uint32_t n = MESA_PACK(42, TILE_RENDERING_MODE_CFG_CLEAR_COLORS_PART1, o, [&](auto& v) {
                        v.clear_color_low_32_bits = c[0], v.clear_color_next_24_bits = c[1] & 0xffffff;
                        v.render_target_number = i4;
                    });
                    if (rt.bpp >= kBpp64)
                        n += MESA_PACK(42, TILE_RENDERING_MODE_CFG_CLEAR_COLORS_PART2, o + n, [&](auto& v) {
                            v.clear_color_mid_low_32_bits = (c[1] >> 24) | (c[2] << 8);
                            v.clear_color_mid_high_24_bits = (c[2] >> 24) | ((c[3] & 0xffff) << 8);
                            v.render_target_number = i4;
                        });
                    if (rt.bpp >= kBpp128 || rt.uif_pad)
                        n += MESA_PACK(42, TILE_RENDERING_MODE_CFG_CLEAR_COLORS_PART3, o + n, [&](auto& v) {
                            v.uif_padded_height_in_uif_blocks = rt.uif_pad, v.clear_color_high_16_bits = c[3] >> 16;
                            v.raster_row_stride_or_image_height_in_pixels = rt.height_or_stride;
                            v.render_target_number = i4;
                        });
                    return n;
                });
            cmp(71, "TILE_RENDERING_MODE_CFG_RENDER_TARGET", [&](Writer& w, uint32_t ver) { rendering_rt(w, ver, i8, rt); },
                [&](uint8_t* o) {
                    uint32_t n = MESA_PACK(71, TILE_RENDERING_MODE_CFG_RENDER_TARGET_PART1, o, [&](auto& v) {
                        v.clear_color_low_bits = c[0], v.internal_bpp = decltype(v.internal_bpp)(rt.bpp);
                        v.internal_type_and_clamping = decltype(v.internal_type_and_clamping)(rt.type);
                        v.stride = rt.stride, v.base_address = rt.base, v.render_target_number = i8;
                    });
                    if (rt.bpp >= kBpp64)
                        n += MESA_PACK(71, TILE_RENDERING_MODE_CFG_RENDER_TARGET_PART2, o + n, [&](auto& v) {
                            v.clear_color_mid_bits = uint64_t{c[1]} | uint64_t{c[2] & 0xff} << 32;
                            v.render_target_number = i8;
                        });
                    if (rt.bpp >= kBpp128)
                        n += MESA_PACK(71, TILE_RENDERING_MODE_CFG_RENDER_TARGET_PART3, o + n, [&](auto& v) {
                            v.clear_color_top_bits = uint64_t{(c[2] & 0xffffff00u) >> 8} | uint64_t{c[3]} << 24;
                            v.render_target_number = i8;
                        });
                    return n;
                });
        }
        {
            const float z = rng.fl();
            const uint32_t st = rng.bits(8);
            CMP2(TILE_RENDERING_MODE_CFG_ZS_CLEAR_VALUES, [&](Writer& w, uint32_t ver) { rendering_zs_clear(w, ver, z, st); },
                 [&](auto& v) { v.z_clear_value = z, v.stencil_clear_value = st; });
        }
        {
            const uint32_t size = rng.bits(2) % 3, a = rng.bits(32) & ~63u, set = rng.bits(4);
            const bool ch = rng.coin();
            CMP2(TILE_LIST_INITIAL_BLOCK_SIZE, [&](Writer& w, uint32_t ver) { initial_block_size(w, ver, size, ch); },
                 [&](auto& v) { v.size_of_first_block_in_chained_tile_lists = size, v.use_auto_chained_tile_lists = ch; });
            CMP2(MULTICORE_RENDERING_TILE_LIST_SET_BASE, [&](Writer& w, uint32_t ver) { tile_list_base(w, ver, a, set); },
                 [&](auto& v) { v.address = ma(a), v.tile_list_set_number = set; });
        }
        {
            SupertileCfg c;
            c.st_w = rng.range(1, 256), c.st_h = rng.range(1, 256), c.frame_st_w = rng.bits(8), c.frame_st_h = rng.bits(8);
            c.tiles_w = rng.bits(12), c.tiles_h = rng.bits(12), c.multicore = rng.coin(), c.raster_order = rng.coin();
            c.bin_lists = rng.range(1, 8);
            CMP2(MULTICORE_RENDERING_SUPERTILE_CFG, [&](Writer& w, uint32_t ver) { supertile_cfg(w, ver, c); }, [&](auto& v) {
                v.supertile_width_in_tiles = c.st_w, v.supertile_height_in_tiles = c.st_h;
                v.total_frame_width_in_supertiles = c.frame_st_w, v.total_frame_height_in_supertiles = c.frame_st_h;
                v.total_frame_width_in_tiles = c.tiles_w, v.total_frame_height_in_tiles = c.tiles_h;
                v.multicore_enable = c.multicore, v.supertile_raster_order = c.raster_order;
                v.number_of_bin_tile_lists = c.bin_lists;
            });
        }
        {
            const uint32_t x = rng.bits(12), y = rng.bits(12), sx = rng.bits(8), sy = rng.bits(8), s = rng.bits(32);
            const uint32_t e = rng.bits(32), set = rng.bits(8), type = rng.bits(2) % 3, id = rng.bits(32);
            const bool sf = rng.coin(), rts = rng.coin(), zs = rng.coin();
            CMP2(TILE_COORDINATES, [&](Writer& w, uint32_t ver) { tile_coordinates(w, ver, x, y); },
                 [&](auto& v) { v.tile_column_number = x, v.tile_row_number = y; });
            CMP2(SUPERTILE_COORDINATES, [&](Writer& w, uint32_t ver) { supertile_coords(w, ver, sx, sy); },
                 [&](auto& v) { v.column_number_in_supertiles = sx, v.row_number_in_supertiles = sy; });
            CMP2(START_ADDRESS_OF_GENERIC_TILE_LIST, [&](Writer& w, uint32_t ver) { generic_tile_list(w, ver, s, e); },
                 [&](auto& v) { v.start = ma(s), v.end = ma(e); });
            CMP2(BRANCH_TO_IMPLICIT_TILE_LIST, [&](Writer& w, uint32_t ver) { branch_implicit_tile(w, ver, set); },
                 [&](auto& v) { v.tile_list_set_number = set; });
            CMP2(PRIM_LIST_FORMAT, [&](Writer& w, uint32_t ver) { prim_list_format(w, ver, type, sf); },
                 [&](auto& v) { v.primitive_type = type, v.tri_strip_or_fan = sf; });
            CMP2(SET_INSTANCEID, [&](Writer& w, uint32_t ver) { set_instance_id(w, ver, id); }, [&](auto& v) { v.instance_id = id; });
            CMP1(42, CLEAR_TILE_BUFFERS, [&](Writer& w, uint32_t ver) { clear_tile_buffers(w, ver, rts, zs); },
                 [&](auto& v) { v.clear_all_render_targets = rts, v.clear_z_stencil_buffer = zs; });
            CMP1(71, CLEAR_RENDER_TARGETS, [&](Writer& w, uint32_t ver) { clear_tile_buffers(w, ver, rts, zs); }, [](auto&) {});
        }
        for (uint32_t ver : {42u, 71u}) {
            TileIo t;
            t.buffer = ver >= 71 ? rng.bits(3) : rng.bits(2), t.format = rng.bits(3) % 6, t.flip_y = rng.coin();
            if (rng.coin()) t.buffer = rng.range(8, 11);
            t.dither = rng.bits(2), t.decimate = rng.bits(2), t.image_format = rng.bits(5), t.clear = rng.coin();
            t.channel_reverse = rng.coin(), t.rb_swap = rng.coin(), t.height_in_ub_or_stride = rng.bits(20);
            t.height = rng.bits(16), t.addr = rng.bits(32);
            if (t.decimate == 2) t.decimate = 3;
            auto store = [&](auto& v) {
                v.address = ma(t.addr), v.height = t.height, v.height_in_ub_or_stride = t.height_in_ub_or_stride;
                v.r_b_swap = t.rb_swap, v.channel_reverse = t.channel_reverse, v.clear_buffer_being_stored = t.clear;
                v.output_image_format = decltype(v.output_image_format)(t.image_format);
                v.decimate_mode = decltype(v.decimate_mode)(t.decimate), v.dither_mode = decltype(v.dither_mode)(t.dither);
                v.flip_y = t.flip_y, v.memory_format = decltype(v.memory_format)(t.format), v.buffer_to_store = t.buffer;
            };
            auto load = [&](auto& v) {
                v.address = ma(t.addr), v.height = t.height, v.height_in_ub_or_stride = t.height_in_ub_or_stride;
                v.r_b_swap = t.rb_swap, v.channel_reverse = t.channel_reverse, v.force_alpha_1 = t.clear;
                v.input_image_format = decltype(v.input_image_format)(t.image_format);
                v.decimate_mode = decltype(v.decimate_mode)(t.decimate);
                v.flip_y = t.flip_y, v.memory_format = decltype(v.memory_format)(t.format), v.buffer_to_load = t.buffer;
            };
            auto enc_s = [&](Writer& w, uint32_t v) { tile_buffer_io(w, v, true, t); };
            auto enc_l = [&](Writer& w, uint32_t v) { tile_buffer_io(w, v, false, t); };
            if (ver == 42) {
                CMP1(42, STORE_TILE_BUFFER_GENERAL, enc_s, store);
                CMP1(42, LOAD_TILE_BUFFER_GENERAL, enc_l, load);
            } else {
                CMP1(71, STORE_TILE_BUFFER_GENERAL, enc_s, store);
                CMP1(71, LOAD_TILE_BUFFER_GENERAL, enc_l, load);
            }
        }
        {
            CfgBits c;
            c.front = rng.coin(), c.back = rng.coin(), c.clockwise = rng.coin(), c.depth_offset = rng.coin();
            c.line_raster = rng.bits(1), c.oversample = rng.bits(2), c.wireframe = rng.coin(), c.depth_func = rng.bits(3);
            c.z_updates = rng.coin(), c.early_z = rng.coin(), c.early_z_updates = rng.coin(), c.stencil = rng.coin();
            c.blend = rng.coin(), c.point_fill = rng.coin(), c.d3d_provoking = rng.coin(), c.depth_bounds = rng.coin();
            c.z_clamp = rng.coin(), c.z_clip = rng.bits(2) % 3;
            auto enc = [&](Writer& w, uint32_t ver) { cfg_bits(w, ver, c); };
            auto both = [&](auto& v) {
                v.enable_forward_facing_primitive = c.front, v.enable_reverse_facing_primitive = c.back;
                v.clockwise_primitives = c.clockwise, v.enable_depth_offset = c.depth_offset;
                v.line_rasterization = decltype(v.line_rasterization)(c.line_raster);
                v.rasterizer_oversample_mode = c.oversample, v.direct3d_wireframe_triangles_mode = c.wireframe;
                v.depth_test_function = decltype(v.depth_test_function)(c.depth_func), v.z_updates_enable = c.z_updates;
                v.stencil_enable = c.stencil, v.blend_enable = c.blend, v.direct3d_point_fill_mode = c.point_fill;
                v.direct3d_provoking_vertex = c.d3d_provoking;
            };
            CMP1(42, CFG_BITS, enc, [&](auto& v) {
                both(v);
                v.early_z_enable = c.early_z, v.early_z_updates_enable = c.early_z_updates;
            });
            CMP1(71, CFG_BITS, enc, [&](auto& v) {
                both(v);
                v.depth_bounds_test_enable = c.depth_bounds, v.z_clamp_mode = c.z_clamp;
                v.z_clipping_mode = decltype(v.z_clipping_mode)(c.z_clip);
            });
        }
        {
            const float x = static_cast<float>(static_cast<int32_t>(rng.bits(21)) - (1 << 20)) / 256.0f;
            const float y = static_cast<float>(static_cast<int32_t>(rng.bits(21)) - (1 << 20)) / 256.0f;
            float fx = x, fy = y;
            int32_t cx = 0, cy = 0;
            while (fx < 0) fx += 64.0f, --cx;
            while (fy < 0) fy += 64.0f, --cy;
            CMP2(VIEWPORT_OFFSET, [&](Writer& w, uint32_t ver) { viewport_offset(w, ver, x, y); },
                 [&](auto& v) { v.fine_x = fx, v.coarse_x = cx, v.fine_y = fy, v.coarse_y = cy; });
        }
        {
            const float hw = static_cast<float>(rng.bits(19)) / 64.0f, hh = static_cast<float>(rng.bits(19)) / 64.0f;
            const float sc = rng.fl(), of = rng.fl(), mn = rng.fl(), mx = rng.fl();
            CMP1(42, CLIPPER_XY_SCALING, [&](Writer& w, uint32_t ver) { clipper_xy(w, ver, hw, hh); }, [&](auto& v) {
                v.viewport_half_width_in_1_256th_of_pixel = hw * 256.0f, v.viewport_half_height_in_1_256th_of_pixel = hh * 256.0f;
            });
            CMP1(71, CLIPPER_XY_SCALING, [&](Writer& w, uint32_t ver) { clipper_xy(w, ver, hw, hh); }, [&](auto& v) {
                v.viewport_half_width_in_1_64th_of_pixel = hw * 64.0f, v.viewport_half_height_in_1_64th_of_pixel = hh * 64.0f;
            });
            CMP2(CLIPPER_Z_SCALE_AND_OFFSET, [&](Writer& w, uint32_t ver) { clipper_z(w, ver, sc, of); },
                 [&](auto& v) { v.viewport_z_scale_zc_to_zs = sc, v.viewport_z_offset_zc_to_zs = of; });
            CMP1(71, CLIPPER_Z_SCALE_AND_OFFSET_NO_GUARDBAND, [&](Writer& w, uint32_t ver) { clipper_z(w, ver, sc, of, true); },
                 [&](auto& v) { v.viewport_z_scale_zc_to_zs = sc, v.viewport_z_offset_zc_to_zs = of; });
            CMP2(CLIPPER_Z_MIN_MAX_CLIPPING_PLANES, [&](Writer& w, uint32_t ver) { clipper_z_minmax(w, ver, mn, mx); },
                 [&](auto& v) { v.minimum_zw = mn, v.maximum_zw = mx; });
        }
        {
            const uint32_t x = rng.bits(16), y = rng.bits(16), cw = rng.bits(16), ch = rng.bits(16);
            const float ps = rng.fl(), lw = rng.fl(), fa = rng.f187(), un = rng.f187(), li = rng.fl();
            CMP2(CLIP_WINDOW, [&](Writer& w, uint32_t ver) { clip_window(w, ver, x, y, cw, ch); }, [&](auto& v) {
                v.clip_window_left_pixel_coordinate = x, v.clip_window_bottom_pixel_coordinate = y;
                v.clip_window_width_in_pixels = cw, v.clip_window_height_in_pixels = ch;
            });
            CMP2(POINT_SIZE, [&](Writer& w, uint32_t ver) { point_size(w, ver, ps); }, [&](auto& v) { v.point_size = ps; });
            CMP2(LINE_WIDTH, [&](Writer& w, uint32_t ver) { line_width(w, ver, lw); }, [&](auto& v) { v.line_width = lw; });
            CMP2(DEPTH_OFFSET, [&](Writer& w, uint32_t ver) { depth_offset(w, ver, fa, un, li); },
                 [&](auto& v) { v.depth_offset_factor = fa, v.depth_offset_units = un, v.limit = li; });
        }
        {
            const uint32_t mask = rng.bits(8), wm = rng.bits(32);
            const uint16_t cc[4] = {static_cast<uint16_t>(rng.bits(16)), static_cast<uint16_t>(rng.bits(16)),
                                    static_cast<uint16_t>(rng.bits(16)), static_cast<uint16_t>(rng.bits(16))};
            Blend bl;
            bl.alpha_mode = rng.range(0, 8), bl.alpha_src = rng.range(0, 14), bl.alpha_dst = rng.range(0, 14);
            bl.color_mode = rng.range(0, 8), bl.color_src = rng.range(0, 14), bl.color_dst = rng.range(0, 14);
            const uint32_t m4 = rng.bits(4), m8 = rng.bits(8);
            CMP2(BLEND_ENABLES, [&](Writer& w, uint32_t ver) { blend_enables(w, ver, mask); }, [&](auto& v) { v.mask = mask; });
            CMP2(COLOR_WRITE_MASKS, [&](Writer& w, uint32_t ver) { color_write_masks(w, ver, wm); }, [&](auto& v) { v.mask = wm; });
            CMP2(BLEND_CONSTANT_COLOR, [&](Writer& w, uint32_t ver) { blend_constant(w, ver, cc); },
                 [&](auto& v) { v.red_f16 = cc[0], v.green_f16 = cc[1], v.blue_f16 = cc[2], v.alpha_f16 = cc[3]; });
            auto blend = [&](auto& v, uint32_t mask_bits) {
                using F = decltype(v.alpha_blend_src_factor);
                using M = decltype(v.alpha_blend_mode);
                v.alpha_blend_mode = M(bl.alpha_mode), v.alpha_blend_src_factor = F(bl.alpha_src);
                v.alpha_blend_dst_factor = F(bl.alpha_dst), v.color_blend_mode = M(bl.color_mode);
                v.color_blend_src_factor = F(bl.color_src), v.color_blend_dst_factor = F(bl.color_dst);
                v.render_target_mask = mask_bits;
            };
            Blend b4 = bl, b8 = bl;
            b4.rt_mask = m4, b8.rt_mask = m8;
            CMP1(42, BLEND_CFG, [&](Writer& w, uint32_t ver) { blend_cfg(w, ver, b4); }, [&](auto& v) { blend(v, m4); });
            CMP1(71, BLEND_CFG, [&](Writer& w, uint32_t ver) { blend_cfg(w, ver, b8); }, [&](auto& v) { blend(v, m8); });
        }
        {
            Stencil s;
            s.ref = rng.bits(8), s.test_mask = rng.bits(8), s.func = rng.bits(3), s.sfail = rng.bits(3);
            s.zfail = rng.bits(3), s.pass = rng.bits(3), s.write_mask = rng.bits(8), s.front = rng.coin(), s.back = rng.coin();
            CMP2(STENCIL_CFG, [&](Writer& w, uint32_t ver) { stencil_cfg(w, ver, s); }, [&](auto& v) {
                using O = decltype(v.stencil_pass_op);
                v.stencil_ref_value = s.ref, v.stencil_test_mask = s.test_mask;
                v.stencil_test_function = decltype(v.stencil_test_function)(s.func);
                v.stencil_test_fail_op = O(s.sfail), v.depth_test_fail_op = O(s.zfail), v.stencil_pass_op = O(s.pass);
                v.front_config = s.front, v.back_config = s.back, v.stencil_write_mask = s.write_mask;
            });
        }
        {
            const uint32_t off = rng.bits(4), lo = rng.bits(2) % 3, hi = rng.bits(2) % 3, fl = rng.bits(24);
            CMP2(CENTROID_FLAGS, [&](Writer& w, uint32_t ver) { varying_flags(w, ver, kCentroidFlags, off, lo, hi, fl); },
                 [&](auto& v) {
                     using A = decltype(v.action_for_centroid_flags_of_lower_numbered_varyings);
                     v.varying_offset_v0 = off, v.action_for_centroid_flags_of_lower_numbered_varyings = A(lo);
                     v.action_for_centroid_flags_of_higher_numbered_varyings = A(hi), v.centroid_flags_for_varyings_v024 = fl;
                 });
            CMP2(FLAT_SHADE_FLAGS, [&](Writer& w, uint32_t ver) { varying_flags(w, ver, kFlatShadeFlags, off, lo, hi, fl); },
                 [&](auto& v) {
                     using A = decltype(v.action_for_flat_shade_flags_of_lower_numbered_varyings);
                     v.varying_offset_v0 = off, v.action_for_flat_shade_flags_of_lower_numbered_varyings = A(lo);
                     v.action_for_flat_shade_flags_of_higher_numbered_varyings = A(hi), v.flat_shade_flags_for_varyings_v024 = fl;
                 });
            CMP2(NON_PERSPECTIVE_FLAGS, [&](Writer& w, uint32_t ver) { varying_flags(w, ver, kNoperspectiveFlags, off, lo, hi, fl); },
                 [&](auto& v) {
                     using A = decltype(v.action_for_non_perspective_flags_of_lower_numbered_varyings);
                     v.varying_offset_v0 = off, v.action_for_non_perspective_flags_of_lower_numbered_varyings = A(lo);
                     v.action_for_non_perspective_flags_of_higher_numbered_varyings = A(hi);
                     v.non_perspective_flags_for_varyings_v024 = fl;
                 });
        }
        {
            const uint32_t mask = rng.bits(4), bin = rng.bits(4), ren = rng.bits(4), a = rng.bits(32) & ~31u, n = rng.bits(5);
            const float cov = rng.f187();
            CMP2(SAMPLE_STATE, [&](Writer& w, uint32_t ver) { sample_state(w, ver, mask, cov); },
                 [&](auto& v) { v.mask = mask, v.coverage = cov; });
            CMP2(VCM_CACHE_SIZE, [&](Writer& w, uint32_t ver) { vcm_cache_size(w, ver, bin, ren); }, [&](auto& v) {
                v.number_of_16_vertex_batches_for_binning = bin, v.number_of_16_vertex_batches_for_rendering = ren;
            });
            CMP2(GL_SHADER_STATE, [&](Writer& w, uint32_t ver) { gl_shader_state(w, ver, a, n); },
                 [&](auto& v) { v.address = ma(a), v.number_of_attribute_arrays = n; });
        }
        {
            const uint32_t mode = rng.range(0, 6) + (rng.coin() ? 16 : 0), count = rng.bits(32), first = rng.bits(32);
            const uint32_t inst = rng.bits(32), type = rng.bits(2) % 3, icount = rng.bits(31), off = rng.bits(32);
            const uint32_t a = rng.bits(32), sz = rng.bits(32), bv = rng.bits(32), bi = rng.bits(32);
            const bool rs = rng.coin();
            CMP2(VERTEX_ARRAY_PRIMS, [&](Writer& w, uint32_t ver) { vertex_array_prims(w, ver, mode, count, first); },
                 [&](auto& v) { v.mode = decltype(v.mode)(mode), v.length = count, v.index_of_first_vertex = first; });
            CMP2(VERTEX_ARRAY_INSTANCED_PRIMS,
                 [&](Writer& w, uint32_t ver) { vertex_array_instanced(w, ver, mode, count, inst, first); }, [&](auto& v) {
                     v.mode = decltype(v.mode)(mode), v.instance_length = count, v.number_of_instances = inst;
                     v.index_of_first_vertex = first;
                 });
            CMP2(INDEXED_PRIM_LIST, [&](Writer& w, uint32_t ver) { indexed_prims(w, ver, mode, type, icount, rs, off); },
                 [&](auto& v) {
                     v.mode = decltype(v.mode)(mode), v.index_type = type, v.length = icount;
                     v.enable_primitive_restarts = rs, v.index_offset = off;
                 });
            CMP2(INDEXED_INSTANCED_PRIM_LIST,
                 [&](Writer& w, uint32_t ver) { indexed_instanced(w, ver, mode, type, icount, rs, inst, off); }, [&](auto& v) {
                     v.mode = decltype(v.mode)(mode), v.index_type = type, v.instance_length = icount;
                     v.enable_primitive_restarts = rs, v.number_of_instances = inst, v.index_offset = off;
                 });
            CMP2(INDEX_BUFFER_SETUP, [&](Writer& w, uint32_t ver) { index_buffer_setup(w, ver, a, sz); },
                 [&](auto& v) { v.address = ma(a), v.size = sz; });
            CMP2(BASE_VERTEX_BASE_INSTANCE, [&](Writer& w, uint32_t ver) { base_vertex_base_instance(w, ver, bv, bi); },
                 [&](auto& v) { v.base_vertex = bv, v.base_instance = bi; });
        }
    }
    // Packets without fields
    auto nofields = [](auto) {};
    for (uint32_t ver : {42u, 71u}) {
        auto s = [&](Op op) { return [op](Writer& w, uint32_t v) { simple(w, v, op); }; };
        if (ver == 42) {
            CMP1(42, HALT, s(kHalt), nofields), CMP1(42, NOP, s(kNop), nofields), CMP1(42, FLUSH, s(kFlush), nofields);
            CMP1(42, FLUSH_ALL_STATE, s(kFlushAllState), nofields), CMP1(42, START_TILE_BINNING, s(kStartTileBinning), nofields);
            CMP1(42, INCREMENT_SEMAPHORE, s(kIncrementSemaphore), nofields);
            CMP1(42, WAIT_ON_SEMAPHORE, s(kWaitSemaphore), nofields);
            CMP1(42, WAIT_FOR_PREVIOUS_FRAME, s(kWaitPrevFrame), nofields);
            CMP1(42, END_OF_RENDERING, s(kEndOfRendering), nofields), CMP1(42, RETURN_FROM_SUB_LIST, s(kReturn), nofields);
            CMP1(42, FLUSH_VCD_CACHE, s(kFlushVcdCache), nofields), CMP1(42, END_OF_LOADS, s(kEndOfLoads), nofields);
            CMP1(42, END_OF_TILE_MARKER, s(kEndOfTileMarker), nofields);
            CMP1(42, TRANSFORM_FEEDBACK_FLUSH_AND_COUNT, s(kTfFlushAndCount), nofields);
            CMP1(42, FLUSH_TRANSFORM_FEEDBACK_DATA, s(kFlushTfData), nofields);
            CMP1(42, ZERO_ALL_CENTROID_FLAGS, s(kZeroAllCentroidFlags), nofields);
            CMP1(42, ZERO_ALL_FLAT_SHADE_FLAGS, s(kZeroAllFlatShadeFlags), nofields);
            CMP1(42, ZERO_ALL_NON_PERSPECTIVE_FLAGS, s(kZeroAllNoperspectiveFlags), nofields);
            CMP1(42, TILE_COORDINATES_IMPLICIT, s(kTileCoordinatesImplicit), nofields);
        } else {
            CMP1(71, HALT, s(kHalt), nofields), CMP1(71, NOP, s(kNop), nofields), CMP1(71, FLUSH, s(kFlush), nofields);
            CMP1(71, FLUSH_ALL_STATE, s(kFlushAllState), nofields), CMP1(71, START_TILE_BINNING, s(kStartTileBinning), nofields);
            CMP1(71, INCREMENT_SEMAPHORE, s(kIncrementSemaphore), nofields);
            CMP1(71, WAIT_ON_SEMAPHORE, s(kWaitSemaphore), nofields);
            CMP1(71, WAIT_FOR_PREVIOUS_FRAME, s(kWaitPrevFrame), nofields);
            CMP1(71, END_OF_RENDERING, s(kEndOfRendering), nofields), CMP1(71, RETURN_FROM_SUB_LIST, s(kReturn), nofields);
            CMP1(71, FLUSH_VCD_CACHE, s(kFlushVcdCache), nofields), CMP1(71, END_OF_LOADS, s(kEndOfLoads), nofields);
            CMP1(71, END_OF_TILE_MARKER, s(kEndOfTileMarker), nofields);
            CMP1(71, TRANSFORM_FEEDBACK_FLUSH_AND_COUNT, s(kTfFlushAndCount), nofields);
            CMP1(71, FLUSH_TRANSFORM_FEEDBACK_DATA, s(kFlushTfData), nofields);
            CMP1(71, ZERO_ALL_CENTROID_FLAGS, s(kZeroAllCentroidFlags), nofields);
            CMP1(71, ZERO_ALL_FLAT_SHADE_FLAGS, s(kZeroAllFlatShadeFlags), nofields);
            CMP1(71, ZERO_ALL_NON_PERSPECTIVE_FLAGS, s(kZeroAllNoperspectiveFlags), nofields);
            CMP1(71, TILE_COORDINATES_IMPLICIT, s(kTileCoordinatesImplicit), nofields);
        }
    }
    size_t k42 = 0;
    for (const std::string& k : ms.kinds) k42 += k.ends_with("/42");
    printf("mesa check: %zu packet kinds on 4.2, %zu on 7.1, %u packets, %u bytes compared, %u mismatches\n", k42,
           ms.kinds.size() - k42, ms.packets, ms.bytes, ms.mismatches);
}
#pragma GCC diagnostic pop
#endif

// GPU memory of the validator tests: one buffer, a list of mapped regions
struct Gpu {
    static constexpr uint32_t kBase = 0x10000000u;
    std::vector<uint8_t> mem = std::vector<uint8_t>(4u << 20);
    struct Region {
        uint32_t addr, size;
        bool write;
    };
    std::vector<Region> regions;
    uint32_t next = kBase;
    bool readable = true;
    uint32_t alloc(uint32_t size, bool write, uint32_t align = 4096) {
        next = (next + align - 1) & ~(align - 1);
        const uint32_t a = next;
        next += size;
        regions.push_back({a, size, write});
        return a;
    }
    uint8_t* cpu(uint32_t a) { return mem.data() + (a - kBase); }
    Memory memory() {
        Memory m;
        m.ctx = this;
        m.mapped = [](void* c, uint32_t a, uint32_t n, bool w) {
            for (const Region& r : static_cast<Gpu*>(c)->regions)
                if (a >= r.addr && uint64_t{a} + n <= uint64_t{r.addr} + r.size) return !w || r.write;
            return false;
        };
        if (readable)
            m.read = [](void* c, uint32_t a, uint32_t* avail) -> const uint8_t* {
                Gpu* g = static_cast<Gpu*>(c);
                if (a < kBase || a - kBase >= g->mem.size()) return nullptr;
                *avail = static_cast<uint32_t>(g->mem.size() - (a - kBase));
                return g->mem.data() + (a - kBase);
            };
        return m;
    }
};

struct JobOpt {
    bool no_flush = false, draw_before_start = false, layers_after_cfg = false, no_end = false, zs_first = false;
    bool no_initial_block = false, after_end = false, no_return = false, index_overrun = false;
    uint32_t bin_block = 1, render_block = 1;
};

// A job shaped like Mesa's v3dx_draw.c start_binning and v3dx_rcl.c emit_rcl, 256x192 RGBA8 into one UIF buffer
struct Job {
    uint32_t ver;
    Gpu gpu;
    uint32_t bcl, rcl, ind, vbo, ibo, tile_alloc, color, code, unif;
    Writer bw, rw, iw;
    uint32_t gtl_start = 0, gtl_end = 0, rec = 0;
    static constexpr uint32_t kW = 256, kH = 192, kTilesW = 4, kTilesH = 3; // 64x64 tiles

    explicit Job(uint32_t v, const JobOpt& o = JobOpt{}) : ver(v) {
        bcl = gpu.alloc(4096, false), rcl = gpu.alloc(4096, false), ind = gpu.alloc(4096, false);
        vbo = gpu.alloc(3 * 12, false), ibo = gpu.alloc(64, false), tile_alloc = gpu.alloc(kTilesW * kTilesH * 128, true);
        color = gpu.alloc(kW * kH * 4, true), code = gpu.alloc(256, false), unif = gpu.alloc(64, false);
        bw = Writer(gpu.cpu(bcl), bcl, 4096), rw = Writer(gpu.cpu(rcl), rcl, 4096), iw = Writer(gpu.cpu(ind), ind, 4096);
        build_shader_record();
        build_bin(o);
        build_generic_tile_list(o);
        build_render(o);
    }
    void build_shader_record() {
        // GL Shader State Record and one attribute record, layouts of v3d_packet.xml
        const uint32_t rec_bytes = ver >= 71 ? 32 : 36;
        uint8_t* r = iw.reserve(rec_bytes + 16, 32);
        rec = ind + static_cast<uint32_t>(r - gpu.cpu(ind));
        Bits b{r};
        const uint32_t code_end[3] = {ver >= 71 ? 96u : 128u, ver >= 71 ? 160u : 192u, ver >= 71 ? 224u : 256u};
        const uint32_t unif_at[3] = {ver >= 71 ? 12u : 16u, ver >= 71 ? 20u : 24u, ver >= 71 ? 28u : 32u};
        for (uint32_t i = 0; i < 3; ++i) b.put(code_end[i] - 29, 29, (code + 64 * i) >> 3), b.u32(unif_at[i] * 8, unif);
        Bits a{r + rec_bytes};
        a.u32(0, vbo), a.put(32, 2, 3), a.put(34, 3, 2), a.u32(64, 12), a.u32(96, 3);
    }
    void build_bin(const JobOpt& o) {
        BinCfg c;
        c.width = kW, c.height = kH, c.initial_block = o.bin_block, c.block = 0, c.log2_tile_w = 3, c.log2_tile_h = 3;
        if (!o.layers_after_cfg) number_of_layers(bw, ver, 1);
        tile_binning_mode_cfg(bw, ver, c);
        if (o.layers_after_cfg) number_of_layers(bw, ver, 1);
        simple(bw, ver, kFlushVcdCache);
        occlusion_query_counter(bw, ver, 0);
        if (o.draw_before_start) vertex_array_prims(bw, ver, kTris, 3, 0);
        simple(bw, ver, kStartTileBinning);
        clip_window(bw, ver, 0, 0, kW, kH);
        CfgBits cb;
        cfg_bits(bw, ver, cb);
        clipper_xy(bw, ver, kW / 2.0f, kH / 2.0f);
        clipper_z(bw, ver, 0.5f, 0.5f);
        clipper_z_minmax(bw, ver, 0.0f, 1.0f);
        viewport_offset(bw, ver, kW / 2.0f, kH / 2.0f);
        gl_shader_state(bw, ver, rec, 1);
        vertex_array_prims(bw, ver, kTris, 3, 0);
        index_buffer_setup(bw, ver, ibo, 64);
        indexed_prims(bw, ver, kTris, 1, o.index_overrun ? 40 : 3, false, 0);
        if (!o.no_flush) simple(bw, ver, kFlush);
    }
    void build_generic_tile_list(const JobOpt& o) {
        gtl_start = iw.here();
        simple(iw, ver, kTileCoordinatesImplicit);
        simple(iw, ver, kEndOfLoads);
        prim_list_format(iw, ver, 2, false);
        set_instance_id(iw, ver, 0);
        branch_implicit_tile(iw, ver, 0);
        TileIo t;
        t.buffer = kRt0, t.format = kUifXor, t.image_format = 27, t.height_in_ub_or_stride = kH / 8, t.addr = color;
        tile_buffer_io(iw, ver, true, t);
        clear_tile_buffers(iw, ver, true, true);
        simple(iw, ver, kEndOfTileMarker);
        if (!o.no_return) simple(iw, ver, kReturn);
        gtl_end = iw.here();
    }
    void build_render(const JobOpt& o) {
        RenderCfg c;
        c.width = kW, c.height = kH, c.early_z_disable = true, c.log2_tile_w = 3, c.log2_tile_h = 3;
        rendering_common(rw, ver, c);
        if (o.zs_first) rendering_zs_clear(rw, ver, 1.0f, 0);
        RtCfg rt;
        rt.type = ver >= 71 ? 8 : 2, rt.stride = 4;
        rendering_rt(rw, ver, 0, rt);
        if (ver < 71) rendering_color42(rw, &rt, 1);
        if (!o.zs_first) rendering_zs_clear(rw, ver, 1.0f, 0);
        if (!o.no_initial_block) initial_block_size(rw, ver, o.render_block, true);
        tile_list_base(rw, ver, tile_alloc, 0);
        SupertileCfg s;
        s.tiles_w = kTilesW, s.tiles_h = kTilesH, s.frame_st_w = kTilesW, s.frame_st_h = kTilesH;
        supertile_cfg(rw, ver, s);
        for (int i = 0; i < 2; ++i) {
            tile_coordinates(rw, ver, 0, 0);
            simple(rw, ver, kEndOfLoads);
            TileIo none;
            tile_buffer_io(rw, ver, true, none);
            if (i == 0) clear_tile_buffers(rw, ver, true, true);
            simple(rw, ver, kEndOfTileMarker);
        }
        simple(rw, ver, kFlushVcdCache);
        generic_tile_list(rw, ver, gtl_start, gtl_end);
        for (uint32_t y = 0; y < kTilesH; ++y)
            for (uint32_t x = 0; x < kTilesW; ++x) supertile_coords(rw, ver, x, y);
        if (!o.no_end) simple(rw, ver, kEndOfRendering);
        if (o.after_end) simple(rw, ver, kFlushVcdCache);
    }
    List bin() const { return {gpu.mem.data() + (bcl - Gpu::kBase), bcl, bw.used(), 0}; }
    List render() const { return {gpu.mem.data() + (rcl - Gpu::kBase), rcl, rw.used(), 0}; }
};

void print(const Report& r) {
    char line[256];
    for (const Issue& i : r.issues) {
        format(i, line, sizeof line);
        fprintf(stderr, "  %s\n", line);
    }
}

void expect(uint32_t ver, const char* what, const Report& r, bool ok, bool want_ok, Rule rule = Rule::kCount) {
    ++checks;
    const bool has = rule == Rule::kCount || r.has(rule);
    if (ok != want_ok || !has || r.oom) {
        fail("v%u validator %s: result %d (want %d), rule %s %s", ver, what, ok, want_ok,
             rule == Rule::kCount ? "-" : rule_info(rule).text, has ? "found" : "missing");
        print(r);
    } else if (verbose && !r.issues.empty()) {
        printf("v%u %s:\n", ver, what);
        print(r);
    }
}

void validator(uint32_t ver) {
    {
        Job j(ver);
        Report r;
        Memory m = j.gpu.memory();
        const bool ok = validate_job(ver, j.bin(), j.render(), m, r);
        ++checks;
        if (!ok || r.errors || r.warnings) {
            fail("v%u validator: Mesa shaped job: %u errors, %u warnings", ver, r.errors, r.warnings);
            print(r);
        }
        std::vector<char> text(1 << 16);
        size_t n = dump(ver, j.rw.data(), j.rw.used(), text.data(), text.size(), j.rcl);
        n += dump(ver, j.gpu.cpu(j.gtl_start), j.gtl_end - j.gtl_start, text.data() + n, text.size() - n, j.gtl_start);
        n += dump(ver, j.bw.data(), j.bw.used(), text.data() + n, text.size() - n, j.bcl);
        const std::string s(text.data(), n);
        ++checks;
        if (s.find("Tile Rendering Mode Cfg Common") == std::string::npos || s.find("End of Rendering") == std::string::npos ||
            s.find("Store Tile Buffer General buffer=0 format=5") == std::string::npos ||
            s.find("Viewport Offset fine_x=128.000000 coarse_x=0") == std::string::npos)
            fail("v%u dump misses packets:\n%s", ver, s.c_str());
        if (verbose) printf("%s", s.c_str());
    }
    auto run = [&](const char* what, const JobOpt& o, bool want_ok, Rule rule, auto&& tweak) {
        Job j(ver, o);
        List b = j.bin(), rl = j.render();
        tweak(j, b, rl);
        Memory m = j.gpu.memory();
        Report r;
        const bool ok = validate_job(ver, b, rl, m, r);
        expect(ver, what, r, ok, want_ok, rule);
    };
    auto none = [](Job&, List&, List&) {};
    JobOpt o;
    run("unmapped color buffer", o, false, Rule::kUnmapped, [](Job& j, List&, List&) {
        for (auto& g : j.gpu.regions)
            if (g.addr == j.color) g.size -= 1;
    });
    run("read-only color buffer", o, false, Rule::kUnmapped, [](Job& j, List&, List&) {
        for (auto& g : j.gpu.regions)
            if (g.addr == j.color) g.write = false;
    });
    run("unmapped tile alloc", o, false, Rule::kUnmapped, [](Job& j, List&, List&) {
        for (auto& g : j.gpu.regions)
            if (g.addr == j.tile_alloc) g.size = 64;
    });
    run("unmapped vertex buffer", o, false, Rule::kUnmapped, [](Job& j, List&, List&) {
        for (auto& g : j.gpu.regions)
            if (g.addr == j.vbo) g.size = 16;
    });
    run("truncated packet", o, false, Rule::kTruncated, [](Job&, List& b, List&) { b.bytes -= 2; });
    run("unknown opcode", o, false, Rule::kUnknownOp, [](Job& j, List& b, List&) {
        j.gpu.cpu(j.bcl)[b.bytes - 1] = 2;
    });
    o = {};
    o.no_flush = true;
    run("bin without Flush", o, false, Rule::kNoEnd, none);
    o = {};
    o.no_end = true;
    run("render without End of Rendering", o, false, Rule::kNoEnd, none);
    o = {};
    o.no_return = true;
    run("generic tile list without Return", o, false, Rule::kNoEnd, none);
    o = {};
    o.after_end = true;
    run("packet after End of Rendering", o, false, Rule::kAfterEnd, none);
    o = {};
    o.draw_before_start = true;
    run("draw before Start Tile Binning", o, false, Rule::kBinNoStart, none);
    o = {};
    o.layers_after_cfg = true;
    run("Number of Layers after binning cfg", o, false, Rule::kBinLayersLate, none);
    o = {};
    o.zs_first = true;
    run("ZS Clear Values before render target cfg", o, false, Rule::kRcfgAfterZs, none);
    o = {};
    o.no_initial_block = true;
    run("no initial block size", o, false, Rule::kNoInitialBlock, none);
    o = {};
    o.render_block = 2;
    run("initial block size mismatch", o, false, Rule::kBlockSizeMismatch, none);
    o = {};
    o.index_overrun = true;
    run("index buffer overrun", o, true, Rule::kIndexRange, none);
    o = {};
    run("unreadable generic tile list", o, true, Rule::kNotFollowed, [](Job& j, List&, List&) { j.gpu.readable = false; });

    // Branch to a second segment and a sub-list
    {
        Job j(ver);
        const uint32_t seg = j.gpu.alloc(256, false), sub = j.gpu.alloc(64, false);
        Writer sw(j.gpu.cpu(seg), seg, 256), subw(j.gpu.cpu(sub), sub, 64);
        Writer bw2(j.gpu.cpu(j.bcl), j.bcl, 4096);
        // Rebuild the binning list: prefix, branch to seg which calls sub and ends with Flush
        BinCfg c;
        c.width = Job::kW, c.height = Job::kH, c.log2_tile_w = 3, c.log2_tile_h = 3;
        tile_binning_mode_cfg(bw2, ver, c);
        simple(bw2, ver, kStartTileBinning);
        branch(bw2, ver, kBranch, seg);
        branch(sw, ver, kBranchSubList, sub);
        gl_shader_state(subw, ver, j.rec, 1);
        simple(subw, ver, kReturn);
        vertex_array_prims(sw, ver, kTris, 3, 0);
        simple(sw, ver, kFlush);
        Memory m = j.gpu.memory();
        Report r;
        List b{j.gpu.cpu(j.bcl), j.bcl, bw2.used(), sw.here()};
        bool ok = validate(ver, ListKind::kBin, b, m, r);
        expect(ver, "branch and sub-list", r, ok, true);
        ++checks;
        if (r.errors || r.warnings) fail("v%u branch and sub-list: %u errors %u warnings", ver, r.errors, r.warnings), print(r);
        // The sub-list without Return
        subw = Writer(j.gpu.cpu(sub), sub, 64);
        gl_shader_state(subw, ver, j.rec, 1);
        simple(subw, ver, kHalt);
        r.clear();
        ok = validate(ver, ListKind::kBin, b, m, r);
        expect(ver, "sub-list without Return", r, ok, false, Rule::kNoEnd);
        // A loop back to the branch
        sw = Writer(j.gpu.cpu(seg), seg, 256);
        branch(sw, ver, kBranch, j.bcl + bw2.used() - length(ver, kBranch));
        r.clear();
        ok = validate(ver, ListKind::kBin, b, m, r);
        expect(ver, "branch loop", r, ok, false, Rule::kBranchLoop);
    }
    printf("validator v%u: done\n", ver);
}

} // namespace

int main(int argc, char** argv) {
    uint32_t iterations = 2000;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "-v"))
            verbose = true;
        else
            iterations = static_cast<uint32_t>(strtoul(argv[i], nullptr, 0));
    }
    Rng rng;
    for (uint32_t ver : {42u, 71u}) round_trip(ver, rng, iterations);
    xml_check();
#ifdef CL_MESA_CHECK
    mesa_check(rng, iterations);
#else
    printf("mesa check: SKIP, built without CL_MESA_CHECK\n");
#endif
    for (uint32_t ver : {42u, 71u}) validator(ver);
    if (failures) {
        printf("cl_test: %d FAILURES of %llu checks\n", failures, static_cast<unsigned long long>(checks));
        return 1;
    }
    printf("cl_test: all %llu checks passed\n", static_cast<unsigned long long>(checks));
    return 0;
}
