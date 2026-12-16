// NVIDIA Tesla (G80 ISA) shader compiler: vendor-neutral shader IR to header-less G80 machine code
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/ir.h"
#include "core/vec.h"
#include <stdint.h>

namespace fb::nvt {

// Driver contract (nv50 has no shader header: the driver programs the equivalent state by methods):
//  - code = G80 instruction words, uploaded at a 0x40 aligned offset `base` (bytes) from the stage code
//    address (VP_ADDRESS / FP_ADDRESS) after g80_relocate(code, relocs, base); START_ID = base.
//  - REG_ALLOC_TEMP = alloc_temp. local_bytes > 0 needs l[] (LOCAL_ADDRESS, per thread).
//  - IR constant buffer binding b is program c[b + 1] (SET_PROGRAM_CB slot b + 1); c[0] is the driver buffer:
//      0x00 vec4 (rt_width, rt_height, 1 / rt_width, 1 / rt_height)
//      0x10 vec4 (fragcoord_y_scale, fragcoord_y_offset, pointcoord_t_scale, pointcoord_t_offset)
//    FP kFragCoord.y and kPointCoord.y (t) are transformed with these.
//      0x20 + 16 * u, for each unit u in ms_units: (sx, sy, (1 << sx) - 1, (1 << sy) - 1) of its multisampled
//    texture, whose samples form an image of (w << sx) x (h << sy) texels (TIC TWO_D_NO_MIPMAP / TWO_D_ARRAY).
//  - IR sampler unit u uses TIC and TSC unit unit_map[u] (u without a map) of the stage (BIND_TIC / BIND_TSC), < 16.
//  - VP inputs: attribute location L (Sem::kGeneric) with components m enables VP_ATTR_EN[L / 8] nibble
//    (L % 8) = m; the enabled components of all locations are numbered consecutively in location order.
//    kVertexId / kInstanceId follow (in that order) with their VP_GP_BUILTIN_ATTR_EN bits.
//  - VP outputs: result slots (one per written component), kPosition first as slots 0..3, then the other
//    outputs in module order; G80Program::outputs[i] gives the first slot and component mask of output i.
//  - GP (kGeometry): code at GP_ADDRESS, GP_REG_ALLOC_TEMP = alloc_temp, GP_REG_ALLOC_RESULT = result_count,
//    GP_OUTPUT_PRIMITIVE_TYPE = gp_prim, GP_VERTEX_OUTPUT_COUNT = gp_vertices (the hardware drops further vertices).
//    Inputs: G80Program::inputs gives the per-vertex input slots (VP_RESULT_MAP entries, one per component);
//    a kPrimitiveId input needs VP_GP_BUILTIN_ATTR_EN bit 0x100 (builtin_en). Outputs as VP outputs.
//  - FP inputs: interpolant slots; the position components read come first (w always), then the inputs in
//    G80Program::inputs order (non-flat before flat). FP_INTERPOLANT_CTRL = interp_ctrl | map_start << 8.
//  - FP outputs: colour n component c in $r(4n + c) at exit; depth in $r(result_count - 1).
inline constexpr uint32_t kG80LocalMax = 0x10000; // l[] per thread the hardware addresses (Mesa nv50 max_tls_space)

struct G80Options {
    uint32_t max_gprs = 63;          // r0..r62 ($r63 above REG_ALLOC_TEMP reads 0); lower values force spilling
    uint32_t max_local_bytes = 2048; // l[] per thread available in the driver's TLS
    bool flatshade = false;          // smooth FP kColor inputs use flat interpolation (glShadeModel)
    bool color0_broadcast = false;   // colour 0 is copied to every render target register (gl_FragColor)
    uint32_t targets = 1;            // render targets for color0_broadcast
    const uint8_t* unit_map = nullptr; // IR sampler unit -> TIC / TSC binding (32 entries), nullptr: the same
};

struct G80Reloc {
    uint32_t word; // index into code of the low word of an instruction with an absolute code address
};

struct G80Io {
    uint8_t slot = 0; // first result slot (VP / GP output), interpolant slot (FP input) or input slot (GP input)
    uint8_t mask = 0; // components present, consecutive in slot order
    bool flat = false, linear = false; // FP inputs: no interpolation / no perspective correction
    uint32_t ir_index = 0;             // FP / GP inputs: index into Module::inputs
};

struct G80Program {
    gpu::Vec<uint32_t> code;
    gpu::Vec<G80Reloc> relocs;
    uint32_t alloc_temp = 0;   // VP/FP_REG_ALLOC_TEMP
    uint32_t local_bytes = 0;  // temp arrays + spills per thread, 16 byte aligned
    uint32_t cbuf_mask = 0;    // program c[] slots read (bit 0 = driver c[0])
    uint32_t tex_mask = 0;     // TIC / TSC units used
    uint32_t ms_units = 0;     // units fetched by sample (k2DMS / k2DMSArray): their shape words in c[0]
    uint32_t insns = 0, spills = 0;
    // VP
    uint32_t attr_en[2] = {};  // VP_ATTR_EN(0..1)
    uint32_t builtin_en = 0;   // VP_GP_BUILTIN_ATTR_EN bits for kVertexId / kInstanceId / kPrimitiveId
    uint32_t result_count = 0; // VP_REG_ALLOC_RESULT / FP_RESULT_COUNT
    gpu::Vec<G80Io> outputs;   // VP / GP: per Module::outputs entry
    uint8_t clip_mask = 0;     // VP: clip distances written
    // GP: GP_OUTPUT_PRIMITIVE_TYPE, GP_VERTEX_OUTPUT_COUNT; inputs lists the per-vertex input slots
    uint32_t gp_prim = 0, gp_vertices = 0;
    // FP
    gpu::Vec<G80Io> inputs;    // FP: varyings in interpolant order (position excluded); GP: per-vertex inputs read
    uint32_t interp_ctrl = 0;  // FP_INTERPOLANT_CTRL without the map offset (bits 8..15)
    uint32_t fp_control = 0;   // FP_CONTROL: MULTIPLE_RESULTS, EXPORTS_Z, USES_KIL
    uint32_t fp_ctrl_196c = 0; // FP_CTRL_UNK196C (0x11 with a depth export, as Mesa)
    uint8_t color_mask = 0;    // FP: render targets written
    bool kills = false, writes_depth = false, early_depth = false;
    bool vertex_id = false, instance_id = false, point_size = false;
};

// Compiles a module that passed gpu::shader::validate(); on failure *err describes the reason.
bool g80_compile(const gpu::shader::Module& m, const G80Options& o, G80Program& p, const char** err);

// Adds `base` (bytes, the upload offset from the stage code address) to every absolute code address.
void g80_relocate(uint32_t* code, const G80Reloc* relocs, uint32_t n, uint32_t base);

} // namespace fb::nvt
