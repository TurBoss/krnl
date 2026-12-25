// PowerVR Rogue BXE-4-32 USC instruction encoder and small fragment shader emitter
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Captured vendor templates (hardware verified) and instruction groups assembled after the Rogue ISA description
// (Mesa src/imagination/pco/pco_isa.py, operand routing pco_map.py), cross-checked against Mesa's generated packers
// (docs/pvr-rogue.md, "Shader instruction encodings").

#pragma once

#include "core/shader/ir.h"
#include "core/vec.h"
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
// Lowest run of count temps among the n free temps below next_temp (pool entries < 240), taken out of the pool;
// 0xff if there is none
uint8_t take_free_run(uint8_t* pool, uint32_t& n, uint32_t next_temp, uint32_t count);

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
uint32_t enc_unpck_u8888(uint8_t* out, Reg dst, Reg src = pixout(0));

uint32_t enc_max(uint8_t* out, Reg dst, Reg src0, Reg src1);
uint32_t enc_min(uint8_t* out, Reg dst, Reg src0, Reg src1);
uint32_t enc_pack_u8888(uint8_t* out, Reg dst, Reg src);
uint32_t enc_mov(uint8_t* out, Reg dst, Reg src, bool olchk = false);
uint32_t enc_mov_imm(uint8_t* out, Reg dst, uint32_t imm);
uint32_t enc_fma(uint8_t* out, Reg dst, Reg src0, Reg src1, Reg src2, bool sat = false,
                   bool s0_neg = false, bool s0_abs = false);
uint32_t enc_mul(uint8_t* out, Reg dst, Reg src0, Reg src1, bool sat = false,
                 bool s0_flr = false, bool s0_neg = false, bool s0_abs = false);
// Single-source float op (`sngl` group): rcp, rsq, log2 and exp2.  Emits the
// compact 8-byte PCO form when both registers fit 1-bit bank / 6-bit index,
// otherwise the extended PCO form (even byte length, word padded with 0xff).
enum class SnglOp : uint32_t { kRcp = 0, kRsq = 1, kLog2 = 2, kExp2 = 3 };
uint32_t enc_sngl(uint8_t* out, Reg dst, Reg src, SnglOp op);
// Execution condition of a group (pco_isa.py F_CC): pe, pe and p0, always, pe and not p0
enum class Cc : uint8_t { kPe = 0, kPeP0 = 1, kAlways = 2, kPeNotP0 = 3 };
enum class TstOp : uint8_t { kZ = 0, kGz = 1, kGez = 2, kC = 3, kE = 4, kG = 5, kGe = 6, kNe = 7, kL = 8, kLe = 9 };
enum class TstType : uint8_t { kF32 = 0, kU16 = 1, kS16 = 2, kU8 = 3, kS8 = 4, kU32 = 5, kS32 = 6 };
enum class LogicOp : uint8_t { kOr = 0, kAnd = 1, kXor = 2, kNor = 4, kNand = 5, kXnor = 6 };
enum class ShiftOp : uint8_t { kLsl = 0, kShr = 1, kRol = 2, kAsr = 4 };
enum class CndOp : uint8_t { kSt = 0, kEf = 1, kSm = 2, kLt = 3, kEnd = 4 };
enum class Pcnd : uint8_t { kAlways = 0, kP0True = 1, kNever = 2, kP0False = 3 };
enum class Bpred : uint8_t { kCc = 0, kAllInst = 1, kAnyInst = 2 };
enum class DmaAtom : uint8_t { kAdd = 0, kSub = 1, kXchg = 2, kUMin = 4, kIMin = 5, kUMax = 6, kIMax = 7, kAnd = 8, kOr = 9, kXor = 10 };
struct IntMods {
    bool sgn = false, s0neg = false, s0abs = false, s2neg = false;
};

uint32_t enc_ditr(uint8_t* out, Reg dst, uint32_t drc, Reg coeff, uint32_t count,
                  uint32_t perspective_ctrl, Reg wcoeff, bool sat = false, Cc cc = Cc::kPe);
// Moves as Mesa O_MBYP / O_MOVI32 groups, with an execution condition
uint32_t enc_mbyp(uint8_t* out, Reg dst, Reg src, Cc cc = Cc::kPe);
uint32_t enc_movi32(uint8_t* out, Reg dst, uint32_t imm, Cc cc = Cc::kPe);
// Control groups: nop (end of program with end), relative branch in bytes from this group, conditional mask update
// emc = op(src, adjust) at every instance (s2 only for kSm)
uint32_t enc_ctrl_nop(uint8_t* out, bool end, Cc cc = Cc::kPe);
uint32_t enc_br(uint8_t* out, int32_t rel, Bpred bp, Cc cc = Cc::kPe);
uint32_t enc_cnd(uint8_t* out, CndOp op, Reg emc, Reg src, uint32_t adjust, Pcnd pcnd, const Reg* s2 = nullptr);
// dst = s0 * s1 + s2, low 32 bits; {hi, lo} = {s1, s0} + s2
uint32_t enc_imadd32(uint8_t* out, Reg dst, Reg s0, Reg s1, Reg s2, const IntMods& m = {});
uint32_t enc_add64_32(uint8_t* out, Reg lo, Reg hi, Reg s0, Reg s1, Reg s2);
uint32_t enc_minmax(uint8_t* out, Reg dst, Reg a, Reg b, bool max, TstType t);
// Ceiling of a float after Mesa's O_FCEIL group: -0.5 gives +0
uint32_t enc_fceil(uint8_t* out, Reg dst, Reg src);
// dst = a op b ? ~0 : 0; dst = cond != 0 ? a : b; p0 = src == 0
uint32_t enc_bcmp(uint8_t* out, Reg dst, Reg a, Reg b, TstOp op, TstType t);
uint32_t enc_bcsel(uint8_t* out, Reg dst, Reg cond, Reg a, Reg b);
uint32_t enc_tstz_p0(uint8_t* out, Reg src, TstType t);
uint32_t enc_fds(uint8_t* out, Reg dst, Reg src, bool y);
uint32_t enc_logical(uint8_t* out, Reg dst, Reg a, Reg b, LogicOp op);
uint32_t enc_shift(uint8_t* out, Reg dst, Reg v, Reg n, ShiftOp op);
// Global memory: ld chans dwords at the address pair addr..addr+1 to dst..; st32 and atomics take {lo, hi, data..} at
// addr_data, st32 its data at addr_data + 2; the atomic returns the old value in dst
uint32_t enc_ld(uint8_t* out, Reg dst, Reg addr, uint32_t chans, uint32_t drc);
uint32_t enc_st32(uint8_t* out, Reg data, Reg addr_data, uint32_t chans, uint32_t drc);
uint32_t enc_atomic(uint8_t* out, Reg dst, Reg addr_data, DmaAtom op, uint32_t drc);
// Fragment visibility feedback (alpha test form); instances that do not execute it are discarded
uint32_t enc_alphaf(uint8_t* out, Reg s0, Reg s1, Reg s2, Cc cc);

// Instruction groups assembled field by field after the Rogue ISA (Mesa src/imagination/pco/pco_isa.py, group layout
// pco_binary.c), each operand in its smallest source / destination form. Return the byte count, 0 if out of range.
// Group header olchk (byte 1 bit 3, pco_isa.py): set on every group that reads or writes an output register, as Mesa
// does (pco_legalize.c ref_needs_olchk, pco_trans_nir.c)
inline uint32_t with_olchk(uint8_t* g, uint32_t n) {
    if (n) g[1] = static_cast<uint8_t>(g[1] | 8u);
    return n;
}
enum class PckFmt : uint8_t { kU8888 = 0, kU32 = 6, kS32 = 7, kF16F16 = 14, kF32 = 15 };
// pck: float to fmt, rpt consecutive sources; rtz rounds to zero, scale normalises
uint32_t enc_pck(uint8_t* out, Reg dst, Reg src, PckFmt fmt, bool rtz, bool scale, uint32_t rpt = 1u);
// unpck: fmt to float, rpt elements of src from element 0 into consecutive destinations
uint32_t enc_unpck(uint8_t* out, Reg dst, Reg src, PckFmt fmt, bool scale_rtz, uint32_t rpt = 1u);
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
    bool soo = false;      // lookup word with texel offsets behind the other data words
};
uint32_t enc_smp(uint8_t* out, const Smp& s);

// Constant register aliases for common float values.
constexpr uint16_t kConstZero = 0u; // 0.0f
constexpr uint16_t kConstOne = 64u; // 1.0f

// Output of a colour target in the pixel output registers, as the PBE reads it (Mesa pco_nir_pvfio.c pack_to_format):
// packed U8 in one register, F16 per channel in one or two, one raw F32 channel
// kInt: integer fields packed into whole registers, low bits kept (pco_nir_pvfio.c pack_to_format)
enum class OutFmt : uint8_t { kU8, kF16, kF32, kInt };
struct FragOut {
    OutFmt fmt = OutFmt::kU8;
    uint8_t chans = 4u;
    uint8_t reg = 0xffu; // first output register; 0xff: register t
    bool norm = true;    // fixed point target: colour clamped to [0, 1] before blending
    bool clamp = false;  // clamped to [0, 1] before packing (sRGB)
    uint8_t bits = 0;    // kInt: bits per field, 10 for 10, 10, 10, 2
    bool operator==(const FragOut&) const = default;
};
// Output registers of the packed integer fields
constexpr uint32_t int_out_regs(const FragOut& o) { return o.bits == 10u ? 1u : (o.bits * o.chans + 31u) / 32u; }

// Raw blend state (numeric values match abi::PipeBlendFactor / PipeBlendEq).
struct FragBlend {
    bool enable = false;
    uint8_t src_rgb = 0, dst_rgb = 0, eq_rgb = 0;
    uint8_t src_a = 0, dst_a = 0, eq_a = 0;
    uint8_t color_mask = 0xfu;
    float color[4] = {};
    bool logic = false;    // logic op on the packed UNORM8 colour instead of blending (GL 4.6 section 17.3.9)
    uint8_t logic_op = 3u; // abi::PipeLogicOp
    FragOut out{};
    bool active() const { return enable || logic || color_mask != 0xfu; }
    // a factor of the second colour (Src1Color .. OneMinusSrc1Alpha, 15..18)
    bool dual_source() const { return enable && (src_rgb >= 15u || dst_rgb >= 15u || src_a >= 15u || dst_a >= 15u); }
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
    kMetaLayers,       // f32 layers; 3D: base level depth + 0.5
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

// Program properties besides the code
struct FragInfo {
    uint32_t temps = 0; // scalar temp registers required (r0..temps-1)
    uint32_t input_index = 0;
    bool uses_varying = false;
    bool perspective = false;
    uint32_t np_mask = 0;      // perspective draws: inputs iterated without perspective (noperspective, flat)
    uint32_t input_count = 1u; // number of vec4 inputs (1..4)
    uint32_t num_targets = 1u; // number of MRT color targets (1..4)
    uint32_t target_mask = 1u; // bitmask of written color targets
    bool uses_discard = false; // fragment shader executes kKill
    bool uses_control_flow = false;
    bool uses_texture = false; // at least one sampler/kTex present
    uint32_t texture_unit = 0; // last sampled unit (compatibility/diagnostics)
    uint32_t texture_mask = 0; // bit per unit sampled by the fragment shader
    uint32_t shared_units = 0; // unit state blocks before the driver data: highest declared sampler unit + 1
    uint32_t meta_mask = 0;    // units whose driver data (TexMeta) the shader reads
    const char* why = nullptr;
};

// Move-only; copy_from duplicates the code. Fragment code takes USC buffer pages 1..7 behind the pixel kick (raster.cc).
struct FragProgram : FragInfo {
    static constexpr uint32_t kMaxBytes = 7u * 4096u;
    gpu::Vec<uint8_t> code;
    uint32_t bytes() const { return static_cast<uint32_t>(code.size()); }
    bool copy_from(const FragProgram& o) {
        static_cast<FragInfo&>(*this) = o;
        return code.copy_from(o.code);
    }
};

// Shared dwords a draw loads for p, in whole state blocks
constexpr uint32_t frag_shared_dwords(const FragProgram& p) {
    uint32_t n = kTexStateDwords * p.shared_units;
    for (uint32_t u = 0; u < kMaxTextureUnits; ++u)
        if (p.meta_mask & (1u << u)) n = tex_meta_reg(p.shared_units, u) + kTexMetaDwords;
    return (n + kTexStateDwords - 1u) / kTexStateDwords * kTexStateDwords;
}

struct ComputeProgram {
    static constexpr uint32_t kMaxBytes = 32u * 1024u;
    gpu::Vec<uint8_t> code;
    uint32_t bytes() const { return static_cast<uint32_t>(code.size()); }
    uint32_t temps = 0;
    uint32_t coeffs = 0;
    uint32_t shared_dwords = 0;
    uint32_t local_size[3] = {1u, 1u, 1u};
    bool uses_control_flow = false;
    uint32_t sbuf_mask = 0;
    const char* why = nullptr;
};

struct VertProgram {
    static constexpr uint32_t kMaxBytes = 4096u;
    gpu::Vec<uint8_t> code;
    uint32_t bytes() const { return static_cast<uint32_t>(code.size()); }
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
                      const FragConsts* consts = nullptr, uint32_t np_mask = 0);
// The same with blending, colour mask and logic op per colour target
bool compile_fragment(const gpu::shader::Module& ir, FragProgram& out, bool perspective,
                      const FragBlend (&blends)[kMaxColorTargets], const FragConsts* consts = nullptr,
                      uint32_t np_mask = 0);

bool compile_compute(const gpu::shader::Module& ir, ComputeProgram& out);

// Background object (load-op) of targets colour targets: target t sampled at the pixel position (special registers
// x_p, y_p, Mesa pco_isa.py:68-71) with sampler and image state in shared registers 8 t and 8 t + 4, packed into its
// output registers as outs[t] (after Mesa pvr_uscgen_loadop); 1 to kMaxColorTargets
constexpr Reg kSrPixelX = {0u, 97u}, kSrPixelY = {0u, 100u};
constexpr uint32_t kBackgroundMaxBytes = 1024u, kBackgroundTemps = 8u;
bool compile_background(uint32_t targets, const FragOut* outs, gpu::Vec<uint8_t>& code);
// Output registers of targets outs (0xff: register t) in range and apart; the first of each in reg
bool out_regs(const FragOut* outs, uint32_t targets, uint8_t* reg);

} // namespace pvr::rogue::usc
