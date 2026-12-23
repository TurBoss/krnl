// Intel Xe (DG1) compute: one complete media pipeline state set and GPGPU_WALKER per dispatch
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Gfx12.0 runs compute shaders on the media pipeline. Packets and flushes follow Mesa anv (genX_cmd_compute.c) and iris
// (iris_upload_gpgpu_walker).

#include "render_cmd.h"
#include "drivers/intel-common/render_compute.h"

namespace fb::xe::XE_GEN {

#if XE_VERX10 >= 125
// CFE_STATE and COMPUTE_WALKER replace the media pipeline and the payload has no CURBE (ACM vol 2a): not done yet,
// hw_caps() reports no compute
bool emit_compute(Device&, Batch&, const ComputeSetup&) { return false; }
#else
namespace {

using namespace gx;

void select_pipeline(Batch& b, uint32_t pipeline) {
    PIPELINE_SELECT s;
    s.PipelineSelection = pipeline, s.MaskBits = 0x13, s.MediaSamplerDOPClockGateEnable = true;
    put_cmd(b, s);
}

void stall(Batch& b) {
    PIPE_CONTROL pc;
    pc.CommandStreamerStallEnable = true;
    put_cmd(b, pc);
}

// Writes of the shaders reach memory, where every later batch reads them.
void flush_writes(Batch& b, uint32_t scratch) {
    PIPE_CONTROL pc;
    pc.HDCPipelineFlushEnable = pc.DCFlushEnable = pc.TileCacheFlushEnable = pc.CommandStreamerStallEnable = true;
    pc.PostSyncOperation = PIPE_CONTROL::WriteImmediateData;
    pipe_control(b, pc, scratch);
}

void load_mem(Batch& b, uint32_t reg, uint64_t addr) {
    MI_LOAD_REGISTER_MEM m;
    m.RegisterAddress = reg, m.MemoryAddress = addr;
    put_cmd(b, m);
}

uint32_t slm_code(uint32_t bytes) { // 1: 1 KB, 2: 2 KB ..
    uint32_t c = bytes ? 1 : 0;
    while (c && 512u << c < bytes) ++c;
    return c;
}

} // namespace

bool emit_compute(Device& d, Batch& b, const ComputeSetup& s) {
    const Render& r = *d.r3d;
    const eu::Program& p = s.cs->prog;
    ComputeThreads t;
    StageState st;
    uint32_t scratch = 0;
    if (!t.init(s) || !compute_surfaces<Hw>(b, s, st, scratch)) return false;

    // SBA has no effect while the GPGPU pipeline is selected (Wa_1607854226)
    base_addresses(b, scratch);

    bool copied = false;
    if (!compute_payload(b, s, t, st.push, copied, copy_dword)) return false;
    // required before the switch (Tiger Lake PRM Vol 2a, PIPELINE_SELECT); also orders the copies and their use
    PIPE_CONTROL pc;
    pc.CommandStreamerStallEnable = pc.HDCPipelineFlushEnable = true, pc.ConstantCacheInvalidationEnable = copied;
    pc.PostSyncOperation = PIPE_CONTROL::WriteImmediateData;
    pipe_control(b, pc, scratch);

    select_pipeline(b, PIPELINE_SELECT::GPGPU);
    stall(b); // required before MEDIA_VFE_STATE
    MEDIA_VFE_STATE vfe;
    vfe.MaximumNumberofThreads = kCsThreads - 1;
    vfe.NumberofURBEntries = 2, vfe.URBEntryAllocationSize = 2;
    vfe.CURBEAllocationSize = (t.regs + 1) & ~1u;
    if (p.scratch) {
        vfe.PerThreadScratchSpace = scratch_code(r.scratch_thread[kScratchCs]);
        vfe.ScratchSpaceBasePointer = r.scratch[kScratchCs].gtt;
    }
    put_cmd(b, vfe);
    if (t.regs) {
        MEDIA_CURBE_LOAD c;
        c.CURBETotalDataLength = (t.regs * 32 + 63) & ~63u, c.CURBEDataStartAddress = st.push;
        put_cmd(b, c);
    }
    INTERFACE_DESCRIPTOR_DATA idd;
    idd.KernelStartPointer = s.cs->ksp, idd.ThreadPreemptionDisable = true;
    idd.SamplerCount = sampler_count(st.nsamp), idd.SamplerStatePointer = st.samplers;
    idd.BindingTableEntryCount = st.nbt < 31 ? st.nbt : 31, idd.BindingTablePointer = st.bt;
    idd.ConstantURBEntryReadLength = t.ids, idd.CrossThreadConstantDataReadLength = p.push_regs;
    idd.NumberofThreadsinGPGPUThreadGroup = t.n;
    idd.SharedLocalMemorySize = slm_code(s.shared_bytes), idd.BarrierEnable = p.barrier;
    MEDIA_INTERFACE_DESCRIPTOR_LOAD load;
    load.InterfaceDescriptorTotalLength = INTERFACE_DESCRIPTOR_DATA::kLength * 4;
    load.InterfaceDescriptorDataStartAddress = b.state_of(idd, 64);
    put_cmd(b, load);

    if (s.indirect) indirect_counts<MI_MATH, MI_MATH_ALU_INSTRUCTION, MI_LOAD_REGISTER_REG, MI_PREDICATE>(b, s.indirect, load_mem, lri);
    if (s.count) store_counter(b, kCountDispatched, s.count); // after the stall above
    put_cmd(b, compute_walker<GPGPU_WALKER>(s, t));
    put_cmd(b, MEDIA_STATE_FLUSH{});

    // write caches flushed and read caches invalidated before the next pipeline is selected
    flush_writes(b, scratch);
    if (s.count) store_counter(b, kCountDispatched, s.count + 8);
    PIPE_CONTROL inv;
    inv.TextureCacheInvalidationEnable = inv.ConstantCacheInvalidationEnable = inv.StateCacheInvalidationEnable = true;
    inv.InstructionCacheInvalidateEnable = true, inv.CommandStreamerStallEnable = true;
    put_cmd(b, inv);
    select_pipeline(b, PIPELINE_SELECT::_3D);
    return !b.oom;
}
#endif

} // namespace fb::xe::XE_GEN
