// Tegra 2/3 GR3D fragment processor compiler: krnl shader IR to fragment programs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

#include "abi/drm.h"
#include "core/shader/ir.h"
#include "core/vec.h"

// Port of the grate Mesa driver's fragment compiler (src/gallium/drivers/grate/fp). A program runs in
// batches of alu_buffer_size EXEC slots; the driver uploads the per-EXEC words below and fills the
// constant registers of every chunk from Program::consts (grate_state.c emit_fs_program, fs_const_words).
namespace fb::tegra::fp {

// Per chunk: a program runs in up to kMaxChunks chunks the program sequencer fetches one after the other
// (NVIDIA cgc output), each with its own 32 constant registers
inline constexpr uint32_t kChunkExec = 64, kChunkMfu = 64, kChunkAlu = 64, kMaxChunks = 8;
inline constexpr uint32_t kMaxRows = 4, kNumConsts = 32, kNumTramRows = 16;
inline constexpr uint32_t kMaxLinks = 32;      // linker instructions 0x300..0x33f
inline constexpr uint32_t kNumSamplers = 16;
inline constexpr uint32_t kLogicOpUnit = kNumSamplers - 1; // the logic op table, bound by the driver
inline constexpr uint32_t kMaxRts = 8;          // colour buffers 0..7: render targets 1, 5..11

// Hardware render target of colour buffer i (grate docs, NVIDIA cgc)
constexpr uint32_t color_rt(uint32_t i) { return i ? i + 4 : 1; }

// Where a TRAM component gets its data from, for the linker program
enum class Tram : uint8_t { kNone, kFx10Low, kFx10High, kFp20 };

// Vertex output slot of a varying: (Sem << 8) | index
constexpr uint32_t semantic(gpu::shader::Sem sem, uint32_t index) { return uint32_t(sem) << 8 | index; }
constexpr gpu::shader::Sem semantic_sem(uint32_t s) { return gpu::shader::Sem(s >> 8); }
constexpr uint32_t semantic_index(uint32_t s) { return s & 0xff; }

// One TRAM component: component of the vertex output slot semantic
struct Varying {
    uint32_t semantic = 0;
    uint32_t component = 0; // 0..3 of the vertex output
    uint32_t tram_row = 0;
    uint32_t tram_comp = 0; // TRAM x..w
    Tram type = Tram::kNone;
    bool flat = false;
};

// What the driver writes into a constant register (half): offset is a dword of constant buffer 0, or the
// index the type names. kFragCoordY*: FragCoord.y = (posy - 8192) * scale + offset' with
// offset' = offset + 0.5 * scale of gpu::pipe::coord_rows() (the hardware counts integer pixel centres).
enum class ConstType : uint8_t {
    kUnused,
    kUniform,     // f32 dword of constant buffer 0
    kUniformInt,  // i32 dword, as float
    kUniformUint, // u32 dword, as float
    kImmediate,   // value
    kBlendColor,  // component offset of the blend colour
    kTexScale,    // unit * 2 + axis: 1 / size of the view's base level
    kTexSize,     // unit * 2 + axis: size of the view's base level
    kTexDescSize, // unit * 2 + axis: size of the level the descriptor starts at
    kFragCoordYScale,
    kFragCoordYOffset,
};

// One half (fx10) or both halves (fp20) of a constant register
struct Const {
    ConstType type = ConstType::kUnused;
    bool fx10 = false;
    uint32_t offset = 0;
    float value = 0.0f;
    bool operator==(const Const&) const = default;
};

// Wrap modes the program does in place of the sampler (which then clamps)
enum class Wrap : uint8_t { kHw, kRepeat, kMirror, kBorder, kClamp /* GL_CLAMP linear */, kEdge };

// Colour buffer state the program depends on: blending and the colour mask are done by the program on a
// destination read
struct Rt {
    uint8_t swizzle[4] = {0, 1, 2, 3}; // fx10 lane of the colour store receiving R, G, B, A
    abi::PipeFmt fmt = abi::PipeFmt::kNone;
    uint8_t colormask = 0xf;
    bool blend = false;
    uint8_t eq_rgb = 0, src_rgb = 1, dst_rgb = 0, eq_a = 0, src_a = 1, dst_a = 0; // PipeBlendEq, PipeBlendFactor
    bool operator==(const Rt&) const = default;
};

struct Key {
    Rt rt[kMaxRts];
    uint8_t nr_cbufs = 1;
    // discarding shaders store depth and stencil from the program
    bool late_depth = false, late_stencil = false;
    // sampler view swizzle: abi::kPipeSwz* + 1, 0 keeps the channel
    uint8_t tex_swizzle[kNumSamplers][4] = {};
    // vertex colours are clamped to [0, 1]: interpolated as fx10
    bool clamped_colors = false;
    // colour inputs take the provoking vertex value (kPipeRsFlatShade)
    bool flat_colors = false;
    // glLogicOp on the 8 bit unorm colour buffers, abi::PipeLogicOp, a table on kLogicOpUnit
    bool logicop = false;
    uint8_t logicop_func = 3;
    // back faces read the back colours (kPipeRsTwoSide)
    bool two_side = false;
    // antialiased round points: alpha times the coverage from the point coordinate (kPipeRsPointSmooth)
    bool point_smooth = false;
    // smooth lines drawn as quads: alpha times the coverage from generic varying aaline, -1 without (nir_lower_aaline_fs)
    int16_t aaline = -1;
    // enabled clip distances: the program discards on the interpolated kClipDist inputs
    uint8_t ucp_enables = 0;
    // s and t wrap done in the program, the sampler clamps
    uint8_t tex_wrap[kNumSamplers][2] = {};
    float tex_lod_bias[kNumSamplers] = {}; // added in the TEX
    uint8_t tex_compare[kNumSamplers] = {}; // abi::PipeCompare of shadow lookups
    uint16_t tex_depth = 0;                 // Z16 views read as LA88 bytes
    float tex_border[kNumSamplers][4] = {};
    uint16_t tex_border_linear = 0;         // linear filtering blends the border in
    bool operator==(const Key&) const = default;
};

struct Program {
    uint32_t num_exec = 0, num_mfu = 0, num_alu = 0;
    uint32_t alu_buffer_size = 0;    // rows: TGR3D_ALU_BUFFER_SIZE
    uint32_t pseq_to_dw_exec_nb = 0; // EXEC of the last DW + 1: TGR3D_FP_PSEQ_DW_CFG
    bool discards = false;
    bool zfetch = false;     // the linker routes position z through TRAM row 0 w
    bool late_depth = false; // the program stores depth, no early depth write
    uint16_t samplers_used = 0;
    // per EXEC: TGR3D_FP_PSEQ_UPLOAD_INST, FP_UPLOAD_MFU_SCHED, TEX_INST, ALU_SCHED, ALU_INST_COMPLEMENT, DW_INST
    gpu::Vec<uint32_t> pseq, mfu_sched, tex, alu_sched, alu_complement, dw;
    gpu::Vec<uint32_t> mfu; // FP_UPLOAD_MFU_INST: two words per instruction
    gpu::Vec<uint32_t> alu; // FP_UPLOAD_ALU_INST: eight words per packet
    // per chunk [reg][0] fp20 or fx10 low half, [reg][1] fx10 high half: (chunk * kNumConsts + reg) * 2 + half
    gpu::Vec<Const> consts;
    gpu::Vec<Varying> varyings;
    uint32_t num_tram_rows = 0;
    uint32_t spill_rows = 0;  // rows of the register spill buffer (render target 4)
    uint32_t num_chunks = 0;  // > 1: program sequencer DMA, chunk c from EXEC chunk_start[c]
    uint32_t chunk_start[kMaxChunks] = {};

    const Const& constant(uint32_t chunk, uint32_t reg, uint32_t half) const { return consts[(chunk * kNumConsts + reg) * 2 + half]; }
};

// Search limits; the defaults are those of the driver, the others for tests
struct Search {
    bool full = false;          // every configuration for the shortest program (GRATE_FP_SEARCH)
    uint32_t max_chunks = kMaxChunks;
    uint32_t attempts = 192;    // compile attempts per stage
    bool force_spill = false;   // spill a register in every batch it can
};

// Fails with a reason in *why for IR the hardware cannot run; fs must have passed gpu::shader::validate()
bool compile(const gpu::shader::Module& fs, const Key& key, Program& out, const char** why, const Search& search = {});

// Disassembly in grate assembler syntax (grate docs/assembler-syntax.md)
void disassemble(const Program& p, gpu::Vec<char>& out);

// fp20: 1 sign, 6 exponent (bias 31), 13 mantissa bits
uint32_t fp20_from_float(float f);
float fp20_to_float(uint32_t v);
// fx10: 10 bit two's complement, scale 1/256
uint32_t fx10_from_float(float f);
float fx10_to_float(uint32_t v);

} // namespace fb::tegra::fp
