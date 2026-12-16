// Intel Xe (DG1) compute: one complete media pipeline state set and GPGPU_WALKER per dispatch
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Gfx12.0 runs compute shaders on the media pipeline. Packets and flushes follow Mesa anv (genX_cmd_compute.c) and iris
// (iris_upload_gpgpu_walker).

#include "render_cmd.h"
#include "regs.h"

namespace fb::xe {

namespace {

using namespace gx;

constexpr uint32_t kCurbeAlign = 64; // bytes, of MEDIA_CURBE_LOAD data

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

uint32_t alu(uint32_t op, uint32_t a, uint32_t b) {
    MI_MATH_ALU_INSTRUCTION i;
    i.ALUOpcode = op, i.Operand1 = a, i.Operand2 = b;
    uint32_t w;
    i.pack(&w);
    return w;
}

// Workgroup counts the GPU reads; the predicate is true when all of them are in range (pipe::kMaxGroups).
void indirect_counts(Batch& b, uint64_t addr) {
    using A = MI_MATH_ALU_INSTRUCTION;
    static_assert(gpu::pipe::kMaxGroups == 0xffff);
    for (uint32_t k = 0; k < 3; ++k) {
        MI_LOAD_REGISTER_MEM m;
        m.RegisterAddress = reg::kGpgpuDispatchDimX + 4 * k, m.MemoryAddress = addr + 4 * k;
        put_cmd(b, m);
        m.RegisterAddress = reg::kCsGpr + 8 * k;
        put_cmd(b, m);
    }
    for (uint32_t k = 0; k < 4; ++k) lri(b, reg::kCsGpr + 8 * k + 4, 0);
    lri(b, reg::kCsGpr + 8 * 3, ~gpu::pipe::kMaxGroups);
    const uint32_t math[] = {
        alu(A::MI_ALU_LOAD, A::MI_ALU_SRCA, A::MI_ALU_REG0),  alu(A::MI_ALU_LOAD, A::MI_ALU_SRCB, A::MI_ALU_REG1),
        alu(A::MI_ALU_OR, 0, 0),                              alu(A::MI_ALU_STORE, A::MI_ALU_REG0, A::MI_ALU_ACCU),
        alu(A::MI_ALU_LOAD, A::MI_ALU_SRCA, A::MI_ALU_REG0),  alu(A::MI_ALU_LOAD, A::MI_ALU_SRCB, A::MI_ALU_REG2),
        alu(A::MI_ALU_OR, 0, 0),                              alu(A::MI_ALU_STORE, A::MI_ALU_REG0, A::MI_ALU_ACCU),
        alu(A::MI_ALU_LOAD, A::MI_ALU_SRCA, A::MI_ALU_REG0),  alu(A::MI_ALU_LOAD, A::MI_ALU_SRCB, A::MI_ALU_REG3),
        alu(A::MI_ALU_AND, 0, 0),                             alu(A::MI_ALU_STORE, A::MI_ALU_REG0, A::MI_ALU_ACCU),
    };
    constexpr uint32_t kMath = sizeof(math) / 4;
    MI_MATH m;
    m.DWordLength = 1 + kMath - MI_MATH::kBias;
    put_cmd(b, m);
    if (uint32_t* p = b.dw(kMath))
        for (uint32_t k = 0; k < kMath; ++k) p[k] = math[k];
    for (uint32_t k = 0; k < 8; k += 4) {
        MI_LOAD_REGISTER_REG r;
        r.SourceRegisterAddress = reg::kCsGpr + k, r.DestinationRegisterAddress = reg::kMiPredicateSrc0 + k;
        put_cmd(b, r);
        lri(b, reg::kMiPredicateSrc1 + k, 0);
    }
    MI_PREDICATE p;
    p.LoadOperation = MI_PREDICATE::LOAD_LOAD, p.CombineOperation = MI_PREDICATE::COMBINE_SET;
    p.CompareOperation = MI_PREDICATE::COMPARE_SRCS_EQUAL;
    put_cmd(b, p);
}

uint32_t slm_code(uint32_t bytes) { // 1: 1 KB, 2: 2 KB ..
    uint32_t c = bytes ? 1 : 0;
    while (c && 512u << c < bytes) ++c;
    return c;
}

bool surface(Batch& b, const StageState& st, uint32_t bti, const HwSurf* typed, const HwCbuf* raw) {
    uint32_t* q = nullptr;
    const uint32_t off = b.alloc(64, 64, &q);
    if (!q) return false;
    if (typed) fill_rss(q, *typed, false);
    else fill_raw(q, raw->addr, raw->bytes);
    b.state[st.bt / 4 + bti] = off;
    return true;
}

} // namespace

bool emit_compute(Device& d, Batch& b, const ComputeSetup& s) {
    const Render& r = *d.r3d;
    const eu::Program& p = s.cs->prog;
    const uint32_t* size = s.local_size;
    const uint32_t items = size[0] * size[1] * size[2], threads = (items + p.simd - 1) / p.simd;
    if (!items || threads > eu::kMaxCsThreads) return false;

    StageState st;
    st.nbt = bt_entries(p, false, 0);
    for (uint32_t k = 0; k < eu::kMaxBufs; ++k)
        if (s.buf_mask >> k & 1 && eu::kBtBuf + k >= st.nbt) st.nbt = eu::kBtBuf + k + 1;
    if (s.image_end > st.nbt) st.nbt = s.image_end;
    uint32_t* q = nullptr;
    st.bt = b.alloc((st.nbt ? st.nbt : 1) * 4, 32, &q); // first: 64 KB offsets from the surface state base
    const uint32_t scratch = b.alloc(16, 16, &q), null_ss = b.alloc(64, 64, &q);
    if (!q) return false;
    HwSurf none;
    none.type = kSurftypeNull;
    fill_rss(q, none, false);
    if (!stage_surfaces(b, s.stage, p, null_ss, st)) return false;
    for (uint32_t k = 0; k < eu::kMaxBufs; ++k)
        if (s.buf[k].bytes && !surface(b, st, eu::kBtBuf + k, nullptr, &s.buf[k])) return false;
    for (const ComputeSetup::ImageSurf& i : s.images)
        if (!surface(b, st, i.bti, &i.surf, nullptr)) return false;

    // SBA has no effect while the GPGPU pipeline is selected (Wa_1607854226)
    base_addresses(b, scratch);

    // push constants of all threads, then the local invocation ids of each
    const uint32_t ids = static_cast<uint32_t>(__builtin_popcount(p.local_ids));
    const uint32_t regs = p.push_regs + ids * threads;
    if (regs) st.push = b.alloc((regs * 32 + 63) & ~63u, kCurbeAlign, &q);
    if (b.oom) return false;
    bool copied = false;
    push_constants(b, p, s.stage.cb, {reinterpret_cast<const uint8_t*>(s.driver), 0, sizeof(s.driver)}, st.push, copied);
    if (s.indirect)
        for (uint32_t k = 0; k < p.push.size(); ++k)
            for (uint32_t c = 0; c < 3 && p.push[k].binding == eu::kDriverCb && !p.push[k].vec4; ++c) {
                MI_COPY_MEM_MEM m;
                m.DestinationMemoryAddress = st.push + 16 * k + 4 * c, m.SourceMemoryAddress = s.indirect + 4 * c;
                if (uint32_t* x = put_cmd(b, m)) b.reloc_cmd(x + 1);
                copied = true;
            }
    uint32_t at = st.push / 4 + p.push_regs * 8;
    for (uint32_t i = 0; ids && i < threads * p.simd; i += p.simd)
        for (uint32_t k = 0; k < 3; ++k) {
            if (!(p.local_ids >> k & 1)) continue;
            for (uint32_t l = 0; l < p.simd; ++l) {
                const uint32_t n = i + l, id = k == 0 ? n % size[0] : k == 1 ? n / size[0] % size[1] : n / (size[0] * size[1]);
                b.state[at + l / 2] |= (id & 0xffff) << 16 * (l & 1);
            }
            at += 8;
        }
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
    vfe.CURBEAllocationSize = (regs + 1) & ~1u;
    if (p.scratch) {
        vfe.PerThreadScratchSpace = scratch_code(r.scratch_thread[kScratchCs]);
        vfe.ScratchSpaceBasePointer = r.scratch[kScratchCs].gtt;
    }
    put_cmd(b, vfe);
    if (regs) {
        MEDIA_CURBE_LOAD c;
        c.CURBETotalDataLength = (regs * 32 + 63) & ~63u, c.CURBEDataStartAddress = st.push;
        put_cmd(b, c);
    }
    INTERFACE_DESCRIPTOR_DATA idd;
    idd.KernelStartPointer = s.cs->ksp, idd.ThreadPreemptionDisable = true;
    idd.SamplerCount = sampler_count(st.nsamp), idd.SamplerStatePointer = st.samplers;
    idd.BindingTableEntryCount = st.nbt < 31 ? st.nbt : 31, idd.BindingTablePointer = st.bt;
    idd.ConstantURBEntryReadLength = ids, idd.CrossThreadConstantDataReadLength = p.push_regs;
    idd.NumberofThreadsinGPGPUThreadGroup = threads;
    idd.SharedLocalMemorySize = slm_code(s.shared_bytes), idd.BarrierEnable = p.barrier;
    MEDIA_INTERFACE_DESCRIPTOR_LOAD load;
    load.InterfaceDescriptorTotalLength = INTERFACE_DESCRIPTOR_DATA::kLength * 4;
    load.InterfaceDescriptorDataStartAddress = b.state_of(idd, 64);
    put_cmd(b, load);

    GPGPU_WALKER w;
    if (s.indirect) {
        indirect_counts(b, s.indirect);
        w.IndirectParameterEnable = w.PredicateEnable = true;
    } else {
        w.ThreadGroupIDXDimension = s.groups[0], w.ThreadGroupIDYDimension = s.groups[1], w.ThreadGroupIDZDimension = s.groups[2];
    }
    const uint32_t last = items % p.simd ? items % p.simd : p.simd;
    w.SIMDSize = p.simd == 16 ? GPGPU_WALKER::SIMD16 : GPGPU_WALKER::SIMD8;
    w.ThreadWidthCounterMaximum = threads - 1;
    w.RightExecutionMask = (1u << last) - 1, w.BottomExecutionMask = ~0u;
    put_cmd(b, w);
    put_cmd(b, MEDIA_STATE_FLUSH{});

    // write caches flushed and read caches invalidated before the next pipeline is selected
    flush_writes(b, scratch);
    PIPE_CONTROL inv;
    inv.TextureCacheInvalidationEnable = inv.ConstantCacheInvalidationEnable = inv.StateCacheInvalidationEnable = true;
    inv.InstructionCacheInvalidateEnable = true, inv.CommandStreamerStallEnable = true;
    put_cmd(b, inv);
    select_pipeline(b, PIPELINE_SELECT::_3D);
    return !b.oom;
}

} // namespace fb::xe
