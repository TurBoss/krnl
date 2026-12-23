// Intel Ivy Bridge and Haswell compute: one complete media pipeline state set and GPGPU_WALKER per dispatch
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Packets and flushes follow Mesa anv (genX_cmd_buffer.c, genX_pipeline.c) for verx10 75, crocus for 70.

#include "render_cmd7.h"
#include "drivers/intel-common/render_compute.h"
#include "render_gen.h"

namespace fb::gen6::GEN6_GEN {

namespace {

using namespace gx;

// Ivy Bridge has no constants for all threads of a group: each thread gets the push constants with its local ids
constexpr bool kCrossThread = GEN6_VERX10 == 75;

// Of the device; Haswell's are per subslice
uint32_t vfe_threads(const Device& d) { return GEN6_VERX10 == 75 ? 70 * subslices(d) : hw_caps(d).cs_threads; }

// Ivy Bridge counts 1 KiB steps up to 12 KiB, Haswell powers of two from 2 KiB (crocus_state.c, MEDIA_VFE_STATE)
bool vfe_scratch(uint32_t bytes, uint32_t& code) {
    if (GEN6_VERX10 == 75) return code = static_cast<uint32_t>(__builtin_ctz(bytes)) - 11, true;
    code = bytes / 1024 - 1;
    return code < 12;
}

void lri(Batch& b, uint32_t reg, uint32_t v) {
    MI_LOAD_REGISTER_IMM l;
    l.RegisterOffset = reg, l.DataDWord = v;
    put_cmd(b, l);
}

void stall(Batch& b) {
    PIPE_CONTROL pc;
    pc.CommandStreamerStallEnable = pc.StallAtPixelScoreboard = true;
    flush(b, pc);
}

void invalidate(Batch& b) {
    PIPE_CONTROL pc;
    pc.TextureCacheInvalidationEnable = pc.ConstantCacheInvalidationEnable = pc.StateCacheInvalidationEnable = true;
    pc.InstructionCacheInvalidateEnable = pc.CommandStreamerStallEnable = pc.StallAtPixelScoreboard = true;
    flush(b, pc);
}

void partitions(Batch& b, bool slm) {
    const auto dc = [&] {
        PIPE_CONTROL pc;
        pc.DCFlushEnable = pc.CommandStreamerStallEnable = true;
        flush(b, pc);
    };
    l3_partitions(slm, dc, [&] { invalidate(b); }, [&](uint32_t reg, uint32_t v) { lri(b, reg, v); });
}

void select_pipeline(Batch& b, uint32_t pipeline) {
    PIPELINE_SELECT s;
    s.PipelineSelection = pipeline;
    put_cmd(b, s);
}

uint32_t slm_code(uint32_t bytes) { // a power of two in units of 4 KB
    uint32_t c = bytes ? 1 : 0;
    while (c * 4096 < bytes) c *= 2;
    return c;
}

#if GEN6_VERX10 == 75
// A walker with a count of 0 does not end (PRM volume 7, GPGPU Indirect Dispatch). Clears the predicate of indirect_counts() for it,
// whose high halves of the sources are 0.
void skip_empty(Batch& b, uint64_t counts) {
    MI_PREDICATE c;
    c.CompareOperation = MI_PREDICATE::COMPARE_FALSE, c.CombineOperation = MI_PREDICATE::COMBINE_OR, c.LoadOperation = MI_PREDICATE::LOAD_LOADINV;
    put_cmd(b, c);
    c.CompareOperation = MI_PREDICATE::COMPARE_SRCS_EQUAL;
    for (uint32_t k = 0; k < 3; ++k) {
        load_mem(b, kMiPredicateSrc0, counts + 4 * k);
        c.LoadOperation = k < 2 ? MI_PREDICATE::LOAD_LOAD : MI_PREDICATE::LOAD_LOADINV;
        put_cmd(b, c);
    }
}
#endif

} // namespace

bool compute7(Device& d, Batch& b, const ComputeSetup& s) {
    const Render& r = *d.r3d;
    const eu::Program& p = s.cs->prog;
    ComputeThreads t;
    StageState st;
    uint32_t scratch = 0, scratch_size = 0;
    if (!t.init(s, kCrossThread) || !compute_surfaces<Hw>(b, s, st, scratch, table_entries(p, 0)) || !scratch_surface(r, b, p, kScratchCs, st))
        return false;
    if (p.scratch && !vfe_scratch(r.scratch_thread[kScratchCs], scratch_size)) return no(d, "scratch size");

    emit_base(b);
    bool copied = false;
    if (!compute_payload(b, s, t, st.push, copied, copy_dword)) return false;
    if (s.shared_bytes) partitions(b, true);
    end_of_pipe(b);
    invalidate(b);
    select_pipeline(b, PIPELINE_SELECT::GPGPU);

    stall(b); // required before MEDIA_VFE_STATE
    MEDIA_VFE_STATE vfe;
    vfe.MaximumNumberofThreads = vfe_threads(d) - 1, vfe.GPGPUMode = true;
    vfe.BypassGatewayControl = MEDIA_VFE_STATE::BypassingOpenGatewayCloseGatewayprotocol;
    vfe.ResetGatewayTimer = MEDIA_VFE_STATE::Resettingrelativetimerandlatchingtheglobaltimestamp;
    vfe.CURBEAllocationSize = (t.regs + 1) & ~1u;
    vfe.PerThreadScratchSpace = scratch_size; // unlike the other stages
    put_cmd(b, vfe);
    if (t.regs) {
        MEDIA_CURBE_LOAD c;
        c.CURBETotalDataLength = (t.regs * 32 + 63) & ~63u, c.CURBEDataStartAddress = st.push;
        put_cmd(b, c);
    }
    INTERFACE_DESCRIPTOR_DATA idd;
    idd.KernelStartPointer = s.cs->ksp;
    idd.SamplerCount = sampler_count(st.nsamp), idd.SamplerStatePointer = st.samplers;
    const uint32_t used = bt_entries(p, false, 0, s.stage.image_end);
    idd.BindingTableEntryCount = used < 31 ? used : 31, idd.BindingTablePointer = st.bt;
#if GEN6_VERX10 == 75
    idd.ConstantURBEntryReadLength = t.ids, idd.CrossThreadConstantDataReadLength = p.push_regs;
#else
    idd.ConstantURBEntryReadLength = p.push_regs + t.ids;
#endif
    idd.NumberofThreadsinGPGPUThreadGroup = t.n;
    idd.SharedLocalMemorySize = slm_code(s.shared_bytes), idd.BarrierEnable = p.barrier;
    MEDIA_INTERFACE_DESCRIPTOR_LOAD load;
    load.InterfaceDescriptorTotalLength = INTERFACE_DESCRIPTOR_DATA::kLength * 4;
    load.InterfaceDescriptorDataStartAddress = b.state_of(idd, 64);
    put_cmd(b, load);

#if GEN6_VERX10 == 75
    if (s.indirect) {
        const auto from = [](Batch& to, uint32_t reg, uint64_t addr) { load_mem(to, reg, addr); };
        indirect_counts<MI_MATH, MI_MATH_ALU_INSTRUCTION, MI_LOAD_REGISTER_REG, MI_PREDICATE>(b, s.indirect, from, lri);
        skip_empty(b, s.indirect);
    }
#else
    if (s.indirect) return no(d, "indirect dispatch"); // HwCaps::cs_indirect
#endif
    const auto count = [&](uint64_t addr) {
        for (uint32_t k = 0; k < 8; k += 4) store_reg(b, stat_register(kCountDispatched) + k, addr + k);
    };
    if (s.count) count(s.count); // end_of_pipe() or stall() came before
    put_cmd(b, compute_walker<GPGPU_WALKER>(s, t));
    put_cmd(b, MEDIA_STATE_FLUSH{});

    // what the shaders wrote is in memory before the 3D pipeline and its partitions come back
    end_of_pipe(b);
    if (s.count) count(s.count + 8);
    invalidate(b);
    if (s.shared_bytes) partitions(b, false);
    select_pipeline(b, PIPELINE_SELECT::_3D);
    return !b.oom;
}

} // namespace fb::gen6::GEN6_GEN
