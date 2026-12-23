// Intel Gen6 to Gen7.5: what the 3D pipeline state of each generation provides
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "drivers/intel-common/render.h"
#include "core/util/sw_fmt.h"

namespace fb::gen6 {

// One per render_state*.cc, whose packets only fit their generation. The functions of render.h call the device's.
struct StateGen {
    bool (*draw)(Device& d, Batch& b, const DrawSetup& s, bool next, const UrbRows& rows);
    void (*end_of_pipe)(Batch& b); // the command streamer waits until everything before is in memory
    void (*timestamp)(Batch& b, uint64_t addr);
    void (*threads)(const Device& d, uint32_t* n); // of the stages in the order of Render::scratch
};
extern const StateGen kState60;

void power_up60(Device& d); // prepares what request_batch() runs ahead of the first batch

// emit_compute() and emit_hiz() of the generations; render_state.cc and render_compute.cc build hsw and ivb
bool compute60(Device& d, Batch& b, const ComputeSetup& s);
bool emit_hiz60(Device& d, Batch& b, const HwSurf& depth, HizOp op, const HwSurf* stencil, uint8_t value);
namespace hsw {
extern const StateGen kState7;
bool compute7(Device& d, Batch& b, const ComputeSetup& s);
bool emit_hiz7(Device& d, Batch& b, const HwSurf& depth, HizOp op, const HwSurf* stencil, uint8_t value);
} // namespace hsw
namespace ivb {
extern const StateGen kState7;
bool compute7(Device& d, Batch& b, const ComputeSetup& s);
bool emit_hiz7(Device& d, Batch& b, const HwSurf& depth, HizOp op, const HwSurf* stencil, uint8_t value);
} // namespace ivb

// In the format of the buffer
template <class DepthBuffer> uint32_t clear_value(const HwSurf& z) {
    uint32_t v = 0;
    if (z.format == DepthBuffer::D16_UNORM) return gpu::sw::unorm(z.hiz.clear, 65535);
    if (z.format == DepthBuffer::D24_UNORM_X8_UINT) return gpu::sw::unorm24(z.hiz.clear);
    __builtin_memcpy(&v, &z.hiz.clear, 4);
    return v;
}

inline uint32_t subslices(const Device& d) { return d.hsw() ? 1u << (d.chip->gt - 1) : 1u; }

} // namespace fb::gen6
