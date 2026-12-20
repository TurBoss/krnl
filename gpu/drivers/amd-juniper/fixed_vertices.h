// Evergreen fixed-function vertex staging and clip-space viewport state.
// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include "core/util/sw_fmt.h"

namespace fb::juniper {

// Expand indices into a private, disjoint buffer of object-space vertices.
// Position, colour, packed UV pairs and optionally the object-space normal.
// Do not submit the buffer on failure: later indices may have failed validation.
inline bool fixed_vertices(const gpu::pipe::State& st, const gpu::pipe::Draw& draw,
                           volatile uint32_t* dst, uint32_t capacity_bytes, uint32_t& primitive) {
    using Prim = abi::PipePrim;
    const bool lit = st.ff && (st.ff->light_flags & abi::kPipeLtEnable);
    if (!st.ff || !dst || !draw.count || draw.instances != 1 || draw.count > capacity_bytes / (lit ? 64 : 48) ||
        draw.first > UINT32_MAX - (draw.count - 1) || st.nattrib > gpu::pipe::kMaxAttribs ||
        st.rs.clip_mask || st.rs.poly_front != abi::PipePolyMode::kFill || st.rs.poly_back != abi::PipePolyMode::kFill ||
        (st.rs.flags & (abi::kPipeRsDiscard | abi::kPipeRsPolyStipple | abi::kPipeRsOffsetFill))) return false;
    switch (draw.prim) {
    case Prim::kTriangles: primitive = 4; break;
    case Prim::kTriangleFan: primitive = 5; break;
    case Prim::kTriangleStrip: primitive = 6; break;
    case Prim::kQuads: primitive = 0x13; break;
    case Prim::kQuadStrip: primitive = 0x14; break;
    case Prim::kPolygon: primitive = 0x15; break;
    default: return false;
    }

    // gpu-srv resolves fixed-function input Mem ranges to absolute CPU addresses.
    auto mapped = [](gpu::pipe::Mem m) {
        return m.vram && m.vram <= UINTPTR_MAX && m.size && m.size - 1 <= UINTPTR_MAX - m.vram;
    };
    const auto& ib = st.ib;
    const uint32_t step = ib.index_bytes;
    if (draw.indexed && ((step != 1 && step != 2 && step != 4) || !mapped(ib.mem) ||
                         (uint64_t{draw.first} + draw.count) * step > ib.mem.size)) return false;

    constexpr uint32_t locations[] = {abi::kFixedPosition, abi::kFixedColor, abi::kFixedTexCoord, abi::kFixedTexCoord + 1,
                                      abi::kFixedNormal};
    const gpu::pipe::Attrib* inputs[5]{};
    const unsigned attrs = lit ? 5 : 4;
    for (uint32_t i = 0; i < st.nattrib; ++i) {
        const auto& a = st.attrib[i];
        if (a.slot >= gpu::pipe::kMaxVertexBuffers || a.location >= gpu::pipe::kMaxAttribs) return false;
        for (unsigned k = 0; k < attrs; ++k) {
            if (a.location != locations[k]) continue;
            const auto& m = st.vb[a.slot].mem;
            if (!mapped(m) || !gpu::pipe::fmt_is_vertex(a.fmt) || a.offset >= m.size) return false;
            inputs[k] = &a;
        }
    }
    for (uint32_t i = 0; i < draw.count; ++i) {
        uint32_t id = draw.first + i;
        if (draw.indexed) {
            const auto* p = reinterpret_cast<const uint8_t*>(uintptr_t(ib.mem.vram + uint64_t{id} * step));
            uint32_t raw = 0;
            for (uint32_t j = 0; j < step; ++j) raw |= uint32_t{p[j]} << (j * 8);
            if (ib.restart && raw == ib.restart_index) return false;
            const int64_t index = int64_t{raw} + draw.base_vertex;
            if (index < 0 || index > UINT32_MAX) return false;
            id = uint32_t(index);
        }
        for (unsigned k = 0; k < attrs; ++k) {
            const unsigned components = k == 2 || k == 3 ? 2 : 4;
            const auto* a = inputs[k];
            if (!a) {
                for (unsigned j = 0; j < components; ++j) *dst++ = abi::cpu_to_le32(st.attrib_value[locations[k]][j]);
                continue;
            }
            const auto& vb = st.vb[a->slot];
            const auto& info = gpu::pipe::fmt_info(a->fmt);
            const uint32_t elem = vb.divisor ? draw.base_instance : id;
            const uint64_t off = uint64_t{elem} * vb.stride + a->offset;
            if (off > vb.mem.size || info.bytes > vb.mem.size - off) return false;
            const auto* p = reinterpret_cast<const uint8_t*>(uintptr_t(vb.mem.vram + off));
            uint32_t words[4];
            gpu::sw::fetch_attr(a->fmt, p, words);
            for (unsigned j = 0; j < components; ++j) {
                uint32_t v = words[j];
                if (info.kind == gpu::pipe::kUint) v = gpu::fmath::bits(float(v));
                if (info.kind == gpu::pipe::kSint) v = gpu::fmath::bits(float(int32_t(v)));
                *dst++ = abi::cpu_to_le32(v);
            }
        }
    }
    return true;
}

// Native-endian column-major P * MV. fixed_shaders uploads rows to KC0.
inline void fixed_mvp(const gpu::pipe::State& st, float* dst) {
    const float* p = st.ff->projection.m;
    const float* m = st.ff->modelview.m;
    for (unsigned col = 0; col < 4; ++col) {
        const float* v = m + 4 * col;
        for (unsigned row = 0; row < 4; ++row)
            dst[4 * col + row] = p[row] * v[0] + p[row + 4] * v[1] + p[row + 8] * v[2] + p[row + 12] * v[3];
    }
}

// Override the pretransformed triangle state after binding the render targets.
template<class Cmd>
void fixed_viewport(Cmd& c, const gpu::pipe::State& st, uint32_t origin_x = 0, uint32_t origin_y = 0) {
    const auto& vp = st.vp;
    const uint32_t flags = st.rs.flags;
    const bool half = flags & abi::kPipeRsClipHalfZ, clamp = flags & abi::kPipeRsDepthClamp;
    const float sx = vp.w * 0.5f, sy = vp.h * 0.5f;
    const float sz = (vp.zfar - vp.znear) * (half ? 1.0f : 0.5f);
    const float oz = half ? vp.znear : (vp.znear + vp.zfar) * 0.5f;
    const float values[] = {sx, vp.x + sx - float(origin_x), sy, vp.y + sy - float(origin_y), sz, oz};
    for (unsigned i = 0; i < 6; ++i) c.set(0x2843c + i * 4, gpu::fmath::bits(values[i]));
    const float lo = vp.znear < vp.zfar ? vp.znear : vp.zfar;
    const float hi = vp.znear > vp.zfar ? vp.znear : vp.zfar;
    c.set(0x282d0, gpu::fmath::bits(clamp ? lo : 0.0f));
    c.set(0x282d4, gpu::fmath::bits(clamp ? hi : 1.0f));
    c.set(0x28810, (uint32_t(half) << 19) | (1u << 24) | (clamp ? 3u << 26 : 0)); // PA_CL_CLIP_CNTL
    const bool offset = flags & abi::kPipeRsOffsetFill;
    if (offset) {
        c.set(0x28b78, 0x100 | 233); // Z32_FLOAT, -23 mantissa bits
        c.set(0x28b7c, gpu::fmath::bits(st.rs.offset_clamp));
        for (uint32_t reg = 0x28b80; reg <= 0x28b88; reg += 8) {
            c.set(reg, gpu::fmath::bits(16.0f * st.rs.offset_factor));
            c.set(reg + 4, gpu::fmath::bits(st.rs.offset_units));
        }
    }
    c.set(0x28814, (offset ? 3u << 11 : 0) | uint32_t(st.rs.cull) | ((flags & abi::kPipeRsFrontCcw) ? 0 : 4u) |
                   ((flags & abi::kPipeRsFlatFirst) ? 0 : 1u << 19)); // PA_SU_SC_MODE_CNTL
    c.set(0x28818, 0x43f); // PA_CL_VTE_CNTL: W and all six viewport operations
}

} // namespace fb::juniper
