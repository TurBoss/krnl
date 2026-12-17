// Intel primitives the vertex fetch does not know: the CPU writes the indices of others
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Sandy Bridge cuts only at the largest index of a type and not in loops, fans, quads and polygons (PRM volume 2 part 1, 2.2.1).
// Other restart indices become ~0 of 32 bits, and those primitives lists or strips. Primitive ids count on over the restarts.
// It has no edge flags for quads either (same, VERTEX_ELEMENT_STATE): each one becomes a polygon.

#include "render.h"
#include "abi/endian.h"
#include "core/mem.h"

namespace fb::INTEL_NS {

namespace {

namespace P = gpu::pipe;
using Prim = abi::PipePrim;

constexpr uint32_t kCut = ~0u;

bool cuts(const P::State& st, Prim p) {
    switch (p) {
    case Prim::kLineLoop:
    case Prim::kTriangleFan:
    case Prim::kQuads:
    case Prim::kQuadStrip:
    case Prim::kPolygon: return false;
    case Prim::kTriangleStripAdj: return !st.gs; // geometry programs take the parity in the strip from the primitive id
    default: return true;
    }
}

bool edge_quads(const P::State& st, const P::Draw& dr) {
    return st.edge.on && !st.gs && !st.tes && (dr.prim == Prim::kQuads || dr.prim == Prim::kQuadStrip);
}

// The indices of a draw, read from the pool in whole dwords
class Indices {
    const Device& d_;
    uint64_t start_ = 0, count_ = 0, have_ = ~uint64_t{0};
    uint32_t bytes_, word_ = 0, first_;

public:
    Indices(const Device& d, const P::IndexBuffer& ib, const P::Draw& dr) : d_(d), bytes_(dr.indexed ? ib.index_bytes : 0), first_(dr.first) {
        if (!bytes_) return;
        start_ = ib.mem.vram + uint64_t{dr.first} * bytes_, count_ = ib.mem.size / bytes_;
        count_ = count_ > dr.first ? count_ - dr.first : 0;
    }
    uint32_t at(uint32_t i) {
        if (!bytes_) return first_ + i;
        if (i >= count_) return 0; // as the index fetch does outside of the buffer
        const uint64_t a = start_ + uint64_t{i} * bytes_;
        if (a / 4 != have_) have_ = a / 4, word_ = abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(pool_cpu(d_, have_ * 4)));
        return bytes_ == 4 ? word_ : word_ >> (a % 4 * 8) & ((1u << 8 * bytes_) - 1);
    }
};

// Appends what the n vertices between two restarts are as separate primitives, with the provoking vertex in its place
bool append(Prim p, const gpu::Vec<uint32_t>& v, bool first, bool edges, bool geometry, gpu::Vec<uint32_t>& out) {
    const uint32_t n = static_cast<uint32_t>(v.size());
    bool ok = true;
    auto put = [&](auto... i) { ((ok = ok && out.push(v[i])), ...); };
    switch (p) {
    case Prim::kLineLoop:
        if (n < 2) return true;
        for (uint32_t i = 0; i < n; ++i) put(i);
        put(0u);
        return ok && out.push(kCut);
    case Prim::kTriangleFan:
        for (uint32_t i = 1; i + 1 < n; ++i)
            if (first && !geometry) put(i, i + 1, 0u); // geometry programs get fans as they are
            else put(0u, i, i + 1);
        return ok;
    case Prim::kQuads:
        for (uint32_t i = 0; i + 3 < n; i += 4)
            if (edges && !first) put(i + 3, i, i + 1, i + 2); // the first vertex of polygons is the provoking one
            else put(i, i + 1, i + 2, i + 3);
        return ok;
    case Prim::kQuadStrip:
        for (uint32_t i = 0; i + 3 < n; i += 2)
            if (first) put(i, i + 1, i + 3, i + 2);
            else if (edges) put(i + 3, i + 2, i, i + 1);
            else put(i + 2, i, i + 1, i + 3);
        return ok;
    case Prim::kTriangleStripAdj: // OpenGL 3.3, table 2.4
        for (uint32_t i = 0; i + 5 < n; i += 2) {
            const uint32_t before = i ? i - 2 : 1, after = i + 7 < n ? i + 6 : i + 5;
            if (!(i & 2)) put(i, before, i + 2, after, i + 4, i + 3);
            else if (first) put(i, i + 3, i + 4, after, i + 2, before);
            else put(i + 2, before, i, i + 3, i + 4, after);
        }
        return ok;
    default:
        for (uint32_t i = 0; i < n; ++i) put(i);
        return ok;
    }
}

Prim separate(Prim p) {
    switch (p) {
    case Prim::kLineLoop: return Prim::kLineStrip;
    case Prim::kTriangleFan: return Prim::kTriangles;
    case Prim::kQuadStrip: return Prim::kQuads;
    case Prim::kTriangleStripAdj: return Prim::kTrianglesAdj;
    default: return p;
    }
}

} // namespace

bool indices_native(const Device& d, const P::State& st, const P::Draw& dr) {
    if (!hw_caps(d).edge_quads && edge_quads(st, dr)) return false;
    if (hw_caps(d).any_restart || !dr.indexed || !st.ib.restart) return true;
    const uint32_t ones = st.ib.index_bytes < 4 ? (1u << 8 * st.ib.index_bytes) - 1 : kCut;
    return st.ib.restart_index == ones && cuts(st, dr.prim);
}

bool indices_rewrite(Device& d, const P::State& st, const P::Draw& dr, IndexList& out) {
    const uint32_t bytes = st.ib.index_bytes;
    if (dr.indexed && bytes != 1 && bytes != 2 && bytes != 4) return no(d, "index size", bytes);
    // also the draws that read the previous list are done then
    if ((dr.indexed && !before_cpu_access(d, st.ib.mem, false)) || !gpu_idle(d)) return no(d, "index buffer sync");
    const bool restart = dr.indexed && st.ib.restart, copy = cuts(st, dr.prim), first = st.rs.flags & abi::kPipeRsFlatFirst;
    const bool edges = !hw_caps(d).edge_quads && edge_quads(st, dr);
    Indices in(d, st.ib, dr);
    gpu::Vec<uint32_t> run, all;
    bool ok = true;
    auto close = [&] {
        const uint32_t at = static_cast<uint32_t>(all.size());
        ok = ok && append(dr.prim, run, first, edges, st.gs, all);
        const uint32_t end = static_cast<uint32_t>(all.size());
        if (edges)
            for (uint32_t i = at; ok && i < end; i += 4) ok = out.draws.push({i, 4});
        else if (ok && dr.prim == Prim::kPolygon && end - at > 2) ok = out.draws.push({at, end - at});
        run.clear();
    };
    for (uint32_t i = 0; ok && i < dr.count; ++i) {
        const uint32_t v = in.at(i);
        const bool cut = restart && v == st.ib.restart_index;
        if (copy) ok = all.push(cut ? kCut : v);
        else if (cut) close();
        else ok = run.push(v);
    }
    if (!copy) close();
    out.draw = dr, out.draw.prim = edges ? Prim::kPolygon : separate(dr.prim);
    out.cut = cuts(st, out.draw.prim);
    if (ok && out.draws.empty() && (all.empty() || out.draw.prim == Prim::kPolygon)) { // nothing to draw, but stream output and queries begin
        if (!out.cut) out.draw.prim = Prim::kTriangles, out.cut = true;
        all.clear(), ok = all.push(kCut);
    }
    if (ok && out.draws.empty()) ok = all.size() <= ~0u / 4 && out.draws.push({0, static_cast<uint32_t>(all.size())});
    if (!ok || !index_memory(d, all.size() * 4)) return no(d, "memory for indices");
    for (uint32_t& v : all) v = abi::cpu_to_le32(v);
    const Mem& m = d.r3d->indices;
    __builtin_memcpy(const_cast<uint8_t*>(mem_cpu(d, m)), all.data(), all.size() * 4);
    out.addr = m.gtt;
    P::Draw& to = out.draw;
    if (!dr.indexed) to.indexed = true, to.base_vertex = 0, to.min_index = dr.first, to.max_index = dr.first + dr.count - 1;
    to.first = 0, to.count = static_cast<uint32_t>(all.size());
    return true;
}

} // namespace fb::INTEL_NS
