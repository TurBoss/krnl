// Apple AGX shader compiler: krnl shader IR to G13 programs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stdint.h>

#include "core/pipe.h"
#include "core/shader/ir.h"
#include "core/vec.h"
#include "drivers/apple-agx/isa.h"

// The shader ABI is the driver's own, built on what applegpu documents and what Mesa's early asahi compiler
// relies on (agx_compile.c): r0l is the execution mask stack, vertex shaders find the vertex and instance index in
// r5 and r6 (agx_compile.c:155), outputs go to varying slots with st_var, position first. Fragment shaders read
// coefficient register 0 as 1/w and 1 as z (agx_compile.c:378, agx_remap_varyings_fs), their inputs from slot 2 on.
// Vertex attributes are loaded by the shader (agx_compile.c:150 "AGX appears to lack support for vertex attributes").
namespace fb::apple_agx {

inline constexpr uint32_t kMaxAttribs = 16, kMaxRenderTargets = 8, kMaxTexUnits = 16;
inline constexpr uint32_t kVsVertexIdReg = 5, kVsInstanceIdReg = 6; // UNVERIFIED beyond Mesa's use
inline constexpr uint32_t kFsCfW = 0, kFsCfZ = 1, kFsCfFirst = 2;
// Buffer textures are linear 2D textures of this width and up to as many rows (agx_nir_texture.h:15-18)
inline constexpr uint32_t kTexBufWidth = 16384, kTexBufMax = kTexBufWidth * 16384;

// One 32-bit uniform register: the driver writes `value` for kConstant and otherwise what the kind names, from a, b.
// Addresses take two consecutive words, the low one first.
enum class UniformKind : uint8_t {
    kConstant,
    kCbufWord,   // word of constant buffer binding a at byte offset b
    kCbufAddrLo, // GPU address of constant buffer binding a (dynamically indexed reads)
    kCbufAddrHi,
    kAttribAddrLo, // GPU address of the first element of vertex attribute a (buffer start + attribute offset)
    kAttribAddrHi,
    kTexSize,      // unit a: b = 0 width, 1 height, 2 depth or layers (cube arrays: layers / 6), 3 levels
    // Buffer texture unit a: b = 0 elements between the 16-byte aligned descriptor address and the first one,
    // 1-4 component b - 1 of a fetch outside: 0, or 1 (1.0 for formats other than integer ones) where the view
    // swizzle selects one
    kTexBuf,
    kBaseInstance, // first instance of the draw
    kBlendColor,   // component a of the blend constant, clamped as RtKind b
    kLodBias,      // unit a: the sampler's LOD bias as f32
    kPointSize,    // fixed point size: b 1 always, b 0 only without the per-vertex point size (else 0)
    kSbufAddrLo,   // GPU address of storage buffer binding a, kNullAddr when unbound
    kSbufAddrHi,
    kSbufLimit,    // storage buffer binding a: bytes - 3, 0 below 4 bytes (dword at byte a in range: a < limit)
    kNullAddrLo,   // 16 scratch bytes that accesses out of range go to; loads from them are discarded
    kNullAddrHi,
    // Image unit a: b = 0 width, 1 height, 2 layers or depth (0 unbound: everything outside), 3 the z of a 3D
    // slice image, 4 the w a load outside returns (0, 1 or 1.0 for formats without alpha, sw_compute.cc)
    kImgSize,
    kImgAddrLo, // GPU address of image unit a's level (its first layer); atomics
    kImgAddrHi,
    // Atomics of image unit a, in 4-byte elements: b = 0 layer stride, 1 log2 tile width, 2 log2 tile height, 3 a row
    // of tiles, 4 a tile; 5 the formats atomics take (1 R32 integer, 2 R32 float with exchange) (layout.cc offset())
    kImgAtom,
    kGridAddrLo, // CS: GPU address of the three u32 workgroup counts of the dispatch (kNumGroups)
    kGridAddrHi,
    // FS: GPU address of the 32 polygon stipple rows of the draw; pixel (x, y) of the target reads bit 31 - (x & 31)
    // of word y & 31 (rows already counted from the bottom for kPipeRsFragCoordLowerLeft)
    kStippleAddrLo,
    kStippleAddrHi,
    // Stream output variants (Key::so): buffer a's start address and stride, the primitives per instance and those
    // written, vertices of the draw, its first vertex or index, base vertex, index buffer address
    kSoAddrLo,
    kSoAddrHi,
    kSoStride,
    kSoPrims,
    kSoWritten,
    kSoCount,
    kSoFirst,
    kSoBaseVertex,
    kIndexAddrLo,
    kIndexAddrHi,
    // Primitive restart: the run table of the draw (enc::SoRun, 16 bytes each) and its runs
    kSoRunsAddrLo,
    kSoRunsAddrHi,
    kSoRuns,
};

struct Uniform {
    UniformKind kind = UniformKind::kConstant;
    uint32_t a = 0, b = 0, value = 0;
};

// Vertex attribute fetch: elements of fmt (device_load memory format) of comps components at element
// index * stride bytes from the attribute's address; 8 and 16-bit integer formats are zero-extended unless kSext
enum class AttribConv : uint8_t { kNone, kSext, kU2F, kI2F }; // kI2F sign-extends 8 and 16-bit formats first
struct VertexAttrib {
    bool used = false;
    isa::MemFmt fmt = isa::MemFmt::kI32;
    uint8_t comps = 4;
    AttribConv conv = AttribConv::kNone;
    bool alpha_int = false; // missing w is 1 (integer) rather than 1.0
    uint32_t stride = 0, divisor = 0; // divisor 0: per vertex
};

// Colour targets are blended in the fragment shader through ld_tile / st_tile: the hardware has no blender
enum class RtKind : uint8_t { kFloat, kUnorm, kSnorm, kInt };
struct RenderTarget {
    bool used = false;
    isa::MemFmt fmt = isa::MemFmt::kI32;
    uint32_t offset = 0; // byte offset of the target in the tile buffer of a pixel (UNVERIFIED layout)
    uint8_t comps = 4;   // components of the format
    RtKind kind = RtKind::kFloat;
    uint8_t bits[4] = {}; // unorm channel bits, for logic ops
    gpu::pipe::Blend blend;
};

// Stream output variant of a vertex shader (SoKey::vpp != 0): a compute program over (primitives x vpp, instances, 1)
// threads, kSoGroup per workgroup. Thread (t, i) shades vertex j = t % vpp of primitive p = t / vpp of instance i, the
// vertices of the draw decomposed as sw_pipe_geom.cc put() does, and stores the declared outputs at vertex
// (i P + p) vpp + j after each buffer's start while i P + p is below the primitives written
inline constexpr uint32_t kSoGroup = 64;
struct SoDecl {
    gpu::shader::Sem sem = gpu::shader::Sem::kGeneric;
    uint8_t index = 0, first = 0, count = 0, buffer = 0;
    uint16_t offset = 0; // bytes in the buffer's vertex
};
struct SoKey {
    uint8_t vpp = 0; // vertices per primitive, 0: no stream output variant; above so_vpp(prim): adjacency included
    abi::PipePrim prim = abi::PipePrim::kPoints;
    bool flat_first = false; // provoking vertex first: the strip and fan orders of put()
    uint8_t index_bytes = 0; // indexed draws: 1, 2 or 4
    // Primitive restart: 1 + the binary search steps over the run table (kSoRunsAddr, kSoRuns), 0 without restart
    uint8_t run_steps = 0;
    uint8_t nbuf = 0;
    gpu::Vec<SoDecl> decls;
};
// Vertices per primitive of a topology when stream output captures it, with adj every vertex of an adjacency
// primitive (geometry shader input); 0 for those it cannot
uint32_t so_vpp(abi::PipePrim p, bool adj = false);
bool is_adj(abi::PipePrim p);
// Primitives a draw of n vertices assembles (sw_pipe_geom.cc put())
uint32_t so_prims(abi::PipePrim p, uint32_t n);
// Vertex of the draw (0 .. n - 1) at vertex j of primitive p, as the stream output variant computes it
uint32_t so_vertex(abi::PipePrim prim, bool flat_first, uint32_t n, uint32_t p, uint32_t j, bool adj = false);

struct Key {
    VertexAttrib attribs[kMaxAttribs];
    RenderTarget rts[kMaxRenderTargets];
    // Fragment shaders: varyings in the vertex shader's slot order (sem, index); empty: the inputs' order
    gpu::Vec<gpu::shader::Io> link;
    bool clip_z_minus_one = false; // vertex shaders: clip z in [-w, w] (GL), written as (z + w) / 2
    bool flat_colors = false;      // fragment shaders: colour inputs take the provoking vertex value (GL flat shading)
    bool points = false;           // vertex shaders of points: point size written, at least 1 or the fixed size
    bool layered = false;          // vertex shaders: layered targets, the layer output goes to its UVS slot
    uint32_t lod_bias = 0;         // texture units whose sampler adds an LOD bias (kLodBias)
    uint8_t clip_planes = 0;       // vertex shaders: enabled clip distances (Raster::clip_mask)
    // Cull distances the vertex shader writes (bit 4 index + c): it writes d >= 0 as 1.0 or 0.0 into linear varyings
    // (kCullDist, index 2 + i); the fragment shader discards where one is 0 at every vertex (all coefficients 0)
    uint8_t cull_mask = 0;
    // Fragment shaders: samples per pixel (1, 2 or 4) and the API sample mask of them (GL 4.6 14.9.3)
    uint8_t samples = 1, sample_mask = 0xff;
    uint32_t img_slice = 0; // image units bound to one slice of a 3D texture (pipe::Image::slice)
    // Samples whose coverage value (s + 0.5) / samples colour 0 alpha does not reach are killed; colour alphas 1
    bool alpha_to_coverage = false, alpha_to_one = false;
    bool depth_never = false; // fragment shaders writing memory: the depth function is NEVER (late test of NaN)
    // Fragment shaders: colour input i (bit i) takes kBackColor i on back faces (GL two-sided colour); the link
    // carries kBackColor i in the class of kColor i
    uint8_t two_side = 0;
    bool clamp_color = false;  // FS: colour outputs clamp to [0, 1] for all but integer targets (kPipeRsClampFragColor)
    uint8_t poly_stipple = 0;  // FS: faces (bit 0 front, 1 back) whose pixels the stipple (kStippleAddr) kills at 0
    bool point_smooth = false; // FS: compiled from point_aa_fs() of the module (round antialiased points)
    SoKey so;                  // VS: the stream output variant
    // Smooth and stippled lines (core/util/line_vs): a VS of line_vs() draws a list of line_vs vertices (2: the
    // rasterizer's line, 6: two triangles of the quad) per segment of key.so; line_flags kLine*, line_flat its flat
    // outputs. FS of line_fs(), line_fs bit 0 quad, bit 1 stipple
    uint8_t line_vs = 0, line_flags = 0, line_fs = 0;
    uint64_t line_flat = 0;
};
inline constexpr uint8_t kLineHalfZ = 1, kLineZClip = 2, kLineFirst = 4;

// Vertex shader output or fragment shader input: 4 coefficient slots from slot
struct Varying {
    gpu::shader::Sem sem = gpu::shader::Sem::kGeneric;
    uint8_t index = 0;
    gpu::shader::Interp interp = gpu::shader::Interp::kSmooth;
    uint32_t slot = 0, comps = 4;
};

struct Program {
    gpu::shader::Stage stage = gpu::shader::Stage::kVertex;
    gpu::Vec<uint8_t> code;
    gpu::Vec<Uniform> uniforms; // uniform register k holds uniforms[k]
    gpu::Vec<Varying> varyings; // VS: written slots; FS: read slots (from kFsCfFirst)
    uint32_t vs_slots = 0;      // VS: slots written, position in 0..3
    uint32_t gprs = 0;          // 32-bit registers used, r0 included
    uint32_t scratch_dwords = 0; // stack reserved for spilled registers (stack_adjust), 0 without
    bool kills = false, writes_depth = false, derivs = false;
    bool reads_tib = false;     // FS: reads or partially writes the tile buffer (translucent pass)
    uint32_t tex_units = 0;     // highest texture unit + 1
    bool stores = false;        // writes storage buffers or images
    // Highest image unit + 1; unit u reads through texture state tex_units + 2u, stores through the PBE at + 1
    uint32_t images = 0;
    uint32_t local_bytes = 0;   // CS: threadgroup memory, the module's shared bytes and 16 scratch bytes
    const char* error = nullptr;
};

// Compiles a validated module; false with Program::error set when the module needs what this backend lacks
bool compile(const gpu::shader::Module& m, const Key& key, Program& out);

} // namespace fb::apple_agx
