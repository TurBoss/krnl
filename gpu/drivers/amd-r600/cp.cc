// AMD R600/R700: graphics init, command processor, fences
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "r600_internal.h"

namespace fb::r600 {

using namespace reg;

namespace {

// Linux radeon r600.c:2005 and rv770.c:1192; sx_sets and the SC FIFOs only matter on the R700
constexpr Config kConfig[] = {
    {4, 8, 4, 4, 256, 192, 256, 8, 16, 128, 16, 128, 2, 0, 0, 0, 0},       // R600
    {1, 1, 2, 1, 128, 192, 128, 4, 4, 128, 16, 128, 1, 0, 0, 0, 0},        // RV610
    {2, 2, 3, 1, 128, 192, 128, 8, 4, 128, 16, 128, 2, 0, 0, 0, 0},        // RV630
    {4, 4, 4, 4, 192, 192, 256, 8, 16, 128, 16, 128, 2, 0, 0, 0, 0},       // RV670
    {1, 1, 2, 1, 128, 192, 128, 4, 4, 128, 16, 128, 1, 0, 0, 0, 0},        // RV620
    {2, 2, 3, 1, 128, 192, 128, 8, 4, 128, 16, 128, 2, 0, 0, 0, 0},        // RV635
    {1, 1, 2, 1, 128, 192, 128, 4, 4, 128, 16, 128, 1, 0, 0, 0, 0},        // RS780
    {1, 1, 2, 1, 128, 192, 128, 4, 4, 128, 16, 128, 1, 0, 0, 0, 0},        // RS880
    {4, 8, 10, 4, 256, 248, 512, 8, 32, 128, 16, 112, 2, 7, 0xf9, 0x30, 0x130},  // RV770
    {2, 4, 8, 2, 128, 248, 256, 8, 32, 256, 16, 240, 2, 7, 0xf9, 0x30, 0x130},   // RV730, rv770.c:1240 pos/smx
    {2, 2, 2, 1, 256, 192, 256, 4, 16, 128, 16, 112, 1, 7, 0x40, 0x30, 0x130},   // RV710
    {4, 4, 8, 4, 256, 248, 512, 8, 32, 256, 16, 240, 2, 7, 0x100, 0x30, 0x130},  // RV740
};
constexpr const char* kName[] = {"amd-r600",  "amd-rv610", "amd-rv630", "amd-rv670", "amd-rv620", "amd-rv635",
                                 "amd-rs780", "amd-rs880", "amd-rv770", "amd-rv730", "amd-rv710", "amd-rv740"};
// Linux radeon r600.c:2432 r600_init_microcode; the RS880 and the RV740 run the firmware of the RS780 and RV730
constexpr const char* kFw[] = {"R600",  "RV610", "RV630", "RV670", "RV620", "RV635",
                               "RS780", "RS780", "RV770", "RV730", "RV710", "RV730"};

uint32_t bits_set(uint32_t v) { return static_cast<uint32_t>(__builtin_popcount(v)); }

// Linux radeon r600.c:1934 r6xx_remap_render_backend
uint32_t remap_backends(uint32_t pipe_tiling, uint32_t max_rb, uint32_t disabled) {
    const uint32_t tmp = disabled | ((0xffu << max_rb) & 0xffu);
    if ((tmp & 0xffu) != 0xffu) disabled = tmp;
    const uint32_t pipes = 1u << pipe_tiling, rbs = 8 - bits_set(disabled);
    if (!rbs || pipes < rbs) return 0;
    const uint32_t ratio = pipes / rbs;
    uint32_t remain = pipes - ratio * rbs, data = 0, mask = 1u << (max_rb - 1);
    for (uint32_t i = 0; i < max_rb; ++i, mask >>= 1) {
        if (mask & disabled) continue;
        for (uint32_t j = 0; j < ratio; ++j) data = data << 2 | (max_rb - i - 1);
        if (remain) data = data << 2 | (max_rb - i - 1), --remain;
    }
    return data;
}

// Polls cond until it holds or us passed
template <typename Cond>
bool poll(R600Dev* d, uint32_t us, Cond cond) {
    const uint64_t start = d->clock_us(d);
    for (uint32_t i = 0;; ++i) {
        if (cond()) return true;
        if ((i & 255) == 255 && d->clock_us(d) - start > us) return cond();
    }
}

uint32_t ring_rptr(const R600Dev* d) {
    return abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(d->vram + d->area + kAreaWb + kWbRptr));
}
uint32_t fence_value(const R600Dev* d) {
    return abi::le32_to_cpu(*reinterpret_cast<volatile uint32_t*>(d->vram + d->area + kAreaWb + kWbFence));
}

} // namespace

void delay_us(R600Dev* d, uint32_t us) {
    const uint64_t start = d->clock_us(d);
    while (d->clock_us(d) - start < us) {}
}

const Config& config(Family f) { return kConfig[static_cast<uint32_t>(f)]; }
const char* chip_name(Family f) { return kName[static_cast<uint32_t>(f)]; }
const char* fw_name(Family f) { return kFw[static_cast<uint32_t>(f)]; }

bool family_of(uint16_t dev, Family& f) {
    switch (dev) {
    case abi::kPciDevAmdR600: f = Family::kR600; return true;
    case abi::kPciDevAmdRv610: case abi::kPciDevAmdRv610Pro: f = Family::kRv610; return true;
    case abi::kPciDevAmdRv630Xt: case abi::kPciDevAmdRv630Pro: f = Family::kRv630; return true;
    case abi::kPciDevAmdRv670Xt: case abi::kPciDevAmdRv670Pro: f = Family::kRv670; return true;
    case abi::kPciDevAmdRv620: f = Family::kRv620; return true;
    case abi::kPciDevAmdRv635: f = Family::kRv635; return true;
    case abi::kPciDevAmdRs780: case abi::kPciDevAmdRs780M: f = Family::kRs780; return true;
    case abi::kPciDevAmdRs880: case abi::kPciDevAmdRs880D: f = Family::kRs880; return true;
    case abi::kPciDevAmdRv770Xt: case abi::kPciDevAmdRv770Pro: f = Family::kRv770; return true;
    case abi::kPciDevAmdRv730Xt: case abi::kPciDevAmdRv730Pro: f = Family::kRv730; return true;
    case abi::kPciDevAmdRv710: f = Family::kRv710; return true;
    case abi::kPciDevAmdRv740: f = Family::kRv740; return true;
    default: return false;
    }
}

// The GPR and stack split gpu_init starts with, to which sq_split returns
static void sq_split_init(R600Dev* d, uint32_t gpr1, uint32_t gpr2, uint32_t stack1, uint32_t stack2) {
    const uint16_t g[4] = {static_cast<uint16_t>(gpr1 & 0xff), static_cast<uint16_t>(gpr1 >> 16 & 0xff),
                           static_cast<uint16_t>(gpr2 & 0xff), static_cast<uint16_t>(gpr2 >> 16 & 0xff)};
    const uint16_t s[4] = {static_cast<uint16_t>(stack1 & 0xfff), static_cast<uint16_t>(stack1 >> 16 & 0xfff),
                           static_cast<uint16_t>(stack2 & 0xfff), static_cast<uint16_t>(stack2 >> 16 & 0xfff)};
    for (uint32_t i = 0; i < 4; ++i) d->sq_gprs[i] = d->sq_gprs_def[i] = g[i], d->sq_stack[i] = d->sq_stack_def[i] = s[i];
    d->sq_temps = static_cast<uint8_t>(gpr1 >> 28);
}

// "SQ_PGM_RESOURCES_*.NUM_GPRS must always be programmed to a value <= SQ_GPR_RESOURCE_MGMT*.NUM_*_GPRS otherwise
// the GPU will lockup" (UNVERIFIED: Mesa r600_state.c:2102). gpu_init's split when it fits, else VS, GS and ES get
// theirs and the PS the rest; the engine's VS and PS programs fit either
bool sq_split(const R600Dev* d, const uint32_t* gprs, const uint32_t* stack, SqSplit& s) {
    s.change = false;
    for (uint32_t i = 0; i < 4; ++i) s.gprs[i] = d->sq_gprs[i], s.stack[i] = d->sq_stack[i];
    auto fit = [](const uint32_t* need, const uint16_t* cur) {
        for (uint32_t i = 0; i < 4; ++i)
            if (need[i] > cur[i]) return false;
        return true;
    };
    if (fit(gprs, d->sq_gprs) && fit(stack, d->sq_stack)) return true;
    s.change = true;
    auto split = [&](const uint32_t* need, const uint16_t* def, uint32_t total, uint32_t floor, uint16_t* out) {
        if (fit(need, def)) {
            for (uint32_t i = 0; i < 4; ++i) out[i] = def[i];
            return true;
        }
        uint32_t rest = total;
        for (uint32_t i = 1; i < 4; ++i) {
            out[i] = static_cast<uint16_t>(i == 1 && need[i] < floor ? floor : need[i]);
            if (out[i] > rest) return false;
            rest -= out[i];
        }
        out[0] = static_cast<uint16_t>(rest);
        return rest >= need[0] && rest >= floor;
    };
    uint32_t gtotal = 0, stotal = 0;
    for (uint32_t i = 0; i < 4; ++i) gtotal += d->sq_gprs_def[i], stotal += d->sq_stack_def[i];
    return split(gprs, d->sq_gprs_def, gtotal, d->engine_gprs, s.gprs) && split(stack, d->sq_stack_def, stotal, 1, s.stack);
}

// "All ES, VS, and GS work (and PS work for R600) must be flushed before writing this register. PS work must also
// be flushed prior to changing NUM_PS_GPRS" (R6xx registers SQ_GPR_RESOURCE_MGMT_1)
void emit_sq_split(Commands& c, const SqSplit& s) {
    c.set(kWaitUntil, kWait3dIdle);
    c.set(kSqGprResourceMgmt1, s.gprs[0] | uint32_t{s.gprs[1]} << 16 | uint32_t{c.d.sq_temps} << 28);
    c.set(kSqGprResourceMgmt2, s.gprs[2] | uint32_t{s.gprs[3]} << 16);
    c.set(kSqStackResourceMgmt1, s.stack[0] | uint32_t{s.stack[1]} << 16);
    c.set(kSqStackResourceMgmt2, s.stack[2] | uint32_t{s.stack[3]} << 16);
}

void sq_split_done(R600Dev* d, const SqSplit& s) {
    for (uint32_t i = 0; i < 4; ++i) d->sq_gprs[i] = s.gprs[i], d->sq_stack[i] = s.stack[i];
}

// Linux radeon r600.c:1989 r600_gpu_init and rv770.c:1167 rv770_gpu_init, in their order
bool gpu_init(R600Dev* d) {
    const Config& c = config(d->family);
    const Family f = d->family;
    const bool r7 = is_r700(f);
    const bool small = f == Family::kRv610 || f == Family::kRv620 || f == Family::kRs780 || f == Family::kRs880;
    for (uint32_t i = 0; i < kHdpRegsCount; ++i)
        for (uint32_t k = 0; k < 5; ++k) w32(d, kHdpRegs + i * kHdpRegsStride + k * 4, 0);
    w32(d, kGrbmCntl, 0xff); // GRBM_READ_TIMEOUT

    // Tiling: pipes of the family, banks, group size and rows from the memory controller
    const uint32_t ramcfg = r32(d, r7 ? kR700McArbRamcfg : kRamcfg);
    const uint32_t banks_f = r7 ? (ramcfg & 3u) : (ramcfg & 1u);
    const uint32_t burst = r7 ? (ramcfg >> 9 & 1u) : (ramcfg >> 8 & 1u);
    const uint32_t rows = r7 ? (ramcfg >> 3 & 7u) : (ramcfg >> 2 & 7u);
    const uint32_t pipe_tiling = c.tile_pipes == 8 ? 3 : c.tile_pipes == 4 ? 2 : c.tile_pipes == 2 ? 1 : 0;
    const uint32_t shader_pipes = r32(d, kCcGcShaderPipeConfig);
    uint32_t disabled = r32(d, kCcRbBackendDisable) >> 16 & 0xffu;
    if ((disabled & ((1u << c.backends) - 1)) == (1u << c.backends) - 1) disabled &= ~((1u << c.backends) - 1);
    const uint32_t backend_map = remap_backends(pipe_tiling, c.backends, disabled);
    uint32_t bank_tiling = banks_f;
    if (r7) bank_tiling = f == Family::kRv770 || banks_f ? 1 : 0; // rv770.c:1346
    uint32_t tiling = pipe_tiling << kGbPipeTilingShift | bank_tiling << kGbBankTilingShift |
                      burst << kGbGroupSizeShift | (rows > 3 ? 3 : rows) << kGbRowTilingShift |
                      1u << kGbBankSwapsShift | (rows > 3 ? 3 : rows) << kGbSampleSplitShift |
                      backend_map << kGbBackendMapShift;
    d->tiling.pipes = c.tile_pipes, d->tiling.banks = 4u << bank_tiling, d->tiling.group_bytes = burst ? 512u : 256u; // GROUP_SIZE
    w32(d, kGbTilingConfig, tiling);
    w32(d, kDcpTilingConfig, tiling & 0xffff);
    w32(d, kHdpTilingConfig, tiling & 0xffff);
    w32(d, r7 ? kR700DmaTilingConfig : kDmaTilingConfig, tiling & 0xffff);
    if (r7) {
        w32(d, kDmaTilingConfig2, tiling & 0xffff);
        w32(d, kCgtsSysTccDisable, 0), w32(d, kCgtsTccDisable, 0);
        w32(d, kCgtsUserSysTccDisable, 0), w32(d, kCgtsUserTccDisable, 0);
        uint32_t active = 0;
        for (uint32_t i = 0; i < 8; ++i) active += !((shader_pipes >> 8) >> i & 1u);
        w32(d, kSpiConfigCntl, active == 1 ? 1u << 5 : 0); // DISABLE_INTERP_1
    }
    d->qd_pipes = 8 - bits_set(shader_pipes >> 8 & 0xffu); // VGT context registers go through the ring
    w32(d, kCpQueueThresholds, 0x16 | 0x2b << 8);

    uint32_t sq_config = r32(d, kSqConfig) & ~(0xffu << 24);
    // VC_ENABLE, priorities; DX9_CONSTS clear: constants come from the kcache, the constant file is not used
    sq_config = (sq_config & ~(1u << 2)) | 1u << 0 | 0u << 24 | 1u << 26 | 2u << 28 | 3u << 30;
    // DX10_CLAMP of every shader on the R600 itself, its derivatives take it per program (R6xx registers SQ_CONFIG)
    if (f == Family::kR600) sq_config |= 1u << 4;
    if (!r7) {
        w32(d, kCpMeqThresholds, 0x40u << 16 | 0x40u << 24);
        d->ta_cntl_aux = 1u << 1 | 1u << 24 | 1u << 25 | 1u << 26;
        w32(d, kTaCntlAux, d->ta_cntl_aux | kTaDisableCubeWrap);
        if (f == Family::kRv670) w32(d, kArbGdecRdCntl, 0x21);
        w32(d, kSxDebug1, r32(d, kSxDebug1) | 1u | (f != Family::kR600 ? 1u << 16 : 0));
        w32(d, kDbDebug, f == Family::kR600 || f == Family::kRv630 || small ? 1u << 31 : 0);
        w32(d, kDbWatermarks, 4u | 16u << 5 | 4u << 15 | 16u << 20);
        w32(d, kPaScMultiChipCntl, 0);
        w32(d, kVgtNumInstances, 0);
        w32(d, kSpiConfigCntl, 0);
        w32(d, kSpiConfigCntl1, 0);
        uint32_t fifo = r32(d, kSqMsFifoSizes);
        if (small) fifo = 0xa | 0xa << 8 | 0xe0 << 16 | 0x8 << 24;
        else if (f == Family::kR600 || f == Family::kRv630) fifo = (fifo & ~(0xffu << 16)) | 0x4 << 16;
        w32(d, kSqMsFifoSizes, fifo);
        uint32_t gpr1, gpr2, threads, stack1, stack2;
        if (f == Family::kR600) {
            gpr1 = 124 | 124 << 16 | 4u << 28, gpr2 = 0, threads = 136 | 48 << 8 | 4 << 16 | 4 << 24;
            stack1 = 128 | 128 << 16, stack2 = 0;
        } else if (f == Family::kRv670) {
            gpr1 = 44 | 44 << 16 | 2u << 28, gpr2 = 17 | 17 << 16, threads = 79 | 78 << 8 | 4 << 16 | 31u << 24;
            stack1 = 64 | 64 << 16, stack2 = 64 | 64 << 16;
        } else {
            const uint32_t gs = small ? 17 : 18;
            gpr1 = 44 | 44 << 16 | 2u << 28, gpr2 = gs | gs << 16, threads = 79 | 78 << 8 | 4 << 16 | 31u << 24;
            stack1 = 40 | 40 << 16, stack2 = 32 | 16 << 16;
            if (small) sq_config &= ~1u; // no vertex cache
        }
        w32(d, kSqConfig, sq_config);
        w32(d, kSqGprResourceMgmt1, gpr1), w32(d, kSqGprResourceMgmt2, gpr2);
        w32(d, kSqThreadResourceMgmt, threads);
        w32(d, kSqStackResourceMgmt1, stack1), w32(d, kSqStackResourceMgmt2, stack2);
        sq_split_init(d, gpr1, gpr2, stack1, stack2);
        w32(d, kVgtCacheInvalidation, small ? 1 : 2); // TC_ONLY, VC_AND_TC
    } else {
        w32(d, kCpMeqThresholds, 0x30); // STQ_SPLIT
        d->ta_cntl_aux = (r32(d, kTaCntlAux) | 1u << 1) & ~kTaDisableCubeWrap;
        w32(d, kTaCntlAux, d->ta_cntl_aux | kTaDisableCubeWrap);
        w32(d, kSxDebug1, r32(d, kSxDebug1) | 1u << 16);
        w32(d, kSmxDcCtl0, (r32(d, kSmxDcCtl0) & ~(0x1ffu << 1)) | (uint32_t{c.sx_sets} * 64 - 1) << 1);
        if (f != Family::kRv740) w32(d, kSmxEventCtl, 4u | 4u << 3 | 3u << 6 | 1u << 8);
        if (f != Family::kRv770) w32(d, kSmxSarCtl0, 0x3f3f);
        const uint32_t clk_off = f == Family::kRv770 || f == Family::kRv740 ? 0x1f : 2;
        w32(d, kDbDebug3, (r32(d, kDbDebug3) & ~(0x1fu << 11)) | clk_off << 11);
        if (f != Family::kRv770) w32(d, kDbDebug4, r32(d, kDbDebug4) | 1u << 6);
        w32(d, kSxExportBufferSizes, (c.sx_export / 4 - 1u) | (c.sx_pos / 4 - 1u) << 8 | (c.sx_smx / 4 - 1u) << 16);
        w32(d, kPaScFifoSize, uint32_t{c.sc_prim} | uint32_t{c.sc_hiz} << 12 | uint32_t{c.sc_earlyz} << 20);
        w32(d, kPaScMultiChipCntl, 0);
        w32(d, kVgtNumInstances, 1);
        w32(d, kSpiConfigCntl1, 4); // VTX_DONE_DELAY
        w32(d, kCpPerfmonCntl, 0);
        w32(d, kSqMsFifoSizes, (16u * c.cf_insts) | 0xe0 << 16 | 0x8 << 24 | (f == Family::kRv740 ? 4u : 1u) << 8);
        sq_config |= 1u << 1; // EXPORT_SRC_C
        if (f == Family::kRv710) sq_config &= ~1u;
        w32(d, kSqConfig, sq_config);
        const uint32_t g = c.gprs;
        const uint32_t gpr1 = (g * 24 / 64) | (g * 24 / 64) << 16 | (g * 24 / 64 / 2) << 28, gpr2 = (g * 7 / 64) | (g * 7 / 64) << 16;
        w32(d, kSqGprResourceMgmt1, gpr1);
        w32(d, kSqGprResourceMgmt2, gpr2);
        const uint32_t t = c.threads;
        uint32_t threads = (t * 4 / 8) | (t * 2 / 8) << 8 | (t / 8) << 24;
        threads |= (t / 8 > c.gs_threads ? c.gs_threads : c.gs_threads / 8u) << 16;
        w32(d, kSqThreadResourceMgmt, threads);
        const uint32_t s = c.stack / 4u;
        w32(d, kSqStackResourceMgmt1, s | s << 16), w32(d, kSqStackResourceMgmt2, s | s << 16);
        sq_split_init(d, gpr1, gpr2, s | s << 16, s | s << 16);
        const uint32_t dyn = g * 38 / 64;
        for (uint32_t i = 0; i < 8; ++i) w32(d, kSqDynGprSizeSimdAb0 + i * 4, dyn | dyn << 8 | dyn << 16 | dyn << 24);
        w32(d, kPaScForceEovMaxCnts, 4095 | 255u << 16);
        w32(d, kVgtCacheInvalidation, (f == Family::kRv710 ? 1 : 2) | 3u << 6); // AUTO_INVLD_EN ES_AND_GS
    }
    if (!r7) {
        w32(d, kPaScAaSampleLocs2s, 0xc | 0x4 << 4 | 0x4 << 8 | 0xc << 12);
        w32(d, kPaScAaSampleLocs4s, 0xe | 0xe << 4 | 0x2 << 8 | 0x2 << 12 | 0xa << 16 | 0x6 << 20 | 0x6 << 24 | 0xau << 28);
        w32(d, kPaScAaSampleLocs8sWd0, 0xe | 0xb << 4 | 0x4 << 8 | 0xc << 12 | 0x1 << 16 | 0x6 << 20 | 0xa << 24 | 0xeu << 28);
        w32(d, kPaScAaSampleLocs8sWd1, 0x6 | 0x1 << 4 | 0x0 << 8 | 0x0 << 12 | 0xb << 16 | 0x4 << 20 | 0x7 << 24 | 0x8u << 28);
    }
    uint32_t gs_per_es;
    if (r7) {
        gs_per_es = (f == Family::kRv710 ? 128u : 384u) + c.pipes * 16u;
    } else {
        gs_per_es = c.pipes * 16u + (small ? 32u : f == Family::kRv670 ? 128u : 0u);
    }
    w32(d, kVgtEsPerGs, 128);
    w32(d, kVgtGsPerEs, gs_per_es > 256 ? 256 : gs_per_es);
    w32(d, kVgtGsPerVs, 2);
    w32(d, kVgtGsVertexReuse, 16);
    w32(d, kPaScLineStippleState, 0);
    if (!r7) {
        const uint32_t l2 = small ? 8u << 5 : f == Family::kRv630 || f == Family::kRv635 ? 4u << 5
                            : f == Family::kR600 ? 1u << 9 : 0u;
        w32(d, kTcCntl, l2);
    } else {
        w32(d, kTcpCntl, 0);
    }
    w32(d, kHdpHostPathCntl, r32(d, kHdpHostPathCntl));
    if (!r7) w32(d, kArbPop, r32(d, kArbPop) | kEnableTc128);
    w32(d, kPaScMultiChipCntl, 0);
    w32(d, kPaClEnhance, 1u | 3u << 1); // CLIP_VTX_REORDER_ENA, NUM_CLIP_SEQ(3)
    if (!r7) w32(d, kPaScEnhance, 4095);
    w32(d, kVcEnhance, 0);
    return true;
}

// Linux radeon r600.c:2644 r600_cp_load_microcode, r600.c:2716 r600_cp_resume, r600.c:2686 r600_cp_start; the
// microcode as files of big-endian words
bool cp_start(R600Dev* d, const uint8_t* pfp, size_t pfp_bytes, const uint8_t* me, size_t me_bytes) {
    const bool r7 = is_r700(d->family);
    const size_t pfp_words = r7 ? 848 : 576, me_words = r7 ? 1360 : 1792 * 3; // radeon_ucode.h:27
    d->ready = false, d->state = "firmware";
    if (!pfp || !me || pfp_bytes != pfp_words * 4 || me_bytes != me_words * 4) return false;
    if (r32(d, kGrbmStatus) & kGrbmGuiActive) { // the boot firmware left work running: stop it first
        w32(d, kCpMeCntl, kCpMeHalt | kCpPfpHalt);
        delay_us(d, 15000);
    }
    w32(d, kCpMeCntl, kCpMeHalt | kCpPfpHalt);
    const uint32_t swap = abi::is_big_endian() ? kBufSwap32 : 0;
    w32(d, kCpRbCntl, swap | kRbNoUpdate | 15u << 8 | 3u);
    w32(d, kGrbmSoftReset, kSoftResetCp);
    (void)r32(d, kGrbmSoftReset);
    delay_us(d, 15000);
    w32(d, kGrbmSoftReset, 0);
    w32(d, kCpMeRamWaddr, 0);
    for (size_t i = 0; i < me_words; ++i) w32(d, kCpMeRamData, abi::rd_be32(me + i * 4));
    w32(d, kCpPfpUcodeAddr, 0);
    for (size_t i = 0; i < pfp_words; ++i) w32(d, kCpPfpUcodeData, abi::rd_be32(pfp + i * 4));
    w32(d, kCpPfpUcodeAddr, 0), w32(d, kCpMeRamWaddr, 0), w32(d, kCpMeRamRaddr, 0);

    // Ring of kRingWords in VRAM, read pointer and scratch registers written back to VRAM
    w32(d, kGrbmSoftReset, kSoftResetCp);
    (void)r32(d, kGrbmSoftReset);
    delay_us(d, 15000);
    w32(d, kGrbmSoftReset, 0);
    const uint32_t bufsz = 31u - static_cast<uint32_t>(__builtin_clz(kRingWords * 4 / 8)); // order_base_2(bytes / 8)
    const uint32_t cntl = swap | 9u << 8 | bufsz; // RB_BLKSZ order_base_2(4096 / 8)
    volatile uint8_t* wb = d->vram + d->area + kAreaWb;
    for (uint32_t i = 0; i < 4096; i += 4) *reinterpret_cast<volatile uint32_t*>(wb + i) = 0;
    w32(d, kCpRbCntl, cntl);
    w32(d, kCpSemWaitTimer, 0);
    w32(d, kCpRbWptrDelay, 0);
    w32(d, kCpRbCntl, cntl | kRbRptrWrEna);
    w32(d, kCpRbRptrWr, 0);
    w32(d, kCpRbWptr, 0);
    const uint64_t wb_mc = mc(d, d->area + kAreaWb);
    w32(d, kCpRbRptrAddr, static_cast<uint32_t>(wb_mc + kWbRptr) & ~3u);
    w32(d, kCpRbRptrAddrHi, static_cast<uint32_t>((wb_mc + kWbRptr) >> 32) & 0xff);
    w32(d, kScratchAddr, static_cast<uint32_t>((wb_mc + kWbScratch) >> 8));
    w32(d, kScratchUmsk, 0xff);
    delay_us(d, 1000);
    w32(d, kCpRbCntl, cntl);
    w32(d, kCpRbBase, static_cast<uint32_t>(mc(d, d->area + kAreaRing) >> 8));
    w32(d, kCpDebug, 1u << 27 | 1u << 28);
    w32(d, kCpIntCntl, 0);
    d->wptr = 0, d->seq = 0;
    d->ready = true;

    Commands c(*d);
    c.packet(kPm4MeInitialize, 6);
    c.emit(1);
    c.emit(is_r700(d->family) ? 0 : 3);
    c.emit(config(d->family).contexts - 1u);
    c.emit(1u << 16); // DEVICE_ID(1)
    c.emit(0);
    c.emit(0);
    if (!c.post()) return d->ready = false;
    w32(d, kCpMeCntl, 0xff);

    // Ring test: a scratch register written by the CP (r600.c:2820 r600_ring_test)
    w32(d, kScratchReg0, 0xcafedead);
    c.set(kScratchReg0, 0xdeadbeef);
    if (!c.post()) return d->ready = false;
    if (!poll(d, 100000, [d] { return r32(d, kScratchReg0) == 0xdeadbeef; })) {
        w32(d, kCpMeCntl, kCpMeHalt | kCpPfpHalt);
        d->state = "ring-test";
        return d->ready = false;
    }
    if (!fence_wait(d, c.fence())) {
        d->state = "fence";
        return d->ready = false;
    }
    d->state = "ready";
    return true;
}

void Commands::emit(uint32_t v) {
    if (!d.ready || count >= kRingWords / 2) {
        invalid = true;
        return;
    }
    if (count == 0 || (count & 255) == 0) { // room for the packets to come, read pointer from the write-back page
        auto room = [this] { return kRingWords - ((d.wptr + count - ring_rptr(&d)) & (kRingWords - 1)) > 1024; };
        if (!poll(&d, 2000000, room)) {
            invalid = true, d.state = "ring-full";
            return;
        }
    }
    auto* ring = reinterpret_cast<volatile uint32_t*>(d.vram + d.area + kAreaRing);
    ring[(d.wptr + count++) & (kRingWords - 1)] = abi::cpu_to_le32(v);
}

void Commands::set(uint32_t reg, const uint32_t* v, uint32_t n) {
    uint32_t op, base;
    if (reg >= 0x8000 && reg < 0xac00) op = kPm4SetConfigReg, base = 0x8000;
    else if (reg >= 0x28000 && reg < 0x29000) op = kPm4SetContextReg, base = 0x28000;
    else if (reg >= 0x3cff0 && reg < 0x3ff0c) op = kPm4SetCtlConst, base = 0x3cff0;
    else return void(invalid = true);
    packet(op, n + 1);
    emit((reg - base) / 4);
    for (uint32_t i = 0; i < n; ++i) emit(v[i]);
}

void Commands::resource(uint32_t slot, const uint32_t* words) {
    packet(kPm4SetResource, 8);
    emit(slot * 7);
    for (uint32_t i = 0; i < 7; ++i) emit(words[i]);
}

void Commands::sampler(uint32_t slot, const uint32_t* words) {
    packet(kPm4SetSampler, 4);
    emit(slot * 3);
    for (uint32_t i = 0; i < 3; ++i) emit(words[i]);
}

// "You must always write both CONST_BUFFER_SIZE and CONST_CACHE" (R6xx registers SQ_ALU_CONST_BUFFER_SIZE_PS_0)
void Commands::const_buffer(bool ps, uint32_t bank, uint64_t at, uint32_t vec4s, bool gs) {
    set((gs ? kSqAluConstBufferSizeGs : ps ? kSqAluConstBufferSizePs : kSqAluConstBufferSizeVs) + bank * 4, (vec4s + 15) / 16);
    set((gs ? kSqAluConstCacheGs : ps ? kSqAluConstCachePs : kSqAluConstCacheVs) + bank * 4, static_cast<uint32_t>(at >> 8));
}

void Commands::sync(uint32_t flags, uint64_t off, uint64_t bytes) {
    if (is_r700(d.family)) flags |= kCoherFullCache;
    packet(kPm4SurfaceSync, 4);
    emit(flags);
    emit(bytes ? static_cast<uint32_t>(((mc(&d, off) & 255) + bytes + 255) >> 8) : 0xffffffffu);
    emit(bytes ? static_cast<uint32_t>(mc(&d, off) >> 8) : 0);
    emit(10); // poll interval
}

void Commands::base_update(uint32_t bits) {
    if (!needs_base_update(d.family)) return;
    packet(kPm4SurfaceBaseUpdate, 1);
    emit(bits);
}

bool Commands::post() {
    while (!invalid && (count & 15)) emit(pm4_type2());
    if (invalid || !d.ready) {
        count = 0;
        return false;
    }
    d.wptr = (d.wptr + count) & (kRingWords - 1);
    count = 0;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    hdp_flush(&d);
    w32(&d, kCpRbWptr, d.wptr);
    (void)r32(&d, kCpRbWptr);
    return true;
}

// r600.c:2867 r600_fence_ring_emit with write-back events
uint32_t Commands::fence() {
    const uint64_t at = mc(&d, d.area + kAreaWb + kWbFence);
    const uint32_t next = d.seq + 1 ? d.seq + 1 : 1;
    sync(kCoherTcAction | kCoherVcAction | kCoherShAction);
    packet(kPm4EventWriteEop, 5);
    emit(kEventCacheFlushAndInvTs | 5u << 8);
    emit(static_cast<uint32_t>(at));
    emit((static_cast<uint32_t>(at >> 32) & 0xff) | 1u << 29); // DATA_SEL 32 bits, no interrupt
    emit(next);
    emit(0);
    if (!post()) return 0;
    return d.seq = next;
}

bool fence_passed(R600Dev* d, uint32_t seq) {
    return static_cast<int32_t>(fence_value(d) - seq) >= 0;
}

bool fence_wait(R600Dev* d, uint32_t seq) {
    if (!seq) return false;
    if (poll(d, 2000000, [d, seq] { return fence_passed(d, seq); })) {
        hdp_flush(d); // HDP read cache after the EOP fence (R6xx_R7xx_3D 4.5.1.2.1)
        return true;
    }
    w32(d, kCpMeCntl, kCpMeHalt | kCpPfpHalt);
    d->ready = false, d->state = "timeout", d->base.hw_lost = true;
    return false;
}

void wait_idle(FbDev* self) {
    auto* d = reinterpret_cast<R600Dev*>(self);
    if (!d->ready) return;
    Commands c(*d);
    (void)fence_wait(d, c.fence());
    retire(d);
}

uint64_t hw_fence(FbDev* self) {
    auto* d = reinterpret_cast<R600Dev*>(self);
    if (!d->ready) return 0;
    Commands c(*d);
    return c.fence();
}

bool hw_fence_passed(FbDev* self, uint64_t token) {
    auto* d = reinterpret_cast<R600Dev*>(self);
    if (!d->ready) return true;
    if (!fence_passed(d, static_cast<uint32_t>(token))) return false;
    hdp_flush(d);
    return true;
}

// r600.c:4378 r600_mmio_hdp_flush: the R7xx flush through HDP_DEBUG1 and a VRAM read
void hdp_flush(R600Dev* d) {
    if (is_r700(d->family)) {
        w32(d, kHdpDebug1, 0);
        (void)*reinterpret_cast<volatile uint32_t*>(d->vram + d->area + kAreaWb + kWbScratch);
    } else {
        w32(d, kHdpMemCoherencyFlushCntl, 1);
    }
}

void retire_later(R600Dev* d, uint64_t off, uint64_t bytes) {
    Commands c(*d);
    const uint32_t seq = c.fence();
    if (!seq || !d->retired.push({off, bytes, seq})) {
        (void)fence_wait(d, seq);
        if (d->base.vram_give) d->base.vram_give(&d->base, off, bytes);
    }
}

void retire(R600Dev* d) {
    uint32_t k = 0;
    for (uint32_t i = 0; i < d->retired.size(); ++i) {
        const Retired r = d->retired[i];
        if (!d->ready || fence_passed(d, r.seq)) {
            if (d->base.vram_give) d->base.vram_give(&d->base, r.off, r.bytes);
        } else {
            d->retired[k++] = r;
        }
    }
    d->retired.resize(k);
}

} // namespace fb::r600
