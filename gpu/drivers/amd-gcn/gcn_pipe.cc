// AMD Radeon GCN (GFX6 SI / GFX7 CIK / GFX8 VI) gpu::pipe programmable pipeline backend
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "core/mem.h"
#include "core/util/sw_pipe.h"
#include "drivers/amd-gcn/gcn_internal.h"

namespace fb::gcn {

namespace {

namespace P = gpu::pipe;
namespace S = gpu::shader;

constexpr uint32_t kPipeMaxUnits   = 8u;
constexpr uint32_t kPipeMaxCbufs   = 4u;
constexpr uint32_t kPipeMaxTargets = 4u;

uint32_t f32_bits(float f) {
    uint32_t u = 0u;
    __builtin_memcpy(&u, &f, 4);
    return u;
}

GcnDev* gcn_dev(FbDev* self) { return reinterpret_cast<GcnDev*>(self); }

// Declines a pipe operation with the reason gpu-srv reports (FbDev::pipe_reason)
bool no(const GcnDev* d, const char* why, uint32_t val = FbDev::kPipeNoReasonVal) {
    return pipe_decline(d->base, why, val);
}
GcnPipeShader* gcn_sh(P::Shader* s) { return reinterpret_cast<GcnPipeShader*>(s); }

// --- 256-byte-aligned block allocator in the 64 KiB gpu::pipe shader pool ---
bool pool_alloc(GcnDev* d, uint32_t blocks, uint32_t* out_block) {
    if (blocks == 0u || blocks > kShPipeBlocks) return false;
    auto try_range = [&](uint32_t lo, uint32_t hi) -> bool {
        uint32_t run = 0u;
        uint32_t start = lo;
        for (uint32_t b = lo; b < hi; ++b) {
            const bool used = ((d->pipe_sh_bitmap[b >> 6] >> (b & 63u)) & 1ULL) != 0ULL;
            if (!used) {
                if (run == 0u) start = b;
                if (++run == blocks) {
                    for (uint32_t k = 0u; k < blocks; ++k) {
                        const uint32_t idx = start + k;
                        d->pipe_sh_bitmap[idx >> 6] |= (1ULL << (idx & 63u));
                    }
                    d->pipe_sh_cursor = (start + blocks) % kShPipeBlocks;
                    *out_block = start;
                    return true;
                }
            } else {
                run = 0u;
            }
        }
        return false;
    };
    return try_range(d->pipe_sh_cursor, kShPipeBlocks) || try_range(0u, d->pipe_sh_cursor + blocks - 1u < kShPipeBlocks ? d->pipe_sh_cursor + blocks - 1u : kShPipeBlocks);
}

void pool_free(GcnDev* d, uint32_t start, uint32_t blocks) {
    for (uint32_t k = 0u; k < blocks; ++k) {
        const uint32_t idx = start + k;
        if (idx < kShPipeBlocks) d->pipe_sh_bitmap[idx >> 6] &= ~(1ULL << (idx & 63u));
    }
}

// --- Format translation helpers ---
struct CbFmtDesc {
    uint32_t data_fmt = 0u;
    uint32_t num_type = 0u;  // 0=UNORM, 7=FLOAT
    uint32_t comp_swap = 0u; // 0=STD(RGBA), 1=ALT(BGRA), 2=STD_REV(ABGR, BGR)
    uint32_t col_fmt = 4u;   // SPI_SHADER_COL_FORMAT: 4=FP16_ABGR, 9=32_ABGR
    uint32_t bpp = 4u;
    bool     is_float = false;
    bool     valid = false;
};

CbFmtDesc map_cb_fmt(P::PipeFmt f) {
    switch (f) {
        case P::PipeFmt::kR8G8B8A8Unorm:     return {kGcnCbFmt8_8_8_8,     0u, 0u, 4u, 4u,  false, true};
        case P::PipeFmt::kB8G8R8A8Unorm:     return {kGcnCbFmt8_8_8_8,     0u, 1u, 4u, 4u,  false, true};
        case P::PipeFmt::kR8Unorm:           return {kGcnCbFmt8,           0u, 0u, 4u, 1u,  false, true};
        case P::PipeFmt::kR8G8Unorm:         return {kGcnCbFmt8_8,         0u, 0u, 4u, 2u,  false, true};
        case P::PipeFmt::kB5G6R5Unorm:       return {kGcnCbFmt5_6_5,       0u, 2u, 4u, 2u,  false, true};
        case P::PipeFmt::kB5G5R5A1Unorm:     return {kGcnCbFmt1_5_5_5,     0u, 1u, 4u, 2u,  false, true};
        case P::PipeFmt::kB4G4R4A4Unorm:     return {kGcnCbFmt4_4_4_4,     0u, 1u, 4u, 2u,  false, true};
        case P::PipeFmt::kR10G10B10A2Unorm:  return {kGcnCbFmt2_10_10_10,  0u, 0u, 4u, 4u,  false, true};
        case P::PipeFmt::kR16G16B16A16Float: return {kGcnCbFmt16_16_16_16, 7u, 0u, 4u, 8u,  true,  true};
        case P::PipeFmt::kR32Float:          return {kGcnCbFmt32,          7u, 0u, 9u, 4u,  true,  true};
        case P::PipeFmt::kR32G32B32A32Float: return {kGcnCbFmt32_32_32_32, 7u, 0u, 9u, 16u, true,  true};
        default:                             return {};
    }
}

struct ImgFmtDesc {
    uint32_t data_fmt = 0u;
    uint32_t num_fmt = 0u;
    uint8_t  swz[4] = {4u, 5u, 6u, 7u}; // GCN DST_SEL: 0=0, 1=1, 4=X, 5=Y, 6=Z, 7=W
    uint32_t bpp = 4u;
    bool     valid = false;
};

ImgFmtDesc map_tex_fmt(P::PipeFmt f) {
    switch (f) {
        case P::PipeFmt::kR8G8B8A8Unorm: return {kGcnImgFmt8_8_8_8, kGcnImgNumUnorm, {4u, 5u, 6u, 7u}, 4u, true};
        case P::PipeFmt::kB8G8R8A8Unorm: return {kGcnImgFmt8_8_8_8, kGcnImgNumUnorm, {6u, 5u, 4u, 7u}, 4u, true};
        case P::PipeFmt::kR8Unorm:       return {kGcnImgFmt8,       kGcnImgNumUnorm, {4u, 0u, 0u, 1u}, 1u, true};
        case P::PipeFmt::kR8G8Unorm:     return {kGcnImgFmt8_8,     kGcnImgNumUnorm, {4u, 5u, 0u, 1u}, 2u, true};
        case P::PipeFmt::kB5G6R5Unorm:   return {kGcnImgFmt5_6_5,   kGcnImgNumUnorm, {6u, 5u, 4u, 1u}, 2u, true};
        case P::PipeFmt::kB5G5R5A1Unorm: return {kGcnImgFmt1_5_5_5, kGcnImgNumUnorm, {6u, 5u, 4u, 7u}, 2u, true};
        case P::PipeFmt::kB4G4R4A4Unorm: return {kGcnImgFmt4_4_4_4, kGcnImgNumUnorm, {6u, 5u, 4u, 7u}, 2u, true};
        case P::PipeFmt::kR32Float:      return {kGcnImgFmt32,      kGcnImgNumFloat, {4u, 0u, 0u, 1u}, 4u, true};
        case P::PipeFmt::kR32G32Float:   return {kGcnImgFmt32_32,   kGcnImgNumFloat, {4u, 5u, 0u, 1u}, 8u, true};
        case P::PipeFmt::kR32G32B32A32Float:
            return {kGcnImgFmt32_32_32_32, kGcnImgNumFloat, {4u, 5u, 6u, 7u}, 16u, true};
        case P::PipeFmt::kR16G16B16A16Float:
            return {kGcnImgFmt16_16_16_16, kGcnImgNumFloat, {4u, 5u, 6u, 7u}, 8u, true};
        case P::PipeFmt::kR10G10B10A2Unorm:
            return {kGcnImgFmt2_10_10_10, kGcnImgNumUnorm, {4u, 5u, 6u, 7u}, 4u, true};
        // Depth sources of internal blits; draws keep refusing depth textures
        case P::PipeFmt::kZ16Unorm:      return {kGcnImgFmt16,      kGcnImgNumUnorm, {4u, 0u, 0u, 1u}, 2u, true};
        case P::PipeFmt::kZ32Float:      return {kGcnImgFmt32,      kGcnImgNumFloat, {4u, 0u, 0u, 1u}, 4u, true};
        default: return {};
    }
}

struct VtxFmtDesc {
    uint32_t data_fmt = 0u;
    uint32_t num_fmt = 0u;
    uint8_t  swz[4] = {4u, 5u, 6u, 7u};
    bool     valid = false;
};

VtxFmtDesc map_vtx_fmt(P::PipeFmt f) {
    switch (f) {
        case P::PipeFmt::kR32Float:          return {kGcnBufFmt32,          kGcnBufNumFloat, {4u, 0u, 0u, 1u}, true};
        case P::PipeFmt::kR32G32Float:       return {kGcnBufFmt32_32,       kGcnBufNumFloat, {4u, 5u, 0u, 1u}, true};
        case P::PipeFmt::kR32G32B32Float:    return {kGcnBufFmt32_32_32,    kGcnBufNumFloat, {4u, 5u, 6u, 1u}, true};
        case P::PipeFmt::kR32G32B32A32Float: return {kGcnBufFmt32_32_32_32, kGcnBufNumFloat, {4u, 5u, 6u, 7u}, true};
        case P::PipeFmt::kR16G16Float:       return {kGcnBufFmt16_16,       kGcnBufNumFloat, {4u, 5u, 0u, 1u}, true};
        case P::PipeFmt::kR16G16B16A16Float: return {kGcnBufFmt16_16_16_16, kGcnBufNumFloat, {4u, 5u, 6u, 7u}, true};
        case P::PipeFmt::kR16G16Unorm:       return {kGcnBufFmt16_16,       kGcnBufNumUnorm, {4u, 5u, 0u, 1u}, true};
        case P::PipeFmt::kR16G16Snorm:       return {kGcnBufFmt16_16,       kGcnBufNumSnorm, {4u, 5u, 0u, 1u}, true};
        case P::PipeFmt::kR16G16B16A16Unorm: return {kGcnBufFmt16_16_16_16, kGcnBufNumUnorm, {4u, 5u, 6u, 7u}, true};
        case P::PipeFmt::kR16G16B16A16Snorm: return {kGcnBufFmt16_16_16_16, kGcnBufNumSnorm, {4u, 5u, 6u, 7u}, true};
        case P::PipeFmt::kR8G8B8A8Unorm:     return {kGcnBufFmt8_8_8_8,     kGcnBufNumUnorm, {4u, 5u, 6u, 7u}, true};
        case P::PipeFmt::kB8G8R8A8Unorm:     return {kGcnBufFmt8_8_8_8,     kGcnBufNumUnorm, {6u, 5u, 4u, 7u}, true};
        case P::PipeFmt::kR8G8B8A8Snorm:     return {kGcnBufFmt8_8_8_8,     kGcnBufNumSnorm, {4u, 5u, 6u, 7u}, true};
        case P::PipeFmt::kR8G8B8A8Uint:      return {kGcnBufFmt8_8_8_8,     kGcnBufNumUint,  {4u, 5u, 6u, 7u}, true};
        case P::PipeFmt::kR8G8B8A8Sint:      return {kGcnBufFmt8_8_8_8,     kGcnBufNumSint,  {4u, 5u, 6u, 7u}, true};
        case P::PipeFmt::kR32Uint:           return {kGcnBufFmt32,          kGcnBufNumUint,  {4u, 0u, 0u, 1u}, true};
        case P::PipeFmt::kR32G32Uint:        return {kGcnBufFmt32_32,       kGcnBufNumUint,  {4u, 5u, 0u, 1u}, true};
        case P::PipeFmt::kR32G32B32Uint:     return {kGcnBufFmt32_32_32,    kGcnBufNumUint,  {4u, 5u, 6u, 1u}, true};
        case P::PipeFmt::kR32G32B32A32Uint:  return {kGcnBufFmt32_32_32_32, kGcnBufNumUint,  {4u, 5u, 6u, 7u}, true};
        case P::PipeFmt::kR32Sint:           return {kGcnBufFmt32,          kGcnBufNumSint,  {4u, 0u, 0u, 1u}, true};
        case P::PipeFmt::kR32G32Sint:        return {kGcnBufFmt32_32,       kGcnBufNumSint,  {4u, 5u, 0u, 1u}, true};
        case P::PipeFmt::kR32G32B32Sint:     return {kGcnBufFmt32_32_32,    kGcnBufNumSint,  {4u, 5u, 6u, 1u}, true};
        case P::PipeFmt::kR32G32B32A32Sint:  return {kGcnBufFmt32_32_32_32, kGcnBufNumSint,  {4u, 5u, 6u, 7u}, true};
        default:                             return {};
    }
}

uint32_t map_cmp(abi::PipeCompare c) {
    switch (c) {
        case abi::PipeCompare::kNever:        return kGcnCmpNever;
        case abi::PipeCompare::kLess:         return kGcnCmpLess;
        case abi::PipeCompare::kEqual:        return kGcnCmpEqual;
        case abi::PipeCompare::kLessEqual:    return kGcnCmpLEqual;
        case abi::PipeCompare::kGreater:      return kGcnCmpGreater;
        case abi::PipeCompare::kNotEqual:     return kGcnCmpNotEqual;
        case abi::PipeCompare::kGreaterEqual: return kGcnCmpGEqual;
        default:                              return kGcnCmpAlways;
    }
}

uint32_t map_blend_factor(abi::PipeBlendFactor f) {
    switch (f) {
        case abi::PipeBlendFactor::kZero:               return kGcnBlendZero;
        case abi::PipeBlendFactor::kOne:                return kGcnBlendOne;
        case abi::PipeBlendFactor::kSrcColor:           return kGcnBlendSrcColor;
        case abi::PipeBlendFactor::kOneMinusSrcColor:   return kGcnBlendOneMinusSrcCol;
        case abi::PipeBlendFactor::kDstColor:           return kGcnBlendDstColor;
        case abi::PipeBlendFactor::kOneMinusDstColor:   return kGcnBlendOneMinusDstCol;
        case abi::PipeBlendFactor::kSrcAlpha:           return kGcnBlendSrcAlpha;
        case abi::PipeBlendFactor::kOneMinusSrcAlpha:   return kGcnBlendOneMinusSrcA;
        case abi::PipeBlendFactor::kDstAlpha:           return kGcnBlendDstAlpha;
        case abi::PipeBlendFactor::kOneMinusDstAlpha:   return kGcnBlendOneMinusDstA;
        case abi::PipeBlendFactor::kConstColor:         return kGcnBlendConstColor;
        case abi::PipeBlendFactor::kOneMinusConstColor: return kGcnBlendOneMinusConstCol;
        case abi::PipeBlendFactor::kConstAlpha:         return kGcnBlendConstAlpha;
        case abi::PipeBlendFactor::kOneMinusConstAlpha: return kGcnBlendOneMinusConstA;
        case abi::PipeBlendFactor::kSrcAlphaSaturate:   return kGcnBlendSrcAlphaSat;
        default:                                        return kGcnBlendOne;
    }
}

uint32_t map_blend_eq(abi::PipeBlendEq eq) {
    switch (eq) {
        case abi::PipeBlendEq::kAdd:             return 0u; // COMB_DST_PLUS_SRC
        case abi::PipeBlendEq::kSubtract:        return 1u; // COMB_SRC_MINUS_DST
        case abi::PipeBlendEq::kReverseSubtract: return 4u; // COMB_DST_MINUS_SRC
        case abi::PipeBlendEq::kMin:             return 2u; // COMB_MIN_DST_SRC
        case abi::PipeBlendEq::kMax:             return 3u; // COMB_MAX_DST_SRC
        default:                                 return 0u;
    }
}

uint32_t map_wrap(abi::PipeWrap w) {
    switch (w) {
        case abi::PipeWrap::kRepeat:         return 0u; // SQ_TEX_WRAP
        case abi::PipeWrap::kMirroredRepeat: return 1u; // SQ_TEX_MIRROR
        case abi::PipeWrap::kClampToEdge:    return 2u; // SQ_TEX_CLAMP_LAST_TEXEL
        case abi::PipeWrap::kClampToBorder:  return 6u; // SQ_TEX_CLAMP_BORDER
        case abi::PipeWrap::kClamp:          return 4u; // SQ_TEX_CLAMP_HALF_BORDER (radeonsi si_tex_wrap)
        default:                             return 0u;
    }
}

uint32_t map_prim(abi::PipePrim p, bool* ok) {
    *ok = true;
    switch (p) {
        case abi::PipePrim::kPoints:        return kVgtPrimPointList;
        case abi::PipePrim::kLines:         return kVgtPrimLineList;
        case abi::PipePrim::kLineStrip:     return kVgtPrimLineStrip;
        case abi::PipePrim::kTriangles:     return kVgtPrimTriList;
        case abi::PipePrim::kTriangleStrip: return kVgtPrimTriStrip;
        case abi::PipePrim::kTriangleFan:   return kVgtPrimTriFan;
        default: *ok = false; return kVgtPrimTriList;
    }
}

uint8_t compose_swz(const uint8_t fmt_swz[4], uint8_t swz_enum) {
    switch (swz_enum) {
        case abi::kPipeSwz0: return 0u;
        case abi::kPipeSwz1: return 1u;
        case abi::kPipeSwzR: return fmt_swz[0];
        case abi::kPipeSwzG: return fmt_swz[1];
        case abi::kPipeSwzB: return fmt_swz[2];
        case abi::kPipeSwzA: return fmt_swz[3];
        default:             return 0u;
    }
}

void write_vsharp(volatile uint32_t* dst, uint64_t mc, uint32_t stride, uint32_t num_records,
                  uint32_t data_fmt, uint32_t num_fmt, const uint8_t swz[4]) {
    dst[0] = abi::cpu_to_le32(static_cast<uint32_t>(mc & 0xFFFFFFFFu));
    dst[1] = abi::cpu_to_le32(static_cast<uint32_t>((mc >> 32) & 0xFFFFu) | ((stride & 0x3FFFu) << 16));
    dst[2] = abi::cpu_to_le32(num_records);
    dst[3] = abi::cpu_to_le32(static_cast<uint32_t>(swz[0]) |
                              (static_cast<uint32_t>(swz[1]) << 3) |
                              (static_cast<uint32_t>(swz[2]) << 6) |
                              (static_cast<uint32_t>(swz[3]) << 9) |
                              ((num_fmt & 0x7u) << 12) |
                              ((data_fmt & 0xFu) << 15));
}

// --- gpu::pipe Hooks ---
void pipe_caps_hook(FbDev*, abi::PipeCaps& c) {
    c.level = static_cast<uint32_t>(abi::PipeLevel::kSm4);
    c.features = abi::kPipeFeatVertexHw | abi::kPipeFeatFlowControl | abi::kPipeFeatInteger |
                 abi::kPipeFeatNpot | abi::kPipeFeatIndepBlend | abi::kPipeFeatDepthClamp |
                 abi::kPipeFeatTexFloat | abi::kPipeFeatRtFloat | abi::kPipeFeatInstancing;
    c.max_tex_size = 8192u;
    c.max_cube_size = 8192u;
    c.max_tex3d_size = 2048u;
    c.max_layers = 1u;
    c.max_fs_units = kPipeMaxUnits;
    c.max_vs_units = kPipeMaxUnits;
    c.max_targets = kPipeMaxTargets;
    c.max_attribs = P::kMaxAttribs;
    c.max_varyings = 16u;
    c.max_cbuf_vec4s = 1024u;
    c.max_vs_insts = 0u;
    c.max_fs_insts = 0u;
    c.max_temps = 0u;
    c.max_point_size = f32_bits(1.0f);
    c.max_line_width = f32_bits(1.0f);
}

// Compiles a module into the shader pool and makes it visible to the shader caches
GcnPipeShader* shader_upload(GcnDev* d, const S::Module& ir, const GcnCgOpts& opts) {
    if (!d->ring_ready || d->shader_va == 0) return no(d, "no command ring"), nullptr;

    GcnShaderProg prog{};
    GcnPipeShader meta{};
    if (!gcn_compile_pipe_shader(d->gen, ir, prog, meta, opts)) return no(d, "GCN shader compile"), nullptr;

    const uint32_t bytes = prog.count * 4u;
    const uint32_t blocks = (bytes + 255u) >> 8;
    uint32_t start_blk = 0u;
    if (!pool_alloc(d, blocks, &start_blk)) return no(d, "shader pool full"), nullptr;

    auto* sh = gpu::make<GcnPipeShader>();
    if (!sh) {
        pool_free(d, start_blk, blocks);
        return no(d, "out of memory"), nullptr;
    }
    meta.pool_block = start_blk;
    meta.block_count = blocks;
    meta.pool_off = kShPipeBase + start_blk * 256u;
    *sh = meta;

    prog.upload(d, sh->pool_off);
    d->sh_ic_dirty = true;
    gcn_hdp_flush(d);
    if (gcn_ring_wait_space(d, 20u)) {
        gcn_ring_emit(d, pm4_type3(kPm4EventWrite, 1u));
        gcn_ring_emit(d, (4u << 8) | 0x0Fu); // VS_PARTIAL_FLUSH
        gcn_ring_emit(d, pm4_type3(kPm4EventWrite, 1u));
        gcn_ring_emit(d, (4u << 8) | 0x10u); // PS_PARTIAL_FLUSH
        gcn_emit_cache_sync(d, kCoherTcActionEna | kCoherTcl1ActionEna |
                               kCoherShIcActionEna | kCoherShKcActionEna);
        gcn_ring_commit(d);
    }
    return sh;
}

P::Shader* pipe_shader_create_hook(FbDev* self, const S::Module& ir) {
    return reinterpret_cast<P::Shader*>(shader_upload(gcn_dev(self), ir, GcnCgOpts{}));
}

void pipe_shader_destroy_hook(FbDev* self, P::Shader* s) {
    if (!s) return;
    GcnDev* d = gcn_dev(self);
    GcnPipeShader* sh = gcn_sh(s);
    if (d->ring_ready) gcn_wait_idle(self);
    pool_free(d, sh->pool_block, sh->block_count);
    gpu::destroy(sh);
}

uint32_t map_stencil_op(abi::PipeStencilOp op) {
    switch (op) {
        case abi::PipeStencilOp::kZero:     return kGcnStencilZero;
        case abi::PipeStencilOp::kReplace:  return kGcnStencilReplace;
        case abi::PipeStencilOp::kIncrSat:  return kGcnStencilIncrClamp;
        case abi::PipeStencilOp::kDecrSat:  return kGcnStencilDecrClamp;
        case abi::PipeStencilOp::kInvert:   return kGcnStencilInvert;
        case abi::PipeStencilOp::kIncrWrap: return kGcnStencilIncrWrap;
        case abi::PipeStencilOp::kDecrWrap: return kGcnStencilDecrWrap;
        default:                            return kGcnStencilKeep;
    }
}

uint32_t map_poly_mode(abi::PipePolyMode m) {
    switch (m) {
        case abi::PipePolyMode::kPoint: return 0u;
        case abi::PipePolyMode::kLine:  return 1u;
        default:                        return 2u;
    }
}

uint64_t z24s8_z16_plane_bytes(uint32_t pitch_px, uint32_t height) {
    const uint32_t pt = (pitch_px + 7u) >> 3;
    const uint32_t ht = (height + 7u) >> 3;
    return ((static_cast<uint64_t>(pt) * 8u * ht * 8u * 2u) + 255u) & ~uint64_t(255u);
}

uint64_t z24s8_s8_plane_bytes(uint32_t pitch_px, uint32_t height) {
    const uint32_t pt = (pitch_px + 7u) >> 3;
    const uint32_t ht = (height + 7u) >> 3;
    return static_cast<uint64_t>(pt) * 8u * ht * 8u;
}

bool pipe_draw_supported_hook(FbDev* self, const P::State& st, const P::Draw& dr) {
    GcnDev* d = gcn_dev(self);
    if (!d->ring_ready) return no(d, "no command ring");
    if (!st.vs || !st.fs) return no(d, "program pair");
    if (dr.instances == 0u) return no(d, "no instances");
    bool prim_ok = false;
    (void)map_prim(dr.prim, &prim_ok);
    if (!prim_ok) return no(d, "primitive", pipe_ev(dr.prim));
    if (dr.indexed && (st.ib.index_bytes != 2u && st.ib.index_bytes != 4u)) return no(d, "index size", st.ib.index_bytes);
    if (st.ncolor > kPipeMaxTargets) return no(d, "colour targets", st.ncolor);

    const GcnPipeShader* vs = gcn_sh(st.vs);
    const GcnPipeShader* fs = gcn_sh(st.fs);
    if ((st.rs.clip_mask & ~uint32_t(vs->clip_dist_mask)) != 0u) return no(d, "clip planes", st.rs.clip_mask);
    for (uint32_t i = 0u; i < st.ncolor; ++i) {
        if (!st.color[i].valid()) continue;
        const CbFmtDesc cf = map_cb_fmt(st.color[i].fmt);
        if (!cf.valid) return no(d, "colour target format", pipe_ev(st.color[i].fmt));
        if (cf.col_fmt == 9u && !fs->exp_f32) return no(d, "32-bit float target without f32 export");
        if ((st.color[i].mem.vram & 255u) != 0u) return no(d, "colour target alignment");
    }

    if (st.zs.valid() && (st.ds.depth_test || st.ds.depth_write || st.ds.stencil)) {
        const bool is_z24s8 = (st.zs.fmt == P::PipeFmt::kZ24UnormS8Uint);
        if (st.zs.fmt != P::PipeFmt::kZ16Unorm && st.zs.fmt != P::PipeFmt::kZ32Float && !is_z24s8)
            return no(d, "depth target format", pipe_ev(st.zs.fmt));
        if (st.ds.stencil && !is_z24s8) return no(d, "stencil without Z24S8", pipe_ev(st.zs.fmt));
        if ((st.zs.mem.vram & 255u) != 0u) return no(d, "depth target alignment");
        if (is_z24s8) {
            const uint32_t zp = (st.zs.pitch >= 4u) ? (st.zs.pitch / 4u) : st.zs.width;
            const uint64_t need = z24s8_z16_plane_bytes(zp, st.zs.height) + z24s8_s8_plane_bytes(zp, st.zs.height);
            if (need > st.zs.mem.size) return no(d, "depth target too small for the Z and stencil planes");
        }
    }

    for (uint32_t i = 0u; i < st.nattrib; ++i) {
        if (st.attrib[i].location >= 16u) return no(d, "vertex attribute location", st.attrib[i].location);
        if (!map_vtx_fmt(st.attrib[i].fmt).valid) return no(d, "vertex attribute format", pipe_ev(st.attrib[i].fmt));
        const uint32_t slot = st.attrib[i].slot;
        if (slot >= P::kMaxVertexBuffers) return no(d, "vertex buffer slot", slot);
        if (st.vb[slot].divisor != 0u) return no(d, "instanced vertex attributes");
    }

    if (fs->color0_all && st.ncolor > 1u) return no(d, "colour broadcast to several targets", st.ncolor);
    auto check_tex_stage = [&](uint32_t stg, uint32_t mask) -> bool {
        for (uint32_t u = 0u; u < P::kMaxUnits; ++u) {
            if (!((mask >> u) & 1u)) continue;
            if (u >= kPipeMaxUnits) return no(d, "texture unit", u);
            const P::TexBinding& tb = st.tex[stg][u];
            if (!tb.bound()) continue;
            if (tb.tex.target != abi::PipeTexTarget::k1D &&
                tb.tex.target != abi::PipeTexTarget::k2D &&
                tb.tex.target != abi::PipeTexTarget::k3D) return no(d, "texture target", pipe_ev(tb.tex.target));
            if (!map_tex_fmt(tb.tex.fmt).valid || P::fmt_info(tb.tex.fmt).kind == P::kDepth)
                return no(d, "texture format", pipe_ev(tb.tex.fmt));
        }
        return true;
    };
    if (!check_tex_stage(0u, vs->tex_mask)) return false;
    if (!check_tex_stage(1u, fs->tex_mask)) return false;
    return true;
}

bool pipe_draw_hook(FbDev* self, P::State& st, const P::Draw& dr) {
    GcnDev* d = gcn_dev(self);
    if (!d->ring_ready) return no(d, "no command ring");
    if (!st.vs || !st.fs) return no(d, "program pair");
    if (dr.count == 0u) return true;
    if (d->vb_write_off + 65536u > d->vb_pool_bytes) gcn_wait_idle(self);
    if (!d->pipeline_inited) gcn_emit_static_init(d);

    const GcnPipeShader* vs = gcn_sh(st.vs);
    const GcnPipeShader* fs = gcn_sh(st.fs);

    // Flush CB+DB only when switching render targets or sampling a previously rendered target (RTT)
    const uint64_t cur_cb = (st.ncolor > 0u && st.color[0].valid()) ? st.color[0].mem.vram : ~0ULL;
    const uint64_t cur_zs = st.zs.valid() ? st.zs.mem.vram : ~0ULL;
    bool need_rt_flush = false;
    if (d->pipe_cb_dirty) {
        if (cur_cb != d->last_pipe_cb_vram || cur_zs != d->last_pipe_zs_vram) {
            need_rt_flush = true;
        } else {
            auto check_rtt = [&](uint32_t stg, uint32_t mask) {
                for (uint32_t u = 0u; u < kPipeMaxUnits; ++u) {
                    if (!((mask >> u) & 1u)) continue;
                    const P::TexBinding& tb = st.tex[stg][u];
                    if (tb.bound() &&
                        (tb.tex.mem.vram == d->last_pipe_cb_vram || tb.tex.mem.vram == d->last_pipe_zs_vram)) {
                        need_rt_flush = true;
                        return;
                    }
                }
            };
            check_rtt(0u, vs->tex_mask);
            if (!need_rt_flush) check_rtt(1u, fs->tex_mask);
        }
    }
    if (need_rt_flush) gcn_pipe_flush_rt(d);

    // 1. Build VS Vertex Buffer V# descriptor table (16 x 4 dwords)
    volatile uint32_t* vtab = nullptr;
    const uint64_t vtab_mc = gcn_alloc_vb(d, 16u * 4u * 4u, &vtab);
    for (uint32_t i = 0u; i < 64u; ++i) vtab[i] = 0u;

    bool loc_bound[16]{};
    for (uint32_t i = 0u; i < st.nattrib; ++i) {
        const P::Attrib& a = st.attrib[i];
        if (a.location >= 16u || !((vs->attrib_mask >> a.location) & 1u)) continue;
        const P::VertexBuffer& vb = st.vb[a.slot];
        const VtxFmtDesc vf = map_vtx_fmt(a.fmt);
        if (!vf.valid || vb.mem.size <= a.offset) continue;
        const uint64_t mc = d->vram_mc_base + vb.mem.vram + a.offset;
        const uint32_t num_rec = static_cast<uint32_t>(
            (vb.mem.size - a.offset > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (vb.mem.size - a.offset));
        write_vsharp(vtab + a.location * 4u, mc, vb.stride, num_rec, vf.data_fmt, vf.num_fmt, vf.swz);
        loc_bound[a.location] = true;
    }
    for (uint32_t loc = 0u; loc < 16u; ++loc) {
        if (!((vs->attrib_mask >> loc) & 1u) || loc_bound[loc]) continue;
        volatile uint32_t* cmem = nullptr;
        const uint64_t cmc = gcn_alloc_vb(d, 16u, &cmem);
        for (uint32_t k = 0u; k < 4u; ++k) cmem[k] = abi::cpu_to_le32(st.attrib_value[loc][k]);
        const uint8_t swz[4] = {4u, 5u, 6u, 7u};
        write_vsharp(vtab + loc * 4u, cmc, 0u, 16u, kGcnBufFmt32_32_32_32, kGcnBufNumFloat, swz);
    }

    // 2. Build VS & FS Constant Buffer V# tables (4 x 4 dwords each)
    auto build_cbuf_table = [&](uint32_t stg, uint32_t mask) -> uint64_t {
        if (mask == 0u) return 0u;
        volatile uint32_t* ctab = nullptr;
        const uint64_t ctab_mc = gcn_alloc_vb(d, kPipeMaxCbufs * 4u * 4u, &ctab);
        for (uint32_t i = 0u; i < kPipeMaxCbufs * 4u; ++i) ctab[i] = 0u;
        const uint8_t swz[4] = {4u, 5u, 6u, 7u};
        for (uint32_t b = 0u; b < kPipeMaxCbufs; ++b) {
            if (!((mask >> b) & 1u)) continue;
            const P::CBuf& cb = st.cb[stg][b];
            if (cb.bytes == 0u) continue;
            uint64_t mc = 0u;
            if (cb.cpu) {
                const uint32_t sz = (cb.bytes + 15u) & ~15u;
                volatile uint32_t* dst = nullptr;
                mc = gcn_alloc_vb(d, sz, &dst);
                auto* dst8 = reinterpret_cast<volatile uint8_t*>(dst);
                for (uint32_t i = 0u; i < cb.bytes; ++i) dst8[i] = cb.cpu[i];
                for (uint32_t i = cb.bytes; i < sz; ++i) dst8[i] = 0u;
            } else if (cb.mem.size > 0u) {
                mc = d->vram_mc_base + cb.mem.vram;
            }
            if (mc != 0u) {
                write_vsharp(ctab + b * 4u, mc, 0u, cb.bytes, kGcnBufFmt32_32_32_32, kGcnBufNumFloat, swz);
            }
        }
        return ctab_mc;
    };
    const uint64_t vs_cb_mc = build_cbuf_table(0u, vs->cbuf_mask);
    const uint64_t fs_cb_mc = build_cbuf_table(1u, fs->cbuf_mask);

    // 3. Build VS & FS Texture T# + Sampler S# descriptor tables (8 x 12 dwords each)
    auto build_tex_table = [&](uint32_t stg, uint32_t mask) -> uint64_t {
        if (mask == 0u) return 0u;
        volatile uint32_t* ttab = nullptr;
        const uint64_t ttab_mc = gcn_alloc_vb(d, kPipeMaxUnits * 12u * 4u, &ttab);
        for (uint32_t i = 0u; i < kPipeMaxUnits * 12u; ++i) ttab[i] = 0u;
        for (uint32_t u = 0u; u < kPipeMaxUnits; ++u) {
            if (!((mask >> u) & 1u)) continue;
            const P::TexBinding& tb = st.tex[stg][u];
            if (!tb.bound() || tb.tex.width == 0u || tb.tex.height == 0u) continue;
            const ImgFmtDesc tf = map_tex_fmt(tb.tex.fmt);
            if (!tf.valid) continue;

            const uint32_t depth = (tb.tex.target == abi::PipeTexTarget::k3D && tb.tex.depth > 0u) ? tb.tex.depth : 1u;
            const uint32_t src_stride = tb.tex.pitch ? tb.tex.pitch : tb.tex.width * tf.bpp;
            uint32_t pitch_px = src_stride / tf.bpp;
            uint64_t tex_mc = d->vram_mc_base + tb.tex.mem.vram;
            // Depth (internal blits) reads the DB layout: tile index 0, pitch in 8x8 tiles (Mesa ac_tile_mode_index)
            const bool db_tiled = P::fmt_info(tb.tex.fmt).kind == P::kDepth;
            if (db_tiled) pitch_px = (pitch_px + 7u) & ~7u;
            // GCN LINEAR_GENERAL requires 256-byte row pitch and 256-byte base alignment
            const uint32_t align_px = (tf.bpp >= 256u) ? 1u : (256u / tf.bpp);
            if (!db_tiled && ((pitch_px & (align_px - 1u)) != 0u || (tb.tex.mem.vram & 255u) != 0u)) {
                const uint32_t apitch = (tb.tex.width + align_px - 1u) & ~(align_px - 1u);
                const uint32_t total_rows = tb.tex.height * depth;
                const uint32_t need = apitch * total_rows * tf.bpp;
                if (need <= (d->vb_pool_bytes >> 2)) {
                    d->vb_write_off = (d->vb_write_off + 255u) & ~255u;
                    volatile uint32_t* scratch = nullptr;
                    tex_mc = gcn_alloc_vb(d, need, &scratch);
                    auto* dst8 = reinterpret_cast<volatile uint8_t*>(scratch);
                    const auto* src8 = reinterpret_cast<const volatile uint8_t*>(
                        reinterpret_cast<uintptr_t>(d->base.pixels) + static_cast<size_t>(tb.tex.mem.vram));
                    const uint32_t row_bytes = tb.tex.width * tf.bpp;
                    const uint32_t dst_stride = apitch * tf.bpp;
                    for (uint32_t y = 0u; y < total_rows; ++y) {
                        for (uint32_t x = 0u; x < row_bytes; ++x) {
                            dst8[y * dst_stride + x] = src8[size_t{y} * src_stride + x];
                        }
                    }
                    pitch_px = apitch;
                }
            }

            const uint8_t s0 = compose_swz(tf.swz, tb.tex.swizzle[0]);
            const uint8_t s1 = compose_swz(tf.swz, tb.tex.swizzle[1]);
            const uint8_t s2 = compose_swz(tf.swz, tb.tex.swizzle[2]);
            const uint8_t s3 = compose_swz(tf.swz, tb.tex.swizzle[3]);
            const uint32_t hw_type = (tb.tex.target == abi::PipeTexTarget::k1D) ? 8u
                                   : (tb.tex.target == abi::PipeTexTarget::k3D) ? 10u : 9u;

            volatile uint32_t* t = ttab + u * 12u;
            const uint64_t base256 = tex_mc >> 8;
            t[0] = abi::cpu_to_le32(static_cast<uint32_t>(base256 & 0xFFFFFFFFu));
            t[1] = abi::cpu_to_le32(static_cast<uint32_t>((base256 >> 32) & 0xFFu) |
                                    ((tf.data_fmt & 0x3Fu) << 20) |
                                    ((tf.num_fmt & 0xFu) << 26));
            t[2] = abi::cpu_to_le32(((tb.tex.width - 1u) & 0x3FFFu) |
                                    (((tb.tex.height - 1u) & 0x3FFFu) << 14));
            t[3] = abi::cpu_to_le32(static_cast<uint32_t>(s0) |
                                    (static_cast<uint32_t>(s1) << 3) |
                                    (static_cast<uint32_t>(s2) << 6) |
                                    (static_cast<uint32_t>(s3) << 9) |
                                    ((db_tiled ? 0u : 9u) << 20) | // TILING_INDEX: 0 DB, 9 LINEAR_GENERAL
                                    (hw_type << 28));  // TYPE: 8=1D, 9=2D, 10=3D
            t[4] = abi::cpu_to_le32(((depth - 1u) & 0x1FFFu) | (((pitch_px - 1u) & 0x3FFFu) << 13));
            t[5] = 0u;
            t[6] = 0u;
            t[7] = 0u;

            // Sampler S# (4 dwords)
            volatile uint32_t* sm = t + 8u;
            const uint32_t cl_x = map_wrap(tb.samp.wrap[0]);
            const uint32_t cl_y = map_wrap(tb.samp.wrap[1]);
            const uint32_t cl_z = map_wrap(tb.samp.wrap[2]);
            const uint32_t mag_f = (tb.samp.mag == abi::PipeFilter::kLinear) ? 1u : 0u;
            const uint32_t min_f = (tb.samp.min == abi::PipeFilter::kLinear) ? 1u : 0u;
            const uint32_t cmp_f = (tb.samp.compare != abi::kPipeNone)
                                       ? map_cmp(static_cast<abi::PipeCompare>(tb.samp.compare)) : 0u;
            sm[0] = abi::cpu_to_le32(cl_x | (cl_y << 3) | (cl_z << 6) | (cmp_f << 9));
            sm[1] = 0u; // base level 0 (LINEAR_GENERAL)
            sm[2] = abi::cpu_to_le32((mag_f << 20) | (min_f << 22));
            sm[3] = 0u;
        }
        return ttab_mc;
    };
    const uint64_t vs_tex_mc = build_tex_table(0u, vs->tex_mask);
    const uint64_t fs_tex_mc = build_tex_table(1u, fs->tex_mask);

    if (!gcn_ring_wait_space(d, 384u)) return false;
    auto emit = [d](uint32_t dw) { gcn_ring_emit(d, dw); };

    gcn_hdp_flush(d);
    uint32_t coher = kCoherTcActionEna | kCoherTcl1ActionEna | kCoherShKcActionEna;
    if (d->sh_ic_dirty) {
        coher |= kCoherShIcActionEna;
        d->sh_ic_dirty = false;
    }
    d->tc_dirty = false;
    gcn_emit_cache_sync(d, coher);

    // 4. Color Targets (CB_COLOR0..n) + Blend State
    uint32_t fb_w = 0u, fb_h = 0u;
    uint32_t target_mask = 0u;
    uint32_t shader_mask = 0u;
    uint32_t col_format = 0u;
    for (uint32_t i = 0u; i < kPipeMaxTargets; ++i) {
        const uint32_t cb_reg = kCtxCbColor0Base + i * kCtxCbColorStride;
        if (i < st.ncolor && st.color[i].valid()) {
            const P::Surface& s = st.color[i];
            const CbFmtDesc cf = map_cb_fmt(s.fmt);
            const uint32_t pitch_px = (s.pitch >= cf.bpp) ? (s.pitch / cf.bpp) : s.width;
            const uint32_t p8 = (pitch_px >= 8u) ? ((pitch_px >> 3) - 1u) : 0u;
            const uint32_t h_tiles = (s.height + 7u) >> 3;
            const uint32_t slice_max = ((pitch_px >> 3) * h_tiles > 0u) ? ((pitch_px >> 3) * h_tiles - 1u) : 0u;
            const uint64_t dst_mc = d->vram_mc_base + s.mem.vram;
            // CB_COLORi_INFO: FORMAT[6:2], NUMBER_TYPE[10:8], COMP_SWAP[12:11], BLEND_CLAMP[15]
            const uint32_t cb_info = (cf.data_fmt << 2) | (cf.num_type << 8) |
                                     (cf.comp_swap << 11) | (cf.is_float ? 0u : (1u << 15));
            const uint32_t cb_vals[6] = {
                static_cast<uint32_t>(dst_mc >> 8),
                p8,
                slice_max,
                0u,
                cb_info,
                8u, // TILE_MODE_INDEX = 8 (ARRAY_LINEAR_ALIGNED)
            };
            pm4_set_context_reg_seq(emit, cb_reg, cb_vals, 6u);
            target_mask |= (static_cast<uint32_t>(st.blend[i].color_mask & 0xFu) << (i * 4u));
            shader_mask |= (0xFu << (i * 4u));
            col_format  |= (cf.col_fmt << (i * 4u));

            const P::Blend& bl = st.blend[i];
            uint32_t bctl = 0u;
            if (bl.enable) {
                bctl = map_blend_factor(bl.src_rgb) |
                       (map_blend_eq(bl.eq_rgb) << 5) |
                       (map_blend_factor(bl.dst_rgb) << 8) |
                       (map_blend_factor(bl.src_a) << 16) |
                       (map_blend_eq(bl.eq_a) << 21) |
                       (map_blend_factor(bl.dst_a) << 24) |
                       (1u << 29) | // SEPARATE_ALPHA_BLEND
                       (1u << 30);  // ENABLE
            }
            pm4_set_context_reg(emit, kCtxCbBlend0Control + i * 4u, bctl);
            if (fb_w == 0u) { fb_w = s.width; fb_h = s.height; }
        } else {
            pm4_set_context_reg(emit, cb_reg + 0x10u /*INFO*/, 0u);
            pm4_set_context_reg(emit, kCtxCbBlend0Control + i * 4u, 0u);
        }
    }
    const uint32_t bcol[4] = {
        f32_bits(st.blend_color[0]), f32_bits(st.blend_color[1]),
        f32_bits(st.blend_color[2]), f32_bits(st.blend_color[3]),
    };
    pm4_set_context_reg_seq(emit, kCtxCbBlendRed, bcol, 4u);
    pm4_set_context_reg(emit, kCtxCbTargetMask, target_mask);
    pm4_set_context_reg(emit, kCtxCbShaderMask, shader_mask);
    pm4_set_context_reg(emit, kCtxSpiShaderColFormat, col_format);
    pm4_set_context_reg(emit, kCtxCbColorControl, (1u << 4) | (0xCCu << 16)); // NORMAL + COPY ROP

    // 5. Depth & Stencil Buffer (DB_Z_INFO + DB_STENCIL_INFO + DB_DEPTH_CONTROL)
    const bool has_zs = st.zs.valid() && (st.ds.depth_test || st.ds.depth_write || st.ds.stencil);
    if (has_zs) {
        const bool is_z32f = (st.zs.fmt == P::PipeFmt::kZ32Float);
        const bool is_z24s8 = (st.zs.fmt == P::PipeFmt::kZ24UnormS8Uint);
        const uint32_t z_bpp = (is_z32f || is_z24s8) ? 4u : 2u;
        const uint32_t z_pitch = (st.zs.pitch >= z_bpp) ? (st.zs.pitch / z_bpp) : st.zs.width;
        const uint32_t pitch_tile = (z_pitch + 7u) >> 3;
        const uint32_t height_tile = (st.zs.height + 7u) >> 3;
        const uint32_t zp8 = (pitch_tile > 0u) ? (pitch_tile - 1u) : 0u;
        const uint32_t zh8 = (height_tile > 0u) ? (height_tile - 1u) : 0u;
        const uint32_t zslice = (pitch_tile * height_tile > 0u) ? (pitch_tile * height_tile - 1u) : 0u;
        const uint64_t db_mc = d->vram_mc_base + st.zs.mem.vram;
        const uint32_t zbase = static_cast<uint32_t>(db_mc >> 8);
        const uint32_t z_fmt = is_z32f ? kGcnDepthFmt32F : kGcnDepthFmt16;
        pm4_set_context_reg(emit, 0x2803Cu, 0u); // DB_DEPTH_INFO
        pm4_set_context_reg(emit, kCtxDbZInfo, z_fmt);
        if (is_z24s8) {
            const uint64_t st_mc = db_mc + z24s8_z16_plane_bytes(z_pitch, st.zs.height);
            const uint32_t sbase = static_cast<uint32_t>(st_mc >> 8);
            pm4_set_context_reg(emit, kCtxDbStencilInfo, 1u); // STENCIL_8
            pm4_set_context_reg(emit, kCtxDbStencilReadBase, sbase);
            pm4_set_context_reg(emit, kCtxDbStencilWriteBase, sbase);
        } else {
            pm4_set_context_reg(emit, kCtxDbStencilInfo, 0u);
        }
        pm4_set_context_reg(emit, kCtxDbZReadBase, zbase);
        pm4_set_context_reg(emit, kCtxDbZWriteBase, zbase);
        pm4_set_context_reg(emit, kCtxDbDepthSize, (zp8 & 0x7FFu) | ((zh8 & 0x7FFu) << 11));
        pm4_set_context_reg(emit, kCtxDbDepthSlice, zslice & 0x3FFFFFu);
        pm4_set_context_reg(emit, kCtxDbDepthView, 0u);
        if (fb_w == 0u) { fb_w = st.zs.width; fb_h = st.zs.height; }

        uint32_t db_ctl = 0u;
        if (st.ds.stencil && is_z24s8) {
            db_ctl |= (1u << 0) |                                   // STENCIL_ENABLE
                      (1u << 7) |                                   // BACKFACE_ENABLE
                      ((map_cmp(st.ds.front.func) & 7u) << 8) |     // STENCILFUNC
                      ((map_cmp(st.ds.back.func) & 7u) << 20);      // STENCILFUNC_BF
        }
        if (st.ds.depth_test)  db_ctl |= (1u << 1) | ((map_cmp(st.ds.depth_func) & 7u) << 4);
        if (st.ds.depth_write) db_ctl |= (1u << 2);
        pm4_set_context_reg(emit, kCtxDbDepthControl, db_ctl);

        const uint32_t st_ops = (map_stencil_op(st.ds.front.fail) << 0) |
                                (map_stencil_op(st.ds.front.zpass) << 4) |
                                (map_stencil_op(st.ds.front.zfail) << 8) |
                                (map_stencil_op(st.ds.back.fail) << 12) |
                                (map_stencil_op(st.ds.back.zpass) << 16) |
                                (map_stencil_op(st.ds.back.zfail) << 20);
        pm4_set_context_reg(emit, kCtxDbStencilControl, st_ops);
        // STENCILOPVAL 1: the step of ADD/SUB (incr/decr) ops; REPLACE takes the test value (Mesa si_emit_stencil_ref)
        const uint32_t st_ref_f = static_cast<uint32_t>(st.ds.front.ref) |
                                  (static_cast<uint32_t>(st.ds.front.mask) << 8) |
                                  (static_cast<uint32_t>(st.ds.front.writemask) << 16) | (1u << 24);
        const uint32_t st_ref_b = static_cast<uint32_t>(st.ds.back.ref) |
                                  (static_cast<uint32_t>(st.ds.back.mask) << 8) |
                                  (static_cast<uint32_t>(st.ds.back.writemask) << 16) | (1u << 24);
        pm4_set_context_reg(emit, kCtxDbStencilRefMask, st_ref_f);
        pm4_set_context_reg(emit, kCtxDbStencilRefMaskBf, st_ref_b);
    } else {
        pm4_set_context_reg(emit, kCtxDbZInfo, 0u);
        pm4_set_context_reg(emit, kCtxDbStencilInfo, 0u);
        pm4_set_context_reg(emit, kCtxDbDepthControl, 0u);
    }
    const uint32_t z_order = (fs->uses_kill || fs->writes_depth) ? (2u << 4) : (1u << 4); // LATE_Z vs EARLY_Z_THEN_LATE_Z
    pm4_set_context_reg(emit, kCtxDbShaderControl,
                        z_order | (fs->writes_depth ? (1u << 0) : 0u) | (fs->uses_kill ? (1u << 6) : 0u));
    pm4_set_context_reg(emit, kCtxSpiShaderZFormat, fs->writes_depth ? 1u : 0u);

    // 6. Viewport, Clip Space, Scissor, Rasterizer/Culling
    const bool half_z = (st.rs.flags & abi::kPipeRsClipHalfZ) != 0u;
    const bool depth_clamp = (st.rs.flags & abi::kPipeRsDepthClamp) != 0u;
    const float xs = st.vp.w * 0.5f;
    const float xo = st.vp.x + st.vp.w * 0.5f;
    const float ys = st.vp.h * 0.5f;
    const float yo = st.vp.y + st.vp.h * 0.5f;
    const float zs = half_z ? (st.vp.zfar - st.vp.znear) : ((st.vp.zfar - st.vp.znear) * 0.5f);
    const float zo = half_z ? st.vp.znear : ((st.vp.zfar + st.vp.znear) * 0.5f);
    const uint32_t vport[6] = {
        f32_bits(xs), f32_bits(xo), f32_bits(ys), f32_bits(yo), f32_bits(zs), f32_bits(zo),
    };
    pm4_set_context_reg_seq(emit, kCtxPaClVportXscale0, vport, 6u);
    const float zmin = (st.vp.znear < st.vp.zfar) ? st.vp.znear : st.vp.zfar;
    const float zmax = (st.vp.znear > st.vp.zfar) ? st.vp.znear : st.vp.zfar;
    pm4_set_context_reg(emit, kCtxPaScVportZmin0, f32_bits(zmin));
    pm4_set_context_reg(emit, kCtxPaScVportZmax0, f32_bits(zmax));
    pm4_set_context_reg(emit, kCtxPaClVteCntl, 0x0000043Fu); // enable X/Y/Z viewport scale+offset, divide by W, VTX_W0_FMT=1 (1/W)
    uint32_t clip_cntl = (half_z ? (1u << 19) : 0u) |
                         (depth_clamp ? ((1u << 26) | (1u << 27)) : 0u);
    pm4_set_context_reg(emit, kCtxPaClClipCntl, clip_cntl);

    uint32_t su_sc = 0u;
    if (st.rs.cull == abi::PipeCull::kFront || st.rs.cull == abi::PipeCull::kFrontAndBack) su_sc |= (1u << 0);
    if (st.rs.cull == abi::PipeCull::kBack  || st.rs.cull == abi::PipeCull::kFrontAndBack) su_sc |= (1u << 1);
    if ((st.rs.flags & abi::kPipeRsFrontCcw) == 0u) su_sc |= (1u << 2); // FACE=1 => CW is front
    if (st.rs.poly_front != abi::PipePolyMode::kFill || st.rs.poly_back != abi::PipePolyMode::kFill) {
        su_sc |= (1u << 3) | // POLY_MODE = DUAL_MODE
                 (map_poly_mode(st.rs.poly_front) << 5) |
                 (map_poly_mode(st.rs.poly_back) << 8);
    }
    const bool poly_off = (st.rs.flags & (abi::kPipeRsOffsetFill | abi::kPipeRsOffsetLine | abi::kPipeRsOffsetPoint)) != 0u;
    if (poly_off) {
        su_sc |= (1u << 11) | (1u << 12); // POLY_OFFSET_FRONT_ENABLE | POLY_OFFSET_BACK_ENABLE
        const bool is_z32f = st.zs.valid() && (st.zs.fmt == P::PipeFmt::kZ32Float);
        const uint32_t db_fmt_cntl = is_z32f ? ((23u << 0) | (1u << 8)) : (16u << 0); // NEG_ONE_BIT + FLOAT_OFFSET
        pm4_set_context_reg(emit, kCtxPaSuPolyOffsetDbFmtCntl, db_fmt_cntl);
        pm4_set_context_reg(emit, kCtxPaSuPolyOffsetClamp, f32_bits(st.rs.offset_clamp));
        const uint32_t off_vals[4] = {
            f32_bits(st.rs.offset_factor * 16.0f), f32_bits(st.rs.offset_units),
            f32_bits(st.rs.offset_factor * 16.0f), f32_bits(st.rs.offset_units),
        };
        pm4_set_context_reg_seq(emit, kCtxPaSuPolyOffsetFrontScale, off_vals, 4u);
    }
    if ((st.rs.flags & abi::kPipeRsFlatFirst) == 0u) su_sc |= (1u << 16);
    pm4_set_context_reg(emit, kCtxPaSuScModeCntl, su_sc);

    uint32_t sc_x0 = 0u, sc_y0 = 0u, sc_x1 = fb_w, sc_y1 = fb_h;
    if (st.scissor_en) {
        sc_x0 = st.scissor.x;
        sc_y0 = st.scissor.y;
        sc_x1 = st.scissor.x + st.scissor.w;
        sc_y1 = st.scissor.y + st.scissor.h;
        if (sc_x0 > fb_w) sc_x0 = fb_w;
        if (sc_y0 > fb_h) sc_y0 = fb_h;
        if (sc_x1 > fb_w) sc_x1 = fb_w;
        if (sc_y1 > fb_h) sc_y1 = fb_h;
    }
    const uint32_t sc_tl = (sc_x0 & 0x7FFFu) | ((sc_y0 & 0x7FFFu) << 16);
    const uint32_t sc_br = (sc_x1 & 0x7FFFu) | ((sc_y1 & 0x7FFFu) << 16);
    pm4_set_context_reg(emit, kCtxPaScScreenScissorTl, sc_tl);
    pm4_set_context_reg(emit, kCtxPaScScreenScissorBr, sc_br);
    pm4_set_context_reg(emit, kCtxPaScWindowScissorTl, sc_tl | (1u << 31));
    pm4_set_context_reg(emit, kCtxPaScWindowScissorBr, sc_br);
    pm4_set_context_reg(emit, kCtxPaScGenericScissorTl, sc_tl | (1u << 31));
    pm4_set_context_reg(emit, kCtxPaScGenericScissorBr, sc_br);
    pm4_set_context_reg(emit, kCtxPaScVportScissor0Tl, sc_tl | (1u << 31));
    pm4_set_context_reg(emit, kCtxPaScVportScissor0Br, sc_br);

    // 7. SPI Varying Routing (VS exports -> FS inputs)
    const uint32_t vs_ec = (vs->num_params > 0u) ? (vs->num_params - 1u) : 0u;
    pm4_set_context_reg(emit, kCtxSpiVsOutConfig, vs_ec << 1);
    const uint32_t pos_fmt = 4u |
                             (vs->writes_point_size ? (4u << 4) : 0u) |
                             ((vs->clip_dist_mask & 0x0Fu) ? (4u << 8) : 0u) |
                             ((vs->clip_dist_mask & 0xF0u) ? (4u << 12) : 0u);
    pm4_set_context_reg(emit, kCtxSpiShaderPosFormat, pos_fmt);
    const uint32_t vs_out_cntl = (st.rs.clip_mask & 0xFFu) |
                                 (vs->writes_point_size ? (1u << 16) : 0u);
    pm4_set_context_reg(emit, kCtxPaClVsOutCntl, vs_out_cntl);
    pm4_set_context_reg(emit, kCtxSpiPsInControl, fs->num_params & 0x3Fu);
    const uint32_t ps_in_ena = (1u << 1) | // PERSP_CENTER_ENA (v0, v1)
                               (fs->uses_frag_coord ? (0xFu << 8) : 0u) |  // POS_X/Y/Z/W_FLOAT_ENA (v2..v5)
                               (fs->uses_front_face ? (1u << 12) : 0u);    // FRONT_FACE_ENA (v6 or v2)
    pm4_set_context_reg(emit, kCtxSpiPsInputEna, ps_in_ena);
    pm4_set_context_reg(emit, kCtxSpiPsInputAddr, ps_in_ena);
    for (uint32_t k = 0u; k < fs->num_params; ++k) {
        const auto& fi = fs->varyings[k];
        uint32_t cntl = (3u << 8) | (1u << 5); // default (0,0,0,1) if unmatched
        for (uint32_t m = 0u; m < vs->num_params; ++m) {
            if (vs->varyings[m].sem == fi.sem && vs->varyings[m].index == fi.index) {
                cntl = (m & 0x1Fu) | ((fi.interp == S::Interp::kFlat) ? (1u << 10) : 0u);
                break;
            }
        }
        pm4_set_context_reg(emit, kCtxSpiPsInputCntl0 + k * 4u, cntl);
    }

    // 8. Bind VS & PS Shaders + User Data SGPRs
    const uint64_t vs_mc = (d->vram_mc_base + d->shader_vram_off + vs->pool_off) >> 8;
    const uint32_t vs_vgpr_blk = (vs->num_vgprs > 0u) ? ((vs->num_vgprs - 1u) >> 2) : 0u;
    const uint32_t vs_sgpr_blk = (vs->num_sgprs + 3u) >> 3;
    const uint32_t vs_pgm[4] = {
        static_cast<uint32_t>(vs_mc & 0xFFFFFFFFu),
        static_cast<uint32_t>(vs_mc >> 32),
        (vs_vgpr_blk & 0x3Fu) | ((vs_sgpr_blk & 0xFu) << 6) | (0xC0u << 12) |
            (vs->uses_instance_id ? (3u << 26) : 0u),
        (7u << 1), // USER_SGPR = 7 (s[0:1]=vtab, s[2:3]=vs_cb, s[4:5]=vs_tex, s[6]=base_instance)
    };
    pm4_set_sh_reg_seq(emit, kShSpiPgmLoVs, vs_pgm, 4u);
    const uint32_t vs_ud[7] = {
        static_cast<uint32_t>(vtab_mc & 0xFFFFFFFFu),
        static_cast<uint32_t>(vtab_mc >> 32),
        static_cast<uint32_t>(vs_cb_mc & 0xFFFFFFFFu),
        static_cast<uint32_t>(vs_cb_mc >> 32),
        static_cast<uint32_t>(vs_tex_mc & 0xFFFFFFFFu),
        static_cast<uint32_t>(vs_tex_mc >> 32),
        dr.base_instance,
    };
    pm4_set_sh_reg_seq(emit, kShSpiUserDataVs0, vs_ud, 7u);

    const uint64_t ps_mc = (d->vram_mc_base + d->shader_vram_off + fs->pool_off) >> 8;
    const uint32_t ps_vgpr_blk = (fs->num_vgprs > 0u) ? ((fs->num_vgprs - 1u) >> 2) : 0u;
    const uint32_t ps_sgpr_blk = (fs->num_sgprs + 3u) >> 3;
    const uint32_t ps_pgm[4] = {
        static_cast<uint32_t>(ps_mc & 0xFFFFFFFFu),
        static_cast<uint32_t>(ps_mc >> 32),
        (ps_vgpr_blk & 0x3Fu) | ((ps_sgpr_blk & 0xFu) << 6) | (0xC0u << 12),
        (6u << 1), // USER_SGPR = 6 (s[0:1]=ttab, s[2:3]=fs_cb, s6=prim_mask)
    };
    pm4_set_sh_reg_seq(emit, kShSpiPgmLoPs, ps_pgm, 4u);
    const uint32_t ps_ud[6] = {
        static_cast<uint32_t>(fs_tex_mc & 0xFFFFFFFFu),
        static_cast<uint32_t>(fs_tex_mc >> 32),
        static_cast<uint32_t>(fs_cb_mc & 0xFFFFFFFFu),
        static_cast<uint32_t>(fs_cb_mc >> 32),
        0u,
        0u,
    };
    pm4_set_sh_reg_seq(emit, kShSpiUserDataPs0, ps_ud, 6u);

    // 9. Issue Draw (Indexed or Non-Indexed)
    bool prim_ok = false;
    const uint32_t prim_type = map_prim(dr.prim, &prim_ok);
    gcn_emit_prim_type(d, prim_type);
    emit(pm4_type3(kPm4NumInstances, 1u));
    emit(dr.instances);

    if (dr.indexed) {
        const uint32_t idx_size = st.ib.index_bytes;
        const uint32_t idx_shift = (idx_size == 4u) ? 2u : 1u;
        const uint64_t ib_mc = d->vram_mc_base + st.ib.mem.vram + (static_cast<uint64_t>(dr.first) << idx_shift);
        const uint32_t max_idx = static_cast<uint32_t>(st.ib.mem.size >> idx_shift);
        pm4_set_context_reg(emit, kCtxVgtIndxOffset, static_cast<uint32_t>(dr.base_vertex));
        pm4_set_context_reg(emit, kCtxVgtMultiPrimIbResetEn, st.ib.restart ? 1u : 0u);
        if (st.ib.restart) {
            pm4_set_context_reg(emit, kCtxVgtMultiPrimIbResetIndx, st.ib.restart_index);
        }
        emit(pm4_type3(kPm4IndexType, 1u));
        emit((idx_size == 4u) ? 1u : 0u); // 0=16-bit, 1=32-bit
        emit(pm4_type3(kPm4DrawIndex2, 5u));
        emit(max_idx);
        emit(static_cast<uint32_t>(ib_mc & 0xFFFFFFFFu));
        emit(static_cast<uint32_t>(ib_mc >> 32));
        emit(dr.count);
        emit(0x0u); // DI_SRC_SEL_DMA
    } else {
        pm4_set_context_reg(emit, kCtxVgtMultiPrimIbResetEn, 0u);
        pm4_set_context_reg(emit, kCtxVgtIndxOffset, dr.first);
        emit(pm4_type3(kPm4DrawIndexAuto, 2u));
        emit(dr.count);
        emit(0x2u); // DI_SRC_SEL_AUTO_INDEX
    }

    // Defer CB+DB flush across back-to-back draws to the same render target, but kick the CP
    // ring every ~2048 dwords so the GPU overlaps execution with CPU command generation.
    if (((d->ring_wptr - d->ring_committed_wptr) & kRingMaskDw) >= 2048u) gcn_ring_commit(d);
    d->pipe_active = true;
    d->pipe_cb_dirty = true;
    d->last_pipe_cb_vram = cur_cb;
    d->last_pipe_zs_vram = cur_zs;
    gcn_invalidate_cache(d);
    return true;
}

// --- Internal rectangle draws: clears and blits on the 3D engine (Mesa util_blitter) ---
// Passthrough VS, then FS variants with packed FP16 or 32-bit float colour export (SPI_SHADER_32_ABGR targets)
enum MetaSh : uint32_t {
    kMetaVs, kMetaEmpty, kMetaClear, kMetaClearF32, kMetaFetch, kMetaFetchF32, kMetaSample, kMetaSampleF32,
    kMetaFetchZ, kMetaSampleZ,
};
static_assert(kMetaSampleZ + 1u == kGcnMetaShaders);

S::Module meta_module(MetaSh id) {
    S::Module m;
    if (id == kMetaVs) {
        m.stage = S::Stage::kVertex;
        const uint32_t pos = m.input(S::Sem::kGeneric, 0), tc = m.input(S::Sem::kGeneric, 1);
        const uint32_t opos = m.output(S::Sem::kPosition), otc = m.output(S::Sem::kGeneric, 0);
        m.emit(S::Op::kMov, S::odst(opos), S::isrc(pos));
        m.emit(S::Op::kMov, S::odst(otc), S::isrc(tc));
        return m;
    }
    m.stage = S::Stage::kFragment;
    if (id == kMetaEmpty) return m;
    if (id == kMetaClear || id == kMetaClearF32) {
        const uint32_t o = m.output(S::Sem::kColor);
        m.cbuf(0, 1);
        m.emit(S::Op::kMov, S::odst(o), S::csrc(0, 0));
        return m;
    }
    const bool depth = id == kMetaFetchZ || id == kMetaSampleZ;
    const bool fetch = id == kMetaFetch || id == kMetaFetchF32 || id == kMetaFetchZ;
    const uint32_t tc = m.input(S::Sem::kGeneric, 0);
    const uint32_t o = m.output(depth ? S::Sem::kDepth : S::Sem::kColor);
    m.sampler(0, S::TexTarget::k2D);
    const uint32_t t = m.temp();
    if (fetch) { // texel at the floored unnormalized coordinate, as Mesa's TXF blit shader
        m.emit(S::Op::kFloor, S::rdst(t, 3), S::isrc(tc));
        m.emit(S::Op::kF2I, S::rdst(t, 3), S::rsrc(t));
        m.emit(S::Op::kMov, S::rdst(t, 4), S::msrc(m.imm_u(0, 0, 0, 0)));
        S::Inst& f = m.emit(S::Op::kTxf, S::rdst(t), S::rsrc(t), S::rsrc(t, S::swz_rep(2)));
        f.unit = 0, f.target = S::TexTarget::k2D;
    } else {
        S::Inst& f = m.emit(S::Op::kTex, S::rdst(t), S::isrc(tc));
        f.unit = 0, f.target = S::TexTarget::k2D;
    }
    m.emit(S::Op::kMov, S::odst(o, depth ? 1u : S::kMaskAll), S::rsrc(t, depth ? S::swz_rep(0) : S::kSwzId));
    return m;
}

GcnPipeShader* meta_shader(GcnDev* d, MetaSh id) {
    if (d->meta_sh[id]) return d->meta_sh[id];
    const S::Module m = meta_module(id);
    const char* err = nullptr;
    if (!S::validate(m, &err)) return no(d, "internal shader", id), nullptr;
    GcnCgOpts o{};
    o.exp_f32 = id == kMetaClearF32 || id == kMetaFetchF32 || id == kMetaSampleF32;
    return d->meta_sh[id] = shader_upload(d, m, o);
}

// Fresh state for an internal draw, kept with the device (gpu::pipe::State is large)
P::State* meta_state(GcnDev* d) {
    if (!d->meta_st && !(d->meta_st = gpu::make<P::State>())) return nullptr;
    return new (d->meta_st) P::State();
}

float ndc(uint32_t v, uint32_t size) { return 2.0f * static_cast<float>(v) / static_cast<float>(size) - 1.0f; }

// Rectangle r of a w x h target as a triangle strip (util_blitter draw_rectangle): depth z through a viewport
// of z scale 1 and offset 0, texture coordinates tc = (x0, y0, x1, y1) at the corners
bool rect_draw(GcnDev* d, P::State& st, const P::Rect& r, uint32_t w, uint32_t h, float z, const float tc[4]) {
    if (!st.vs || !st.fs || !r.w || !r.h) return st.vs && st.fs;
    gcn_reserve_vb(d, 65536u + 256u); // the vertices and the draw's tables come from one pass over the pool
    volatile uint32_t* v = nullptr;
    const uint64_t mc = gcn_alloc_vb(d, 4u * 32u, &v);
    const float x0 = ndc(r.x, w), x1 = ndc(r.x + r.w, w), y0 = ndc(r.y, h), y1 = ndc(r.y + r.h, h);
    const float vtx[4][8] = {
        {x0, y0, z, 1.0f, tc[0], tc[1], 0.0f, 1.0f},
        {x1, y0, z, 1.0f, tc[2], tc[1], 0.0f, 1.0f},
        {x0, y1, z, 1.0f, tc[0], tc[3], 0.0f, 1.0f},
        {x1, y1, z, 1.0f, tc[2], tc[3], 0.0f, 1.0f},
    };
    for (uint32_t i = 0u; i < 32u; ++i) v[i] = abi::cpu_to_le32(f32_bits(vtx[i / 8u][i % 8u]));
    st.vb[0].mem = {mc - d->vram_mc_base, 4u * 32u}, st.vb[0].stride = 32u;
    st.attrib[0] = {0u, 0u, P::PipeFmt::kR32G32B32A32Float, 0u};
    st.attrib[1] = {1u, 0u, P::PipeFmt::kR32G32B32A32Float, 16u};
    st.nattrib = 2u;
    st.vp = {0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h), 0.0f, 1.0f};
    st.rs.flags = abi::kPipeRsFrontCcw | abi::kPipeRsClipHalfZ | abi::kPipeRsFlatFirst;
    st.rs.cull = abi::PipeCull::kNone;
    P::Draw dr;
    dr.prim = abi::PipePrim::kTriangleStrip, dr.count = 4u;
    return pipe_draw_hook(&d->base, st, dr);
}

// Clear region of a w x h surface: the scissor rectangle within it, empty when outside
P::Rect clear_rect(const P::State& st, uint32_t w, uint32_t h) {
    if (!st.scissor_en) return {0u, 0u, w, h};
    const uint32_t x0 = st.scissor.x < w ? st.scissor.x : w, y0 = st.scissor.y < h ? st.scissor.y : h;
    const uint64_t ex = uint64_t{st.scissor.x} + st.scissor.w, ey = uint64_t{st.scissor.y} + st.scissor.h;
    const uint32_t x1 = ex < w ? static_cast<uint32_t>(ex) : w, y1 = ey < h ? static_cast<uint32_t>(ey) : h;
    return {x0, y0, x1 > x0 ? x1 - x0 : 0u, y1 > y0 ? y1 - y0 : 0u};
}

// Colour clear through the colour write mask m as a constant-colour rectangle (util_blitter_clear)
bool clear_color_draw(GcnDev* d, const P::Surface& s, uint8_t m, const P::Rect& r, const P::Clear& c) {
    P::State* st = meta_state(d);
    const bool f32 = map_cb_fmt(s.fmt).col_fmt == 9u;
    if (!st) return no(d, "out of memory");
    st->vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs));
    st->fs = reinterpret_cast<P::Shader*>(meta_shader(d, f32 ? kMetaClearF32 : kMetaClear));
    st->color[0] = s, st->ncolor = 1u;
    st->blend[0].color_mask = m;
    st->cb[1][0].cpu = reinterpret_cast<const uint8_t*>(c.color), st->cb[1][0].bytes = 16u;
    const float tc[4] = {};
    return rect_draw(d, *st, r, s.width, s.height, 0.0f, tc);
}

// Depth and stencil clear as a rectangle: depth ALWAYS with write, stencil REPLACE through the write mask
// (util_blitter dsa_write_depth_stencil, with the stencil write mask of the GL state as st/mesa's clear quad)
bool clear_zs_draw(GcnDev* d, const P::Surface& zs, bool cd, bool cs, uint8_t wmask, const P::Rect& r,
                   const P::Clear& c) {
    P::State* st = meta_state(d);
    if (!st) return no(d, "out of memory");
    st->vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs));
    st->fs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaEmpty));
    st->zs = zs;
    st->ds.depth_test = st->ds.depth_write = cd;
    st->ds.depth_func = abi::PipeCompare::kAlways;
    st->ds.stencil = cs;
    P::Stencil& f = st->ds.front;
    f.func = abi::PipeCompare::kAlways;
    f.fail = f.zfail = f.zpass = abi::PipeStencilOp::kReplace;
    f.ref = c.stencil, f.mask = 0xFFu, f.writemask = wmask;
    st->ds.back = f;
    const float z = !(c.depth > 0.0f) ? 0.0f : c.depth >= 1.0f ? 1.0f : c.depth;
    const float tc[4] = {};
    return rect_draw(d, *st, r, zs.width, zs.height, z, tc);
}

uint8_t float_to_unorm8(float v) {
    if (!(v > 0.0f)) return 0u;
    if (v >= 1.0f) return 255u;
    return static_cast<uint8_t>(v * 255.0f + 0.5f);
}

bool pipe_clear_hook(FbDev* self, P::State& st, const P::Clear& c) {
    GcnDev* d = gcn_dev(self);
    if (!d->ring_ready) return no(d, "no command ring");
    const bool nomask = (c.mask & abi::kPipeClearNoMasks) != 0u;
    const char* need_sw = nullptr; // why the clear runs on the CPU: targets the 3D engine cannot render to
    uint32_t sw_val = FbDev::kPipeNoReasonVal;

    if (c.mask & abi::kPipeClearColor) {
        for (uint32_t i = 0u; i < st.ncolor; ++i) {
            const P::Surface& s = st.color[i];
            if (!s.valid() || !(nomask ? 0xFu : (st.blend[i].color_mask & 0xFu))) continue;
            if (!map_cb_fmt(s.fmt).valid) {
                need_sw = "colour clear format", sw_val = pipe_ev(s.fmt);
                break;
            }
            if (s.mem.vram & 255u) {
                need_sw = "colour target alignment";
                break;
            }
        }
    }
    const bool cd = st.zs.valid() && (c.mask & abi::kPipeClearDepth) && (nomask || st.ds.depth_write);
    const bool is_z24s8 = st.zs.fmt == P::PipeFmt::kZ24UnormS8Uint;
    const uint8_t swmask = nomask ? 0xFFu : st.ds.front.writemask;
    const bool cs = st.zs.valid() && (c.mask & abi::kPipeClearStencil) && is_z24s8 && swmask;
    if (!need_sw && (cd || cs)) {
        if (st.zs.fmt != P::PipeFmt::kZ16Unorm && st.zs.fmt != P::PipeFmt::kZ32Float && !is_z24s8)
            need_sw = "depth clear format", sw_val = pipe_ev(st.zs.fmt);
        else if (st.zs.mem.vram & 255u)
            need_sw = "depth target alignment";
        if (!need_sw && is_z24s8) {
            const uint32_t zp = (st.zs.pitch >= 4u) ? (st.zs.pitch / 4u) : st.zs.width;
            const uint64_t need = z24s8_z16_plane_bytes(zp, st.zs.height) + z24s8_s8_plane_bytes(zp, st.zs.height);
            if (need > st.zs.mem.size) need_sw = "depth target too small for the Z and stencil planes";
        }
    }
    if (need_sw) {
        pipe_cpu_done(d->base, need_sw, sw_val);
        gcn_wait_idle(self);
        auto* base = reinterpret_cast<uint8_t*>(const_cast<uint32_t*>(d->base.pixels));
        const bool ok = gpu::sw::sw_pipe_clear(base, d->base.vram_bytes, st, c);
        gcn_hdp_flush(d);
        d->tc_dirty = true;
        return ok;
    }
    gcn_pipe_flush_rt(d);

    // Whole unmasked RGBA8 rows fill by CP DMA; masked, scissored or other formats draw a rectangle
    if (c.mask & abi::kPipeClearColor) {
        for (uint32_t i = 0u; i < st.ncolor; ++i) {
            const P::Surface& s = st.color[i];
            if (!s.valid()) continue;
            const uint8_t m = nomask ? 0xFu : (st.blend[i].color_mask & 0xFu);
            if (m == 0u) continue;
            const P::Rect r = clear_rect(st, s.width, s.height);
            if (r.w == 0u || r.h == 0u) continue;
            if (m != 0xFu || (s.fmt != P::PipeFmt::kR8G8B8A8Unorm && s.fmt != P::PipeFmt::kB8G8R8A8Unorm)) {
                if (!clear_color_draw(d, s, m, r, c)) return false;
                continue;
            }
            const CbFmtDesc cf = map_cb_fmt(s.fmt);
            const uint8_t r8 = float_to_unorm8(c.color[0]);
            const uint8_t g8 = float_to_unorm8(c.color[1]);
            const uint8_t b8 = float_to_unorm8(c.color[2]);
            const uint8_t a8 = float_to_unorm8(c.color[3]);
            const uint32_t px = (cf.comp_swap == 1u)
                ? (static_cast<uint32_t>(b8) | (static_cast<uint32_t>(g8) << 8) |
                   (static_cast<uint32_t>(r8) << 16) | (static_cast<uint32_t>(a8) << 24))
                : (static_cast<uint32_t>(r8) | (static_cast<uint32_t>(g8) << 8) |
                   (static_cast<uint32_t>(b8) << 16) | (static_cast<uint32_t>(a8) << 24));
            const uint32_t stride_bytes = (s.pitch >= s.width * 4u) ? s.pitch : (s.width * 4u);
            if (r.x == 0u && r.w * 4u == stride_bytes) {
                const uint64_t dst_mc = d->vram_mc_base + s.mem.vram + static_cast<uint64_t>(r.y) * stride_bytes;
                if (!gcn_emit_dma_fill(d, dst_mc, px, stride_bytes * r.h)) return false;
            } else {
                for (uint32_t row = 0u; row < r.h; ++row) {
                    const uint64_t dst_mc = d->vram_mc_base + s.mem.vram +
                                            static_cast<uint64_t>(r.y + row) * stride_bytes + r.x * 4u;
                    if (!gcn_emit_dma_fill(d, dst_mc, px, r.w * 4u)) return false;
                    if ((row & 63u) == 63u) gcn_ring_commit(d);
                }
            }
            gcn_emit_cache_sync(d, kCoherCbActionEna | kCoherCb0DestBaseEna);
        }
    }

    // Whole Z24S8 planes and whole Z16/Z32F rows fill by CP DMA; scissored or stencil-masked clears draw
    if (cd || cs) {
        const P::Rect r = clear_rect(st, st.zs.width, st.zs.height);
        const bool whole = r.x == 0u && r.y == 0u && r.w == st.zs.width && r.h == st.zs.height;
        const uint32_t bpp = (st.zs.fmt == P::PipeFmt::kZ16Unorm) ? 2u : 4u;
        const uint32_t stride_bytes = (st.zs.pitch >= st.zs.width * bpp) ? st.zs.pitch : (st.zs.width * bpp);
        const bool dma = is_z24s8 ? whole && (!cs || swmask == 0xFFu)
                                  : r.x == 0u && r.w * bpp == stride_bytes && ((stride_bytes * r.h) & 3u) == 0u;
        if (r.w == 0u || r.h == 0u) {
        } else if (!dma) {
            if (!clear_zs_draw(d, st.zs, cd, cs, swmask, r, c)) return false;
        } else if (is_z24s8) {
            const uint32_t zp = (st.zs.pitch >= 4u) ? (st.zs.pitch / 4u) : st.zs.width;
            const uint64_t z16_bytes = z24s8_z16_plane_bytes(zp, st.zs.height);
            const uint64_t s8_bytes  = z24s8_s8_plane_bytes(zp, st.zs.height);
            const uint64_t db_mc = d->vram_mc_base + st.zs.mem.vram;
            if (cd && z16_bytes > 0u) {
                const float cl = !(c.depth > 0.0f) ? 0.0f : (c.depth >= 1.0f ? 1.0f : c.depth);
                const uint16_t z16 = static_cast<uint16_t>(cl * 65535.0f + 0.5f);
                const uint32_t zval = static_cast<uint32_t>(z16) | (static_cast<uint32_t>(z16) << 16);
                if (!gcn_emit_dma_fill(d, db_mc, zval, static_cast<uint32_t>(z16_bytes))) return false;
            }
            if (cs && s8_bytes > 0u) {
                const uint32_t sb = static_cast<uint32_t>(c.stencil);
                const uint32_t sval = sb | (sb << 8) | (sb << 16) | (sb << 24);
                if (!gcn_emit_dma_fill(d, db_mc + z16_bytes, sval, static_cast<uint32_t>(s8_bytes))) return false;
            }
            gcn_emit_cache_sync(d, kCoherDbActionEna | kCoherDbDestBaseEna);
        } else {
            uint32_t zval = 0u;
            if (st.zs.fmt == P::PipeFmt::kZ32Float) {
                zval = f32_bits(c.depth);
            } else {
                const float cl = !(c.depth > 0.0f) ? 0.0f : (c.depth >= 1.0f ? 1.0f : c.depth);
                const uint16_t z16 = static_cast<uint16_t>(cl * 65535.0f + 0.5f);
                zval = static_cast<uint32_t>(z16) | (static_cast<uint32_t>(z16) << 16);
            }
            const uint64_t dst_mc = d->vram_mc_base + st.zs.mem.vram + static_cast<uint64_t>(r.y) * stride_bytes;
            if (!gcn_emit_dma_fill(d, dst_mc, zval, stride_bytes * r.h)) return false;
            gcn_emit_cache_sync(d, kCoherDbActionEna | kCoherDbDestBaseEna);
        }
    }

    gcn_ring_commit(d);
    return true;
}

bool pipe_write_hook(FbDev* self, uint64_t dst, const void* data, uint32_t bytes) {
    GcnDev* d = gcn_dev(self);
    if (!d->base.pixels || dst > d->base.vram_bytes || bytes > d->base.vram_bytes - dst) return false;
    if (bytes == 0u) return true;
    if (d->ring_ready) gcn_wait_idle(self);
    auto* p = reinterpret_cast<volatile uint8_t*>(
        reinterpret_cast<uintptr_t>(d->base.pixels) + static_cast<size_t>(dst));
    const auto* s = static_cast<const uint8_t*>(data);
    const uint32_t dw = ((dst & 3u) == 0u) ? (bytes >> 2) : 0u;
    if (dw > 0u) {
        auto* p32 = reinterpret_cast<volatile uint32_t*>(p);
        for (uint32_t i = 0u; i < dw; ++i) {
            uint32_t v;
            __builtin_memcpy(&v, s + i * 4u, 4u);
            p32[i] = v;
        }
    }
    for (uint32_t i = dw * 4u; i < bytes; ++i) p[i] = s[i];
    gcn_hdp_flush(d);
    d->tc_dirty = true;
    return true;
}

bool pipe_copy_hook(FbDev* self, uint64_t dst, uint64_t src, uint64_t bytes) {
    GcnDev* d = gcn_dev(self);
    if (bytes == 0u) return true;
    if (dst > d->base.vram_bytes || src > d->base.vram_bytes ||
        bytes > d->base.vram_bytes - dst || bytes > d->base.vram_bytes - src) return false;
    if (!d->ring_ready || bytes > 0xFFFFFFFFu) return false;
    gcn_pipe_flush_rt(d);
    if (!gcn_emit_dma_copy(d, d->vram_mc_base + dst, d->vram_mc_base + src, static_cast<uint32_t>(bytes))) {
        return false;
    }
    gcn_emit_cache_sync(d, kCoherTcActionEna | kCoherTcl1ActionEna | kCoherCbActionEna | kCoherCb0DestBaseEna);
    gcn_ring_commit(d);
    d->tc_dirty = true;
    return true;
}

// Blit as a rectangle sampling the source (util_blitter_blit_generic): texel fetch when unscaled, filtered
// normalized samples when scaled; depth surfaces of one format copy depth through the Z export
bool is_draw_depth(P::PipeFmt f) { return f == P::PipeFmt::kZ16Unorm || f == P::PipeFmt::kZ32Float; }

// Why a blit cannot draw: formats the CB or the texture unit lacks (Z24S8 keeps separate Z and stencil planes)
const char* blit_draw_refusal(const P::Surface& ds, const P::Surface& ss, uint32_t& val) {
    const bool depth = is_draw_depth(ds.fmt);
    if (depth && ss.fmt != ds.fmt) return val = pipe_ev(ss.fmt), "depth blit between formats";
    if (!depth && !map_cb_fmt(ds.fmt).valid) return val = pipe_ev(ds.fmt), "blit destination format";
    if (!map_tex_fmt(ss.fmt).valid) return val = pipe_ev(ss.fmt), "blit source format";
    if (ds.mem.vram & 255u) return "blit destination alignment";
    if (depth && (ss.mem.vram & 255u)) return "blit source alignment";
    return nullptr;
}

bool blit_draw(GcnDev* d, const P::Surface& ds, const P::Rect& dr, const P::Surface& ss, const P::Rect& sr,
               abi::PipeFilter filter, bool mirror_x, bool mirror_y) {
    const bool depth = is_draw_depth(ds.fmt);
    const bool scaled = dr.w != sr.w || dr.h != sr.h;
    P::State* st = meta_state(d);
    if (!st) return no(d, "out of memory");
    const bool f32 = !depth && map_cb_fmt(ds.fmt).col_fmt == 9u;
    const MetaSh fs = depth ? (scaled ? kMetaSampleZ : kMetaFetchZ)
                            : scaled ? (f32 ? kMetaSampleF32 : kMetaSample) : (f32 ? kMetaFetchF32 : kMetaFetch);
    st->vs = reinterpret_cast<P::Shader*>(meta_shader(d, kMetaVs));
    st->fs = reinterpret_cast<P::Shader*>(meta_shader(d, fs));
    if (depth) {
        st->zs = ds;
        st->ds.depth_test = st->ds.depth_write = true;
        st->ds.depth_func = abi::PipeCompare::kAlways;
    } else {
        st->color[0] = ds, st->ncolor = 1u;
    }
    P::TexBinding& tb = st->tex[1][0];
    tb.tex.mem = ss.mem, tb.tex.fmt = ss.fmt, tb.tex.target = abi::PipeTexTarget::k2D;
    tb.tex.width = ss.width, tb.tex.height = ss.height, tb.tex.pitch = ss.pitch;
    tb.samp.wrap[0] = tb.samp.wrap[1] = tb.samp.wrap[2] = abi::PipeWrap::kClampToEdge;
    // Depth and unscaled blits sample the nearest texel; linear filtering only for scaled colour
    tb.samp.min = tb.samp.mag = depth || !scaled ? abi::PipeFilter::kNearest : filter;
    tb.samp.mip = abi::PipeMipFilter::kNone, tb.samp.min_lod = tb.samp.max_lod = 0.0f;
    float tc[4] = {static_cast<float>(sr.x + (mirror_x ? sr.w : 0u)), static_cast<float>(sr.y + (mirror_y ? sr.h : 0u)),
                   static_cast<float>(sr.x + (mirror_x ? 0u : sr.w)), static_cast<float>(sr.y + (mirror_y ? 0u : sr.h))};
    if (scaled) {
        tc[0] /= static_cast<float>(ss.width), tc[2] /= static_cast<float>(ss.width);
        tc[1] /= static_cast<float>(ss.height), tc[3] /= static_cast<float>(ss.height);
    }
    return rect_draw(d, *st, dr, ds.width, ds.height, 0.0f, tc);
}

} // namespace

bool pipe_blit_hook(FbDev* self, const P::Surface& ds, const P::Rect& dr,
                    const P::Surface& ss, const P::Rect& sr, abi::PipeFilter filter, bool mirror_x, bool mirror_y) {
    GcnDev* d = gcn_dev(self);
    if (!d->base.pixels) return no(d, "no CPU view of VRAM");

    // Depth/stencil is DB-tiled: DMA copies only whole surfaces of one layout
    const P::FmtInfo& zfi = P::fmt_info(ds.fmt);
    if (d->ring_ready && zfi.kind == P::kDepth && ds.fmt == ss.fmt && !mirror_x && !mirror_y &&
        ds.width == ss.width && ds.height == ss.height && ds.pitch == ss.pitch &&
        dr.x == 0u && dr.y == 0u && sr.x == 0u && sr.y == 0u && dr.w == ds.width && dr.h == ds.height &&
        sr.w == dr.w && sr.h == dr.h) {
        gcn_pipe_flush_rt(d);
        const uint64_t bytes = (ds.mem.size < ss.mem.size ? ds.mem.size : ss.mem.size) & ~uint64_t{3};
        if (bytes <= 0xFFFFFFFFu && gcn_emit_dma_copy(d, d->vram_mc_base + ds.mem.vram, d->vram_mc_base + ss.mem.vram,
                                                      static_cast<uint32_t>(bytes))) {
            gcn_emit_cache_sync(d, kCoherDbActionEna | kCoherDbDestBaseEna | kCoherTcActionEna | kCoherTcl1ActionEna);
            gcn_ring_commit(d);
            d->tc_dirty = true;
            return true;
        }
    }
    // Fast path: 1:1 same-format linear blit via hardware DMA
    if (d->ring_ready && zfi.kind != P::kDepth && !mirror_x && !mirror_y && ds.fmt == ss.fmt && dr.w == sr.w &&
        dr.h == sr.h) {
        gcn_pipe_flush_rt(d);
        const P::FmtInfo& fi = zfi;
        if (!fi.compressed && fi.bytes > 0u) {
            const uint32_t row_bytes = dr.w * fi.bytes;
            const uint32_t dpitch = (ds.pitch >= ds.width * fi.bytes) ? ds.pitch : (ds.width * fi.bytes);
            const uint32_t spitch = (ss.pitch >= ss.width * fi.bytes) ? ss.pitch : (ss.width * fi.bytes);
            if ((row_bytes & 3u) == 0u && ((dr.x * fi.bytes) & 3u) == 0u && ((sr.x * fi.bytes) & 3u) == 0u &&
                (ds.mem.vram & 3u) == 0u && (ss.mem.vram & 3u) == 0u) {
                if (dr.x == 0u && sr.x == 0u && row_bytes == dpitch && dpitch == spitch) {
                    const uint64_t dmc = d->vram_mc_base + ds.mem.vram + static_cast<uint64_t>(dr.y) * dpitch;
                    const uint64_t smc = d->vram_mc_base + ss.mem.vram + static_cast<uint64_t>(sr.y) * spitch;
                    if (gcn_emit_dma_copy(d, dmc, smc, row_bytes * dr.h)) {
                        gcn_emit_cache_sync(d, kCoherCbActionEna | kCoherCb0DestBaseEna | kCoherTcActionEna | kCoherTcl1ActionEna);
                        gcn_ring_commit(d);
                        d->tc_dirty = true;
                        return true;
                    }
                } else {
                    bool ok = true;
                    for (uint32_t row = 0u; row < dr.h; ++row) {
                        const uint64_t dmc = d->vram_mc_base + ds.mem.vram +
                                             static_cast<uint64_t>(dr.y + row) * dpitch + dr.x * fi.bytes;
                        const uint64_t smc = d->vram_mc_base + ss.mem.vram +
                                             static_cast<uint64_t>(sr.y + row) * spitch + sr.x * fi.bytes;
                        if (!gcn_emit_dma_copy(d, dmc, smc, row_bytes)) { ok = false; break; }
                        if ((row & 63u) == 63u) gcn_ring_commit(d);
                    }
                    if (ok) {
                        gcn_emit_cache_sync(d, kCoherCbActionEna | kCoherCb0DestBaseEna | kCoherTcActionEna | kCoherTcl1ActionEna);
                        gcn_ring_commit(d);
                        d->tc_dirty = true;
                        return true;
                    }
                }
            }
        }
    }

    // Scaled, format-converting, mirrored or unaligned blits draw on the 3D engine
    uint32_t val = FbDev::kPipeNoReasonVal;
    const char* why = d->ring_ready ? blit_draw_refusal(ds, ss, val) : "no command ring";
    if (!why) {
        gcn_pipe_flush_rt(d);
        return blit_draw(d, ds, dr, ss, sr, filter, mirror_x, mirror_y);
    }
    if (mirror_x || mirror_y) return no(d, "mirrored blit");
    pipe_cpu_done(d->base, why, val);
    if (d->ring_ready) gcn_wait_idle(self);
    auto* base = reinterpret_cast<uint8_t*>(const_cast<uint32_t*>(d->base.pixels));
    const bool ok = gpu::sw::sw_pipe_blit(base, d->base.vram_bytes, ds, dr, ss, sr, filter);
    gcn_hdp_flush(d);
    d->tc_dirty = true;
    return ok;
}

void gcn_pipe_flush_rt(GcnDev* d) {
    if (!d || !d->ring_ready || !d->pipe_cb_dirty) return;
    if (!gcn_ring_wait_space(d, 24u)) return;
    auto emit = [d](uint32_t dw) { gcn_ring_emit(d, dw); };
    emit(pm4_type3(kPm4EventWrite, 1u));
    emit((4u << 8) | 0x0Fu); // VS_PARTIAL_FLUSH
    emit(pm4_type3(kPm4EventWrite, 1u));
    emit((4u << 8) | 0x10u); // PS_PARTIAL_FLUSH
    gcn_emit_cache_sync(d, kCoherCbActionEna | kCoherCb0DestBaseEna | kCoherDbActionEna | kCoherDbDestBaseEna);
    d->pipe_cb_dirty = false;
    d->tc_dirty = true;
}

void gcn_pipe_attach(GcnDev* d) {
    if (!d || !d->ring_ready) return;
    FbDev& b = d->base;
    b.pipe_caps           = pipe_caps_hook;
    b.pipe_shader_create  = pipe_shader_create_hook;
    b.pipe_shader_destroy = pipe_shader_destroy_hook;
    b.pipe_draw           = pipe_draw_hook;
    b.pipe_draw_supported = pipe_draw_supported_hook;
    b.pipe_clear          = pipe_clear_hook;
    b.pipe_blit           = pipe_blit_hook;
    b.pipe_write          = pipe_write_hook;
    b.pipe_copy           = pipe_copy_hook;
    // LINEAR_ALIGNED targets and LINEAR_GENERAL textures; each draw flushes HDP and syncs the texture cache
    b.pipe_2d_pitch = 256u, b.pipe_tex_linear = true, b.pipe_cpu_upload = true;
}

} // namespace fb::gcn
