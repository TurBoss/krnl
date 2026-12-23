// Broadcom V3D draws: shader variants, uniform streams, vertex records and draw packets
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/bcm-v3d/compiler.h"
#include "drivers/bcm-v3d/mem.h"
#include "drivers/fb_drv.h"

namespace fb::v3d {

// One compiled form of a shader for a key
struct Variant {
    bool coord = false;
    FsKey fs;                        // fragment shaders
    gpu::Vec<VaryingSlot> varyings;  // vertex shaders: the inputs of the fragment variant they feed
    uint32_t swap_rb = 0;
    uint8_t tex16 = 0;
    bool point_size = false;
    uint8_t attr_size[kMaxVsAttribs] = {};
    uint16_t attr_int = 0;
    Program prog;
    Bo code;
};

struct ShaderObj {
    gpu::shader::Stage stage = gpu::shader::Stage::kVertex;
    gpu::Vec<Variant*> variants;
};

// VCM cache size of a vertex or coordinate shader, 0 if its VPM segments do not fit twice (Mesa vir.c)
inline uint32_t vcm_cache_size(uint32_t vpm_bytes, uint32_t in_sectors, uint32_t out_sectors) {
    const uint32_t sectors = vpm_bytes / (16u * 4u * 8u); // 8 rows of 16 lanes
    const uint32_t half = sectors / 2;
    if (!out_sectors || in_sectors >= half) return 0;
    const uint32_t batches = (half - in_sectors) / out_sectors;
    if (batches < 2) return 0;
    return batches - 1 < 2 ? 2 : batches - 1 > 4 ? 4 : batches - 1;
}

void attach_draw(FbDev& fb);

} // namespace fb::v3d
