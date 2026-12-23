// Surface layouts as Mesa's isl chooses them on DG1: the reference for native_layout() and native_pos()
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <stdlib.h>
#include "dev/intel_device_info.h"
#include "isl/isl.h"

static struct isl_surf surf;
static struct isl_device dev;

// kind: 0 colour, 1 depth, 2 stencil. out: pitch, rows between slices, halign, valign, tiled; returns the size, 0: not possible
uint64_t isl_ref_init(int kind, int bytes, int compressed, int dim, uint32_t w, uint32_t h, uint32_t d, uint32_t levels, uint32_t layers, uint32_t out[5]) {
    static struct intel_device_info info;
    static int ready;
    if (!ready) {
        if (!intel_get_device_info_from_pci_id(0x4905, &info)) return 0;
        isl_device_init(&dev, &info, false);
        ready = 1;
    }
    enum isl_format f = compressed ? (bytes == 8 ? ISL_FORMAT_BC1_UNORM : ISL_FORMAT_BC3_UNORM)
                      : kind == 1  ? (bytes == 2 ? ISL_FORMAT_R16_UNORM : ISL_FORMAT_R32_FLOAT)
                      : bytes == 1 ? ISL_FORMAT_R8_UINT
                      : bytes == 2 ? ISL_FORMAT_R16_UINT
                      : bytes == 4 ? ISL_FORMAT_R32_UINT
                      : bytes == 8 ? ISL_FORMAT_R32G32_UINT
                                   : ISL_FORMAT_R32G32B32A32_UINT;
    const isl_surf_usage_flags_t use = ISL_SURF_USAGE_TEXTURE_BIT | ISL_SURF_USAGE_DISABLE_AUX_BIT |
        (kind == 1 ? ISL_SURF_USAGE_DEPTH_BIT : kind == 2 ? ISL_SURF_USAGE_STENCIL_BIT : compressed ? 0 : ISL_SURF_USAGE_RENDER_TARGET_BIT);
    const struct isl_surf_init_info info_in = {.dim = dim == 1 ? ISL_SURF_DIM_1D : dim == 3 ? ISL_SURF_DIM_3D : ISL_SURF_DIM_2D, .format = f, .width = w,
                       .height = h, .depth = d, .levels = levels, .array_len = layers, .samples = 1, .usage = use,
                       .tiling_flags = dim == 1 && kind == 0 ? ISL_TILING_LINEAR_BIT : ISL_TILING_Y0_BIT};
    if (!isl_surf_init_s(&dev, &surf, &info_in)) return 0;
    const struct isl_extent3d a = isl_surf_get_image_alignment_el(&surf);
    out[0] = surf.row_pitch_B, out[1] = surf.array_pitch_el_rows, out[2] = a.w, out[3] = a.h, out[4] = surf.tiling == ISL_TILING_Y0;
    return surf.size_B;
}

void isl_ref_pos(uint32_t level, uint32_t layer, uint32_t z, uint32_t* x, uint32_t* y) {
    uint32_t zo, ao;
    isl_surf_get_image_offset_el(&surf, level, layer, z, x, y, &zo, &ao);
    if (zo || ao) abort();
}

// The hierarchical depth buffer of the last depth surface. out: pitch, pixel rows between slices (elements have 4)
uint64_t isl_ref_hiz(uint32_t out[2]) {
    struct isl_surf hiz;
    if (!isl_surf_get_hiz_surf(&dev, &surf, &hiz)) return 0;
    out[0] = hiz.row_pitch_B, out[1] = hiz.array_pitch_el_rows * 4;
    return hiz.size_B;
}
