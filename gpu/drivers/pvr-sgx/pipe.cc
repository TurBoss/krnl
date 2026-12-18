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
        case abi::PipeFmt::kB8G8R8A8Unorm: return kFmt8888;
        case abi::PipeFmt::kR8G8B8A8Unorm: return kFmtBgr8888;
        case abi::PipeFmt::kB5G6R5Unorm:   return kFmt565;
        case abi::PipeFmt::kR8Unorm:       return kFmtA8;
        default: ok = false; return kFmt8888;
    }
}

inline uint32_t pack_argb8888(const float rgba[4]) {
    auto ch = [](float v) -> uint32_t {
        if (v <= 0.0f) return 0u;
        if (v >= 1.0f) return 255u;
        return static_cast<uint32_t>(v * 255.0f + 0.5f);
    };
    return (ch(rgba[3]) << 24) | (ch(rgba[0]) << 16) | (ch(rgba[1]) << 8) | ch(rgba[2]);
}

// Clip polygon in homogeneous clip space against one plane `dot(clip, plane) >= 0`.
struct ClipVert {
    float pos[4];       // clip-space x, y, z, w
    float attr[3][4];   // up to 3 vec4 attributes (color, uv0, uv1)
};

uint32_t clip_poly_plane(const ClipVert* in, uint32_t nin, ClipVert* out,
                         uint32_t plane, uint32_t nattr, bool half_z) {
    if (nin == 0u) return 0u;
    auto dist = [plane, half_z](const ClipVert& v) -> float {
        switch (plane) {
            case 0u: return v.pos[0] + v.pos[3];                        // x >= -w
            case 1u: return v.pos[3] - v.pos[0];                        // x <=  w
            case 2u: return v.pos[1] + v.pos[3];                        // y >= -w
            case 3u: return v.pos[3] - v.pos[1];                        // y <=  w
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
    reset_pass_buffers();
    return dev_ && dev_->threed_ready();
}

void Pipe::attach(fb::FbDev& fb) {
    g_active_pipe         = this;
    fb.pipe_raster        = hook_raster;
    fb.pipe_raster_clear  = hook_clear;
    fb.pipe_raster_flush  = hook_flush;
    fb.pipe_raster_present = scanout_at_surf0_ ? hook_present : nullptr;
    fb.pipe_resolve_host  = hook_resolve;
    fb.pipe_discard_host  = hook_discard;
    fb.hw_3d_accel        = true;
    fb.hw_depth24         = true;
}

void Pipe::reset_pass_buffers() {
    ndraws_          = 0u;
    vtx_cursor_      = kVtxDataOff;
    idx_cursor_      = kVtxIdxOff;
    tex_cursor_      = 4096u;
    tex_cache_count_ = 0u;
}

bool Pipe::copy_target_to_host() {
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
    for (uint32_t y = 0; y < s.height; ++y) {
        uint8_t* dst = fb::raster32::at(s, 0u, y);
        const uint8_t* srow = src + static_cast<size_t>(y) * src_pitch;
        __builtin_memcpy(dst, srow, row_bytes);
    }
    resident_valid_ = false;
    return true;
}

bool Pipe::copy_depth_to_host() {
    if (!resident_depth_valid_ || !dev_ || !dev_->depth_buf()) return true;
    const auto& s = resident_zs_;
    if (!fb::raster32::valid_surface(s) || s.fmt != abi::PipeFmt::kZ24UnormS8Uint) {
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
    for (uint32_t y = 0; y < s.height; ++y) {
        uint8_t* dst = fb::raster32::at(s, 0u, y);
        const uint8_t* srow = src + static_cast<size_t>(y) * src_pitch;
        __builtin_memcpy(dst, srow, row_bytes);
    }
    resident_depth_valid_ = false;
    return true;
}

bool Pipe::copy_host_to_target(const P::Surface& surf) {
    if (!dev_ || !fb::raster32::valid_surface(surf)) return false;
    const uint32_t sp = (surf.width + 31u) & ~31u;
    const uint32_t bytes = sp * surf.height * 4u;
    if (!dev_->ensure_target_buf(bytes)) return false;
    uint8_t* dst = dev_->target_buf();
    const uint32_t dst_pitch = sp * 4u;
    const uint32_t row_bytes = surf.width * 4u;
    for (uint32_t y = 0; y < surf.height; ++y) {
        const uint8_t* srow = fb::raster32::at(surf, 0u, y);
        __builtin_memcpy(dst + static_cast<size_t>(y) * dst_pitch, srow, row_bytes);
    }
    dev_->clean_cache(dst, bytes);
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

bool Pipe::execute_pass(bool for_cpu_read) {
    if (!pass_active_ || !dev_) return true;
    if (ndraws_ == 0u && !pass_clear_color_en_) {
        pass_active_ = false;
        return true;
    }

    const uint32_t w = pass_color_.width;
    const uint32_t h = pass_color_.height;
    const uint32_t sp = pass_stride_px_;
    if (!dev_->ensure_target_buf(sp * h * 4u)) {
        pass_active_ = false;
        reset_pass_buffers();
        return false;
    }
    const uint32_t z_bytes = ((w + 15u) & ~15u) * ((h + 15u) & ~15u) * 4u;
    if (!dev_->ensure_depth_buf(z_bytes)) {
        pass_active_ = false;
        reset_pass_buffers();
        return false;
    }

    // If this pass draws over existing host pixels (no clear and not already resident in target_buf),
    // upload the host pixels into target_buf first so SGX's loadback background object preserves them!
    if (pass_needs_bg_load_) {
        if (!(resident_valid_ && same_surface(resident_color_, pass_color_) && resident_stride_px_ == sp)) {
            if (!copy_host_to_target(pass_color_)) {
                pass_active_ = false;
                reset_pass_buffers();
                return false;
            }
        }
    }

    // If this pass uses depth without clearing it and depth is not already resident in depth_buf,
    // upload host depth to depth_buf and enable ZLS load so untouched tiles keep their host depth!
    bool load_z = pass_needs_z_load_;
    if (pass_zs_.valid() && !pass_clear_depth_en_ && !load_z) {
        if (copy_host_to_depth(pass_zs_)) {
            load_z = true;
        }
    }

    // Clean any uploaded textures in tex_buf_
    if (tex_cursor_ > 4096u) {
        dev_->clean_tex(4096u, tex_cursor_ - 4096u);
    }

    FrameConfig cfg{};
    cfg.width          = w;
    cfg.height         = h;
    cfg.stride_px      = sp;
    cfg.target_fmt     = (pass_color_.fmt == abi::PipeFmt::kR8G8B8A8Unorm) ? kFmtBgr8888 : kFmt8888;
    cfg.target_va      = kTargetBaseVa;
    cfg.depth_va       = kDepthBaseVa;
    cfg.dummy_tex_va   = kTexBaseVa;
    cfg.clear_color_en = pass_clear_color_en_;
    cfg.clear_color    = pass_clear_color_;
    const bool store_z = pass_zs_.valid() && (pass_writes_depth_ || pass_clear_depth_en_);
    cfg.clear_depth_en = pass_clear_depth_en_;
    cfg.clear_depth    = pass_clear_depth_;
    cfg.store_depth    = store_z;
    cfg.load_depth     = load_z;
    cfg.scissor_en       = pass_scissor_en_;
    cfg.sc_x             = pass_scissor_.x;
    cfg.sc_y             = pass_scissor_.y;
    cfg.sc_w             = pass_scissor_.w;
    cfg.sc_h             = pass_scissor_.h;
    cfg.vtx_dirty_bytes  = (vtx_cursor_ > kVtxDataOff) ? (vtx_cursor_ - kVtxDataOff) : 0u;
    cfg.idx_dirty_bytes  = (idx_cursor_ > kVtxIdxOff) ? (idx_cursor_ - kVtxIdxOff) : 0u;
    cfg.usse_dirty_bytes = usse_dirty_ ? (usse_cursor_ - kUsseFragPoolOff) : 0u;
    cfg.inval_target_cpu = for_cpu_read;

    const bool ok = dev_->submit_3d(cfg, draws_, ndraws_);
    usse_dirty_ = false;
    if (ok) {
        resident_valid_        = true;
        resident_cpu_inval_    = for_cpu_read;
        resident_color_        = pass_color_;
        resident_stride_px_    = sp;
        if (store_z) {
            resident_depth_valid_  = true;
            resident_zs_cpu_inval_ = false;
            resident_zs_           = pass_zs_;
        }
    }

    pass_active_ = false;
    pass_clear_color_en_ = false;
    pass_clear_depth_en_ = false;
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
    if (t.target != abi::PipeTexTarget::k2D || t.driver_layout || t.driver_zs || t.samples > 1u || t.stencil) {
        return false;
    }
    if (t.base_level != 0u || (s.mip != abi::PipeMipFilter::kNone && t.levels > 1u && t.max_level > t.base_level)) {
        return false;
    }
    if (s.compare != abi::kPipeNone || s.unnormalized || s.cube_faces) return false;
    if (t.swizzle[0] != abi::kPipeSwzR || t.swizzle[1] != abi::kPipeSwzG ||
        t.swizzle[2] != abi::kPipeSwzB || t.swizzle[3] != abi::kPipeSwzA) {
        return false;
    }
    if (t.width == 0u || t.height == 0u || t.width > 2048u || t.height > 2048u) return false;
    if (!t.mem.vram || t.mem.vram > UINTPTR_MAX) return false;

    // If this texture's backing buffer was just rendered to by SGX (FBO RTT), flush & resolve it first!
    if (pass_active_ && overlaps_mem(pass_color_.mem, t.mem.vram, t.mem.size)) {
        if (!flush(display, false)) return false;
    }
    if (resident_valid_ && overlaps_mem(resident_color_.mem, t.mem.vram, t.mem.size)) {
        if (!copy_target_to_host()) return false;
    }

    bool fmt_ok = true;
    const uint32_t hw_fmt = map_tex_fmt(t.fmt, fmt_ok);
    if (!fmt_ok) return false;
    const uint32_t bpp = format_bpp(hw_fmt);
    const uint32_t hw_stride = linear_stride(hw_fmt, t.width);
    const uint32_t src_pitch = P::linear_pitch(t, t.base_level);
    const uint64_t src_off = P::linear_offset(t, t.base_level, t.first_layer);
    const uint32_t row_bytes = t.width * bpp;
    if (src_off + static_cast<uint64_t>(t.height - 1u) * src_pitch + row_bytes > t.mem.size) {
        return false;
    }

    const auto* src_base = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(t.mem.vram + src_off));
    uint32_t gpu_va = 0u;
    for (uint32_t i = 0u; i < tex_cache_count_; ++i) {
        const auto& e = tex_cache_[i];
        if (e.src_base == src_base && e.width == t.width && e.height == t.height &&
            e.src_pitch == src_pitch && e.hw_fmt == hw_fmt) {
            gpu_va = e.gpu_va;
            break;
        }
    }
    if (gpu_va == 0u) {
        const uint32_t hw_bytes = hw_stride * t.height;
        const uint32_t aligned_off = (tex_cursor_ + 63u) & ~63u;
        if (aligned_off + hw_bytes > dev_->tex_bytes()) return false;
        uint8_t* dst_base = dev_->tex_buf() + aligned_off;
        for (uint32_t y = 0; y < t.height; ++y) {
            __builtin_memcpy(dst_base + static_cast<size_t>(y) * hw_stride,
                             src_base + static_cast<size_t>(y) * src_pitch,
                             row_bytes);
        }
        gpu_va = kTexBaseVa + aligned_off;
        tex_cursor_ = aligned_off + hw_bytes;
        if (tex_cache_count_ < kTexCacheSize) {
            tex_cache_[tex_cache_count_++] = TexCacheEntry{src_base, t.width, t.height, src_pitch, hw_fmt, gpu_va};
        }
    }

    bool wrap_ok = true;
    SurfaceDesc sd{};
    sd.w         = t.width;
    sd.h         = t.height;
    sd.stride    = hw_stride;
    sd.format    = hw_fmt;
    sd.umode     = map_wrap(s.wrap[0], wrap_ok);
    sd.vmode     = map_wrap(s.wrap[1], wrap_ok);
    sd.minfilter = (s.min == abi::PipeFilter::kLinear) ? kFilterLinear : kFilterNearest;
    sd.magfilter = (s.mag == abi::PipeFilter::kLinear) ? kFilterLinear : kFilterNearest;
    if (!wrap_ok) return false;

    uint32_t w0 = 0u, w1 = 0u;
    if (!tex_state_mode(w0, w1, sd, kTexCtlCapture)) return false;

    out_unit.gpu_va = gpu_va;
    out_unit.ctl    = w0;
    out_unit.fmt    = w1;
    return true;
}

bool Pipe::append_clipped_geom(const P::State& st, const P::Draw& draw,
                               const CompiledFrag& cf, uint32_t& out_vtx_off, uint32_t& out_idx_off,
                               uint32_t& out_idx_count, uint32_t& out_vtx_floats, bool& out_cpu_flat) {
    out_cpu_flat = false;
    const uint32_t ntex = cf.ntex;
    const uint32_t vtx_floats = record_floats(8u + 3u * (ntex ? ntex : 1u));
    const uint32_t vtx_bytes_each = vtx_floats * 4u;

    // Fast path: color-only draws (e.g. glgears!) use krnl's shared prepare_triangles()
    // with a persistent RasterBatch to avoid per-draw kMap/kUnmap syscalls.
    if (ntex == 0u && cf.uses_color && gpu::sw::can_prepare_triangles(st, draw)) {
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

    // General path: textured & multi-varying draws via prepare_geometry() + frustum clip + viewport.
    uint8_t params[3]{};
    uint32_t nparams = 0u;
    int col_param = -1;
    int tex_param[kMaxFragTexUnits] = { -1, -1 };
    if (cf.uses_color) {
        col_param = static_cast<int>(nparams);
        params[nparams++] = static_cast<uint8_t>(cf.color_input);
    }
    for (uint32_t t = 0; t < ntex; ++t) {
        tex_param[t] = static_cast<int>(nparams);
        params[nparams++] = static_cast<uint8_t>(cf.tex_input[t]);
    }

    geom_batch_.nparams   = nparams;
    geom_batch_.params    = params;
    geom_batch_.max_verts = 32768u;
    if (!gpu::sw::prepare_geometry(nullptr, UINT64_MAX, st, draw, geom_batch_)) return false;
    auto& gb = geom_batch_;

    const uint32_t stride_f = 4u + 4u * nparams;
    const auto& vp = st.vp;
    const bool half_z = (st.rs.flags & abi::kPipeRsClipHalfZ) != 0u;
    const bool ccw = (st.rs.flags & abi::kPipeRsFrontCcw) != 0u;
    const auto cull = st.rs.cull;

    const uint32_t vtx_off = (vtx_cursor_ + 15u) & ~15u;
    const uint32_t idx_off = (idx_cursor_ + 3u) & ~3u;
    uint32_t nv = 0u;

    auto emit_tri = [&](const ClipVert& a, const ClipVert& b, const ClipVert& c) -> bool {
        ClipVert buf0[12], buf1[12];
        buf0[0] = a; buf0[1] = b; buf0[2] = c;
        uint32_t n = 3u;
        for (uint32_t pl = 0; pl < 6u; ++pl) {
            n = clip_poly_plane((pl & 1u) ? buf1 : buf0, n, (pl & 1u) ? buf0 : buf1, pl, nparams, half_z);
            if (n < 3u) return true;
        }
        const ClipVert* poly = buf0;

        // Fan-triangulate the clipped polygon into SGX screen-space vertices.
        for (uint32_t k = 1u; k + 1u < n; ++k) {
            const ClipVert* tv[3] = { &poly[0], &poly[k], &poly[k + 1u] };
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
            if (cull != abi::PipeCull::kNone) {
                const float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sy[1] - sy[0]) * (sx[2] - sx[0]);
                const bool front = ccw ? (area < 0.0f) : (area > 0.0f);
                if (cull == abi::PipeCull::kFrontAndBack) continue;
                if (cull == abi::PipeCull::kBack && !front) continue;
                if (cull == abi::PipeCull::kFront && front) continue;
            }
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
                if (col_param >= 0) {
                    const float* col = tv[j]->attr[col_param];
                    o[4] = col[0]; o[5] = col[1]; o[6] = col[2]; o[7] = col[3];
                } else {
                    o[4] = 1.0f; o[5] = 1.0f; o[6] = 1.0f; o[7] = 1.0f;
                }
                for (uint32_t t = 0; t < ntex; ++t) {
                    const float* uv = tv[j]->attr[tex_param[t]];
                    o[8u + t * 3u + 0u] = uv[0];
                    o[8u + t * 3u + 1u] = uv[1];
                    o[8u + t * 3u + 2u] = 1.0f;
                }
                const uint32_t written = 8u + 3u * ntex;
                for (uint32_t pad = written; pad < vtx_floats; ++pad) o[pad] = 0.0f;
                idst[nv + j] = static_cast<uint16_t>(nv + j);
            }
            nv += 3u;
        }
        return true;
    };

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
        if (sp.prim != abi::PipePrim::kTriangles) return false;
        for (uint32_t i = 0; i + 2u < sp.count; i += 3u) {
            if (!emit_tri(load_cv(sp.first + i), load_cv(sp.first + i + 1u), load_cv(sp.first + i + 2u))) {
                return false;
            }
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
    if (st.ncolor != 1u || P::target_samples(st) != 1u || st.stencil.valid()) return Result::kDeclined;

    const auto& c = st.color[0];
    if (!fb::raster32::valid_surface(c) || c.width > 2048u || c.height > 2048u) return Result::kDeclined;
    if (c.fmt != abi::PipeFmt::kB8G8R8A8Unorm) return Result::kDeclined;
    if ((op.mask & abi::kPipeClearStencil) != 0u) return Result::kDeclined;
    if ((op.mask & abi::kPipeClearColor) == 0u) return Result::kDeclined;
    if (!(op.mask & abi::kPipeClearNoMasks) && st.blend[0].color_mask != 0xFu) return Result::kDeclined;

    if (st.scissor_en) {
        const auto& sc = st.scissor;
        if (sc.x != 0u || sc.y != 0u || sc.w != c.width || sc.h != c.height) return Result::kDeclined;
    }

    // Flush any prior pass on a different surface.
    if (pass_active_ && !same_surface(pass_color_, c)) {
        if (!flush(display, false)) return Result::kFailed;
    }
    if (resident_valid_ && !same_surface(resident_color_, c)) {
        (void)copy_target_to_host();
    }

    // Discard any pending draws for this same surface since a full clear overwrites them.
    reset_pass_buffers();
    pass_active_         = true;
    pass_color_          = c;
    pass_stride_px_      = (c.width + 31u) & ~31u;
    pass_clear_color_en_ = true;
    pass_clear_color_    = pack_argb8888(op.color);
    pass_clear_depth_en_ = (op.mask & abi::kPipeClearDepth) != 0u;
    pass_clear_depth_    = pass_clear_depth_en_ ? op.depth : 1.0f;
    pass_zs_             = (pass_clear_depth_en_ && st.zs.valid()) ? st.zs : P::Surface{};
    pass_needs_bg_load_  = false;
    pass_needs_z_load_   = false;
    pass_writes_depth_   = false;
    pass_scissor_en_      = false;
    resident_valid_       = false;
    resident_depth_valid_ = false;
    resident_cpu_inval_   = false;

    deferred_clear_      = true;
    deferred_clear_st_   = st;
    deferred_clear_op_   = op;
    ++hw_clears_;
    return Result::kSubmitted;
}

Result Pipe::raster(fb::FbDev* display, const P::State& st, const P::Draw& draw) {
    if (!dev_ || !dev_->threed_ready()) return Result::kDeclined;
    if (!st.fs_ir || !st.vs_ir || st.gs || st.gs_ir || st.tcs || st.tcs_ir || st.tes || st.tes_ir) {
        return Result::kDeclined;
    }
    if (st.so.nbuf || st.views != 1u || st.ncolor != 1u || P::target_samples(st) != 1u) return Result::kDeclined;
    if (draw.instances != 1u || draw.prim < abi::PipePrim::kTriangles || draw.prim > abi::PipePrim::kPolygon) {
        return Result::kDeclined;
    }
    if (st.rs.poly_front != abi::PipePolyMode::kFill || st.rs.poly_back != abi::PipePolyMode::kFill) {
        return Result::kDeclined;
    }
    if (!(st.ms.mask & 1u) || st.ms.alpha_to_coverage || st.ms.alpha_to_one) return Result::kDeclined;
    if (st.ds.stencil || st.ds.bounds || st.stencil.valid()) return Result::kDeclined;
    if (st.rs.clip_mask != 0u || (st.rs.flags & (abi::kPipeRsDepthClamp | abi::kPipeRsDiscard |
                                                 abi::kPipeRsPolyStipple | abi::kPipeRsOffsetFill)) != 0u) {
        return Result::kDeclined;
    }

    const auto& c = st.color[0];
    if (!fb::raster32::valid_surface(c) || c.width > 2048u || c.height > 2048u) return Result::kDeclined;
    if (c.fmt != abi::PipeFmt::kB8G8R8A8Unorm) return Result::kDeclined;

    // SGX535 RENDBOX scissor is 16x16 tile-granular; decline non-tile-aligned sub-surface scissor to SwPipe.
    bool want_scissor = false;
    P::Rect want_sc_rect{};
    if (st.scissor_en) {
        const auto& sc = st.scissor;
        if (sc.x != 0u || sc.y != 0u || sc.w != c.width || sc.h != c.height) {
            if ((sc.x & 15u) != 0u || (sc.y & 15u) != 0u ||
                ((sc.x + sc.w) < c.width && ((sc.x + sc.w) & 15u) != 0u) ||
                ((sc.y + sc.h) < c.height && ((sc.y + sc.h) & 15u) != 0u)) {
                return Result::kDeclined;
            }
            want_scissor = true;
            want_sc_rect = sc;
        }
    }

    const bool z_en = st.ds.depth_test && st.zs.valid();
    if (z_en) {
        if (!fb::raster32::valid_surface(st.zs) || st.zs.fmt != abi::PipeFmt::kZ24UnormS8Uint ||
            st.zs.width != c.width || st.zs.height != c.height) {
            return Result::kDeclined;
        }
    }

    // 1. Validate blend state.
    BlendDesc blend{};
    if (!translate_blend(st.blend[0], blend)) return Result::kDeclined;
    const uint32_t blend_const = blend_const_pack(st.blend_color);
    const bool dst_rgba = (c.fmt == abi::PipeFmt::kR8G8B8A8Unorm);

    // 2. Match or compile fragment shader to SGX535 USSE machine code.
    CompiledFrag cf{};
    S::SimpleFragment sf{};
    if (sf.match(*st.fs_ir)) {
        if (sf.sampler == S::kNoRel) {
            if (!build_frag_color(blend, blend_const, dst_rgba, cf)) return Result::kDeclined;
            cf.uses_color  = true;
            cf.color_input = sf.input;
        } else {
            if (!build_frag_tex_replace(blend, blend_const, dst_rgba, cf)) return Result::kDeclined;
            cf.ntex         = 1u;
            cf.tex_unit[0]  = sf.sampler;
            cf.tex_input[0] = sf.input;
        }
    } else {
        if (!compile_fragment_ir(*st.fs_ir, blend, blend_const, dst_rgba, cf)) {
            return Result::kDeclined;
        }
    }

    // 3. Validate constant buffer if shader uses uniforms.
    const uint32_t* sa_src = nullptr;
    if (cf.sa_dwords > 0u) {
        if (cf.sa_dwords > 32u || cf.cb_buf >= P::kMaxCbufs) return Result::kDeclined;
        const auto& cb = st.cb[1][cf.cb_buf];
        if (!cb.cpu || cb.bytes < cf.sa_dwords * 4u) return Result::kDeclined;
        sa_src = reinterpret_cast<const uint32_t*>(cb.cpu);
    }

    // 4. Switch or flush pass if target changed, scissor changed, or draw slots are full.
    if (pass_active_ && !same_surface(pass_color_, c)) {
        if (!flush(display, false)) return Result::kFailed;
    }
    const bool scissor_diff = pass_active_ && ndraws_ > 0u &&
        (want_scissor != pass_scissor_en_ ||
         (want_scissor && (want_sc_rect.x != pass_scissor_.x || want_sc_rect.y != pass_scissor_.y ||
                           want_sc_rect.w != pass_scissor_.w || want_sc_rect.h != pass_scissor_.h)));
    if (pass_active_ && (ndraws_ >= kMaxFrameDraws || scissor_diff)) {
        if (z_en) pass_writes_depth_ = true;
        if (!execute_pass(false)) return Result::kFailed;
    }
    if (!pass_active_) {
        const bool same_res = resident_valid_ && same_surface(resident_color_, c);
        if (resident_valid_ && !same_res) {
            (void)copy_target_to_host();
            resident_depth_valid_ = false;
        }
        pass_active_         = true;
        pass_color_          = c;
        pass_zs_             = z_en ? st.zs : P::Surface{};
        pass_stride_px_      = (c.width + 31u) & ~31u;
        pass_clear_color_en_ = false;
        pass_clear_depth_en_ = false;
        pass_needs_bg_load_  = true;
        pass_needs_z_load_   = z_en && resident_depth_valid_ && same_surface(resident_zs_, st.zs);
        pass_writes_depth_   = z_en && st.ds.depth_write;
        pass_scissor_en_     = want_scissor;
        pass_scissor_        = want_sc_rect;
        reset_pass_buffers();
    } else if (ndraws_ == 0u) {
        pass_scissor_en_ = want_scissor;
        pass_scissor_    = want_sc_rect;
    }

    // 5. Upload textures (if any) into SGX texture pool.
    auto decline_clean = [&]() -> Result {
        if (ndraws_ == 0u && !deferred_clear_) pass_active_ = false;
        return Result::kDeclined;
    };
    DrawTexUnit tex_units[kMaxFragTexUnits]{};
    for (uint32_t t = 0; t < cf.ntex; ++t) {
        const uint32_t unit = cf.tex_unit[t];
        if (unit >= P::kMaxUnits) return decline_clean();
        if (!upload_texture(display, st.tex[1][unit], tex_units[t])) {
            return decline_clean();
        }
    }

    // 6. Process vertices & clip triangles into SGX vertex/index buffers.
    uint32_t vtx_off = 0u, idx_off = 0u, idx_count = 0u, vtx_floats = 11u;
    bool cpu_flat = false;
    if (!append_clipped_geom(st, draw, cf, vtx_off, idx_off, idx_count, vtx_floats, cpu_flat)) {
        return decline_clean();
    }
    if (idx_count == 0u) {
        deferred_clear_ = false;
        ++hw_draws_;
        return Result::kSubmitted;
    }

    // 7. Look up or upload USSE fragment shader in persistent cross-frame cache.
    uint32_t frag_size = 0u;
    uint32_t frag_off = 0u;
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
    if (frag_off == 0u) {
        frag_off = frame_upload_frag(dev_->usse_buf(), usse_cursor_, cf.code, cf.ninsns, frag_size);
        if (!frag_off && ndraws_ == 0u) {
            // Pool full at pass boundary: reset persistent cache cleanly and retry.
            usse_cursor_ = kUsseFragPoolOff;
            frag_cache_count_ = 0u;
            frag_off = frame_upload_frag(dev_->usse_buf(), usse_cursor_, cf.code, cf.ninsns, frag_size);
        }
        if (!frag_off) return decline_clean();
        usse_dirty_ = true;
        if (frag_cache_count_ < kFragCacheSize) {
            frag_cache_[frag_cache_count_++] = FragCacheEntry{cf, frag_off, frag_size};
        }
    }

    if (z_en && !pass_zs_.valid()) pass_zs_ = st.zs;
    if (z_en && st.ds.depth_write) pass_writes_depth_ = true;

    // 8. Encode ISP depth/colormask state & MTE rasterizer state.
    DsaState dsa{};
    dsa.depth_enabled   = z_en;
    dsa.depth_writemask = z_en && st.ds.depth_write;
    dsa.depth_func      = map_compare(st.ds.depth_func);

    RasterState rs{};
    rs.cull_face  = 0u; // Already culled on CPU in prepare_triangles / append_clipped_geom
    rs.front_ccw  = (st.rs.flags & abi::kPipeRsFrontCcw) != 0u;
    rs.flatshade  = !cpu_flat && ((st.rs.flags & abi::kPipeRsFlatShade) != 0u);
    rs.flatshade_first = (st.rs.flags & abi::kPipeRsFlatFirst) != 0u;

    FrameDrawDesc& dd = draws_[ndraws_];
    dd = {};
    dd.vtx_byte_off   = vtx_off;
    dd.vtx_floats     = vtx_floats;
    dd.idx_byte_off   = idx_off;
    dd.idx_count      = idx_count;
    dd.prim_type      = 0u; // TRIS
    build_isp_sets(dsa, rs, blend.mask, dd.isp_ff, dd.isp_bf);
    dd.raster_word    = build_raster_word(rs);
    dd.blend_rmw      = blend_translucent(blend) || (blend.mask != 0xFu);
    dd.ntex           = cf.ntex;
    for (uint32_t t = 0; t < cf.ntex; ++t) dd.tex[t] = tex_units[t];
    dd.frag_usse_off  = frag_off;
    dd.frag_usse_size = frag_size;
    dd.frag_ntemps    = cf.ntemps;
    if (sa_src && cf.sa_dwords > 0u) {
        for (uint32_t k = 0; k < cf.sa_dwords; ++k) sa_pool_[ndraws_][k] = sa_src[k];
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
    if (slice_end && pass_active_ && ndraws_ > 0u) {
        // Keep batching across command slices for offscreen back buffers until present/resolve.
        if (!display || !overlaps_mem(pass_color_.mem,
                                      reinterpret_cast<uintptr_t>(display->pixels),
                                      display->fb_bytes)) {
            return true;
        }
    }
    if (!pass_active_) return true;
    if (ndraws_ == 0u && deferred_clear_) {
        deferred_clear_ = false;
        if (!slice_end) {
            // Host-side flush (e.g. before a SwPipe fallback draw or occlusion query):
            // clear host color + depth directly so SwPipe sees both!
            pass_active_ = false;
            resident_valid_ = false;
            resident_depth_valid_ = false;
            return gpu::sw::sw_pipe_clear(nullptr, UINT64_MAX, deferred_clear_st_, deferred_clear_op_);
        }
        return execute_pass();
    }
    return execute_pass();
}

Result Pipe::present(fb::FbDev* display, uintptr_t start, uint32_t pitch, const P::Rect& r) {
    (void)pitch;
    if (!dev_ || !display || !scanout_at_surf0_ || !dev_->twod_ready()) return Result::kDeclined;
    if (pass_active_ && pass_color_.mem.vram == start) {
        if (!execute_pass(false)) return Result::kFailed;
    }
    if (!resident_valid_ || resident_color_.mem.vram != start) return Result::kDeclined;
    if (resident_color_.fmt != abi::PipeFmt::kB8G8R8A8Unorm) return Result::kDeclined;

    const uint32_t src_off = kTargetBaseVa - kSurfaceBaseVa;
    const uint32_t src_stride = resident_stride_px_ * 4u;
    if (!dev_->twod_copy(0u, display->pitch, src_off, src_stride,
                         r.x, r.y, r.x, r.y, r.w, r.h, 4u)) {
        return Result::kDeclined;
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
    if (resident_valid_ && overlaps_mem(resident_color_.mem, start, bytes)) {
        if (!copy_target_to_host()) return false;
    }
    if (resident_depth_valid_ && overlaps_mem(resident_zs_.mem, start, bytes)) {
        if (!copy_depth_to_host()) return false;
    }
    return true;
}

void Pipe::discard(fb::FbDev* display, uintptr_t start, uint64_t bytes) {
    if (pass_active_ && (overlaps_mem(pass_color_.mem, start, bytes) ||
                         overlaps_mem(pass_zs_.mem, start, bytes))) {
        (void)flush(display, false);
    }
    if (resident_valid_ && overlaps_mem(resident_color_.mem, start, bytes)) {
        resident_valid_ = false;
        resident_cpu_inval_ = false;
    }
    if (resident_depth_valid_ && overlaps_mem(resident_zs_.mem, start, bytes)) {
        resident_depth_valid_ = false;
        resident_zs_cpu_inval_ = false;
    }
    if (deferred_clear_ && (overlaps_mem(deferred_clear_st_.color[0].mem, start, bytes) ||
                            overlaps_mem(deferred_clear_st_.zs.mem, start, bytes))) {
        deferred_clear_ = false;
    }
}

} // namespace pvr::sgx
