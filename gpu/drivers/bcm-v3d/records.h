// Broadcom V3D in-memory records of a draw: shader state and vertex attributes
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/drm.h"
#include "drivers/bcm-v3d/cl.h"

// Layouts from Mesa src/broadcom/cle/v3d_packet.xml (GL Shader State Record, GL Shader State Attribute Record)
namespace fb::v3d::rec {

constexpr uint32_t shader_state_bytes(uint32_t ver) { return ver >= 71 ? 32u : 36u; }
constexpr uint32_t kAttrBytes = 16;
constexpr uint32_t kShaderStateAlign = 32;
// 7.1.10 (BCM2712 D0) and newer shuffle the flags for base vertex and draw index (Mesa v3d_device_has_draw_index)
constexpr bool has_draw_index(uint32_t ver, uint32_t rev) { return ver > 71 || (ver == 71 && rev >= 10); } // the address field of GL Shader State starts at bit 5

struct Stage {
    uint32_t code = 0, uniforms = 0; // GPU addresses; code 8-byte aligned
    bool four_thread = false, start_final = false, nans = false;
    // VPM: segment sizes in units of 8 vertices' rows, as the compiler chose them
    uint32_t in_seg = 0, out_seg = 0, min_in = 1, min_out = 0;
    bool separate_vpm = false; // 4.2: input and output VPM blocks
    bool vertex_id = false, instance_id = false, base_instance = false;
    bool base_vertex = false, draw_index = false; // records with draw index only
};

struct ShaderState {
    Stage fs, vs, cs; // cs: the coordinate shader of the binner
    bool point_size = false, clipping = true, fs_writes_z = false, no_early_z = false, centre_w = false;
    bool sample_rate = false, prim_id = false, prim_id_varying = false, no_scoreboard = false;
    bool scoreboard_first_thrsw = false, no_implicit_varyings = false, no_prim_pack = false;
    bool never_defer_fep_z = false; // 7.1
    uint32_t varyings = 0;
    uint32_t default_attrs = 0; // 4.2: address of the default attribute values
};

inline void stage_code(const cl::Bits& p, uint32_t at, const Stage& s) {
    p.put(at, 1, s.four_thread), p.put(at + 1, 1, s.start_final), p.put(at + 2, 1, s.nans);
    p.addr(at + 32, s.code); // the address takes bits from at + 3 on: 8-byte aligned code
}

// The record is zeroed by the caller; draw_index: the layout of has_draw_index()
inline void shader_state(uint8_t* out, uint32_t ver, const ShaderState& r, bool draw_index = false) {
    const cl::Bits p{out};
    p.put(0, 1, r.point_size), p.put(1, 1, r.clipping);
    if (draw_index) {
        const Stage* st[2] = {&r.cs, &r.vs};
        for (uint32_t i = 0; i < 2; ++i) {
            const uint32_t at = 2 + 5 * i;
            p.put(at, 1, st[i]->vertex_id), p.put(at + 1, 1, st[i]->instance_id);
            p.put(at + 2, 1, st[i]->base_instance), p.put(at + 3, 1, st[i]->base_vertex);
            p.put(at + 4, 1, st[i]->draw_index);
        }
        p.put(12, 1, r.fs_writes_z), p.put(13, 1, r.no_early_z), p.put(15, 1, r.centre_w);
        p.put(16, 1, r.sample_rate), p.put(17, 1, r.prim_id), p.put(18, 1, r.prim_id_varying);
        p.put(19, 1, r.no_scoreboard), p.put(20, 1, r.scoreboard_first_thrsw), p.put(21, 1, r.no_implicit_varyings);
        p.put(22, 1, r.no_prim_pack), p.put(23, 1, r.never_defer_fep_z);
    } else {
        p.put(2, 1, r.cs.vertex_id), p.put(3, 1, r.cs.instance_id), p.put(4, 1, r.cs.base_instance);
        p.put(5, 1, r.vs.vertex_id), p.put(6, 1, r.vs.instance_id), p.put(7, 1, r.vs.base_instance);
        p.put(8, 1, r.fs_writes_z), p.put(9, 1, r.no_early_z);
        if (ver < 71) p.put(10, 1, r.cs.separate_vpm), p.put(11, 1, r.vs.separate_vpm);
        p.put(12, 1, r.centre_w), p.put(13, 1, r.sample_rate), p.put(14, 1, r.prim_id), p.put(15, 1, r.prim_id_varying);
        p.put(16, 1, r.no_scoreboard), p.put(17, 1, r.scoreboard_first_thrsw), p.put(18, 1, r.no_implicit_varyings);
        p.put(19, 1, r.no_prim_pack);
        if (ver >= 71) p.put(20, 1, r.never_defer_fep_z);
    }
    p.put(24, 8, r.varyings);
    p.put(32, 4, r.cs.out_seg), p.put(36, 4, r.cs.min_out), p.put(40, 4, r.cs.in_seg), p.put(44, 4, r.cs.min_in - 1);
    p.put(48, 4, r.vs.out_seg), p.put(52, 4, r.vs.min_out), p.put(56, 4, r.vs.in_seg), p.put(60, 4, r.vs.min_in - 1);
    const uint32_t base = ver >= 71 ? 64 : 96;
    if (ver < 71) p.u32(64, r.default_attrs);
    stage_code(p, base, r.fs), p.u32(base + 32, r.fs.uniforms);
    stage_code(p, base + 64, r.vs), p.u32(base + 96, r.vs.uniforms);
    stage_code(p, base + 128, r.cs), p.u32(base + 160, r.cs.uniforms);
}

enum AttrType : uint8_t { kHalf = 1, kFloat = 2, kFixed = 3, kByte = 4, kShort = 5, kInt = 6, kInt2101010 = 7 };

struct Attr {
    uint32_t addr = 0, stride = 0, max_index = 0, divisor = 0;
    uint32_t size = 4; // components, 1..4
    uint32_t type = kFloat;
    bool is_signed = false, normalized = false, as_int = false;
    uint32_t cs_reads = 0, vs_reads = 0; // values the coordinate and the vertex shader read of it
};

inline void attr(uint8_t* out, const Attr& a) {
    const cl::Bits p{out};
    p.u32(0, a.addr), p.put(32, 2, a.size & 3u), p.put(34, 3, a.type), p.put(37, 1, a.is_signed);
    p.put(38, 1, a.normalized), p.put(39, 1, a.as_int), p.put(40, 4, a.cs_reads), p.put(44, 4, a.vs_reads);
    p.put(48, 16, a.divisor), p.u32(64, a.stride), p.u32(96, a.max_index);
}

// Vertex formats the attribute fetch converts itself; others need the shader (or are not supported)
inline bool attr_format(abi::PipeFmt f, Attr& a) {
    using F = abi::PipeFmt;
    struct Row {
        F fmt;
        uint8_t size, type;
        bool is_signed, normalized, as_int;
    };
    constexpr Row kRows[] = {
        {F::kR32Float, 1, kFloat, false, false, false}, {F::kR32G32Float, 2, kFloat, false, false, false},
        {F::kR32G32B32Float, 3, kFloat, false, false, false}, {F::kR32G32B32A32Float, 4, kFloat, false, false, false},
        {F::kR16Float, 1, kHalf, false, false, false}, {F::kR16G16Float, 2, kHalf, false, false, false},
        {F::kR16G16B16A16Float, 4, kHalf, false, false, false},
        {F::kR8Unorm, 1, kByte, false, true, false}, {F::kR8G8Unorm, 2, kByte, false, true, false},
        {F::kR8G8B8A8Unorm, 4, kByte, false, true, false}, {F::kR8Snorm, 1, kByte, true, true, false},
        {F::kB8G8R8A8Unorm, 4, kByte, false, true, false}, // the vertex shader swaps R and B (VsKey::swap_rb)
        {F::kR8G8Snorm, 2, kByte, true, true, false}, {F::kR8G8B8A8Snorm, 4, kByte, true, true, false},
        {F::kR8G8B8A8Uscaled, 4, kByte, false, false, false}, {F::kR8Uint, 1, kByte, false, false, true},
        {F::kR8G8Uint, 2, kByte, false, false, true}, {F::kR8G8B8A8Uint, 4, kByte, false, false, true},
        {F::kR8Sint, 1, kByte, true, false, true}, {F::kR8G8Sint, 2, kByte, true, false, true},
        {F::kR8G8B8A8Sint, 4, kByte, true, false, true},
        {F::kR16Unorm, 1, kShort, false, true, false}, {F::kR16G16Unorm, 2, kShort, false, true, false},
        {F::kR16G16B16A16Unorm, 4, kShort, false, true, false}, {F::kR16Snorm, 1, kShort, true, true, false},
        {F::kR16G16Snorm, 2, kShort, true, true, false}, {F::kR16G16B16A16Snorm, 4, kShort, true, true, false},
        {F::kR16G16Sscaled, 2, kShort, true, false, false}, {F::kR16G16B16A16Sscaled, 4, kShort, true, false, false},
        {F::kR16Uint, 1, kShort, false, false, true}, {F::kR16G16Uint, 2, kShort, false, false, true},
        {F::kR16G16B16A16Uint, 4, kShort, false, false, true}, {F::kR16Sint, 1, kShort, true, false, true},
        {F::kR16G16Sint, 2, kShort, true, false, true}, {F::kR16G16B16A16Sint, 4, kShort, true, false, true},
        {F::kR32Uint, 1, kInt, false, false, true}, {F::kR32G32Uint, 2, kInt, false, false, true},
        {F::kR32G32B32Uint, 3, kInt, false, false, true}, {F::kR32G32B32A32Uint, 4, kInt, false, false, true},
        {F::kR32Sint, 1, kInt, true, false, true}, {F::kR32G32Sint, 2, kInt, true, false, true},
        {F::kR32G32B32Sint, 3, kInt, true, false, true}, {F::kR32G32B32A32Sint, 4, kInt, true, false, true},
        {F::kR10G10B10A2Unorm, 4, kInt2101010, false, true, false},
    };
    for (const Row& r : kRows)
        if (r.fmt == f) {
            a.size = r.size, a.type = r.type, a.is_signed = r.is_signed, a.normalized = r.normalized, a.as_int = r.as_int;
            return true;
        }
    return false;
}

} // namespace fb::v3d::rec
