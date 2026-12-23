// Qualcomm Adreno 7xx graphics management unit (GMU): firmware load, boot, HFI session and power states
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/qcom-adreno/gmu.h"

#include "drivers/qcom-adreno/regs.h"

namespace fb::adreno {
namespace {

using namespace reg;

// RSC sequencer program for GPU sleep and wake, and the PDC handshake addresses: a6xx_gmu.c a6xx_gmu_rpmh_init(),
// the a650 family / a7xx variant (the PDC sequence itself lives in the AOP on these chips)
constexpr uint32_t kRscSeqProgram[] = {0xeaaae5a0u, 0xe1a1ebabu, 0xa2e0a581u, 0xecac82e2u, 0x0020edadu};
constexpr uint32_t kRscPdcSeqStart = 0x4520, kRscPdcMatchLo = 0x4510, kRscPdcMatchHi = 0x4514;
constexpr uint32_t kRscHiddenTcs2Data = 0x80000000u, kRscHiddenTcs2DataA740 = 0x80000021u;
constexpr uint32_t kPdcEnable = 0x80000001u;

// a6xx_gmu_fw_start(): AHB fence range of the a7xx GMU and the CM3 configuration that keeps it out of the NMI
// handler, GBIF CX QoS (a7xx_catalog.c gbif_cx = a640_gbif)
constexpr uint32_t kFenceRangeUpper = 0x32, kFenceRangeLower = 0x8a0;
constexpr uint32_t kCm3Cfg = 0x4052;
constexpr uint32_t kGbifQsbSide = 0x00071620u;
constexpr uint32_t kBootConfigHfi = 0x02;
// a6xx_gmu_start(): firmware older than this reports 0xbabeface when initialised, newer ones 0x100 in bits 0..8
constexpr uint32_t kFwOldVersion = 0x20010004u;
constexpr uint32_t kIfpcHysteresis = 0x1680; // XO cycles, 300 us (a6xx_hfi.c IFPC_LONG_HYST)
constexpr uint32_t kGmuIrqMask = kAoIntWdogBite | kAoIntHostAhbBusError | kAoIntFenceErr;
constexpr uint32_t kAbVoteEnable = 1u << 8;
constexpr uint32_t kMaxAbVote = 0xfffe;

struct OobBits {
    uint8_t set, ack, clear;
};
// a6xx_gmu.c a6xx_gmu_oob_bits, the non-legacy (HFI v2) bits
constexpr OobBits kOob[] = {{30, 31, 31}, {28, 30, 29}};

} // namespace

const char* gmu_phase_name(GmuPhase p) {
    switch (p) {
        case GmuPhase::kOff: return "off";
        case GmuPhase::kNoFirmware: return "no-firmware";
        case GmuPhase::kBadFirmware: return "bad-firmware";
        case GmuPhase::kNoMemory: return "no-memory";
        case GmuPhase::kPowerFailed: return "power-failed";
        case GmuPhase::kFwTimeout: return "fw-timeout";
        case GmuPhase::kHfiFailed: return "hfi-failed";
        case GmuPhase::kReady: return "ready";
    }
    return "?";
}

bool Gmu::alloc(DmaBuf& b, uint32_t iova, uint32_t bytes, uint32_t flags) {
    const Platform& p = io_.platform();
    if (!p.dma_alloc || !p.dma_alloc(p.ctx, bytes, b) || !b.cpu) return false;
    return pt_.map(iova, b.pa, (bytes + mmu::kPage - 1) & ~(mmu::kPage - 1), flags | mmu::kRead | mmu::kWrite);
}

bool Gmu::init(const uint8_t* fw, size_t fw_bytes) {
    const Platform& p = io_.platform();
    if (!fw || !fw_bytes) {
        st_.phase = GmuPhase::kNoFirmware;
        return false;
    }
    if (!gmu_fw_blocks(fw, fw_bytes, [](const GmuFwBlock&) { return true; })) {
        st_.phase = GmuPhase::kBadFirmware;
        return false;
    }
    fw_ = fw, fw_bytes_ = fw_bytes;

    if (!rpmh::build(chip_, p, votes_)) {
        st_.phase = GmuPhase::kPowerFailed;
        return false;
    }
    // ACD levels per GX perf level, as in a6xx_gmu_acd_probe(); index 0 is "off"
    acd_mask_ = acd_count_ = 0;
    for (uint32_t i = 1; i < votes_.gx_count; ++i) {
        const Opp& o = p.gpu_opp[p.gpu_opp_count - (votes_.gx_count - i)];
        if (!o.acd_level) continue;
        acd_mask_ |= 1u << i;
        acd_level_[acd_count_++] = o.acd_level;
    }

    if (!pt_.init(p, 39) || !alloc(icache_, kGmuIcacheIova, kGmuIcacheBytes, mmu::kPriv) ||
        !alloc(dummy_, kGmuDummyIova, kGmuDummyBytes, mmu::kPriv) ||
        !alloc(debug_, kGmuDebugIova, kGmuDebugBytes, mmu::kPriv) || !alloc(log_, kGmuLogIova, kGmuLogBytes, 0) ||
        !alloc(hfi_mem_, kGmuHfiIova, hfi::kBufferBytes, 0)) {
        st_.phase = GmuPhase::kNoMemory;
        return false;
    }
    SmmuTables t{};
    t.ttbr0 = pt_.root_pa();
    t.va_bits = 39;
    t.mair = mmu::kMair;
    t.coherent_walk = p.dma_coherent;
    if (!p.smmu_attach || !p.smmu_attach(p.ctx, SmmuContext::kGmu, t, smmu_cb_)) {
        st_.phase = GmuPhase::kNoMemory;
        return false;
    }
    smmu_attached_ = true;
    q_ = hfi::Queues(hfi_mem_.cpu, kGmuHfiIova);
    q_.init();
    return true;
}

void Gmu::release() {
    const Platform& p = io_.platform();
    if (smmu_attached_ && p.smmu_detach) p.smmu_detach(p.ctx, SmmuContext::kGmu);
    smmu_attached_ = false;
    DmaBuf* bufs[] = {&hfi_mem_, &log_, &debug_, &dummy_, &icache_};
    for (DmaBuf* b : bufs) {
        if (b->cpu && p.dma_free) p.dma_free(p.ctx, *b);
        *b = DmaBuf{};
    }
    pt_.destroy();
}

void Gmu::rpmh_init() {
    const bool a740 = a740_family(chip_);
    io_.wr(Block::kRscc, kRscStatus0Drv0, 1u << 24); // SDE clock gating off
    io_.wr(Block::kRscc, kRscPdcSlaveIdDrv0, 1);
    for (uint32_t i = 0; i < 3; ++i) {
        io_.wr(Block::kRscc, kRscHiddenTcsCmd0Data + 2 * i,
               i < 2 ? 0 : (a740 ? kRscHiddenTcs2DataA740 : kRscHiddenTcs2Data));
        io_.wr(Block::kRscc, kRscHiddenTcsCmd0Addr + 2 * i, 0);
    }
    io_.wr(Block::kRscc, kRscOverrideStartAddr, 0);
    io_.wr(Block::kRscc, kRscPdcSeqStartAddr, kRscPdcSeqStart);
    io_.wr(Block::kRscc, kRscPdcMatchValueLo, kRscPdcMatchLo);
    io_.wr(Block::kRscc, kRscPdcMatchValueHi, kRscPdcMatchHi);
    const uint32_t seq = a740 ? kRscSeqMem0Drv0A740 : kRscSeqMem0Drv0A730;
    for (uint32_t i = 0; i < sizeof(kRscSeqProgram) / sizeof(kRscSeqProgram[0]); ++i)
        io_.wr(Block::kRscc, seq + i, kRscSeqProgram[i]);
    io_.wr(Block::kPdc, kPdcGpuSeqStartAddr, 0);
    io_.wr(Block::kPdc, kPdcGpuEnablePdc, kPdcEnable);
    io_.barrier();
}

bool Gmu::rpmh_start() {
    if (!pdc_sleep_) return true;
    pdc_sleep_ = false;
    io_.gmu(kGmuRscControlReq, 1u << 1);
    if (!io_.poll(Block::kGmu, kGmuRscControlAck, 1u << 1, 1u << 1, 10000, 100)) return false;
    if (!io_.poll(Block::kRscc, kRscSeqBusyDrv0, ~0u, 0, 10000, 100)) return false;
    io_.gmu(kGmuRscControlReq, 0);
    return true;
}

void Gmu::rpmh_stop() {
    if (!fw_started_) return;
    fw_started_ = false;
    io_.gmu(kGmuRscControlReq, 1);
    (void)io_.poll(Block::kRscc, kRscStatus0Drv0, 1u << 16, 1u << 16, 10000, 100);
    io_.gmu(kGmuRscControlReq, 0);
    pdc_sleep_ = true;
}

void Gmu::rpmh_off() {
    // No RPMh vote may still be in flight: TCS 0..3, and 4..9 on the a740 family whose status registers moved by 4
    const uint32_t base = kRscTcs0Drv0Status + (a740_family(chip_) ? 4u : 0u);
    const uint32_t tcs = a740_family(chip_) ? 10u : 4u;
    for (uint32_t i = 0; i < tcs; ++i) (void)io_.poll(Block::kRscc, base + i * 0xa8u, 1, 1, 10000, 100);
}

// Blocks go to the TCMs or the icache and dummy buffers; Linux only reports the others, so do we
void Gmu::load_fw() {
    st_.fw_unmatched = 0;
    (void)gmu_fw_blocks(fw_, fw_bytes_, [&](const GmuFwBlock& b) {
        auto inside = [&](uint32_t base, uint32_t bytes) { return b.addr >= base && b.addr - base <= bytes - b.size; };
        auto tcm = [&](uint32_t base, uint32_t start) {
            if (b.size > kGmuTcmBytes || !inside(base, kGmuTcmBytes)) return false;
            const uint32_t r = start + ((b.addr - base) >> 2);
            for (uint32_t i = 0; i < b.size / 4; ++i) io_.gmu(r + i, abi::rd_le32(b.data + 4 * i));
            return true;
        };
        auto mem = [&](const DmaBuf& m, uint32_t iova, uint32_t bytes) {
            if (b.size > bytes || !inside(iova, bytes)) return false;
            __builtin_memcpy(m.cpu + (b.addr - iova), b.data, b.size);
            return true;
        };
        if (!tcm(kGmuItcmBase, kGmuCm3ItcmStart) && !tcm(kGmuDtcmBase, kGmuCm3DtcmStart) &&
            !mem(icache_, kGmuIcacheIova, kGmuIcacheBytes) && !mem(dummy_, kGmuDummyIova, kGmuDummyBytes))
            ++st_.fw_unmatched;
        return true;
    });
    io_.barrier();
    st_.fw_version = io_.gmu(kGmuCoreFwVersion);
}

bool Gmu::fw_start(bool cold) {
    // Veto FAL10 votes, keep the TCMs over power collapse
    io_.gmu(kGmuCxFalNextIntf, 1);
    io_.gmu(kGmuCxFalIntf, 1);
    io_.wr(Block::kCx, kCxMiscTcmRetCntl, 1);
    if (!rpmh_start()) return false;
    if (cold) load_fw();
    io_.gmu(kGmuCm3FwInitResult, 0);
    io_.gmu(kGmuCm3BootConfig, kBootConfigHfi);
    io_.gmu(kGmuHfiQtblAddr, kGmuHfiIova);
    io_.gmu(kGmuHfiQtblInfo, 1);
    io_.gmu(kGmuAhbFenceRange0, (1u << 31) | (kFenceRangeUpper << 18) | kFenceRangeLower);
    io_.gmu(kGmuCm3Cfg, kCm3Cfg);
    io_.gmu(kGmuGeneral10, gmu_chip_id(chip_));
    io_.gmu(kGmuGeneral8, (kGmuLogIova & 0xfffff000u) | ((kGmuLogBytes / 4096u - 1u) & 0xffu));
    for (uint32_t i = 0; i < 4; ++i) io_.gpu(kGbifQsbSide0 + i, kGbifQsbSide);
    // The a7xx GMU picks its own idle levels; only the WB/RB buffer configuration is set
    io_.gmu(kGmuSysBusConfig, 1);
    io_.gmu(kGmuIcacheConfig, 1);
    io_.gmu(kGmuDcacheConfig, 1);

    // The version word lies at DTCM dword 0xff8, the CORE_FW_VERSION register
    const bool old = io_.gmu(kGmuCoreFwVersion) <= kFwOldVersion;
    const uint32_t mask = old ? 0xffffffffu : 0x1ffu, done = old ? 0xbabefaceu : 0x100u;
    io_.gmu(kGmuCm3Sysreset, 1);
    io_.gmu(kGmuGeneral9, 0);
    io_.gmu(kGmuCm3Sysreset, 0);
    fw_started_ = true;
    const bool up = io_.poll(Block::kGmu, kGmuCm3FwInitResult, mask, done, 100000, 100);
    st_.init_result = io_.gmu(kGmuCm3FwInitResult);
    if (!up) {
        st_.phase = GmuPhase::kFwTimeout;
        return false;
    }
    io_.gmu(kGmuHfiCtrlInit, 1);
    if (!io_.poll(Block::kGmu, kGmuHfiCtrlStatus, 1, 1, 10000, 100)) {
        st_.phase = GmuPhase::kHfiFailed;
        return false;
    }
    io_.barrier();
    return true;
}

bool Gmu::wait_msgq(uint32_t timeout_us) {
    if (!io_.poll(Block::kGmu, kGmuGmu2HostIntrInfo, kGmu2HostMsgq, kGmu2HostMsgq, timeout_us, 100)) return false;
    io_.gmu(kGmuGmu2HostIntrClr, kGmu2HostMsgq);
    return true;
}

bool Gmu::send(uint32_t id, uint32_t* msg, uint32_t dwords, uint32_t* reply, uint32_t reply_cap) {
    seq_ = (seq_ + 1) % 0xfffu;
    const uint32_t seq = seq_;
    msg[0] = hfi::header(id, dwords, seq);
    if (!q_.write(hfi::kCommand, msg, dwords)) {
        ++st_.hfi_errors;
        return false;
    }
    io_.barrier();
    io_.gmu(kGmuHost2GmuIntrSet, 1);
    if (!wait_msgq(1000000)) {
        ++st_.hfi_errors;
        return false;
    }
    for (uint32_t tries = 0; tries < 64; ++tries) {
        uint32_t r[hfi::kResponseDwords]{};
        const uint32_t n = q_.read(hfi::kResponse, r, hfi::kResponseDwords);
        if (!n) {
            // Answers to earlier commands may come first; wait for ours
            if (!wait_msgq(1000000)) break;
            continue;
        }
        if (n > hfi::kResponseDwords) {
            q_.reset_indices();
            break;
        }
        if (hfi::header_id(r[0]) == hfi::kF2hError) {
            st_.last_error_msg = id, st_.last_error_code = r[1];
            ++st_.hfi_errors;
            continue;
        }
        if (n < 3 || hfi::header_seq(r[1]) != seq) continue;
        if (r[2]) {
            st_.last_error_msg = id, st_.last_error_code = r[2];
            ++st_.hfi_errors;
            return false;
        }
        for (uint32_t i = 0; i < reply_cap && i < hfi::kResponsePayload && 3 + i < n; ++i) reply[i] = r[3 + i];
        return true;
    }
    ++st_.hfi_errors;
    return false;
}

bool Gmu::hfi_start() {
    uint32_t perf[hfi::kPerfTableDwords];
    hfi::build_perf_table(perf, votes_.gx, votes_.gx_count, votes_.cx, votes_.cx_count);
    if (!send(hfi::kH2fPerfTable, perf, hfi::kPerfTableDwords)) return false;
    uint32_t bw[hfi::kBwTableDwords];
    hfi::build_bw_table(bw, votes_.bw);
    if (!send(hfi::kH2fBwTable, bw, hfi::kBwTableDwords)) return false;

    uint32_t f[hfi::kFeatureCtrlDwords];
    const Platform& p = io_.platform();
    st_.acd = false;
    if (acd_mask_ && p.qmp_send && p.qmp_send(p.ctx, "{class: gpu, res: acd, val: 1}")) {
        hfi::build_feature_ctrl(f, hfi::kFeatureAcd, 1, 0);
        uint32_t acd[hfi::kAcdTableDwords]{};
        acd[1] = 1, acd[2] = acd_mask_, acd[3] = 1, acd[4] = acd_count_;
        for (uint32_t i = 0; i < acd_count_; ++i) acd[5 + i] = acd_level_[i];
        if (!send(hfi::kH2fFeatureCtrl, f, hfi::kFeatureCtrlDwords) ||
            !send(hfi::kH2fAcd, acd, hfi::kAcdTableDwords))
            return false;
        st_.acd = true;
    }
    if (chip_.ifpc) {
        hfi::build_feature_ctrl(f, hfi::kFeatureIfpc, 1, kIfpcHysteresis);
        if (!send(hfi::kH2fFeatureCtrl, f, hfi::kFeatureCtrlDwords)) return false;
    }
    uint32_t m[2]{};
    if (!send(hfi::kH2fCoreFwStart, m, 2)) return false;
    return send(hfi::kH2fStart, m, 1);
}

bool Gmu::resume() {
    const Platform& p = io_.platform();
    if (!fw_ || !smmu_attached_) return false;
    if (!powered_) {
        if (!p.power_on || !p.power_on(p.ctx, a740_family(chip_) ? 200000000u : 150000000u)) {
            st_.phase = GmuPhase::kPowerFailed;
            return false;
        }
        powered_ = true;
    }
    if (chip_.secure_init) {
        // a6xx_gmu_secure_init(): without SCM the fuse register has to be writable from here
        const int r = p.secure_init ? p.secure_init(p.ctx) : 0;
        if (r < 0) {
            st_.phase = GmuPhase::kPowerFailed;
            return false;
        }
        if (r == 0) io_.wr(Block::kCx, kCxMiscSwFuseValue, kFuseRaytracing | kFuseFastblend | kFuseLpac);
    }
    io_.gmu(kGmuAoHostInterruptClr, ~0u);
    io_.gmu(kGmuAoHostInterruptMask, ~kGmuIrqMask);

    // Warm only after a boot of our own: retained TCMs of an earlier owner are not trusted
    const bool warm = st_.boots && io_.rd(Block::kCx, kCxMiscTcmRetCntl) == 1;
    // RSC and PDC keep their program over GMU power cycles; Linux writes it once at probe
    if (!st_.boots) rpmh_init();
    if (!fw_start(!warm)) return false;
    q_.reset_indices();
    if (!hfi_start()) {
        st_.phase = GmuPhase::kHfiFailed;
        return false;
    }
    io_.gmu(kGmuGmu2HostIntrClr, ~0u);
    io_.gmu(kGmuGmu2HostIntrMask, ~kGmu2HostCm3Fault);
    ++st_.boots;
    if (warm) ++st_.warm_boots;
    st_.phase = GmuPhase::kReady;
    return set_perf(votes_.gx_count - 1);
}

bool Gmu::set_perf(uint32_t perf_index) {
    const Platform& p = io_.platform();
    if (perf_index >= votes_.gx_count) return false;
    uint32_t bw = rpmh::bw_index_for(votes_, p, perf_index);
    if (bw && a750_family(chip_)) {
        // a750 family: also an average bandwidth vote, 25% of the peak, as a 16 bit fraction of the highest level
        const uint64_t kbps = votes_.bw_kbps[bw], top = votes_.bw_kbps[votes_.bw.levels - 1];
        uint64_t ab = kbps * 25u / 100u * kMaxAbVote / top;
        ab = ab < 1 ? 1 : ab > kMaxAbVote ? kMaxAbVote : ab;
        bw |= static_cast<uint32_t>(ab) << 16 | kAbVoteEnable;
    }
    uint32_t m[hfi::kGxBwPerfVoteDwords];
    hfi::build_gx_bw_perf_vote(m, perf_index, bw);
    if (!send(hfi::kH2fGxBwPerfVote, m, hfi::kGxBwPerfVoteDwords)) return false;
    st_.perf_index = perf_index;
    return true;
}

bool Gmu::set_oob(GmuOob o) {
    const OobBits& b = kOob[static_cast<uint32_t>(o)];
    io_.gmu(kGmuHost2GmuIntrSet, 1u << b.set);
    const bool ok = io_.poll(Block::kGmu, kGmuGmu2HostIntrInfo, 1u << b.ack, 1u << b.ack, 10000, 100);
    io_.gmu(kGmuGmu2HostIntrClr, 1u << b.ack);
    if (!ok) ++st_.oob_timeouts;
    return ok;
}

void Gmu::clear_oob(GmuOob o) { io_.gmu(kGmuHost2GmuIntrSet, 1u << kOob[static_cast<uint32_t>(o)].clear); }

bool Gmu::idle() const { return !(io_.gmu(kGmuAoGpuCxBusyStatus) & kCxBusyGpuBusyIgnAhb); }

uint64_t Gmu::always_on() const {
    const uint32_t lo_r = a750_family(chip_) ? kGmuAoCounterLo : kGmuAlwaysOnCounterLo;
    const uint32_t hi_r = a750_family(chip_) ? kGmuAoCounterHi : kGmuAlwaysOnCounterHi;
    for (;;) {
        const uint32_t hi = io_.gmu(hi_r), lo = io_.gmu(lo_r);
        if (io_.gmu(hi_r) == hi) return static_cast<uint64_t>(hi) << 32 | lo;
    }
}

bool Gmu::irq() {
    const uint32_t ao = io_.gmu(kGmuAoHostInterruptStatus);
    io_.gmu(kGmuAoHostInterruptClr, ao);
    const uint32_t hfi = io_.gmu(kGmuGmu2HostIntrInfo) & kGmu2HostCm3Fault;
    if (hfi) io_.gmu(kGmuGmu2HostIntrClr, hfi);
    return (ao & kAoIntWdogBite) || hfi;
}

void Gmu::suspend(bool force) {
    const Platform& p = io_.platform();
    if (!powered_) return;
    auto bus_halt = [&](bool gx_off) {
        if (gx_off) {
            io_.gpu(kRbbmGbifHalt, 1);
            (void)io_.poll(Block::kGpu, kRbbmGbifHaltAck, 1, 1, 10000);
        }
        io_.gpu(kGbifHalt, 1u << 0); // client requests
        (void)io_.poll(Block::kGpu, kGbifHaltAck, 1u << 0, 1u << 0, 10000);
        io_.gpu(kGbifHalt, 1u << 1); // AXI arbitration
        (void)io_.poll(Block::kGpu, kGbifHaltAck, 1u << 1, 1u << 1, 10000);
        io_.gpu(kGbifHalt, 0);
    };
    bool graceful = !force && st_.phase == GmuPhase::kReady;
    if (graceful) {
        bus_halt(false);
        io_.gmu(kGmuPowerCounterEnable, 0);
        uint32_t m[hfi::kPrepSlumberDwords]{};
        graceful = send(hfi::kH2fPrepareSlumber, m, hfi::kPrepSlumberDwords);
        io_.gmu(kGmuAoAhbFenceCtrl, 0);
        io_.gmu(kGmuCxFalNextIntf, 1); // GEMNoC must not collapse before the GPU did
        if (graceful) (void)io_.poll(Block::kGmu, kGmuAoGpuCxBusyStatus, kCxBusyGpuBusyIgnAhb, 0, 10000, 100);
    }
    if (graceful) {
        q_.reset_indices();
        io_.gmu(kGmuAoHostInterruptMask, ~0u);
        io_.gmu(kGmuGmu2HostIntrMask, ~0u);
        io_.gmu(kGmuCm3Sysreset, 1);
        rpmh_stop();
    } else {
        io_.gmu(kGmuPwrColKeepalive, 0);
        q_.reset_indices();
        io_.gmu(kGmuAoHostInterruptMask, ~0u);
        io_.gmu(kGmuGmu2HostIntrMask, ~0u);
        io_.gmu(kGmuCxFalNextIntf, 1);
        rpmh_off();
        io_.gmu(kGmuAhbFenceStatusClr, 0x7);
        io_.gmu(kGmuAoAhbFenceCtrl, 0);
        io_.barrier();
        io_.gmu(kGmuCm3Sysreset, 1);
        bus_halt(true);
        // GPU core reset, held at least 100 us (a6xx_gpu_sw_reset)
        io_.gpu(kRbbmSwResetCmd, 1);
        (void)io_.gpu(kRbbmSwResetCmd);
        io_.delay(100);
        io_.gpu(kRbbmSwResetCmd, 0);
        (void)io_.gpu(kRbbmSwResetCmd);
        rpmh_stop();
    }
    // The GX domain must be off before CX goes; the GMU does it on a clean slumber only
    const bool gx_on = !(io_.gmu(kGmuSptpracPwrClkStatus) & (kGxHmGdscPowerOff | kGxHmClkOff));
    if (gx_on && p.gx_collapse) p.gx_collapse(p.ctx);
    if (p.power_off) p.power_off(p.ctx);
    powered_ = false;
    st_.phase = GmuPhase::kOff;
}

} // namespace fb::adreno
