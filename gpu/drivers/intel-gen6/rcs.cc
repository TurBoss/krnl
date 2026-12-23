// Intel Gen6 to Gen7.5 render engine (Sandy Bridge, Ivy Bridge and Haswell): workarounds, L3 partitions, 3D pipeline selection
// and self-test
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "render_cmd7.h"
#include "gen70_genxml.h"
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

// i915 of Linux 7.2: intel_clock_gating.c:255 ivb_init_clock_gating(), gt/intel_workarounds.c:1098 ivb_gt_workarounds_init(),
// :347 gen7_ctx_workarounds_init() and :2235 rcs_engine_wa_init()
void ivb_workarounds(Device& d) {
    d.wr(reg::kRowChicken2, intel::masked_en(1u << 0)); // DOP clock gating off, GT2 has the register twice
    if (d.chip->gt > 1) d.wr(reg::kRowChicken2Gt2, intel::masked_en(1u << 0));
    d.wr(reg::kUcgCtl2, 1u << 13);                // WaDisableRCZUnitClockGating
    d.rmw(reg::kSqChickenMbc, 0, 1u << 11);       // WaCatErrorRejectionIssue
    d.rmw(reg::kMbcSnpcr, 3u << 21, 1u << 21);    // medium snoop of the last level cache
    d.wr(reg::kCommonSliceChicken1, intel::masked_dis(1u << 10)); // WaDisableRHWOOptimizationForRenderHang
    d.wr(reg::kL3CntlReg1, 0x3c47ff8c);           // WaApplyL3ControlAndL3ChickenMode
    d.wr(reg::kL3ChickenMode, 0x20000000);
    d.rmw(reg::kL3SqcReg4, 1u << 27, 0);          // WaForceL3Serialization
    d.wr(reg::kRcsBase + reg::kInstpm, intel::masked_en(1u << 7)); // ordered constant buffers
    d.wr(reg::kCacheMode0, intel::masked_dis(1u << 0)); // WaDisable_RenderCache_OperationalFlush
    d.wr(reg::kCacheMode1, intel::masked_en(1u << 6));  // WaDisable4x2SubspanOptimization
    d.wr(reg::kChicken3d3, intel::masked_en(1u << 10)); // WaDisableEarlyCull
    d.rmw(reg::kFfThreadMode, 0x77070, 0);        // WaVSThreadDispatchOverride: the hardware schedules
    if (d.chip->gt == 1) d.wr(reg::kHalfSliceChicken1, intel::masked_en(1u << 3)); // WaDisablePSDDualDispatchEnable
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

void emit_l3(Engine& e) {
    constexpr uint32_t kDcFlush = 1u << 5, kReadOnly = 1u << 11 | 1u << 10 | 1u << 3 | 1u << 2;
    const auto load = [&](uint32_t reg, uint32_t v) {
        MI_LOAD_REGISTER_IMM l;
        l.RegisterOffset = reg, l.DataDWord = v;
        emit(e, l);
    };
    const auto dc = [&] { pipe_control(e, kDcFlush | reg::kPcCsStall); };
    const auto invalidate = [&] { pipe_control(e, kReadOnly | reg::kPcCsStall | reg::kPcScoreboardStall); };
    if (e.d->hsw()) l3_partitions<L3SQCREG1, L3CNTLREG2, L3CNTLREG3>(false, dc, invalidate, load);
    else l3_partitions<gx70::L3SQCREG1, gx70::L3CNTLREG2, gx70::L3CNTLREG3>(false, dc, invalidate, load);
}

enum : uint32_t { kDraws, kRest, kContexts };
constexpr uint32_t kHswContext = 17 * kPage, kContextDwords = 48; // HSW_CXT_TOTAL_SIZE of i915

// Ivy Bridge reports the size in 64 bytes: extended and vertex fetch state (i915 gt/intel_engine_cs.c:299)
uint32_t context_bytes(Device& d) {
    if (d.hsw()) return kHswContext;
    const uint32_t v = d.rd(reg::kCxtSizeGen7), size = ((v >> 9 & 0x7f) + (v & 0x3f)) * 64;
    return (size + kPage - 1) & ~(kPage - 1);
}

// On Haswell the other engines send no sleep messages meanwhile, and the store at the end gives the switch time
// (mi_set_context() of i915).
void emit_context(Engine& e, uint32_t index, uint32_t flags) {
    static constexpr uint32_t kOthers[] = {reg::kBcsBase, reg::kVcsBase, reg::kVecsBase};
    const auto sleep_messages = [&](bool on) {
        for (uint32_t base : kOthers) {
            MI_LOAD_REGISTER_IMM l;
            l.RegisterOffset = base + reg::kPsmiCtl;
            l.DataDWord = on ? intel::masked_dis(reg::kPsmiNoSleepMsg) : intel::masked_en(reg::kPsmiNoSleepMsg);
            emit(e, l);
        }
    };
    const bool hsw = e.d->hsw();
    ring_emit(e, reg::kMiArbOnOff);
    if (hsw) sleep_messages(false);
    ring_emit(e, reg::kMiNoop);
    ring_emit(e, reg::kMiSetContext);
    const uint32_t at = static_cast<uint32_t>(e.contexts.gtt + index * (e.contexts.size / kContexts));
    ring_emit(e, at | reg::kCtxGtt | reg::kCtxSaveExt | flags);
    ring_emit(e, reg::kMiNoop);
    if (hsw) sleep_messages(true);
    MI_STORE_REGISTER_MEM m;
    m.UseGlobalGTT = true, m.RegisterAddress = (hsw ? reg::kVecsBase : reg::kRcsBase) + reg::kPsmiCtl;
    m.MemoryAddress = e.hws.gtt + kHwsScratch;
    emit(e, m);
    ring_emit(e, reg::kMiArbOnOff | 1u);
}

void emit_basics(Engine& e) {
    emit(e, PIPELINE_SELECT{});
    emit(e, STATE_SIP{});
    if (e.d->gen7()) emit_l3(e);
}

// First commands after every start of the ring
bool setup(Device& d) {
    Engine& e = *d.rcs;
    if (d.snb()) snb_workarounds(d);
    else if (d.hsw()) hsw_workarounds(d);
    else ivb_workarounds(d);
    if (!ring_begin(e, 96 + (e.contexts ? 2 * kContextDwords + 64 : 0))) return false;
    pipe_control(e, reg::kPcFlush | reg::kPcCsStall);
    pipe_control(e, reg::kPcInvalidate | reg::kPcCsStall | reg::kPcScoreboardStall);
    if (e.contexts && !e.rest_saved) emit_context(e, kRest, reg::kCtxNoRestore), emit_basics(e);
    if (e.contexts) emit_context(e, kDraws, reg::kCtxNoRestore); // saves the other one
    e.rest_saved = !!e.contexts;
    emit_basics(e);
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

// The state that draws leave does not come back from RC6: the first stall after the wake never ends. i915 sleeps in its
// kernel context, too.
bool rcs_park(Device& d) {
    if (!d.rcs || !d.rcs->contexts || d.rcs->setup_due) return true;
    if (!ring_begin(*d.rcs, kContextDwords + 8)) return false;
    pipe_control(*d.rcs, reg::kPcFlush | reg::kPcCsStall);
    emit_context(*d.rcs, kRest, reg::kCtxRestoreExt);
    ring_submit(*d.rcs);
    return engine_idle(*d.rcs);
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
    auto* e = gpu::make<Engine>();
    if (!e) return d.fail("rcs: out of memory");
    d.rcs = e;
    e->name = "rcs", e->base = reg::kRcsBase, e->reset = reg::kResetRender, e->render = true;
    e->hws_pga = d.gen7() ? reg::kRcsHwsPgaGen7 : reg::kRcsBase + reg::kHwsPgaGen6, e->setup = setup;
    const uint32_t context = d.gen7() ? context_bytes(d) : 0;
    if (d.gen7() && !context) return d.fail("rcs: no context size");
    if (context && !sysmem_alloc(d, e->contexts, kContexts * context)) return d.fail("rcs: out of memory");
    if (engine_start(d, *e) && self_test(d)) return true;
    e->ok = false;
    return false;
}

} // namespace fb::gen6
