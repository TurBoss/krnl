// Fixed-function GL draws with native Evergreen vertex and fragment programs.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "program.h"

namespace fb::juniper {

inline bool fixed_draw(FbDev* self, const gpu::pipe::State& st, const gpu::pipe::Draw& draw) {
    auto& d = *static_cast<Device*>(self);
    auto reject = [&](const char* why) { ++d.rejects; return pipe_decline(d, why); };
    if (!d.tested || !st.ff || !d.hw_2d_accel) return reject("Juniper offline");
    const auto& f = *st.ff;
    if (f.fog != abi::PipeFog::kOff || gpu::pipe::color_sum(f)) return reject("fog or secondary");
    if ((f.light_flags & abi::kPipeLtEnable) && !fixed_light_supported(f, st.rs.flags))
        return reject("lighting");
    const auto& color = st.color[0];
    const bool depth = st.ds.depth_test && st.zs.valid();
    if (!plane(d, color, color.pitch, true) || (color.pitch & 255)) return reject("color surface");
    if (depth && !st.zs.driver_zs) return reject("linear depth");
    if (depth && !plane(d, st.zs, color.pitch, true)) return reject("depth size");
    if (depth && (st.zs.width != color.width || st.zs.height != color.height)) return reject("depth surface");
    uint32_t prim, units;
    if (!fixed_vertices(st, draw, d.queue + kVertices / 4, kTextures - kVertices, prim)) return reject("vertex input");
    Commands c{d};
    begin_draw(c);
    const auto base = d.mc + d.boot_offset;
    if (!raster_state(c, st, base + color.mem.vram, base + st.zs.mem.vram,
                      color.width, color.height, color.pitch)) return reject("raster state");
    if (!fixed_textures(c, st, d.queue + kTextures / 4, address(d, kTextures), kHeap - kTextures, units))
        return reject("texture state");
    for (unsigned i = 0; i < units; ++i) {
        for (auto g : f.unit[i].gen) if (g != abi::PipeTexGen::kOff) return reject("texgen");
        for (unsigned j = 0; j < 16; ++j) if (f.unit[i].matrix.m[j] != float(j % 5 == 0)) return reject("texture matrix");
    }
    float mvp[16];
    fixed_mvp(st, mvp);
    fixed_shaders(c, d.queue + kPrograms / 4, address(d, kPrograms), address(d, kVertices), draw.count, mvp, units, f);
    if (st.rs.flags & abi::kPipeRsFlatShade) {
        c.set(0x28644, 0x500);
        c.set(0x286d4, 1);
    }
    fixed_viewport(c, st);
    draw_list(c, draw.count, prim);
    if (!c.finish()) {
        d.tested = false;
        return reject("graphics fence");
    }
    ++d.draws;
    if (units) ++d.sampled;
    if (units == 2) ++d.dual;
    return true;
}

// Clearing via a covering triangle keeps the colour mask, depth tiles and
// window scissor in hardware. A smaller GL window often shares screen pitch.
inline bool clear_fixed(FbDev* self, gpu::pipe::State& st, const gpu::pipe::Clear& clear) {
    auto& d = *static_cast<Device*>(self);
    const auto& col = st.color[0];
    const auto& z = st.zs;
    const bool all = clear.mask & abi::kPipeClearNoMasks;
    const bool color = clear.mask & abi::kPipeClearColor;
    const bool depth = (clear.mask & abi::kPipeClearDepth) && (all || st.ds.depth_write);
    if (!d.tested || !d.hw_2d_accel || (clear.mask & abi::kPipeClearStencil) ||
        !plane(d, col, col.pitch, true) || (col.pitch & 255) ||
        (depth && (!z.driver_zs || !plane(d, z, col.pitch, true) || z.width != col.width || z.height != col.height)))
        return pipe_decline(d, "clear layout");
    if ((!color && !depth) || (st.scissor_en && (!st.scissor.w || !st.scissor.h))) return true;
    static gpu::pipe::State state{};
    state.ncolor = 1;
    state.color[0] = col;
    state.zs = z;
    state.ds.depth_test = state.ds.depth_write = depth;
    state.ds.depth_func = abi::PipeCompare::kAlways;
    state.scissor_en = st.scissor_en;
    state.scissor = st.scissor;
    state.blend[0].color_mask = color ? (all ? 15 : st.blend[0].color_mask) : 0;
    Commands c{d};
    begin_draw(c);
    const auto base = d.mc + d.boot_offset;
    if (!raster_state(c, state, base + col.mem.vram, base + z.mem.vram, col.width, col.height, col.pitch))
        return pipe_decline(d, "clear state");
    auto* p = d.queue + kPrograms / 4;
    triangle_shaders(c, p, address(d, kPrograms));
    for (unsigned i = 0; i < 3; ++i) {
        p[128 + 4*i] = abi::cpu_to_le32(gpu::fmath::bits(i == 1 ? 2.0f * col.width : 0.0f));
        p[129 + 4*i] = abi::cpu_to_le32(gpu::fmath::bits(i == 2 ? 2.0f * col.height : 0.0f));
        p[130 + 4*i] = abi::cpu_to_le32(gpu::fmath::bits(clear.depth));
    }
    for (unsigned i = 0; i < 4; ++i) p[192 + i] = abi::cpu_to_le32(gpu::fmath::bits(clear.color[i]));
    draw_list(c, 3);
    if (!c.finish()) {
        d.tested = false;
        return false;
    }
    ++d.clears;
    return true;
}

inline void enable_fixed(Device& d) {
    d.hw_3d_accel = true;
    d.hw_depth24 = true;
    d.draw_fixed = fixed_draw;
    d.pipe_clear = clear_fixed;
    d.pipe_blit = [](FbDev* fb, const Surface& dst, const gpu::pipe::Rect& dr,
                     const Surface& src, const gpu::pipe::Rect& sr, abi::PipeFilter filter, bool mx, bool my) {
        if (mx || dst.fmt != src.fmt ||
            (dst.fmt != Fmt::kB8G8R8A8Unorm && dst.fmt != Fmt::kR8G8B8A8Unorm) ||
            !dst.pitch || !src.pitch || dst.tiling || src.tiling) return pipe_decline(*fb, "nonlinear blit");
        if (dr.w != sr.w || dr.h != sr.h) {
            if (my || dr.x || dr.y || sr.x || sr.y || dr.w != dst.width || dr.h != dst.height ||
                sr.w != src.width || sr.h != src.height) return pipe_decline(*fb, "partial scale");
            return scale_level(*static_cast<Device*>(fb), dst, src, filter);
        }
        const Area s{src.mem.vram, src.pitch, sr.x, sr.y};
        return transfer(fb, {dst.mem.vram, dst.pitch, dr.x, dr.y}, &s, dr.w, dr.h, 0, my);
    };
    d.pipe_tex_row_align = 256;
    d.target_row_align = 8; // CB writes complete tile rows even with a shorter viewport.
    d.pipe_cpu_upload = true;
    d.pipe_zs_size = [](FbDev*, Fmt fmt, uint32_t w, uint32_t h, uint32_t) -> uint64_t {
        if (fmt != Fmt::kZ24UnormS8Uint && fmt != Fmt::kZ16Unorm && fmt != Fmt::kZ32Float) return 0;
        return uint64_t{(w + 63) & ~63u} * ((h + 7) & ~7u) * 4;
    };
    d.pipe_caps = [](FbDev*, abi::PipeCaps& c) {
        c.level = uint32_t(abi::PipeLevel::kFixed);
        c.features = abi::kPipeFeatHw | abi::kPipeFeatNpot;
        c.max_tex_size = 2048;
        c.max_fs_units = 2;
        c.max_targets = 1;
        c.max_attribs = gpu::pipe::kMaxAttribs;
        c.max_point_size = c.max_line_width = 0x3f800000;
        c.max_aniso = 1;
        c.env_ops = 0x3f;
        c.blend_src = 0x7fff;
        c.blend_dst = 0x3fff;
        c.blend_eqs = 31;
        c.tex_wraps = 0x3f;
        c.fixed_flags = abi::kPipeFixedColorMask;
        c.target_align = 64;
    };
    d.pipe_fmt_caps = [](FbDev*, Fmt f) -> uint32_t {
        uint32_t flags = gpu::pipe::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u;
        if (f == Fmt::kB8G8R8A8Unorm || f == Fmt::kR8G8B8A8Unorm)
            flags |= abi::kFmtCapFilter | abi::kFmtCapRender | abi::kFmtCapBlend;
        if (f == Fmt::kX8B8G8R8Unorm) flags |= abi::kFmtCapFilter | abi::kFmtCapTexture; // sampled only (fixed_texture.h)
        if (f == Fmt::kZ16Unorm || f == Fmt::kZ24UnormS8Uint || f == Fmt::kZ32Float) flags |= abi::kFmtCapRender;
        return flags;
    };
}

inline bool graphics_control(FbDev* fb, const char* key, size_t len, uint32_t value) {
    auto& d = *static_cast<Device*>(fb);
    if (!d.hw_2d_accel || value != 1) return false;
    if (len == 6 && !__builtin_memcmp(key, "gfx_cp", 6) && !d.graphics) return start_cp(d);
    // Choose one interface per boot, before creating any GL clients.
    if (len == 3 && !__builtin_memcmp(key, "gl3", 3) && d.tested && !d.draw_fixed && !d.pipe_draw) {
        enable_fixed(d);
        enable_programs(d);
        return true;
    }
    if (len == 5 && !__builtin_memcmp(key, "fixed", 5) && d.tested && !d.pipe_draw) {
        enable_fixed(d);
        return true;
    }
    if (len != 8 || __builtin_memcmp(key, "triangle", 8)) return false;
    if (!d.graphics && !start_cp(d)) return false;
    if (!d.cp_seq || d.cp_tail != mmio_r32(d.mmio, kRptr) || (mmio_r32(d.mmio, kMe) & kHalt)) return false;
    return triangle_test(d);
}

inline void attach_graphics(Device& d, const abi::PciBar& bar) {
    constexpr uint32_t end = 256u << 20;
    if (bar.map_size < end || bar.va > UINTPTR_MAX - end || !usr::cmdline_has(*d.io, "juniper.gfx=1")) return;
    const auto loc = mmio_r32(d.mmio, 0x2024);
    if (loc == UINT32_MAX || d.mc + end > (uint64_t{(loc >> 16) + 1} << 24)) return;
    d.vram_heap_start = kScratch + kHeap - d.boot_offset;
    d.vram_bytes = end - d.boot_offset;
    d.hw_set = graphics_control;
    d.hw_stop = [](FbDev* fb) {
        auto& dev = *static_cast<Device*>(fb);
        if (dev.cp_seq) {
            mmio_w32(dev.mmio, kMe, kHalt);
            (void)mmio_r32(dev.mmio, kMe);
            dev.tested = false;
        }
        stop(fb);
    };
}

} // namespace fb::juniper
