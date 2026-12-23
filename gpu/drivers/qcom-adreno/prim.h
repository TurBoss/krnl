// Adreno 7xx primitive types, draw packets and the conversion of primitives the hardware lacks
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stdint.h>

#include "abi/drm.h"
#include "common/vec.h"
#include "drivers/qcom-adreno/pm4.h"

namespace fb::adreno::prim {

// pc_di_primtype; 0: needs conversion (line loops, quads, quad strips, polygons)
uint32_t hw_type(abi::PipePrim p, uint32_t patch_vertices);

// The primitive drawn after convert(): kLineStrip for line loops, else kTriangles
abi::PipePrim converted(abi::PipePrim p);

// Indices of the converted draw for count source vertices; index(i) gives source index i (the vertex number of
// non-indexed draws). Primitive restart (restart: on) starts a new primitive at each restart index. The provoking
// vertex stays the one GL names for the source primitive (flat_first: first vertex convention). Line strips
// separate their loops with restart (the draw needs restart on with ~0u).
template <class F>
bool convert(abi::PipePrim p, uint32_t count, bool restart, uint32_t restart_index, bool flat_first, F index,
             usr::Vec<uint32_t>& out);

struct Draw {
    uint32_t type = 0;      // pc_di_primtype
    uint32_t count = 0;     // vertices or indices
    uint32_t instances = 1;
    uint32_t first = 0;     // first index of indexed draws
    uint64_t index_iova = 0; // 0: not indexed
    uint32_t index_bytes = 0; // 1, 2 or 4
    uint64_t index_size = 0;  // bytes from index_iova to the end of the index buffer
    bool tess = false, gs = false;
};

// CP_DRAW_INDX_OFFSET; false for draws the packet cannot describe
bool emit(pm4::Writer& o, const Draw& d);

// Out of line part of convert()
bool convert_segment(abi::PipePrim p, const uint32_t* v, uint32_t n, bool flat_first, usr::Vec<uint32_t>& out);

template <class F>
bool convert(abi::PipePrim p, uint32_t count, bool restart, uint32_t restart_index, bool flat_first, F index,
             usr::Vec<uint32_t>& out) {
    usr::Vec<uint32_t> seg;
    bool first_strip = true;
    auto flush = [&]() {
        if (!seg.size()) return true;
        const size_t before = out.size();
        if (p == abi::PipePrim::kLineLoop && !first_strip && seg.size() > 1 && !out.push(~0u)) return false;
        if (!convert_segment(p, seg.data(), uint32_t(seg.size()), flat_first, out)) return false;
        if (out.size() != before) first_strip = false;
        seg.clear();
        return true;
    };
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t v = index(i);
        if (restart && v == restart_index) {
            if (!flush()) return false;
        } else if (!seg.push(v)) {
            return false;
        }
    }
    return flush();
}

} // namespace fb::adreno::prim
