// Broadcom V3D 4.2 / 7.1 shader compiler: krnl shader IR to QPU programs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

#include "core/shader/ir.h"
#include "core/vec.h"

// The ABI follows what Mesa's broadcom compiler and gallium driver program (nir_to_vir.c,
// v3d_nir_lower_io.c, v3d_tex.c, v3d_uniforms.c, v3dx_draw.c); Broadcom published no manual.
namespace fb::v3d {

inline constexpr uint32_t kMaxRenderTargets42 = 4, kMaxRenderTargets71 = 8; // V3D_MAX_RENDER_TARGETS
inline constexpr uint32_t kMaxFsInputs = 64;                               // V3D_MAX_FS_INPUTS
inline constexpr uint32_t kMaxVsAttribs = 16;                              // V3D_MAX_VS_INPUTS / 4

// One 32-bit word of the uniform stream, in consumption order. The driver writes `value` for kConstant
// and otherwise what the kind names, from a (and b).
enum class UniformKind : uint8_t {
    kConstant,        // value
    kCbufWord,        // word of constant buffer binding a at byte offset b
    kCbufAddr,        // GPU address of constant buffer binding a (dynamically indexed reads go through the TMU)
    kTexConfigP0,     // texture shader state record address of unit a | value (bits 3:0 return word mask)
    kTexConfigP1,     // sampler state record address of unit a | value (bits 2:0: per-pixel mask, unnormalized, 32-bit)
    kTexWidth,        // unit a: width of the view's base level
    kTexHeight,       // unit a: height of the view's base level
    kTexDepth,        // unit a: depth of the view's base level (3D)
    kTexLayers,       // unit a: array layers (cube arrays: layers / 6)
    kTexLevels,       // unit a: levels of the view
    kViewportXScale,  // f32: viewport x scale * 256 (4.2) or * 64 (7.1), clipper_xy_granularity
    kViewportYScale,  // f32: viewport y scale * 256 (4.2) or * 64 (7.1)
    kViewportZScale,  // f32
    kViewportZOffset, // f32
    kFragCoordYScale,  // f32: FragCoord.y = hardware y * scale + offset (gpu::pipe::coord_rows())
    kFragCoordYOffset, // f32
};

struct Uniform {
    UniformKind kind = UniformKind::kConstant;
    uint32_t a = 0, b = 0;
    uint32_t value = 0;
};

// A scalar varying: component comp of the output / input (sem, index); the order of a fragment shader's
// list is its ldvary order, which the vertex shader writes after its fixed function header.
struct VaryingSlot {
    gpu::shader::Sem sem = gpu::shader::Sem::kGeneric;
    uint8_t index = 0, comp = 0;
    gpu::shader::Interp interp = gpu::shader::Interp::kSmooth; // FS: flat / noperspective shade flags
    bool centroid = false;                                     // FS: centroid flag
};

// Render target write format: f16 packs two components per TLB write, f32 writes 32 bits per component
// (also for the integer formats, as Mesa does)
enum class RtWrite : uint8_t { kNone, kF16, kF32 };

struct FsKey {
    RtWrite rt[kMaxRenderTargets71] = {};
    uint8_t swap_rb = 0;              // render targets written as BGRA
    uint8_t tex16 = 0;                // float sampler units whose format returns 16-bit data
    bool msaa = false;                // multisampled framebuffer
    bool is_points = false, is_lines = false;
    bool point_coord_upper_left = false;
    bool earlyz_with_discard = false; // depth state allows early Z although the shader discards
    bool sample_alpha_to_one = false;
    bool has_gs = false;              // gl_PrimitiveID comes from a geometry shader varying
    bool two_side = false;            // kColor inputs select the kBackColor varyings on back faces
    bool clamp_color = false;         // colour outputs clamped to [0, 1]
    bool sample_alpha_to_coverage = false; // sample mask from colour 0 alpha in the shader (ftoc)
};

struct VsKey {
    const VaryingSlot* varyings = nullptr; // render shader: Program::fs_inputs of the fragment shader
    uint32_t num_varyings = 0;
    uint32_t swap_rb = 0;                  // attribute locations read as BGRA
    uint8_t tex16 = 0;                     // as FsKey::tex16
    bool point_size = false;               // points: the shader's point size goes to the VPM
    uint8_t attr_size[kMaxVsAttribs] = {}; // components the vertex format supplies, 0 = all 4
    uint16_t attr_int = 0;                 // integer attributes: a missing w reads integer 1, else 1.0
};

struct Program {
    gpu::Vec<uint64_t> code;      // QPU words in CPU order; qpu::store() for GPU memory
    gpu::Vec<Uniform> uniforms;   // uniform stream in consumption order
    uint32_t threads = 4;         // 4: "4-way threadable"; 2 otherwise
    bool single_seg = false;      // "start in final thread section"
    uint32_t spills = 0;

    // Vertex and coordinate shaders
    uint8_t vattr_sizes[kMaxVsAttribs] = {}; // components read of each attribute location
    uint32_t vpm_input_size = 0;             // sectors; 0 with shared input and output segments
    uint32_t vpm_output_size = 0;            // sectors (8 rows of 16 lanes)
    bool separate_segments = false;
    bool uses_vid = false, uses_iid = false, uses_biid = false;
    bool point_size_in_vpm = false;          // "point size in shaded vertex data"

    // Fragment shaders
    gpu::Vec<VaryingSlot> fs_inputs;     // ldvary order: "number of varyings in fragment shader" and shade flags
    uint8_t rt_written = 0;              // render targets the shader writes
    bool writes_z = false;               // "fragment shader does Z writes"
    bool disable_ez = false;             // "turn off early-z test"
    bool uses_center_w = false;          // "uses real pixel centre W in addition to centroid W2"
    bool uses_pid = false;               // reads the hardware primitive id
    bool uses_implicit_point_line_varyings = false;
    bool lock_scoreboard_on_first_thrsw = false;
    bool discards = false;
};

// Fail with a reason in *why for IR the hardware path does not cover; out is then undefined.
bool compile_fs(uint32_t ver, const gpu::shader::Module& ir, const FsKey& key, Program& out, const char** why);
// coord: the coordinate (binning) shader instead of the render vertex shader of the same module
bool compile_vs(uint32_t ver, const gpu::shader::Module& ir, const VsKey& key, bool coord, Program& out,
                const char** why);

} // namespace fb::v3d
