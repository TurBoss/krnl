// Intel Gen8 to Gen11 render engine: limits of the parts, the first commands of a context, the timestamp clock
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// Thread and URB numbers: BDW/SKL/ICL vol 4 Configurations and vol 2a/2b command fields; L3 and MOCS: vol 2c registers;
// workarounds: BDW vol 14. topology.cc has the slices, subslices and EUs from the fuses on Gen9 and ICL.

#include "render_cmd.h"
#include "regs.h"
#include "core/mem.h"

namespace fb::gen8 {

namespace {

using namespace gx;

constexpr uint32_t kTimestamp = 0x2358;        // BDW vol 2c TIMESTAMP, 36 bits
constexpr uint64_t kTimestampMask = (uint64_t{1} << 36) - 1;
constexpr uint32_t kGfxMocs0 = 0xc800;         // SKL vol 2c GFX_MOCS_0..62 of the render engine
constexpr uint32_t kLncfMocs0 = 0xb020;        // SKL vol 2c LNCFCMOCS0: L3 control of MOCS entries 0 and 1
constexpr uint32_t kSamplerMode = 0xe18c;      // ICL vol 2c SAMPLER_MODE, masked
constexpr uint32_t kIclCrystal = 0xd00;        // ICL vol 2c RPM_CONFIG0
constexpr uint32_t kIclSamplerLegacy1D = 0xe194; // ICL vol 5: bit 0 Sampler Legacy 1D Map Layout Disable

bool bdw_gt3(const Device& d) { return d.chip.device == 0x1626 || d.chip.device == 0x162b; }
bool bdw_gt2(const Device& d) { return d.chip.device == 0x1612 || d.chip.device == 0x1616 || d.chip.device == 0x161e; }

// BDW vol 4: EUs by device ID; CHV 2 subslices of 8; unlisted IDs as the smallest part
uint32_t bdw_eus(const Device& d) {
    if (d.chip.platform == Platform::kChv) return 16;
    switch (d.chip.device) {
    case 0x1612: case 0x161e: return 24;
    case 0x1616: return 23;
    case 0x1626: return 47;
    case 0x162b: return 48;
    default: return 12;
    }
}

uint32_t ones(uint32_t v) { return static_cast<uint32_t>(__builtin_popcount(v)); }
uint32_t top_bit(uint32_t v) { return v ? 32 - static_cast<uint32_t>(__builtin_clz(v)) : 1; } // highest bit + 1

void emit(Engine& e, const uint32_t* p, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) ring_emit(e, p[i]);
}
template <class C> void emit(Engine& e, const C& c) {
    uint32_t w[C::kLength];
    c.pack(w);
    emit(e, w, C::kLength);
}

// The first commands of a context, also after a reset: caches flushed, L3 split (BDW/SKL vol 7 L3 Cache and URB: flushes
// before), MOCS entry kMocsIndex, the workarounds of the context, the 3D pipeline
template <uint32_t G> bool setup_g(Device& d) {
    Engine& e = *d.rcs;
    if constexpr (G == 80) { // BDW vol 14: WaIncreaseTagClockTimer, WaDisableSDEUnitClockGating
        d.rmw(0xb10c, 0xfu << 20, 0x8u << 20);
        d.rmw(0x9430, 0, 1u << 14);
    }
    struct Lri {
        uint32_t reg, val;
    };
    Lri lri[4];
    uint32_t n = 0;
    lri[n++] = {kL3Cntl, G >= 110 ? kL3Icl : kL3Default};
    if constexpr (G >= 90) {
        // GFX_MOCS: LRU 3, LLC only, LLC cacheability from the PTE; LNCFCMOCS0: entry 0 L3 uncached, entry 1 write-back
        lri[n++] = {kGfxMocs0 + 4 * kMocsIndex, 3u << 4 | 1u << 2};
        lri[n++] = {kLncfMocs0, 3u << 20 | 1u << 4};
    }
    if constexpr (G >= 110) lri[n++] = {kSamplerMode, intel::masked_en(1u << 15)}; // ICL vol 2c SAMPLER_MODE: smallPL
    if constexpr (G == 80) lri[n++] = {0xe184, intel::masked_en(1u << 1)};        // WaDisableSamplerPowerBypass
    PIPE_CONTROL<G> flush, wb;
    flush.CommandStreamerStallEnable = flush.DCFlushEnable = flush.RenderTargetCacheFlushEnable = flush.DepthCacheFlushEnable = true;
    flush.TextureCacheInvalidationEnable = flush.ConstantCacheInvalidationEnable = flush.StateCacheInvalidationEnable = true;
    flush.InstructionCacheInvalidateEnable = true;
    wb.CommandStreamerStallEnable = wb.DCFlushEnable = true;
    PIPELINE_SELECT<G> sel;
    sel.PipelineSelection = PIPELINE_SELECT<G>::_3D, sel.MaskBits = 0x3;
    const uint32_t dwords = 2 * PIPE_CONTROL<G>::kLength + 1 + 2 * n + 1 + PIPE_CONTROL<G>::kLength + 1;
    if (!ring_begin(e, dwords + 1)) return false;
    emit(e, flush);
    emit(e, wb);
    ring_emit(e, pk::mi(0x22, 2 * n - 1)); // MI_LOAD_REGISTER_IMM of n registers
    for (uint32_t i = 0; i < n; ++i) ring_emit(e, lri[i].reg), ring_emit(e, lri[i].val);
    ring_emit(e, reg::kMiNoop);
    emit(e, wb);
    emit(e, sel);
    if (dwords & 1) ring_emit(e, reg::kMiNoop);
    if (d.r3d) d.r3d->d16 = -1;
    return request_end(e);
}

bool rcs_setup(Device& d) {
    return by_gen(d, [&](auto g) { return setup_g<decltype(g)::kG>(d); });
}

// ICL vol 5: true 1D surfaces need the legacy 1D layout off; the register is neither in the context nor documented in vol 2c
void icl_legacy_1d(Device& d) {
    d.rmw(kIclSamplerLegacy1D, 0, 1);
    if (!(d.rd(kIclSamplerLegacy1D) & 1)) d.wr(kIclSamplerLegacy1D, intel::masked_en(1));
    d.log("rcs: E194h ", d.rd(kIclSamplerLegacy1D));
}

} // namespace

uint32_t slices(const Device& d) {
    if (d.verx10() == 80) return bdw_gt3(d) ? 2 : 1;
    return d.topo.slice_mask ? ones(d.topo.slice_mask) : 1;
}

// BDW/SKL vol 7 L3 configurations: the URB has 48 ways of 2 KB in each bank, 96 KB a bank; SKL big cores have 4 banks in
// a slice of 3 subslices or more, 2 in others, BXT/GLK and CHV 2. ICL vol 4: 8 banks with 8 subslices, else 6, 64 KB each.
uint32_t urb_kb(const Device& d) {
    if (d.verx10() == 80) return d.chip.platform != Platform::kChv && (bdw_gt2(d) || bdw_gt3(d)) ? 384 : 192;
    if (d.icl()) return 64 * (d.topo.subslices >= 8 ? 8 : 6);
    if (d.chip.platform == Platform::kBxt || d.chip.platform == Platform::kGlk || !d.topo.slice_mask) return 192;
    uint32_t kb = 384;
    for (uint32_t s = 0; s < 3; ++s)
        if (d.topo.slice_mask >> s & 1 && ones(d.topo.subslice_mask >> (4 * s) & 0xf) < 3) kb = 192;
    return kb;
}

// The entries of a slice: the hardware multiplies them by the slices, the product stays in the range (3DSTATE_URB_VS)
UrbLimits urb_limits(const Device& d) {
    const uint32_t n = slices(d);
    return by_gen(d, [&](auto g) {
        using L = GenLimits<decltype(g)::kG>;
        // GS: 8 entries for SIMD8 dispatch (BDW vol 2b 3DSTATE_GS Dispatch Mode)
        return UrbLimits{urb_kb(d), 32, 64, L::vs_entries / n, 8, L::gs_entries / n};
    });
}

// Scratch is indexed by thread: the programmed maximum of a stage (SKL vol 7 Scratch Space), PS by PSD: BDW at most 6
// of 64 threads, SKL 64 for each subslice position, ICL 128 for each pair of 8; compute by FFTID over all positions,
// ICL with 8 threads an EU in the POR configuration (vol 2a MEDIA_VFE_STATE)
uint32_t scratch_ids(const Device& d, ScratchStage k) {
    const uint32_t v = d.verx10();
    const uint32_t vs = v == 80 ? GenLimits<80>::vs + 1 : v == 90 ? GenLimits<90>::vs + 1 : GenLimits<110>::vs + 1;
    switch (k) {
    case kScratchFs: return v == 80 ? 64 * 6 : v == 90 ? 64 * 4 * top_bit(d.topo.slice_mask) : 128 * 4;
    case kScratchGs: return v == 80 ? GenLimits<80>::gs_threads : v == 90 ? GenLimits<90>::gs_threads : GenLimits<110>::gs_threads;
    case kScratchCs: return v == 80 ? 3 * 8 * 7 * slices(d) : v == 90 ? 4 * 8 * 7 * top_bit(d.topo.slice_mask) : 8 * 8 * 8;
    case kScratchShared: return 1;
    default: return vs;
    }
}

// Range [0, EUs * threads - 1]; SKL vol 2a: the maximum for GPGPU, ICL: EUs * 8
uint32_t vfe_threads(const Device& d) {
    if (d.verx10() == 80) return bdw_eus(d) * 7 - 1;
    const uint32_t eus = d.topo.eus ? d.topo.eus : 12;
    return eus * (d.icl() ? 8 : 7) - 1;
}

// Only what the code here and the shader compiler implement for these generations
const HwCaps& hw_caps(const Device& d) {
    static constexpr HwCaps kBase = {
        .samples = 1 | 2 | 4 | 8, .system_copies = false, .int_borders = false, .edge_quads = false, .any_restart = false,
        .any_hiz = false, .logic_int = false, .polygon_ids = false, .sample_shading = true, .multi_viewport = true,
        .cull_distance = true, .statistics = true, .tessellation = false, .native_layout = true,
    };
    static constexpr HwCaps kGen8 = [] {
        HwCaps c = kBase;
        c.max_vs_rows = 10;  // BDW vol 2b 3DSTATE_URB_VS: entry size [0,9]
        c.raw_images = 4;    // typed image messages need Gfx9 in the shader compiler
        c.cs_threads = 28;   // IDD: threads of a subslice; the smallest assumed, 4 EUs of 7 threads
        c.ps_count_shift = 2; // BDW vol 2c PS_INVOCATION_COUNT counts 4 for a pixel
        return c;
    }();
    static constexpr HwCaps kGen9 = [] {
        HwCaps c = kBase;
        c.cs_threads = 42; // the smallest subslice assumed: 6 EUs of 7 threads
        return c;
    }();
    static constexpr HwCaps kGen11 = [] {
        HwCaps c = kBase;
        c.cs_threads = 56; // a subslice of 8 EUs, 7 threads each (IDD range [1,112])
        return c;
    }();
    return d.verx10() == 80 ? kGen8 : d.verx10() == 90 ? kGen9 : kGen11;
}

// BDW vol 2c TIMESTAMP: bits 38:3 of the 100 MHz ART; ICL vol 2c RPM_CONFIG0: crystal and the shift of the CTC.
// The SKL and CHV texts do not have the frequency: measured against the CPU clock.
uint32_t clock_hz(Device& d) {
    if (d.verx10() == 80 && d.chip.platform != Platform::kChv) return 12500000;
    if (d.icl()) {
        constexpr uint32_t kCrystal[4] = {24000000, 19200000, 38400000, 25000000};
        const uint32_t c = d.rd(kIclCrystal), sel = c >> 3 & 7;
        return sel < 4 ? kCrystal[sel] >> (3 - (c >> 1 & 3)) : 0;
    }
    uint64_t t0 = 0, t1 = 0;
    const uint64_t u0 = d.sys.now_us();
    if (!clock_read(d, t0)) return 0;
    d.sys.sleep_ms(20);
    const uint64_t u1 = d.sys.now_us();
    if (!clock_read(d, t1) || u1 <= u0) return 0;
    const uint64_t hz = ((t1 - t0) & kTimestampMask) * 1000000 / (u1 - u0);
    d.log("rcs: timestamp Hz measured ", hz);
    return static_cast<uint32_t>((hz + 500) / 1000 * 1000);
}

bool clock_read(Device& d, uint64_t& ticks) {
    uint32_t hi, lo;
    do hi = d.rd(kTimestamp + 4), lo = d.rd(kTimestamp);
    while (hi != d.rd(kTimestamp + 4));
    ticks = (uint64_t{hi} << 32 | lo) & kTimestampMask;
    return true;
}

bool rcs_init(Device& d) {
    auto* e = gpu::make<Engine>();
    if (!e) return d.fail("rcs: out of memory");
    e->name = "rcs", e->cls = EngineClass::kRender, e->base = reg::kRcsBase, e->reset = reg::kGdrstRender;
    e->setup = rcs_setup;
    d.rcs = e;
    if (d.icl()) icl_legacy_1d(d);
    return engine_start(d, *e);
}

} // namespace fb::gen8
