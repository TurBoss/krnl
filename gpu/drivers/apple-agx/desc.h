// Apple AGX (G13) descriptors and command words: textures, samplers, render targets, PPP, VDM and USC
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "core/vec.h"

// Field positions are Mesa's reverse-engineered layouts in src/asahi/genxml/cmdbuf.xml (Mesa 26.2.7), used as
// documentation and cited as "cmdbuf.xml:<line>". Fields named "unknown" there stay zero unless noted; all of them
// are UNVERIFIED on hardware by this driver.
namespace fb::apple_agx::desc {

// Little-endian bit packer over a byte buffer (independent of host byte order). Values that do not fit their
// field clear ok, as Mesa's agx_genxml_validate_bounds asserts.
struct Pack {
    uint8_t* p;
    size_t bytes;
    bool ok = true;
    Pack(uint8_t* out, size_t n);
    void f(uint32_t start, uint32_t size, uint64_t v);
    void b(uint32_t bit, bool v) { f(bit, 1, v ? 1u : 0u); }
    void minus1(uint32_t start, uint32_t size, uint32_t v); // modifier minus(1); v 0 is invalid
    void shr(uint32_t start, uint32_t size, uint64_t v, uint32_t shift); // modifier shr(n): low bits must be 0
    void groups(uint32_t start, uint32_t size, uint32_t v, uint32_t group); // modifier groups(n): 0 encodes "all"
    void log2(uint32_t start, uint32_t size, uint32_t v);
    void lod(uint32_t start, uint32_t size, float v); // 4:6 fixed point, clamped to [0, 14]
    void f32(uint32_t start, float v);
};

// cmdbuf.xml:9-157
enum class Channel : uint8_t { kR = 0, kG = 1, kB = 2, kA = 3, k1 = 4, k0 = 5 };
enum class ZsFunc : uint8_t { kNever, kLess, kEqual, kLequal, kGreater, kNotEqual, kGequal, kAlways };
enum class CompareFunc : uint8_t { kLequal, kGequal, kLess, kGreater, kEqual, kNotEqual, kAlways, kNever };
enum class StencilOp : uint8_t { kKeep, kZero, kReplace, kIncrSat, kDecrSat, kInvert, kIncrWrap, kDecrWrap };
enum class VisibilityMode : uint8_t { kNone = 0, kCounting = 2, kBoolean = 3 };
enum class PolygonMode : uint8_t { kFill = 0, kLine = 1, kPoint = 2 };
enum class Primitive : uint8_t {
    kPoints = 0, kLines = 1, kLineStrip = 3, kLineLoop = 5, kTriangles = 6, kTriangleStrip = 9, kTriangleFan = 11,
    kQuads = 14, kQuadStrip = 15,
};
enum class ObjectType : uint8_t { kTriangle = 0, kLine = 1, kPointSpriteUv10 = 2, kPointSpriteUv01 = 4 };
enum class Layout : uint8_t { kLinear = 0, kTwiddled = 1, kGpu = 2 };
enum class TexType : uint8_t { kUnorm = 0, kSnorm = 1, kUint = 2, kSint = 3, kFloat = 4 };
enum class TexDim : uint8_t {
    k1D = 0, k1DArray = 1, k2D = 2, k2DArray = 3, k2DMs = 4, k3D = 5, kCube = 6, kCubeArray = 7, k2DArrayMs = 8,
};
enum class ShadeModel : uint8_t { kFlat0 = 0, kFlat2 = 2, kLinear = 3, kFlat1 = 6, kPerspective = 7 };
enum class CfSource : uint8_t { kVarying = 0, kFragCoordZ = 1, kPointCoord = 2, kPrimitiveId = 3, kBarycentric = 5 };
enum class Wrap : uint8_t { kClampToEdge, kRepeat, kMirroredRepeat, kClampToBorder, kClampGl, kMirroredClampToEdge };
enum class MipFilter : uint8_t { kNone = 0, kNearest = 1, kLinear = 2 };
enum class Filter : uint8_t { kNearest = 0, kLinear = 1 };
enum class BorderColour : uint8_t { kTransparentBlack, kOpaqueBlack, kOpaqueWhite, kCustom };
enum class SamplerStates : uint8_t {
    kNone = 0, k4Compact = 1, k8Compact = 2, k12Compact = 3, k16Compact = 4, k8Extended = 6, k16Extended = 7,
};
enum class PassType : uint8_t { kOpaque = 0, kTranslucent = 1, kPunchThrough = 2, kTranslucentPunchThrough = 3 };
enum class ConservativeDepth : uint8_t { kAny = 0, kGreater = 1, kLess = 2, kUnchanged = 3 };
enum class IndexSize : uint8_t { kU8 = 0, kU16 = 1, kU32 = 2 };
enum class SharedLayout : uint8_t { kVertexCompute = 0x24, k32x32 = 0x2f, k32x16 = 0x3f, k16x16 = 0x36 };

// Channels field values of textures and render targets (cmdbuf.xml:90-154)
namespace channels {
inline constexpr uint8_t kR8 = 0x00, kR16 = 0x09, kR8G8 = 0x0a, kR5G6B5 = 0x0b, kR4G4B4A4 = 0x0c, kR5G5B5A1 = 0x0e,
                         kR32 = 0x21, kR16G16 = 0x23, kR11G11B10 = 0x25, kR10G10B10A2 = 0x26, kR9G9B9E5 = 0x27,
                         kR8G8B8A8 = 0x28, kR32G32 = 0x31, kR16G16B16A16 = 0x32, kR32G32B32A32 = 0x38,
                         kEtc2Rgb8 = 0x58, kEtc2Rgba8 = 0x59, kEtc2Rgb8A1 = 0x5a, kEacR11 = 0x5b, kEacRg11 = 0x5c,
                         kBc1 = 0x74, kBc2 = 0x75, kBc3 = 0x76, kBc4 = 0x77, kBc5 = 0x78, kBc6h = 0x79,
                         kBc6hUfloat = 0x7a, kBc7 = 0x7b;
}

inline constexpr size_t kTextureBytes = 24, kPbeBytes = 24, kSamplerBytes = 8, kBorderBytes = 16;

// Texture descriptor (cmdbuf.xml:283). Linear layouts take stride, others depth (layers, or 3D depth).
struct Texture {
    TexDim dim = TexDim::k2D;
    Layout layout = Layout::kGpu;
    uint8_t channels = channels::kR8G8B8A8;
    TexType type = TexType::kUnorm;
    Channel swz[4] = {Channel::kR, Channel::kG, Channel::kB, Channel::kA};
    uint32_t width = 1, height = 1, depth = 1;
    uint32_t first_level = 0, last_level = 0;
    uint32_t samples = 1; // 1, 2 or 4
    uint64_t address = 0; // 16-byte aligned
    bool mipmapped = false, srgb = false, srgb_2ch = false, page_aligned_layers = false;
    uint32_t linear_stride = 0; // bytes, multiple of 16
    // Extended word: lossless compression metadata, or a linear 2D array
    uint64_t accel_buffer = 0;
    uint32_t linear_layers = 0, linear_layer_stride = 0; // layer stride in bytes, multiple of 128
};
bool pack_texture(const Texture& t, uint8_t out[kTextureBytes]);

// Render target write descriptor of the end of tile program and image stores (cmdbuf.xml:224); swz names the
// shader component stored in each memory channel
struct Pbe {
    TexDim dim = TexDim::k2D;
    Layout layout = Layout::kGpu;
    uint8_t channels = channels::kR8G8B8A8;
    TexType type = TexType::kUnorm;
    Channel swz[4] = {Channel::kR, Channel::kG, Channel::kB, Channel::kA};
    uint32_t width = 1, height = 1;
    uint32_t samples = 1;
    bool mipmapped = false, srgb = false, page_aligned_layers = false, rotate90 = false, flip_vertical = false;
    uint64_t buffer = 0;
    uint32_t level = 0, levels = 1, layers = 1;
    uint32_t linear_stride = 0; // bytes
    uint64_t accel_buffer = 0;
    uint32_t linear_layers = 0, linear_layer_stride = 0;
};
bool pack_pbe(const Pbe& p, uint8_t out[kPbeBytes]);

// Sampler (cmdbuf.xml:355); the LOD bias is applied by the shader
struct Sampler {
    float min_lod = 0.0f, max_lod = 14.0f;
    uint32_t max_aniso = 1; // power of two up to 16
    Filter mag = Filter::kNearest, min = Filter::kNearest;
    MipFilter mip = MipFilter::kNone;
    Wrap wrap[3] = {Wrap::kRepeat, Wrap::kRepeat, Wrap::kRepeat};
    bool pixel_coords = false, compare = false, seamful_cube = false;
    CompareFunc compare_func = CompareFunc::kLequal;
    BorderColour border = BorderColour::kTransparentBlack;
};
bool pack_sampler(const Sampler& s, uint8_t out[kSamplerBytes]);
void pack_border(const uint32_t rgba[4], uint8_t out[kBorderBytes]); // cmdbuf.xml:372

// Arrays pointed to by the command stream (cmdbuf.xml:380, 390)
inline constexpr size_t kScissorBytes = 16, kDepthBiasBytes = 12;
struct Scissor {
    uint32_t min_x = 0, max_x = 0, min_y = 0, max_y = 0; // max exclusive
    float min_z = 0.0f, max_z = 1.0f;
};
bool pack_scissor(const Scissor& s, uint8_t out[kScissorBytes]);
void pack_depth_bias(float bias, float slope, float clamp, uint8_t out[kDepthBiasBytes]);

// Varying linkage of a fragment shader (cmdbuf.xml:162-189): header, then one binding per coefficient range
struct CfBinding {
    uint32_t comps = 4; // 1..4
    ShadeModel shade = ShadeModel::kPerspective;
    CfSource source = CfSource::kVarying;
    uint32_t base_slot = 0, base_cf = 0;
};
bool pack_cf_bindings(uint32_t slots, uint32_t cf_regs, const gpu::Vec<CfBinding>& b, gpu::Vec<uint8_t>& out);

// Register counts of a shader stage: VDM vertex shader word 0 and PPP fragment shader word 0 (cmdbuf.xml:406)
struct Counts {
    uint32_t uniforms = 0;  // 16-bit halves, groups of 64
    uint32_t textures = 0;  // groups of 8
    SamplerStates samplers = SamplerStates::kNone;
    uint32_t preshader = 0; // groups of 16
    uint32_t cf_bindings = 0; // fragment shaders
    bool background = false;  // "Unknown" bits 16-31 all set, as Mesa sets them for background programs (agx_state.c:3245)
};
uint32_t counts_word(const Counts& c, Pack* err);

// Depth and stencil load/store of the render command (cmdbuf.xml:1100-1132)
enum class ZlsFormat : uint8_t { k32F = 0, k16 = 2 };
enum class ZlsTiling : uint8_t { kGpu = 0, kTwiddled = 1 };
struct ZlsControl {
    bool z_load = false, z_store = false, s_load = false, s_store = false;
    bool z_compress = false, s_compress = false; // load and store alike (agx_helpers.h:123, 137)
    ZlsTiling z_tiling = ZlsTiling::kGpu, s_tiling = ZlsTiling::kGpu;
    ZlsFormat z_format = ZlsFormat::k32F;
};
uint64_t zls_control(const ZlsControl& z);
uint32_t zls_pixels(uint32_t width, uint32_t height, Pack* err); // CR ISP ZLS Pixels

// PPP state (cmdbuf.xml:419-641): blocks follow the header in the order of its bits
struct FragmentFace {
    uint32_t stencil_ref = 0;
    uint32_t line_width = 0x0f; // 4:4 fixed point minus 1/16 (0x0f: 1.0)
    PolygonMode polygon = PolygonMode::kFill;
    bool disable_depth_write = false;
    ZsFunc depth_func = ZsFunc::kAlways;
};
struct FragmentFace2 {
    bool disable_depth_write = false;
    ConservativeDepth conservative = ConservativeDepth::kAny;
    ZsFunc depth_func = ZsFunc::kAlways;
    ObjectType object = ObjectType::kTriangle;
};
struct FragmentStencil {
    uint32_t write_mask = 0xff, read_mask = 0xff;
    StencilOp pass = StencilOp::kKeep, depth_fail = StencilOp::kKeep, fail = StencilOp::kKeep;
    ZsFunc compare = ZsFunc::kAlways;
};
struct FragmentControl {
    VisibilityMode visibility = VisibilityMode::kNone;
    bool scissor = false, depth_bias = false, stencil = false, two_sided_stencil = false, tag_write_disable = false;
    bool sample_mask_after_zs = false, disable_tri_merging = false;
    PassType pass = PassType::kOpaque;
};
struct Cull {
    bool front = false, back = false, depth_clip = true, depth_clamp = false, msaa = false, ccw = false;
    bool rast_discard = false;
    uint32_t flat_vertex = 0; // provoking vertex 0..2
};
struct Cull2 {
    bool clamp_w = false, draw_clipped_edges = false, needs_prim_id = false, rast_discard = false;
};
struct OutputSelect {
    uint32_t clip_planes = 0; // mask of 16
    bool varyings = true, point_size = false, viewport_target = false, render_target = false, frag_coord_z = false;
    bool barycentrics = false;
};
struct Viewport {
    float tx = 0.0f, sx = 1.0f, ty = 0.0f, sy = 1.0f, tz = 0.0f, sz = 1.0f;
};
struct RegionClip {
    bool enable = false;
    uint32_t min_x = 0, max_x = 1, min_y = 0, max_y = 1; // 32-pixel tiles, max exclusive
};
struct FragmentShader {
    Counts counts;
    uint64_t pipeline = 0; // USC words, 64-byte aligned
    uint64_t cf_bindings = 0; // 4-byte aligned
    uint32_t unknown3 = 0; // cmdbuf.xml:613, small values the blob derives from textures (UNVERIFIED)
};

// Each member is emitted when its flag is set; front stencil/face also count for the back when two_sided is not set
struct Ppp {
    bool has_fragment_control = false, has_front_face = false, has_front_face2 = false, has_front_stencil = false;
    bool has_back_face = false, has_back_face2 = false, has_back_stencil = false, has_depth_bias_scissor = false;
    bool has_region_clip = false, has_viewport = false, has_w_clamp = false, has_output_select = false;
    bool has_varying_counts32 = false, has_varying_counts16 = false, has_cull = false, has_cull2 = false;
    bool has_fragment_shader = false, has_occlusion_query = false, has_output_size = false;
    FragmentControl fragment_control;
    FragmentFace front_face, back_face;
    FragmentFace2 front_face2, back_face2;
    FragmentStencil front_stencil, back_stencil;
    uint32_t scissor_index = 0, depth_bias_index = 0;
    gpu::Vec<RegionClip> region_clips; // one per viewport
    gpu::Vec<Viewport> viewports;      // 1..16
    float w_clamp = 0.0f;
    OutputSelect output_select;
    uint32_t vary32[3] = {}, vary16[3] = {}; // smooth, flat, linear
    Cull cull;
    Cull2 cull2;
    FragmentShader fs;
    uint32_t occlusion_index = 0;
    uint32_t output_size = 0;
};
bool pack_ppp(const Ppp& s, gpu::Vec<uint8_t>& out);

// VDM control stream (cmdbuf.xml:723-1009), 8-byte aligned blocks appended to out
struct VdmState {
    bool has_restart = false, has_vs = false, has_outputs = false, has_vertex_unknown = false;
    uint32_t restart_index = 0;
    Counts vs_counts;
    uint64_t vs_pipeline = 0; // USC words, 64-byte aligned
    uint32_t outputs1 = 0, outputs2 = 0; // vertex output slot counts
    uint32_t flat_vertex = 0; // provoking vertex 0..2
    bool gen_prim_id = false;
};
struct Draw {
    Primitive prim = Primitive::kTriangles;
    bool indexed = false, restart = false;
    IndexSize index_size = IndexSize::kU16;
    uint64_t index_buffer = 0;
    uint32_t index_buffer_bytes = 0; // multiple of 4
    uint32_t count = 0, instances = 1;
    uint32_t start = 0; // base vertex of indexed draws, first vertex otherwise
    uint64_t indirect = 0; // indirect draw arguments, replaces count/instances/start
};
bool vdm_ppp_update(uint64_t va, uint32_t bytes, gpu::Vec<uint8_t>& out);
bool vdm_state(const VdmState& s, gpu::Vec<uint8_t>& out);
bool vdm_draw(const Draw& d, gpu::Vec<uint8_t>& out);
bool vdm_barrier(bool usc_cache_inval, gpu::Vec<uint8_t>& out); // UNVERIFIED which unknown bits the blob sets
bool vdm_stream_link(uint64_t target, bool with_return, gpu::Vec<uint8_t>& out);
bool vdm_terminate(gpu::Vec<uint8_t>& out);

// USC words: the state a shader binds (cmdbuf.xml:643-718)
struct Shared {
    bool used = false;
    SharedLayout layout = SharedLayout::kVertexCompute;
    uint32_t samples = 1;
    uint32_t sample_stride8 = 0; // bytes of a sample's tile buffer data / 8
    uint32_t bytes_per_group = 65536;
};
struct FragmentProps {
    bool early_z = false, discard1 = false, discard2 = false;
};
// USC Shader "Unk 2" (agx_linker.c:186, agx_state.c:3218)
enum class UscStage : uint8_t { kBackgroundEot = 0, kFragment = 2, kVertex = 3, kCompute = 3 };
class Usc {
public:
    explicit Usc(gpu::Vec<uint8_t>& out) : o(out) {}
    void uniform(uint32_t start_half, uint32_t halves, uint64_t buffer); // halves 1..64, buffer 4-byte aligned
    void texture(uint32_t start, uint32_t count, uint64_t buffer);       // count 1..127 descriptors, 8-byte aligned
    void sampler(uint32_t start, uint32_t count, uint64_t buffer);
    void shared(const Shared& s);
    void shader(uint64_t code, bool loads_varyings, UscStage stage); // code: 32-bit offset from the USC code base
    // gprs: 16-bit registers; spill_dwords: Program::scratch_dwords
    void registers(uint32_t gprs, bool fragment, bool linked = true, uint32_t spill_dwords = 0);
    void no_preshader();
    void fragment_props(const FragmentProps& p);
    bool ok() const { return good && !o.failed(); }

private:
    gpu::Vec<uint8_t>& o;
    bool good = true;
    Pack put(size_t n);
};

// CDM control stream blocks (cmdbuf.xml:999-1098, libagx_dgc.h:223-267, 369-412): a launch is word 0 (the counts
// word without CF bindings, mode at 27-28), the USC words offset >> 6, then the global size in threads or the indirect
// address of three u32 workgroup counts, then the workgroup size
struct CdmLaunch {
    Counts counts;
    uint64_t pipeline = 0;   // USC words, 64-byte aligned offset from the USC base
    uint64_t indirect = 0;   // 0: direct
    uint32_t global[3] = {}; // direct: threads
    uint32_t local[3] = {1, 1, 1};
};
constexpr uint32_t kCdmLaunchBytes = 32, kCdmBarrierBytes = 4, kCdmEndBytes = 8;
constexpr uint32_t kCdmBarrierStart = 0x168;  // bits 3, 5, 6, 8 at the start of a stream (agx_state.c:3286-3300)
constexpr uint32_t kCdmBarrierAll = 0xfffff;  // after every launch, bit 3 invalidates the USC cache
// Bytes of the launch (32 direct, 28 indirect), 0 when a field does not fit
uint32_t pack_cdm_launch(const CdmLaunch& l, uint8_t out[kCdmLaunchBytes]);
void pack_cdm_barrier(uint32_t bits, uint8_t out[kCdmBarrierBytes]);
void pack_cdm_terminate(uint8_t out[kCdmEndBytes]);
bool pack_cdm_link(uint64_t target, uint8_t out[kCdmEndBytes]);

} // namespace fb::apple_agx::desc
