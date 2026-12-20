// Juniper VLIW5 shaders for a pretransformed, solid-colour primitive.
// Encoding reference: xf86-video-ati Evergreen shader and register definitions.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "abi/endian.h"

namespace fb::juniper {

// One 256-byte block each for VS, PS, vertex data and PS constants.
// Invalidate the shader and vertex caches before issuing the draw.
template<class Cmd>
inline void triangle_shaders(Cmd& c, volatile uint32_t* cpu, uint64_t gpu) {
    constexpr uint32_t barrier = 1u << 31, end = 1u << 21, done = 0x54u << 22;
    constexpr uint32_t xyzw = (1u << 3) | (2u << 6) | (3u << 9);
    constexpr uint32_t vs[] = {
        4, barrier | (2u << 22),                         // VC clause at qword 4
        60 | (1u << 13) | (1u << 15), barrier | done | xyzw, // POS0 = R1
        2u << 13, done | end | xyzw,                     // mandatory PARAM0 = R0
        0, 0,
        15u << 26,                                       // fetch 16 bytes using R0.x
        1 | (xyzw << 9) | (35u << 22) | (2u << 28) | (1u << 30), // R1 = float4
        1u << 19, 0,                                     // mega fetch
    };
    constexpr uint32_t ps[] = {
        (1u << 30) | 2, barrier | (8u << 26) | (3u << 18), // ALU, lock KC0, four slots
        1u << 30, barrier | done | end | xyzw,             // MRT0 = R0
    };
    for (unsigned i = 0; i < sizeof(vs) / 4; ++i) cpu[i] = abi::cpu_to_le32(vs[i]);
    for (unsigned i = 0; i < sizeof(ps) / 4; ++i) cpu[64 + i] = abi::cpu_to_le32(ps[i]);
    for (unsigned i = 0; i < 4; ++i) {
        // MOV R0.channel, KC0[0].channel. The fourth slot ends the group.
        cpu[68 + 2 * i] = abi::cpu_to_le32(128 | (i << 10) | (i == 3 ? 1u << 31 : 0));
        cpu[69 + 2 * i] = abi::cpu_to_le32((1u << 4) | (0x19u << 7) | (i << 29));
    }
    constexpr uint32_t lo = 0x41000000, hi = 0x42600000; // 8, 56
    constexpr uint32_t half = 0x3f000000, one = 0x3f800000;
    constexpr uint32_t vertices[] = {lo, lo, half, one, hi, lo, half, one, lo, hi, half, one};
    for (unsigned i = 0; i < 12; ++i) cpu[128 + i] = abi::cpu_to_le32(vertices[i]);
    for (unsigned i = 0; i < 4; ++i) cpu[192 + i] = abi::cpu_to_le32(i == 1 ? 0 : one);

    c.set(0x2885c, uint32_t(gpu >> 8));          // SQ_PGM_START_VS
    c.set(0x28860, 2);                           // two VS GPRs
    c.set(0x28864, 0);
    c.set(0x28840, uint32_t((gpu + 256) >> 8));  // SQ_PGM_START_PS
    c.set(0x28844, 1);                           // one PS GPR
    c.set(0x28848, 0);
    c.set(0x2884c, 2);                           // one colour export
    c.set(0x28140, 1);                           // one 256-byte constant block
    c.set(0x28940, uint32_t((gpu + 768) >> 8));
    c.set(0x2861c, 0x100);                       // SPI_VS_OUT_ID_0
    c.set(0x28644, 0x100);                       // SPI_PS_INPUT_CNTL_0
    c.set(0x286c4, 0);                           // one parameter export
    c.set(0x286cc, 1u << 29);                    // linear gradients, no interpolators
    c.set(0x286d0, 0);
    c.set(0x286d4, 0);
    c.set(0x286d8, 0);
    c.set(0x286dc, 0);
    c.set(0x286e0, 1u << 20);                    // SPI_BARYC_CNTL
    c.set(0x286e4, 0);

    const uint64_t vb = gpu + 512;
    const uint32_t resource[] = {
        uint32_t(vb), sizeof(vertices) - 1, uint32_t(vb >> 32) | (16u << 8),
        xyzw << 3, 0, 0, 0, 3u << 30,
    };
    c.resource(176, resource); // VS buffer 0 follows 176 PS resources
}

} // namespace fb::juniper
