// Juniper 3D engine bring-up.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "cp.h"
#include "shaders.h"
#include "state.h"

namespace fb::juniper {

inline void begin_draw(Commands& c) {
    c.packet(0x28, 2); // CONTEXT_CONTROL
    c.emit(0x80000000);
    c.emit(0x80000000);
    c.sync(0x09900000); // SH, VC, TC, full cache
}

inline void draw_list(Commands& c, uint32_t vertices, uint32_t primitive = 4, bool writeback = true) {
    c.set(0x8958, primitive); // VGT_PRIMITIVE_TYPE: triangle list
    c.packet(kPm4IndexType, 1);
    c.emit(0);
    c.packet(kPm4NumInstances, 1);
    c.emit(1);
    c.packet(kPm4DrawIndexAuto, 2);
    c.emit(vertices);
    c.emit(2);
    if (writeback) c.sync(0x06004040); // CB0 and DB writeback
}

inline bool triangle_test(Device& d) {
    auto* pixels = d.queue + kTarget / 4;
    for (unsigned i = 0; i < 4096; ++i) pixels[i] = 0;
    Commands c{d};
    begin_draw(c);
    triangle_state(c, address(d, kTarget));
    triangle_shaders(c, d.queue + kPrograms / 4, address(d, kPrograms));
    draw_list(c, 3);
    if (!c.finish()) return false;
    d.covered = d.errors = 0;
    d.sample = abi::le32_to_cpu(pixels[16 * 64 + 16]);
    for (unsigned y = 0; y < 64; ++y) {
        for (unsigned x = 0; x < 64; ++x) {
            const uint32_t value = abi::le32_to_cpu(pixels[y * 64 + x]);
            if (value) ++d.covered;
            const bool inside = x >= 8 && y >= 8 && x + y < 63;
            if (value != (inside ? 0xffff00ffu : 0u)) ++d.errors;
        }
    }
    d.graphics = d.errors ? "mismatch" : "triangle";
    d.tested = !d.errors;
    return d.tested;
}

} // namespace fb::juniper
