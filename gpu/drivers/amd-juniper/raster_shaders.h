// Evergreen VLIW5 pixel input interpolation.
// Encoding references: xf86-video-ati evergreen_shader.h and Mesa r600/sfn.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "abi/endian.h"

namespace fb::juniper {

// Both interpolation instructions occupy all four vector slots. Write ZW
// first so that R0.xy retains the barycentric coordinates through the XY group.
inline void interpolate_pair(volatile uint32_t* code, bool zw, unsigned param, unsigned dst) {
    for (unsigned i = 0; i < 4; ++i) {
        const uint32_t coord = (i & 1) ? 0 : 1u << 10; // R0.y, R0.x
        const uint32_t source = coord | ((448 + param) << 13) | (i << 23);
        const uint32_t write = (i >= 2) == zw ? 1u << 4 : 0;
        const uint32_t op = (zw ? 0xd7u : 0xd6u) << 7; // INTERP_ZW / INTERP_XY
        code[2 * i] = abi::cpu_to_le32(source | (i == 3 ? 1u << 31 : 0));
        code[2 * i + 1] = abi::cpu_to_le32(write | op | (5u << 18) | (dst << 21) | (i << 29));
    }
}

} // namespace fb::juniper
