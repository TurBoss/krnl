// PowerVR Rogue BXE-4-32 PDS wrapper program builders
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/pvr-rogue/pds.h"
#include "drivers/pvr-rogue/target.h"

namespace pvr::rogue::pds {

namespace {

// Appends words; a failed allocation empties the program
template <class... W> void put(gpu::Vec<uint32_t>& v, W... w) {
    ((void)v.push(static_cast<uint32_t>(w)), ...);
}
Program finish(Program& p, uint32_t data_align = 1u) {
    while (p.data.size() % data_align) (void)p.data.push(0u);
    if (p.data.failed() || p.code.failed()) return {};
    return static_cast<Program&&>(p);
}

} // namespace

Program vertex_passthrough(uint32_t usc_offset, uint64_t vbuf_va, uint32_t dwords, uint32_t stride_dwords) {
    Program p{};
    if (!stride_dwords) stride_dwords = dwords;
    put(p.data, usc_offset, 0u, stride_dwords * 4u, 0u, static_cast<uint32_t>(vbuf_va),
                 static_cast<uint32_t>(vbuf_va >> 32u), 0x80000000u | (dwords & 0xfffu), 0u);
    put(p.code, 0xe0080083u, 0xfc000002u, 0xd3000000u);
    return finish(p);
}

Program pixel_kick(uint32_t usc_offset, uint32_t temps) {
    Program p{};
    put(p.data, usc_offset, temps ? ((((temps + 3u) / 4u) & 0x7fu) << 3u) : 0u);
    put(p.code, 0xf4000002u);
    return finish(p, 8u);
}

Program pixel_event(uint32_t eot_usc_offset, uint64_t target_va) {
    return pixel_event_mrt(eot_usc_offset, &target_va, 1u);
}

Program pixel_event_mrt(uint32_t eot_usc_offset, const uint64_t* target_vas, uint32_t num_targets, const uint32_t* word1) {
    Program p{};
    const uint32_t dwords = 2u * num_targets;
    if (!target_vas || num_targets == 0u || dwords > 0xfffu) return p;
    put(p.data, eot_usc_offset, 0x00000008u); // temps = 4 (one block of four)
    for (uint32_t i = 0; i < num_targets; ++i)
        put(p.data, pbe_state_word0(target_vas[i]), word1 ? word1[i] : pbe_state_word1(target_vas[i]));
    put(p.data, 0x90000000u | dwords);
    put(p.code, 0xf0040101u, 0xf4000002u);
    return finish(p, 4u);
}

Program coeff_flat_vec4() {
    Program p{};
    put(p.data, 0x000c0000u, 0x80000000u); // one flat 4D iterator, issue enable
    put(p.code, 0xf4000004u);
    return finish(p, 4u);
}

Program coeff_perspective_vec4() {
    Program p{};
    // W iterator: 1D, offset 0 (varying output4 = inv_w); varying: Gouraud, perspective, 4D, offset +1 dword, dest 1
    put(p.data, 0x03000000u, 0x00000000u, 0x030d0202u, 0x80400000u);
    put(p.code, 0xf0000004u, 0xf4000104u);
    return finish(p, 4u);
}

Program coeff_noperspective_vec4(uint32_t f16_off) {
    // BXE Gouraud non-perspective 4D varying iterator (no W iterator):
    // descriptor 0x030c0000: shademodel=GOURAUD, size=4D, f32_offset=0
    // (validated on hardware with the special-object vertex output layout).
    Program p{};
    put(p.data, 0x030c0000u | (f16_off & 0xffu), 0x80000000u);
    put(p.code, 0xf4000004u);
    return finish(p, 4u);
}

Program texture_state_data(uint64_t state_va, uint32_t num_units) {
    if (num_units == 0u) num_units = 1u;
    return shared_state_data(state_va, num_units * 8u);
}

Program shared_state_data(uint64_t state_va, uint32_t dwords) {
    Program p{};
    if (dwords > 0xfffu) return p;
    // DOUTD of the dwords into the common store, last
    put(p.data, static_cast<uint32_t>(state_va), static_cast<uint32_t>(state_va >> 32u), 0x90000000u | dwords, 0u);
    return finish(p);
}

Program texture_unitex_code() {
    Program p{};
    put(p.code, 0xf4020000u, 0xd3000000u);
    return finish(p);
}

Program compute_kick(uint32_t usc_offset, uint32_t temps, uint32_t coeffs) {
    Program p{};
    const uint32_t temp_blocks = temps ? (((temps + 3u) / 4u) & 0x7fu) : 0u;
    const uint32_t coeff_blocks = coeffs ? (((coeffs + 3u) / 4u) & 0x7fu) : 0u;
    put(p.data, usc_offset, (temp_blocks << 3u) | (coeff_blocks << 10u));
    put(p.code, 0xf4000002u); // DOUTU + HALT
    return finish(p, 4u);
}

Program compute_shared_update(uint64_t shared_va, uint32_t dwords) {
    Program p{};
    if (dwords == 0u || dwords > 256u) return p;
    put(p.data, static_cast<uint32_t>(shared_va), static_cast<uint32_t>(shared_va >> 32u), 0x90000000u | dwords, 0u);
    put(p.code, 0xf4020000u, 0xd3000000u); // DOUTD + HALT
    return finish(p);
}

Program vertex_attrib_fetch(uint32_t usc_offset, const VertexAttr* attrs,
                            uint32_t nattrs, uint32_t temps) {
    Program p{};
    if (!attrs || nattrs == 0u) return p;
    // Data words 0..1: DOUTU task descriptor (USC offset + temp blocks).
    const uint32_t temp_blocks = temps ? (((temps + 3u) / 4u) & 0x7fu) : 0u;
    put(p.data, usc_offset, temp_blocks << 3u);
    for (uint32_t i = 0; i < nattrs; ++i) {
        const VertexAttr& a = attrs[i];
        const uint64_t va = a.vb_va + a.offset;
        const uint32_t stride_slot = p.data_words();
        // The MAD and DOUTD address data words in 6-bit operands
        if (stride_slot + 1u > 0x3fu || a.dst_vi > 0xffu || a.dwords > 0x3fu) return {};
        put(p.data, a.stride, static_cast<uint32_t>(va), static_cast<uint32_t>(va >> 32u),
                     0x80000000u | (a.dst_vi << 16u) | a.dwords);
        // MAD(idx, stride, base) + DOUTD
        put(p.code, 0xe0080083u | (stride_slot << 8u), 0xf0000000u | (stride_slot + 1u));
    }
    put(p.code, 0xfc000002u, 0xd3000000u); // DOUTU + HALT
    return finish(p, 4u);
}

Program stream_out_program(uint64_t so_va, uint32_t max_bytes, uint32_t stride_dwords) {
    Program p{};
    if (!so_va || max_bytes == 0u || stride_dwords == 0u) return p;
    put(p.data, static_cast<uint32_t>(so_va), static_cast<uint32_t>(so_va >> 32u), max_bytes, stride_dwords);
    // ST + HALT for VCE stream-out buffer descriptor update.
    put(p.code, 0xf0080000u, 0xd3000000u);
    return finish(p);
}

Program coeff_program(uint32_t ninputs, bool perspective, uint32_t np_mask) {
    Program p{};
    if (ninputs == 0u) return p;
    const uint32_t niter = ninputs + (perspective ? 1u : 0u);
    // Iterator offsets and destinations are 8-bit fields
    if ((perspective ? 2u : 0u) + 8u * (ninputs - 1u) > 0xffu || 4u * ninputs > 0xffu) return p;
    for (uint32_t i = 0; i < niter; ++i) {
        uint32_t desc = 0x03000000u, dest = 0u; // W iterator: 1D Gouraud non-perspective
        if (!perspective || i) {
            const uint32_t j = perspective ? i - 1u : i;
            const uint32_t off = perspective ? (2u + 8u * j) : (8u * j);
            // DOUTI perspective bit 16 per iterator (Mesa csbgen/rogue/pds.xml:224)
            desc = (perspective && !(np_mask >> j & 1u) ? 0x030d0000u : 0x030c0000u) | (off << 8u) | off;
            dest = perspective ? 1u + 4u * j : 4u * j;
        }
        put(p.data, desc, (dest << 22u) | (i + 1u == niter ? 0x80000000u : 0u));
        put(p.code, 0xF0000004u | ((i & 0x7fu) << 8u) | (i + 1u == niter ? 0x04000000u : 0u));
    }
    return finish(p, 4u);
}

} // namespace pvr::rogue::pds
