// Evergreen fixed-function 2D texture resources and samplers.
// Layout references: libdrm radeon_surface.c, xf86-video-ati evergreen_accel.c.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "core/pipe.h"
#include "dma.h"
#include "texture_cache.h"

namespace fb::juniper {

inline bool fixed_combiner(const abi::PipeTexEnv& e, unsigned unit) {
    if (e.shift_a > 2 || e.shift_rgb > 2) return false;
    for (unsigned a = 0; a < 2; ++a) {
        const auto op = abi::PipeEnvOp(a ? e.op_a : e.op_rgb);
        if (op > abi::PipeEnvOp::kSubtract) return false;
        const unsigned n = op == abi::PipeEnvOp::kReplace ? 1 : op == abi::PipeEnvOp::kInterpolate ? 3 : 2;
        for (unsigned i = 0; i < n; ++i) {
            const auto src = (a ? e.src_a : e.src_rgb)[i];
            const auto operand = (a ? e.operand_a : e.operand_rgb)[i];
            if (src > uint32_t(abi::PipeEnvSrc::kPrevious) && src != uint32_t(abi::PipeEnvSrc::kTexture0) + unit)
                return false;
            if (operand > 3 || (a && operand < 2)) return false;
        }
    }
    return true;
}

inline bool fixed_sampler(const gpu::pipe::Sampler& s, uint32_t last, uint32_t* words) {
    using Wrap = abi::PipeWrap;
    if (s.compare != abi::kPipeNone || s.max_aniso > 1 || s.unnormalized) return false;
    const bool point = s.mag == abi::PipeFilter::kNearest && s.min == abi::PipeFilter::kNearest;
    uint32_t mode = 0;
    bool border = false;
    for (unsigned i = 0; i < 2; ++i) {
        unsigned clamp;
        switch (s.wrap[i]) {
        case Wrap::kRepeat: clamp = 0; break;
        case Wrap::kMirroredRepeat: clamp = 1; break;
        case Wrap::kClampToEdge: clamp = 2; break;
        case Wrap::kMirrorClampToEdge: clamp = 3; break;
        case Wrap::kClamp: clamp = point ? 2 : 4; break;
        case Wrap::kClampToBorder: clamp = 6; break;
        default: return false;
        }
        border |= clamp >= 4;
        mode |= clamp << (3 * i);
    }
    if (border) {
        if (s.border[0] != s.border[1] || s.border[0] != s.border[2]) return false;
        if (s.border[3] == 1 && s.border[0] == 1) mode |= 2u << 20;
        else if (s.border[3] == 1 && s.border[0] == 0) mode |= 1u << 20;
        else if (s.border[3] != 0 || s.border[0] != 0) return false;
    }
    auto lod = [last](float x) {
        return !(x > 0) ? 0u : x >= float(last) ? last << 8 : uint32_t(x * 256.0f);
    };
    const float bias = s.lod_bias;
    if (!(bias >= -32 && bias < 32)) return false;
    words[0] = mode | (uint32_t(s.mag) << 9) | (uint32_t(s.min) << 11) | (last ? uint32_t(s.mip) << 15 : 0);
    words[1] = lod(s.min_lod) | (lod(s.max_lod) << 12);
    words[2] = (uint32_t(int32_t(bias * 256.0f)) & 0x3fff) | (point ? 1u << 20 : 0);
    return true;
}

// Keep mip copies private until the whole draw has validated or the DMA
// ring fills. Discard an unposted suffix on a failed texture validation.
struct TextureCopies {
    Device& d;
    uint32_t start = d.tail;
    uint32_t rows = 0;
    static constexpr uint32_t limit = (kRingWords - 32) / 5;

    ~TextureCopies() { if (rows) d.tail = start; }
    bool finish() {
        if (!rows) return true;
        rows = 0;
        if (!submit(d)) return false;
        start = d.tail;
        return true;
    }
};

// Level zero and the rest of the mip chain have independent base addresses.
// Evergreen LINEAR_ALIGNED uses 64-pixel rows and power-of-two storage for
// dimensions below level zero. Each chain must be contiguous in GPU memory.
template<class Cmd>
inline bool fixed_textures(Cmd& c, const gpu::pipe::State& st, volatile uint32_t* scratch,
                           uint64_t scratch_mc, uint32_t bytes, uint32_t& units, bool programmable_path = false,
                           uint32_t* used = nullptr, TextureCache* cache = nullptr) {
    using F = abi::PipeFmt;
    TextureCopies copies{c.d};
    if (cache) cache->begin();
    units = 0;
    if ((!st.ff && !programmable_path) || (scratch_mc & 255) || scratch_mc >= (1ull << 40) || bytes > (1ull << 40) - scratch_mc) return false;
    for (unsigned u = 0; u < (programmable_path ? gpu::pipe::kMaxUnits : abi::kPipeFixedUnits); ++u) {
        const auto& b = st.tex[1][u];
        if (programmable_path) {
            if (!b.bound()) continue;
            if (u >= 8) return false;
        } else {
            const auto& env = st.ff->unit[u];
            if (!(env.flags & abi::kPipeEnvEnable)) continue;
            if (u != units || u >= 2 || !fixed_combiner(env.env, u)) return false;
        }
        const auto& t = b.tex;
        if ((t.fmt != F::kR8G8B8A8Unorm && t.fmt != F::kB8G8R8A8Unorm && t.fmt != F::kX8B8G8R8Unorm) ||
            t.target != abi::PipeTexTarget::k2D || t.depth != 1 || t.samples != 1 || t.first_layer ||
            t.driver_layout || t.tiling || t.driver_zs || !t.width || !t.height || t.width > 16384 ||
            t.height > 16384 || t.levels > 15 || t.base_level >= t.levels || t.max_level < t.base_level ||
            t.mem.vram > c.d.vram_bytes || t.mem.size > c.d.vram_bytes - t.mem.vram || (t.mem.vram & 3)) return false;
        uint32_t end = t.max_level < t.levels ? t.max_level : t.levels - 1;
        if (b.samp.mip == abi::PipeMipFilter::kNone) end = t.base_level;
        const uint32_t last = end - t.base_level;
        uint32_t sampler[3];
        if (!fixed_sampler(b.samp, last, sampler)) return false;
        uint32_t swizzle = 0;
        for (unsigned i = 0; i < 4; ++i) {
            unsigned sel = t.swizzle[i];
            if (sel > abi::kPipeSwz1) return false;
            if (t.fmt == F::kB8G8R8A8Unorm && (sel == 0 || sel == 2)) sel ^= 2;
            constexpr unsigned kXbgr[4] = {3, 2, 1, 5}; // bytes X, B, G, R of FMT_8_8_8_8: R G B from W Z Y, alpha SEL_1
            if (t.fmt == F::kX8B8G8R8Unorm && sel <= 3) sel = kXbgr[sel];
            swizzle |= sel << (16 + i * 3);
        }
        const unsigned width = (t.width >> t.base_level) ? t.width >> t.base_level : 1;
        const unsigned height = (t.height >> t.base_level) ? t.height >> t.base_level : 1;
        const unsigned pitch = (width + 63) & ~63u;
        const auto* cached = cache ? cache->find(t, end) : nullptr;
        const uint64_t before = scratch_mc;
        uint64_t base = 0, mip = 0;
        // With 256-byte linear rows a power-of-two texture already has
        // the Evergreen mip layout, including levels narrower than 64 pixels.
        const bool native_mips = t.row_align == 256 && !(t.width & (t.width - 1)) &&
                                 !(t.height & (t.height - 1)) &&
                                 !((c.d.mc + c.d.boot_offset + t.mem.vram) & 255);
        if (cached) {
            base = cached->base;
            mip = cached->mip;
        }
        for (unsigned l = t.base_level; !cached && l <= end; ++l) {
            const unsigned w = (t.width >> l) ? (t.width >> l) : 1;
            const unsigned h = (t.height >> l) ? (t.height >> l) : 1;
            const uint64_t off = gpu::pipe::linear_offset(t, l, 0);
            const uint32_t stride = gpu::pipe::linear_pitch(t, l);
            if (stride < w * 4 || ((off | stride) & 3) || off > t.mem.size ||
                uint64_t{h - 1} * stride + w * 4 > t.mem.size - off) return false;
            const uint64_t src = t.mem.vram + off;
            auto padded = [](unsigned n) { return n <= 1 ? 1u : 1u << (32 - __builtin_clz(n - 1)); };
            const bool first = l == t.base_level;
            const unsigned row = ((first ? w : padded(w)) + 63) & ~63u;
            const unsigned size = 4 * row * (first ? h : padded(h));
            if (first) {
                base = c.d.mc + c.d.boot_offset + src;
                if (!(base & 255) && stride == row * 4 && size <= t.mem.size - off) continue;
                base = scratch_mc;
            } else if (native_mips) {
                if (l == t.base_level + 1) mip = c.d.mc + c.d.boot_offset + src;
                continue;
            } else if (l == t.base_level + 1) {
                mip = scratch_mc;
            }
            if (!scratch || size > bytes) return false;
            // Repack NPOT mip rows with DMA, avoiding uncached CPU reads of VRAM.
            if (h > copies.limit || t.mem.vram < c.d.vram_heap_start) return false;
            if (copies.rows + h > copies.limit && !copies.finish()) return false;
            for (unsigned y = 0; y < h; ++y)
                packet(c.d, scratch_mc + y * row * 4, c.d.mc + c.d.boot_offset + src + y * stride, w, 0, true);
            copies.rows += h;
            if (!programmable_path && !copies.finish()) return false;
            scratch += size / 4;
            scratch_mc += size;
            bytes -= size;
            if (used) *used += size;
        }
        if (cache && scratch_mc != before) cache->remember(t, end, base, mip);
        const uint32_t desc[8] = {
            1u | ((pitch / 8 - 1) << 6) | ((width - 1) << 18),
            (height - 1) | (1u << 28), uint32_t(base >> 8), uint32_t((last ? mip : base) >> 8),
            swizzle, last, 4u << 29, (2u << 30) | 26u, // VALID_TEXTURE, FMT_8_8_8_8
        };
        c.resource(u, desc);
        c.packet(0x6e, 4);
        c.emit(u * 3);
        for (uint32_t word : sampler) c.emit(word);
        ++units;
    }
    return copies.finish();
}

} // namespace fb::juniper
