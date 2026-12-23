// Broadcom V3D 4.2 and 7.1 control list decoder, dumper and validator
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "cl_decode.h"

#include "abi/fmt.h"
#include "tiling.h"

namespace fb::v3d::cl {

namespace {

using K = Kind;

// Field layouts after the opcode byte, from the packet descriptions in Mesa's v3d_packet.xml
constexpr FieldDesc kAddrF[] = {{"addr", 0, 32, K::kAddr}};
constexpr FieldDesc kWaitTfF[] = {{"blocks", 0, 8, K::kUint}};
constexpr FieldDesc kGenericF[] = {{"start", 0, 32, K::kAddr}, {"end", 32, 32, K::kAddr}};
constexpr FieldDesc kImplicitF[] = {{"set", 0, 8, K::kUint}};
constexpr FieldDesc kExplicitF[] = {
    {"column", 0, 8, K::kUint}, {"row", 8, 8, K::kUint}, {"supertile", 16, 8, K::kUint}, {"addr", 24, 32, K::kAddr}};
constexpr FieldDesc kSupertileCoordsF[] = {{"column", 0, 8, K::kUint}, {"row", 8, 8, K::kUint}};
constexpr FieldDesc kClear42F[] = {{"rts", 0, 1, K::kBool}, {"zs", 1, 1, K::kBool}};
constexpr FieldDesc kStoreF[] = {
    {"buffer", 0, 4, K::kUint}, {"format", 4, 3, K::kUint}, {"flip_y", 7, 1, K::kBool}, {"dither", 8, 2, K::kUint},
    {"decimate", 10, 2, K::kUint}, {"image_format", 12, 6, K::kUint}, {"clear", 18, 1, K::kBool},
    {"channel_reverse", 19, 1, K::kBool}, {"rb_swap", 20, 1, K::kBool}, {"ub_or_stride", 28, 20, K::kUint},
    {"height", 48, 16, K::kUint}, {"addr", 64, 32, K::kAddr}};
constexpr FieldDesc kLoadF[] = {
    {"buffer", 0, 4, K::kUint}, {"format", 4, 3, K::kUint}, {"flip_y", 7, 1, K::kBool},
    {"decimate", 10, 2, K::kUint}, {"image_format", 12, 6, K::kUint}, {"force_alpha_1", 18, 1, K::kBool},
    {"channel_reverse", 19, 1, K::kBool}, {"rb_swap", 20, 1, K::kBool}, {"ub_or_stride", 28, 20, K::kUint},
    {"height", 48, 16, K::kUint}, {"addr", 64, 32, K::kAddr}};
constexpr FieldDesc kIndexedF[] = {
    {"mode", 0, 6, K::kUint}, {"index_type", 6, 2, K::kUint}, {"length", 8, 31, K::kUint},
    {"restart", 39, 1, K::kBool}, {"offset", 40, 32, K::kUint}};
constexpr FieldDesc kIndirectIndexedF[] = {
    {"mode", 0, 6, K::kUint}, {"index_type", 6, 2, K::kUint}, {"records", 8, 31, K::kUint},
    {"restart", 39, 1, K::kBool}, {"addr", 40, 32, K::kAddr}, {"stride", 72, 8, K::kUint}};
constexpr FieldDesc kIndexedInstF[] = {
    {"mode", 0, 6, K::kUint}, {"index_type", 6, 2, K::kUint}, {"length", 8, 31, K::kUint},
    {"restart", 39, 1, K::kBool}, {"instances", 40, 32, K::kUint}, {"offset", 72, 32, K::kUint}};
constexpr FieldDesc kArrayF[] = {{"mode", 0, 8, K::kUint}, {"length", 8, 32, K::kUint}, {"first", 40, 32, K::kUint}};
constexpr FieldDesc kIndirectArrayF[] = {
    {"mode", 0, 8, K::kUint}, {"records", 8, 32, K::kUint}, {"addr", 40, 32, K::kAddr}, {"stride", 72, 8, K::kUint}};
constexpr FieldDesc kArrayInstF[] = {
    {"mode", 0, 8, K::kUint}, {"length", 8, 32, K::kUint}, {"instances", 40, 32, K::kUint},
    {"first", 72, 32, K::kUint}};
constexpr FieldDesc kArraySingleF[] = {
    {"mode", 0, 8, K::kUint}, {"length", 8, 32, K::kUint}, {"instance_id", 40, 32, K::kUint},
    {"first", 72, 32, K::kUint}};
constexpr FieldDesc kBaseVertexF[] = {{"base_vertex", 0, 32, K::kUint}, {"base_instance", 32, 32, K::kUint}};
constexpr FieldDesc kIndexBufferF[] = {{"addr", 0, 32, K::kAddr}, {"size", 32, 32, K::kUint}};
constexpr FieldDesc kIdF[] = {{"id", 0, 32, K::kUint}};
constexpr FieldDesc kPlfF[] = {{"type", 0, 6, K::kUint}, {"strip_fan", 7, 1, K::kBool}};
constexpr FieldDesc kSerialF[] = {{"block_size", 0, 2, K::kUint}, {"addr", 6, 26, K::kAddr}};
constexpr FieldDesc kShaderF[] = {{"attrs", 0, 5, K::kUint}, {"addr", 5, 27, K::kAddr}};
constexpr FieldDesc kVcmF[] = {{"bin", 0, 4, K::kUint}, {"render", 4, 4, K::kUint}};
constexpr FieldDesc kPrimCountsF[] = {{"op", 0, 4, K::kUint}, {"rw64", 4, 1, K::kBool}, {"addr", 5, 27, K::kAddr}};
constexpr FieldDesc kTfBufferF[] = {{"number", 0, 2, K::kUint}, {"words", 2, 30, K::kUint}, {"addr", 32, 32, K::kAddr}};
constexpr FieldDesc kTfSpecsF[] = {{"specs", 0, 5, K::kUint}, {"enable", 7, 1, K::kBool}};
constexpr FieldDesc kL1F[] = {
    {"icache", 0, 4, K::kUint}, {"uniforms", 4, 4, K::kUint}, {"tmu_data", 8, 4, K::kUint},
    {"tmu_config", 12, 4, K::kUint}};
constexpr FieldDesc kL2tF[] = {{"start", 0, 32, K::kAddr}, {"end", 32, 32, K::kAddr}, {"mode", 64, 4, K::kUint}};
constexpr FieldDesc kStencilF[] = {
    {"ref", 0, 8, K::kUint}, {"test_mask", 8, 8, K::kUint}, {"func", 16, 3, K::kUint}, {"sfail", 19, 3, K::kUint},
    {"zfail", 22, 3, K::kUint}, {"pass", 25, 3, K::kUint}, {"front", 28, 1, K::kBool}, {"back", 29, 1, K::kBool},
    {"write_mask", 32, 8, K::kUint}};
constexpr FieldDesc kMask8F[] = {{"mask", 0, 8, K::kUint}};
constexpr FieldDesc kBlend42F[] = {
    {"alpha_mode", 0, 4, K::kUint}, {"alpha_src", 4, 4, K::kUint}, {"alpha_dst", 8, 4, K::kUint},
    {"color_mode", 12, 4, K::kUint}, {"color_src", 16, 4, K::kUint}, {"color_dst", 20, 4, K::kUint},
    {"rt_mask", 24, 4, K::kUint}};
constexpr FieldDesc kBlend71F[] = {
    {"alpha_mode", 0, 4, K::kUint}, {"alpha_src", 4, 4, K::kUint}, {"alpha_dst", 8, 4, K::kUint},
    {"color_mode", 12, 4, K::kUint}, {"color_src", 16, 4, K::kUint}, {"color_dst", 20, 4, K::kUint},
    {"rt_mask", 24, 8, K::kUint}};
constexpr FieldDesc kBlendColorF[] = {
    {"r", 0, 16, K::kUint}, {"g", 16, 16, K::kUint}, {"b", 32, 16, K::kUint}, {"a", 48, 16, K::kUint}};
constexpr FieldDesc kMask32F[] = {{"mask", 0, 32, K::kUint}};
constexpr FieldDesc kVaryingF[] = {
    {"offset", 0, 4, K::kUint}, {"lower", 4, 2, K::kUint}, {"higher", 6, 2, K::kUint}, {"flags", 8, 24, K::kUint}};
constexpr FieldDesc kSampleF[] = {{"mask", 0, 4, K::kUint}, {"coverage", 16, 16, K::kF187}};
constexpr FieldDesc kDepthBoundsF[] = {{"lower", 0, 32, K::kFloat}, {"upper", 32, 32, K::kFloat}};
constexpr FieldDesc kCfg42F[] = {
    {"front", 0, 1, K::kBool}, {"back", 1, 1, K::kBool}, {"clockwise", 2, 1, K::kBool},
    {"depth_offset", 3, 1, K::kBool}, {"line_raster", 4, 2, K::kUint}, {"oversample", 6, 2, K::kUint},
    {"wireframe", 11, 1, K::kBool}, {"depth_func", 12, 3, K::kUint}, {"z_updates", 15, 1, K::kBool},
    {"early_z", 16, 1, K::kBool}, {"early_z_updates", 17, 1, K::kBool}, {"stencil", 18, 1, K::kBool},
    {"blend", 19, 1, K::kBool}, {"point_fill", 20, 1, K::kBool}, {"d3d_provoking", 21, 1, K::kBool}};
constexpr FieldDesc kCfg71F[] = {
    {"front", 0, 1, K::kBool}, {"back", 1, 1, K::kBool}, {"clockwise", 2, 1, K::kBool},
    {"depth_offset", 3, 1, K::kBool}, {"line_raster", 4, 1, K::kUint}, {"depth_bounds", 5, 1, K::kBool},
    {"oversample", 6, 2, K::kUint}, {"z_clamp", 10, 1, K::kBool}, {"wireframe", 11, 1, K::kBool},
    {"depth_func", 12, 3, K::kUint}, {"z_updates", 15, 1, K::kBool}, {"stencil", 18, 1, K::kBool},
    {"blend", 19, 1, K::kBool}, {"point_fill", 20, 1, K::kBool}, {"d3d_provoking", 21, 1, K::kBool},
    {"z_clip", 22, 2, K::kUint}};
constexpr FieldDesc kPointF[] = {{"size", 0, 32, K::kFloat}};
constexpr FieldDesc kLineF[] = {{"width", 0, 32, K::kFloat}};
constexpr FieldDesc kDepthOffsetF[] = {
    {"factor", 0, 16, K::kF187}, {"units", 16, 16, K::kF187}, {"limit", 32, 32, K::kFloat}};
constexpr FieldDesc kClipWindowF[] = {
    {"left", 0, 16, K::kUint}, {"bottom", 16, 16, K::kUint}, {"width", 32, 16, K::kUint},
    {"height", 48, 16, K::kUint}};
constexpr FieldDesc kViewportF[] = {
    {"fine_x", 0, 22, K::kFix8}, {"coarse_x", 22, 10, K::kInt}, {"fine_y", 32, 22, K::kFix8},
    {"coarse_y", 54, 10, K::kInt}};
constexpr FieldDesc kZMinMaxF[] = {{"min", 0, 32, K::kFloat}, {"max", 32, 32, K::kFloat}};
constexpr FieldDesc kClipperXyF[] = {{"half_w", 0, 32, K::kFloat}, {"half_h", 32, 32, K::kFloat}};
constexpr FieldDesc kClipperZF[] = {{"scale", 0, 32, K::kFloat}, {"offset", 32, 32, K::kFloat}};
constexpr FieldDesc kLayersF[] = {{"layers", 0, 8, K::kMinus1}};
constexpr FieldDesc kBin42F[] = {
    {"initial_block", 2, 2, K::kUint}, {"block", 4, 2, K::kUint}, {"rts", 8, 4, K::kMinus1},
    {"max_bpp", 12, 2, K::kUint}, {"msaa", 14, 1, K::kBool}, {"double_buffer", 15, 1, K::kBool},
    {"width", 32, 16, K::kMinus1}, {"height", 48, 16, K::kMinus1}};
constexpr FieldDesc kBin71F[] = {
    {"initial_block", 2, 2, K::kUint}, {"block", 4, 2, K::kUint}, {"log2_tile_w", 8, 3, K::kUint},
    {"log2_tile_h", 11, 3, K::kUint}, {"width", 32, 16, K::kMinus1}, {"height", 48, 16, K::kMinus1}};
constexpr FieldDesc kCommon42F[] = {
    {"sub", 0, 4, K::kUint}, {"rts", 4, 4, K::kMinus1}, {"width", 8, 16, K::kUint}, {"height", 24, 16, K::kUint},
    {"max_bpp", 40, 2, K::kUint}, {"msaa", 42, 1, K::kBool}, {"double_buffer", 43, 1, K::kBool},
    {"early_z_dir", 45, 1, K::kUint}, {"early_z_disable", 46, 1, K::kBool}, {"depth_type", 47, 4, K::kUint},
    {"early_zs_clear", 51, 1, K::kBool}};
constexpr FieldDesc kCommon71F[] = {
    {"sub", 0, 3, K::kUint}, {"rts", 4, 4, K::kMinus1}, {"width", 8, 16, K::kUint}, {"height", 24, 16, K::kUint},
    {"msaa", 42, 1, K::kBool}, {"double_buffer", 43, 1, K::kBool}, {"depth_disable", 44, 1, K::kBool},
    {"early_z_dir", 45, 1, K::kUint}, {"early_z_disable", 46, 1, K::kBool}, {"depth_type", 47, 4, K::kUint},
    {"early_zs_clear", 51, 1, K::kBool}, {"log2_tile_w", 52, 3, K::kUint}, {"log2_tile_h", 55, 3, K::kUint}};
constexpr FieldDesc kColor42F[] = {
    {"sub", 0, 4, K::kUint},
    {"rt0_bpp", 4, 2, K::kUint}, {"rt0_type", 6, 4, K::kUint}, {"rt0_clamp", 10, 2, K::kUint},
    {"rt1_bpp", 12, 2, K::kUint}, {"rt1_type", 14, 4, K::kUint}, {"rt1_clamp", 18, 2, K::kUint},
    {"rt2_bpp", 20, 2, K::kUint}, {"rt2_type", 22, 4, K::kUint}, {"rt2_clamp", 26, 2, K::kUint},
    {"rt3_bpp", 28, 2, K::kUint}, {"rt3_type", 30, 4, K::kUint}, {"rt3_clamp", 34, 2, K::kUint}};
constexpr FieldDesc kZsF[] = {{"sub", 0, 4, K::kUint}, {"stencil", 8, 8, K::kUint}, {"z", 16, 32, K::kFloat}};
constexpr FieldDesc kPart1_42F[] = {
    {"sub", 0, 4, K::kUint}, {"rt", 4, 4, K::kUint}, {"clear_low", 8, 32, K::kUint}, {"clear_next", 40, 24, K::kUint}};
constexpr FieldDesc kPart2_42F[] = {
    {"sub", 0, 4, K::kUint}, {"rt", 4, 4, K::kUint}, {"clear_mid_low", 8, 32, K::kUint},
    {"clear_mid_high", 40, 24, K::kUint}};
constexpr FieldDesc kPart3_42F[] = {
    {"sub", 0, 4, K::kUint}, {"rt", 4, 4, K::kUint}, {"clear_high", 8, 16, K::kUint},
    {"stride_or_height", 24, 16, K::kUint}, {"uif_pad", 40, 13, K::kUint}};
constexpr FieldDesc kPart1_71F[] = {
    {"sub", 0, 3, K::kUint}, {"rt", 3, 3, K::kUint}, {"base", 7, 11, K::kUint}, {"stride", 18, 7, K::kMinus1},
    {"bpp", 25, 2, K::kUint}, {"type", 27, 5, K::kUint}, {"clear_low", 32, 32, K::kUint}};
constexpr FieldDesc kPart2_71F[] = {{"sub", 0, 3, K::kUint}, {"rt", 3, 3, K::kUint}, {"clear_mid", 24, 40, K::kUint}};
constexpr FieldDesc kPart3_71F[] = {{"sub", 0, 3, K::kUint}, {"rt", 3, 3, K::kUint}, {"clear_top", 8, 56, K::kUint}};
constexpr FieldDesc kSupertileCfgF[] = {
    {"st_w", 0, 8, K::kMinus1}, {"st_h", 8, 8, K::kMinus1}, {"frame_st_w", 16, 8, K::kUint},
    {"frame_st_h", 24, 8, K::kUint}, {"tiles_w", 32, 12, K::kUint}, {"tiles_h", 44, 12, K::kUint},
    {"multicore", 56, 1, K::kBool}, {"raster_order", 60, 1, K::kBool}, {"bin_lists", 61, 3, K::kMinus1}};
constexpr FieldDesc kTileBaseF[] = {{"set", 0, 4, K::kUint}, {"addr", 6, 26, K::kAddr}};
constexpr FieldDesc kTileCoordsF[] = {{"column", 0, 12, K::kUint}, {"row", 12, 12, K::kUint}};
constexpr FieldDesc kInitialBlockF[] = {{"size", 0, 2, K::kUint}, {"chained", 2, 1, K::kBool}};

constexpr uint8_t kAll = 0, kTop = 255;

template <size_t N>
constexpr PacketDesc pd(uint8_t op, uint8_t lo, uint8_t hi, int8_t sub, char cl, const char* name,
                        const FieldDesc (&f)[N]) {
    return {op, lo, hi, sub, cl, name, f, static_cast<uint8_t>(N)};
}
constexpr PacketDesc pd(uint8_t op, uint8_t lo, uint8_t hi, char cl, const char* name) {
    return {op, lo, hi, -1, cl, name, nullptr, 0};
}

constexpr PacketDesc kPackets[] = {
    pd(0, kAll, kTop, 0, "Halt"),
    pd(1, kAll, kTop, 0, "NOP"),
    pd(4, kAll, kTop, 0, "Flush"),
    pd(5, kAll, kTop, 0, "Flush All State"),
    pd(6, kAll, kTop, 0, "Start Tile Binning"),
    pd(7, kAll, kTop, 0, "Increment Semaphore"),
    pd(8, kAll, kTop, 0, "Wait on Semaphore"),
    pd(9, kAll, kTop, 0, "Wait for Previous Frame"),
    pd(10, kAll, kTop, 'R', "Enable Z-only Rendering"),
    pd(11, kAll, kTop, 'R', "Disable Z-only Rendering"),
    pd(12, kAll, kTop, 0, "End of Z-only Rendering"),
    pd(13, kAll, kTop, 0, "End of Rendering"),
    pd(14, kAll, kTop, -1, 'B', "Wait for Transform Feedback", kWaitTfF),
    pd(15, kAll, kTop, -1, 0, "Branch to Auto-chained Sub-list", kAddrF),
    pd(16, kAll, kTop, -1, 0, "Branch", kAddrF),
    pd(17, kAll, kTop, -1, 0, "Branch to Sub-list", kAddrF),
    pd(18, kAll, kTop, 0, "Return from Sub-list"),
    pd(19, kAll, kTop, 0, "Flush VCD Cache"),
    pd(20, kAll, kTop, -1, 0, "Generic Tile List", kGenericF),
    pd(21, kAll, kTop, -1, 0, "Branch to Implicit Tile List", kImplicitF),
    pd(22, kAll, kTop, -1, 0, "Branch to Explicit Supertile", kExplicitF),
    pd(23, kAll, kTop, -1, 0, "Supertile Coordinates", kSupertileCoordsF),
    pd(25, kAll, 42, -1, 'R', "Clear Tile Buffers", kClear42F),
    pd(25, 71, kTop, 'R', "Clear Render Targets"),
    pd(26, kAll, kTop, 'R', "End of Loads"),
    pd(27, kAll, kTop, 'R', "End of Tile Marker"),
    pd(29, kAll, kTop, -1, 'R', "Store Tile Buffer General", kStoreF),
    pd(30, kAll, kTop, -1, 'R', "Load Tile Buffer General", kLoadF),
    pd(31, kAll, kTop, 0, "Transform Feedback Flush and Count"),
    pd(32, kAll, kTop, -1, 'B', "Indexed Prim List", kIndexedF),
    pd(33, kAll, kTop, -1, 'B', "Indirect Indexed Instanced Prim List", kIndirectIndexedF),
    pd(34, kAll, kTop, -1, 'B', "Indexed Instanced Prim List", kIndexedInstF),
    pd(36, kAll, kTop, -1, 'B', "Vertex Array Prims", kArrayF),
    pd(37, kAll, kTop, -1, 'B', "Indirect Vertex Array Instanced Prims", kIndirectArrayF),
    pd(38, kAll, kTop, -1, 'B', "Vertex Array Instanced Prims", kArrayInstF),
    pd(39, kAll, kTop, -1, 'B', "Vertex Array Single Instance Prims", kArraySingleF),
    pd(43, kAll, kTop, -1, 'B', "Base Vertex Base Instance", kBaseVertexF),
    pd(44, kAll, kTop, -1, 'B', "Index Buffer Setup", kIndexBufferF),
    pd(54, kAll, kTop, -1, 'B', "Set InstanceID", kIdF),
    pd(55, kAll, kTop, -1, 'B', "Set PrimitiveID", kIdF),
    pd(56, kAll, kTop, -1, 0, "Prim List Format", kPlfF),
    pd(57, kAll, kTop, -1, 0, "Serial Number List Start", kSerialF),
    pd(64, kAll, kTop, -1, 0, "GL Shader State", kShaderF),
    pd(65, kAll, kTop, -1, 0, "GL Shader State including TS", kShaderF),
    pd(66, kAll, kTop, -1, 0, "GL Shader State including GS", kShaderF),
    pd(67, kAll, kTop, -1, 0, "GL Shader State including TS/GS", kShaderF),
    pd(71, kAll, kTop, -1, 0, "VCM Cache Size", kVcmF),
    pd(72, kAll, kTop, -1, 0, "Primitive Counts Feedback", kPrimCountsF),
    pd(73, kAll, kTop, -1, 0, "Transform Feedback Buffer", kTfBufferF),
    pd(74, kAll, kTop, -1, 0, "Transform Feedback Specs", kTfSpecsF),
    pd(75, kAll, kTop, 0, "Flush Transform Feedback Data"),
    pd(76, kAll, kTop, -1, 0, "L1 Cache Flush Control", kL1F),
    pd(77, kAll, kTop, -1, 0, "L2T Cache Flush Control", kL2tF),
    pd(80, kAll, kTop, -1, 0, "Stencil Cfg", kStencilF),
    pd(83, kAll, kTop, -1, 0, "Blend Enables", kMask8F),
    pd(84, kAll, 42, -1, 0, "Blend Cfg", kBlend42F),
    pd(84, 71, kTop, -1, 0, "Blend Cfg", kBlend71F),
    pd(86, kAll, kTop, -1, 0, "Blend Constant Color", kBlendColorF),
    pd(87, kAll, kTop, -1, 0, "Color Write Masks", kMask32F),
    pd(88, kAll, kTop, 0, "Zero All Centroid Flags"),
    pd(89, kAll, kTop, -1, 0, "Centroid Flags", kVaryingF),
    pd(91, kAll, kTop, -1, 0, "Sample State", kSampleF),
    pd(92, kAll, kTop, -1, 0, "Occlusion Query Counter", kAddrF),
    pd(93, 71, kTop, -1, 0, "Depth Bounds Test Limits", kDepthBoundsF),
    pd(96, kAll, 42, -1, 0, "Cfg Bits", kCfg42F),
    pd(96, 71, kTop, -1, 0, "Cfg Bits", kCfg71F),
    pd(97, kAll, kTop, 0, "Zero All Flat Shade Flags"),
    pd(98, kAll, kTop, -1, 0, "Flat Shade Flags", kVaryingF),
    pd(99, kAll, kTop, 0, "Zero All Non-perspective Flags"),
    pd(100, kAll, kTop, -1, 0, "Non-perspective Flags", kVaryingF),
    pd(104, kAll, kTop, -1, 0, "Point Size", kPointF),
    pd(105, kAll, kTop, -1, 0, "Line Width", kLineF),
    pd(106, kAll, kTop, -1, 0, "Depth Offset", kDepthOffsetF),
    pd(107, kAll, kTop, -1, 0, "Clip Window", kClipWindowF),
    pd(108, kAll, kTop, -1, 0, "Viewport Offset", kViewportF),
    pd(109, kAll, kTop, -1, 0, "Clipper Z Min/Max", kZMinMaxF),
    pd(110, kAll, kTop, -1, 'B', "Clipper XY Scaling", kClipperXyF),
    pd(111, kAll, kTop, -1, 'B', "Clipper Z Scale and Offset", kClipperZF),
    pd(112, 71, kTop, -1, 'B', "Clipper Z Scale and Offset no Guardband", kClipperZF),
    pd(119, kAll, kTop, -1, 0, "Number of Layers", kLayersF),
    pd(120, kAll, 42, -1, 0, "Tile Binning Mode Cfg", kBin42F),
    pd(120, 71, kTop, -1, 0, "Tile Binning Mode Cfg", kBin71F),
    pd(121, kAll, 42, 0, 'R', "Tile Rendering Mode Cfg Common", kCommon42F),
    pd(121, 71, kTop, 0, 'R', "Tile Rendering Mode Cfg Common", kCommon71F),
    pd(121, kAll, 42, 1, 'R', "Tile Rendering Mode Cfg Color", kColor42F),
    pd(121, kAll, 42, 2, 'R', "Tile Rendering Mode Cfg ZS Clear Values", kZsF),
    pd(121, 71, kTop, 1, 'R', "Tile Rendering Mode Cfg ZS Clear Values", kZsF),
    pd(121, kAll, 42, 3, 'R', "Tile Rendering Mode Cfg Clear Colors Part1", kPart1_42F),
    pd(121, 71, kTop, 2, 'R', "Tile Rendering Mode Cfg Render Target Part1", kPart1_71F),
    pd(121, kAll, 42, 4, 'R', "Tile Rendering Mode Cfg Clear Colors Part2", kPart2_42F),
    pd(121, 71, kTop, 3, 'R', "Tile Rendering Mode Cfg Render Target Part2", kPart2_71F),
    pd(121, kAll, 42, 5, 'R', "Tile Rendering Mode Cfg Clear Colors Part3", kPart3_42F),
    pd(121, 71, kTop, 4, 'R', "Tile Rendering Mode Cfg Render Target Part3", kPart3_71F),
    pd(122, kAll, kTop, -1, 'R', "Multicore Rendering Supertile Cfg", kSupertileCfgF),
    pd(123, kAll, kTop, -1, 'R', "Multicore Rendering Tile List Set Base", kTileBaseF),
    pd(124, kAll, kTop, -1, 0, "Tile Coordinates", kTileCoordsF),
    pd(125, kAll, kTop, 0, "Tile Coordinates Implicit"),
    pd(126, kAll, kTop, -1, 0, "Tile List Initial Block Size", kInitialBlockF),
};
constexpr size_t kNumPackets = sizeof(kPackets) / sizeof(kPackets[0]);
static_assert(kNumPackets < 255);

struct Index {
    uint8_t first[256];
};
constexpr Index make_index() {
    Index x{};
    for (auto& f : x.first) f = 255;
    for (size_t i = kNumPackets; i-- > 0;) x.first[kPackets[i].op] = static_cast<uint8_t>(i);
    return x;
}
constexpr Index kIndex = make_index();

constexpr bool sorted() {
    for (size_t i = 1; i < kNumPackets; ++i)
        if (kPackets[i].op < kPackets[i - 1].op) return false;
    return true;
}
static_assert(sorted());

bool str_eq(const char* a, const char* b) {
    while (*a && *a == *b) ++a, ++b;
    return *a == *b;
}

const char* op_name(uint8_t op) {
    const uint8_t i = kIndex.first[op];
    return i == 255 ? "unknown" : kPackets[i].name;
}

float as_float(uint64_t bits) { return __builtin_bit_cast(float, static_cast<uint32_t>(bits)); }

uint32_t div_up(uint32_t a, uint32_t b) { return (a + b - 1) / b; }

bool prim_mode_valid(uint32_t m) { return m <= 6 || (m >= 16 && m <= 22); }

// Mesa's pack header generator asserts square or 2:1 tiles on 7.1
bool tile_shape_valid(uint32_t log2_w, uint32_t log2_h) { return log2_w <= 3 && (log2_w == log2_h || log2_w == log2_h + 1); }

bool image_format_valid(uint32_t ver, uint32_t f) {
    if (f == 37 || f == 38) return false;
    if (ver < 71) return f <= 45;
    return f <= 50 || f >= 55;
}

} // namespace

RenderSub render_sub(uint32_t ver, const uint8_t* pkt) {
    if (pkt[0] != kTileRenderingModeCfg) return RenderSub::kInvalid;
    if (ver >= 71) {
        // ZS Clear Values has a 4-bit sub-id, the others 3 bits
        switch (pkt[1] & 7) {
        case 0: return RenderSub::kCommon;
        case 1: return pkt[1] & 8 ? RenderSub::kInvalid : RenderSub::kZsClear;
        case 2: return RenderSub::kRtPart1;
        case 3: return RenderSub::kRtPart2;
        case 4: return RenderSub::kRtPart3;
        default: return RenderSub::kInvalid;
        }
    }
    switch (pkt[1] & 15) {
    case 0: return RenderSub::kCommon;
    case 1: return RenderSub::kColor42;
    case 2: return RenderSub::kZsClear;
    case 3: return RenderSub::kRtPart1;
    case 4: return RenderSub::kRtPart2;
    case 5: return RenderSub::kRtPart3;
    default: return RenderSub::kInvalid;
    }
}

const PacketDesc* describe(uint32_t ver, const uint8_t* pkt) {
    const uint8_t op = pkt[0];
    if (!length(ver, op)) return nullptr;
    int sub = -1;
    if (op == kTileRenderingModeCfg) {
        if (render_sub(ver, pkt) == RenderSub::kInvalid) return nullptr;
        sub = ver >= 71 ? pkt[1] & 7 : pkt[1] & 15;
    }
    for (size_t i = kIndex.first[op]; i < kNumPackets && kPackets[i].op == op; ++i) {
        const PacketDesc& d = kPackets[i];
        if (ver >= d.min_ver && ver <= d.max_ver && d.sub == sub) return &d;
    }
    return nullptr;
}

const PacketDesc* packet_descs(size_t* n) {
    *n = kNumPackets;
    return kPackets;
}

const char* packet_name(uint32_t ver, const uint8_t* pkt) {
    const PacketDesc* d = describe(ver, pkt);
    return d ? d->name : "unknown";
}

bool field(uint32_t ver, const uint8_t* pkt, const char* name, FieldValue& v) {
    const PacketDesc* d = describe(ver, pkt);
    if (!d) return false;
    for (uint32_t i = 0; i < d->nfields; ++i) {
        const FieldDesc& f = d->fields[i];
        if (!str_eq(f.name, name)) continue;
        const uint64_t raw = get_bits(pkt + 1, f.start, f.width);
        v.kind = f.kind, v.u = raw, v.f = 0;
        switch (f.kind) {
        case K::kInt:
            v.u = raw & (uint64_t{1} << (f.width - 1)) ? raw | ~((uint64_t{1} << f.width) - 1) : raw;
            break;
        case K::kAddr: v.u = (raw << (32 - f.width)) & 0xffffffffu; break;
        case K::kMinus1: v.u = raw + 1; break;
        case K::kFloat: v.f = as_float(raw); break;
        case K::kF187: v.f = as_float(raw << 16); break;
        case K::kFix8: v.f = static_cast<float>(raw) / 256.0f; break;
        default: break;
        }
        return true;
    }
    return false;
}

uint32_t image_format_bytes(uint32_t ver, uint32_t f) {
    // Sizes follow from the format names; srgb, d24 and the compressed formats are left open
    constexpr uint8_t kBytes[46] = {
        4, 0, 4, 4, 2, 2, 2, 2, 4, 16, 8, 4, 16, 8, 4, 16, 8, 4, 8, 4, 2, 8, 4, 2,
        8, 4, 2, 4, 3, 2, 1, 4, 2, 1, 4, 2, 1, 0, 0, 0, 4, 0, 2, 4, 1, 2};
    if (!image_format_valid(ver, f)) return 0;
    return f < sizeof(kBytes) ? kBytes[f] : 0;
}

namespace {

uint64_t g(const uint8_t* pkt, uint32_t at, uint32_t width) { return get_bits(pkt + 1, at, width); }
bool b(const uint8_t* pkt, uint32_t at) { return get_bits(pkt + 1, at, 1); }
uint32_t u(const uint8_t* pkt, uint32_t at, uint32_t width) { return static_cast<uint32_t>(get_bits(pkt + 1, at, width)); }
float f32(const uint8_t* pkt, uint32_t at) { return as_float(get_bits(pkt + 1, at, 32)); }
int32_t s(const uint8_t* pkt, uint32_t at, uint32_t width) {
    const uint32_t v = u(pkt, at, width), sign = 1u << (width - 1);
    return static_cast<int32_t>((v ^ sign) - sign);
}

} // namespace

bool decode(uint32_t ver, const uint8_t* p, BinCfg& c) {
    if (p[0] != kTileBinningModeCfg) return false;
    c.initial_block = u(p, 2, 2), c.block = u(p, 4, 2);
    if (ver >= 71) {
        c.log2_tile_w = u(p, 8, 3), c.log2_tile_h = u(p, 11, 3);
    } else {
        c.rts = u(p, 8, 4) + 1, c.max_bpp = u(p, 12, 2), c.msaa = b(p, 14), c.double_buffer = b(p, 15);
    }
    c.width = u(p, 32, 16) + 1, c.height = u(p, 48, 16) + 1;
    return true;
}

bool decode(uint32_t ver, const uint8_t* p, RenderCfg& c) {
    if (render_sub(ver, p) != RenderSub::kCommon) return false;
    c.rts = u(p, 4, 4) + 1, c.width = u(p, 8, 16), c.height = u(p, 24, 16);
    if (ver < 71) c.max_bpp = u(p, 40, 2);
    c.msaa = b(p, 42), c.double_buffer = b(p, 43);
    if (ver >= 71) c.depth_disable = b(p, 44);
    c.early_z_dir = b(p, 45), c.early_z_disable = b(p, 46), c.depth_type = u(p, 47, 4), c.early_zs_clear = b(p, 51);
    if (ver >= 71) c.log2_tile_w = u(p, 52, 3), c.log2_tile_h = u(p, 55, 3);
    return true;
}

bool decode(uint32_t, const uint8_t* p, SupertileCfg& c) {
    if (p[0] != kMulticoreSupertileCfg) return false;
    c.st_w = u(p, 0, 8) + 1, c.st_h = u(p, 8, 8) + 1, c.frame_st_w = u(p, 16, 8), c.frame_st_h = u(p, 24, 8);
    c.tiles_w = u(p, 32, 12), c.tiles_h = u(p, 44, 12), c.multicore = b(p, 56), c.raster_order = b(p, 60);
    c.bin_lists = u(p, 61, 3) + 1;
    return true;
}

bool decode(uint32_t, const uint8_t* p, TileIo& t, bool* store) {
    const bool st = p[0] == kStoreTileBufferGeneral;
    if (!st && p[0] != kLoadTileBufferGeneral) return false;
    if (store) *store = st;
    t.buffer = u(p, 0, 4), t.format = u(p, 4, 3), t.flip_y = b(p, 7);
    if (st) t.dither = u(p, 8, 2);
    t.decimate = u(p, 10, 2), t.image_format = u(p, 12, 6), t.clear = b(p, 18), t.channel_reverse = b(p, 19);
    t.rb_swap = b(p, 20), t.height_in_ub_or_stride = u(p, 28, 20), t.height = u(p, 48, 16), t.addr = u(p, 64, 32);
    return true;
}

bool decode(uint32_t ver, const uint8_t* p, CfgBits& c) {
    if (p[0] != kCfgBits) return false;
    c.front = b(p, 0), c.back = b(p, 1), c.clockwise = b(p, 2), c.depth_offset = b(p, 3);
    if (ver >= 71) {
        c.line_raster = u(p, 4, 1), c.depth_bounds = b(p, 5), c.z_clamp = b(p, 10), c.z_clip = u(p, 22, 2);
    } else {
        c.line_raster = u(p, 4, 2), c.early_z = b(p, 16), c.early_z_updates = b(p, 17);
    }
    c.oversample = u(p, 6, 2), c.wireframe = b(p, 11), c.depth_func = u(p, 12, 3), c.z_updates = b(p, 15);
    c.stencil = b(p, 18), c.blend = b(p, 19), c.point_fill = b(p, 20), c.d3d_provoking = b(p, 21);
    return true;
}

bool decode(uint32_t ver, const uint8_t* p, Blend& bl) {
    if (p[0] != kBlendCfg) return false;
    bl.alpha_mode = u(p, 0, 4), bl.alpha_src = u(p, 4, 4), bl.alpha_dst = u(p, 8, 4);
    bl.color_mode = u(p, 12, 4), bl.color_src = u(p, 16, 4), bl.color_dst = u(p, 20, 4);
    bl.rt_mask = u(p, 24, ver >= 71 ? 8 : 4);
    return true;
}

bool decode(uint32_t, const uint8_t* p, Stencil& st) {
    if (p[0] != kStencilCfg) return false;
    st.ref = u(p, 0, 8), st.test_mask = u(p, 8, 8), st.func = u(p, 16, 3), st.sfail = u(p, 19, 3);
    st.zfail = u(p, 22, 3), st.pass = u(p, 25, 3), st.front = b(p, 28), st.back = b(p, 29);
    st.write_mask = u(p, 32, 8);
    return true;
}

bool decode_color42(const uint8_t* p, RtCfg rt[4]) {
    if (render_sub(42, p) != RenderSub::kColor42) return false;
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t at = 4 + 8 * i;
        rt[i].bpp = u(p, at, 2), rt[i].type = u(p, at + 2, 4), rt[i].clamp = u(p, at + 6, 2);
    }
    return true;
}

bool decode_rt(uint32_t ver, const uint8_t* p, uint32_t& index, RtCfg& rt) {
    uint32_t* c = rt.clear;
    const RenderSub sub = render_sub(ver, p);
    if (ver >= 71) {
        index = u(p, 3, 3);
        if (sub == RenderSub::kRtPart1) {
            rt.base = u(p, 7, 11), rt.stride = u(p, 18, 7) + 1, rt.bpp = u(p, 25, 2), rt.type = u(p, 27, 5);
            c[0] = u(p, 32, 32);
        } else if (sub == RenderSub::kRtPart2) {
            const uint64_t v = g(p, 24, 40);
            c[1] = static_cast<uint32_t>(v), c[2] = (c[2] & ~0xffu) | static_cast<uint32_t>(v >> 32);
        } else if (sub == RenderSub::kRtPart3) {
            const uint64_t v = g(p, 8, 56);
            c[2] = (c[2] & 0xffu) | static_cast<uint32_t>(v & 0xffffff) << 8, c[3] = static_cast<uint32_t>(v >> 24);
        } else {
            return false;
        }
        return true;
    }
    index = u(p, 4, 4);
    if (sub == RenderSub::kRtPart1) {
        c[0] = u(p, 8, 32), c[1] = (c[1] & 0xff000000u) | u(p, 40, 24);
    } else if (sub == RenderSub::kRtPart2) {
        const uint32_t lo = u(p, 8, 32), hi = u(p, 40, 24);
        c[1] = (c[1] & 0xffffffu) | lo << 24;
        c[2] = (lo >> 8) | (hi & 0xff) << 24;
        c[3] = (c[3] & 0xffff0000u) | hi >> 8;
    } else if (sub == RenderSub::kRtPart3) {
        c[3] = (c[3] & 0xffffu) | u(p, 8, 16) << 16;
        rt.height_or_stride = u(p, 24, 16), rt.uif_pad = u(p, 40, 13);
    } else {
        return false;
    }
    return true;
}

bool decode(uint32_t ver, const uint8_t* p, ZsClear& v) {
    if (render_sub(ver, p) != RenderSub::kZsClear) return false;
    v.stencil = u(p, 8, 8), v.z = f32(p, 16);
    return true;
}

bool decode(uint32_t, const uint8_t* p, InitialBlock& v) {
    if (p[0] != kTileListInitialBlockSize) return false;
    v.size = u(p, 0, 2), v.chained = b(p, 2);
    return true;
}

bool decode(uint32_t, const uint8_t* p, TileListBase& v) {
    if (p[0] != kMulticoreTileListBase) return false;
    v.set = u(p, 0, 4), v.addr = u(p, 6, 26) << 6;
    return true;
}

bool decode(uint32_t, const uint8_t* p, Coords& v) {
    if (p[0] == kTileCoordinates) {
        v.x = u(p, 0, 12), v.y = u(p, 12, 12);
        return true;
    }
    if (p[0] == kSupertileCoords) {
        v.x = u(p, 0, 8), v.y = u(p, 8, 8);
        return true;
    }
    return false;
}

bool decode(uint32_t, const uint8_t* p, GenericTileList& v) {
    if (p[0] != kGenericTileList) return false;
    v.start = u(p, 0, 32), v.end = u(p, 32, 32);
    return true;
}

bool decode(uint32_t, const uint8_t* p, PrimListFormat& v) {
    if (p[0] != kPrimListFormat) return false;
    v.type = u(p, 0, 6), v.strip_fan = b(p, 7);
    return true;
}

bool decode(uint32_t ver, const uint8_t* p, ClearTiles& v) {
    if (p[0] != kClearTileBuffers) return false;
    if (ver >= 71) {
        v.rts = true, v.zs = false;
    } else {
        v.rts = b(p, 0), v.zs = b(p, 1);
    }
    return true;
}

bool decode(uint32_t, const uint8_t* p, ViewportOffset& v) {
    if (p[0] != kViewportOffset) return false;
    v.x = static_cast<float>(s(p, 22, 10)) * 64.0f + static_cast<float>(u(p, 0, 22)) / 256.0f;
    v.y = static_cast<float>(s(p, 54, 10)) * 64.0f + static_cast<float>(u(p, 32, 22)) / 256.0f;
    return true;
}

bool decode(uint32_t ver, const uint8_t* p, ClipperXy& v) {
    if (p[0] != kClipperXy) return false;
    const float gran = ver >= 71 ? 64.0f : 256.0f;
    v.half_w = f32(p, 0) / gran, v.half_h = f32(p, 32) / gran;
    return true;
}

bool decode(uint32_t ver, const uint8_t* p, ClipperZ& v) {
    if (p[0] != kClipperZ && !(ver >= 71 && p[0] == kClipperZNoGuardband)) return false;
    v.scale = f32(p, 0), v.offset = f32(p, 32), v.no_guardband = p[0] == kClipperZNoGuardband;
    return true;
}

bool decode(uint32_t, const uint8_t* p, ZMinMax& v) {
    if (p[0] != kClipperZMinMax) return false;
    v.min = f32(p, 0), v.max = f32(p, 32);
    return true;
}

bool decode(uint32_t, const uint8_t* p, ClipWindow& v) {
    if (p[0] != kClipWindow) return false;
    v.x = u(p, 0, 16), v.y = u(p, 16, 16), v.w = u(p, 32, 16), v.h = u(p, 48, 16);
    return true;
}

bool decode(uint32_t, const uint8_t* p, DepthOffset& v) {
    if (p[0] != kDepthOffset) return false;
    v.factor = as_float(g(p, 0, 16) << 16), v.units = as_float(g(p, 16, 16) << 16), v.limit = f32(p, 32);
    return true;
}

bool decode(uint32_t, const uint8_t* p, VaryingFlags& v) {
    if (p[0] != kCentroidFlags && p[0] != kFlatShadeFlags && p[0] != kNoperspectiveFlags) return false;
    v.offset = u(p, 0, 4), v.lower = u(p, 4, 2), v.higher = u(p, 6, 2), v.flags = u(p, 8, 24);
    return true;
}

bool decode(uint32_t, const uint8_t* p, SampleState& v) {
    if (p[0] != kSampleState) return false;
    v.mask = u(p, 0, 4), v.coverage = as_float(g(p, 16, 16) << 16);
    return true;
}

bool decode(uint32_t, const uint8_t* p, VcmCacheSize& v) {
    if (p[0] != kVcmCacheSize) return false;
    v.bin = u(p, 0, 4), v.render = u(p, 4, 4);
    return true;
}

bool decode(uint32_t, const uint8_t* p, ShaderState& v) {
    if (p[0] < kGlShaderState || p[0] > kGlShaderStateTsGs) return false;
    v.attrs = u(p, 0, 5), v.addr = u(p, 5, 27) << 5;
    return true;
}

bool decode(uint32_t, const uint8_t* p, Draw& v) {
    v = Draw{};
    switch (p[0]) {
    case kIndexedPrimList:
        v.indexed = true, v.mode = u(p, 0, 6), v.index_type = u(p, 6, 2), v.count = u(p, 8, 31);
        v.restart = b(p, 39), v.first = u(p, 40, 32);
        return true;
    case kIndexedInstancedPrimList:
        v.indexed = true, v.mode = u(p, 0, 6), v.index_type = u(p, 6, 2), v.count = u(p, 8, 31);
        v.restart = b(p, 39), v.instances = u(p, 40, 32), v.first = u(p, 72, 32);
        return true;
    case kVertexArrayPrims:
        v.mode = u(p, 0, 8), v.count = u(p, 8, 32), v.first = u(p, 40, 32);
        return true;
    case kVertexArrayInstancedPrims:
        v.mode = u(p, 0, 8), v.count = u(p, 8, 32), v.instances = u(p, 40, 32), v.first = u(p, 72, 32);
        return true;
    case kVertexArraySingleInstance:
        v.mode = u(p, 0, 8), v.count = u(p, 8, 32), v.instance_id = u(p, 40, 32), v.first = u(p, 72, 32);
        return true;
    default:
        return false;
    }
}

bool decode(uint32_t, const uint8_t* p, IndexBuffer& v) {
    if (p[0] != kIndexBufferSetup) return false;
    v.addr = u(p, 0, 32), v.size = u(p, 32, 32);
    return true;
}

bool decode(uint32_t, const uint8_t* p, BaseVertex& v) {
    if (p[0] != kBaseVertexBaseInstance) return false;
    v.base_vertex = u(p, 0, 32), v.base_instance = u(p, 32, 32);
    return true;
}

namespace {

// Decimal text of a float with six fraction digits; large or non-finite values as their bits
size_t put_float(char* out, size_t cap, size_t pos, float f) {
    const uint32_t bits = __builtin_bit_cast(uint32_t, f);
    double a = f < 0 ? -static_cast<double>(f) : static_cast<double>(f);
    if ((bits & 0x7f800000u) == 0x7f800000u || a >= 1e12) return abi::fmt_append(out, cap, pos, "f:0x%08x", bits);
    unsigned long long ip = static_cast<unsigned long long>(a);
    unsigned long long frac = static_cast<unsigned long long>((a - static_cast<double>(ip)) * 1e6 + 0.5);
    if (frac >= 1000000) ++ip, frac -= 1000000;
    return abi::fmt_append(out, cap, pos, "%s%llu.%06llu", bits >> 31 ? "-" : "", ip, frac);
}

size_t put_field(char* out, size_t cap, size_t pos, const uint8_t* pkt, const FieldDesc& f) {
    const uint64_t raw = get_bits(pkt + 1, f.start, f.width);
    pos = abi::fmt_append(out, cap, pos, " %s=", f.name);
    switch (f.kind) {
    case K::kAddr: return abi::fmt_append(out, cap, pos, "0x%08x", static_cast<uint32_t>(raw << (32 - f.width)));
    case K::kInt: {
        const int64_t sign = int64_t{1} << (f.width - 1);
        return abi::fmt_append(out, cap, pos, "%lld", static_cast<long long>((static_cast<int64_t>(raw) ^ sign) - sign));
    }
    case K::kMinus1: return abi::fmt_append(out, cap, pos, "%llu", static_cast<unsigned long long>(raw + 1));
    case K::kFloat: return put_float(out, cap, pos, as_float(raw));
    case K::kF187: return put_float(out, cap, pos, as_float(raw << 16));
    case K::kFix8: return put_float(out, cap, pos, static_cast<float>(raw) / 256.0f);
    default:
        if (f.width > 32) return abi::fmt_append(out, cap, pos, "0x%llx", static_cast<unsigned long long>(raw));
        return abi::fmt_append(out, cap, pos, "%llu", static_cast<unsigned long long>(raw));
    }
}

} // namespace

size_t dump_packet(uint32_t ver, const uint8_t* pkt, char* out, size_t cap) {
    const PacketDesc* d = describe(ver, pkt);
    if (!d) {
        if (pkt[0] == kTileRenderingModeCfg && length(ver, pkt[0]))
            return abi::fmt_append(out, cap, 0, "Tile Rendering Mode Cfg sub-id %u not defined", pkt[1] & 15u);
        return abi::fmt_append(out, cap, 0, "opcode %u not defined", pkt[0]);
    }
    size_t pos = abi::fmt_append(out, cap, 0, "%s", d->name);
    for (uint32_t i = 0; i < d->nfields; ++i) pos = put_field(out, cap, pos, pkt, d->fields[i]);
    return pos;
}

size_t dump(uint32_t ver, const uint8_t* bytes, size_t n, char* out, size_t cap, uint32_t gpu) {
    if (!cap) return 0;
    out[0] = 0;
    size_t pos = 0;
    const WalkResult r = walk(ver, bytes, n, [&](const Packet& pk) {
        pos = abi::fmt_append(out, cap, pos, "%08x ", gpu + pk.at);
        pos += dump_packet(ver, pk.p, out + pos, cap - pos);
        pos = abi::fmt_append(out, cap, pos, "\n");
        return pos + 1 < cap;
    });
    if (r.status == WalkStatus::kUnknownOp)
        pos = abi::fmt_append(out, cap, pos, "%08x opcode %u not defined\n", gpu + r.at, bytes[r.at]);
    else if (r.status == WalkStatus::kTruncated)
        pos = abi::fmt_append(out, cap, pos, "%08x %s truncated: %zu of %u bytes\n", gpu + r.at, op_name(bytes[r.at]),
                              n - r.at, length(ver, bytes[r.at]));
    return pos;
}

// Validator

namespace {

constexpr RuleInfo kRules[] = {
    {true, "opcode not defined for this version"},
    {true, "packet runs past the list end or the readable memory"},
    {true, "Tile Rendering Mode Cfg sub-id not defined"},
    {true, "field value not defined for this packet"},
    {true, "address range not mapped for this access"},
    {true, "list memory is mapped but not readable"},
    {true, "list does not end with its end packet"},
    {true, "packets after the end packet"},
    {true, "branch or sub-list loop"},
    {false, "branch target not readable, not validated"},
    {false, "packet belongs to the other list type"},
    {false, "Return outside a sub-list"},
    {false, "access size not determinable, checked its first byte"},
    {false, "generic tile list end is not the byte after its Return"},
    {true, "Start Tile Binning without Tile Binning Mode Cfg"},
    {true, "Number of Layers after Tile Binning Mode Cfg"},
    {true, "no Start Tile Binning before the binning list proper"},
    {false, "Tile Binning Mode Cfg after Start Tile Binning"},
    {false, "draw without GL Shader State"},
    {false, "indexed draw without Index Buffer Setup"},
    {false, "indexed draw reads past the index buffer size"},
    {true, "Tile Rendering Mode Cfg Common missing or not first"},
    {true, "Tile Rendering Mode Cfg after ZS Clear Values"},
    {true, "no Tile Rendering Mode Cfg ZS Clear Values"},
    {false, "Tile Rendering Mode Cfg after tile processing started"},
    {false, "render target not below the configured count"},
    {true, "no Tile List Initial Block Size before the first supertile"},
    {true, "no Multicore Rendering Supertile Cfg before Supertile Coordinates"},
    {true, "tile list set without Multicore Rendering Tile List Set Base"},
    {true, "no Generic Tile List before Supertile Coordinates"},
    {false, "Supertile Cfg before Tile List Set Base"},
    {true, "tile packet outside Tile Coordinates .. End of Tile Marker"},
    {false, "load or End of Loads after End of Loads"},
    {false, "store, clear or tile list branch before End of Loads"},
    {false, "tile without End of Tile Marker"},
    {false, "fewer than two dummy tiles before the first supertile (GFXH-1742)"},
    {true, "more than 256 supertiles in the frame"},
    {true, "coordinates outside the frame"},
    {false, "supertile frame size disagrees with the tile counts"},
    {true, "rendering initial block size differs from binning"},
    {false, "binning and rendering frame configuration differ"},
};
static_assert(sizeof(kRules) / sizeof(kRules[0]) == static_cast<size_t>(Rule::kCount));

bool contains(const gpu::Vec<uint32_t>& v, uint32_t x) {
    for (uint32_t y : v)
        if (y == x) return true;
    return false;
}

class Checker {
public:
    Checker(uint32_t ver, ListKind kind, const List& l, const Memory& m, Report& r)
        : ver_(ver), kind_(kind), l_(l), m_(m), r_(r) {}
    void run();
    ListSummary sum;
    uint32_t errors = 0;

private:
    enum class Mode : uint8_t { kMain, kSub, kTileList };
    enum class Phase : uint8_t { kNone, kLoad, kRender };
    enum class Stop : uint8_t { kEnd, kReturn, kHalt, kBroken, kIncomplete };
    enum class Flow : uint8_t { kNext, kHalt, kReturn, kJump };

    const uint8_t* resolve(uint32_t addr, uint32_t need, uint32_t* avail) const;
    void issue(uint32_t at, uint8_t op, Rule rule, uint32_t addr = 0, uint32_t bytes = 0);
    void once(uint32_t at, uint8_t op, Rule rule, uint32_t addr = 0);
    bool check(uint32_t at, uint8_t op, uint32_t addr, uint64_t bytes, bool write);
    bool target(uint32_t at, uint8_t op, uint32_t addr);
    Stop walk(uint32_t start, uint32_t end, Mode mode, uint32_t* next);
    Flow packet(uint32_t at, const uint8_t* p, Mode mode, uint32_t& jump);
    void common_packet(uint32_t at, const uint8_t* p, Mode mode);
    void bin_packet(uint32_t at, const uint8_t* p);
    void render_packet(uint32_t at, const uint8_t* p, Mode mode);
    void render_cfg(uint32_t at, const uint8_t* p);
    void tile_packet(uint32_t at, uint8_t op, bool render_phase);
    void tile_io(uint32_t at, const uint8_t* p);
    uint64_t surface_bytes(const TileIo& t) const;
    void generic_tile_list(uint32_t at, const uint8_t* p);
    void supertile(uint32_t at, const uint8_t* p);
    void sub_list(uint32_t at, uint8_t op, uint32_t addr);
    void shader_state(uint32_t at, const uint8_t* p);
    void draw(uint32_t at, const uint8_t* p);
    void finish();

    const uint32_t ver_;
    const ListKind kind_;
    const List& l_;
    const Memory& m_;
    Report& r_;
    uint64_t once_ = 0;
    bool list_issue_ = false;
    gpu::Vec<uint32_t> stack_, done_;
    uint32_t last_at_ = 0;
    uint32_t main_last_ = 0;
    bool ended_ = false;
    // Binning
    bool start_ = false, shader_ = false, ib_set_ = false;
    IndexBuffer ib_;
    // Rendering
    bool common_ = false, any_rcfg_ = false, zs_ = false, st_cfg_ = false, generic_ = false;
    bool tiles_started_ = false, first_supertile_ = false;
    Phase phase_ = Phase::kNone;
    uint32_t dummy_tiles_ = 0;
    uint32_t bases_ = 0, checked_bases_ = 0, implicit_sets_ = 0;
    uint32_t base_[16] = {}, base_at_[16] = {}; // the set number field is 4 bits wide
    SupertileCfg sc_;
};

const uint8_t* Checker::resolve(uint32_t addr, uint32_t need, uint32_t* avail) const {
    if (l_.cpu && addr >= l_.gpu && addr - l_.gpu < l_.bytes) {
        *avail = l_.bytes - (addr - l_.gpu);
        if (*avail >= need || !m_.read) return l_.cpu + (addr - l_.gpu);
    }
    *avail = 0;
    if (!m_.read) return nullptr;
    const uint8_t* p = m_.read(m_.ctx, addr, avail);
    if (!p) *avail = 0;
    return p;
}

void Checker::issue(uint32_t at, uint8_t op, Rule rule, uint32_t addr, uint32_t bytes) {
    Issue i;
    i.at = at, i.op = op, i.rule = rule, i.addr = addr, i.bytes = bytes, i.list = list_issue_;
    if (!r_.issues.push(i)) r_.oom = true;
    if (rule_info(rule).error)
        ++r_.errors, ++errors;
    else
        ++r_.warnings;
}

void Checker::once(uint32_t at, uint8_t op, Rule rule, uint32_t addr) {
    const uint64_t bit = uint64_t{1} << static_cast<uint32_t>(rule);
    if (once_ & bit) return;
    once_ |= bit;
    issue(at, op, rule, addr);
}

bool Checker::check(uint32_t at, uint8_t op, uint32_t addr, uint64_t bytes, bool write) {
    if (!bytes) bytes = 1;
    if (bytes > 0x100000000ull - addr) {
        issue(at, op, Rule::kUnmapped, addr, bytes > 0xffffffffull ? 0xffffffffu : static_cast<uint32_t>(bytes));
        return false;
    }
    if (m_.mapped && !m_.mapped(m_.ctx, addr, static_cast<uint32_t>(bytes), write)) {
        issue(at, op, Rule::kUnmapped, addr, static_cast<uint32_t>(bytes));
        return false;
    }
    return true;
}

// A list the CLE executes: mapped for reading and, to be validated, readable
bool Checker::target(uint32_t at, uint8_t op, uint32_t addr) {
    if (!check(at, op, addr, 1, false)) return false;
    uint32_t avail = 0;
    if (resolve(addr, 1, &avail)) return true;
    issue(at, op, m_.read ? Rule::kUnreadable : Rule::kNotFollowed, addr);
    return false;
}

Checker::Stop Checker::walk(uint32_t start, uint32_t end, Mode mode, uint32_t* next) {
    gpu::Vec<uint32_t> jumps;
    uint32_t a = start, from = start, from_op = 0;
    for (;;) {
        if (end && a == end) return Stop::kEnd;
        uint32_t avail = 0;
        const uint8_t* p = resolve(a, 1, &avail);
        if (!p) {
            // Only reachable after a branch or for lists that are not in the first segment
            target(from, static_cast<uint8_t>(from_op), a);
            return Stop::kIncomplete;
        }
        const uint8_t op = p[0];
        const uint32_t len = length(ver_, op);
        if (!len) {
            issue(a, op, Rule::kUnknownOp);
            return Stop::kBroken;
        }
        if (avail < len) p = resolve(a, len, &avail);
        if (!p || avail < len || (end && end - a < len && end > a)) {
            issue(a, op, Rule::kTruncated, a, len);
            return Stop::kBroken;
        }
        last_at_ = a;
        if (mode == Mode::kMain) main_last_ = a;
        uint32_t jump = 0;
        const Flow f = packet(a, p, mode, jump);
        a += len;
        if (f == Flow::kHalt) return Stop::kHalt;
        if (f == Flow::kReturn) {
            if (next) *next = a;
            return Stop::kReturn;
        }
        if (f == Flow::kJump) {
            if (contains(jumps, jump) || jump == start) {
                issue(last_at_, op, Rule::kBranchLoop, jump);
                return Stop::kBroken;
            }
            if (!jumps.push(jump)) r_.oom = true;
            if (!target(last_at_, op, jump)) return Stop::kIncomplete;
            from = last_at_, from_op = op, a = jump;
        }
    }
}

Checker::Flow Checker::packet(uint32_t at, const uint8_t* p, Mode mode, uint32_t& jump) {
    const uint8_t op = p[0];
    const PacketDesc* d = describe(ver_, p);
    if (!d) {
        issue(at, op, Rule::kBadSubId, p[1]);
        return Flow::kNext;
    }
    if (mode == Mode::kMain && ended_ && op != kNop && op != kHalt) once(at, op, Rule::kAfterEnd);
    if (kind_ == ListKind::kBin && d->cl == 'R') issue(at, op, Rule::kWrongList);
    // Mesa sets the instance ID in the generic tile list although the description marks it binning only
    if (kind_ == ListKind::kRender && d->cl == 'B' && op != kSetInstanceId) issue(at, op, Rule::kWrongList);
    switch (op) {
    case kHalt: return Flow::kHalt;
    case kReturn:
        if (mode != Mode::kMain) return Flow::kReturn;
        issue(at, op, Rule::kReturnOutside);
        return Flow::kNext;
    case kBranch:
        jump = u(p, 0, 32);
        return Flow::kJump;
    case kBranchSubList:
        sub_list(at, op, u(p, 0, 32));
        return Flow::kNext;
    default: break;
    }
    common_packet(at, p, mode);
    if (kind_ == ListKind::kBin)
        bin_packet(at, p);
    else
        render_packet(at, p, mode);
    return Flow::kNext;
}

void Checker::common_packet(uint32_t at, const uint8_t* p, Mode) {
    const uint8_t op = p[0];
    switch (op) {
    case kBranchAutoChain:
        if (check(at, op, u(p, 0, 32), 1, false)) issue(at, op, Rule::kNotFollowed, u(p, 0, 32));
        break;
    case kOcclusionQueryCounter:
        // Address 0 disables the counter
        if (u(p, 0, 32)) check(at, op, u(p, 0, 32), 4, true);
        break;
    case kPrimCountsFeedback: {
        const uint32_t pop = u(p, 0, 4);
        check(at, op, u(p, 5, 27) << 5, b(p, 4) ? 64 : 32, pop < 8);
        break;
    }
    case kTfBuffer:
        if (u(p, 2, 30)) check(at, op, u(p, 32, 32), uint64_t{u(p, 2, 30)} * 4, true);
        break;
    case kSerialNumberListStart:
        if (u(p, 0, 2) == 3) issue(at, op, Rule::kBadValue, 3);
        check(at, op, u(p, 6, 26) << 6, 64u << (u(p, 0, 2) & 3), false);
        break;
    case kL2tCacheFlushControl:
        if (u(p, 32, 32) > u(p, 0, 32)) check(at, op, u(p, 0, 32), u(p, 32, 32) - u(p, 0, 32), false);
        if (u(p, 64, 4) > 2) issue(at, op, Rule::kBadValue, u(p, 64, 4));
        break;
    default: break;
    }
}

void Checker::bin_packet(uint32_t at, const uint8_t* p) {
    const uint8_t op = p[0];
    switch (op) {
    case kNumberOfLayers:
        if (sum.bin_cfg) issue(at, op, Rule::kBinLayersLate);
        break;
    case kTileBinningModeCfg:
        if (start_) issue(at, op, Rule::kBinCfgLate);
        decode(ver_, p, sum.bin);
        sum.bin_cfg = true;
        if (sum.bin.initial_block == 3 || sum.bin.block == 3) issue(at, op, Rule::kBadValue, 3);
        if (ver_ < 71 && sum.bin.max_bpp == 3) issue(at, op, Rule::kBadValue, 3);
        if (ver_ >= 71 && !tile_shape_valid(sum.bin.log2_tile_w, sum.bin.log2_tile_h)) issue(at, op, Rule::kBadValue);
        break;
    case kStartTileBinning:
        if (!sum.bin_cfg) issue(at, op, Rule::kBinNoCfg);
        start_ = true;
        break;
    case kFlush: case kFlushAllState: ended_ = true; break;
    case kGlShaderState: case kGlShaderStateTs: case kGlShaderStateGs: case kGlShaderStateTsGs:
        shader_state(at, p);
        break;
    case kIndexBufferSetup:
        decode(ver_, p, ib_);
        ib_set_ = true;
        if (ib_.size) check(at, op, ib_.addr, ib_.size, false);
        break;
    case kIndexedPrimList: case kIndirectIndexedInstanced: case kIndexedInstancedPrimList: case kVertexArrayPrims:
    case kIndirectVertexArrayInstanced: case kVertexArrayInstancedPrims: case kVertexArraySingleInstance:
        draw(at, p);
        break;
    default: break;
    }
}

void Checker::draw(uint32_t at, const uint8_t* p) {
    const uint8_t op = p[0];
    if (!start_) once(at, op, Rule::kBinNoStart);
    if (!shader_) once(at, op, Rule::kDrawNoShader);
    const bool indexed = op == kIndexedPrimList || op == kIndirectIndexedInstanced || op == kIndexedInstancedPrimList;
    const uint32_t mode = indexed ? u(p, 0, 6) : u(p, 0, 8);
    if (!prim_mode_valid(mode)) issue(at, op, Rule::kBadValue, mode);
    if (indexed && u(p, 6, 2) == 3) issue(at, op, Rule::kBadValue, 3);
    if (indexed && !ib_set_) once(at, op, Rule::kDrawNoIndexBuffer);
    if (op == kIndirectIndexedInstanced || op == kIndirectVertexArrayInstanced) {
        // Records as Vulkan's draw indirect commands: five or four words
        const uint32_t rec = op == kIndirectIndexedInstanced ? 20 : 16;
        const uint32_t n = op == kIndirectIndexedInstanced ? u(p, 8, 31) : u(p, 8, 32);
        const uint64_t stride = uint64_t{u(p, 72, 8)} * 4 < rec ? rec : uint64_t{u(p, 72, 8)} * 4;
        if (n) check(at, op, u(p, 40, 32), (n - 1) * stride + rec, false);
        return;
    }
    Draw d;
    decode(ver_, p, d);
    if (d.indexed && ib_set_ && d.index_type < 3) {
        const uint64_t end = uint64_t{d.first} + (uint64_t{d.count} << d.index_type);
        if (end > ib_.size) issue(at, op, Rule::kIndexRange, d.first, d.count);
    }
}

void Checker::shader_state(uint32_t at, const uint8_t* p) {
    const uint8_t op = p[0];
    shader_ = true;
    ShaderState st;
    decode(ver_, p, st);
    const uint32_t rec = ver_ >= 71 ? 32 : 36, attr_bytes = 16;
    // Only the plain record has a layout this validator knows
    const uint32_t bytes = rec + (op == kGlShaderState ? st.attrs * attr_bytes : 0);
    if (op != kGlShaderState) issue(at, op, Rule::kSizeUnknown, st.addr);
    if (!check(at, op, st.addr, bytes, false) || op != kGlShaderState) return;
    uint32_t avail = 0;
    const uint8_t* r = resolve(st.addr, bytes, &avail);
    if (!r || avail < bytes) return;
    // Code address fields end at these bits, uniforms addresses start at these bytes
    constexpr uint32_t kCode42[] = {128, 192, 256}, kUnif42[] = {16, 24, 32};
    constexpr uint32_t kCode71[] = {96, 160, 224}, kUnif71[] = {12, 20, 28};
    const uint32_t* code = ver_ >= 71 ? kCode71 : kCode42;
    const uint32_t* unif = ver_ >= 71 ? kUnif71 : kUnif42;
    for (uint32_t i = 0; i < 3; ++i) {
        check(at, op, static_cast<uint32_t>(get_bits(r, code[i] - 29, 29) << 3), 8, false);
        const uint32_t ua = static_cast<uint32_t>(get_bits(r, unif[i] * 8, 32));
        if (ua) check(at, op, ua, 4, false);
    }
    if (ver_ < 71) {
        const uint32_t da = static_cast<uint32_t>(get_bits(r, 64, 32));
        if (da) check(at, op, da, 4, false);
    }
    for (uint32_t i = 0; i < st.attrs; ++i) {
        const uint8_t* a = r + rec + i * attr_bytes;
        const uint32_t addr = static_cast<uint32_t>(get_bits(a, 0, 32)), vec = static_cast<uint32_t>(get_bits(a, 32, 2));
        const uint32_t type = static_cast<uint32_t>(get_bits(a, 34, 3));
        const uint32_t stride = static_cast<uint32_t>(get_bits(a, 64, 32)), max = static_cast<uint32_t>(get_bits(a, 96, 32));
        constexpr uint8_t kTypeBytes[8] = {0, 2, 4, 4, 1, 2, 4, 4};
        if (!type) {
            issue(at, op, Rule::kBadValue, type);
            continue;
        }
        const uint32_t elem = type == 7 ? 4 : (vec ? vec : 4) * kTypeBytes[type];
        const uint64_t span = uint64_t{max} * stride;
        check(at, op, addr, stride && span > elem ? span : elem, false);
    }
}

void Checker::render_packet(uint32_t at, const uint8_t* p, Mode mode) {
    const uint8_t op = p[0];
    switch (op) {
    case kTileRenderingModeCfg: render_cfg(at, p); break;
    case kMulticoreSupertileCfg: {
        if (!bases_) issue(at, op, Rule::kBaseOrder);
        decode(ver_, p, sc_);
        st_cfg_ = true, checked_bases_ = 0;
        const uint32_t fw = sc_.frame_st_w, fh = sc_.frame_st_h;
        if (fw * fh > 256) issue(at, op, Rule::kSupertileLimit, fw * fh);
        if (fw != div_up(sc_.tiles_w, sc_.st_w) || fh != div_up(sc_.tiles_h, sc_.st_h))
            issue(at, op, Rule::kSupertileCfg);
        if (ver_ >= 71 && common_) {
            const uint32_t tw = 8u << sum.render.log2_tile_w, th = 8u << sum.render.log2_tile_h;
            if (sc_.tiles_w != div_up(sum.render.width, tw) || sc_.tiles_h != div_up(sum.render.height, th))
                issue(at, op, Rule::kSupertileCfg);
        }
        break;
    }
    case kMulticoreTileListBase: {
        TileListBase tb;
        decode(ver_, p, tb);
        bases_ |= 1u << tb.set, checked_bases_ &= ~(1u << tb.set);
        base_[tb.set] = tb.addr, base_at_[tb.set] = at;
        break;
    }
    case kTileListInitialBlockSize:
        decode(ver_, p, sum.block);
        sum.initial_block = true;
        if (sum.block.size == 3) issue(at, op, Rule::kBadValue, 3);
        break;
    case kTileCoordinates: case kTileCoordinatesImplicit:
        tiles_started_ = true;
        if (phase_ != Phase::kNone) issue(at, op, Rule::kTileNotEnded);
        phase_ = Phase::kLoad;
        if (op == kTileCoordinates && st_cfg_ && (u(p, 0, 12) >= sc_.tiles_w || u(p, 12, 12) >= sc_.tiles_h))
            issue(at, op, Rule::kSupertileRange, u(p, 0, 12) | u(p, 12, 12) << 16);
        break;
    case kLoadTileBufferGeneral: case kStoreTileBufferGeneral: tile_io(at, p); break;
    case kEndOfLoads:
        tile_packet(at, op, false);
        phase_ = phase_ == Phase::kNone ? phase_ : Phase::kRender;
        break;
    case kClearTileBuffers: tile_packet(at, op, true); break;
    case kBranchImplicitTile: {
        tile_packet(at, op, true);
        const uint32_t set = u(p, 0, 8);
        if (set >= 16)
            issue(at, op, Rule::kNoTileListBase, set);
        else
            implicit_sets_ |= 1u << set;
        break;
    }
    case kEndOfTileMarker:
        if (phase_ == Phase::kNone) issue(at, op, Rule::kTileOutside);
        phase_ = Phase::kNone;
        if (mode == Mode::kMain) ++dummy_tiles_;
        break;
    case kGenericTileList: generic_tile_list(at, p); break;
    case kSupertileCoords: supertile(at, p); break;
    case kBranchExplicitSupertile:
        tiles_started_ = true;
        if (check(at, op, u(p, 24, 32), 1, false)) issue(at, op, Rule::kNotFollowed, u(p, 24, 32));
        break;
    case kEndOfRendering:
        if (phase_ != Phase::kNone) issue(at, op, Rule::kTileNotEnded);
        ended_ = true;
        break;
    default: break;
    }
}

void Checker::render_cfg(uint32_t at, const uint8_t* p) {
    const uint8_t op = p[0];
    const RenderSub sub = render_sub(ver_, p);
    if (tiles_started_) issue(at, op, Rule::kRcfgLate);
    if (sub == RenderSub::kCommon) {
        if (any_rcfg_) issue(at, op, Rule::kRcfgCommonFirst);
        common_ = true, sum.render_cfg = true;
        decode(ver_, p, sum.render);
        if (sum.render.depth_type > 2) issue(at, op, Rule::kBadValue, sum.render.depth_type);
        if (ver_ < 71 && sum.render.max_bpp == 3) issue(at, op, Rule::kBadValue, 3);
        if (ver_ >= 71 && !tile_shape_valid(sum.render.log2_tile_w, sum.render.log2_tile_h))
            issue(at, op, Rule::kBadValue);
    } else {
        if (!common_) once(at, op, Rule::kRcfgCommonFirst);
        if (zs_) issue(at, op, Rule::kRcfgAfterZs);
    }
    if (sub == RenderSub::kZsClear) zs_ = true;
    if (sub == RenderSub::kColor42) {
        RtCfg rt[4];
        decode_color42(p, rt);
        for (uint32_t i = 0; i < 4; ++i)
            if (rt[i].bpp == 3 && (!common_ || i < sum.render.rts)) issue(at, op, Rule::kBadValue, 3);
    }
    if (sub == RenderSub::kRtPart1 || sub == RenderSub::kRtPart2 || sub == RenderSub::kRtPart3) {
        uint32_t index = 0;
        RtCfg rt;
        decode_rt(ver_, p, index, rt);
        if (index >= (ver_ >= 71 ? 8u : 4u))
            issue(at, op, Rule::kBadValue, index);
        else if (common_ && index >= sum.render.rts)
            issue(at, op, Rule::kRtRange, index);
        if (ver_ >= 71 && sub == RenderSub::kRtPart1 && rt.bpp == 3) issue(at, op, Rule::kBadValue, 3);
    }
    any_rcfg_ = true, dummy_tiles_ = 0;
}

// Phases of a tile: Tile Coordinates start loading, End of Loads starts rendering, End of Tile Marker ends it
void Checker::tile_packet(uint32_t at, uint8_t op, bool render_phase) {
    if (phase_ == Phase::kNone)
        issue(at, op, Rule::kTileOutside);
    else if (render_phase && phase_ == Phase::kLoad)
        issue(at, op, Rule::kStoreBeforeEol);
    else if (!render_phase && phase_ == Phase::kRender)
        issue(at, op, Rule::kLoadAfterEol);
}

uint64_t Checker::surface_bytes(const TileIo& t) const {
    if (!common_) return 0;
    const uint32_t cpp = image_format_bytes(ver_, t.image_format);
    uint32_t w = sum.render.width, h = sum.render.height;
    if (sum.render.msaa && t.decimate == kAllSamples) w *= 2, h *= 2;
    if (!cpp || !w || !h) return 0;
    const uint32_t ub = t.height_in_ub_or_stride;
    switch (t.format) {
    case kRaster: {
        const uint32_t rows = t.flip_y && t.height ? t.height : h;
        if (!ub) return 0;
        return uint64_t{rows - 1} * ub + uint64_t{w} * cpp;
    }
    case kLinearTile:
        if (!valid_cpp(cpp)) return 0;
        return uint64_t{div_up(w, utile_w(cpp))} * div_up(h, utile_h(cpp)) * kUtileBytes;
    case kUbLinear1: case kUbLinear2: {
        const uint32_t cols = t.format == kUbLinear1 ? 1 : 2;
        if (!valid_cpp(cpp) || w > cols * ub_w(cpp)) return 0;
        return uint64_t{div_up(h, ub_h(cpp))} * cols * kUifBlockBytes;
    }
    case kUifNoXor: case kUifXor:
        if (!valid_cpp(cpp) || !ub) return 0;
        return uint64_t{div_up(w, ub_w(cpp) * kUifColumnBlocks)} * ub * kUifRowBytes;
    default: return 0;
    }
}

void Checker::tile_io(uint32_t at, const uint8_t* p) {
    const uint8_t op = p[0];
    TileIo t;
    bool store = false;
    decode(ver_, p, t, &store);
    tile_packet(at, op, store);
    if (t.format > kUifXor) issue(at, op, Rule::kBadValue, t.format);
    if (t.decimate == 2) issue(at, op, Rule::kBadValue, t.decimate);
    if (t.buffer > kZs || (ver_ < 71 && t.buffer >= 4 && t.buffer < kNone)) issue(at, op, Rule::kBadValue, t.buffer);
    if (t.buffer < kNone && common_ && t.buffer >= sum.render.rts) issue(at, op, Rule::kRtRange, t.buffer);
    if (t.buffer == kNone) return;
    if (!image_format_valid(ver_, t.image_format)) issue(at, op, Rule::kBadValue, t.image_format);
    const uint64_t bytes = surface_bytes(t);
    if (!bytes) issue(at, op, Rule::kSizeUnknown, t.addr);
    check(at, op, t.addr, bytes, store);
}

void Checker::generic_tile_list(uint32_t at, const uint8_t* p) {
    const uint8_t op = p[0];
    GenericTileList gl;
    decode(ver_, p, gl);
    tiles_started_ = generic_ = true;
    if (gl.end <= gl.start) {
        issue(at, op, Rule::kBadValue, gl.end);
        return;
    }
    if (!check(at, op, gl.start, gl.end - gl.start, false) || contains(done_, gl.start)) return;
    if (!done_.push(gl.start)) r_.oom = true;
    uint32_t avail = 0;
    if (!resolve(gl.start, 1, &avail)) {
        issue(at, op, m_.read ? Rule::kUnreadable : Rule::kNotFollowed, gl.start);
        return;
    }
    const Phase saved = phase_;
    phase_ = Phase::kNone;
    uint32_t next = 0;
    const Stop s = walk(gl.start, gl.end, Mode::kTileList, &next);
    if (s == Stop::kReturn && next != gl.end) issue(at, op, Rule::kTileListEnd, next);
    if (s == Stop::kEnd || s == Stop::kHalt) issue(at, op, Rule::kNoEnd, gl.start);
    if (s == Stop::kReturn && phase_ != Phase::kNone) issue(at, op, Rule::kTileNotEnded, gl.start);
    phase_ = saved;
}

void Checker::supertile(uint32_t at, const uint8_t* p) {
    const uint8_t op = p[0];
    tiles_started_ = true;
    if (!common_) once(at, op, Rule::kRcfgCommonFirst);
    if (!zs_) once(at, op, Rule::kRcfgNoZs);
    if (!sum.initial_block) once(at, op, Rule::kNoInitialBlock);
    if (!generic_) once(at, op, Rule::kNoGenericTileList);
    if (!bases_) once(at, op, Rule::kNoTileListBase);
    if (implicit_sets_ & ~bases_) once(at, op, Rule::kNoTileListBase, implicit_sets_ & ~bases_);
    if (!st_cfg_) {
        once(at, op, Rule::kNoSupertileCfg);
    } else {
        Coords c;
        decode(ver_, p, c);
        if (c.x >= sc_.frame_st_w || c.y >= sc_.frame_st_h) issue(at, op, Rule::kSupertileRange, c.x | c.y << 16);
    }
    if (!first_supertile_) {
        first_supertile_ = true;
        if (dummy_tiles_ < 2) issue(at, op, Rule::kGfxh1742, dummy_tiles_);
    }
    // The binner's initial blocks: one per tile from each tile list set base
    if (st_cfg_ && sum.initial_block && sum.block.size < 3) {
        const uint64_t bytes = uint64_t{sc_.tiles_w} * sc_.tiles_h * (64u << sum.block.size);
        for (uint32_t set = 0; set < 16; ++set) {
            const uint32_t bit = 1u << set;
            if (!(bases_ & bit) || (checked_bases_ & bit)) continue;
            checked_bases_ |= bit;
            check(base_at_[set], kMulticoreTileListBase, base_[set], bytes, false);
        }
    }
}

void Checker::sub_list(uint32_t at, uint8_t op, uint32_t addr) {
    if (contains(stack_, addr)) {
        issue(at, op, Rule::kBranchLoop, addr);
        return;
    }
    if (contains(done_, addr) || !target(at, op, addr)) return;
    if (!done_.push(addr) || !stack_.push(addr)) r_.oom = true;
    const Stop s = walk(addr, 0, Mode::kSub, nullptr);
    stack_.pop();
    if (s == Stop::kHalt || s == Stop::kEnd) issue(at, op, Rule::kNoEnd, addr);
}

void Checker::finish() {
    const uint32_t at = main_last_;
    list_issue_ = true;
    if (kind_ == ListKind::kBin) {
        if (!start_) once(at, 0, Rule::kBinNoStart);
        if (!ended_) issue(at, 0, Rule::kNoEnd);
        return;
    }
    if (!common_) once(at, 0, Rule::kRcfgCommonFirst);
    if (!zs_) once(at, 0, Rule::kRcfgNoZs);
    if (!ended_) issue(at, 0, Rule::kNoEnd);
}

void Checker::run() {
    const uint32_t end = l_.end ? l_.end : l_.gpu + l_.bytes;
    last_at_ = main_last_ = l_.gpu;
    if (end == l_.gpu) {
        list_issue_ = true;
        issue(l_.gpu, 0, Rule::kNoEnd);
        return;
    }
    if (!stack_.push(l_.gpu)) r_.oom = true;
    const Stop s = walk(l_.gpu, end, Mode::kMain, nullptr);
    if (s != Stop::kIncomplete && s != Stop::kBroken) finish();
}

} // namespace

const RuleInfo& rule_info(Rule r) {
    const size_t i = static_cast<size_t>(r);
    return kRules[i < static_cast<size_t>(Rule::kCount) ? i : 0];
}

bool Report::has(Rule r) const {
    for (const Issue& i : issues)
        if (i.rule == r) return true;
    return false;
}

size_t format(const Issue& i, char* out, size_t cap) {
    const RuleInfo& r = rule_info(i.rule);
    size_t pos = abi::fmt_append(out, cap, 0, "%08x %s: ", i.at, r.error ? "error" : "warning");
    if (i.list)
        pos = abi::fmt_append(out, cap, pos, "list: ");
    else if (kIndex.first[i.op] == 255)
        pos = abi::fmt_append(out, cap, pos, "opcode %u: ", i.op);
    else
        pos = abi::fmt_append(out, cap, pos, "%s: ", op_name(i.op));
    pos = abi::fmt_append(out, cap, pos, "%s", r.text);
    if (i.rule == Rule::kUnmapped) return abi::fmt_append(out, cap, pos, " [0x%08x, +%u)", i.addr, i.bytes);
    if (i.addr || i.bytes) pos = abi::fmt_append(out, cap, pos, " (0x%x)", i.addr);
    return pos;
}

bool validate(uint32_t ver, ListKind kind, const List& l, const Memory& m, Report& r, ListSummary* sum) {
    Checker c(ver, kind, l, m, r);
    c.run();
    if (sum) *sum = c.sum;
    return !c.errors;
}

bool validate_job(uint32_t ver, const List& bin, const List& render, const Memory& m, Report& r) {
    ListSummary sb, sr;
    const uint32_t errors = r.errors;
    validate(ver, ListKind::kBin, bin, m, r, &sb);
    validate(ver, ListKind::kRender, render, m, r, &sr);
    auto add = [&](Rule rule, uint32_t addr) {
        Issue i;
        i.at = render.gpu, i.rule = rule, i.addr = addr, i.list = true;
        if (!r.issues.push(i)) r.oom = true;
        if (rule_info(rule).error)
            ++r.errors;
        else
            ++r.warnings;
    };
    if (sb.bin_cfg && sr.initial_block && sb.bin.initial_block != sr.block.size)
        add(Rule::kBlockSizeMismatch, sr.block.size);
    if (sb.bin_cfg && sr.render_cfg) {
        const BinCfg& bc = sb.bin;
        const RenderCfg& rc = sr.render;
        bool same = bc.width == rc.width && bc.height == rc.height;
        if (ver >= 71)
            same = same && bc.log2_tile_w == rc.log2_tile_w && bc.log2_tile_h == rc.log2_tile_h;
        else
            same = same && bc.rts == rc.rts && bc.max_bpp == rc.max_bpp && bc.msaa == rc.msaa &&
                   bc.double_buffer == rc.double_buffer;
        if (!same) add(Rule::kFrameMismatch, 0);
    }
    return r.errors == errors;
}

} // namespace fb::v3d::cl
