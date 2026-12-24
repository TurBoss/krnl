// PowerVR Rogue BXE-4-32 PDS wrapper program builders
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/pvr-rogue/pds.h"
#include "drivers/pvr-rogue/target.h"

namespace pvr::rogue::pds {

Program vertex_passthrough(uint32_t usc_offset, uint64_t vbuf_va, uint32_t dwords, uint32_t stride_dwords) {
    Program p{};
    if (!stride_dwords) stride_dwords = dwords;
    p.data[0] = usc_offset;
    p.data[1] = 0u;
    p.data[2] = stride_dwords * 4u;
    p.data[3] = 0u;
    p.data[4] = static_cast<uint32_t>(vbuf_va);
    p.data[5] = static_cast<uint32_t>(vbuf_va >> 32u);
    p.data[6] = 0x80000000u | (dwords & 0xfffu);
    p.data[7] = 0u;
    p.data_words = 8u;
    p.code[0] = 0xe0080083u;
    p.code[1] = 0xfc000002u;
    p.code[2] = 0xd3000000u;
    p.code_words = 3u;
    return p;
}

Program pixel_kick(uint32_t usc_offset, uint32_t temps) {
    Program p{};
    p.data[0] = usc_offset;
    p.data[1] = temps ? ((((temps + 3u) / 4u) & 0x7fu) << 3u) : 0u;
    p.data_words = 8u;
    p.code[0] = 0xf4000002u;
    p.code_words = 1u;
    return p;
}

Program pixel_event(uint32_t eot_usc_offset, uint64_t target_va) {
    return pixel_event_mrt(eot_usc_offset, &target_va, 1u);
}

Program pixel_event_mrt(uint32_t eot_usc_offset, const uint64_t* target_vas, uint32_t num_targets) {
    Program p{};
    if (!target_vas || num_targets == 0u) return p;
    if (num_targets > 4u) num_targets = 4u;
    p.data[0] = eot_usc_offset;
    p.data[1] = 0x00000008u; // temps = 4 (one block of four)
    for (uint32_t i = 0; i < num_targets; ++i) {
        p.data[2u + 2u * i] = pbe_state_word0(target_vas[i]);
        p.data[3u + 2u * i] = pbe_state_word1(target_vas[i]);
    }
    const uint32_t dwords = 2u * num_targets;
    p.data[2u + dwords] = 0x90000000u | (dwords & 0xfffu);
    p.data_words = ((3u + dwords + 3u) & ~3u);
    p.code[0] = 0xf0040101u;
    p.code[1] = 0xf4000002u;
    p.code_words = 2u;
    return p;
}

Program coeff_flat_vec4() {
    Program p{};
    p.data[0] = 0x000c0000u; // one flat 4D iterator
    p.data[1] = 0x80000000u; // issue enable
    p.data_words = 4u;
    p.code[0] = 0xf4000004u;
    p.code_words = 1u;
    return p;
}

Program coeff_perspective_vec4() {
    Program p{};
    p.data[0] = 0x03000000u; // W iterator: 1D, offset 0 (varying output4 = inv_w)
    p.data[1] = 0x00000000u;
    p.data[2] = 0x030d0202u; // varying: Gouraud, perspective, 4D, offset +1 dword
    p.data[3] = 0x80400000u; // issue enable, destination 1
    p.data_words = 4u;
    p.code[0] = 0xf0000004u;
    p.code[1] = 0xf4000104u;
    p.code_words = 2u;
    return p;
}

Program coeff_noperspective_vec4(uint32_t f16_off) {
    // BXE Gouraud non-perspective 4D varying iterator (no W iterator):
    // descriptor 0x030c0000: shademodel=GOURAUD, size=4D, f32_offset=0
    // (validated on hardware with the special-object vertex output layout).
    Program p{};
    p.data[0] = 0x030c0000u | (f16_off & 0xffu);
    p.data[1] = 0x80000000u; // issue enable, destination 0
    p.data_words = 4u;
    p.code[0] = 0xf4000004u;
    p.code_words = 1u;
    return p;
}

Program texture_state_data(uint64_t state_va, uint32_t num_units) {
    if (num_units == 0u) num_units = 1u;
    if (num_units > 8u) num_units = 8u;
    return shared_state_data(state_va, num_units * 8u);
}

Program shared_state_data(uint64_t state_va, uint32_t dwords) {
    Program p{};
    p.data[0] = static_cast<uint32_t>(state_va);
    p.data[1] = static_cast<uint32_t>(state_va >> 32u);
    p.data[2] = 0x90000000u | (dwords & 0xfffu); // DOUTD: 8 dwords/unit into common store, last
    p.data[3] = 0u;
    p.data_words = 4u;
    return p;
}

Program texture_unitex_code() {
    Program p{};
    p.code[0] = 0xf4020000u;
    p.code[1] = 0xd3000000u;
    p.code_words = 2u;
    return p;
}

Program compute_kick(uint32_t usc_offset, uint32_t temps, uint32_t coeffs) {
    Program p{};
    p.data[0] = usc_offset;
    const uint32_t temp_blocks = temps ? (((temps + 3u) / 4u) & 0x7fu) : 0u;
    const uint32_t coeff_blocks = coeffs ? (((coeffs + 3u) / 4u) & 0x7fu) : 0u;
    p.data[1] = (temp_blocks << 3u) | (coeff_blocks << 10u);
    p.data_words = 4u;
    p.code[0] = 0xf4000002u; // DOUTU + HALT
    p.code_words = 1u;
    return p;
}

Program compute_shared_update(uint64_t shared_va, uint32_t dwords) {
    Program p{};
    if (dwords == 0u) return p;
    if (dwords > 256u) dwords = 256u;
    p.data[0] = static_cast<uint32_t>(shared_va);
    p.data[1] = static_cast<uint32_t>(shared_va >> 32u);
    p.data[2] = 0x90000000u | (dwords & 0xfffu);
    p.data[3] = 0u;
    p.data_words = 4u;
    p.code[0] = 0xf4020000u; // DOUTD + HALT
    p.code[1] = 0xd3000000u;
    p.code_words = 2u;
    return p;
}

Program vertex_attrib_fetch(uint32_t usc_offset, const VertexAttr* attrs,
                            uint32_t nattrs, uint32_t temps) {
    Program p{};
    if (!attrs || nattrs == 0u) return p;
    if (nattrs > 4u) nattrs = 4u;
    // Data words 0..1: DOUTU task descriptor (USC offset + temp blocks).
    p.data[0] = usc_offset;
    const uint32_t temp_blocks = temps ? (((temps + 3u) / 4u) & 0x7fu) : 0u;
    p.data[1] = temp_blocks << 3u;
    uint32_t dw = 2u;
    uint32_t cw = 0u;
    for (uint32_t i = 0; i < nattrs && dw + 4u <= Program::kMaxDataWords && cw + 4u <= Program::kMaxCodeWords; ++i) {
        const VertexAttr& a = attrs[i];
        const uint64_t va = a.vb_va + a.offset;
        const uint32_t stride_slot = dw;
        p.data[dw++] = a.stride;
        p.data[dw++] = static_cast<uint32_t>(va);
        p.data[dw++] = static_cast<uint32_t>(va >> 32u);
        p.data[dw++] = 0x80000000u | ((a.dst_vi & 0xffu) << 16u) | (a.dwords & 0x3fu);
        // MAD(idx, stride, base) + DOUTD
        p.code[cw++] = 0xe0080083u | ((stride_slot & 0x3fu) << 8u);
        p.code[cw++] = 0xf0000000u | ((stride_slot + 1u) & 0x3fu);
    }
    p.code[cw++] = 0xfc000002u; // DOUTU + HALT
    p.code[cw++] = 0xd3000000u;
    while (dw & 3u) p.data[dw++] = 0u;
    p.data_words = dw;
    p.code_words = cw;
    return p;
}

Program stream_out_program(uint64_t so_va, uint32_t max_bytes, uint32_t stride_dwords) {
    Program p{};
    if (!so_va || max_bytes == 0u || stride_dwords == 0u) return p;
    p.data[0] = static_cast<uint32_t>(so_va);
    p.data[1] = static_cast<uint32_t>(so_va >> 32u);
    p.data[2] = max_bytes;
    p.data[3] = stride_dwords;
    p.data_words = 4u;
    // ST + HALT for VCE stream-out buffer descriptor update.
    p.code[0] = 0xf0080000u;
    p.code[1] = 0xd3000000u;
    p.code_words = 2u;
    return p;
}

Program coeff_program(uint32_t ninputs, bool perspective, uint32_t np_mask) {
    Program p{};
    if (ninputs == 0u || ninputs > 4u) return p;
    uint32_t desc[5]{}, dest[5]{};
    uint32_t niter = 0;
    if (perspective) {
        desc[niter] = 0x03000000u; // W iterator: 1D Gouraud non-perspective
        dest[niter] = 0u;
        ++niter;
    }
    for (uint32_t j = 0; j < ninputs; ++j) {
        const uint32_t off = perspective ? (2u + 8u * j) : (8u * j);
        if (perspective) {
            // DOUTI perspective bit 16 per iterator (Mesa csbgen/rogue/pds.xml:224)
            desc[niter] = ((np_mask >> j & 1u) ? 0x030c0000u : 0x030d0000u) | ((off & 0xffu) << 8u) | (off & 0xffu);
            dest[niter] = 1u + 4u * j;
        } else {
            desc[niter] = 0x030c0000u | ((off & 0xffu) << 8u) | (off & 0xffu);
            dest[niter] = 4u * j;
        }
        ++niter;
    }
    for (uint32_t i = 0; i < niter; ++i) {
        p.data[2u * i] = desc[i];
        p.data[2u * i + 1u] = ((dest[i] & 0xffu) << 22u) |
                              (i + 1u == niter ? 0x80000000u : 0u);
    }
    p.data_words = ((2u * niter + 3u) & ~3u);
    for (uint32_t i = 0; i < niter; ++i)
        p.code[i] = 0xF0000004u | ((i & 0x7fu) << 8u) |
                    (i + 1u == niter ? 0x04000000u : 0u);
    p.code_words = niter;
    return p;
}

} // namespace pvr::rogue::pds
