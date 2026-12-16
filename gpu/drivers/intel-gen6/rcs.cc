// Intel Gen6 to Gen7.5 render engine (Sandy Bridge and Haswell): workarounds, L3 partitions, 3D pipeline selection and self-test
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/intel-common/render.h"
#include "gen75_genxml.h"
#include "regs.h"
#include "core/mem.h"

namespace fb::gen6 {

using namespace gx75;

namespace {

// hsw_init_clock_gating(), intel_gt_init_hw(), hsw_gt_workarounds_init() and rcs_engine_wa_init() of i915
void hsw_workarounds(Device& d) {
    d.rmw(reg::kSqChickenMbc, 0, 1u << 11);       // WaCatErrorRejectionIssue
    d.rmw(reg::kEcochk, 0, 1u << 6);              // WaSwitchSolVfFArbitrationPriority
    if (d.rd(reg::kEdramCap) & 1) d.rmw(reg::kIdicr, 0, 0xfu << 16);
    d.wr(reg::kPredicateResult2, d.chip->gt == 3 ? 1 : 0); // both slices are on
    d.wr(reg::kScratch1, 1u << 27);               // data atomics do not work in the L3 cache
    d.wr(reg::kRowChicken3, intel::masked_en(1u << 6));
    d.rmw(reg::kFfThreadMode, reg::kFfVsRefCnt, 0); // WaVSRefCountFullforceMissDisable
    d.wr(reg::kHalfSliceChicken3, intel::masked_en(1u << 9)); // WaSampleCChickenBitEnable
    d.wr(reg::kCacheMode0, intel::masked_dis(1u << 2));
    d.wr(reg::kRcsMode, intel::masked_en(reg::kGfxTlbExplicit | reg::kGfxReplay) | intel::masked_dis(reg::kGfxPpgtt));
    d.wr(reg::kGtMode, (1u << 9 | 1u << 7) << 16 | 1u << 9); // 16x4 pixel hashing
    d.wr(reg::kRcsMiMode, intel::masked_en(1u << 14)); // WaDisableAsyncFlipPerfMode
}

// gen6_init_clock_gating(), gen6_ctx_workarounds_init() and rcs_engine_wa_init() of i915
void snb_workarounds(Device& d) {
    d.rmw(reg::kUcgCtl1, 0, 1u << 5 | 1u << 7);   // clocks of the blitter unit and the command streamer
    d.wr(reg::kUcgCtl2, 1u << 12 | 1u << 11);     // WaDisableRCPBUnitClockGating, WaDisableRCCUnitClockGating
    d.wr(reg::kRcsBase + reg::kInstpm, intel::masked_en(1u << 7)); // ordered constant buffers
    d.wr(reg::kCacheMode0Gen6, intel::masked_dis(1u << 0));
    d.wr(reg::kRcsModeGen6, intel::masked_en(reg::kGfxTlbExplicit) | intel::masked_dis(reg::kGfxPpgtt));
    d.wr(reg::kChicken3d, intel::masked_en(1u << 10)); // WaDisableHiZPlanesWhenMSAAEnabled
    d.wr(reg::kChicken3d3, intel::masked_en(1u << 5 | 1u << 1)); // no fast clip, no pipelined attribute fetch
    d.wr(reg::kGtModeGen6, (1u << 9 | 1u << 7) << 16 | 1u << 9); // 16x4 pixel hashing
    d.wr(reg::kRcsMiMode, intel::masked_en(1u << 14 | 1u << 6)); // WaDisableAsyncFlipPerfMode, WaTimedSingleVertexDispatch
}

template <class T> void emit(Engine& e, const T& s) {
    uint32_t w[T::kLength];
    s.pack(w);
    for (uint32_t v : w) ring_emit(e, v);
}

template <class T> void load(Engine& e, const T& r) {
    MI_LOAD_REGISTER_IMM l;
    l.RegisterOffset = T::kNum;
    r.pack(&l.DataDWord);
    emit(e, l);
}

// Half of the L3 cache becomes URB, the rest caches what shaders only read (intel_l3_config.c, crocus setup_l3_config).
// The partitions change while nothing runs and the caches are empty.
void emit_l3(Engine& e) {
    constexpr uint32_t kUrbWays = 32, kReadWays = 32;
    constexpr uint32_t kDcFlush = 1u << 5, kReadOnly = 1u << 11 | 1u << 10 | 1u << 3 | 1u << 2;
    pipe_control(e, kDcFlush | reg::kPcCsStall);
    pipe_control(e, kReadOnly | reg::kPcCsStall | reg::kPcScoreboardStall);
    pipe_control(e, kDcFlush | reg::kPcCsStall);
    L3SQCREG1 q;
    q.ConvertDC_UC = true;
    q.L3SQGeneralPriorityCreditInitialization = L3SQCREG1::SQGPCI_DEFAULT;
    q.L3SQHighPriorityCreditInitialization = L3SQCREG1::SQHPCI_DEFAULT;
    load(e, q);
    L3CNTLREG2 c2;
    c2.URBAllocation = kUrbWays, c2.ROAllocation = kReadWays;
    load(e, c2);
    load(e, L3CNTLREG3{});
}

// First commands after every start of the ring
bool setup(Device& d) {
    Engine& e = *d.rcs;
    if (d.snb()) snb_workarounds(d);
    else hsw_workarounds(d);
    if (!ring_begin(e, 64)) return false;
    pipe_control(e, reg::kPcFlush | reg::kPcCsStall);
    pipe_control(e, reg::kPcInvalidate | reg::kPcCsStall | reg::kPcScoreboardStall);
    emit(e, PIPELINE_SELECT{});
    emit(e, STATE_SIP{});
    if (d.gen7()) emit_l3(e);
    ring_submit(e);
    return true;
}

// A batch buffer in driver memory stores a value with MI_STORE_DATA_IMM and one after the pipeline, the fence follows.
bool self_test(Device& d) {
    constexpr uint32_t kMagic = 0x3d75e1f0, kAt = 1024;
    Engine& e = *d.rcs;
    Mem m;
    if (!sysmem_alloc(d, m, kPage)) return d.fail("rcs: out of memory");
    auto* p = reinterpret_cast<volatile uint32_t*>(m.cpu);
    const auto to = static_cast<uint32_t>(m.gtt) + kAt;
    uint32_t n = 0;
    const auto put = [&](uint32_t v) { p[n++] = abi::cpu_to_le32(v); };
    const auto control = [&](uint32_t flags, uint32_t at = 0, uint32_t value = 0) {
        for (uint32_t v : pipe_control_words(d, flags, at, value).dw) put(v);
    };
    put(0x20u << 23 | 1u << 22 | 2), put(0), put(to), put(kMagic);
    control(reg::kPcCsStall | reg::kPcScoreboardStall);
    control(reg::kPcWrite | reg::kPcGtt, to + 16);
    control(reg::kPcFlush | reg::kPcCsStall | reg::kPcWrite | reg::kPcGtt, to + 8, ~kMagic);
    put(reg::kBatchEnd), put(0);
    wmb();
    bool ok = request_batch(e, m.gtt) && engine_idle(e);
    const uint32_t a = abi::le32_to_cpu(p[kAt / 4]), b = abi::le32_to_cpu(p[kAt / 4 + 2]);
    if (ok && (a != kMagic || b != ~kMagic)) {
        d.log("rcs: the test batch stored ", a, " and ", b);
        ok = false;
    }
    sysmem_free(d, m);
    return ok || d.fail("rcs: self-test failed");
}

} // namespace

// Sandy Bridge selects the global GTT in the address and lacks the flush of what the shaders store.
PipeControl pipe_control_words(const Device& d, uint32_t flags, uint32_t gtt, uint32_t value) {
    if (d.snb()) {
        if (flags & reg::kPcGtt) gtt |= reg::kPcGttGen6;
        flags &= ~(reg::kPcGtt | reg::kPcMediaClear | 1u << 7);
    }
    return {{reg::kPipeControl4, flags, gtt, value}};
}

void pipe_control(Engine& e, uint32_t flags, uint32_t gtt, uint32_t value) {
    for (uint32_t v : pipe_control_words(*e.d, flags, gtt, value).dw) ring_emit(e, v);
}

// The register counts in steps of 80 ns
uint32_t clock_hz(Device&) { return 12500000; }

bool clock_read(Device& d, uint64_t& ticks) {
    uint32_t hi, lo;
    do hi = d.rd(reg::kRcsTimestamp + 4), lo = d.rd(reg::kRcsTimestamp);
    while (hi != d.rd(reg::kRcsTimestamp + 4));
    ticks = uint64_t{hi} << 32 | lo;
    return true;
}

bool rcs_init(Device& d) {
    if (!d.snb() && !d.hsw()) return d.fail("rcs: unsupported generation");
    auto* e = gpu::make<Engine>();
    if (!e) return d.fail("rcs: out of memory");
    d.rcs = e;
    e->name = "rcs", e->base = reg::kRcsBase, e->reset = 1u << 1, e->render = true;
    e->hws_pga = d.gen7() ? reg::kRcsHwsPgaGen7 : reg::kRcsBase + reg::kHwsPgaGen6, e->setup = setup;
    if (engine_start(d, *e) && self_test(d)) return true;
    e->ok = false;
    return false;
}

} // namespace fb::gen6
