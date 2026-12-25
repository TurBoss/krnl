// PowerVR Rogue BXE-4-32 PDS wrapper program builders
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// The byte layouts match the Mesa 22.1.3 pvr_pds.c generators and the vendor
// BXE-4-32 captures in tri_capture.cc.

#pragma once

#include "core/vec.h"
#include <stdint.h>

namespace pvr::rogue::pds {

// Data and code segments; empty when the operands do not fit the instruction fields
struct Program {
    gpu::Vec<uint32_t> data, code;
    uint32_t data_words() const { return static_cast<uint32_t>(data.size()); }
    uint32_t code_words() const { return static_cast<uint32_t>(code.size()); }
    bool empty() const { return data.empty() && code.empty(); }
};

// Vertex pass-through program fetching one stream of `dwords_per_vertex`
// dwords per vertex at `vertex_buffer_va`, launching `usc_offset`.
Program vertex_passthrough(uint32_t usc_offset, uint64_t vertex_buffer_va,
                           uint32_t dwords_per_vertex, uint32_t stride_dwords = 0);

// Pixel shader kick program launching `usc_offset` with `temps` USC temps.
Program pixel_kick(uint32_t usc_offset, uint32_t temps);

// Pixel event/EOT program with one emit pair carrying PBE_STATE_WORD0/1 for
// the target address `target_va`.
Program pixel_event(uint32_t eot_usc_offset, uint64_t target_va);

// Multi-target pixel event/EOT program carrying one PBE_STATE_WORD0/1
// pair per active color attachment.
// word1: PBE state word 1 per target (default: U8U8U8U8 at source position 0)
Program pixel_event_mrt(uint32_t eot_usc_offset, const uint64_t* target_vas, uint32_t num_targets,
                        const uint32_t* word1 = nullptr);

// Coefficient loading program for one 4D flat varying iterator (captured
// vendor fixture).
Program coeff_flat_vec4();

// Coefficient loading program for perspective-correct W + vec4 varying used by
// the fragment shaders (Mesa layout: coefficients cf4,cf8,cf12,cf16 + cf0 W).
Program coeff_perspective_vec4();

// Coefficient loading program for a single 4D Gouraud non-perspective varying
// iterator (screen-space linear interpolation, no W iterator).
Program coeff_noperspective_vec4(uint32_t f16_off = 0u);

// Coefficient loading program for 1..4 vec4 varying iterators, optionally with
// the leading 1D W iterator for perspective-correct interpolation.
// np_mask: inputs of a perspective draw iterated without perspective
Program coeff_program(uint32_t ninputs, bool perspective, uint32_t np_mask = 0);

// Texture-state PDS data block: DOUTD fetch of 8 dwords per sampler unit
// (image + sampler state) at `state_va` into common store.
Program texture_state_data(uint64_t state_va, uint32_t num_units = 2u);
// The same DOUTD for `dwords` consecutive shared dwords
Program shared_state_data(uint64_t state_va, uint32_t dwords);

// 8-byte static PDS UniTex code (DOUTD both words then HALT).
Program texture_unitex_code();

// Compute shader kick program (DOUTU) launching a CDM USC kernel.
Program compute_kick(uint32_t usc_offset, uint32_t temps, uint32_t coeffs = 0u);

// Compute shared-register DMA upload program (DOUTD) for uniform/SSBO descriptors.
Program compute_shared_update(uint64_t shared_va, uint32_t dwords);

// Multi-attribute VDM vertex fetch PDS program (one MAD + DOUTD per stream) and
// VCE transform-feedback stream-out PDS program.
struct VertexAttr {
    uint64_t vb_va = 0;
    uint32_t stride = 0;   // bytes
    uint32_t offset = 0;   // bytes into vertex
    uint32_t dwords = 4u;  // 1..4 32-bit components
    uint32_t dst_vi = 0u;  // destination vertex-input register
    uint32_t divisor = 0u; // 0 = per-vertex, >0 = per-instance
};

Program vertex_attrib_fetch(uint32_t usc_offset, const VertexAttr* attrs,
                            uint32_t nattrs, uint32_t temps);
Program stream_out_program(uint64_t so_va, uint32_t max_bytes, uint32_t stride_dwords);

} // namespace pvr::rogue::pds
