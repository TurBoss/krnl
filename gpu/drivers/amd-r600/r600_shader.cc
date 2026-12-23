// amd-r600: r600_shader
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "r600_internal.h"

namespace fb::r600 {


// Build Fetch Shader (FS) for Gouraud (0 tex), 1-Tex, or 2-Tex vertex layouts.
// Vertex layout in VB:
//   off  0: float x, y, z, rhw  -> R1 (POS)
//   off 16: u32 color (BGRA8)   -> R2 (COLOR)
//   off 20: u32 spec  (BGRA8)   -> R3 (SPEC/FOG)
//   off 24: float u0, v0        -> R4 (UV0)  [tex_count >= 1]
//   off 32: float u1, v1        -> R5 (UV1)  [tex_count >= 2]
void r600_build_fetch_shader(R600Dev* d, uint32_t pool_off, uint32_t tex_count) {
    R600ShaderProg p{};
    // R0.x holds vertex ID; fetch from VS buffer resource 0 (offset 160)
    p.emit_vtx_fetch(0u, 0u, 1u,  0u, kFmt32_32_32_32_Float, 0u, 1u, 2u, 3u); // POS -> R1
    p.emit_vtx_fetch(0u, 0u, 2u, 16u, kFmt8_8_8_8,           2u, 1u, 0u, 3u); // BGRA -> R2.rgba
    p.emit_vtx_fetch(0u, 0u, 3u, 20u, kFmt8_8_8_8,           2u, 1u, 0u, 3u); // SPEC -> R3.rgba
    if (tex_count >= 1u) {
        p.emit_vtx_fetch(0u, 0u, 4u, 24u, kFmt32_32_Float, 0u, 1u, 4u, 5u);   // UV0 -> R4
    }
    if (tex_count >= 2u) {
        p.emit_vtx_fetch(0u, 0u, 5u, 32u, kFmt32_32_Float, 0u, 1u, 4u, 5u);   // UV1 -> R5
    }
    p.emit_cf(cf_ret());
    p.upload(d, pool_off);
}

// Build Pass-Through Vertex Shader (VS): calls FS, exports POS + 4 params (COLOR, SPEC, UV0, UV1).
void r600_build_pass_vs(R600Dev* d, uint32_t pool_off) {
    R600ShaderProg p{};
    p.emit_cf(cf_call_fs());
    p.emit_cf(cf_export(kExportPos,   60u, 1u, true,  false)); // POS0 = R1
    p.emit_cf(cf_export(kExportParam,  0u, 2u, false, false)); // PARAM0 = R2 (COLOR)
    p.emit_cf(cf_export(kExportParam,  1u, 3u, false, false)); // PARAM1 = R3 (SPEC/FOG)
    p.emit_cf(cf_export(kExportParam,  2u, 4u, false, false)); // PARAM2 = R4 (UV0)
    p.emit_cf(cf_export(kExportParam,  3u, 5u, true,  true));  // PARAM3 = R5 (UV1) + EOP
    p.upload(d, pool_off);
}

// Build Solid-Fill Pixel Shader (reads C0 -> R0 -> Export Pixel 0).
void r600_build_solid_ps(R600Dev* d, uint32_t pool_off) {
    R600ShaderProg p{};
    const uint32_t s = p.begin_alu();
    for (uint32_t c = 0; c < 4u; ++c) {
        p.emit_alu(alu_op2(kAluOp2Mov, 0u, c, kAluSrcConstBase + 0u, c, false,
                           kAluSrcZero, 0u, false, true, false, c == 3u));
    }
    p.end_alu(s);
    p.emit_cf(cf_export(kExportPixel, 0u, 0u, true, true));
    p.upload(d, pool_off);
}

// Build 2D-Blit Pixel Shader (samples TEX0 at R2.xy -> R0 -> Export Pixel 0).
void r600_build_blit2d_ps(R600Dev* d, uint32_t pool_off) {
    R600ShaderProg p{};
    p.emit_tex_sample(0u, 0u, 2u, 0u);
    p.emit_cf(cf_export(kExportPixel, 0u, 0u, true, true));
    p.upload(d, pool_off);
}

void r600_init_base_shaders(R600Dev* d) {
    if (d->shaders_inited || d->shader_va == 0) return;
    r600_build_fetch_shader(d, kShFsGouraud, 0u);
    r600_build_fetch_shader(d, kShFsTex1,    1u);
    r600_build_pass_vs(d, kShVsPass);
    r600_build_solid_ps(d, kShPsSolid);
    r600_build_blit2d_ps(d, kShPsBlit2d);
    d->shaders_inited = true;
}

const char* r600_chip_name(uint16_t dev_id, R600Gen* out_gen) {
    switch (dev_id) {
        case abi::kPciDevAmdR600:
            *out_gen = R600Gen::kR600; return "amd-r600";
        case abi::kPciDevAmdRv610:
        case abi::kPciDevAmdRv610Pro:
            *out_gen = R600Gen::kR600; return "amd-rv610";
        case abi::kPciDevAmdRv630Xt:
        case abi::kPciDevAmdRv630Pro:
            *out_gen = R600Gen::kR600; return "amd-rv630";
        case abi::kPciDevAmdRv670Xt:
        case abi::kPciDevAmdRv670Pro:
            *out_gen = R600Gen::kR600; return "amd-rv670";
        case abi::kPciDevAmdRv620:
            *out_gen = R600Gen::kR600; return "amd-rv620";
        case abi::kPciDevAmdRv635:
            *out_gen = R600Gen::kR600; return "amd-rv635";
        case abi::kPciDevAmdRs780:
        case abi::kPciDevAmdRs780M:
            *out_gen = R600Gen::kR600; return "amd-rs780";
        case abi::kPciDevAmdRs880:
        case abi::kPciDevAmdRs880D:
            *out_gen = R600Gen::kR600; return "amd-rs880";
        case abi::kPciDevAmdRv770Xt:
        case abi::kPciDevAmdRv770Pro:
            *out_gen = R600Gen::kR700; return "amd-rv770";
        case abi::kPciDevAmdRv730Xt:
        case abi::kPciDevAmdRv730Pro:
            *out_gen = R600Gen::kR700; return "amd-rv730";
        case abi::kPciDevAmdRv710:
            *out_gen = R600Gen::kR700; return "amd-rv710";
        case abi::kPciDevAmdRv740:
            *out_gen = R600Gen::kR700; return "amd-rv740";
        default:
            *out_gen = R600Gen::kR600; return "amd-r600";
    }
}

} // namespace fb::r600
