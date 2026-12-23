// Adreno 7xx vertex fetch: vertex buffers, attribute fetch and the per draw index offsets
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

#include "core/pipe.h"
#include "drivers/qcom-adreno/pm4.h"

namespace fb::adreno::vfd {

// A vertex shader input: its location and the first register (ir3 regid) of the components in mask
struct Input {
    uint8_t location = 0;
    uint8_t regid = 0;
    uint8_t mask = 0xf;
};

// Where the GPU reads the vertex buffers and the current values of locations without an attribute
struct Memory {
    uint64_t vram_iova = 0;  // GPU address of pipe::Mem::vram 0
    uint64_t values_iova = 0; // 16 bytes per location (State::attrib_value), 16 byte aligned
};

// Fetches the inputs; false for formats the vertex fetch cannot read (the shader converts those)
bool emit(pm4::Writer& o, const gpu::pipe::State& st, const Input* inputs, uint32_t n, const Memory& mem);

// Index base of the draw: first vertex (non-indexed) or base vertex (indexed), first instance, restart index
void draw_params(pm4::Writer& o, uint32_t index_offset, uint32_t first_instance, bool restart, uint32_t restart_index);

} // namespace fb::adreno::vfd
