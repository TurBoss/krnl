// AMD R600/R700 (TeraScale 1): compiler of vendor-neutral shader IR vertex and fragment shaders to VLIW5 programs
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "core/shader/ir.h"
#include "core/vec.h"
#include "isa.h"

namespace fb::r600 {

// Components [first, first + count) of VS output (sem, index) to dword `dword` of the vertex in stream buffer `buffer`
struct StreamOut {
    gpu::shader::Sem sem = gpu::shader::Sem::kGeneric;
    uint8_t index = 0, first = 0, count = 0, buffer = 0;
    uint16_t dword = 0;
};

// A vertex attribute (VS input kGeneric `index`) read by one VTX instruction from a buffer resource
struct VsAttr {
    bool used = false;
    uint8_t resource = 0;     // BUFFER_ID, relative to the VS resource base
    uint8_t format = 0;       // DATA_FORMAT
    uint8_t num_format = 0;   // NUM_FORMAT_ALL: 0 norm, 1 int, 2 scaled
    bool signed_comp = false; // FORMAT_COMP_ALL
    bool srf_mode = false;    // SRF_MODE_ALL
    uint16_t offset = 0;      // bytes into the element
    uint8_t mega = 16;        // MEGA_FETCH_COUNT + 1
    uint8_t dst_sel[4] = {0, 1, 2, 3};
    uint32_t divisor = 0;     // 0: per vertex, n: per n instances (FETCH_TYPE instance data)
};

struct CompileOptions {
    isa::Chip chip = isa::Chip::kR600;
    const VsAttr* attrs = nullptr; // VS: indexed by generic location
    uint32_t nattrs = 0;
    uint8_t tex_resource_base = 0; // RESOURCE_ID of sampler unit 0 (VS: after the vertex buffers)
    uint8_t sampler_base = 0;      // SAMPLER_ID of sampler unit 0
    uint32_t color_targets = 1;    // FS with color0_all: render targets kColor 0 goes to
    bool two_side = false;         // FS: kColor n takes kBackColor n on back faces
    bool alpha_one = false;        // FS: colour exports with alpha 1 (GL SAMPLE_ALPHA_TO_ONE)
    bool sin_normalized = false;   // SIN/COS take x / 2pi in [-0.5, 0.5] instead of radians in [-pi, pi]
    uint32_t max_gprs = 124;       // 128 less NUM_CLAUSE_TEMP_GPRS
    uint8_t cbuf_resource_base = 0; // RESOURCE_ID of the buffer of kcache bank 0, for relative constant reads
    bool frag_rows = false;         // FS: kFragCoord.y = .x * row + .y of constant 0 of the driver bank (coord_rows)
    const StreamOut* so = nullptr;  // VS: outputs written to stream buffers
    uint32_t nso = 0;
};

// SPI_PS_INPUT_CNTL_n and the GPR n of a fragment shader input slot
enum class PsSlot : uint8_t { kParam, kPosition, kFace };
struct PsInput {
    PsSlot kind = PsSlot::kParam;
    uint8_t semantic = 0; // SEMANTIC; 0 matches no VS output (position, face, point coordinate)
    bool flat = false, linear = false, centroid = false, sprite = false;
};

// Constant buffer `binding` in kcache bank `bank` (SQ_ALU_CONST_CACHE_*_bank); rel: read with a relative index,
// through a VTX fetch from buffer resource cbuf_resource_base + bank
struct ConstPlace {
    uint16_t binding = 0;
    uint8_t bank = 0;
    bool rel = false;
    uint16_t vec4s = 0;
};

struct ShaderInfo {
    uint32_t gprs = 0;
    // Stack: most pushes (subentries) in use where n loops (entries) are, for each loop depth n
    gpu::Vec<uint8_t> pushes_at_loop_depth;
    gpu::Vec<ConstPlace> consts;
    uint32_t driver_bank = 0; // bank of the driver's constants (kFragCoord rows), after those of the module
    uint32_t driver_vec4s = 0;
    uint32_t samplers = 0; // bit per sampler unit
    // Units of buffer textures, VTX fetches with kBufferRows driver constants each from buffer_row on (BufferRow)
    uint32_t tex_buffers = 0, buffer_row = 0;
    // VS
    gpu::Vec<uint8_t> params; // SPI_VS_OUT_ID semantic of each PARAM export, at least one
    bool point_size = false;  // POS 61 .x
    uint8_t clip_vecs = 0;    // POS 62, 63: clip distances 0-3, 4-7
    bool vertex_id = false, instance_id = false; // R0.x, R0.w
    // FS
    gpu::Vec<PsInput> inputs; // SPI slot n loads GPR n: NUM_INTERP = inputs.size()
    int32_t position_gpr = -1, face_gpr = -1; // POSITION_ADDR, FRONT_FACE_ADDR (FRONT_FACE_ALL_BITS, channel X)
    uint32_t color_exports = 0; // PIXEL exports 0..n-1
    bool depth = false, kills = false;
    // STACK_SIZE for `sub` subentries per entry (ISA 3.6.5 tables 3.5, 3.6)
    uint32_t stack_entries(uint32_t sub) const {
        uint32_t n = 0, reserve = 0;
        for (uint8_t p : pushes_at_loop_depth)
            if (p) reserve = 2; // the active masks, once there is a push
        for (uint32_t a = 0; a < pushes_at_loop_depth.size(); ++a) {
            const uint32_t b = pushes_at_loop_depth[a] + reserve;
            const uint32_t e = a + (b + sub - 1) / sub;
            if (e > n) n = e;
        }
        return n ? n : 1;
    }
};

// Driver constants of a buffer texture unit: the VTX fetch has no DST_SEL in its resource, so the components are
// picked by masks (result c = OR over k of fetched k & kMaskK.c, | kOr.c) for format defaults and the view swizzle
enum BufferRow : uint32_t { kBufMaskX, kBufMaskY, kBufMaskZ, kBufMaskW, kBufOr, kBufSize, kBufferRows };

// SEMANTIC of a VS output / FS input; 0 for those not passed as parameters
uint8_t spi_semantic(gpu::shader::Sem sem, uint8_t index);

// m (vertex or fragment shader, validated) into p, which is finished; nullptr or what is not supported
const char* compile(const gpu::shader::Module& m, const CompileOptions& o, isa::Program& p, ShaderInfo& info);

} // namespace fb::r600
