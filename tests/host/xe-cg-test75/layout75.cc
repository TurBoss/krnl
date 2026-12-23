// Native layouts of Haswell and Sandy Bridge for cs_test.cc, whose other code is that of intel-xe
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#define INTEL_GEN6
#include "drivers/intel-gen6/layout.cc"
#include "layout75.h"

namespace fb::gen6 {
const HwCaps& hw_caps(const Device& d) { // of render_gen.cc, what layouts depend on
    static constexpr HwCaps kCaps[2] = {{.native_layout = true}, {.max_pitch = 1u << 17, .max_tiled_bytes = 8, .native_layout = true}};
    return kCaps[d.snb()];
}
} // namespace fb::gen6

static fb::gen6::TexLayout layout(const fb::gen6::Device& d, const gpu::pipe::Texture& t) {
    return fb::gen6::native_layout(d, t, fb::gen6::ShadowKind::kColor, gpu::pipe::fmt_info(t.fmt).bytes);
}
static const fb::gen6::Device& device(bool snb) {
    static constexpr fb::gen6::Chip kChips[2] = {{.device = 0x0a26, .verx10 = 75, .gt = 2, .name = ""}, {.device = 0x0116, .verx10 = 60, .gt = 2, .name = ""}};
    static fb::gen6::Device d[2];
    d[snb].chip = &kChips[snb];
    return d[snb];
}

Tiled75 tiled75(bool snb, const gpu::pipe::Texture& t) {
    const auto y = layout(device(snb), t);
    return {y.bytes, y.pitch, y.qpitch, y.tiled || y.tiled_x, y.tiled_x, gpu::pipe::fmt_info(t.fmt).bytes};
}
Pos75 pos75(bool snb, const gpu::pipe::Texture& t, uint32_t level, uint32_t slice) {
    const auto p = fb::gen6::native_pos(device(snb), t, layout(device(snb), t), level, slice);
    return {p.x, p.y};
}
