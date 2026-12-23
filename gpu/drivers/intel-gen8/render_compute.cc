// Intel Gen8 to Gen11 compute: one complete media pipeline state set and GPGPU_WALKER per dispatch
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Compute shaders run on the media pipeline after PIPELINE_SELECT GPGPU, which the batch selects back to 3D at its end.
// Order and restrictions: BDW vol 2b and 7 (GPGPU), SKL vol 2a, ICL vol 2a (PIPELINE_SELECT, MEDIA_VFE_STATE, PIPE_CONTROL).

#include "render_cmd.h"
#include "drivers/intel-common/render_compute.h"

namespace fb::gen8 {

namespace {

using namespace gx;

template <uint32_t G> void select_pipeline(Batch& b, uint32_t pipeline) {
    PIPELINE_SELECT<G> s;
    s.PipelineSelection = pipeline, s.MaskBits = 0x3; // SKL+: bits 1:0 written
    put_cmd(b, s);
}

// A stall of its own before every PIPE_CONTROL with a post-sync operation in GPGPU mode (BDW vol 14
// WaStallBeforePostSyncOpOnGPGPU), with a DC flush, which a CS stall needs one of
template <uint32_t G> void stall(Batch& b) {
    PIPE_CONTROL<G> pc;
    pc.CommandStreamerStallEnable = pc.DCFlushEnable = true;
    put_cmd(b, pc);
}

template <uint32_t G> void load_mem(Batch& b, uint32_t reg, uint64_t addr) {
    MI_LOAD_REGISTER_MEM<G> m;
    m.RegisterAddress = reg, m.MemoryAddress = addr;
    put_cmd(b, m);
}

// INTERFACE_DESCRIPTOR_DATA Shared Local Memory Size. BDW: 4 KB blocks, a power of two;
// SKL/ICL: 1 is 1 KB, 2 is 2 KB up to 7 for 64 KB.
template <uint32_t G> uint32_t slm_code(uint32_t bytes) {
    if (!bytes) return 0;
    if constexpr (G == 80) {
        uint32_t blocks = 1;
        while (blocks * 4096 < bytes) blocks *= 2;
        return blocks;
    } else {
        uint32_t c = 2;
        while (512u << c < bytes) ++c;
        return c;
    }
}

template <uint32_t G> bool compute_g(Device& d, Batch& b, const ComputeSetup& s) {
    const Render& r = *d.r3d;
    const eu::Program& p = s.cs->prog;
    ComputeThreads t;
    StageState st;
    uint32_t scratch = 0;
    if (!t.init(s) || t.n > hw_caps(d).cs_threads || !compute_surfaces<Hw<G>>(b, s, st, scratch)) return false;
    base_addresses<G>(b, scratch); // in 3D, where the batch before has left the pipeline

    bool copied = false;
    if (!compute_payload(b, s, t, st.push, copied, copy_dword<G>)) return false;
    // PIPELINE_SELECT: caches flushed with a stall, then the read caches invalidated
    end_of_pipe<G>(b, scratch);
    PIPE_CONTROL<G> inv;
    inv.CommandStreamerStallEnable = inv.TextureCacheInvalidationEnable = inv.ConstantCacheInvalidationEnable = true;
    inv.StateCacheInvalidationEnable = inv.InstructionCacheInvalidateEnable = true;
    inv.PostSyncOperation = PIPE_CONTROL<G>::WriteImmediateData;
    pipe_control(b, inv, scratch);
    T3DSTATE_CC_STATE_POINTERS<G> none; // BDW vol 14 WaClearCCStatePriorPipelineSelect
    put_cmd(b, none);
    const bool slm = G < 110 && s.shared_bytes; // shared memory needs the SLM mode of L3 before ICL
    if (slm) l3_config<G>(b, kL3Slm, scratch);
    select_pipeline<G>(b, PIPELINE_SELECT<G>::GPGPU);
    stall<G>(b);

    MEDIA_VFE_STATE<G> vfe;
    vfe.MaximumNumberofThreads = vfe_threads(d);
    vfe.NumberofURBEntries = 2, vfe.URBEntryAllocationSize = G == 80 ? 1 : 2; // BDW U16-1, SKL and ICL U16
    vfe.CURBEAllocationSize = (t.regs + 1) & ~1u;
    if (p.scratch) {
        vfe.PerThreadScratchSpace = scratch_code(r.scratch_thread[kScratchCs]);
        vfe.ScratchSpaceBasePointer = r.scratch[kScratchCs].gtt;
    }
    put_cmd(b, vfe);
    if (t.regs) {
        MEDIA_CURBE_LOAD<G> c;
        c.CURBETotalDataLength = (t.regs * 32 + kCurbeAlign - 1) & ~(kCurbeAlign - 1), c.CURBEDataStartAddress = st.push;
        put_cmd(b, c);
    }
    INTERFACE_DESCRIPTOR_DATA<G> idd;
    idd.KernelStartPointer = s.cs->ksp;
    idd.SamplerCount = sampler_count(st.nsamp), idd.SamplerStatePointer = st.samplers;
    idd.BindingTableEntryCount = st.nbt < 31 ? st.nbt : 31, idd.BindingTablePointer = st.bt;
    idd.ConstantURBEntryReadLength = t.ids, idd.CrossThreadConstantDataReadLength = p.push_regs;
    idd.NumberofThreadsinGPGPUThreadGroup = t.n;
    // BDW: "If SLMSize > 0, then a barrier must also be allocated" (vol 2d INTERFACE_DESCRIPTOR_DATA)
    idd.SharedLocalMemorySize = slm_code<G>(s.shared_bytes), idd.BarrierEnable = p.barrier || (G == 80 && s.shared_bytes);
    MEDIA_INTERFACE_DESCRIPTOR_LOAD<G> load;
    load.InterfaceDescriptorTotalLength = INTERFACE_DESCRIPTOR_DATA<G>::kLength * 4;
    load.InterfaceDescriptorDataStartAddress = b.state_of(idd, 64);
    put_cmd(b, load);

    if (s.indirect)
        indirect_counts<MI_MATH<G>, MI_MATH_ALU_INSTRUCTION<G>, MI_LOAD_REGISTER_REG<G>, MI_PREDICATE<G>>(b, s.indirect, load_mem<G>, lri<G>);
    if (s.count) store_counter<G>(b, kCountDispatched, s.count); // after the stall above
    put_cmd(b, compute_walker<GPGPU_WALKER<G>>(s, t));
    put_cmd(b, MEDIA_STATE_FLUSH<G>{}); // BDW vol 2b: after a walker

    // writes of the shaders in memory before the next batch, read caches invalidated before the next pipeline
    stall<G>(b);
    PIPE_CONTROL<G> fl;
    fl.CommandStreamerStallEnable = fl.DCFlushEnable = true;
    fl.PostSyncOperation = PIPE_CONTROL<G>::WriteImmediateData;
    pipe_control(b, fl, scratch);
    if (s.count) store_counter<G>(b, kCountDispatched, s.count + 8);
    PIPE_CONTROL<G> inv2;
    inv2.CommandStreamerStallEnable = inv2.DCFlushEnable = true;
    inv2.TextureCacheInvalidationEnable = inv2.ConstantCacheInvalidationEnable = inv2.StateCacheInvalidationEnable = true;
    inv2.InstructionCacheInvalidateEnable = true;
    put_cmd(b, inv2);
    if (slm) l3_config<G>(b, kL3Default, scratch);
    select_pipeline<G>(b, PIPELINE_SELECT<G>::_3D);
    return !b.oom;
}

} // namespace

bool emit_compute(Device& d, Batch& b, const ComputeSetup& s) {
    return by_gen(d, [&](auto g) { return compute_g<decltype(g)::kG>(d, b, s); });
}

} // namespace fb::gen8
