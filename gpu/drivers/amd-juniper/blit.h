// Reduce linear texture levels with the Evergreen bilinear sampler.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "graphics.h"
#include "fixed_shaders.h"
#include "fixed_vertices.h"
#include "fixed_texture.h"
#include "raster_state.h"

namespace fb::juniper {

constexpr uint32_t kVertices = 1u << 20, kTextures = 8u << 20, kHeap = 16u << 20;
using gpu::pipe::Surface;
using Fmt = abi::PipeFmt;

inline bool plane(const Device& d, const Surface& s, uint32_t pitch, bool tiled_height) {
    if (!s.valid() || s.layers != 1 || s.samples != 1 || s.tiling || (s.mem.vram & 255) ||
        !s.height || s.height > 16384 || !s.width || s.width > pitch / 4 || (pitch & 255)) return false;
    const uint64_t end = s.mem.vram >= d.vram_heap_start ? d.vram_bytes : d.fb_bytes;
    const uint32_t rows = tiled_height ? (s.height + 7) & ~7u : s.height;
    return s.mem.vram < end && s.mem.size <= end - s.mem.vram && uint64_t{pitch} * rows <= s.mem.size;
}

inline bool scale_level(Device& d, const Surface& dst, const Surface& src, abi::PipeFilter filter) {
    if (!d.tested || !d.hw_2d_accel || !plane(d, dst, dst.pitch, false) || !plane(d, src, src.pitch, false) ||
        dst.mem.vram < d.vram_heap_start || src.mem.vram < d.vram_heap_start ||
        src.pitch != ((src.width + 63) & ~63u) * 4 || dst.pitch > 65536 ||
        (src.mem.vram < dst.mem.vram + dst.mem.size && dst.mem.vram < src.mem.vram + src.mem.size))
        return pipe_decline(d, "level layout");
    // Short levels do not own the full last tile row. Render these in the
    // private area and copy only the logical rows to the destination.
    const bool stage = !plane(d, dst, dst.pitch, true);
    if (stage && (uint64_t{dst.pitch} * ((dst.height + 7) & ~7u) > kHeap - kTextures ||
                  dst.height > (kRingWords - 32) / 5)) return pipe_decline(d, "level size");
    static gpu::pipe::State st{};
    static gpu::pipe::Fixed f{};
    st.ff = &f;
    st.ncolor = 1;
    st.color[0] = dst;
    st.vp = {0, 0, float(dst.width), float(dst.height)};
    f.unit[0].flags = abi::kPipeEnvEnable;
    f.unit[0].env.operand_a[0] = uint32_t(abi::PipeEnvOperand::kAlpha);
    auto& b = st.tex[1][0];
    b.tex.mem = src.mem;
    b.tex.fmt = src.fmt;
    b.tex.width = src.width;
    b.tex.height = src.height;
    b.tex.pitch = src.pitch;
    b.samp.min = b.samp.mag = filter;
    b.samp.mip = abi::PipeMipFilter::kNone;
    b.samp.wrap[0] = b.samp.wrap[1] = abi::PipeWrap::kClampToEdge;
    auto* v = d.queue + kVertices / 4;
    for (unsigned i = 0; i < 3; ++i) {
        const float x = i == 1 ? 2 : 0, y = i == 2 ? 2 : 0;
        const float vertex[] = {2*x-1, 2*y-1, 0, 1, 1, 1, 1, 1, x, y, 0, 0};
        for (float a : vertex) *v++ = abi::cpu_to_le32(gpu::fmath::bits(a));
    }
    Commands c{d};
    begin_draw(c);
    const uint64_t dst_mc = d.mc + d.boot_offset + dst.mem.vram;
    const uint64_t target = stage ? address(d, kTextures) : dst_mc;
    uint32_t units;
    if (!raster_state(c, st, target, 0, dst.width, dst.height, dst.pitch) ||
        !fixed_textures(c, st, nullptr, 0, 0, units)) return pipe_decline(d, "level state");
    fixed_shaders(c, d.queue + kPrograms / 4, address(d, kPrograms), address(d, kVertices), 3, f.projection.m, units, f);
    fixed_viewport(c, st);
    draw_list(c, 3);
    if (!c.finish()) {
        d.tested = false;
        return pipe_decline(d, "level fence");
    }
    if (stage) {
        for (uint32_t y = 0; y < dst.height; ++y)
            packet(d, dst_mc + y * dst.pitch, target + y * dst.pitch, dst.width, 0, true);
        if (!submit(d)) return pipe_decline(d, "level DMA");
    }
    ++d.scaled;
    return true;
}

} // namespace fb::juniper
