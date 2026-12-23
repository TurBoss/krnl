// Adreno 7xx vertex fetch: vertex buffers, attribute fetch and the per draw index offsets
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

// VFD registers from a6xx.xml; values as freedreno's fd6_vertex_state_create and build_vbo_state

#include "drivers/qcom-adreno/vfd.h"

#include "drivers/qcom-adreno/fmt.h"
#include "drivers/qcom-adreno/regs.h"

namespace fb::adreno::vfd {

namespace {

using namespace reg;

constexpr uint32_t kMaxOffset = 0xfff, kMaxStride = 0xfff;
constexpr uint32_t kValuesSlot = kVfdMaxBuffers - 1; // stride 0 buffer of the current values
constexpr uint32_t kValueFmt = 0x83;                 // R32G32B32A32_UINT: the value bits as they are

} // namespace

bool emit(pm4::Writer& o, const gpu::pipe::State& st, const Input* inputs, uint32_t n, const Memory& mem) {
    if (n > kVfdMaxAttribs || (mem.values_iova % 16)) return false;
    bool values = false;
    for (uint32_t i = 0; i < n; ++i) {
        const Input& in = inputs[i];
        const gpu::pipe::Attrib* a = nullptr;
        for (uint32_t k = 0; k < st.nattrib; ++k)
            if (st.attrib[k].location == in.location) a = &st.attrib[k];
        uint32_t instr, step = 1;
        if (a) {
            const fmt::Info fi = fmt::info(a->fmt);
            if (!(fi.flags & fmt::kVtx) || a->slot >= gpu::pipe::kMaxVertexBuffers || a->offset > kMaxOffset) return false;
            const gpu::pipe::VertexBuffer& vb = st.vb[a->slot];
            const uint8_t kind = gpu::pipe::fmt_info(a->fmt).kind;
            const bool integer = kind == gpu::pipe::kUint || kind == gpu::pipe::kSint;
            instr = a->slot | a->offset << kFetchOffsetShift | (vb.divisor ? kFetchInstanced : 0) |
                    uint32_t(fi.tex) << kFetchFormatShift | uint32_t(fi.swap) << kFetchSwapShift | kFetchUnk30 |
                    (integer ? 0 : kFetchFloat);
            step = vb.divisor ? vb.divisor : 1;
        } else {
            if (in.location >= gpu::pipe::kMaxAttribs || !mem.values_iova) return false;
            // A stride 0 buffer: every vertex reads the same value (Vulkan allows stride 0 bindings)
            instr = kValuesSlot | (in.location * 16u) << kFetchOffsetShift | kValueFmt << kFetchFormatShift |
                    uint32_t(fmt::Swap::kWzyx) << kFetchSwapShift | kFetchUnk30;
            values = true;
        }
        o.put(pm4::type4(kVfdFetchInstr + 2 * i, 2));
        o.put(instr), o.put(step);
        o.reg(kVfdDestCntl + i, (in.mask & 0xfu) | uint32_t(in.regid) << 4);
    }
    o.reg(kVfdCntl0, n | n << 8);

    for (uint32_t s = 0; s < gpu::pipe::kMaxVertexBuffers; ++s) {
        const gpu::pipe::VertexBuffer& vb = st.vb[s];
        if (vb.stride > kMaxStride) return false;
        const uint64_t base = vb.mem.size ? mem.vram_iova + vb.mem.vram : 0;
        const uint32_t size = vb.mem.size > 0xffffffffu ? 0xffffffffu : static_cast<uint32_t>(vb.mem.size);
        o.put(pm4::type4(kVfdVertexBuffer + 4 * s, 4));
        o.put(static_cast<uint32_t>(base)), o.put(static_cast<uint32_t>(base >> 32)), o.put(size), o.put(vb.stride);
    }
    if (values) {
        o.put(pm4::type4(kVfdVertexBuffer + 4 * kValuesSlot, 4));
        o.put(static_cast<uint32_t>(mem.values_iova)), o.put(static_cast<uint32_t>(mem.values_iova >> 32));
        o.put(gpu::pipe::kMaxAttribs * 16), o.put(0);
    }
    return o.ok;
}

void draw_params(pm4::Writer& o, uint32_t index_offset, uint32_t first_instance, bool restart, uint32_t restart_index) {
    o.reg(kVfdIndexOffset, index_offset);
    o.reg(kVfdInstanceStartOffset, first_instance);
    o.reg(kPcRestartIndex, restart ? restart_index : 0xffffffffu);
}

} // namespace fb::adreno::vfd
