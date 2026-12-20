// Evergreen raster attachments and per-fragment operations. See Mesa r600
// evergreen_state.c and AddrLib's ComputePixelIndexWithinMicroTile.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "core/pipe.h"
#include "state.h"

namespace fb::juniper {

// Z32_FLOAT, ARRAY_1D_TILED_THIN1. Each row of tiles covers eight scanlines.
// Inside one 256-byte tile the x and y bits alternate, x first. A uniform
// clear may fill the entire padded allocation linearly with the float bits.
constexpr uint32_t depth_offset(uint32_t x, uint32_t y, uint32_t pitch_bytes) {
    auto spread = [](uint32_t v) { return (v & 1) | ((v & 2) << 1) | ((v & 4) << 2); };
    return (y & ~7u) * pitch_bytes + (x >> 3) * 256 + 4 * (spread(x) | (spread(y) << 1));
}

inline bool blend_control(const gpu::pipe::Blend& b, uint32_t& control) {
    if (b.logic || b.dual_source()) return false;
    control = 0;
    if (!b.enable) return true;
    // Indexed in PipeBlendFactor and PipeBlendEq order.
    constexpr uint8_t factor[] = {0, 1, 2, 3, 8, 9, 4, 5, 6, 7, 13, 14, 19, 20, 10};
    constexpr uint8_t equation[] = {0, 1, 4, 2, 3};
    auto channel = [&](abi::PipeBlendFactor src, abi::PipeBlendFactor dst, abi::PipeBlendEq eq, unsigned shift) {
        if (uint32_t(src) >= sizeof(factor) || uint32_t(dst) >= sizeof(factor) || uint32_t(eq) >= sizeof(equation))
            return false;
        const bool extremum = eq == abi::PipeBlendEq::kMin || eq == abi::PipeBlendEq::kMax;
        const uint32_t a = extremum ? 1 : factor[uint32_t(src)];
        const uint32_t d = extremum ? 1 : factor[uint32_t(dst)];
        control |= (a | (uint32_t(equation[uint32_t(eq)]) << 5) | (d << 8)) << shift;
        return true;
    };
    control = (1u << 30) | (1u << 29); // blend enabled, independent alpha equation
    return channel(b.src_rgb, b.dst_rgb, b.eq_rgb, 0) && channel(b.src_a, b.dst_a, b.eq_a, 16);
}

// The caller owns two disjoint 256-byte aligned planes of pitch_bytes times
// height rounded up to eight rows. Depth is optional, always staged as Z32F.
// origin is the top-left of the staged box in framebuffer coordinates.
template<class Cmd>
bool raster_state(Cmd& c, const gpu::pipe::State& st, uint64_t color_mc, uint64_t depth_mc,
                  uint32_t width, uint32_t height, uint32_t pitch_bytes, uint32_t origin_x = 0, uint32_t origin_y = 0, bool continuation = false) {
    const bool z = st.ds.depth_test && st.zs.valid();
    const auto& color = st.color[0];
    const bool bgra = color.fmt == abi::PipeFmt::kB8G8R8A8Unorm;
    const auto alpha = st.ff ? st.ff->alpha_func : abi::PipeCompare::kAlways;
    const bool test = alpha != abi::PipeCompare::kAlways;
    uint32_t blend;
    if (st.ncolor != 1 || (!bgra && color.fmt != abi::PipeFmt::kR8G8B8A8Unorm) ||
        color.samples != 1 || (z && st.zs.samples != 1) || !(st.ms.mask & 1) || st.ms.alpha_to_coverage ||
        st.ms.alpha_to_one || st.ds.stencil || st.ds.bounds || st.views != 1 || uint32_t(alpha) > 7 ||
        uint32_t(st.ds.depth_func) > 7 || !blend_control(st.blend[0], blend)) return false;
    if (!width || !height || height > 16384 || pitch_bytes > 65536 || (pitch_bytes & 255) ||
        width > pitch_bytes / 4) return false;
    const uint32_t tiles_x = pitch_bytes / 32, tiles_y = (height + 7) / 8;
    const uint64_t bytes = uint64_t{tiles_x} * tiles_y * 256;
    constexpr uint64_t limit = uint64_t{1} << 40;
    if ((color_mc & 255) || color_mc > limit - bytes ||
        (z && ((depth_mc & 255) || depth_mc > limit - bytes ||
               (depth_mc < color_mc + bytes && color_mc < depth_mc + bytes)))) return false;

    uint32_t x0 = 0, y0 = 0, x1 = width, y1 = height;
    if (st.scissor_en) {
        auto local = [](uint64_t v, uint32_t origin, uint32_t span) -> uint32_t {
            return v <= origin ? 0 : v - origin < span ? uint32_t(v - origin) : span;
        };
        const auto& r = st.scissor;
        x0 = local(r.x, origin_x, width);
        y0 = local(r.y, origin_y, height);
        x1 = local(uint64_t{r.x} + r.w, origin_x, width);
        y1 = local(uint64_t{r.y} + r.h, origin_y, height);
        if (x0 >= x1 || y0 >= y1) return false;
    }

    if (!continuation) {
        triangle_state(c, color_mc);
    } else {
        // Same targets and immutable SQ setup throughout a programmable
        // batch. Undo state left behind by depth and discard shaders.
        c.set(0x2800c, 0x2a);
        c.set(0x2880c, 1 << 4);
        if (!z) c.set(0x28800, 0);
    }
    const uint32_t br = width | (height << 16);
    c.set(0x28034, br); // screen
    c.set(0x28208, br); // window
    c.set(0x28254, br); // viewport
    c.set(0x28240, 0x80000000u | x0 | (y0 << 16)); // generic scissor
    c.set(0x28244, x1 | (y1 << 16));
    c.set(0x28818, 0x700); // pretransformed XYZ, reciprocal W

    c.set(0x28c64, tiles_x - 1);
    c.set(0x28c68, tiles_x * tiles_y - 1);
    c.set(0x28c70, (0x1a << 2) | (1 << 8) | (uint32_t(bgra) << 15) | (1 << 19) | (3 << 27));
    c.set(0x28c78, (width - 1) | ((height - 1) << 16));
    c.set(0x28238, st.blend[0].color_mask & 15);
    c.set(0x28780, blend);
    if (blend) {
        for (unsigned i = 0; i < 4; ++i) c.set(0x28414 + i * 4, __builtin_bit_cast(uint32_t, st.blend_color[i]));
    }

    if (z) {
        const uint32_t base = uint32_t(depth_mc >> 8);
        c.set(0x28abc, 0); // no HTILE
        c.set(0x28040, 3 | (2 << 4) | (2 << 8)); // 1D thin, float depth, 256-byte split
        c.set(0x28048, base); // DB_Z_READ_BASE
        c.set(0x28050, base); // DB_Z_WRITE_BASE
        c.set(0x28058, (tiles_x - 1) | ((tiles_y - 1) << 11));
        c.set(0x2805c, tiles_x * tiles_y - 1);
        c.set(0x28800, 2 | (uint32_t(st.ds.depth_write) << 2) | (uint32_t(st.ds.depth_func) << 4));
    }
    if (test) {
        // Force late Z so alpha-rejected fragments cannot change the depth plane.
        c.set(0x2800c, 0x2a | (1 << 6)); // DB_RENDER_OVERRIDE, FORCE_SHADER_Z_ORDER
        c.set(0x2880c, 0); // DB_SHADER_CONTROL, LATE_Z
        c.set(0x28438, __builtin_bit_cast(uint32_t, st.ff->alpha_ref));
        c.set(0x28410, 8 | uint32_t(alpha));
    }
    return true;
}

} // namespace fb::juniper
