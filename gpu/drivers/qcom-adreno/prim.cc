// Adreno 7xx primitive types, draw packets and the conversion of primitives the hardware lacks
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// Primitive numbers and CP_DRAW_INDX_OFFSET from adreno_pm4.xml; provoking vertices of the converted primitives
// as GL 4.6 table 13.2 names them

#include "drivers/qcom-adreno/prim.h"

namespace fb::adreno::prim {

namespace {

using P = abi::PipePrim;

constexpr uint32_t kPointList = 9, kLineList = 2, kLineStrip = 3, kTriList = 4, kTriFan = 5, kTriStrip = 6,
                   kLineAdj = 0xa, kLineStripAdj = 0xb, kTriAdj = 0xc, kTriStripAdj = 0xd, kPatches0 = 0x1f;
constexpr uint32_t kMaxPatchVertices = 32;
// vgt_draw_initiator_a4xx
constexpr uint32_t kSrcDma = 0u << 6, kSrcAutoIndex = 2u << 6, kUseVisibility = 1u << 8, kIndexSizeShift = 10,
                   kGsEnable = 1u << 16, kTessEnable = 1u << 17;

bool tri(usr::Vec<uint32_t>& out, uint32_t a, uint32_t b, uint32_t c) { return out.push(a) && out.push(b) && out.push(c); }

} // namespace

uint32_t hw_type(P p, uint32_t patch_vertices) {
    switch (p) {
        case P::kPoints: return kPointList;
        case P::kLines: return kLineList;
        case P::kLineStrip: return kLineStrip;
        case P::kTriangles: return kTriList;
        case P::kTriangleStrip: return kTriStrip;
        case P::kTriangleFan: return kTriFan;
        case P::kLinesAdj: return kLineAdj;
        case P::kLineStripAdj: return kLineStripAdj;
        case P::kTrianglesAdj: return kTriAdj;
        case P::kTriangleStripAdj: return kTriStripAdj;
        case P::kPatches:
            return patch_vertices && patch_vertices <= kMaxPatchVertices ? kPatches0 + patch_vertices : 0;
        default: return 0;
    }
}

P converted(P p) { return p == P::kLineLoop ? P::kLineStrip : P::kTriangles; }

bool convert_segment(P p, const uint32_t* v, uint32_t n, bool flat_first, usr::Vec<uint32_t>& out) {
    switch (p) {
        case P::kLineLoop:
            if (n < 2) return true;
            for (uint32_t i = 0; i < n; ++i)
                if (!out.push(v[i])) return false;
            return out.push(v[0]);
        case P::kQuads:
            for (uint32_t q = 0; q + 4 <= n; q += 4) {
                const uint32_t a = v[q], b = v[q + 1], c = v[q + 2], d = v[q + 3];
                if (flat_first ? !tri(out, a, b, c) || !tri(out, a, c, d) : !tri(out, a, b, d) || !tri(out, b, c, d))
                    return false;
            }
            return true;
        case P::kQuadStrip:
            // Quad j is v[2j], v[2j+1], v[2j+3], v[2j+2] in order; provoking v[2j] or v[2j+3]
            for (uint32_t j = 0; 2 * j + 4 <= n; ++j) {
                const uint32_t a = v[2 * j], b = v[2 * j + 1], c = v[2 * j + 2], d = v[2 * j + 3];
                if (flat_first ? !tri(out, a, b, d) || !tri(out, a, d, c) : !tri(out, a, b, d) || !tri(out, c, a, d))
                    return false;
            }
            return true;
        case P::kPolygon:
            // Vertex 0 provokes in both conventions
            for (uint32_t i = 1; i + 1 < n; ++i)
                if (flat_first ? !tri(out, v[0], v[i], v[i + 1]) : !tri(out, v[i], v[i + 1], v[0])) return false;
            return true;
        default: return false;
    }
}

bool emit(pm4::Writer& o, const Draw& d) {
    if (!d.type || !d.count || !d.instances) return false;
    uint32_t initiator = d.type | kUseVisibility | (d.gs ? kGsEnable : 0) | (d.tess ? kTessEnable : 0);
    if (!d.index_iova) {
        o.pkt(pm4::kDrawIndxOffset, 3);
        o.put(initiator | kSrcAutoIndex), o.put(d.instances), o.put(d.count);
        return o.ok;
    }
    const uint32_t size = d.index_bytes == 1 ? 0 : d.index_bytes == 2 ? 1 : d.index_bytes == 4 ? 2 : 3;
    if (size == 3 || d.index_iova % d.index_bytes) return false;
    initiator |= kSrcDma | size << kIndexSizeShift;
    const uint64_t max = d.index_size / d.index_bytes;
    o.pkt(pm4::kDrawIndxOffset, 7);
    o.put(initiator), o.put(d.instances), o.put(d.count), o.put(d.first);
    o.put(static_cast<uint32_t>(d.index_iova)), o.put(static_cast<uint32_t>(d.index_iova >> 32));
    o.put(max > 0xffffffffu ? 0xffffffffu : static_cast<uint32_t>(max));
    return o.ok;
}

} // namespace fb::adreno::prim
