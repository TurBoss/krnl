// Reusable PowerVR SGX535 gpu::pipe Hardware 3D Rasterization Backend Implementation
// Completely bus- and display-agnostic (shared across Intel Poulsbo, ARM, and MIPS SGX boards).
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/pvr-sgx/pipe.h"
#include "core/shader/fmath.h"
#include "core/shader/simple_fragment.h"
#include "core/util/sw_pipe.h"
#include "drivers/common/raster.h"

namespace pvr::sgx {
namespace {

namespace P = gpu::pipe;
namespace S = gpu::shader;
using Result = fb::FbDev::RasterResult;

Pipe* g_active_pipe = nullptr;

inline bool same_surface(const P::Surface& a, const P::Surface& b) {
    return a.valid() && b.valid() &&
           a.mem.vram == b.mem.vram && a.width == b.width &&
           a.height == b.height && a.pitch == b.pitch && a.fmt == b.fmt;
}

inline bool overlaps_mem(const P::Mem& m, uintptr_t start, uint64_t bytes) {
    if (!m.size || !bytes) return false;
    return m.vram < start + bytes && start < m.vram + m.size;
}

inline uint8_t map_blend_factor(abi::PipeBlendFactor f, bool& ok) {
    switch (f) {
        case abi::PipeBlendFactor::kOne:            return kBfOne;
        case abi::PipeBlendFactor::kZero:           return kBfZero;
        case abi::PipeBlendFactor::kSrcColor:       return kBfSrcColor;
        case abi::PipeBlendFactor::kOneMinusSrcColor:   return kBfInvSrcColor;
        case abi::PipeBlendFactor::kSrcAlpha:           return kBfSrcAlpha;
        case abi::PipeBlendFactor::kOneMinusSrcAlpha:   return kBfInvSrcAlpha;
        case abi::PipeBlendFactor::kDstAlpha:           return kBfDstAlpha;
        case abi::PipeBlendFactor::kOneMinusDstAlpha:   return kBfInvDstAlpha;
        case abi::PipeBlendFactor::kDstColor:           return kBfDstColor;
        case abi::PipeBlendFactor::kOneMinusDstColor:   return kBfInvDstColor;
        case abi::PipeBlendFactor::kSrcAlphaSaturate:   return kBfSrcAlphaSat;
        case abi::PipeBlendFactor::kConstColor:         return kBfConstColor;
        case abi::PipeBlendFactor::kOneMinusConstColor: return kBfInvConstColor;
        case abi::PipeBlendFactor::kConstAlpha:         return kBfConstAlpha;
        case abi::PipeBlendFactor::kOneMinusConstAlpha: return kBfInvConstAlpha;
        default: ok = false; return kBfOne;
    }
}

inline uint8_t map_blend_eq(abi::PipeBlendEq eq, bool& ok) {
    switch (eq) {
        case abi::PipeBlendEq::kAdd:             return kBeAdd;
        case abi::PipeBlendEq::kSubtract:        return kBeSub;
        case abi::PipeBlendEq::kReverseSubtract: return kBeRevSub;
        case abi::PipeBlendEq::kMin:             return kBeMin;
        case abi::PipeBlendEq::kMax:             return kBeMax;
        default: ok = false; return kBeAdd;
    }
}

inline bool translate_blend(const P::Blend& b, BlendDesc& out) {
    if (b.logic || b.dual_source()) return false;
    out = {};
    out.enable = b.enable;
    out.mask   = b.color_mask & 0xFu;
    if (!b.enable) return true;
    bool ok = true;
    out.rgb_src    = map_blend_factor(b.src_rgb, ok);
    out.rgb_dst    = map_blend_factor(b.dst_rgb, ok);
    out.alpha_src  = map_blend_factor(b.src_a, ok);
    out.alpha_dst  = map_blend_factor(b.dst_a, ok);
    out.rgb_func   = map_blend_eq(b.eq_rgb, ok);
    out.alpha_func = map_blend_eq(b.eq_a, ok);
    return ok;
}

inline uint32_t map_stencil_op(abi::PipeStencilOp op) {
    // Gallium order (expected by state.h::isp_stencil_hw_op):
    // 0=KEEP, 1=ZERO, 2=REPLACE, 3=INCR_SAT, 4=DECR_SAT, 5=INCR_WRAP, 6=DECR_WRAP, 7=INVERT.
    switch (op) {
        case abi::PipeStencilOp::kKeep:     return 0u;
        case abi::PipeStencilOp::kZero:     return 1u;
        case abi::PipeStencilOp::kReplace:  return 2u;
        case abi::PipeStencilOp::kIncrSat:  return 3u;
        case abi::PipeStencilOp::kDecrSat:  return 4u;
        case abi::PipeStencilOp::kIncrWrap: return 5u;
        case abi::PipeStencilOp::kDecrWrap: return 6u;
        case abi::PipeStencilOp::kInvert:   return 7u;
        default:                            return 0u;
    }
}

inline uint32_t map_compare(abi::PipeCompare c) {
    switch (c) {
        case abi::PipeCompare::kNever:        return 0u;
        case abi::PipeCompare::kLess:         return 1u;
        case abi::PipeCompare::kEqual:        return 2u;
        case abi::PipeCompare::kLessEqual:    return 3u;
        case abi::PipeCompare::kGreater:      return 4u;
        case abi::PipeCompare::kNotEqual:     return 5u;
        case abi::PipeCompare::kGreaterEqual: return 6u;
        case abi::PipeCompare::kAlways:       return 7u;
        default:                              return 7u;
    }
}

inline uint32_t map_wrap(abi::PipeWrap w, bool& ok) {
    switch (w) {
        case abi::PipeWrap::kRepeat:       return kWrapRepeat;
        case abi::PipeWrap::kClampToEdge:  return kWrapClamp;
        case abi::PipeWrap::kMirroredRepeat: return kWrapMirror;
        default: ok = false; return kWrapClamp;
    }
}

inline uint32_t map_tex_fmt(abi::PipeFmt f, bool& ok) {
    switch (f) {
        case abi::PipeFmt::kB8G8R8A8Unorm:
        case abi::PipeFmt::kB8G8R8A8Srgb:  return kFmt8888;
        case abi::PipeFmt::kR8G8B8A8Unorm:
        case abi::PipeFmt::kR8G8B8A8Srgb:  return kFmtBgr8888;
        case abi::PipeFmt::kB5G6R5Unorm:   return kFmt565;
        case abi::PipeFmt::kB4G4R4A4Unorm: return kFmt4444;
        case abi::PipeFmt::kB5G5R5A1Unorm: return kFmt1555;
        case abi::PipeFmt::kR8Unorm:       return kFmtA8;
        default: ok = false; return kFmt8888;
    }
}

inline bool is_srgb_fmt(abi::PipeFmt f) {
    return f == abi::PipeFmt::kB8G8R8A8Srgb || f == abi::PipeFmt::kR8G8B8A8Srgb;
}

inline bool is_bc_fmt(abi::PipeFmt f) {
    return f == abi::PipeFmt::kBc1Unorm || f == abi::PipeFmt::kBc2Unorm || f == abi::PipeFmt::kBc3Unorm;
}

inline bool can_unpack_rgba8(abi::PipeFmt f) {
    switch (f) {
        case abi::PipeFmt::kB8G8R8A8Unorm:
        case abi::PipeFmt::kB8G8R8A8Srgb:
        case abi::PipeFmt::kR8G8B8A8Unorm:
        case abi::PipeFmt::kR8G8B8A8Srgb:
        case abi::PipeFmt::kB5G6R5Unorm:
        case abi::PipeFmt::kB4G4R4A4Unorm:
        case abi::PipeFmt::kB5G5R5A1Unorm:
        case abi::PipeFmt::kR8Unorm:
        case abi::PipeFmt::kR8G8Unorm:
        case abi::PipeFmt::kBc1Unorm:
        case abi::PipeFmt::kBc2Unorm:
        case abi::PipeFmt::kBc3Unorm:
            return true;
        default:
            return false;
    }
}

inline uint8_t apply_swz_byte(const uint8_t rgba[4], uint8_t sw) {
    switch (sw) {
        case abi::kPipeSwzR: return rgba[0];
        case abi::kPipeSwzG: return rgba[1];
        case abi::kPipeSwzB: return rgba[2];
        case abi::kPipeSwzA: return rgba[3];
        case abi::kPipeSwz0: return 0u;
        case abi::kPipeSwz1: return 255u;
        default:             return rgba[0];
    }
}

inline void unpack_pixel_rgba8(abi::PipeFmt f, const uint8_t* p, uint8_t out[4]) {
    switch (f) {
        case abi::PipeFmt::kB8G8R8A8Unorm:
        case abi::PipeFmt::kB8G8R8A8Srgb:
            out[0] = p[2]; out[1] = p[1]; out[2] = p[0]; out[3] = p[3]; return;
        case abi::PipeFmt::kR8G8B8A8Unorm:
        case abi::PipeFmt::kR8G8B8A8Srgb:
            out[0] = p[0]; out[1] = p[1]; out[2] = p[2]; out[3] = p[3]; return;
        case abi::PipeFmt::kB5G6R5Unorm: {
            const uint16_t v = static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
            const uint32_t r = (v >> 11) & 31u, g = (v >> 5) & 63u, b = v & 31u;
            out[0] = static_cast<uint8_t>((r << 3) | (r >> 2));
            out[1] = static_cast<uint8_t>((g << 2) | (g >> 4));
            out[2] = static_cast<uint8_t>((b << 3) | (b >> 2));
            out[3] = 255u;
            return;
        }
        case abi::PipeFmt::kB4G4R4A4Unorm: {
            const uint16_t v = static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
            out[0] = static_cast<uint8_t>(((v >> 8) & 15u) * 17u);
            out[1] = static_cast<uint8_t>(((v >> 4) & 15u) * 17u);
            out[2] = static_cast<uint8_t>((v & 15u) * 17u);
            out[3] = static_cast<uint8_t>(((v >> 12) & 15u) * 17u);
            return;
        }
        case abi::PipeFmt::kB5G5R5A1Unorm: {
            const uint16_t v = static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
            const uint32_t r = (v >> 10) & 31u, g = (v >> 5) & 31u, b = v & 31u;
            out[0] = static_cast<uint8_t>((r << 3) | (r >> 2));
            out[1] = static_cast<uint8_t>((g << 3) | (g >> 2));
            out[2] = static_cast<uint8_t>((b << 3) | (b >> 2));
            out[3] = (v & 0x8000u) ? 255u : 0u;
            return;
        }
        case abi::PipeFmt::kR8Unorm:
            out[0] = p[0]; out[1] = 0u; out[2] = 0u; out[3] = 255u; return;
        case abi::PipeFmt::kR8G8Unorm:
            out[0] = p[0]; out[1] = p[1]; out[2] = 0u; out[3] = 255u; return;
        default:
            out[0] = out[1] = out[2] = 0u; out[3] = 255u; return;
    }
}

inline void decode_bc_block_rgba8(abi::PipeFmt f, const uint8_t* blk, uint8_t out_px[16][4]) {
    const bool is_dxt1 = (f == abi::PipeFmt::kBc1Unorm);
    const uint8_t* cblk = is_dxt1 ? blk : (blk + 8u);
    const uint16_t c0 = static_cast<uint16_t>(cblk[0] | (static_cast<uint16_t>(cblk[1]) << 8));
    const uint16_t c1 = static_cast<uint16_t>(cblk[2] | (static_cast<uint16_t>(cblk[3]) << 8));
    uint8_t pal[4][4]{};
    auto unpack565 = [](uint16_t c, uint8_t d[4]) {
        const uint32_t r = (c >> 11) & 31u, g = (c >> 5) & 63u, b = c & 31u;
        d[0] = static_cast<uint8_t>((r << 3) | (r >> 2));
        d[1] = static_cast<uint8_t>((g << 2) | (g >> 4));
        d[2] = static_cast<uint8_t>((b << 3) | (b >> 2));
        d[3] = 255u;
    };
    unpack565(c0, pal[0]);
    unpack565(c1, pal[1]);
    if (!is_dxt1 || c0 > c1) {
        for (uint32_t k = 0; k < 3u; ++k) {
            pal[2][k] = static_cast<uint8_t>((2u * pal[0][k] + pal[1][k] + 1u) / 3u);
            pal[3][k] = static_cast<uint8_t>((pal[0][k] + 2u * pal[1][k] + 1u) / 3u);
        }
        pal[2][3] = 255u;
        pal[3][3] = 255u;
    } else {
        for (uint32_t k = 0; k < 3u; ++k) {
            pal[2][k] = static_cast<uint8_t>((pal[0][k] + pal[1][k]) >> 1);
            pal[3][k] = 0u;
        }
        pal[2][3] = 255u;
        pal[3][3] = 0u;
    }
    const uint32_t cidx = static_cast<uint32_t>(cblk[4]) |
                          (static_cast<uint32_t>(cblk[5]) << 8) |
                          (static_cast<uint32_t>(cblk[6]) << 16) |
                          (static_cast<uint32_t>(cblk[7]) << 24);
    uint8_t apal[8]{};
    uint64_t aidx = 0u;
    if (f == abi::PipeFmt::kBc3Unorm) {
        apal[0] = blk[0];
        apal[1] = blk[1];
        if (apal[0] > apal[1]) {
            for (uint32_t k = 1u; k <= 6u; ++k) {
                apal[k + 1u] = static_cast<uint8_t>(((7u - k) * apal[0] + k * apal[1] + 3u) / 7u);
            }
        } else {
            for (uint32_t k = 1u; k <= 4u; ++k) {
                apal[k + 1u] = static_cast<uint8_t>(((5u - k) * apal[0] + k * apal[1] + 2u) / 5u);
            }
            apal[6] = 0u;
            apal[7] = 255u;
        }
        for (uint32_t b = 0; b < 6u; ++b) {
            aidx |= static_cast<uint64_t>(blk[2u + b]) << (b * 8u);
        }
    }
    for (uint32_t i = 0; i < 16u; ++i) {
        const uint32_t ci = (cidx >> (i * 2u)) & 3u;
        out_px[i][0] = pal[ci][0];
        out_px[i][1] = pal[ci][1];
        out_px[i][2] = pal[ci][2];
        if (is_dxt1) {
            out_px[i][3] = pal[ci][3];
        } else if (f == abi::PipeFmt::kBc2Unorm) {
            const uint8_t nib = (blk[i >> 1] >> ((i & 1u) * 4u)) & 15u;
            out_px[i][3] = static_cast<uint8_t>(nib * 17u);
        } else {
            out_px[i][3] = apal[(aidx >> (i * 3u)) & 7u];
        }
    }
}

inline uint32_t pack_clear_color(const float rgba[4], bool dst_rgba) {
    auto ch = [](float v) -> uint32_t {
        if (v <= 0.0f) return 0u;
        if (v >= 1.0f) return 255u;
        return static_cast<uint32_t>(v * 255.0f + 0.5f);
    };
    const uint32_t r = ch(rgba[0]), g = ch(rgba[1]), b = ch(rgba[2]), a = ch(rgba[3]);
    return dst_rgba ? ((a << 24) | (b << 16) | (g << 8) | r)
                    : ((a << 24) | (r << 16) | (g << 8) | b);
}

// Clip polygon in homogeneous clip space against one plane `dot(clip, plane) >= 0`.
struct ClipVert {
    float pos[4];       // clip-space x, y, z, w
    float attr[5][4];   // up to 5 vec4 attributes (color + up to 4 texcoords)
};

uint32_t clip_poly_plane(const ClipVert* in, uint32_t nin, ClipVert* out,
                         uint32_t plane, uint32_t nattr, bool half_z, const float clip_xy[4]) {
    if (nin == 0u) return 0u;
    auto dist = [plane, half_z, clip_xy](const ClipVert& v) -> float {
        switch (plane) {
            case 0u: return v.pos[0] - clip_xy[0] * v.pos[3];           // x >= min_nx * w
            case 1u: return clip_xy[1] * v.pos[3] - v.pos[0];           // x <= max_nx * w
            case 2u: return v.pos[1] - clip_xy[2] * v.pos[3];           // y >= min_ny * w
            case 3u: return clip_xy[3] * v.pos[3] - v.pos[1];           // y <= max_ny * w
            case 4u: return half_z ? v.pos[2] : (v.pos[2] + v.pos[3]);  // z >= 0 or -w
            default: return v.pos[3] - v.pos[2];                        // z <=  w
        }
    };

    uint32_t nout = 0u;
    ClipVert prev = in[nin - 1u];
    float dprev = dist(prev);
    for (uint32_t i = 0; i < nin; ++i) {
        const ClipVert& cur = in[i];
        const float dcur = dist(cur);
        const bool prev_in = dprev >= 0.0f;
        const bool cur_in  = dcur >= 0.0f;
        if (prev_in != cur_in) {
            const float denom = dprev - dcur;
            const float t = (denom != 0.0f) ? (dprev / denom) : 0.0f;
            ClipVert mid{};
            for (uint32_t k = 0; k < 4u; ++k) {
                mid.pos[k] = prev.pos[k] + t * (cur.pos[k] - prev.pos[k]);
            }
            for (uint32_t a = 0; a < nattr; ++a) {
                for (uint32_t k = 0; k < 4u; ++k) {
                    mid.attr[a][k] = prev.attr[a][k] + t * (cur.attr[a][k] - prev.attr[a][k]);
                }
            }
            if (nout < 12u) out[nout++] = mid;
        }
        if (cur_in && nout < 12u) {
            out[nout++] = cur;
        }
        prev = cur;
        dprev = dcur;
    }
    return nout;
}

inline bool supported_fast_attrib(abi::PipeFmt f) {
    return f == abi::PipeFmt::kR32G32Float || f == abi::PipeFmt::kR32G32B32Float ||
           f == abi::PipeFmt::kR32G32B32A32Float || f == abi::PipeFmt::kR8G8B8A8Unorm ||
           f == abi::PipeFmt::kB8G8R8A8Unorm;
}

inline void read_fast_attrib(const uint8_t* ptr, abi::PipeFmt f, float out[4]) {
    switch (f) {
        case abi::PipeFmt::kR32G32Float: {
            const auto* p = reinterpret_cast<const float*>(ptr);
            out[0] = p[0]; out[1] = p[1]; out[2] = 0.0f; out[3] = 1.0f;
            return;
        }
        case abi::PipeFmt::kR32G32B32Float: {
            const auto* p = reinterpret_cast<const float*>(ptr);
            out[0] = p[0]; out[1] = p[1]; out[2] = p[2]; out[3] = 1.0f;
            return;
        }
        case abi::PipeFmt::kR32G32B32A32Float: {
            const auto* p = reinterpret_cast<const float*>(ptr);
            out[0] = p[0]; out[1] = p[1]; out[2] = p[2]; out[3] = p[3];
            return;
        }
        case abi::PipeFmt::kR8G8B8A8Unorm:
            out[0] = ptr[0] * (1.0f / 255.0f);
            out[1] = ptr[1] * (1.0f / 255.0f);
            out[2] = ptr[2] * (1.0f / 255.0f);
            out[3] = ptr[3] * (1.0f / 255.0f);
            return;
        case abi::PipeFmt::kB8G8R8A8Unorm:
            out[0] = ptr[2] * (1.0f / 255.0f);
            out[1] = ptr[1] * (1.0f / 255.0f);
            out[2] = ptr[0] * (1.0f / 255.0f);
            out[3] = ptr[3] * (1.0f / 255.0f);
            return;
        default:
            out[0] = 0.0f; out[1] = 0.0f; out[2] = 0.0f; out[3] = 1.0f;
            return;
    }
}

// Static C-style trampoline hooks for FbDev.
Result hook_raster(fb::FbDev* d, const P::State& st, const P::Draw& draw) {
    return g_active_pipe ? g_active_pipe->raster(d, st, draw) : Result::kDeclined;
}
Result hook_clear(fb::FbDev* d, const P::State& st, const P::Clear& op) {
    return g_active_pipe ? g_active_pipe->clear(d, st, op) : Result::kDeclined;
}
bool hook_flush(fb::FbDev* d, bool slice_end) {
    return g_active_pipe ? g_active_pipe->flush(d, slice_end) : true;
}
Result hook_present(fb::FbDev* d, uintptr_t start, uint32_t pitch, const P::Rect& r) {
    return g_active_pipe ? g_active_pipe->present(d, start, pitch, r) : Result::kDeclined;
}
bool hook_resolve(fb::FbDev* d, uintptr_t start, uint64_t bytes) {
    return g_active_pipe ? g_active_pipe->resolve(d, start, bytes) : true;
}
void hook_discard(fb::FbDev* d, uintptr_t start, uint64_t bytes) {
    if (g_active_pipe) g_active_pipe->discard(d, start, bytes);
}
void hook_caps(fb::FbDev*, abi::PipeCaps& c) {
    // Report PowerVR SGX535's actual hardware capabilities (OpenGL 2.1 / GLSL 1.20),
    // without advertising GL 3.x/4.x features SGX535 silicon cannot execute.
    c.level          = static_cast<uint32_t>(abi::PipeLevel::kSm3);
    c.hw_level       = static_cast<uint32_t>(abi::PipeLevel::kSm3);
    c.features       = abi::kPipeFeatHw | abi::kPipeFeatVertexHw | abi::kPipeFeatFallback |
                       abi::kPipeFeatFlowControl | abi::kPipeFeatNpot | abi::kPipeFeatTexCube;
    c.max_tex_size   = 2048u;
    c.max_cube_size  = 2048u;
    c.max_fs_units   = 4u;
    c.max_vs_units   = 0u;
    c.max_targets    = 1u;
    c.max_attribs    = 16u; // OpenGL 2.1 minimum; libGL maps glTexCoord0..3 to attribs 8..11
    c.max_varyings   = 16u;
    c.max_cbuf_vec4s = 256u;
    c.max_vs_insts   = 0u;  // 0 = no fixed instruction limit
    c.max_fs_insts   = 0u;
    c.max_temps      = 32u;
    c.max_point_size = 0x42800000u; // 64.0f
    c.max_line_width = 0x41800000u; // 16.0f
    c.samples_bits   = 32u; // Hardware ISP VISTEST_VISIBLE0..7 (32-bit counters)
    c.sample_counts  = 1u | 4u; // 1x1 and 2x2 (4x MSAA)
    c.max_aniso      = 16u; // Hardware TAG anisotropic filtering up to 16x
    // SGX535 2x2 rotated-grid sample positions (in 1/16 pixel, x | y << 4):
    // sample_pos[1] is the 4-sample entry (index 0=2x, 1=4x, 2=8x, 3=16x).
    c.sample_pos[1][0] = static_cast<uint8_t>(6u  | (2u  << 4));
    c.sample_pos[1][1] = static_cast<uint8_t>(14u | (6u  << 4));
    c.sample_pos[1][2] = static_cast<uint8_t>(2u  | (10u << 4));
    c.sample_pos[1][3] = static_cast<uint8_t>(10u | (14u << 4));
}

uint32_t hook_fmt_caps(fb::FbDev*, abi::PipeFmt f) {
    uint32_t c = P::fmt_is_vertex(f) ? abi::kFmtCapVertex : 0u;
    switch (f) {
        case abi::PipeFmt::kB8G8R8A8Unorm:
        case abi::PipeFmt::kR8G8B8A8Unorm:
            return c | abi::kFmtCapRender | abi::kFmtCapBlend | abi::kFmtCapFilter | abi::kFmtCapMultisample;
        case abi::PipeFmt::kZ24UnormS8Uint:
            return c | abi::kFmtCapRender | abi::kFmtCapMultisample;
        case abi::PipeFmt::kB5G6R5Unorm:
        case abi::PipeFmt::kB4G4R4A4Unorm:
        case abi::PipeFmt::kB5G5R5A1Unorm:
        case abi::PipeFmt::kR8Unorm:
        case abi::PipeFmt::kR8G8Unorm:
        case abi::PipeFmt::kB8G8R8A8Srgb:
        case abi::PipeFmt::kR8G8B8A8Srgb:
        case abi::PipeFmt::kBc1Unorm:
        case abi::PipeFmt::kBc2Unorm:
        case abi::PipeFmt::kBc3Unorm:
            return c | abi::kFmtCapFilter;
        default:
            return c;
    }
}

P::Query* hook_query_create(fb::FbDev*, abi::PipeQueryType type, uint32_t stream) {
    return g_active_pipe ? g_active_pipe->query_create(type, stream) : nullptr;
}
void hook_query_destroy(fb::FbDev*, P::Query* q) {
    if (g_active_pipe) g_active_pipe->query_destroy(q);
}
bool hook_query_begin(fb::FbDev*, P::Query* q) {
    return g_active_pipe ? g_active_pipe->query_begin(q) : false;
}
bool hook_query_end(fb::FbDev*, P::Query* q) {
    return g_active_pipe ? g_active_pipe->query_end(q) : false;
}
fb::QueryState hook_query_result(fb::FbDev* d, P::Query* q, bool wait, uint64_t& value) {
    return g_active_pipe ? g_active_pipe->query_result(d, q, wait, value) : fb::QueryState::kLost;
}

} // namespace

bool Pipe::init(Device* dev, bool scanout_in_sgx_surface0) {
    dev_ = dev;
    scanout_at_surf0_ = scanout_in_sgx_surface0;
    pass_active_ = false;
    deferred_clear_ = false;
    resident_valid_ = false;
    resident_depth_valid_ = false;
    resident_cpu_inval_ = false;
    hw_draws_ = 0u;
    hw_clears_ = 0u;
    hw_presents_ = 0u;
    usse_cursor_ = kUsseFragPoolOff;
    frag_cache_count_ = 0u;
    usse_dirty_ = false;
    tex_cursor_ = 4096u;
    tex_cache_count_ = 0u;
    tex_dirty_start_ = 0u;
    tex_dirty_end_ = 0u;
    pass_samples_ = 1u;
    active_vis_query_ = nullptr;
    pass_vis_used_mask_ = 0u;
    pending_vis_mask_ = 0u;
    next_vis_reg_ = 0u;
    pass_seq_ = 1u;
    completed_pass_seq_ = 0u;
    for (uint32_t i = 0u; i < kMaxQueries; ++i) queries_[i] = {};
    reset_pass_buffers();
    return dev_ && dev_->threed_ready();
}

void Pipe::attach(fb::FbDev& fb) {
    g_active_pipe          = this;
    fb_cpu_base_           = reinterpret_cast<uintptr_t>(fb.pixels);
    fb_vram_bytes_         = fb.vram_bytes;
    fb.pipe_raster         = hook_raster;
    fb.pipe_raster_clear   = hook_clear;
    fb.pipe_raster_flush   = hook_flush;
    fb.pipe_raster_present = scanout_at_surf0_ ? hook_present : nullptr;
    fb.pipe_resolve_host   = hook_resolve;
    fb.pipe_discard_host   = hook_discard;
    fb.pipe_caps           = hook_caps;
    fb.pipe_fmt_caps       = hook_fmt_caps;
    fb.pipe_query_create   = hook_query_create;
    fb.pipe_query_destroy  = hook_query_destroy;
    fb.pipe_query_begin    = hook_query_begin;
    fb.pipe_query_end      = hook_query_end;
    fb.pipe_query_result   = hook_query_result;
    fb.pipe_buf_sys        = true;
    fb.hw_3d_accel         = true;
    fb.hw_depth24          = true;
}

bool Pipe::try_direct_vram_off(const P::Surface& s, uint32_t& out_vram_off) const {
    if (!dev_ || !scanout_at_surf0_ || fb_cpu_base_ == 0u) return false;
    if (s.fmt != abi::PipeFmt::kB8G8R8A8Unorm || s.samples > 1u) return false;
    // SGX535 PBE emits 16x16 tiles and requires 32-pixel (128-byte for 32bpp) row stride alignment.
    // Restrict direct-VRAM rendering to whole, tile-aligned surfaces so tile overhang never clobbers
    // pixels outside a single-buffered sub-window on surf0.
    if (s.mem.vram < fb_cpu_base_ || s.pitch == 0u || (s.pitch & 127u) != 0u) return false;
    if (s.width * 4u != s.pitch || (s.width & 15u) != 0u || (s.height & 15u) != 0u) return false;
    const uint64_t off = s.mem.vram - fb_cpu_base_;
    if ((off & 0xFFFu) != 0u) return false;
    const uint64_t bytes = static_cast<uint64_t>(s.pitch) * s.height;
    if (bytes == 0u || off + bytes > fb_vram_bytes_ || off + bytes > dev_->surface_mapped_bytes()) {
        return false;
    }
    out_vram_off = static_cast<uint32_t>(off);
    return true;
}

void Pipe::reset_pass_buffers() {
    ndraws_          = 0u;
    vtx_cursor_      = kVtxDataOff;
    idx_cursor_      = kVtxIdxOff;
    vtx_usse_cursor_ = kUsseVtxPoolOff;
    vtx_dedup_count_ = 0u;
}

void Pipe::latch_completed_queries(bool ok, uint8_t failed_mask) {
    if (!dev_) return;
    const uint8_t pmask = pending_vis_mask_ | failed_mask;
    pending_vis_mask_ = 0u;
    completed_pass_seq_ = pass_seq_;
    for (uint32_t i = 0u; i < kMaxQueries; ++i) {
        SgxQuery& q = queries_[i];
        if (!q.in_use || q.resolved) continue;
        if (!ok && q.reg >= 0 && (pmask & (1u << static_cast<uint32_t>(q.reg))) != 0u) {
            q.lost = true;
            if (!q.active) {
                q.resolved = true;
                q.reg = -1;
            }
            continue;
        }
        if (q.active) continue;
        if (q.end_pass_seq <= completed_pass_seq_ && q.reg >= 0) {
            const uint64_t now = dev_->vistest_accum(static_cast<uint32_t>(q.reg));
            if (now >= q.start_count) q.accum += (now - q.start_count);
            q.resolved = true;
            q.reg = -1;
        }
    }
}

bool Pipe::complete_pending_3d(bool wait_2d, uint32_t who) {
    if (!dev_) return true;
    bool ok = true;
    if (dev_->threed_pending()) {
        prof_wait3d_who_ |= who;
        const uint64_t t0 = dev_->time_us();
        ok = dev_->threed_wait_idle();
        const uint64_t dt = dev_->time_us() - t0;
        prof_submit_us_ += dt;
        prof_wait3d_us_ += dt;
        latch_completed_queries(ok);
    }
    if (pending_present_) {
        pending_present_ = false;
        if (ok && pending_present_display_ && pending_present_stride_px_ > 0u) {
            const uint32_t src_off = pending_present_src_off_;
            const uint32_t src_stride = pending_present_stride_px_ * 4u;
            const auto& r = pending_present_rect_;
            const uint64_t t_p0 = dev_->time_us();
            (void)dev_->twod_copy(0u, pending_present_display_->pitch, src_off, src_stride,
                                  r.x, r.y, r.x, r.y, r.w, r.h, 4u, wait_2d);
            prof_present_us_ += dev_->time_us() - t_p0;
            resident_presented_ = true;
        }
    } else if (wait_2d) {
        (void)dev_->twod_wait_idle();
    }
    return ok;
}

bool Pipe::poll_pending_3d(bool& out_ok) {
    out_ok = true;
    if (!dev_ || !dev_->threed_pending()) return true;
    const uint64_t t0 = dev_->time_us();
    if (!dev_->threed_poll_idle(out_ok)) return false;
    const uint64_t dt = dev_->time_us() - t0;
    prof_submit_us_ += dt;
    prof_wait3d_us_ += dt;
    latch_completed_queries(out_ok);
    if (pending_present_) {
        pending_present_ = false;
        if (out_ok && pending_present_display_ && pending_present_stride_px_ > 0u) {
            const uint32_t src_off = pending_present_src_off_;
            const uint32_t src_stride = pending_present_stride_px_ * 4u;
            const auto& r = pending_present_rect_;
            const uint64_t t_p0 = dev_->time_us();
            (void)dev_->twod_copy(0u, pending_present_display_->pitch, src_off, src_stride,
                                  r.x, r.y, r.x, r.y, r.w, r.h, 4u, false);
            prof_present_us_ += dev_->time_us() - t_p0;
            resident_presented_ = true;
        }
    }
    return true;
}

bool Pipe::wait_idle() {
    return complete_pending_3d(true, 1u << 1);
}

bool Pipe::flush_for_flip(uint32_t vram_off) {
    if (!dev_ || !dev_->threed_ready()) return true;
    if (pass_active_) {
        uint32_t pass_vram = 0u;
        const bool same_target = try_direct_vram_off(pass_color_, pass_vram) && pass_vram == vram_off;
        if (!execute_pass(false, same_target, false)) return false;
    }
    return complete_pending_3d(true, 1u << 1);
}

bool Pipe::copy_target_to_host() {
    if (!complete_pending_3d(true, 1u << 5)) return false;
    if (!resident_valid_ || !dev_ || !dev_->target_buf()) return true;
    const auto& s = resident_color_;
    if (!fb::raster32::valid_surface(s)) {
        resident_valid_ = false;
        return true;
    }
    const uint32_t src_pitch = resident_stride_px_ * 4u;
    const uint8_t* src = dev_->target_buf();
    if (!resident_cpu_inval_) {
        dev_->inval_cache(src, src_pitch * s.height);
        resident_cpu_inval_ = true;
    }
    const uint32_t row_bytes = s.width * 4u;
    const uint32_t planes = (s.samples > 1u && s.sample_stride > 0u) ? s.samples : 1u;
    for (uint32_t sp = 0u; sp < planes; ++sp) {
        const uint64_t plane_off = static_cast<uint64_t>(sp) * s.sample_stride;
        if (plane_off + static_cast<uint64_t>(s.height - 1u) * s.pitch + row_bytes > s.mem.size) break;
        for (uint32_t y = 0; y < s.height; ++y) {
            uint8_t* dst = reinterpret_cast<uint8_t*>(
                static_cast<uintptr_t>(s.mem.vram + plane_off + static_cast<uint64_t>(y) * s.pitch));
            const uint8_t* srow = src + static_cast<size_t>(y) * src_pitch;
            __builtin_memcpy(dst, srow, row_bytes);
        }
    }
    // Host memory for resident_color_ was just updated (e.g. FBO RTT): evict any stale tex_cache_ copies!
    for (uint32_t i = 0u; i < tex_cache_count_; ) {
        const auto& e = tex_cache_[i];
        if (e.mem_start < s.mem.vram + s.mem.size && s.mem.vram < e.mem_start + e.mem_size) {
            tex_cache_[i] = tex_cache_[--tex_cache_count_];
        } else {
            ++i;
        }
    }
    resident_valid_ = false;
    return true;
}

bool Pipe::copy_depth_to_host() {
    if (!complete_pending_3d(true, 1u << 6)) return false;
    if (!resident_depth_valid_ || !dev_ || !dev_->depth_buf()) return true;
    const auto& s = resident_zs_;
    if (!fb::raster32::valid_surface(s) || s.fmt != abi::PipeFmt::kZ24UnormS8Uint || s.samples > 1u) {
        resident_depth_valid_ = false;
        return true;
    }
    const uint32_t z_stride_px = (s.width + 15u) & ~15u;
    const uint32_t src_pitch = z_stride_px * 4u;
    const uint8_t* src = dev_->depth_buf();
    if (!resident_zs_cpu_inval_) {
        dev_->inval_cache(src, src_pitch * ((s.height + 15u) & ~15u));
        resident_zs_cpu_inval_ = true;
    }
    const uint32_t row_bytes = s.width * 4u;
    const uint32_t planes = (s.samples > 1u && s.sample_stride > 0u) ? s.samples : 1u;
    for (uint32_t sp = 0u; sp < planes; ++sp) {
        const uint64_t plane_off = static_cast<uint64_t>(sp) * s.sample_stride;
        if (plane_off + static_cast<uint64_t>(s.height - 1u) * s.pitch + row_bytes > s.mem.size) break;
        for (uint32_t y = 0; y < s.height; ++y) {
            uint8_t* dst = reinterpret_cast<uint8_t*>(
                static_cast<uintptr_t>(s.mem.vram + plane_off + static_cast<uint64_t>(y) * s.pitch));
            const uint8_t* srow = src + static_cast<size_t>(y) * src_pitch;
            __builtin_memcpy(dst, srow, row_bytes);
        }
    }
    resident_depth_valid_ = false;
    return true;
}

bool Pipe::copy_host_to_target(const P::Surface& surf) {
    if (!dev_ || !fb::raster32::valid_surface(surf)) return false;
    (void)dev_->twod_wait_idle();
    const uint32_t sp = (surf.width + 31u) & ~31u;
    const uint32_t bytes = sp * surf.height * 4u;
    if (!dev_->ensure_target_buf(bytes)) return false;
    uint8_t* dst = dev_->target_buf();
    const uint32_t dst_pitch = sp * 4u;
    const uint32_t row_bytes = surf.width * 4u;
    for (uint32_t y = 0u; y < surf.height; ++y) {
        const uint8_t* srow = fb::raster32::at(surf, 0u, y);
        __builtin_memcpy(dst + static_cast<size_t>(y) * dst_pitch, srow, row_bytes);
    }
    dev_->clean_cache(dst, static_cast<size_t>(surf.height) * dst_pitch);
    return true;
}

bool Pipe::copy_host_to_depth(const P::Surface& zs) {
    if (!dev_ || !fb::raster32::valid_surface(zs) || zs.fmt != abi::PipeFmt::kZ24UnormS8Uint) return false;
    const uint32_t z_stride_px = (zs.width + 15u) & ~15u;
    const uint32_t z_h = (zs.height + 15u) & ~15u;
    const uint32_t bytes = z_stride_px * z_h * 4u;
    if (!dev_->ensure_depth_buf(bytes)) return false;
    uint8_t* dst = dev_->depth_buf();
    const uint32_t dst_pitch = z_stride_px * 4u;
    const uint32_t row_bytes = zs.width * 4u;
    for (uint32_t y = 0; y < zs.height; ++y) {
        const uint8_t* srow = fb::raster32::at(zs, 0u, y);
        __builtin_memcpy(dst + static_cast<size_t>(y) * dst_pitch, srow, row_bytes);
    }
    dev_->clean_cache(dst, bytes);
    return true;
}

bool Pipe::execute_pass(bool for_cpu_read, bool discard_zs, bool async_3d) {
    if (!pass_active_ || !dev_) return true;
    if (!complete_pending_3d(false, 1u << 0)) return false;
    if (ndraws_ == 0u && !pass_clear_color_en_ && !pass_clear_depth_en_ && !pass_clear_stencil_en_) {
        pass_active_ = false;
        return true;
    }

    const uint32_t w = pass_color_.width;
    const uint32_t h = pass_color_.height;
    uint32_t direct_vram_off = 0u;
    const bool direct_vram = try_direct_vram_off(pass_color_, direct_vram_off);
    const uint32_t sp = direct_vram ? (pass_color_.pitch / 4u) : pass_stride_px_;
    if (!direct_vram && !dev_->ensure_target_buf(sp * h * 4u)) {
        pass_active_ = false;
        reset_pass_buffers();
        return false;
    }
    const uint32_t z_mul = (pass_samples_ == kMsaa4x) ? 4u : 1u;
    const uint32_t z_bytes = ((w + 15u) & ~15u) * ((h + 15u) & ~15u) * 4u * z_mul;
    const bool need_z_buf = (pass_samples_ == kMsaa1x) || pass_zs_.valid();
    if (need_z_buf && !dev_->ensure_depth_buf(z_bytes)) {
        pass_active_ = false;
        pass_vis_used_mask_ = 0u;
        reset_pass_buffers();
        return false;
    }

    // If this pass draws over existing host pixels (no clear and not already resident in target_buf),
    // upload the host pixels into target_buf first so SGX's loadback background object preserves them!
    // Direct-VRAM passes already render in-place into the live GTT VRAM BO, so no upload is needed.
    if (!direct_vram && pass_needs_bg_load_) {
        if (!(resident_valid_ && same_surface(resident_color_, pass_color_) && resident_stride_px_ == sp)) {
            const uint64_t t0 = dev_->time_us();
            const bool ok_bg = copy_host_to_target(pass_color_);
            prof_zup_us_ += dev_->time_us() - t0;
            if (!ok_bg) {
                pass_active_ = false;
                reset_pass_buffers();
                return false;
            }
        }
    }

    // If this pass uses depth or stencil without clearing what it reads, and Z/S is not already resident,
    // upload host Z/S to depth_buf and enable ZLS load so untouched aspects/tiles keep their host values!
    bool load_z = pass_needs_z_load_;
    const bool need_zs_load = (!pass_clear_depth_en_) || (pass_uses_stencil_ && !pass_clear_stencil_en_);
    if (pass_samples_ == kMsaa1x && pass_zs_.valid() && need_zs_load && !load_z) {
        const uint64_t t0 = dev_->time_us();
        if (copy_host_to_depth(pass_zs_)) {
            load_z = true;
        }
        prof_zup_us_ += dev_->time_us() - t0;
    }

    // Clean ONLY newly uploaded textures in tex_buf_ (cross-frame persistent cache!).
    if (tex_dirty_end_ > tex_dirty_start_) {
        dev_->clean_tex(tex_dirty_start_, tex_dirty_end_ - tex_dirty_start_);
        tex_dirty_start_ = 0u;
        tex_dirty_end_ = 0u;
    }

    FrameConfig cfg{};
    cfg.width          = w;
    cfg.height         = h;
    cfg.stride_px      = sp;
    cfg.target_fmt     = (pass_color_.fmt == abi::PipeFmt::kR8G8B8A8Unorm) ? kFmtBgr8888 : kFmt8888;
    cfg.target_va      = direct_vram ? (kSurfaceBaseVa + direct_vram_off) : kTargetBaseVa;
    cfg.depth_va       = kDepthBaseVa;
    cfg.dummy_tex_va   = kTexBaseVa;
    cfg.clear_color_en = pass_clear_color_en_;
    cfg.clear_color    = pass_clear_color_;
    const bool store_z = !discard_zs && pass_zs_.valid() &&
                         (pass_writes_depth_ || pass_clear_depth_en_ || pass_clear_stencil_en_);
    cfg.clear_depth_en   = pass_clear_depth_en_;
    cfg.clear_depth      = pass_clear_depth_;
    cfg.clear_stencil_en = pass_clear_stencil_en_;
    cfg.clear_stencil    = pass_clear_stencil_;
    cfg.store_depth      = store_z;
    cfg.load_depth       = load_z;
    cfg.samples          = pass_samples_;
    cfg.vistest          = (pass_vis_used_mask_ != 0u);
    cfg.scissor_en       = pass_scissor_en_;
    cfg.sc_x             = pass_scissor_.x;
    cfg.sc_y             = pass_scissor_.y;
    cfg.sc_w             = pass_scissor_.w;
    cfg.sc_h             = pass_scissor_.h;
    cfg.vtx_dirty_bytes      = (vtx_cursor_ > kVtxDataOff) ? (vtx_cursor_ - kVtxDataOff) : 0u;
    cfg.idx_dirty_bytes      = (idx_cursor_ > kVtxIdxOff) ? (idx_cursor_ - kVtxIdxOff) : 0u;
    cfg.usse_dirty_bytes     = usse_dirty_ ? (usse_cursor_ - kUsseFragPoolOff) : 0u;
    cfg.vtx_usse_dirty_bytes = (vtx_usse_cursor_ > kUsseVtxPoolOff) ? (vtx_usse_cursor_ - kUsseVtxPoolOff) : 0u;
    cfg.inval_target_cpu     = !direct_vram && for_cpu_read;

    const uint8_t vis_mask = pass_vis_used_mask_;
    const uint64_t t_sub0 = dev_->time_us();
    const bool ok = async_3d ? dev_->submit_3d_async(cfg, draws_, ndraws_)
                             : dev_->submit_3d(cfg, draws_, ndraws_);
    prof_submit_us_ += dev_->time_us() - t_sub0;
    ++prof_frames_;
    usse_dirty_ = false;
    if (ok) {
        if (async_3d) {
            pending_vis_mask_ = vis_mask;
        } else {
            latch_completed_queries(true);
        }
        ++pass_seq_;
        if (direct_vram) {
            direct_vram_valid_     = true;
            direct_vram_color_     = pass_color_;
            direct_vram_off_       = direct_vram_off;
            direct_vram_stride_px_ = sp;
            for (uint32_t i = 0u; i < tex_cache_count_; ) {
                const auto& e = tex_cache_[i];
                if (e.mem_start < pass_color_.mem.vram + pass_color_.mem.size &&
                    pass_color_.mem.vram < e.mem_start + e.mem_size) {
                    tex_cache_[i] = tex_cache_[--tex_cache_count_];
                } else {
                    ++i;
                }
            }
        } else {
            resident_valid_        = true;
            resident_presented_    = false;
            resident_cpu_inval_    = for_cpu_read;
            resident_color_        = pass_color_;
            resident_stride_px_    = sp;
        }
        if (store_z) {
            resident_depth_valid_  = true;
            resident_zs_cpu_inval_ = false;
            resident_zs_           = pass_zs_;
        } else if (discard_zs) {
            resident_depth_valid_  = false;
        }
    } else if (vis_mask != 0u) {
        latch_completed_queries(false, vis_mask);
    }

    pass_active_ = false;
    pass_samples_ = 1u;
    pass_vis_used_mask_ = 0u;
    pass_clear_color_en_ = false;
    pass_clear_depth_en_ = false;
    pass_clear_stencil_en_ = false;
    pass_clear_scissored_ = false;
    pass_uses_stencil_ = false;
    pass_needs_bg_load_ = false;
    pass_needs_z_load_ = false;
    pass_writes_depth_ = false;
    reset_pass_buffers();
    return ok;
}

bool Pipe::upload_texture(fb::FbDev* display, const P::TexBinding& binding, DrawTexUnit& out_unit) {
    if (!binding.bound() || !dev_) return false;
    const auto& t = binding.tex;
    const auto& s = binding.samp;
    const bool is_cube = (t.target == abi::PipeTexTarget::kCube);
    if ((t.target != abi::PipeTexTarget::k2D && !is_cube) || t.driver_layout || t.driver_zs || t.samples > 1u || t.stencil) {
        decline_mask_ |= 1u << 16;
        return false;
    }
    if (is_cube && P::view_layers(t) < 6u) {
        decline_mask_ |= 1u << 16;
        return false;
    }
    if (s.compare != abi::kPipeNone || s.unnormalized || s.cube_faces ||
        s.lod_bias < -3.875f || s.lod_bias > 4.0f) {
        decline_mask_ |= 1u << 18;
        return false;
    }
    if (t.width == 0u || t.height == 0u || t.width > 2048u || t.height > 2048u || t.base_level >= t.levels) {
        decline_mask_ |= 1u << 20;
        return false;
    }
    if (!t.mem.vram || t.mem.vram > UINTPTR_MAX) {
        decline_mask_ |= 1u << 21;
        return false;
    }

    // If this texture's backing buffer was just rendered to by SGX (FBO RTT), flush & resolve it first
    // and evict any stale cached copy!
    bool rtt_updated = false;
    if (pass_active_ && overlaps_mem(pass_color_.mem, t.mem.vram, t.mem.size)) {
        if (!flush(display, false)) return false;
        rtt_updated = true;
    }
    if (resident_valid_ && overlaps_mem(resident_color_.mem, t.mem.vram, t.mem.size)) {
        if (!copy_target_to_host()) return false;
        rtt_updated = true;
    }
    if (rtt_updated) {
        for (uint32_t i = 0u; i < tex_cache_count_; ) {
            const auto& e = tex_cache_[i];
            if (e.mem_start < t.mem.vram + t.mem.size && t.mem.vram < e.mem_start + e.mem_size) {
                tex_cache_[i] = tex_cache_[--tex_cache_count_];
            } else {
                ++i;
            }
        }
    }

    const uint32_t base_w = (t.width >> t.base_level) ? (t.width >> t.base_level) : 1u;
    const uint32_t base_h = (t.height >> t.base_level) ? (t.height >> t.base_level) : 1u;
    const uint32_t swz_key = (static_cast<uint32_t>(t.swizzle[0]) << 24) |
                             (static_cast<uint32_t>(t.swizzle[1]) << 16) |
                             (static_cast<uint32_t>(t.swizzle[2]) << 8) |
                             static_cast<uint32_t>(t.swizzle[3]);
    const bool identity_swz = (t.swizzle[0] == abi::kPipeSwzR && t.swizzle[1] == abi::kPipeSwzG &&
                               t.swizzle[2] == abi::kPipeSwzB && t.swizzle[3] == abi::kPipeSwzA);

    bool direct_ok = identity_swz;
    const uint32_t direct_fmt = direct_ok ? map_tex_fmt(t.fmt, direct_ok) : kFmtBgr8888;
    const bool needs_convert = !direct_ok;
    if (needs_convert && !can_unpack_rgba8(t.fmt)) {
        decline_mask_ |= 1u << 22;
        decline_detail_ = static_cast<uint32_t>(t.fmt);
        return false;
    }
    const uint32_t hw_fmt = needs_convert ? kFmtBgr8888 : direct_fmt;
    const uint32_t bpp = format_bpp(hw_fmt);

    // Mipmaps & Cube Maps: SGX535 TAG supports mipmapping and cube maps (CEM) on power-of-two twiddled surfaces.
    const bool want_mip = (s.mip != abi::PipeMipFilter::kNone) && (t.levels > t.base_level + 1u) &&
                          (t.max_level > t.base_level);
    const int lw0 = exact_log2_u32(base_w);
    const int lh0 = exact_log2_u32(base_h);
    if (is_cube && (lw0 < 0 || lh0 < 0 || base_w != base_h)) {
        decline_mask_ |= 1u << 20;
        return false;
    }
    const bool use_twiddled = is_cube || (want_mip && (lw0 >= 0 && lh0 >= 0));
    uint32_t nlevels = 1u;
    if (use_twiddled && (want_mip || (is_cube && t.levels > t.base_level + 1u && t.max_level > t.base_level))) {
        const uint32_t last_lvl = (t.max_level < t.levels - 1u) ? t.max_level : (t.levels - 1u);
        nlevels = (last_lvl - t.base_level) + 1u;
        if (nlevels > 12u) nlevels = 12u;
    }
    const uint32_t nfaces = is_cube ? 6u : 1u;

    const uint32_t hw_stride = use_twiddled ? 0u : linear_stride(hw_fmt, base_w);
    const uint32_t src_pitch0 = P::linear_pitch(t, t.base_level);
    const uint64_t src_off0 = P::linear_offset(t, t.base_level, t.first_layer);
    const auto* src_base0 = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(t.mem.vram + src_off0));

    // Check persistent cross-frame texture cache (move hit toward front for MRU locality).
    uint32_t gpu_va = 0u;
    for (uint32_t i = 0u; i < tex_cache_count_; ++i) {
        const auto& e = tex_cache_[i];
        if (e.src_base == src_base0 && e.width == base_w && e.height == base_h &&
            e.src_pitch == src_pitch0 && e.swz_key == swz_key && e.serial == t.serial &&
            e.fmt == static_cast<uint16_t>(t.fmt) && e.target == static_cast<uint8_t>(t.target) &&
            e.base_level == t.base_level && e.nlevels == nlevels && e.twiddled == (use_twiddled ? 1u : 0u)) {
            gpu_va = e.gpu_va;
            if (i > 0u) {
                TexCacheEntry tmp = tex_cache_[i];
                tex_cache_[i] = tex_cache_[0];
                tex_cache_[0] = tmp;
            }
            break;
        }
    }

    if (gpu_va == 0u) {
        uint32_t face_bytes = 0u;
        uint32_t hw_bytes = 0u;
        if (use_twiddled) {
            face_bytes = twiddle_level_offset(base_w, base_h, nlevels) * bpp;
            if (is_cube) {
                // EURASIA_TAG_CUBEMAP_FACE_ALIGN: 2048-byte face stride for mipmapped cubes above threshold
                // (16 texels at 1 bpp, 8 texels at 2/4 bpp); unmipmapped cubes are packed (sgx_resource.c:215).
                const uint32_t thresh = (bpp == 1u) ? 16u : 8u;
                if (nlevels > 1u && base_w > thresh) {
                    face_bytes = (face_bytes + 2047u) & ~2047u;
                }
            }
            hw_bytes = face_bytes * nfaces;
        } else {
            hw_bytes = hw_stride * base_h;
        }
        uint32_t aligned_off = (tex_cursor_ + 63u) & ~63u;
        if (aligned_off + hw_bytes > dev_->tex_bytes()) {
            // Pool full: flush any pending draws using prior textures, wait for in-flight 3D, then reset pool cleanly.
            if (pass_active_ && ndraws_ > 0u) {
                if (!execute_pass(false)) return false;
            }
            if (!complete_pending_3d(false, 1u << 8)) return false;
            tex_cursor_ = 4096u;
            tex_cache_count_ = 0u;
            tex_dirty_start_ = 0u;
            tex_dirty_end_ = 0u;
            aligned_off = 4096u;
            if (aligned_off + hw_bytes > dev_->tex_bytes()) {
                decline_mask_ |= 1u << 23;
                return false;
            }
        }

        uint8_t* dst_base_all = dev_->tex_buf() + aligned_off;
        const uint32_t src_bpp = P::fmt_info(t.fmt).bytes;
        const bool bc = is_bc_fmt(t.fmt);
        const uint32_t bc_blk_bytes = (t.fmt == abi::PipeFmt::kBc1Unorm) ? 8u : 16u;

        for (uint32_t face = 0u; face < nfaces; ++face) {
            uint8_t* dst_root = dst_base_all + static_cast<size_t>(face) * face_bytes;
            for (uint32_t li = 0u; li < nlevels; ++li) {
                const uint32_t lvl = t.base_level + li;
                const uint32_t lw = (t.width >> lvl) ? (t.width >> lvl) : 1u;
                const uint32_t lh = (t.height >> lvl) ? (t.height >> lvl) : 1u;
                const uint32_t spitch = P::linear_pitch(t, lvl);
                const uint64_t soff = P::linear_offset(t, lvl, t.first_layer + face);
                const uint32_t srows = bc ? ((lh + 3u) >> 2) : lh;
                const uint32_t srow_bytes = bc ? (((lw + 3u) >> 2) * bc_blk_bytes) : (lw * src_bpp);
                if (srows > 0u && soff + static_cast<uint64_t>(srows - 1u) * spitch + srow_bytes > t.mem.size) {
                    decline_mask_ |= 1u << 23;
                    return false;
                }
                const auto* sbase = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(t.mem.vram + soff));
                uint8_t* dst_lvl = use_twiddled ? (dst_root + twiddle_level_offset(base_w, base_h, li) * bpp) : dst_root;
                const uint32_t log2w = use_twiddled ? static_cast<uint32_t>(exact_log2_u32(lw)) : 0u;
                const uint32_t log2h = use_twiddled ? static_cast<uint32_t>(exact_log2_u32(lh)) : 0u;

                if (!needs_convert && !use_twiddled) {
                    const uint32_t row_bytes = lw * bpp;
                    for (uint32_t y = 0; y < lh; ++y) {
                        __builtin_memcpy(dst_lvl + static_cast<size_t>(y) * hw_stride,
                                         sbase + static_cast<size_t>(y) * spitch, row_bytes);
                    }
                } else if (!needs_convert && use_twiddled) {
                    for (uint32_t y = 0; y < lh; ++y) {
                        const uint8_t* srow = sbase + static_cast<size_t>(y) * spitch;
                        for (uint32_t x = 0; x < lw; ++x) {
                            const uint32_t ti = twiddle_index(x, y, log2w, log2h);
                            __builtin_memcpy(dst_lvl + static_cast<size_t>(ti) * bpp,
                                             srow + static_cast<size_t>(x) * bpp, bpp);
                        }
                    }
                } else if (bc) {
                    const uint32_t bx_cnt = (lw + 3u) >> 2;
                    const uint32_t by_cnt = (lh + 3u) >> 2;
                    for (uint32_t by = 0; by < by_cnt; ++by) {
                        const uint8_t* brow = sbase + static_cast<size_t>(by) * spitch;
                        for (uint32_t bx = 0; bx < bx_cnt; ++bx) {
                            uint8_t px[16][4];
                            decode_bc_block_rgba8(t.fmt, brow + static_cast<size_t>(bx) * bc_blk_bytes, px);
                            for (uint32_t py = 0; py < 4u; ++py) {
                                const uint32_t y = by * 4u + py;
                                if (y >= lh) break;
                                for (uint32_t px_i = 0; px_i < 4u; ++px_i) {
                                    const uint32_t x = bx * 4u + px_i;
                                    if (x >= lw) break;
                                    const uint8_t* c = px[py * 4u + px_i];
                                    uint8_t out_c[4] = {
                                        identity_swz ? c[0] : apply_swz_byte(c, t.swizzle[0]),
                                        identity_swz ? c[1] : apply_swz_byte(c, t.swizzle[1]),
                                        identity_swz ? c[2] : apply_swz_byte(c, t.swizzle[2]),
                                        identity_swz ? c[3] : apply_swz_byte(c, t.swizzle[3]),
                                    };
                                    uint8_t* dp = use_twiddled
                                        ? (dst_lvl + static_cast<size_t>(twiddle_index(x, y, log2w, log2h)) * 4u)
                                        : (dst_lvl + static_cast<size_t>(y) * hw_stride + static_cast<size_t>(x) * 4u);
                                    dp[0] = out_c[0]; dp[1] = out_c[1]; dp[2] = out_c[2]; dp[3] = out_c[3];
                                }
                            }
                        }
                    }
                } else {
                    for (uint32_t y = 0; y < lh; ++y) {
                        const uint8_t* srow = sbase + static_cast<size_t>(y) * spitch;
                        for (uint32_t x = 0; x < lw; ++x) {
                            uint8_t c[4];
                            unpack_pixel_rgba8(t.fmt, srow + static_cast<size_t>(x) * src_bpp, c);
                            uint8_t out_c[4] = {
                                identity_swz ? c[0] : apply_swz_byte(c, t.swizzle[0]),
                                identity_swz ? c[1] : apply_swz_byte(c, t.swizzle[1]),
                                identity_swz ? c[2] : apply_swz_byte(c, t.swizzle[2]),
                                identity_swz ? c[3] : apply_swz_byte(c, t.swizzle[3]),
                            };
                            uint8_t* dp = use_twiddled
                                ? (dst_lvl + static_cast<size_t>(twiddle_index(x, y, log2w, log2h)) * 4u)
                                : (dst_lvl + static_cast<size_t>(y) * hw_stride + static_cast<size_t>(x) * 4u);
                            dp[0] = out_c[0]; dp[1] = out_c[1]; dp[2] = out_c[2]; dp[3] = out_c[3];
                        }
                    }
                }
            }
        }

        gpu_va = kTexBaseVa + aligned_off;
        tex_cursor_ = aligned_off + hw_bytes;
        if (tex_dirty_end_ == 0u || aligned_off < tex_dirty_start_) tex_dirty_start_ = aligned_off;
        if (tex_cursor_ > tex_dirty_end_) tex_dirty_end_ = tex_cursor_;
        if (tex_cache_count_ < kTexCacheSize) {
            TexCacheEntry e{};
            e.mem_start  = static_cast<uintptr_t>(t.mem.vram);
            e.mem_size   = t.mem.size;
            e.src_base   = src_base0;
            e.width      = base_w;
            e.height     = base_h;
            e.src_pitch  = src_pitch0;
            e.swz_key    = swz_key;
            e.serial     = t.serial;
            e.fmt        = static_cast<uint16_t>(t.fmt);
            e.target     = static_cast<uint8_t>(t.target);
            e.base_level = static_cast<uint8_t>(t.base_level);
            e.nlevels    = static_cast<uint8_t>(nlevels);
            e.twiddled   = use_twiddled ? 1u : 0u;
            e.hw_fmt     = static_cast<uint8_t>(hw_fmt);
            e.gpu_va     = gpu_va;
            tex_cache_[tex_cache_count_++] = e;
        }
    }

    bool wrap_ok = true;
    SurfaceDesc sd{};
    sd.w         = base_w;
    sd.h         = base_h;
    sd.stride    = hw_stride;
    sd.format    = hw_fmt;
    sd.umode     = is_cube ? kWrapClamp : map_wrap(s.wrap[0], wrap_ok);
    sd.vmode     = is_cube ? kWrapClamp : map_wrap(s.wrap[1], wrap_ok);
    sd.minfilter = (s.min == abi::PipeFilter::kLinear) ? kFilterLinear : kFilterNearest;
    sd.magfilter = (s.mag == abi::PipeFilter::kLinear) ? kFilterLinear : kFilterNearest;
    sd.lod_bias  = lod_bias_code(s.lod_bias);
    sd.aniso     = aniso_code(s.max_aniso);
    sd.gamma     = is_srgb_fmt(t.fmt) ? 1u : 0u;
    sd.twiddled  = use_twiddled ? 1u : 0u;
    sd.textype   = is_cube ? kTexTypeCem : kTexType2d;
    if (want_mip && nlevels > 1u) {
        sd.nlevels   = nlevels;
        sd.mipfilter = (s.mip == abi::PipeMipFilter::kLinear) ? 1u : 0u;
    } else if (is_cube && nlevels > 1u) {
        // Mipmapped cube sampled without mip filter: clamp to level 0 (sgx_sampler.c:214-231).
        sd.nlevels       = 2u;
        sd.max_level     = 0u;
        sd.max_level_set = true;
        sd.mipfilter     = 0u;
    } else {
        sd.nlevels   = 1u;
        sd.mipfilter = 0u;
    }
    if (!wrap_ok) {
        decline_mask_ |= 1u << 24;
        decline_detail_ = (static_cast<uint32_t>(s.wrap[0]) << 8) | static_cast<uint32_t>(s.wrap[1]);
        return false;
    }

    uint32_t w0 = 0u, w1 = 0u;
    if (!tex_state_mode(w0, w1, sd, kTexCtlCapture)) {
        decline_mask_ |= 1u << 25;
        return false;
    }

    out_unit.gpu_va = gpu_va;
    out_unit.ctl    = w0;
    out_unit.fmt    = w1;
    return true;
}

bool Pipe::try_append_hwtcl_draw(const P::State& st, const P::Draw& draw,
                                 const CompiledFrag& cf, FrameDrawDesc& out_dd, uint32_t& out_idx_count) {
    namespace S = gpu::shader;
    out_idx_count = 0u;

    if (!st.vs_ir || !st.fs_ir || st.vs_ir->code.empty()) return false;
    // Unpacked F32 generic varyings in BASECOL require PRETRANSFORM=1 so MTE doesn't clamp/pack BASECOL.
    if (cf.color_unpacked_f32) return false;
    if (draw.prim < abi::PipePrim::kTriangles || draw.prim > abi::PipePrim::kPolygon) return false;
    if (draw.count < 3u || draw.instances > 1u) return false;
    if (st.rs.clip_mask != 0u || st.edge.on) return false;
    if ((st.rs.flags & (abi::kPipeRsOffsetFill | abi::kPipeRsDepthClamp | abi::kPipeRsClipHalfZ)) != 0u) return false;

    const bool flatshade = (st.rs.flags & abi::kPipeRsFlatShade) != 0u;
    const bool flat_first = (st.rs.flags & abi::kPipeRsFlatFirst) != 0u;

    // Check scissor: SGX535 MTE guardband does not clip X/Y to sub-rect viewports, so only
    // full-surface scissor is safe for HW T&L; sub-rect scissors use exact CPU clipping.
    const auto& c = st.color[0];
    if (st.scissor_en) {
        const bool full_sc = (st.scissor.x == 0u && st.scissor.y == 0u &&
                              st.scissor.w == c.width && st.scissor.h == c.height);
        if (!full_sc) return false;
    }

    // Front+Back cull discards all triangles cleanly.
    if (st.rs.cull == abi::PipeCull::kFrontAndBack) {
        out_idx_count = 0u;
        return true;
    }

    // 1. Lookup or compile USSE vertex shader in persistent vs_cache_.
    const auto& vs = *st.vs_ir;
    const uint32_t ir_sz = static_cast<uint32_t>(vs.code.size());
    uint32_t ir_sig = 2166136261u ^ ir_sz;
    for (uint32_t i = 0; i < ir_sz; ++i) {
        const auto& ins = vs.code[i];
        uint32_t w = static_cast<uint32_t>(ins.op)
                   | (static_cast<uint32_t>(ins.dst.file) << 8)
                   | (static_cast<uint32_t>(ins.dst.index & 0xFFu) << 12)
                   | (static_cast<uint32_t>(ins.dst.mask) << 20)
                   | (static_cast<uint32_t>(ins.src[0].file) << 24)
                   | (static_cast<uint32_t>(ins.src[0].index & 0xFu) << 28);
        ir_sig = (ir_sig ^ w) * 16777619u;
    }

    // Fast-path check: recognize simple MVP * pos + passthrough color/texcoords (with identity texture matrices)
    // to emit an ultra-compact ~46-instruction, 12-temp USSE vertex shader (4x-5x faster SGX535 TA!).
    auto is_identity_mat4 = [&](uint16_t cb_slot, uint16_t vec4_off) -> bool {
        if (cb_slot >= P::kMaxCbufs || !st.cb[0][cb_slot].cpu ||
            st.cb[0][cb_slot].bytes < (static_cast<uint32_t>(vec4_off) + 4u) * 16u) {
            return false;
        }
        const float* tm = reinterpret_cast<const float*>(st.cb[0][cb_slot].cpu) + static_cast<size_t>(vec4_off) * 4u;
        return tm[0] == 1.0f && tm[5] == 1.0f && tm[10] == 1.0f && tm[15] == 1.0f &&
               tm[1] == 0.0f && tm[2] == 0.0f && tm[3] == 0.0f && tm[4] == 0.0f &&
               tm[6] == 0.0f && tm[7] == 0.0f && tm[8] == 0.0f && tm[9] == 0.0f &&
               tm[11] == 0.0f && tm[12] == 0.0f && tm[13] == 0.0f && tm[14] == 0.0f;
    };
    const FastVsDesc* fvd = nullptr;
    for (uint32_t i = 0u; i < fast_vs_count_; ++i) {
        if (fast_vs_cache_[i].vs_ir == st.vs_ir && fast_vs_cache_[i].ir_code_size == ir_sz &&
            fast_vs_cache_[i].ir_sig == ir_sig) {
            fvd = &fast_vs_cache_[i];
            break;
        }
    }
    if (!fvd && vs.stage == S::Stage::kVertex && vs.images.empty() && vs.sbufs.empty() &&
        vs.temps <= 16u && vs.outputs.size() <= 8u) {
        FastVsDesc d{};
        d.vs_ir = st.vs_ir; d.ir_code_size = ir_sz; d.ir_sig = ir_sig;
        uint8_t temp_in[16]; uint8_t temp_stage[16]{}; uint16_t temp_cb[16]{}; uint16_t temp_mv[16]{};
        uint8_t temp_pin[16]{}; bool temp_sat[16]{};
        for (uint32_t i = 0; i < 16u; ++i) temp_in[i] = 0xFFu;
        uint8_t out_in[8]; bool out_sat[8]{}; bool out_has_mat[8]{}; uint16_t out_mat_cb[8]{}; uint16_t out_mat_vec4[8]{};
        for (uint32_t i = 0; i < 8u; ++i) out_in[i] = 0xFFu;
        auto is_rep_swz = [](uint8_t swz, uint8_t ch) -> bool {
            return S::swz_comp(swz, 0) == ch && S::swz_comp(swz, 1) == ch &&
                   S::swz_comp(swz, 2) == ch && S::swz_comp(swz, 3) == ch;
        };
        auto resolve_in = [&](const S::Src& s) -> uint8_t {
            if (s.neg || s.abs || s.rel != S::kNoRel) return 0xFFu;
            if (s.file == S::File::kInput && s.index < vs.inputs.size()) return static_cast<uint8_t>(s.index);
            if (s.file == S::File::kTemp && s.index < 16u) return temp_in[s.index];
            return 0xFFu;
        };
        bool ok = true, got_pos = false;
        for (size_t i = 0; i < vs.code.size() && ok; ++i) {
            const auto& ins = vs.code[i];
            if (ins.op == S::Op::kNop || ins.op == S::Op::kRet) continue;
            if (ins.dst.rel != S::kNoRel || ins.dst.mask != 0xFu) { ok = false; break; }
            if (ins.op == S::Op::kMul && ins.dst.file == S::File::kTemp && ins.dst.index < 16u && !ins.dst.sat) {
                const S::Src& cs = (ins.src[0].file == S::File::kConst) ? ins.src[0] : ins.src[1];
                const S::Src& ps = (ins.src[0].file == S::File::kConst) ? ins.src[1] : ins.src[0];
                const uint8_t pin = resolve_in(ps);
                if (cs.file == S::File::kConst && !cs.neg && !cs.abs && cs.rel == S::kNoRel &&
                    cs.swizzle == S::swz(0, 1, 2, 3) && pin != 0xFFu && is_rep_swz(ps.swizzle, 0u)) {
                    const uint32_t ti = ins.dst.index;
                    temp_stage[ti] = 1u; temp_cb[ti] = cs.buf; temp_mv[ti] = static_cast<uint16_t>(cs.index);
                    temp_pin[ti] = pin; temp_in[ti] = 0xFFu;
                    continue;
                }
                ok = false; break;
            }
            if (ins.op == S::Op::kMad && !ins.dst.sat) {
                const S::Src& cs = (ins.src[0].file == S::File::kConst) ? ins.src[0] : ins.src[1];
                const S::Src& ps = (ins.src[0].file == S::File::kConst) ? ins.src[1] : ins.src[0];
                const S::Src& ac = ins.src[2];
                const uint8_t pin = resolve_in(ps);
                if (cs.file == S::File::kConst && !cs.neg && !cs.abs && cs.rel == S::kNoRel &&
                    cs.swizzle == S::swz(0, 1, 2, 3) && pin != 0xFFu &&
                    ac.file == S::File::kTemp && ac.index < 16u && !ac.neg && !ac.abs &&
                    ac.swizzle == S::swz(0, 1, 2, 3)) {
                    const uint32_t ai = ac.index;
                    const uint8_t stg = temp_stage[ai];
                    if (stg >= 1u && stg <= 3u && cs.buf == temp_cb[ai] &&
                        cs.index == static_cast<uint32_t>(temp_mv[ai]) + stg &&
                        pin == temp_pin[ai] && is_rep_swz(ps.swizzle, stg)) {
                        if (ins.dst.file == S::File::kTemp && ins.dst.index < 16u) {
                            const uint32_t ti = ins.dst.index;
                            temp_stage[ti] = static_cast<uint8_t>(stg + 1u);
                            temp_cb[ti] = temp_cb[ai]; temp_mv[ti] = temp_mv[ai];
                            temp_pin[ti] = pin; temp_in[ti] = 0xFFu;
                            continue;
                        }
                        if (stg == 3u && ins.dst.file == S::File::kOutput && ins.dst.index < vs.outputs.size()) {
                            const uint32_t oi = ins.dst.index;
                            if (vs.outputs[oi].sem == S::Sem::kPosition) {
                                d.mvp_cb = temp_cb[ai]; d.mvp_vec4 = temp_mv[ai];
                                d.pos_loc = vs.inputs[pin].index; got_pos = true;
                                continue;
                            }
                            if (oi < 8u) {
                                out_in[oi] = vs.inputs[pin].index; out_has_mat[oi] = true;
                                out_mat_cb[oi] = temp_cb[ai]; out_mat_vec4[oi] = temp_mv[ai];
                                continue;
                            }
                        }
                    }
                }
                ok = false; break;
            }
            if (ins.op == S::Op::kMov) {
                const S::Src& s = ins.src[0];
                if (!s.neg && !s.abs && s.rel == S::kNoRel && s.swizzle == S::swz(0, 1, 2, 3)) {
                    if (ins.dst.file == S::File::kOutput && ins.dst.index < vs.outputs.size()) {
                        const uint32_t oi = ins.dst.index;
                        if (s.file == S::File::kTemp && s.index < 16u && temp_stage[s.index] == 4u) {
                            if (vs.outputs[oi].sem == S::Sem::kPosition) {
                                d.mvp_cb = temp_cb[s.index]; d.mvp_vec4 = temp_mv[s.index];
                                d.pos_loc = vs.inputs[temp_pin[s.index]].index; got_pos = true;
                                continue;
                            }
                            if (oi < 8u) {
                                out_in[oi] = vs.inputs[temp_pin[s.index]].index; out_has_mat[oi] = true;
                                out_mat_cb[oi] = temp_cb[s.index]; out_mat_vec4[oi] = temp_mv[s.index];
                                continue;
                            }
                        }
                        const uint8_t in_i = resolve_in(s);
                        if (in_i != 0xFFu && oi < 8u) {
                            out_in[oi] = vs.inputs[in_i].index;
                            out_sat[oi] = ins.dst.sat || (s.file == S::File::kTemp && temp_sat[s.index]);
                            continue;
                        }
                    } else if (ins.dst.file == S::File::kTemp && ins.dst.index < 16u) {
                        const uint8_t in_i = resolve_in(s);
                        if (in_i != 0xFFu) {
                            temp_in[ins.dst.index] = in_i; temp_stage[ins.dst.index] = 0u;
                            temp_sat[ins.dst.index] = ins.dst.sat || (s.file == S::File::kTemp && temp_sat[s.index]);
                            continue;
                        }
                    }
                }
                ok = false; break;
            }
            if (ins.op == S::Op::kMin || ins.op == S::Op::kMax) {
                const uint32_t want_bits = (ins.op == S::Op::kMax) ? 0x00000000u : 0x3F800000u;
                auto is_imm_val = [&](const S::Src& s) -> bool {
                    if (s.file != S::File::kImm || s.neg || s.abs || s.rel != S::kNoRel) return false;
                    for (uint32_t k = 0; k < 4u; ++k) {
                        const size_t idx = static_cast<size_t>(s.index) * 4u + S::swz_comp(s.swizzle, k);
                        if (idx >= vs.imm.size() || vs.imm[idx] != want_bits) return false;
                    }
                    return true;
                };
                const S::Src& vs0 = is_imm_val(ins.src[0]) ? ins.src[1] : ins.src[0];
                const S::Src& vs1 = is_imm_val(ins.src[0]) ? ins.src[0] : ins.src[1];
                const uint8_t in_i = resolve_in(vs0);
                if (is_imm_val(vs1) && in_i != 0xFFu && vs0.swizzle == S::swz(0, 1, 2, 3)) {
                    if (ins.dst.file == S::File::kTemp && ins.dst.index < 16u) {
                        temp_in[ins.dst.index] = in_i; temp_sat[ins.dst.index] = true; continue;
                    }
                    if (ins.dst.file == S::File::kOutput && ins.dst.index < 8u) {
                        out_in[ins.dst.index] = vs.inputs[in_i].index; out_sat[ins.dst.index] = true; continue;
                    }
                }
                ok = false; break;
            }
            ok = false; break;
        }
        if (ok && got_pos) {
            d.valid = true;
            for (size_t o = 0; o < vs.outputs.size() && o < 8u; ++o) {
                if (vs.outputs[o].sem == S::Sem::kPosition) continue;
                d.outs[d.nout].sem      = static_cast<uint8_t>(vs.outputs[o].sem);
                d.outs[d.nout].index    = vs.outputs[o].index;
                d.outs[d.nout].in_loc   = out_in[o];
                d.outs[d.nout].sat      = out_sat[o];
                d.outs[d.nout].has_mat  = out_has_mat[o];
                d.outs[d.nout].mat_cb   = out_mat_cb[o];
                d.outs[d.nout].mat_vec4 = out_mat_vec4[o];
                ++d.nout;
            }
        }
        const uint32_t slot = (fast_vs_count_ < kFastVsCacheSize) ? fast_vs_count_++ : (kFastVsCacheSize - 1u);
        fast_vs_cache_[slot] = d;
        fvd = &fast_vs_cache_[slot];
    }

    bool use_fast_mvp = false;
    uint8_t fm_pos_in = 0u, fm_col_in = 0u, fm_tex_in[kMaxFragTexUnits]{};
    bool fm_has_col = false, fm_col_sat = false;
    if (fvd && fvd->valid) {
        auto find_in_idx = [&](uint8_t loc, uint8_t& out_idx) -> bool {
            for (size_t i = 0; i < vs.inputs.size(); ++i) {
                if (vs.inputs[i].index == loc) { out_idx = static_cast<uint8_t>(i); return true; }
            }
            return false;
        };
        bool ok = find_in_idx(fvd->pos_loc, fm_pos_in);
        if (ok && cf.uses_color) {
            if (cf.color_input >= st.fs_ir->inputs.size()) {
                ok = false;
            } else {
                const auto& fi = st.fs_ir->inputs[cf.color_input];
                bool found = false;
                for (uint32_t o = 0u; o < fvd->nout; ++o) {
                    if (fvd->outs[o].sem == static_cast<uint8_t>(fi.sem) && fvd->outs[o].index == fi.index) {
                        if (fvd->outs[o].has_mat && !is_identity_mat4(fvd->outs[o].mat_cb, fvd->outs[o].mat_vec4)) {
                            ok = false;
                        } else if (fvd->outs[o].in_loc != 0xFFu) {
                            fm_has_col = true;
                            fm_col_sat = fvd->outs[o].sat;
                            ok = find_in_idx(fvd->outs[o].in_loc, fm_col_in);
                        }
                        found = true;
                        break;
                    }
                }
                if (!found) ok = false;
            }
        }
        for (uint32_t t = 0u; t < cf.ntex && ok; ++t) {
            if (cf.tex_input[t] >= st.fs_ir->inputs.size()) { ok = false; break; }
            const auto& fi = st.fs_ir->inputs[cf.tex_input[t]];
            bool found = false;
            for (uint32_t o = 0u; o < fvd->nout; ++o) {
                if (fvd->outs[o].sem == static_cast<uint8_t>(fi.sem) && fvd->outs[o].index == fi.index) {
                    if (fvd->outs[o].has_mat && !is_identity_mat4(fvd->outs[o].mat_cb, fvd->outs[o].mat_vec4)) {
                        ok = false;
                    } else if (fvd->outs[o].in_loc == 0xFFu || !find_in_idx(fvd->outs[o].in_loc, fm_tex_in[t])) {
                        ok = false;
                    }
                    found = true;
                    break;
                }
            }
            if (!found) ok = false;
        }
        use_fast_mvp = ok;
    }

    uint32_t fs_sig = (cf.uses_color ? 1u : 0u) | (cf.color_unpacked_f32 ? 2u : 0u) |
                      (use_fast_mvp ? 4u : 0u) | (cf.ntex << 4);
    if (cf.uses_color && cf.color_input < st.fs_ir->inputs.size()) {
        const auto& fi = st.fs_ir->inputs[cf.color_input];
        fs_sig ^= (static_cast<uint32_t>(fi.sem) << 8) | (static_cast<uint32_t>(fi.index) << 16);
    }
    for (uint32_t t = 0u; t < cf.ntex; ++t) {
        if (cf.tex_input[t] < st.fs_ir->inputs.size()) {
            const auto& fi = st.fs_ir->inputs[cf.tex_input[t]];
            fs_sig = (fs_sig * 16777619u) ^ (static_cast<uint32_t>(fi.sem) | (static_cast<uint32_t>(fi.index) << 8));
        }
    }

    const VertCacheEntry* vce = nullptr;
    for (uint32_t i = 0u; i < vs_cache_count_; ++i) {
        const auto& e = vs_cache_[i];
        if (e.vs_ir == st.vs_ir && e.ir_code_size == ir_sz && e.ir_sig == ir_sig && e.fs_layout_sig == fs_sig) {
            vce = &e;
            break;
        }
    }
    if (!vce) {
        VertCacheEntry ne{};
        ne.vs_ir         = st.vs_ir;
        ne.ir_code_size  = ir_sz;
        ne.ir_sig        = ir_sig;
        ne.fs_layout_sig = fs_sig;
        uint32_t vfail = 0u;
        ne.valid = use_fast_mvp
            ? build_vert_mvp(fvd->mvp_cb, fvd->mvp_vec4, fm_pos_in, fm_has_col, fm_col_in, fm_col_sat,
                             cf.ntex, fm_tex_in, cf.color_unpacked_f32, ne.cv)
            : compile_vertex_ir(vs, *st.fs_ir, cf, ne.cv, &vfail);
        if (!ne.valid && !prof_tcl_bail_) prof_tcl_bail_ = 0x80000000u | vfail;
        const uint32_t slot = (vs_cache_count_ < kVertCacheSize) ? vs_cache_count_++ : (kVertCacheSize - 1u);
        vs_cache_[slot] = ne;
        vce = &vs_cache_[slot];
    }
    if (!vce->valid) return false;
    if (use_fast_mvp) ++prof_mvp_hits_;
    else ++prof_mvp_misses_;
    const CompiledVert& cv = vce->cv;

    // 2. Bind vertex attribute streams for each used VS input.
    struct AttrBind {
        const uint8_t* base = nullptr;
        uint32_t stride = 0u;
        uint64_t size = 0u;
        uint32_t elem_bytes = 0u;
        abi::PipeFmt fmt = abi::PipeFmt::kNone;
        float def[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    };
    AttrBind binds[kMaxVertInputs]{};
    for (uint32_t k = 0u; k < cv.ninputs; ++k) {
        const uint8_t loc = vs.inputs[cv.in_idx[k]].index;
        auto& ab = binds[k];
        if (loc < P::kMaxAttribs) {
            for (uint32_t j = 0u; j < 4u; ++j) {
                ab.def[j] = __builtin_bit_cast(float, st.attrib_value[loc][j]);
            }
        }
        for (uint32_t a = 0u; a < st.nattrib; ++a) {
            if (st.attrib[a].location != loc) continue;
            const uint8_t slot = st.attrib[a].slot;
            if (slot >= P::kMaxVertexBuffers) return false;
            const auto& vb = st.vb[slot];
            if (vb.divisor != 0u || !vb.mem.vram || !supported_fast_attrib(st.attrib[a].fmt)) return false;
            const uint32_t eb = P::fmt_info(st.attrib[a].fmt).bytes;
            if (st.attrib[a].offset + eb > vb.mem.size) return false;
            ab.base       = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(vb.mem.vram)) + st.attrib[a].offset;
            ab.stride     = vb.stride;
            ab.size       = vb.mem.size - st.attrib[a].offset;
            ab.elem_bytes = eb;
            ab.fmt        = st.attrib[a].fmt;
            break;
        }
    }

    // 3. Validate index buffer (if indexed) and compute output triangle index count.
    const uint8_t* ib_ptr = nullptr;
    if (draw.indexed) {
        if (!st.ib.mem.vram || (st.ib.index_bytes != 2u && st.ib.index_bytes != 4u) ||
            static_cast<uint64_t>(draw.first + draw.count) * st.ib.index_bytes > st.ib.mem.size) {
            return false;
        }
        ib_ptr = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(st.ib.mem.vram)) +
                 static_cast<size_t>(draw.first) * st.ib.index_bytes;
    }
    auto fetch_idx = [&](uint32_t i) -> uint32_t {
        if (!draw.indexed) return draw.first + i;
        const uint32_t raw = (st.ib.index_bytes == 2u)
            ? static_cast<uint32_t>(reinterpret_cast<const uint16_t*>(ib_ptr)[i])
            : reinterpret_cast<const uint32_t*>(ib_ptr)[i];
        return static_cast<uint32_t>(static_cast<int32_t>(raw) + draw.base_vertex);
    };

    const uint32_t cnt = draw.count;
    uint32_t ntris = 0u;
    if (draw.prim == abi::PipePrim::kTriangles)           ntris = cnt / 3u;
    else if (draw.prim == abi::PipePrim::kTriangleStrip)  ntris = (cnt >= 3u) ? (cnt - 2u) : 0u;
    else if (draw.prim == abi::PipePrim::kTriangleFan ||
             draw.prim == abi::PipePrim::kPolygon)        ntris = (cnt >= 3u) ? (cnt - 2u) : 0u;
    else if (draw.prim == abi::PipePrim::kQuads)          ntris = (cnt / 4u) * 2u;
    else if (draw.prim == abi::PipePrim::kQuadStrip)      ntris = (cnt >= 4u) ? (((cnt - 2u) / 2u) * 2u) : 0u;
    if (ntris == 0u) {
        out_idx_count = 0u;
        return true;
    }
    const uint32_t idx_count = ntris * 3u;

    // 4. Determine vertex range to stream (reuse contiguous vertices for indexed draws!).
    bool reuse_indexed = false;
    uint32_t v_min = 0u, nverts = 0u;
    if (!draw.indexed) {
        if (cnt > 65535u) return false;
        reuse_indexed = true;
        v_min = draw.first;
        nverts = cnt;
    } else {
        uint32_t mn = 0xFFFFFFFFu, mx = 0u;
        for (uint32_t i = 0u; i < cnt; ++i) {
            const uint32_t vi = fetch_idx(i);
            if (vi < mn) mn = vi;
            if (vi > mx) mx = vi;
        }
        const uint64_t span = static_cast<uint64_t>(mx) - static_cast<uint64_t>(mn) + 1u;
        if (span <= 65535u && span <= static_cast<uint64_t>(cnt) * 2u) {
            reuse_indexed = true;
            v_min = mn;
            nverts = static_cast<uint32_t>(span);
        } else {
            if (cnt > 65535u) return false;
            nverts = cnt;
        }
    }

    const uint32_t vtx_in_floats = cv.vtx_in_floats;
    const uint32_t vtx_off = (vtx_cursor_ + 15u) & ~15u;
    const uint32_t idx_off = (idx_cursor_ + 3u) & ~3u;
    const uint32_t vtx_need = nverts * vtx_in_floats * sizeof(float);
    const uint32_t idx_need = idx_count * sizeof(uint16_t);
    if (vtx_off + vtx_need > kVtxIdxOff || idx_off + idx_need > kVtxBytes) return false;

    // 5. Upload & patch per-draw USSE vertex shader copy into [kUsseVtxPoolOff..kUsseBytes),
    //    reusing identical (vce, uniforms) within the same pass to keep SGX535 USSE i-cache hot!
    const uint32_t* cbuf_ptrs[P::kMaxCbufs]{};
    uint32_t        cbuf_dwords[P::kMaxCbufs]{};
    for (uint32_t b = 0u; b < P::kMaxCbufs; ++b) {
        cbuf_ptrs[b]   = reinterpret_cast<const uint32_t*>(st.cb[0][b].cpu);
        cbuf_dwords[b] = st.cb[0][b].bytes / 4u;
    }
    uint64_t uni_hash = 14695981039346656037ULL ^ cv.nlimms;
    for (uint32_t i = 0u; i < cv.nlimms; ++i) {
        const LimRef& r = cv.limms[i];
        uint32_t bits = 0u;
        if (r.cb_buf < P::kMaxCbufs && cbuf_ptrs[r.cb_buf] && r.cb_dword < cbuf_dwords[r.cb_buf]) {
            bits = cbuf_ptrs[r.cb_buf][r.cb_dword];
        }
        uni_hash = (uni_hash ^ bits) * 1099511628211ULL;
    }
    uint32_t vtx_usse_off = 0u;
    uint32_t vtx_usse_size = 0u;
    for (uint32_t i = 0u; i < vtx_dedup_count_; ++i) {
        if (vtx_dedup_[i].vce == vce && vtx_dedup_[i].uni_hash == uni_hash) {
            vtx_usse_off  = vtx_dedup_[i].off;
            vtx_usse_size = vtx_dedup_[i].size;
            break;
        }
    }
    if (!vtx_usse_off) {
        vtx_usse_off = frame_upload_vert(dev_->usse_buf(), vtx_usse_cursor_,
                                         cv.code, cv.ninsns, vtx_usse_size);
        if (!vtx_usse_off) return false;
        patch_vertex_uniforms(dev_->usse_buf(), vtx_usse_off, cv, cbuf_ptrs, cbuf_dwords, P::kMaxCbufs);
        if (vtx_dedup_count_ < kVtxDedupSize) {
            vtx_dedup_[vtx_dedup_count_++] = VtxDedupEntry{vce, uni_hash, vtx_usse_off, vtx_usse_size};
        }
    }

    // 6. Stream object-space vertices into vtx_buf_.
    auto* vdst = reinterpret_cast<float*>(dev_->vtx_buf() + vtx_off);
    auto write_vert = [&](uint32_t dst_i, uint32_t src_vi) {
        float* o = vdst + dst_i * vtx_in_floats;
        uint32_t written = 0u;
        for (uint32_t k = 0u; k < cv.ninputs; ++k) {
            const auto& ab = binds[k];
            float tmp[4];
            if (!ab.base) {
                tmp[0] = ab.def[0]; tmp[1] = ab.def[1]; tmp[2] = ab.def[2]; tmp[3] = ab.def[3];
            } else {
                const uint64_t off = static_cast<uint64_t>(src_vi) * ab.stride;
                if (off + ab.elem_bytes <= ab.size) {
                    read_fast_attrib(ab.base + off, ab.fmt, tmp);
                } else {
                    tmp[0] = ab.def[0]; tmp[1] = ab.def[1]; tmp[2] = ab.def[2]; tmp[3] = ab.def[3];
                }
            }
            const uint32_t pa_off = cv.in_pa_off[k];
            const uint32_t nc = cv.in_ncomp[k];
            for (uint32_t j = 0u; j < nc; ++j) o[pa_off + j] = tmp[j];
            if (pa_off + nc > written) written = pa_off + nc;
        }
        for (uint32_t pad = written; pad < vtx_in_floats; ++pad) o[pad] = 0.0f;
    };

    if (reuse_indexed) {
        for (uint32_t i = 0u; i < nverts; ++i) write_vert(i, v_min + i);
    } else {
        for (uint32_t i = 0u; i < nverts; ++i) write_vert(i, fetch_idx(i));
    }

    // 7. Emit 16-bit triangle index list (preserving winding & provoking vertex corner).
    auto* idst = reinterpret_cast<uint16_t*>(dev_->vtx_buf() + idx_off);
    auto map_i = [&](uint32_t i) -> uint16_t {
        if (!draw.indexed) return static_cast<uint16_t>(i);
        return reuse_indexed ? static_cast<uint16_t>(fetch_idx(i) - v_min) : static_cast<uint16_t>(i);
    };
    uint32_t oi = 0u;
    if (draw.prim == abi::PipePrim::kTriangles) {
        for (uint32_t i = 0u; i + 2u < cnt; i += 3u) {
            idst[oi++] = map_i(i);
            idst[oi++] = map_i(i + 1u);
            idst[oi++] = map_i(i + 2u);
        }
    } else if (draw.prim == abi::PipePrim::kTriangleStrip) {
        for (uint32_t i = 2u; i < cnt; ++i) {
            const uint16_t i0 = map_i(i - 2u), i1 = map_i(i - 1u), i2 = map_i(i);
            if ((i & 1u) == 0u) {
                idst[oi++] = i0; idst[oi++] = i1; idst[oi++] = i2;
            } else if (flatshade && flat_first) {
                // Keep provoking vertex i0 at corner 0 with identical winding to (i1, i0, i2).
                idst[oi++] = i0; idst[oi++] = i2; idst[oi++] = i1;
            } else {
                idst[oi++] = i1; idst[oi++] = i0; idst[oi++] = i2;
            }
        }
    } else if (draw.prim == abi::PipePrim::kTriangleFan) {
        const uint16_t i0 = map_i(0u);
        for (uint32_t i = 2u; i < cnt; ++i) {
            const uint16_t i1 = map_i(i - 1u), i2 = map_i(i);
            if (flatshade && flat_first) {
                idst[oi++] = i1; idst[oi++] = i2; idst[oi++] = i0;
            } else {
                idst[oi++] = i0; idst[oi++] = i1; idst[oi++] = i2;
            }
        }
    } else if (draw.prim == abi::PipePrim::kPolygon) {
        // OpenGL provoking vertex for GL_POLYGON is always vertex 0.
        const uint16_t i0 = map_i(0u);
        for (uint32_t i = 2u; i < cnt; ++i) {
            const uint16_t i1 = map_i(i - 1u), i2 = map_i(i);
            if (flatshade && !flat_first) {
                idst[oi++] = i1; idst[oi++] = i2; idst[oi++] = i0;
            } else {
                idst[oi++] = i0; idst[oi++] = i1; idst[oi++] = i2;
            }
        }
    } else if (draw.prim == abi::PipePrim::kQuads) {
        for (uint32_t i = 0u; i + 3u < cnt; i += 4u) {
            const uint16_t i0 = map_i(i), i1 = map_i(i + 1u), i2 = map_i(i + 2u), i3 = map_i(i + 3u);
            if (flatshade && !flat_first) {
                // Both triangles preserve winding and place provoking vertex i3 at corner 2.
                idst[oi++] = i0; idst[oi++] = i1; idst[oi++] = i3;
                idst[oi++] = i1; idst[oi++] = i2; idst[oi++] = i3;
            } else {
                // Both triangles preserve winding and place provoking vertex i0 at corner 0.
                idst[oi++] = i0; idst[oi++] = i1; idst[oi++] = i2;
                idst[oi++] = i0; idst[oi++] = i2; idst[oi++] = i3;
            }
        }
    } else if (draw.prim == abi::PipePrim::kQuadStrip) {
        for (uint32_t i = 0u; i + 3u < cnt; i += 2u) {
            const uint16_t i0 = map_i(i), i1 = map_i(i + 1u), i2 = map_i(i + 2u), i3 = map_i(i + 3u);
            if (flatshade && !flat_first) {
                // Both triangles preserve (i0->i1->i3->i2) winding and place provoking vertex i3 at corner 2.
                idst[oi++] = i0; idst[oi++] = i1; idst[oi++] = i3;
                idst[oi++] = i2; idst[oi++] = i0; idst[oi++] = i3;
            } else {
                idst[oi++] = i0; idst[oi++] = i1; idst[oi++] = i3;
                idst[oi++] = i0; idst[oi++] = i3; idst[oi++] = i2;
            }
        }
    }

    vtx_cursor_ = vtx_off + vtx_need;
    idx_cursor_ = idx_off + idx_need;

    out_dd.hw_tcl        = true;
    out_dd.vtx_byte_off  = vtx_off;
    out_dd.vtx_in_floats = vtx_in_floats;
    out_dd.vtx_floats    = cv.vtx_out_floats;
    out_dd.idx_byte_off  = idx_off;
    out_dd.idx_count     = oi;
    out_dd.prim_type     = 0u; // TRIS
    out_dd.vtx_usse_off  = vtx_usse_off;
    out_dd.vtx_usse_size = vtx_usse_size;
    out_dd.vtx_ntemps    = cv.ntemps;
    out_dd.vp_trans[0]   = st.vp.x + st.vp.w * 0.5f;
    out_dd.vp_scale[0]   = st.vp.w * 0.5f;
    out_dd.vp_trans[1]   = st.vp.y + st.vp.h * 0.5f;
    out_dd.vp_scale[1]   = st.vp.h * 0.5f;
    out_dd.vp_trans[2]   = (st.vp.znear + st.vp.zfar) * 0.5f;
    out_dd.vp_scale[2]   = (st.vp.zfar - st.vp.znear) * 0.5f;
    out_idx_count        = oi;
    return true;
}

bool Pipe::append_clipped_geom(const P::State& st, const P::Draw& draw,
                               const CompiledFrag& cf, uint32_t& out_vtx_off, uint32_t& out_idx_off,
                               uint32_t& out_idx_count, uint32_t& out_vtx_floats, bool& out_cpu_flat) {
    out_cpu_flat = false;
    const uint32_t ntex = cf.ntex;
    const uint32_t vtx_floats = record_floats(8u + 3u * (ntex ? ntex : 1u));
    const uint32_t vtx_bytes_each = vtx_floats * 4u;

    // Fast path: color-only triangle draws without sub-rect scissor or polygon offset (e.g. glgears!)
    // use krnl's shared prepare_triangles() with a persistent RasterBatch to avoid per-draw kMap/kUnmap syscalls.
    const bool sub_scissor = st.scissor_en &&
        (st.scissor.x != 0u || st.scissor.y != 0u ||
         st.scissor.w != st.color[0].width || st.scissor.h != st.color[0].height);
    const bool poly_offset = (st.rs.flags & abi::kPipeRsOffsetFill) != 0u;
    if (!sub_scissor && !poly_offset && draw.prim >= abi::PipePrim::kTriangles &&
        ntex == 0u && cf.uses_color && gpu::sw::can_prepare_triangles(st, draw)) {
        out_cpu_flat = true;
        tri_batch_.input = cf.color_input;
        tri_batch_.limit = 32768u;
        if (!gpu::sw::prepare_triangles(st, draw, tri_batch_)) return false;
        const uint32_t nverts = static_cast<uint32_t>(tri_batch_.vertices.size());
        if (nverts == 0u) {
            out_idx_count = 0u;
            return true;
        }
        const uint32_t vtx_off = (vtx_cursor_ + 15u) & ~15u;
        const uint32_t idx_off = (idx_cursor_ + 3u) & ~3u;
        const uint32_t vtx_need = nverts * vtx_bytes_each;
        const uint32_t idx_need = nverts * sizeof(uint16_t);
        if (vtx_off + vtx_need > kVtxIdxOff || idx_off + idx_need > kVtxBytes) return false;

        auto* vdst = reinterpret_cast<float*>(dev_->vtx_buf() + vtx_off);
        auto* idst = reinterpret_cast<uint16_t*>(dev_->vtx_buf() + idx_off);
        for (uint32_t i = 0; i < nverts; ++i) {
            const auto& v = tri_batch_.vertices[i];
            float* o = vdst + i * vtx_floats;
            o[0] = v.x;
            o[1] = v.y;
            o[2] = v.z;
            o[3] = v.inv_w;
            // SGX535 MTE/PBE expects (R, G, B, A) directly for both kFmt8888 (BGRA) and kFmtBgr8888 (RGBA).
            o[4] = v.value[0]; o[5] = v.value[1]; o[6] = v.value[2]; o[7] = v.value[3];
            o[8] = 0.0f; o[9] = 0.0f; o[10] = 1.0f;
            for (uint32_t pad = 11u; pad < vtx_floats; ++pad) o[pad] = 0.0f;
            idst[i] = static_cast<uint16_t>(i);
        }
        out_vtx_off    = vtx_off;
        out_idx_off    = idx_off;
        out_idx_count  = nverts;
        out_vtx_floats = vtx_floats;
        vtx_cursor_    = vtx_off + vtx_need;
        idx_cursor_    = idx_off + idx_need;
        return true;
    }

    // General path: textured, multi-varying, line, point, and polygon-offset draws via prepare_geometry().
    uint8_t params[5]{};
    uint32_t nparams = 0u;
    int col_param = -1;
    int tex_param[kMaxFragTexUnits] = { -1, -1, -1, -1 };
    if (cf.uses_color) {
        col_param = static_cast<int>(nparams);
        params[nparams++] = static_cast<uint8_t>(cf.color_input);
    }
    for (uint32_t t = 0; t < ntex; ++t) {
        tex_param[t] = static_cast<int>(nparams);
        params[nparams++] = static_cast<uint8_t>(cf.tex_input[t]);
    }

    const auto& vp = st.vp;
    const bool half_z = (st.rs.flags & abi::kPipeRsClipHalfZ) != 0u;
    const bool ccw = (st.rs.flags & abi::kPipeRsFrontCcw) != 0u;
    const auto cull = st.rs.cull;

    // Tighten homogeneous X/Y clip planes to the pixel-exact scissor rectangle (if enabled).
    float clip_xy[4] = { -1.0f, 1.0f, -1.0f, 1.0f };
    if (sub_scissor) {
        if (st.scissor.w == 0u || st.scissor.h == 0u || vp.w == 0.0f || vp.h == 0.0f) {
            out_idx_count = 0u;
            return true;
        }
        float nx0 = 2.0f * (static_cast<float>(st.scissor.x) - vp.x) / vp.w - 1.0f;
        float nx1 = 2.0f * (static_cast<float>(st.scissor.x + st.scissor.w) - vp.x) / vp.w - 1.0f;
        if (nx0 > nx1) { float tmp = nx0; nx0 = nx1; nx1 = tmp; }
        if (nx0 > clip_xy[0]) clip_xy[0] = nx0;
        if (nx1 < clip_xy[1]) clip_xy[1] = nx1;

        float ny0 = 2.0f * (static_cast<float>(st.scissor.y) - vp.y) / vp.h - 1.0f;
        float ny1 = 2.0f * (static_cast<float>(st.scissor.y + st.scissor.h) - vp.y) / vp.h - 1.0f;
        if (ny0 > ny1) { float tmp = ny0; ny0 = ny1; ny1 = tmp; }
        if (ny0 > clip_xy[2]) clip_xy[2] = ny0;
        if (ny1 < clip_xy[3]) clip_xy[3] = ny1;

        if (clip_xy[0] >= clip_xy[1] || clip_xy[2] >= clip_xy[3]) {
            out_idx_count = 0u;
            return true;
        }
    }

    const uint32_t vtx_off = (vtx_cursor_ + 15u) & ~15u;
    const uint32_t idx_off = (idx_cursor_ + 3u) & ~3u;
    uint32_t nv = 0u;

    auto emit_screen_tri = [&](const float sx[3], const float sy[3], const float sz[3], const float iw[3],
                               const ClipVert* const tv[3], const float (*override_uv)[2] = nullptr,
                               bool override_col_uv = false) -> bool {
        if (vtx_off + (nv + 3u) * vtx_bytes_each > kVtxIdxOff ||
            idx_off + (nv + 3u) * sizeof(uint16_t) > kVtxBytes ||
            nv + 3u > 65535u) {
            return false;
        }
        auto* vdst = reinterpret_cast<float*>(dev_->vtx_buf() + vtx_off);
        auto* idst = reinterpret_cast<uint16_t*>(dev_->vtx_buf() + idx_off);
        for (uint32_t j = 0; j < 3u; ++j) {
            float* o = vdst + (nv + j) * vtx_floats;
            o[0] = sx[j]; o[1] = sy[j]; o[2] = sz[j]; o[3] = iw[j];
            if (override_col_uv && override_uv) {
                o[4] = override_uv[j][0]; o[5] = override_uv[j][1]; o[6] = 0.0f; o[7] = 1.0f;
            } else if (col_param >= 0) {
                const float* col = tv[j]->attr[col_param];
                o[4] = col[0]; o[5] = col[1]; o[6] = col[2]; o[7] = col[3];
            } else {
                o[4] = 1.0f; o[5] = 1.0f; o[6] = 1.0f; o[7] = 1.0f;
            }
            for (uint32_t t = 0; t < ntex; ++t) {
                if (override_uv) {
                    o[8u + t * 3u + 0u] = override_uv[j][0];
                    o[8u + t * 3u + 1u] = override_uv[j][1];
                    o[8u + t * 3u + 2u] = 1.0f;
                } else {
                    const float* uv = tv[j]->attr[tex_param[t]];
                    const float inv_q = (uv[3] != 0.0f && uv[3] != 1.0f) ? (1.0f / uv[3]) : 1.0f;
                    o[8u + t * 3u + 0u] = uv[0] * inv_q;
                    o[8u + t * 3u + 1u] = uv[1] * inv_q;
                    o[8u + t * 3u + 2u] = 1.0f;
                }
            }
            const uint32_t written = 8u + 3u * ntex;
            for (uint32_t pad = written; pad < vtx_floats; ++pad) o[pad] = 0.0f;
            idst[nv + j] = static_cast<uint16_t>(nv + j);
        }
        nv += 3u;
        return true;
    };

    auto vert_outcode = [&](const ClipVert& v) -> uint32_t {
        const float x = v.pos[0], y = v.pos[1], z = v.pos[2], w = v.pos[3];
        uint32_t oc = 0u;
        if (x < clip_xy[0] * w) oc |= 1u << 0;
        if (x > clip_xy[1] * w) oc |= 1u << 1;
        if (y < clip_xy[2] * w) oc |= 1u << 2;
        if (y > clip_xy[3] * w) oc |= 1u << 3;
        if (half_z ? (z < 0.0f) : (z < -w)) oc |= 1u << 4;
        if (z > w) oc |= 1u << 5;
        if (!(w > 0.0f)) oc |= 1u << 6;
        return oc;
    };

    auto project_and_emit_tri = [&](const ClipVert* const tv[3]) -> bool {
        float sx[3], sy[3], sz[3], iw[3];
        for (uint32_t j = 0; j < 3u; ++j) {
            const float w = tv[j]->pos[3];
            if (!(w > 0.0f) || !gpu::fmath::isfinite(w)) return true;
            iw[j] = 1.0f / w;
            const float nx = tv[j]->pos[0] * iw[j];
            const float ny = tv[j]->pos[1] * iw[j];
            const float nz = tv[j]->pos[2] * iw[j];
            sx[j] = vp.x + (nx + 1.0f) * vp.w * 0.5f;
            sy[j] = vp.y + (ny + 1.0f) * vp.h * 0.5f;
            sz[j] = half_z ? (vp.znear + nz * (vp.zfar - vp.znear))
                           : (vp.znear + (nz + 1.0f) * 0.5f * (vp.zfar - vp.znear));
        }
        const float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sy[1] - sy[0]) * (sx[2] - sx[0]);
        if (cull != abi::PipeCull::kNone) {
            const bool front = ccw ? (area < 0.0f) : (area > 0.0f);
            if (cull == abi::PipeCull::kFrontAndBack) return true;
            if (cull == abi::PipeCull::kBack && !front) return true;
            if (cull == abi::PipeCull::kFront && front) return true;
        }
        if (poly_offset && area != 0.0f) {
            const float inv_area = 1.0f / area;
            const float dzdx = ((sz[1] - sz[0]) * (sy[2] - sy[0]) - (sz[2] - sz[0]) * (sy[1] - sy[0])) * inv_area;
            const float dzdy = ((sx[1] - sx[0]) * (sz[2] - sz[0]) - (sx[2] - sx[0]) * (sz[1] - sz[0])) * inv_area;
            const float adx = dzdx < 0.0f ? -dzdx : dzdx;
            const float ady = dzdy < 0.0f ? -dzdy : dzdy;
            const float m = adx > ady ? adx : ady;
            float bias = m * st.rs.offset_factor + st.rs.offset_units * (1.0f / 16777215.0f);
            if (st.rs.offset_clamp > 0.0f && bias > st.rs.offset_clamp) bias = st.rs.offset_clamp;
            if (st.rs.offset_clamp < 0.0f && bias < st.rs.offset_clamp) bias = st.rs.offset_clamp;
            for (uint32_t j = 0; j < 3u; ++j) {
                sz[j] += bias;
                if (sz[j] < 0.0f) sz[j] = 0.0f;
                if (sz[j] > 1.0f) sz[j] = 1.0f;
            }
        }
        return emit_screen_tri(sx, sy, sz, iw, tv);
    };

    auto emit_tri = [&](const ClipVert& a, const ClipVert& b, const ClipVert& c) -> bool {
        const uint32_t oc0 = vert_outcode(a);
        const uint32_t oc1 = vert_outcode(b);
        const uint32_t oc2 = vert_outcode(c);
        // Trivial reject: all 3 vertices outside the same frustum/scissor plane.
        if ((oc0 & oc1 & oc2) != 0u) return true;
        // Trivial accept (95%+ of visible triangles): skip all 6 Sutherland-Hodgman clip passes!
        if ((oc0 | oc1 | oc2) == 0u) {
            const ClipVert* tv[3] = { &a, &b, &c };
            return project_and_emit_tri(tv);
        }

        ClipVert buf0[12], buf1[12];
        buf0[0] = a; buf0[1] = b; buf0[2] = c;
        uint32_t n = 3u;
        for (uint32_t pl = 0; pl < 6u; ++pl) {
            n = clip_poly_plane((pl & 1u) ? buf1 : buf0, n, (pl & 1u) ? buf0 : buf1, pl, nparams, half_z, clip_xy);
            if (n < 3u) return true;
        }
        const ClipVert* poly = buf0;

        // Fan-triangulate the clipped polygon into SGX screen-space vertices.
        for (uint32_t k = 1u; k + 1u < n; ++k) {
            const ClipVert* tv[3] = { &poly[0], &poly[k], &poly[k + 1u] };
            if (!project_and_emit_tri(tv)) return false;
        }
        return true;
    };

    auto clip_dist = [&](const ClipVert& v, uint32_t plane) -> float {
        switch (plane) {
            case 0u: return v.pos[0] - clip_xy[0] * v.pos[3];
            case 1u: return clip_xy[1] * v.pos[3] - v.pos[0];
            case 2u: return v.pos[1] - clip_xy[2] * v.pos[3];
            case 3u: return clip_xy[3] * v.pos[3] - v.pos[1];
            case 4u: return half_z ? v.pos[2] : (v.pos[2] + v.pos[3]);
            default: return v.pos[3] - v.pos[2];
        }
    };

    auto emit_line = [&](ClipVert a, ClipVert b) -> bool {
        // Under GL_FLAT, preserve the provoking vertex's color BEFORE frustum clipping
        // so clipped line endpoints never get linearly interpolated colors.
        if ((st.rs.flags & abi::kPipeRsFlatShade) != 0u && col_param >= 0) {
            const ClipVert& pv = ((st.rs.flags & abi::kPipeRsFlatFirst) != 0u) ? a : b;
            for (uint32_t k = 0; k < 4u; ++k) {
                a.attr[col_param][k] = pv.attr[col_param][k];
                b.attr[col_param][k] = pv.attr[col_param][k];
            }
        }
        for (uint32_t pl = 0; pl < 6u; ++pl) {
            const float da = clip_dist(a, pl);
            const float db = clip_dist(b, pl);
            if (da < 0.0f && db < 0.0f) return true;
            if (da < 0.0f || db < 0.0f) {
                const float denom = da - db;
                const float t = (denom != 0.0f) ? (da / denom) : 0.0f;
                ClipVert mid{};
                for (uint32_t k = 0; k < 4u; ++k) mid.pos[k] = a.pos[k] + t * (b.pos[k] - a.pos[k]);
                for (uint32_t attr = 0; attr < nparams; ++attr) {
                    for (uint32_t k = 0; k < 4u; ++k) {
                        mid.attr[attr][k] = a.attr[attr][k] + t * (b.attr[attr][k] - a.attr[attr][k]);
                    }
                }
                if (da < 0.0f) a = mid; else b = mid;
            }
        }
        if (!(a.pos[3] > 0.0f) || !(b.pos[3] > 0.0f)) return true;
        const float iwa = 1.0f / a.pos[3], iwb = 1.0f / b.pos[3];
        const float ax = vp.x + (a.pos[0] * iwa + 1.0f) * vp.w * 0.5f;
        const float ay = vp.y + (a.pos[1] * iwa + 1.0f) * vp.h * 0.5f;
        const float az = half_z ? (vp.znear + (a.pos[2] * iwa) * (vp.zfar - vp.znear))
                                : (vp.znear + (a.pos[2] * iwa + 1.0f) * 0.5f * (vp.zfar - vp.znear));
        const float bx = vp.x + (b.pos[0] * iwb + 1.0f) * vp.w * 0.5f;
        const float by = vp.y + (b.pos[1] * iwb + 1.0f) * vp.h * 0.5f;
        const float bz = half_z ? (vp.znear + (b.pos[2] * iwb) * (vp.zfar - vp.znear))
                                : (vp.znear + (b.pos[2] * iwb + 1.0f) * 0.5f * (vp.zfar - vp.znear));
        float dx = bx - ax, dy = by - ay;
        const float len2 = dx * dx + dy * dy;
        if (len2 < 1e-8f) return true;
        const float inv_len = 1.0f / gpu::fmath::sqrt(len2);
        const float ux = dx * inv_len, uy = dy * inv_len;
        const float half_w = 0.5f * (st.rs.line_width > 1.0f ? st.rs.line_width : 1.0f);
        // OpenGL diamond-exit rule: shift endpoints by -0.5*dir so the start pixel center
        // is covered and the end pixel center is excluded.
        const float ax0 = ax - ux * 0.5f, ay0 = ay - uy * 0.5f;
        const float bx0 = bx - ux * 0.5f, by0 = by - uy * 0.5f;
        const float nx = -uy * half_w;
        const float ny =  ux * half_w;
        const float qx[4] = { ax0 + nx, bx0 + nx, bx0 - nx, ax0 - nx };
        const float qy[4] = { ay0 + ny, by0 + ny, by0 - ny, ay0 - ny };
        const float qz[4] = { az, bz, bz, az };
        const float qw[4] = { iwa, iwb, iwb, iwa };
        const ClipVert* qv[4] = { &a, &b, &b, &a };
        const float sx0[3] = { qx[0], qx[1], qx[2] }, sy0[3] = { qy[0], qy[1], qy[2] };
        const float sz0[3] = { qz[0], qz[1], qz[2] }, iw0[3] = { qw[0], qw[1], qw[2] };
        const ClipVert* tv0[3] = { qv[0], qv[1], qv[2] };
        const float sx1[3] = { qx[0], qx[2], qx[3] }, sy1[3] = { qy[0], qy[2], qy[3] };
        const float sz1[3] = { qz[0], qz[2], qz[3] }, iw1[3] = { qw[0], qw[2], qw[3] };
        const ClipVert* tv1[3] = { qv[0], qv[2], qv[3] };
        return emit_screen_tri(sx0, sy0, sz0, iw0, tv0) && emit_screen_tri(sx1, sy1, sz1, iw1, tv1);
    };

    auto emit_point = [&](const ClipVert& p) -> bool {
        for (uint32_t pl = 0; pl < 6u; ++pl) {
            if (clip_dist(p, pl) < 0.0f) return true;
        }
        if (!(p.pos[3] > 0.0f) || !gpu::fmath::isfinite(p.pos[3])) return true;
        const float iw = 1.0f / p.pos[3];
        const float px = vp.x + (p.pos[0] * iw + 1.0f) * vp.w * 0.5f;
        const float py = vp.y + (p.pos[1] * iw + 1.0f) * vp.h * 0.5f;
        const float pz = half_z ? (vp.znear + (p.pos[2] * iw) * (vp.zfar - vp.znear))
                                : (vp.znear + (p.pos[2] * iw + 1.0f) * 0.5f * (vp.zfar - vp.znear));
        const float half = 0.5f * (st.rs.point_size > 1.0f ? st.rs.point_size : 1.0f);
        const float sx0[3] = { px - half, px + half, px + half };
        const float sy0[3] = { py - half, py - half, py + half };
        const float sx1[3] = { px - half, px + half, px - half };
        const float sy1[3] = { py - half, py + half, py + half };
        const float sz[3]  = { pz, pz, pz };
        const float iwv[3] = { iw, iw, iw };
        const ClipVert* tv[3] = { &p, &p, &p };
        const bool col_is_ptcoord = (col_param >= 0 && cf.color_input < st.fs_ir->inputs.size() &&
                                     st.fs_ir->inputs[cf.color_input].sem == S::Sem::kPointCoord);
        if (((st.rs.flags & abi::kPipeRsPointSprite) != 0u && ntex > 0u) || col_is_ptcoord) {
            const bool lower = (st.rs.flags & abi::kPipeRsPointSpriteLowerLeft) != 0u;
            const float t0 = lower ? 1.0f : 0.0f;
            const float t1 = lower ? 0.0f : 1.0f;
            const float uv0[3][2] = { {0.0f, t0}, {1.0f, t0}, {1.0f, t1} };
            const float uv1[3][2] = { {0.0f, t0}, {1.0f, t1}, {0.0f, t1} };
            return emit_screen_tri(sx0, sy0, sz, iwv, tv, uv0, col_is_ptcoord) &&
                   emit_screen_tri(sx1, sy1, sz, iwv, tv, uv1, col_is_ptcoord);
        }
        return emit_screen_tri(sx0, sy0, sz, iwv, tv) && emit_screen_tri(sx1, sy1, sz, iwv, tv);
    };

    // Fast C++ MVP vertex transform path: bypasses SwPipe's scalar bytecode VM for simple
    // fixed-function `gl_Position = MVP * gl_Vertex` + attribute passthrough shaders (5x-8x faster!).
    if (draw.prim >= abi::PipePrim::kTriangles && draw.prim <= abi::PipePrim::kPolygon &&
        draw.count >= 3u && st.vs_ir && !st.edge.on &&
        (!(st.rs.flags & abi::kPipeRsFlatShade) || draw.prim == abi::PipePrim::kTriangles) &&
        (!draw.indexed || (!st.ib.restart && (st.ib.index_bytes == 2u || st.ib.index_bytes == 4u)))) {
        const uint32_t vs_sz = static_cast<uint32_t>(st.vs_ir->code.size());
        uint32_t vs_sig = 2166136261u;
        auto vs_mix = [&](uint32_t v) { vs_sig = (vs_sig ^ v) * 16777619u; };
        vs_mix(st.vs_ir->temps);
        vs_mix(static_cast<uint32_t>(st.vs_ir->inputs.size()));
        vs_mix(static_cast<uint32_t>(st.vs_ir->outputs.size()));
        for (const auto& io : st.vs_ir->inputs) vs_mix((static_cast<uint32_t>(io.sem) << 16) | io.index);
        for (const auto& io : st.vs_ir->outputs) vs_mix((static_cast<uint32_t>(io.sem) << 16) | io.index);
        for (uint32_t imm : st.vs_ir->imm) vs_mix(imm);
        for (const auto& ins : st.vs_ir->code) {
            vs_mix((static_cast<uint32_t>(ins.op) << 24) | (static_cast<uint32_t>(ins.dst.file) << 16) |
                   (ins.dst.index << 4) | ins.dst.mask);
            vs_mix((static_cast<uint32_t>(ins.src[0].file) << 24) | (ins.src[0].index << 8) | ins.src[0].swizzle);
        }
        FastVsDesc* fvd = nullptr;
        for (uint32_t i = 0u; i < fast_vs_count_; ++i) {
            if (fast_vs_cache_[i].vs_ir == st.vs_ir && fast_vs_cache_[i].ir_code_size == vs_sz &&
                fast_vs_cache_[i].ir_sig == vs_sig) {
                fvd = &fast_vs_cache_[i];
                break;
            }
        }
        if (!fvd) {
            FastVsDesc d{};
            d.vs_ir = st.vs_ir;
            d.ir_code_size = vs_sz;
            d.ir_sig = vs_sig;
            const auto& vs = *st.vs_ir;
            if (vs.stage == S::Stage::kVertex && vs.images.empty() && vs.sbufs.empty() &&
                vs.temps <= 16u && vs.outputs.size() <= 8u) {
                uint8_t temp_in[16];
                uint8_t temp_stage[16]{};
                uint16_t temp_cb[16]{};
                uint16_t temp_mv[16]{};
                uint8_t temp_pin[16]{};
                bool temp_sat[16]{};
                for (uint32_t i = 0; i < 16u; ++i) temp_in[i] = 0xFFu;
                bool ok = true;
                bool got_pos = false;
                uint8_t out_in[8];
                bool out_sat[8]{};
                bool out_has_mat[8]{};
                uint16_t out_mat_cb[8]{};
                uint16_t out_mat_vec4[8]{};
                for (uint32_t i = 0; i < 8u; ++i) out_in[i] = 0xFFu;
                auto is_rep_swz = [](uint8_t swz, uint8_t ch) -> bool {
                    return S::swz_comp(swz, 0) == ch && S::swz_comp(swz, 1) == ch &&
                           S::swz_comp(swz, 2) == ch && S::swz_comp(swz, 3) == ch;
                };
                auto resolve_in = [&](const S::Src& s) -> uint8_t {
                    if (s.neg || s.abs || s.rel != S::kNoRel) return 0xFFu;
                    if (s.file == S::File::kInput && s.index < vs.inputs.size()) {
                        return static_cast<uint8_t>(s.index);
                    }
                    if (s.file == S::File::kTemp && s.index < 16u) return temp_in[s.index];
                    return 0xFFu;
                };
                for (size_t i = 0; i < vs.code.size() && ok; ++i) {
                    const auto& ins = vs.code[i];
                    if (ins.op == S::Op::kNop || ins.op == S::Op::kRet) continue;
                    if (ins.dst.rel != S::kNoRel || ins.dst.mask != 0xFu) { ok = false; break; }
                    if (ins.op == S::Op::kMul && ins.dst.file == S::File::kTemp && ins.dst.index < 16u && !ins.dst.sat) {
                        // Stage 1: MUL r, cb[b][m+0], pos.xxxx
                        const S::Src& cs = (ins.src[0].file == S::File::kConst) ? ins.src[0] : ins.src[1];
                        const S::Src& ps = (ins.src[0].file == S::File::kConst) ? ins.src[1] : ins.src[0];
                        const uint8_t pin = resolve_in(ps);
                        if (cs.file == S::File::kConst && !cs.neg && !cs.abs && cs.rel == S::kNoRel &&
                            cs.swizzle == S::swz(0, 1, 2, 3) && pin != 0xFFu && is_rep_swz(ps.swizzle, 0u)) {
                            const uint32_t ti = ins.dst.index;
                            temp_stage[ti] = 1u;
                            temp_cb[ti]    = cs.buf;
                            temp_mv[ti]    = static_cast<uint16_t>(cs.index);
                            temp_pin[ti]   = pin;
                            temp_in[ti]    = 0xFFu;
                            continue;
                        }
                        ok = false; break;
                    }
                    if (ins.op == S::Op::kMad && !ins.dst.sat) {
                        // Stages 2..4: MAD dst, cb[b][m+k], pos.k, r
                        const S::Src& cs = (ins.src[0].file == S::File::kConst) ? ins.src[0] : ins.src[1];
                        const S::Src& ps = (ins.src[0].file == S::File::kConst) ? ins.src[1] : ins.src[0];
                        const S::Src& ac = ins.src[2];
                        const uint8_t pin = resolve_in(ps);
                        if (cs.file == S::File::kConst && !cs.neg && !cs.abs && cs.rel == S::kNoRel &&
                            cs.swizzle == S::swz(0, 1, 2, 3) && pin != 0xFFu &&
                            ac.file == S::File::kTemp && ac.index < 16u && !ac.neg && !ac.abs &&
                            ac.swizzle == S::swz(0, 1, 2, 3)) {
                            const uint32_t ai = ac.index;
                            const uint8_t stg = temp_stage[ai];
                            if (stg >= 1u && stg <= 3u && cs.buf == temp_cb[ai] &&
                                cs.index == static_cast<uint32_t>(temp_mv[ai]) + stg &&
                                pin == temp_pin[ai] && is_rep_swz(ps.swizzle, stg)) {
                                if (ins.dst.file == S::File::kTemp && ins.dst.index < 16u) {
                                    const uint32_t ti = ins.dst.index;
                                    temp_stage[ti] = static_cast<uint8_t>(stg + 1u);
                                    temp_cb[ti]    = temp_cb[ai];
                                    temp_mv[ti]    = temp_mv[ai];
                                    temp_pin[ti]   = pin;
                                    temp_in[ti]    = 0xFFu;
                                    continue;
                                }
                                if (stg == 3u && ins.dst.file == S::File::kOutput &&
                                    ins.dst.index < vs.outputs.size()) {
                                    const uint32_t oi = ins.dst.index;
                                    if (vs.outputs[oi].sem == S::Sem::kPosition) {
                                        d.mvp_cb   = temp_cb[ai];
                                        d.mvp_vec4 = temp_mv[ai];
                                        d.pos_loc  = vs.inputs[pin].index;
                                        got_pos    = true;
                                        continue;
                                    }
                                    if (oi < 8u) {
                                        out_in[oi]       = vs.inputs[pin].index;
                                        out_has_mat[oi]  = true;
                                        out_mat_cb[oi]   = temp_cb[ai];
                                        out_mat_vec4[oi] = temp_mv[ai];
                                        continue;
                                    }
                                }
                            }
                        }
                        ok = false; break;
                    }
                    if (ins.op == S::Op::kMov) {
                        const S::Src& s = ins.src[0];
                        if (s.swizzle == S::swz(0, 1, 2, 3) && !s.neg && !s.abs && s.rel == S::kNoRel) {
                            if (ins.dst.file == S::File::kOutput && ins.dst.index < vs.outputs.size()) {
                                const uint32_t oi = ins.dst.index;
                                if (s.file == S::File::kTemp && s.index < 16u && temp_stage[s.index] == 4u) {
                                    if (vs.outputs[oi].sem == S::Sem::kPosition) {
                                        d.mvp_cb   = temp_cb[s.index];
                                        d.mvp_vec4 = temp_mv[s.index];
                                        d.pos_loc  = vs.inputs[temp_pin[s.index]].index;
                                        got_pos    = true;
                                        continue;
                                    }
                                    if (oi < 8u) {
                                        out_in[oi]       = vs.inputs[temp_pin[s.index]].index;
                                        out_has_mat[oi]  = true;
                                        out_mat_cb[oi]   = temp_cb[s.index];
                                        out_mat_vec4[oi] = temp_mv[s.index];
                                        continue;
                                    }
                                }
                                const uint8_t in_i = resolve_in(s);
                                if (in_i != 0xFFu && oi < 8u) {
                                    out_in[oi]  = vs.inputs[in_i].index;
                                    out_sat[oi] = ins.dst.sat || (s.file == S::File::kTemp && temp_sat[s.index]);
                                    continue;
                                }
                            } else if (ins.dst.file == S::File::kTemp && ins.dst.index < 16u) {
                                const uint8_t in_i = resolve_in(s);
                                if (in_i != 0xFFu) {
                                    temp_in[ins.dst.index]    = in_i;
                                    temp_stage[ins.dst.index] = 0u;
                                    temp_sat[ins.dst.index]   = ins.dst.sat || (s.file == S::File::kTemp && temp_sat[s.index]);
                                    continue;
                                }
                            }
                        }
                        ok = false; break;
                    }
                    if (ins.op == S::Op::kMin || ins.op == S::Op::kMax) {
                        // Allow clamp(in, 0.0, 1.0) on color passthrough
                        const S::Src& s0 = ins.src[0];
                        const S::Src& s1 = ins.src[1];
                        const S::Src& vs_src = (s0.file == S::File::kImm) ? s1 : s0;
                        const S::Src& im_src = (s0.file == S::File::kImm) ? s0 : s1;
                        const uint8_t in_i = resolve_in(vs_src);
                        if (in_i != 0xFFu && vs_src.swizzle == S::swz(0, 1, 2, 3) && im_src.file == S::File::kImm) {
                            const uint8_t sw0 = S::swz_comp(im_src.swizzle, 0);
                            const uint32_t bits = (static_cast<size_t>(im_src.index) * 4u + sw0 < vs.imm.size())
                                                  ? vs.imm[static_cast<size_t>(im_src.index) * 4u + sw0] : 1u;
                            if ((ins.op == S::Op::kMax && bits == 0x00000000u) ||
                                (ins.op == S::Op::kMin && bits == 0x3F800000u)) {
                                if (ins.dst.file == S::File::kTemp && ins.dst.index < 16u) {
                                    temp_in[ins.dst.index] = in_i;
                                    temp_sat[ins.dst.index] = true;
                                    continue;
                                }
                                if (ins.dst.file == S::File::kOutput && ins.dst.index < 8u) {
                                    out_in[ins.dst.index] = vs.inputs[in_i].index;
                                    out_sat[ins.dst.index] = true;
                                    continue;
                                }
                            }
                        }
                        ok = false; break;
                    }
                    ok = false;
                }
                if (ok && got_pos) {
                    d.valid = true;
                    d.nout = 0u;
                    for (uint32_t o = 0; o < vs.outputs.size() && d.nout < 8u; ++o) {
                        if (vs.outputs[o].sem == S::Sem::kPosition) continue;
                        d.outs[d.nout].sem      = static_cast<uint8_t>(vs.outputs[o].sem);
                        d.outs[d.nout].index    = static_cast<uint8_t>(vs.outputs[o].index);
                        d.outs[d.nout].in_loc   = out_in[o];
                        d.outs[d.nout].sat      = out_sat[o];
                        d.outs[d.nout].has_mat  = out_has_mat[o];
                        d.outs[d.nout].mat_cb   = out_mat_cb[o];
                        d.outs[d.nout].mat_vec4 = out_mat_vec4[o];
                        ++d.nout;
                    }
                }
            }
            const uint32_t slot = (fast_vs_count_ < kFastVsCacheSize) ? fast_vs_count_++ : (kFastVsCacheSize - 1u);
            fast_vs_cache_[slot] = d;
            fvd = &fast_vs_cache_[slot];
        }

        if (fvd->valid && fvd->mvp_cb < P::kMaxCbufs) {
            const auto& cb = st.cb[0][fvd->mvp_cb];
            if (cb.cpu && cb.bytes >= (static_cast<uint32_t>(fvd->mvp_vec4) + 4u) * 16u) {
                struct AttrBind {
                    const uint8_t* base = nullptr;
                    uint32_t stride = 0u;
                    uint64_t size = 0u;
                    uint32_t elem_bytes = 0u;
                    abi::PipeFmt fmt = abi::PipeFmt::kNone;
                    float def[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                    bool sat = false;
                    const float* mat = nullptr; // non-null if non-identity texture matrix
                };
                auto bind_loc = [&](uint8_t loc, bool sat, AttrBind& ab) -> bool {
                    ab = {};
                    ab.sat = sat;
                    if (loc < P::kMaxAttribs) {
                        for (uint32_t k = 0; k < 4u; ++k) {
                            ab.def[k] = __builtin_bit_cast(float, st.attrib_value[loc][k]);
                        }
                    }
                    if (loc == 0xFFu) return true;
                    for (uint32_t a = 0; a < st.nattrib; ++a) {
                        if (st.attrib[a].location != loc) continue;
                        const uint8_t slot = st.attrib[a].slot;
                        if (slot >= P::kMaxVertexBuffers) return false;
                        const auto& vb = st.vb[slot];
                        if (vb.divisor != 0u || !vb.mem.vram || !supported_fast_attrib(st.attrib[a].fmt)) return false;
                        const uint32_t eb = P::fmt_info(st.attrib[a].fmt).bytes;
                        if (st.attrib[a].offset + eb > vb.mem.size) return false;
                        ab.base       = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(vb.mem.vram)) + st.attrib[a].offset;
                        ab.stride     = vb.stride;
                        ab.size       = vb.mem.size - st.attrib[a].offset;
                        ab.elem_bytes = eb;
                        ab.fmt        = st.attrib[a].fmt;
                        return true;
                    }
                    return true; // Unbound attribute uses st.attrib_value[loc]
                };
                AttrBind pos_ab{};
                AttrBind par_ab[5]{};
                bool bind_ok = bind_loc(fvd->pos_loc, false, pos_ab);
                for (uint32_t p = 0; p < nparams && bind_ok; ++p) {
                    const uint32_t fi = params[p];
                    if (fi >= st.fs_ir->inputs.size()) { bind_ok = false; break; }
                    const auto& fin = st.fs_ir->inputs[fi];
                    uint8_t in_loc = 0xFFu;
                    bool sat = false;
                    const float* tmat = nullptr;
                    for (uint32_t o = 0; o < fvd->nout; ++o) {
                        if (fvd->outs[o].sem == static_cast<uint8_t>(fin.sem) &&
                            fvd->outs[o].index == static_cast<uint8_t>(fin.index)) {
                            in_loc = fvd->outs[o].in_loc;
                            sat    = fvd->outs[o].sat;
                            if (fvd->outs[o].has_mat) {
                                const uint16_t mcb = fvd->outs[o].mat_cb;
                                const uint32_t mv4 = fvd->outs[o].mat_vec4;
                                if (mcb >= P::kMaxCbufs || !st.cb[0][mcb].cpu ||
                                    st.cb[0][mcb].bytes < (mv4 + 4u) * 16u) {
                                    bind_ok = false;
                                } else {
                                    const float* tm = reinterpret_cast<const float*>(st.cb[0][mcb].cpu) +
                                                      static_cast<size_t>(mv4) * 4u;
                                    // Skip 16 multiplies if the texture matrix is identity!
                                    const bool is_id = (tm[0] == 1.0f && tm[5] == 1.0f && tm[10] == 1.0f && tm[15] == 1.0f &&
                                                        tm[1] == 0.0f && tm[2] == 0.0f && tm[3] == 0.0f && tm[4] == 0.0f &&
                                                        tm[6] == 0.0f && tm[7] == 0.0f && tm[8] == 0.0f && tm[9] == 0.0f &&
                                                        tm[11] == 0.0f && tm[12] == 0.0f && tm[13] == 0.0f && tm[14] == 0.0f);
                                    if (!is_id) tmat = tm;
                                }
                            }
                            break;
                        }
                    }
                    if (bind_ok) {
                        bind_ok = bind_loc(in_loc, sat, par_ab[p]);
                        par_ab[p].mat = tmat;
                    }
                }
                const uint8_t* ib_ptr = nullptr;
                if (draw.indexed) {
                    if (!st.ib.mem.vram ||
                        static_cast<uint64_t>(draw.first + draw.count) * st.ib.index_bytes > st.ib.mem.size) {
                        bind_ok = false;
                    } else {
                        ib_ptr = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(st.ib.mem.vram)) +
                                 static_cast<size_t>(draw.first) * st.ib.index_bytes;
                    }
                }
                if (bind_ok) {
                    const float* m = reinterpret_cast<const float*>(cb.cpu) + static_cast<size_t>(fvd->mvp_vec4) * 4u;
                    auto fetch_idx = [&](uint32_t i) -> uint32_t {
                        if (!draw.indexed) return draw.first + i;
                        const uint32_t raw = (st.ib.index_bytes == 2u)
                            ? static_cast<uint32_t>(reinterpret_cast<const uint16_t*>(ib_ptr)[i])
                            : reinterpret_cast<const uint32_t*>(ib_ptr)[i];
                        return static_cast<uint32_t>(static_cast<int32_t>(raw) + draw.base_vertex);
                    };
                    auto fetch_attr = [](const AttrBind& ab, uint32_t vi, float out[4]) {
                        if (!ab.base) {
                            out[0] = ab.def[0]; out[1] = ab.def[1]; out[2] = ab.def[2]; out[3] = ab.def[3];
                        } else {
                            const uint64_t off = static_cast<uint64_t>(vi) * ab.stride;
                            if (off + ab.elem_bytes <= ab.size) {
                                read_fast_attrib(ab.base + off, ab.fmt, out);
                            } else {
                                out[0] = ab.def[0]; out[1] = ab.def[1]; out[2] = ab.def[2]; out[3] = ab.def[3];
                            }
                        }
                        if (ab.mat) {
                            const float* tm = ab.mat;
                            const float x = out[0], y = out[1], z = out[2], w = out[3];
                            out[0] = tm[0] * x + tm[4] * y + tm[8]  * z + tm[12] * w;
                            out[1] = tm[1] * x + tm[5] * y + tm[9]  * z + tm[13] * w;
                            out[2] = tm[2] * x + tm[6] * y + tm[10] * z + tm[14] * w;
                            out[3] = tm[3] * x + tm[7] * y + tm[11] * z + tm[15] * w;
                        }
                        if (ab.sat) {
                            for (uint32_t k = 0; k < 4u; ++k) {
                                if (out[k] < 0.0f) out[k] = 0.0f;
                                if (out[k] > 1.0f) out[k] = 1.0f;
                            }
                        }
                    };
                    auto xform_vert = [&](uint32_t vi) -> ClipVert {
                        ClipVert cv{};
                        float p[4];
                        fetch_attr(pos_ab, vi, p);
                        cv.pos[0] = m[0] * p[0] + m[4] * p[1] + m[8]  * p[2] + m[12] * p[3];
                        cv.pos[1] = m[1] * p[0] + m[5] * p[1] + m[9]  * p[2] + m[13] * p[3];
                        cv.pos[2] = m[2] * p[0] + m[6] * p[1] + m[10] * p[2] + m[14] * p[3];
                        cv.pos[3] = m[3] * p[0] + m[7] * p[1] + m[11] * p[2] + m[15] * p[3];
                        for (uint32_t a = 0; a < nparams; ++a) {
                            fetch_attr(par_ab[a], vi, cv.attr[a]);
                        }
                        return cv;
                    };
                    bool ok = true;
                    const uint32_t cnt = draw.count;
                    if (draw.prim == abi::PipePrim::kTriangles) {
                        for (uint32_t i = 0; i + 2u < cnt && ok; i += 3u) {
                            ok = emit_tri(xform_vert(fetch_idx(i)), xform_vert(fetch_idx(i + 1u)), xform_vert(fetch_idx(i + 2u)));
                        }
                    } else if (draw.prim == abi::PipePrim::kTriangleStrip) {
                        ClipVert v0 = xform_vert(fetch_idx(0u));
                        ClipVert v1 = xform_vert(fetch_idx(1u));
                        for (uint32_t i = 2u; i < cnt && ok; ++i) {
                            ClipVert v2 = xform_vert(fetch_idx(i));
                            ok = (i & 1u) ? emit_tri(v1, v0, v2) : emit_tri(v0, v1, v2);
                            v0 = v1; v1 = v2;
                        }
                    } else if (draw.prim == abi::PipePrim::kTriangleFan || draw.prim == abi::PipePrim::kPolygon) {
                        ClipVert v0 = xform_vert(fetch_idx(0u));
                        ClipVert v1 = xform_vert(fetch_idx(1u));
                        for (uint32_t i = 2u; i < cnt && ok; ++i) {
                            ClipVert v2 = xform_vert(fetch_idx(i));
                            ok = emit_tri(v0, v1, v2);
                            v1 = v2;
                        }
                    } else if (draw.prim == abi::PipePrim::kQuads) {
                        for (uint32_t i = 0; i + 3u < cnt && ok; i += 4u) {
                            ClipVert q0 = xform_vert(fetch_idx(i));
                            ClipVert q1 = xform_vert(fetch_idx(i + 1u));
                            ClipVert q2 = xform_vert(fetch_idx(i + 2u));
                            ClipVert q3 = xform_vert(fetch_idx(i + 3u));
                            ok = emit_tri(q0, q1, q2) && emit_tri(q0, q2, q3);
                        }
                    } else if (draw.prim == abi::PipePrim::kQuadStrip) {
                        if (cnt >= 4u) {
                            ClipVert p0 = xform_vert(fetch_idx(0u));
                            ClipVert p1 = xform_vert(fetch_idx(1u));
                            for (uint32_t i = 2u; i + 1u < cnt && ok; i += 2u) {
                                ClipVert p2 = xform_vert(fetch_idx(i));
                                ClipVert p3 = xform_vert(fetch_idx(i + 1u));
                                ok = emit_tri(p0, p1, p3) && emit_tri(p0, p3, p2);
                                p0 = p2; p1 = p3;
                            }
                        }
                    }
                    if (!ok) return false;
                    ++prof_fvs_hits_;
                    out_vtx_off    = vtx_off;
                    out_idx_off    = idx_off;
                    out_idx_count  = nv;
                    out_vtx_floats = vtx_floats;
                    vtx_cursor_    = vtx_off + nv * vtx_bytes_each;
                    idx_cursor_    = idx_off + nv * sizeof(uint16_t);
                    return true;
                }
            }
        }
    }

    ++prof_fvs_misses_;
    geom_batch_.nparams   = nparams;
    geom_batch_.params    = params;
    geom_batch_.max_verts = 32768u;
    // pvr-sgx uses SwPipe's pre-compiled SwShader* (pipe_shader_create == nullptr), so reuse st.vs/st.fs!
    const uint64_t t_vs0 = dev_->time_us();
    const bool pg_ok = gpu::sw::prepare_geometry(nullptr, UINT64_MAX, st, draw, geom_batch_, true);
    prof_vs_us_ += dev_->time_us() - t_vs0;
    if (!pg_ok) return false;
    auto& gb = geom_batch_;
    const uint32_t stride_f = 4u + 4u * nparams;

    auto load_cv = [&](uint32_t idx) -> ClipVert {
        ClipVert cv{};
        const float* p = gb.verts.data() + idx * stride_f;
        for (uint32_t k = 0; k < 4u; ++k) cv.pos[k] = p[k];
        for (uint32_t a = 0; a < nparams; ++a) {
            for (uint32_t k = 0; k < 4u; ++k) cv.attr[a][k] = p[4u + a * 4u + k];
        }
        return cv;
    };

    for (size_t s = 0; s < gb.spans.size(); ++s) {
        const auto& sp = gb.spans[s];
        if (sp.prim == abi::PipePrim::kTriangles) {
            for (uint32_t i = 0; i + 2u < sp.count; i += 3u) {
                if (!emit_tri(load_cv(sp.first + i), load_cv(sp.first + i + 1u), load_cv(sp.first + i + 2u))) {
                    return false;
                }
            }
        } else if (sp.prim == abi::PipePrim::kLines) {
            for (uint32_t i = 0; i + 1u < sp.count; i += 2u) {
                if (!emit_line(load_cv(sp.first + i), load_cv(sp.first + i + 1u))) {
                    return false;
                }
            }
        } else if (sp.prim == abi::PipePrim::kPoints) {
            for (uint32_t i = 0; i < sp.count; ++i) {
                if (!emit_point(load_cv(sp.first + i))) {
                    return false;
                }
            }
        } else {
            return false;
        }
    }

    out_vtx_off    = vtx_off;
    out_idx_off    = idx_off;
    out_idx_count  = nv;
    out_vtx_floats = vtx_floats;
    vtx_cursor_    = vtx_off + nv * vtx_bytes_each;
    idx_cursor_    = idx_off + nv * sizeof(uint16_t);
    return true;
}

Result Pipe::clear(fb::FbDev* display, const P::State& st, const P::Clear& op) {
    if (!dev_ || !dev_->threed_ready()) return Result::kDeclined;
    const uint32_t samples = P::target_samples(st);
    if (st.ncolor != 1u || (samples != kMsaa1x && samples != kMsaa4x) || st.stencil.valid()) return Result::kDeclined;

    const auto& c = st.color[0];
    if (!fb::raster32::valid_surface(c) || c.width > 2048u || c.height > 2048u) return Result::kDeclined;
    if (c.fmt != abi::PipeFmt::kB8G8R8A8Unorm && c.fmt != abi::PipeFmt::kR8G8B8A8Unorm) return Result::kDeclined;

    const bool clear_col = (op.mask & abi::kPipeClearColor) != 0u;
    const bool clear_dep = (op.mask & abi::kPipeClearDepth) != 0u;
    const bool clear_stn = (op.mask & abi::kPipeClearStencil) != 0u;
    if (!clear_col && !clear_dep && !clear_stn) return Result::kDeclined;
    if (clear_col && !(op.mask & abi::kPipeClearNoMasks) && st.blend[0].color_mask != 0xFu) return Result::kDeclined;
    if (clear_dep || clear_stn) {
        if (!st.zs.valid() || !fb::raster32::valid_surface(st.zs) || st.zs.fmt != abi::PipeFmt::kZ24UnormS8Uint ||
            st.zs.width != c.width || st.zs.height != c.height) {
            return Result::kDeclined;
        }
        if (samples == kMsaa4x &&
            static_cast<uint64_t>((c.width + 15u) & ~15u) * ((c.height + 15u) & ~15u) * 16u > 16u * 1024u * 1024u) {
            return Result::kDeclined;
        }
        if (clear_dep && !(op.mask & abi::kPipeClearNoMasks) && !st.ds.depth_write) return Result::kDeclined;
        if (clear_stn && !(op.mask & abi::kPipeClearNoMasks) && st.ds.front.writemask != 0xFFu) return Result::kDeclined;
    }

    bool clear_sc_en = false;
    P::Rect clear_sc{};
    if (st.scissor_en) {
        const auto& sc = st.scissor;
        if (sc.x != 0u || sc.y != 0u || sc.w != c.width || sc.h != c.height) {
            // Accept scissored color+depth clears when:
            //   (a) all 4 edges are 16px tile-aligned (RENDBOX is pixel-exact), OR
            //   (b) X/W are 16px-aligned and the scissor matches the active window viewport
            //       (e.g. tyr-glquake 800x600 on 1600x768 -> y=168..768, where the 8px tile
            //       overhang lies outside the GL window viewport).
            // pass_clear_scissored_ prevents later unscissored draws from widening RENDBOX.
            const uint32_t vpw = static_cast<uint32_t>(st.vp.w < 0.0f ? -st.vp.w : st.vp.w);
            const uint32_t vph = static_cast<uint32_t>(st.vp.h < 0.0f ? -st.vp.h : st.vp.h);
            // Accept sub-rect scissored clear ONLY for bottom-left window viewport clears
            // (e.g. tyr-glquake 800x600 on 1600x768 -> x=0, y=168..768) where no draw touches outside.
            const bool win_vp_clear = (sc.x == 0u) && (sc.y + sc.h == c.height) &&
                                      ((sc.w & 15u) == 0u) && vpw == sc.w && vph == sc.h;
            if (clear_stn || !win_vp_clear) {
                return Result::kDeclined;
            }
            clear_sc_en = true;
            clear_sc = sc;
        }
    }

    // Flush any prior pass on a different surface — or on the same surface if this is a non-color clear
    // with pending draws, OR if the prior pass has occlusion-queried draws whose visibility counts must be harvested!
    if (pass_active_ && (!same_surface(pass_color_, c) || (!clear_col && ndraws_ > 0u) || pass_vis_used_mask_ != 0u)) {
        const bool zs_overwritten = same_surface(pass_color_, c) && clear_dep && (!pass_uses_stencil_ || clear_stn);
        if (zs_overwritten || (same_surface(pass_color_, c) && clear_col)) {
            if (!execute_pass(false, zs_overwritten || clear_dep)) return Result::kFailed;
        } else {
            if (!flush(display, false)) return Result::kFailed;
        }
    }
    if (last_presented_valid_ && same_surface(last_presented_color_, c)) {
        last_presented_valid_ = false;
    }
    if (resident_valid_ && !same_surface(resident_color_, c)) {
        if (resident_presented_ || pending_present_) {
            resident_valid_ = false;
            resident_presented_ = false;
        } else {
            (void)copy_target_to_host();
        }
    }

    const bool dst_rgba = (c.fmt == abi::PipeFmt::kR8G8B8A8Unorm);
    const bool z_resident = resident_depth_valid_ && same_surface(resident_zs_, st.zs);

    // Merge consecutive clears on the same surface when no draws have been recorded yet
    // (e.g. glClear(GL_STENCIL_BUFFER_BIT) followed by glClear(GL_DEPTH_BUFFER_BIT)!).
    const bool merge_clear = pass_active_ && same_surface(pass_color_, c) && ndraws_ == 0u &&
                             !pass_scissor_en_ && !clear_sc_en;
    if (merge_clear) {
        if (clear_col) {
            pass_clear_color_en_ = true;
            pass_clear_color_    = pack_clear_color(op.color, dst_rgba);
            pass_needs_bg_load_  = false;
            resident_valid_      = false;
            resident_cpu_inval_  = false;
        }
        if (clear_dep) {
            pass_clear_depth_en_ = true;
            pass_clear_depth_    = op.depth;
            pass_zs_             = st.zs;
        }
        if (clear_stn) {
            pass_clear_stencil_en_ = true;
            pass_clear_stencil_    = op.stencil;
            pass_uses_stencil_     = true;
            pass_zs_               = st.zs;
        }
        pass_needs_z_load_ = (!pass_clear_depth_en_ && pass_clear_stencil_en_) && z_resident;
        if (pass_clear_depth_en_ && pass_clear_stencil_en_) {
            resident_depth_valid_ = false;
        }
        if (deferred_clear_) {
            deferred_clear_op_.mask |= op.mask;
            if (clear_col) {
                for (uint32_t k = 0; k < 4u; ++k) deferred_clear_op_.color[k] = op.color[k];
            }
            if (clear_dep) {
                deferred_clear_op_.depth = op.depth;
                deferred_clear_st_.zs    = st.zs;
            }
            if (clear_stn) {
                deferred_clear_op_.stencil = op.stencil;
                deferred_clear_st_.zs      = st.zs;
            }
        }
        ++hw_clears_;
        return Result::kSubmitted;
    }

    // Start fresh pass (discarding pending draws only on a full color clear).
    reset_pass_buffers();
    pass_active_           = true;
    pass_color_            = c;
    pass_stride_px_        = (c.width + 31u) & ~31u;
    pass_samples_          = samples;
    pass_clear_color_en_   = clear_col;
    pass_clear_color_      = clear_col ? pack_clear_color(op.color, dst_rgba) : pass_clear_color_;
    pass_clear_depth_en_   = clear_dep;
    pass_clear_depth_      = clear_dep ? op.depth : 1.0f;
    pass_clear_stencil_en_ = clear_stn;
    pass_clear_stencil_    = clear_stn ? op.stencil : 0u;
    pass_uses_stencil_     = clear_stn;
    pass_zs_               = (clear_dep || clear_stn) ? st.zs : P::Surface{};
    pass_needs_bg_load_    = !clear_col;
    pass_needs_z_load_     = (!clear_dep && clear_stn) && z_resident;
    pass_writes_depth_     = false;
    pass_scissor_en_       = clear_sc_en;
    pass_clear_scissored_  = clear_sc_en;
    pass_scissor_          = clear_sc;
    if (clear_col) {
        resident_valid_     = false;
        resident_cpu_inval_ = false;
    }
    if (clear_dep && clear_stn) {
        resident_depth_valid_ = false;
    }

    deferred_clear_      = true;
    deferred_clear_st_   = st;
    deferred_clear_op_   = op;
    ++hw_clears_;
    return Result::kSubmitted;
}

Result Pipe::raster(fb::FbDev* display, const P::State& st, const P::Draw& draw) {
    if (!dev_ || !dev_->threed_ready()) return Result::kDeclined;
    auto dec = [&](uint32_t bit, uint32_t det = 0u) -> Result {
        decline_mask_ |= 1u << bit;
        if (det) decline_detail_ = det;
        return Result::kDeclined;
    };
    if (!st.fs_ir || !st.vs_ir || st.gs || st.gs_ir || st.tcs || st.tcs_ir || st.tes || st.tes_ir) {
        return dec(0u);
    }
    const uint32_t samples = P::target_samples(st);
    if (st.so.nbuf || st.views != 1u || st.ncolor != 1u || (samples != kMsaa1x && samples != kMsaa4x)) return dec(1u);
    if (draw.instances != 1u || draw.prim > abi::PipePrim::kPolygon) {
        return dec(2u, static_cast<uint32_t>(draw.prim));
    }
    if (st.rs.poly_front != abi::PipePolyMode::kFill || st.rs.poly_back != abi::PipePolyMode::kFill) {
        return dec(3u);
    }
    const uint32_t full_smask = (samples == kMsaa4x) ? 0xFu : 1u;
    if ((st.ms.mask & full_smask) != full_smask || st.ms.alpha_to_coverage || st.ms.alpha_to_one ||
        st.ms.per_sample(samples)) {
        return dec(4u);
    }
    if (st.ds.bounds || st.stencil.valid()) return dec(5u);
    if (st.rs.clip_mask != 0u || (st.rs.flags & (abi::kPipeRsDepthClamp | abi::kPipeRsDiscard |
                                                 abi::kPipeRsPolyStipple | abi::kPipeRsLineStipple |
                                                 abi::kPipeRsLineSmooth | abi::kPipeRsPointSmooth |
                                                 abi::kPipeRsTwoSide | abi::kPipeRsProgPointSize)) != 0u) {
        return dec(6u, st.rs.flags);
    }

    const auto& c = st.color[0];
    if (!fb::raster32::valid_surface(c) || c.width > 2048u || c.height > 2048u) return dec(7u);
    if (c.fmt != abi::PipeFmt::kB8G8R8A8Unorm && c.fmt != abi::PipeFmt::kR8G8B8A8Unorm) {
        return dec(8u, static_cast<uint32_t>(c.fmt));
    }

    // Pixel-exact scissor is enforced via homogeneous X/Y clip planes in append_clipped_geom();
    // track the union scissor box for RENDBOX tile culling without splitting passes.
    const bool draw_sc_en = st.scissor_en &&
        (st.scissor.x != 0u || st.scissor.y != 0u || st.scissor.w != c.width || st.scissor.h != c.height);
    const P::Rect draw_sc = draw_sc_en ? st.scissor : P::Rect{};

    const bool z_en = st.ds.depth_test && st.zs.valid();
    const bool s_en = st.ds.stencil && st.zs.valid();
    const bool zs_en = z_en || s_en;
    if (zs_en) {
        if (!fb::raster32::valid_surface(st.zs) || st.zs.fmt != abi::PipeFmt::kZ24UnormS8Uint ||
            st.zs.width != c.width || st.zs.height != c.height) {
            return dec(13u, static_cast<uint32_t>(st.zs.fmt));
        }
        if (samples == kMsaa4x &&
            static_cast<uint64_t>((c.width + 15u) & ~15u) * ((c.height + 15u) & ~15u) * 16u > 16u * 1024u * 1024u) {
            return dec(13u, 0x400u);
        }
    }

    // 1. Validate blend state.
    BlendDesc blend{};
    if (!translate_blend(st.blend[0], blend)) return dec(9u);
    const bool dst_rgba = (c.fmt == abi::PipeFmt::kR8G8B8A8Unorm);
    if (dst_rgba) {
        // Swap R (bit 0) and B (bit 2) in color mask for RGBA8 memory byte order.
        const uint8_t m = blend.mask;
        blend.mask = static_cast<uint8_t>(((m & 1u) << 2) | (m & 2u) | ((m & 4u) >> 2) | (m & 8u));
    }
    const float bc_rgba[4] = {
        dst_rgba ? st.blend_color[2] : st.blend_color[0],
        st.blend_color[1],
        dst_rgba ? st.blend_color[0] : st.blend_color[2],
        st.blend_color[3],
    };
    const uint32_t blend_const = blend_const_pack(bc_rgba);

    // 2. Look up pre-compiled USSE fragment shader in cross-frame cache (skips IR compilation + upload!).
    const uint32_t ir_sz = static_cast<uint32_t>(st.fs_ir->code.size());
    uint32_t ir_sig = 2166136261u;
    auto fs_mix = [&](uint32_t v) { ir_sig = (ir_sig ^ v) * 16777619u; };
    fs_mix(st.fs_ir->temps);
    fs_mix(static_cast<uint32_t>(st.fs_ir->inputs.size()));
    fs_mix(static_cast<uint32_t>(st.fs_ir->imm.size()));
    for (const auto& io : st.fs_ir->inputs) fs_mix((static_cast<uint32_t>(io.sem) << 16) | io.index);
    for (uint32_t imm : st.fs_ir->imm) fs_mix(imm);
    for (const auto& ins : st.fs_ir->code) {
        fs_mix((static_cast<uint32_t>(ins.op) << 24) | (static_cast<uint32_t>(ins.dst.file) << 16) |
               (ins.dst.index << 8) | (ins.dst.mask << 4) | (ins.unit & 0xFu));
        fs_mix((static_cast<uint32_t>(ins.src[0].file) << 24) | (ins.src[0].index << 8) | ins.src[0].swizzle);
        fs_mix((static_cast<uint32_t>(ins.src[1].file) << 24) | (ins.src[1].index << 8) | ins.src[1].swizzle);
    }
    const uint32_t blend_key = (blend.enable ? 1u : 0u) |
                               (static_cast<uint32_t>(blend.mask & 0xFu) << 1) |
                               (static_cast<uint32_t>(blend.rgb_src & 0x1Fu) << 5) |
                               (static_cast<uint32_t>(blend.rgb_dst & 0x1Fu) << 10) |
                               (static_cast<uint32_t>(blend.alpha_src & 0x1Fu) << 15) |
                               (static_cast<uint32_t>(blend.alpha_dst & 0x1Fu) << 20) |
                               (static_cast<uint32_t>(blend.rgb_func & 0x7u) << 25) |
                               (static_cast<uint32_t>(blend.alpha_func & 0x7u) << 28);

    CompiledFrag cf{};
    uint32_t frag_off = 0u;
    uint32_t frag_size = 0u;
    bool frag_cached = false;
    for (uint32_t i = 0u; i < frag_cache_count_; ++i) {
        const auto& e = frag_cache_[i];
        if (e.fs_ir == st.fs_ir && e.ir_code_size == ir_sz && e.ir_sig == ir_sig &&
            e.blend_key == blend_key && e.blend_const == blend_const &&
            e.dst_rgba == (dst_rgba ? 1u : 0u)) {
            cf        = e.cf;
            frag_off  = e.off;
            frag_size = e.size;
            frag_cached = true;
            if (i > 0u) {
                FragCacheEntry tmp = frag_cache_[i];
                frag_cache_[i] = frag_cache_[0];
                frag_cache_[0] = tmp;
            }
            break;
        }
    }
    if (!frag_cached) {
        S::SimpleFragment sf{};
        if (sf.match(*st.fs_ir)) {
            if (sf.sampler == S::kNoRel) {
                if (!build_frag_color(blend, blend_const, dst_rgba, cf)) return dec(10u);
                cf.uses_color  = true;
                cf.color_input = sf.input;
            } else {
                if (!build_frag_tex_replace(blend, blend_const, dst_rgba, cf)) return dec(10u);
                cf.ntex         = 1u;
                cf.tex_unit[0]  = sf.sampler;
                cf.tex_input[0] = sf.input;
            }
        } else {
            uint32_t fail_reason = 0u;
            if (!compile_fragment_ir(*st.fs_ir, blend, blend_const, dst_rgba, cf, &fail_reason)) {
                return dec(11u, fail_reason);
            }
            if (cf.ntemps > 8u && cf.fast_bail != 0u) {
                prof_slow_bail_ = cf.fast_bail;
            }
        }
    }
    if (cf.has_kill && s_en && (st.ds.front.writemask != 0u || st.ds.back.writemask != 0u)) {
        // MOVC-based discard preserves color o0 but ISP still updates stencil; decline stencil-writing kills.
        return dec(11u, 0x00FF0002u);
    }
    if (cf.uses_color && cf.color_input < st.fs_ir->inputs.size() &&
        st.fs_ir->inputs[cf.color_input].sem == S::Sem::kPointCoord && draw.prim != abi::PipePrim::kPoints) {
        return dec(11u, 0x00FF0003u);
    }

    // 3. Validate constant buffer if shader uses uniforms (or dependent texture SA descriptors).
    const uint32_t* sa_src = nullptr;
    if (cf.sa_dwords > 32u) return dec(11u, 0x00FF0004u);
    if (cf.cb_vec4_count > 0u) {
        if (cf.cb_buf >= P::kMaxCbufs) return dec(11u, 0x00FF0005u);
        const auto& cb = st.cb[1][cf.cb_buf];
        if (!cb.cpu || cb.bytes < cf.cb_vec4_count * 16u) return dec(11u, 0x00FF0006u);
        sa_src = reinterpret_cast<const uint32_t*>(cb.cpu);
    }

    // 4. Switch or flush pass if target changed, draw slots are full, or a draw widens a scissored clear.
    if (pass_active_ && !same_surface(pass_color_, c)) {
        if (!flush(display, false)) return Result::kFailed;
    }
    if (pass_active_ && pass_clear_scissored_) {
        const bool inside = draw_sc_en &&
            draw_sc.x >= pass_scissor_.x && draw_sc.y >= pass_scissor_.y &&
            draw_sc.x + draw_sc.w <= pass_scissor_.x + pass_scissor_.w &&
            draw_sc.y + draw_sc.h <= pass_scissor_.y + pass_scissor_.h;
        if (!inside) {
            if (!execute_pass(false)) return Result::kFailed;
        }
    }
    if (pass_active_ && ndraws_ >= kMaxFrameDraws) {
        if (zs_en) pass_writes_depth_ = true;
        if (!execute_pass(false)) return Result::kFailed;
    }
    if (!pass_active_) {
        const bool same_res = resident_valid_ && same_surface(resident_color_, c);
        if (resident_valid_ && !same_res) {
            if (resident_presented_ || pending_present_) {
                resident_valid_ = false;
                resident_presented_ = false;
            } else {
                (void)copy_target_to_host();
            }
            resident_depth_valid_ = false;
        }
        pass_active_           = true;
        pass_color_            = c;
        pass_zs_               = zs_en ? st.zs : P::Surface{};
        pass_stride_px_        = (c.width + 31u) & ~31u;
        pass_samples_          = samples;
        pass_clear_color_en_   = false;
        pass_clear_depth_en_   = false;
        pass_clear_stencil_en_ = false;
        pass_uses_stencil_     = s_en;
        pass_needs_bg_load_    = true;
        pass_needs_z_load_     = zs_en && resident_depth_valid_ && same_surface(resident_zs_, st.zs);
        pass_writes_depth_     = (z_en && st.ds.depth_write) ||
                                 (s_en && (st.ds.front.writemask != 0u || st.ds.back.writemask != 0u));
        pass_scissor_en_       = draw_sc_en;
        pass_clear_scissored_  = false;
        pass_scissor_          = draw_sc;
        reset_pass_buffers();
    } else if (pass_scissor_en_ && !pass_clear_scissored_) {
        if (!draw_sc_en) {
            pass_scissor_en_ = false;
        } else {
            const uint32_t x0 = (draw_sc.x < pass_scissor_.x) ? draw_sc.x : pass_scissor_.x;
            const uint32_t y0 = (draw_sc.y < pass_scissor_.y) ? draw_sc.y : pass_scissor_.y;
            const uint32_t ax1 = pass_scissor_.x + pass_scissor_.w;
            const uint32_t ay1 = pass_scissor_.y + pass_scissor_.h;
            const uint32_t bx1 = draw_sc.x + draw_sc.w;
            const uint32_t by1 = draw_sc.y + draw_sc.h;
            const uint32_t x1 = (bx1 > ax1) ? bx1 : ax1;
            const uint32_t y1 = (by1 > ay1) ? by1 : ay1;
            pass_scissor_ = P::Rect{x0, y0, x1 - x0, y1 - y0};
        }
    }

    // 5. Upload textures (if any) into SGX texture pool.
    auto decline_clean = [&]() -> Result {
        if (ndraws_ == 0u && !deferred_clear_) pass_active_ = false;
        return Result::kDeclined;
    };
    DrawTexUnit tex_units[kMaxFragTexUnits]{};
    DrawTexUnit dep_tex_units[kMaxDepTexUnits]{};
    if (cf.ntex > 0u || cf.ndep_tex > 0u) {
        const uint64_t t_tex0 = dev_->time_us();
        for (uint32_t t = 0; t < cf.ntex; ++t) {
            const uint32_t unit = cf.tex_unit[t];
            if (unit >= P::kMaxUnits) {
                prof_tex_us_ += dev_->time_us() - t_tex0;
                return decline_clean();
            }
            if (!upload_texture(display, st.tex[1][unit], tex_units[t])) {
                prof_tex_us_ += dev_->time_us() - t_tex0;
                return decline_clean();
            }
        }
        for (uint32_t dt = 0; dt < cf.ndep_tex; ++dt) {
            const uint32_t unit = cf.dep_tex_unit[dt];
            if (unit >= P::kMaxUnits) {
                prof_tex_us_ += dev_->time_us() - t_tex0;
                return decline_clean();
            }
            if (!upload_texture(display, st.tex[1][unit], dep_tex_units[dt])) {
                prof_tex_us_ += dev_->time_us() - t_tex0;
                return decline_clean();
            }
        }
        prof_tex_us_ += dev_->time_us() - t_tex0;
    }

    // 6. Process vertices: try SGX535 HW T&L (USSE VS + MTE clip/viewport/cull) first,
    //    falling back to CPU T&L in the same SGX535 pass for ineligible draws.
    FrameDrawDesc hwtcl_dd{};
    uint32_t vtx_off = 0u, idx_off = 0u, idx_count = 0u, vtx_floats = 11u;
    bool cpu_flat = false;
    bool used_hwtcl = false;
    const uint64_t t_geom0 = dev_->time_us();
    if (try_append_hwtcl_draw(st, draw, cf, hwtcl_dd, idx_count)) {
        used_hwtcl = true;
        ++prof_tcl_hw_;
    } else {
        ++prof_tcl_sw_;
        const bool geom_ok = append_clipped_geom(st, draw, cf, vtx_off, idx_off, idx_count, vtx_floats, cpu_flat);
        if (!geom_ok) {
            prof_geom_us_ += dev_->time_us() - t_geom0;
            decline_mask_ |= 1u << 14;
            return decline_clean();
        }
    }
    prof_geom_us_ += dev_->time_us() - t_geom0;
    if (idx_count == 0u) {
        deferred_clear_ = false;
        ++hw_draws_;
        return Result::kSubmitted;
    }

    // 7. Upload USSE fragment shader if not already cached above.
    if (frag_off == 0u) {
        for (uint32_t i = 0u; i < frag_cache_count_; ++i) {
            const auto& e = frag_cache_[i];
            if (e.cf.ninsns == cf.ninsns && e.cf.ntemps == cf.ntemps) {
                bool match = true;
                for (uint32_t k = 0u; k < cf.ninsns; ++k) {
                    if (e.cf.code[k] != cf.code[k]) {
                        match = false;
                        break;
                    }
                }
                if (match) {
                    frag_off  = e.off;
                    frag_size = e.size;
                    break;
                }
            }
        }
    }
    if (frag_off == 0u) {
        frag_off = frame_upload_frag(dev_->usse_buf(), usse_cursor_, cf.code, cf.ninsns, frag_size);
        if (!frag_off && ndraws_ == 0u) {
            // Pool full at pass boundary: wait for in-flight 3D, then reset persistent cache cleanly and retry.
            if (!complete_pending_3d(false, 1u << 9)) return Result::kFailed;
            usse_cursor_ = kUsseFragPoolOff;
            frag_cache_count_ = 0u;
            frag_off = frame_upload_frag(dev_->usse_buf(), usse_cursor_, cf.code, cf.ninsns, frag_size);
        }
        if (!frag_off) return decline_clean();
        usse_dirty_ = true;
    }
    if (!frag_cached && frag_off != 0u) {
        FragCacheEntry ne{};
        ne.fs_ir        = st.fs_ir;
        ne.ir_code_size = ir_sz;
        ne.ir_sig       = ir_sig;
        ne.blend_key    = blend_key;
        ne.blend_const  = blend_const;
        ne.dst_rgba     = dst_rgba ? 1u : 0u;
        ne.cf           = cf;
        ne.off          = frag_off;
        ne.size         = frag_size;
        if (frag_cache_count_ < kFragCacheSize) {
            frag_cache_[frag_cache_count_++] = ne;
        } else {
            frag_cache_[kFragCacheSize - 1u] = ne;
        }
    }

    if (zs_en && !pass_zs_.valid()) pass_zs_ = st.zs;
    if (s_en) pass_uses_stencil_ = true;
    const bool s_writes = s_en && (st.ds.front.writemask != 0u || st.ds.back.writemask != 0u);
    if ((z_en && st.ds.depth_write) || s_writes) pass_writes_depth_ = true;

    // 8. Encode ISP depth/stencil/colormask state & MTE rasterizer state.
    DsaState dsa{};
    dsa.depth_enabled   = z_en;
    dsa.depth_writemask = z_en && st.ds.depth_write;
    dsa.depth_func      = map_compare(st.ds.depth_func);
    if (s_en) {
        dsa.stencil_ref      = st.ds.front.ref;
        dsa.stencil_ref_back = st.ds.back.ref;
        dsa.stencil[0].enabled   = true;
        dsa.stencil[0].func      = map_compare(st.ds.front.func);
        dsa.stencil[0].fail_op   = map_stencil_op(st.ds.front.fail);
        dsa.stencil[0].zfail_op  = map_stencil_op(st.ds.front.zfail);
        dsa.stencil[0].zpass_op  = map_stencil_op(st.ds.front.zpass);
        dsa.stencil[0].valuemask = st.ds.front.mask;
        dsa.stencil[0].writemask = st.ds.front.writemask;
        dsa.stencil[1].enabled   = true;
        dsa.stencil[1].func      = map_compare(st.ds.back.func);
        dsa.stencil[1].fail_op   = map_stencil_op(st.ds.back.fail);
        dsa.stencil[1].zfail_op  = map_stencil_op(st.ds.back.zfail);
        dsa.stencil[1].zpass_op  = map_stencil_op(st.ds.back.zpass);
        dsa.stencil[1].valuemask = st.ds.back.mask;
        dsa.stencil[1].writemask = st.ds.back.writemask;
    }

    RasterState rs{};
    rs.hw_transform     = used_hwtcl;
    rs.cull_face        = used_hwtcl
                            ? ((st.rs.cull == abi::PipeCull::kFront) ? 1u :
                               (st.rs.cull == abi::PipeCull::kBack)  ? 2u : 0u)
                            : 0u; // CPU path already culled in prepare_triangles / append_clipped_geom
    rs.front_ccw        = (st.rs.flags & abi::kPipeRsFrontCcw) != 0u;
    rs.flatshade        = !cpu_flat && ((st.rs.flags & abi::kPipeRsFlatShade) != 0u);
    rs.flatshade_first  = (st.rs.flags & abi::kPipeRsFlatFirst) != 0u;
    // krnl's kPipeRsFrontCcw is already defined in Y-down framebuffer space, so don't invert again.
    rs.target_y_flipped = false;

    FrameDrawDesc& dd = draws_[ndraws_];
    dd = {};
    if (used_hwtcl) {
        dd = hwtcl_dd;
    } else {
        dd.vtx_byte_off = vtx_off;
        dd.vtx_floats   = vtx_floats;
        dd.idx_byte_off = idx_off;
        dd.idx_count    = idx_count;
        dd.prim_type    = 0u; // TRIS
    }
    build_isp_sets(dsa, rs, blend.mask, dd.isp_ff, dd.isp_bf);
    dd.raster_word    = build_raster_word(rs);
    dd.blend_rmw          = blend_translucent(blend) || (blend.mask != 0xFu) || cf.has_kill;
    dd.color_unpacked_f32 = cf.color_unpacked_f32;
    if (active_vis_query_ && active_vis_query_->active && active_vis_query_->reg >= 0) {
        dd.vis_reg = active_vis_query_->reg;
        pass_vis_used_mask_ |= static_cast<uint8_t>(1u << static_cast<uint32_t>(active_vis_query_->reg));
        active_vis_query_->has_draws = true;
    } else {
        dd.vis_reg = -1;
    }
    dd.ntex               = cf.ntex;
    for (uint32_t t = 0; t < cf.ntex; ++t) dd.tex[t] = tex_units[t];
    dd.frag_usse_off  = frag_off;
    dd.frag_usse_size = frag_size;
    dd.frag_ntemps    = cf.ntemps;
    if (cf.sa_dwords > 0u) {
        for (uint32_t k = 0; k < cf.sa_dwords; ++k) sa_pool_[ndraws_][k] = 0u;
        const uint32_t cb_dw = cf.cb_vec4_count * 4u;
        if (sa_src && cb_dw > 0u) {
            for (uint32_t k = 0; k < cb_dw; ++k) sa_pool_[ndraws_][k] = sa_src[k];
        }
        for (uint32_t dt = 0; dt < cf.ndep_tex; ++dt) {
            const uint32_t sa_base = cf.dep_tex_sa[dt];
            sa_pool_[ndraws_][sa_base + 0u] = dep_tex_units[dt].ctl;
            sa_pool_[ndraws_][sa_base + 1u] = dep_tex_units[dt].fmt;
            sa_pool_[ndraws_][sa_base + 2u] = dep_tex_units[dt].gpu_va;
        }
        dd.sa_consts = sa_pool_[ndraws_];
        dd.sa_dwords = cf.sa_dwords;
    }

    if (dsa.depth_writemask) pass_writes_depth_ = true;

    ++ndraws_;
    deferred_clear_ = false;
    ++hw_draws_;
    return Result::kSubmitted;
}

bool Pipe::flush(fb::FbDev* display, bool slice_end) {
    if (!dev_ || !dev_->threed_ready()) return true;
    if (slice_end && pass_active_) {
        // Keep batching draws and deferred clears across command slices for offscreen back buffers.
        if (!display || !overlaps_mem(pass_color_.mem,
                                      reinterpret_cast<uintptr_t>(display->pixels),
                                      display->fb_bytes)) {
            return true;
        }
    }
    if (!pass_active_) return slice_end ? true : complete_pending_3d(true, 1u << 3);
    if (ndraws_ == 0u && deferred_clear_) {
        deferred_clear_ = false;
        if (!slice_end) {
            // Host-side flush (e.g. before a SwPipe fallback draw or occlusion query):
            // clear host color + depth directly so SwPipe sees both!
            if (!complete_pending_3d(true, 1u << 3)) return false;
            pass_active_ = false;
            if ((deferred_clear_op_.mask & abi::kPipeClearColor) != 0u) resident_valid_ = false;
            if ((deferred_clear_op_.mask & (abi::kPipeClearDepth | abi::kPipeClearStencil)) != 0u) {
                resident_depth_valid_ = false;
            }
            return gpu::sw::sw_pipe_clear(nullptr, UINT64_MAX, deferred_clear_st_, deferred_clear_op_);
        }
        return execute_pass();
    }
    if (!execute_pass()) return false;
    return slice_end ? true : complete_pending_3d(true, 1u << 3);
}

Result Pipe::present(fb::FbDev* display, uintptr_t start, uint32_t pitch, const P::Rect& r) {
    (void)pitch;
    if (!dev_ || !display || !scanout_at_surf0_ || !dev_->twod_ready()) return Result::kDeclined;
    if (pass_active_ && pass_color_.mem.vram == start &&
        pass_color_.fmt == abi::PipeFmt::kB8G8R8A8Unorm) {
        uint32_t dv_off = 0u;
        const bool is_dv = try_direct_vram_off(pass_color_, dv_off);
        const P::Surface pcol = pass_color_;
        const uint32_t pstr = is_dv ? (pass_color_.pitch / 4u) : pass_stride_px_;
        if (!execute_pass(false, true, true)) return Result::kFailed;
        if (dev_->threed_pending()) {
            pending_present_           = true;
            pending_present_display_   = display;
            pending_present_rect_      = r;
            pending_present_src_off_   = is_dv ? dv_off : (kTargetBaseVa - kSurfaceBaseVa);
            pending_present_stride_px_ = pstr;
            if (!is_dv) {
                resident_presented_    = true;
                last_presented_valid_  = true;
                last_presented_display_ = display;
                last_presented_color_  = pcol;
                last_presented_rect_   = r;
            }
            ++hw_presents_;
            return Result::kSubmitted;
        }
    } else if (pass_active_ && pass_color_.mem.vram == start) {
        if (!execute_pass(false, true, false)) return Result::kFailed;
    }
    if (!complete_pending_3d(false, 1u << 7)) return Result::kFailed;

    uint32_t src_off = 0u;
    uint32_t src_stride = 0u;
    bool from_direct = false;
    if (direct_vram_valid_ && direct_vram_color_.mem.vram == start) {
        src_off     = direct_vram_off_;
        src_stride  = direct_vram_stride_px_ * 4u;
        from_direct = true;
    } else if (resident_valid_ && resident_color_.mem.vram == start &&
               resident_color_.fmt == abi::PipeFmt::kB8G8R8A8Unorm) {
        src_off    = kTargetBaseVa - kSurfaceBaseVa;
        src_stride = resident_stride_px_ * 4u;
    } else {
        return Result::kDeclined;
    }

    const uint64_t t_pres0 = dev_->time_us();
    if (!dev_->twod_copy(0u, display->pitch, src_off, src_stride,
                         r.x, r.y, r.x, r.y, r.w, r.h, 4u, false)) {
        prof_present_us_ += dev_->time_us() - t_pres0;
        return Result::kDeclined;
    }
    prof_present_us_ += dev_->time_us() - t_pres0;
    if (!from_direct) {
        resident_presented_     = true;
        last_presented_valid_   = true;
        last_presented_display_ = display;
        last_presented_color_   = resident_color_;
        last_presented_rect_    = r;
    }
    ++hw_presents_;
    return Result::kSubmitted;
}

bool Pipe::resolve(fb::FbDev* display, uintptr_t start, uint64_t bytes) {
    if (pass_active_ && (overlaps_mem(pass_color_.mem, start, bytes) ||
                         overlaps_mem(pass_zs_.mem, start, bytes))) {
        if (ndraws_ == 0u && deferred_clear_) {
            deferred_clear_ = false;
            pass_active_ = false;
            return gpu::sw::sw_pipe_clear(nullptr, UINT64_MAX, deferred_clear_st_, deferred_clear_op_);
        }
        if (!flush(display, false)) return false;
    }
    if (direct_vram_valid_ && overlaps_mem(direct_vram_color_.mem, start, bytes)) {
        // Pixels were rendered directly into the GTT VRAM BO — just wait for SGX 3D to finish (zero memcpy!).
        if (!complete_pending_3d(true, 1u << 2)) return false;
    }
    if (resident_valid_ && overlaps_mem(resident_color_.mem, start, bytes)) {
        if (!copy_target_to_host()) return false;
        if (last_presented_valid_ && overlaps_mem(last_presented_color_.mem, start, bytes)) {
            last_presented_valid_ = false;
        }
    } else if (last_presented_valid_ && overlaps_mem(last_presented_color_.mem, start, bytes)) {
        // GL_FRONT readback after SwapBuffers: sync scanout and copy the presented rect back to the front BO.
        if (!complete_pending_3d(true, 1u << 2)) return false;
        const auto* disp = last_presented_display_ ? last_presented_display_ : display;
        const auto& s = last_presented_color_;
        const auto& r = last_presented_rect_;
        if (disp && disp->pixels && fb::raster32::valid_surface(s) &&
            r.x < disp->width && r.y < disp->height && r.x < s.width && r.y < s.height) {
            const uint32_t cw = (r.w < disp->width - r.x) ? r.w : (disp->width - r.x);
            const uint32_t ch = (r.h < disp->height - r.y) ? r.h : (disp->height - r.y);
            const uint32_t rw = (cw < s.width - r.x) ? cw : (s.width - r.x);
            const uint32_t rh = (ch < s.height - r.y) ? ch : (s.height - r.y);
            const auto* fb_base = reinterpret_cast<const volatile uint8_t*>(disp->pixels);
            for (uint32_t y = 0u; y < rh; ++y) {
                const auto* srow = reinterpret_cast<const volatile uint32_t*>(
                    fb_base + static_cast<size_t>(r.y + y) * disp->pitch + static_cast<size_t>(r.x) * 4u);
                auto* drow = reinterpret_cast<uint32_t*>(fb::raster32::at(s, r.x, r.y + y));
                for (uint32_t x = 0u; x < rw; ++x) drow[x] = srow[x];
            }
        }
        last_presented_valid_ = false;
    }
    if (resident_depth_valid_ && overlaps_mem(resident_zs_.mem, start, bytes)) {
        if (!copy_depth_to_host()) return false;
    }
    return true;
}

void Pipe::discard(fb::FbDev* display, uintptr_t start, uint64_t bytes) {
    if (last_presented_valid_ && overlaps_mem(last_presented_color_.mem, start, bytes)) {
        last_presented_valid_ = false;
    }
    if (pass_active_ && (overlaps_mem(pass_color_.mem, start, bytes) ||
                         overlaps_mem(pass_zs_.mem, start, bytes))) {
        (void)flush(display, false);
    }
    const bool hit_col = resident_valid_ && overlaps_mem(resident_color_.mem, start, bytes);
    const bool hit_dv  = direct_vram_valid_ && overlaps_mem(direct_vram_color_.mem, start, bytes);
    const bool hit_zs  = resident_depth_valid_ && overlaps_mem(resident_zs_.mem, start, bytes);
    if (hit_col || hit_dv || hit_zs) {
        (void)complete_pending_3d(true, 1u << 4);
        if (hit_col) {
            resident_valid_ = false;
            resident_cpu_inval_ = false;
        }
        if (hit_dv) {
            direct_vram_valid_ = false;
        }
        if (hit_zs) {
            resident_depth_valid_ = false;
            resident_zs_cpu_inval_ = false;
        }
    }
    if (deferred_clear_ && (overlaps_mem(deferred_clear_st_.color[0].mem, start, bytes) ||
                            overlaps_mem(deferred_clear_st_.zs.mem, start, bytes))) {
        deferred_clear_ = false;
    }
    // Evict any cached texture overlapping the modified/freed memory range.
    if (bytes > 0u) {
        for (uint32_t i = 0u; i < tex_cache_count_; ) {
            const auto& e = tex_cache_[i];
            if (e.mem_start < start + bytes && start < e.mem_start + e.mem_size) {
                tex_cache_[i] = tex_cache_[--tex_cache_count_];
            } else {
                ++i;
            }
        }
    }
}

P::Query* Pipe::query_create(abi::PipeQueryType type, uint32_t stream) {
    if (!dev_ || !dev_->threed_ready() || stream != 0u) return nullptr;
    if (type != abi::PipeQueryType::kSamplesPassed) return nullptr;
    for (uint32_t i = 0u; i < kMaxQueries; ++i) {
        if (!queries_[i].in_use) {
            queries_[i] = {};
            queries_[i].in_use = true;
            return reinterpret_cast<P::Query*>(&queries_[i]);
        }
    }
    return nullptr;
}

void Pipe::query_destroy(P::Query* pq) {
    if (!pq) return;
    auto* q = reinterpret_cast<SgxQuery*>(pq);
    if (active_vis_query_ == q) active_vis_query_ = nullptr;
    q->in_use = false;
    q->active = false;
    q->reg = -1;
}

bool Pipe::query_begin(P::Query* pq) {
    if (!pq || !dev_) return false;
    auto* q = reinterpret_cast<SgxQuery*>(pq);
    if (!q->in_use || q->active) return false;

    // If this query is being resumed while its previous interval is still unsubmitted/in-flight,
    // flush and latch that interval into q->accum before allocating a register for the new interval.
    if (!q->resolved && q->reg >= 0) {
        if (pass_active_ && (pass_vis_used_mask_ & (1u << static_cast<uint32_t>(q->reg))) != 0u) {
            if (!execute_pass(false, false, false)) return false;
        }
        if (!q->resolved && dev_->threed_pending()) {
            if (!complete_pending_3d(false, 1u << 9)) return false;
        }
        if (!q->resolved && q->reg >= 0) {
            const uint64_t now = dev_->vistest_accum(static_cast<uint32_t>(q->reg));
            if (now >= q->start_count) q->accum += (now - q->start_count);
            q->resolved = true;
            q->reg = -1;
        }
    }

    // Pick a free hardware visibility counter (0..7) not used by any draw in the current unsubmitted pass
    // and not held by an unresolved ended query. Flush if all 8 registers are busy.
    auto reg_busy = [&](uint32_t r) -> bool {
        if ((pass_vis_used_mask_ & (1u << r)) != 0u) return true;
        for (uint32_t i = 0u; i < kMaxQueries; ++i) {
            if (queries_[i].in_use && !queries_[i].resolved && queries_[i].reg == static_cast<int8_t>(r)) {
                return true;
            }
        }
        return false;
    };

    int8_t chosen = -1;
    for (uint32_t k = 0u; k < kIspVistestRegs; ++k) {
        const uint32_t r = (next_vis_reg_ + k) % kIspVistestRegs;
        if (!reg_busy(r)) {
            chosen = static_cast<int8_t>(r);
            next_vis_reg_ = static_cast<uint8_t>((r + 1u) % kIspVistestRegs);
            break;
        }
    }
    if (chosen < 0) {
        // All 8 visibility registers are in use in this pass or pending: flush synchronously to harvest them.
        if (pass_active_) {
            if (!execute_pass(false, false, false)) return false;
        }
        if (!complete_pending_3d(false, 1u << 9)) return false;
        chosen = 0;
        next_vis_reg_ = 1u;
    } else if (dev_->threed_pending() && (pending_vis_mask_ & (1u << static_cast<uint32_t>(chosen))) != 0u) {
        if (!complete_pending_3d(false, 1u << 9)) return false;
    }

    q->reg = chosen;
    q->active = true;
    q->has_draws = false;
    q->resolved = false;
    q->lost = false;
    q->start_count = dev_->vistest_accum(static_cast<uint32_t>(chosen));
    q->end_pass_seq = 0u;
    active_vis_query_ = q;
    return true;
}

bool Pipe::query_end(P::Query* pq) {
    if (!pq || !dev_) return false;
    auto* q = reinterpret_cast<SgxQuery*>(pq);
    if (!q->in_use || !q->active) return false;
    q->active = false;
    if (active_vis_query_ == q) active_vis_query_ = nullptr;

    if (q->lost) {
        q->resolved = true;
        q->reg = -1;
        return true;
    }
    if (!q->has_draws) {
        q->resolved = true;
        q->reg = -1;
        return true;
    }
    // If the pass containing q's draws has not been submitted yet, record pass_seq_ so it latches on completion.
    // If it was already submitted and completed synchronously, latch immediately.
    if (pass_active_ && (pass_vis_used_mask_ & (1u << static_cast<uint32_t>(q->reg))) != 0u) {
        q->end_pass_seq = pass_seq_;
    } else if (dev_->threed_pending() && (pending_vis_mask_ & (1u << static_cast<uint32_t>(q->reg))) != 0u) {
        q->end_pass_seq = pass_seq_;
    } else {
        const uint64_t now = dev_->vistest_accum(static_cast<uint32_t>(q->reg));
        if (now >= q->start_count) q->accum += (now - q->start_count);
        q->resolved = true;
        q->reg = -1;
    }
    return true;
}

fb::QueryState Pipe::query_result(fb::FbDev*, P::Query* pq, bool wait, uint64_t& value) {
    value = 0u;
    if (!pq || !dev_) return fb::QueryState::kLost;
    auto* q = reinterpret_cast<SgxQuery*>(pq);
    if (!q->in_use || q->lost) return fb::QueryState::kLost;

    if (!q->resolved) {
        if (pass_active_ && q->reg >= 0 && (pass_vis_used_mask_ & (1u << static_cast<uint32_t>(q->reg))) != 0u) {
            if (!execute_pass(false, false, !wait)) {
                q->lost = true;
                q->resolved = true;
                q->reg = -1;
                return fb::QueryState::kLost;
            }
        }
        if (!q->resolved && dev_->threed_pending()) {
            if (!wait) {
                bool ok = true;
                if (!poll_pending_3d(ok)) return fb::QueryState::kPending;
                if (!ok || q->lost) {
                    q->lost = true;
                    q->resolved = true;
                    q->reg = -1;
                    return fb::QueryState::kLost;
                }
            } else if (!complete_pending_3d(false, 1u << 9) || q->lost) {
                q->lost = true;
                q->resolved = true;
                q->reg = -1;
                return fb::QueryState::kLost;
            }
        }
        if (q->lost) return fb::QueryState::kLost;
        if (!q->resolved && q->reg >= 0) {
            const uint64_t now = dev_->vistest_accum(static_cast<uint32_t>(q->reg));
            if (now >= q->start_count) q->accum += (now - q->start_count);
            q->resolved = true;
            q->reg = -1;
        }
    }
    if (q->lost) return fb::QueryState::kLost;
    value = q->accum;
    return fb::QueryState::kReady;
}

} // namespace pvr::sgx
