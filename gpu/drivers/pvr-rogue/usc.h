// PowerVR Rogue BXE-4-32 USC instruction encoder and small fragment shader emitter
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Instruction encodings follow Mesa 22.1.3 Imagination Rogue tables
// (src/imagination/rogue/rogue_encode.c, MIT), validated against the captured
// vendor shaders and Mesa's host compiler output.

#pragma once

#include "core/shader/ir.h"
#include <stdint.h>

namespace pvr::rogue::usc {

struct Reg {
    uint8_t bank = 0; // 0 const/internal/pixel-out, 1 temp, 2 vertex-in, 3 coeff, 4 shared
    uint16_t num = 0;
};

constexpr Reg temp(uint16_t n) { return {1u, n}; }
constexpr Reg vertex_in(uint16_t n) { return {2u, n}; }
constexpr Reg const_reg(uint16_t n) { return {0u, n}; }
constexpr Reg internal(uint16_t n) { return {0u, static_cast<uint16_t>(36u + n)}; }
constexpr Reg pixout(uint16_t n) { return {0u, static_cast<uint16_t>(32u + n)}; }
constexpr Reg coeff(uint16_t n) { return {3u, n}; }
constexpr Reg shared(uint16_t n) { return {4u, n}; }

// Low-level instruction encoders. Each writes the full template (including
// padding bytes) and returns its byte count.
uint32_t enc_nop(uint8_t* out);
uint32_t enc_end_frag(uint8_t* out);
uint32_t enc_end_vert(uint8_t* out);
// WDF control group; `pad` (even, up to 14) appends pco-style align padding
// and extends the group header length (pad=2 emits the captured 03 80 6a ff
// f1 ff form).
uint32_t enc_wdf(uint8_t* out, uint32_t drc, uint32_t pad = 0u);
// 14-byte smp2d instruction group for normalized float 2D sampling with four
// channels: s0=image state, s1=coordinates (two consecutive temps), s2=sampler
// state, s3=const0 (unused), s4=result base. Returns 0 if the operands need an
// encoding outside the supported variants.
uint32_t enc_smp2d(uint8_t* out, Reg dst, uint32_t drc, Reg coord, Reg image,
                   Reg sampler, uint32_t channels, bool fcnorm = true,
                   bool nncoords = false);
// 16-byte repeat-4 unpck.u8888.scale group: unpacks the packed PIXOUT
// destination colour into four consecutive float temps starting at dst.
// Returns 0 if dst is not a temp register with number <= 63.
uint32_t enc_unpck_u8888(uint8_t* out, Reg dst);
uint32_t enc_ditr(uint8_t* out, Reg dst, uint32_t drc, Reg coeff, uint32_t count,
                  uint32_t perspective_ctrl, Reg wcoeff, bool sat = false);
uint32_t enc_pixiter_w(uint8_t* out, Reg dst, uint32_t drc, Reg coeff, Reg wcoeff,
                       uint32_t components, bool sat = false);
uint32_t enc_max(uint8_t* out, Reg dst, Reg src0, Reg src1);
uint32_t enc_min(uint8_t* out, Reg dst, Reg src0, Reg src1);
uint32_t enc_pack_u8888(uint8_t* out, Reg dst, Reg src);
uint32_t enc_mov(uint8_t* out, Reg dst, Reg src, bool olchk = false);
uint32_t enc_mov_imm(uint8_t* out, Reg dst, uint32_t imm);
uint32_t enc_fma(uint8_t* out, Reg dst, Reg src0, Reg src1, Reg src2, bool sat = false,
                   bool s0_neg = false, bool s0_abs = false);
uint32_t enc_mul(uint8_t* out, Reg dst, Reg src0, Reg src1, bool sat = false,
                 bool s0_flr = false);
// Single-source float op (`sngl` group): rcp, rsq, log2 and exp2.  Emits the
// compact 8-byte PCO form when both registers fit 1-bit bank / 6-bit index,
// otherwise the extended PCO form (even byte length, word padded with 0xff).
enum class SnglOp : uint32_t { kRcp = 0, kRsq = 1, kLog2 = 2, kExp2 = 3 };
uint32_t enc_sngl(uint8_t* out, Reg dst, Reg src, SnglOp op);
// Hardware fragment discard / depth feedback (ATST + DEPTHF) and compute memory/sync ops.
uint32_t enc_atst(uint8_t* out, uint32_t drc, Reg src, Reg ref, uint32_t cmp_mode);
uint32_t enc_depthf(uint8_t* out);
uint32_t enc_ld(uint8_t* out, uint32_t drc, Reg dst, Reg addr_lo, uint32_t burst_len = 1u);
uint32_t enc_st(uint8_t* out, uint32_t drc, Reg src, Reg addr_lo, uint32_t burst_len = 1u);
uint32_t enc_barrier(uint8_t* out);
uint32_t enc_end_compute(uint8_t* out);

// Control flow, integer/bitwise ALU, comparisons, derivatives, and 3D/LOD texture encoders.
enum class IntOp : uint8_t {
    kIAdd = 0, kISub = 1, kIMul = 2, kIMin = 3, kIMax = 4,
    kUMin = 5, kUMax = 6, kAnd = 7, kOr = 8, kXor = 9,
    kShl = 10, kIShr = 11, kUShr = 12, kNot = 13,
    kINeg = 14, kIAbs = 15, kF2I = 16, kF2U = 17, kI2F = 18, kU2F = 19,
};
enum class CmpOp : uint8_t {
    kFLt = 0, kFLe = 1, kFEq = 2, kFNe = 3, kFGe = 4, kFGt = 5,
    kILt = 6, kIGe = 7, kIEq = 8, kINe = 9, kULt = 10, kUGe = 11,
};
enum class SmpLodMode : uint8_t {
    kAuto = 0, kBias = 1, kReplace = 2, kGrad = 3, kFetch = 4,
};

uint32_t enc_cndst(uint8_t* out, Reg cond);
uint32_t enc_cndef(uint8_t* out);
uint32_t enc_cndend(uint8_t* out);
uint32_t enc_br(uint8_t* out, int32_t rel_bytes);
uint32_t enc_ialu(uint8_t* out, Reg dst, Reg src0, Reg src1, IntOp op);
uint32_t enc_tst(uint8_t* out, Reg dst, Reg src0, Reg src1, CmpOp op);
uint32_t enc_sel(uint8_t* out, Reg dst, Reg cond, Reg src1, Reg src2);
uint32_t enc_dsx(uint8_t* out, Reg dst, Reg src);
uint32_t enc_dsy(uint8_t* out, Reg dst, Reg src);
uint32_t enc_smp3d(uint8_t* out, Reg dst, uint32_t drc, Reg coord, Reg image,
                   Reg sampler, uint32_t channels, SmpLodMode lod_mode,
                   bool is_3d_or_cube = false, bool nncoords = false);

// Instruction groups assembled field by field after the Rogue ISA (Mesa src/imagination/pco/pco_isa.py, group layout
// pco_binary.c), each operand in its smallest source / destination form. Return the byte count, 0 if out of range.
enum class PckFmt : uint8_t { kU8888 = 0, kU32 = 6, kS32 = 7, kF32 = 15 };
// pck: float to fmt, rpt consecutive sources; rtz rounds to zero, scale normalises
uint32_t enc_pck(uint8_t* out, Reg dst, Reg src, PckFmt fmt, bool rtz, bool scale, uint32_t rpt = 1u);
// unpck: fmt to float
uint32_t enc_unpck(uint8_t* out, Reg dst, Reg src, PckFmt fmt, bool scale_rtz);
// imadd64: {hi, lo} = s0 * s1 + {s3, s2}, unsigned
uint32_t enc_imadd64(uint8_t* out, Reg lo, Reg hi, Reg s0, Reg s1, Reg s2, Reg s3);

// smp data words in this order: coordinates, projector, LOD (bias / replace / d/dx d/dy per axis), address lo/hi
enum class SmpLod : uint8_t { kNormal = 0, kBias = 1, kReplace = 2, kGrad = 3 };
struct Smp {
    Reg dst, data, image, sampler;
    uint32_t dim = 2u, chans = 4u; // dim 1..3
    SmpLod lod = SmpLod::kNormal;
    bool pplod = false;    // LOD word present (bias / replace)
    bool tao = false;      // texture address override: two address words replace the image state address
    bool nncoords = false; // texel unit coordinates
    bool integer = false;  // integer coordinates
    bool fcnorm = true;    // normalised float results
};
uint32_t enc_smp(uint8_t* out, const Smp& s);

// Constant register aliases for common float values.
constexpr uint16_t kConstZero = 0u; // 0.0f
constexpr uint16_t kConstOne = 64u; // 1.0f

// Raw blend state (numeric values match abi::PipeBlendFactor / PipeBlendEq).
struct FragBlend {
    bool enable = false;
    uint8_t src_rgb = 0, dst_rgb = 0, eq_rgb = 0;
    uint8_t src_a = 0, dst_a = 0, eq_a = 0;
    uint8_t color_mask = 0xfu;
    float color[4] = {};
    bool active() const { return enable || color_mask != 0xfu; }
};

constexpr uint32_t kMaxTextureUnits = 8u;
constexpr uint32_t kMaxColorTargets = 4u;

// Shared registers of a draw: per sampler unit 8 dwords (sampler state, image state), then per unit the driver data the
// shader reads for array layers (layer address = base + stride * layer), textureSize and texelFetch
enum TexMeta : uint32_t {
    kMetaLayerMax,     // f32 layers - 1
    kMetaLayerStride,  // bytes
    kMetaBaseLo,       // address of the first layer
    kMetaBaseHi,
    kMetaWidth,        // f32 base level extent + 0.5
    kMetaHeight,
    kMetaLayers,       // f32
    kMetaLevels,       // f32
    kMetaFetchSampler, // 4 dwords: point sampler over all levels
    kTexMetaDwords = kMetaFetchSampler + 4u,
};
constexpr uint32_t kTexStateDwords = 8u;
constexpr uint32_t tex_meta_reg(uint32_t shared_units, uint32_t unit) {
    return kTexStateDwords * shared_units + kTexMetaDwords * unit;
}

// Fragment constant-buffer bytes supplied to compile_fragment for kConst
// sources (inline GLSL/fixed-function constants, binding 0..15).  Buffers
// with a null data pointer are treated as unavailable and decline the draw.
struct FragConsts {
    static constexpr uint32_t kMaxBufs = 16u;
    const uint8_t* data[kMaxBufs]{};
    uint32_t bytes[kMaxBufs]{};
};

struct FragProgram {
    static constexpr uint32_t kMaxBytes = 4096u;
    uint8_t code[kMaxBytes]{};
    uint32_t bytes = 0;
    uint32_t temps = 0; // scalar temp registers required (r0..temps-1)
    uint32_t input_index = 0;
    bool uses_varying = false;
    bool perspective = false;
    uint32_t input_count = 1u; // number of vec4 inputs (1..4)
    uint32_t num_targets = 1u; // number of MRT color targets (1..4)
    uint32_t target_mask = 1u; // bitmask of written color targets
    bool uses_discard = false; // fragment shader executes kKill
    bool uses_control_flow = false;
    bool uses_texture = false; // at least one sampler/kTex present
    uint32_t texture_unit = 0; // last sampled unit (compatibility/diagnostics)
    uint32_t texture_mask = 0; // bit per unit sampled by the fragment shader
    uint32_t image_mask = 0;   // bit per storage image accessed
    uint32_t shared_units = 0; // unit state blocks before the driver data: highest declared sampler unit + 1
    uint32_t meta_mask = 0;    // units whose driver data (TexMeta) the shader reads
    const char* why = nullptr;
};

// Shared dwords a draw loads for p, in whole state blocks
constexpr uint32_t frag_shared_dwords(const FragProgram& p) {
    uint32_t n = kTexStateDwords * p.shared_units;
    for (uint32_t u = 0; u < kMaxTextureUnits; ++u)
        if (p.meta_mask & (1u << u)) n = tex_meta_reg(p.shared_units, u) + kTexMetaDwords;
    return (n + kTexStateDwords - 1u) / kTexStateDwords * kTexStateDwords;
}

struct ComputeProgram {
    static constexpr uint32_t kMaxBytes = 4096u;
    uint8_t code[kMaxBytes]{};
    uint32_t bytes = 0;
    uint32_t temps = 0;
    uint32_t coeffs = 0;
    uint32_t shared_dwords = 0;
    uint32_t local_size[3] = {1u, 1u, 1u};
    bool uses_barrier = false;
    bool uses_control_flow = false;
    uint32_t sbuf_mask = 0;
    uint32_t image_mask = 0;
    const char* why = nullptr;
};

struct VertProgram {
    static constexpr uint32_t kMaxBytes = 4096u;
    uint8_t code[kMaxBytes]{};
    uint32_t bytes = 0;
    uint32_t temps = 0;
    uint32_t input_dwords = 0;
    uint32_t output_dwords = 4;
    uint32_t stream_out_dwords = 0;
    bool uses_control_flow = false;
    const char* why = nullptr;
};

bool compile_vertex(const gpu::shader::Module& ir, VertProgram& out,
                    const FragConsts* consts = nullptr);

bool compile_fragment(const gpu::shader::Module& ir, FragProgram& out,
                      bool perspective = false, const FragBlend& blend = {},
                      const FragConsts* consts = nullptr);

bool compile_compute(const gpu::shader::Module& ir, ComputeProgram& out);

} // namespace pvr::rogue::usc
