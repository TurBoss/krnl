// Object-space input staging for programmable Evergreen vertex shaders.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "core/util/sw_fmt.h"
#include "status.h"

namespace fb::juniper {

// With pipe_buf_sys the server resolves geometry to CPU address ranges.
// The caller supplies disjoint private GPU upload space.
// Pack one raw vec4 per VS input in IR order, including IDs. All transforms
// run in the VS. Discard the staged stream if a later vertex fails validation.
inline bool program_vertices(const Device& d, const gpu::pipe::State& st, const gpu::pipe::Draw& draw,
                             volatile uint32_t* dst, uint32_t capacity_bytes, uint32_t& primitive) {
    using Prim = abi::PipePrim;
    using Sem = gpu::shader::Sem;
    if (!st.vs_ir || !dst || !d.pipe_buf_sys || !draw.count || draw.instances != 1 ||
        draw.first > UINT32_MAX - (draw.count - 1) || st.nattrib > gpu::pipe::kMaxAttribs ||
        st.rs.clip_mask || st.rs.poly_front != abi::PipePolyMode::kFill || st.rs.poly_back != abi::PipePolyMode::kFill ||
        (st.rs.flags & (abi::kPipeRsDiscard | abi::kPipeRsPolyStipple))) return false;
    switch (draw.prim) {
    case Prim::kPoints: primitive = 1; break;
    case Prim::kTriangles: primitive = 4; break;
    case Prim::kTriangleFan: primitive = 5; break;
    case Prim::kTriangleStrip: primitive = 6; break;
    case Prim::kQuads: primitive = 0x13; break;
    case Prim::kQuadStrip: primitive = 0x14; break;
    case Prim::kPolygon: primitive = 0x15; break;
    default: return false;
    }
    const auto& inputs = st.vs_ir->inputs;
    constexpr unsigned max_inputs = 8;
    if (!inputs.size() || inputs.size() > max_inputs || draw.count > capacity_bytes / (16 * inputs.size())) return false;

    auto valid = [](gpu::pipe::Mem m) {
        return m.vram && m.vram <= UINTPTR_MAX && m.size && m.size - 1 <= UINTPTR_MAX - m.vram;
    };
    auto data = [](gpu::pipe::Mem m) { return reinterpret_cast<const uint8_t*>(uintptr_t(m.vram)); };
    const auto& ib = st.ib;
    const uint32_t step = ib.index_bytes;
    if (draw.indexed && ((step != 1 && step != 2 && step != 4) || !valid(ib.mem) ||
                         (uint64_t{draw.first} + draw.count) * step > ib.mem.size)) return false;

    const gpu::pipe::Attrib* attrs[gpu::pipe::kMaxAttribs]{};
    for (uint32_t i = 0; i < st.nattrib; ++i) {
        const auto& a = st.attrib[i];
        if (a.location >= gpu::pipe::kMaxAttribs || attrs[a.location] || a.slot >= gpu::pipe::kMaxVertexBuffers ||
            !gpu::pipe::fmt_is_vertex(a.fmt)) return false;
        attrs[a.location] = &a;
    }
    for (const auto& in : inputs) {
        if (in.sem == Sem::kVertexId || in.sem == Sem::kInstanceId) continue;
        if (in.sem != Sem::kGeneric || in.index >= gpu::pipe::kMaxAttribs) return false;
        if (const auto* a = attrs[in.index]; a && !valid(st.vb[a->slot].mem)) return false;
    }
    for (uint32_t i = 0; i < draw.count; ++i) {
        uint32_t id = draw.first + i;
        if (draw.indexed) {
            const auto* p = data(ib.mem) + uint64_t{id} * step;
            const uint32_t raw = step == 4 ? gpu::sw::ld32(p) : step == 2 ? gpu::sw::ld16(p) : *p;
            if (ib.restart && raw == ib.restart_index) return false;
            const int64_t index = int64_t{raw} + draw.base_vertex;
            if (index < 0 || index > UINT32_MAX) return false;
            id = uint32_t(index);
        }
        for (const auto& in : inputs) {
            if (in.sem != Sem::kGeneric) {
                const uint32_t value = in.sem == Sem::kVertexId ? id : 0;
                for (unsigned j = 0; j < 4; ++j) *dst++ = abi::cpu_to_le32(value);
                continue;
            }
            const auto* a = attrs[in.index];
            if (!a) {
                for (uint32_t v : st.attrib_value[in.index]) *dst++ = abi::cpu_to_le32(v);
                continue;
            }
            const auto& vb = st.vb[a->slot];
            const uint32_t elem = vb.divisor ? draw.base_instance : id;
            const uint64_t off = uint64_t{elem} * vb.stride + a->offset;
            if (off > vb.mem.size || gpu::pipe::fmt_info(a->fmt).bytes > vb.mem.size - off) return false;
            uint32_t words[4];
            gpu::sw::fetch_attr(a->fmt, data(vb.mem) + off, words);
            for (uint32_t v : words) *dst++ = abi::cpu_to_le32(v);
        }
    }
    return true;
}

} // namespace fb::juniper
