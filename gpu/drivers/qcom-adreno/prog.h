// Adreno 7xx graphics program state: vertex and fragment stages and the varyings between them
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

#include "drivers/qcom-adreno/chip.h"
#include "drivers/qcom-adreno/cs.h"
#include "drivers/qcom-adreno/pm4.h"

namespace fb::adreno::prog {

constexpr uint8_t kNoReg = 0xfc; // r63.x: not used
constexpr uint16_t kHalfReg = 0x100;
constexpr uint32_t kMaxOutputs = 32;    // SP_VS_OUTPUT: 16 registers of two
constexpr uint32_t kMaxLocations = 128; // component locations of VPC_VARYING_LM_TRANSFER_CNTL

// One varying: slot is the location both stages agree on, mask its components
struct VsOutput {
    uint8_t slot = 0, reg = kNoReg, mask = 0;
};

struct Vs {
    cs::Program prog; // the compute-only fields are ignored
    const VsOutput* outputs = nullptr;
    uint32_t noutputs = 0;
    uint8_t position = kNoReg, point_size = kNoReg, layer = kNoReg, viewport = kNoReg;
    uint8_t clip0 = kNoReg, clip1 = kNoReg; // gl_ClipDistance[0..3], [4..7]
    uint8_t clip_mask = 0, cull_mask = 0;   // distances written, as clip and as cull distances
    uint8_t vertex_id = kNoReg, instance_id = kNoReg;
};

// loc: first component location the shader reads the input from (bary.f / ldlv)
struct FsInput {
    uint8_t slot = 0, loc = 0, mask = 0;
    bool flat = false;
    bool point_coord = false; // gl_PointCoord, replaced by the point sprite coordinate
};

struct Fs {
    cs::Program prog;
    const FsInput* inputs = nullptr;
    uint32_t ninputs = 0;
    uint32_t total_in = 0; // component locations read
    // Barycentrics (two registers each, center_rhw one) and system values
    uint8_t ij_persp_pixel = kNoReg, ij_linear_pixel = kNoReg, ij_persp_centroid = kNoReg,
            ij_linear_centroid = kNoReg, ij_persp_sample = kNoReg, ij_linear_sample = kNoReg,
            ij_center_rhw = kNoReg;
    uint8_t frag_coord = kNoReg; // xy, and zw two registers above
    uint8_t coord_mask = 0;      // gl_FragCoord components read
    uint8_t front_face = kNoReg, sample_id = kNoReg, sample_mask_in = kNoReg;
    bool sample_shading = false, full_quad = false, pixlod = false, reads_primid = false;
    // Outputs: colour per render target with kHalfReg for half registers
    uint16_t color[8] = {kNoReg, kNoReg, kNoReg, kNoReg, kNoReg, kNoReg, kNoReg, kNoReg};
    uint8_t depth = kNoReg, sample_mask = kNoReg, stencil_ref = kNoReg;
    bool dual_src = false;
};

struct Options {
    uint8_t clip_planes = 0; // enabled user clip planes of clip_mask
    uint8_t targets = 0;     // bound colour attachments, bit per render target
    uint32_t samples = 1;
    bool discard = false;      // rasterizer discard
    bool point_sprite = false; // replaces point_coord inputs
    bool sprite_lower_left = false;
};

// Writes both stages and their linkage; false for what the hardware cannot link
bool emit(pm4::Writer& o, const ChipInfo& chip, const Vs& vs, const Fs& fs, const Options& opt);

} // namespace fb::adreno::prog
