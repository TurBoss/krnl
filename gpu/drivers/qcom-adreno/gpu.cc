// Qualcomm Adreno 7xx GPU core: firmware, hardware init, command processor ring, contexts, fences and recovery
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/qcom-adreno/gpu.h"

#include "abi/endian.h"
#include "drivers/qcom-adreno/regs.h"
#include "drivers/qcom-adreno/ubwc.h"

namespace fb::adreno {
namespace {

using namespace reg;
using namespace pm4;

// Register protection of the CP for user command streams: Linux a7xx_catalog.c a730_protect_regs, used for all a7xx
// chips here. A read-only entry lets reads pass; entries 45 and 46 stay unused, the last one covers to the end.
struct Protect {
    uint32_t reg, len;
    bool no_read;
};
constexpr Protect kProtect[] = {
    {0x00000, 0x04ff, false}, {0x0050b, 0x0058, false}, {0x0050e, 0x0000, true},  {0x00510, 0x0000, true},
    {0x00534, 0x0000, true},  {0x005fb, 0x009d, false}, {0x00699, 0x01e9, true},  {0x008a0, 0x0008, true},
    {0x008ab, 0x0024, true},  {0x008de, 0x0001, true},  {0x008e7, 0x014b, false}, {0x00900, 0x004d, true},
    {0x0098d, 0x00b2, true},  {0x00a41, 0x01be, true},  {0x00df0, 0x0001, true},  {0x00e01, 0x0000, true},
    {0x00e07, 0x0008, true},  {0x03c00, 0x00c3, true},  {0x03cc4, 0x1fff, false}, {0x08630, 0x01cf, true},
    {0x08e00, 0x0000, true},  {0x08e08, 0x0000, true},  {0x08e50, 0x001f, true},  {0x08e80, 0x0280, true},
    {0x09624, 0x01db, true},  {0x09e40, 0x0000, true},  {0x09e64, 0x000d, true},  {0x09e78, 0x0187, true},
    {0x0a630, 0x01cf, true},  {0x0ae02, 0x0000, true},  {0x0ae50, 0x000f, true},  {0x0ae66, 0x0003, true},
    {0x0ae6f, 0x0003, true},  {0x0b604, 0x0003, true},  {0x0ec00, 0x0fff, true},  {0x0fc00, 0x1fff, false},
    {0x18400, 0x0053, true},  {0x18454, 0x0004, false}, {0x18459, 0x1fff, true},  {0x1a459, 0x1fff, true},
    {0x1c459, 0x1fff, true},  {0x1f400, 0x0443, true},  {0x1f844, 0x007b, false}, {0x1f860, 0x0000, true},
    {0x1f878, 0x002a, true},
};
static_assert(sizeof(kProtect) / sizeof(kProtect[0]) == 45);
constexpr uint32_t kProtectSlots = 48;
constexpr Protect kProtectLast = {0x1f8c0, 0x0000, true};

// hw_init values of Linux a6xx_gpu.c hw_init() for a7xx
constexpr uint32_t kGbifClientQos = 0x02120212u;
constexpr uint32_t kUcheGbifGxConfigVal = 0x010240e0u;
constexpr uint32_t kUcheCacheWaysVal = 1u << 23;
constexpr uint32_t kHangIntCntl = (1u << 30) | 0x00cfffffu;
constexpr uint32_t kUcheClientPfVal = (1u << 7) | 1u;
constexpr uint32_t kUcheCmdqConfigVal = (6u << 16) | (6u << 12) | (9u << 8) | (1u << 3) | (1u << 2) | 2u;
constexpr uint32_t kCxBusyMask = 0xff000000u;
constexpr uint32_t kPerfCpAlwaysCount = 0;
constexpr uint32_t kGmuPowerCounterIfpc = 4;   // XOCLK4 countable of POWER_COUNTER_SELECT_1
constexpr uint32_t kGmuPowerCounterBusy = 1u << 5;
constexpr uint32_t kRbCmpUbwcMergedUfcDis = 1u << 19; // a750
constexpr uint32_t kRbCmpNonUbwcReadNoPass = 1u << 11;
constexpr uint32_t kTpl1EcoA750 = 0x000c0700u;
constexpr uint32_t kIntMask = kIntCpAhbError | kIntAtbAsyncFifoOverflow | kIntGpcError | kIntCpSw | kIntCpHwError |
                              kIntPm4CpInterrupt | kIntCpRbDoneTs | kIntCpCacheFlushTs | kIntAtbBusOverflow |
                              kIntHangDetect | kIntUcheOobAccess | kIntUcheTrap | kIntTsbWriteError |
                              kIntSwFuseViolation;
constexpr uint32_t kIntFault = kIntCpHwError | kIntHangDetect | kIntUcheOobAccess | kIntSwFuseViolation |
                               kIntCpAhbError | kIntTsbWriteError;
constexpr uint32_t kAprivMask = kAprivIcache | kAprivRbFetch | kAprivRbPrivLevel | kAprivRbRptrWb;

// CP_ME_INIT of a7xx_cp_init(): multiple contexts, error detection, default reset state, no perfcounter
// save/restore, restore list with lock; then the context and error detection words and the operation mode
constexpr uint32_t kMeInitMask = (1u << 0) | (1u << 1) | (1u << 3) | (1u << 6) | (1u << 8);
constexpr uint32_t kMeInitContexts = 0x3, kMeInitErrDetect = 0x20000000u, kMeInitOpMode = 0x2;
constexpr uint32_t kMeInitRestoreList = 1u << 31;
constexpr uint32_t kMarkerIfpcDisable = 0x101, kMarkerIfpcEnable = 0x100;

// Restore list: lock words, the three list lengths, then (register, value) pairs and (aperture, register, value)
constexpr uint32_t kPwrupBytes = 16384;
constexpr uint32_t kPwrupHeader = 4;

} // namespace

const char* gpu_phase_name(GpuPhase p) {
    switch (p) {
        case GpuPhase::kOff: return "off";
        case GpuPhase::kNoFirmware: return "no-firmware";
        case GpuPhase::kBadFirmware: return "bad-firmware";
        case GpuPhase::kNoMemory: return "no-memory";
        case GpuPhase::kGmuFailed: return "gmu-failed";
        case GpuPhase::kCpFailed: return "cp-failed";
        case GpuPhase::kZapFailed: return "zap-failed";
        case GpuPhase::kReady: return "ready";
        case GpuPhase::kHung: return "hung";
    }
    return "?";
}

bool Gpu::alloc_global(GpuBuf& b, uint64_t bytes, uint32_t flags) {
    const Platform& p = io_.platform();
    b = GpuBuf{};
    const uint64_t sz = (bytes + mmu::kPage - 1) & ~(mmu::kPage - 1);
    // 2 MiB buffers start on a block boundary so that they map as blocks
    const uint64_t align = sz >= mmu::kBlock2M ? mmu::kBlock2M : mmu::kPage;
    const uint64_t va = (next_global_ + align - 1) & ~(align - 1);
    if (!sz || va + sz > kGlobalVaEnd || !p.dma_alloc || !p.dma_alloc(p.ctx, sz, b.mem) || !b.mem.cpu) return false;
    if (!global_.map(va, b.mem.pa, sz, flags | mmu::kGlobal)) {
        p.dma_free(p.ctx, b.mem);
        b = GpuBuf{};
        return false;
    }
    b.iova = va, b.bytes = sz;
    next_global_ = va + sz + mmu::kPage; // one unmapped guard page
    return true;
}

void Gpu::free_global(GpuBuf& b) {
    const Platform& p = io_.platform();
    if (b.iova) global_.unmap(b.iova, b.bytes);
    if (b.mem.cpu && p.dma_free) p.dma_free(p.ctx, b.mem);
    if (b.iova && smmu_attached_ && p.smmu_tlb_flush) p.smmu_tlb_flush(p.ctx, SmmuContext::kGpu, 0);
    b = GpuBuf{};
}

bool Gpu::load_firmware() {
    const Platform& p = io_.platform();
    if (!p.fw_load || !p.fw_load(p.ctx, chip_.sqe_fw, &sqe_fw_, &sqe_bytes_) ||
        !p.fw_load(p.ctx, chip_.gmu_fw, &gmu_fw_, &gmu_bytes_)) {
        st_.phase = GpuPhase::kNoFirmware;
        return false;
    }
    // The SQE image starts with a dword the CP does not take (a6xx_ucode_load)
    if (sqe_bytes_ < 8 || (sqe_bytes_ & 3u)) {
        st_.phase = GpuPhase::kBadFirmware;
        return false;
    }
    return true;
}

bool Gpu::init(const GpuOptions& opt) {
    const Platform& p = io_.platform();
    opt_ = opt;
    if (!load_firmware()) return false;
    if (!gmu_.init(gmu_fw_, gmu_bytes_)) {
        st_.phase = gmu_.status().phase == GmuPhase::kNoMemory ? GpuPhase::kNoMemory : GpuPhase::kBadFirmware;
        return false;
    }
    if (!global_.init(p) || !create_context(kernel_ctx_) ||
        !alloc_global(ring_, kRingBytes, mmu::kRead | mmu::kPriv) ||
        !alloc_global(memstore_, mmu::kPage, mmu::kRead | mmu::kWrite | mmu::kPriv | mmu::kNoExec) ||
        !alloc_global(sqe_, sqe_bytes_ - 4, mmu::kRead | mmu::kPriv) ||
        !alloc_global(pwrup_, kPwrupBytes, mmu::kRead | mmu::kWrite | mmu::kPriv | mmu::kNoExec)) {
        st_.phase = GpuPhase::kNoMemory;
        return false;
    }
    __builtin_memcpy(sqe_.mem.cpu, sqe_fw_ + 4, sqe_bytes_ - 4);

    SmmuTables t{};
    t.ttbr0 = kernel_ctx_.pt.root_pa();
    t.ttbr1 = global_.root_pa();
    t.va_bits = mmu::kVaBits;
    t.asid = kernel_ctx_.asid;
    t.mair = mmu::kMair;
    t.coherent_walk = p.dma_coherent;
    uint32_t cb = 0;
    if (!p.smmu_attach || !p.smmu_attach(p.ctx, SmmuContext::kGpu, t, cb)) {
        st_.phase = GpuPhase::kNoMemory;
        return false;
    }
    smmu_attached_ = true;
    io_.barrier();
    return true;
}

void Gpu::release() {
    const Platform& p = io_.platform();
    if (st_.phase == GpuPhase::kReady || st_.phase == GpuPhase::kHung) stop();
    if (smmu_attached_ && p.smmu_detach) p.smmu_detach(p.ctx, SmmuContext::kGpu);
    smmu_attached_ = false;
    GpuBuf* bufs[] = {&ring_, &memstore_, &sqe_, &pwrup_};
    for (GpuBuf* b : bufs) free_global(*b);
    destroy_context(kernel_ctx_);
    global_.destroy();
    gmu_.release();
    uint8_t** fws[] = {&sqe_fw_, &gmu_fw_};
    for (uint8_t** fw : fws) {
        if (*fw && p.fw_free) p.fw_free(p.ctx, *fw);
        *fw = nullptr;
    }
    saved_.reset();
}

bool Gpu::create_context(Context& c) {
    if (!c.pt.init(io_.platform())) return false;
    c.id = next_ctx_++;
    // ASID 0 belongs to the kernel context; the 16 bit ASID space wraps for long running systems
    c.asid = c.id & 0xffffu;
    if (!c.asid) c.asid = c.id = next_ctx_++;
    return true;
}

void Gpu::destroy_context(Context& c) {
    const Platform& p = io_.platform();
    if (c.pt.root_pa() && smmu_attached_ && p.smmu_tlb_flush) p.smmu_tlb_flush(p.ctx, SmmuContext::kGpu, c.asid);
    if (cur_ctx_ == c.id) cur_ctx_ = ~0u;
    c.pt.destroy();
}

uint32_t Gpu::ms(uint32_t slot) const {
    return abi::le32_to_cpu(__atomic_load_n(reinterpret_cast<const uint32_t*>(memstore_.mem.cpu + slot), __ATOMIC_ACQUIRE));
}

void Gpu::ms_set(uint32_t slot, uint32_t v) {
    __atomic_store_n(reinterpret_cast<uint32_t*>(memstore_.mem.cpu + slot), abi::cpu_to_le32(v), __ATOMIC_RELEASE);
}

void Gpu::wr_saved(uint32_t r, uint32_t v, uint32_t pipe) {
    io_.gpu(r, v);
    for (RegVal& s : saved_)
        if (s.reg == r && s.pipe == pipe) {
            s.value = v;
            return;
        }
    (void)saved_.push({r, v, pipe});
}

void Gpu::set_protect() {
    io_.gpu(kCpProtectCntl, kProtectAccessEn | kProtectFaultOnViolation | kProtectLastSpanInfRange);
    uint32_t i = 0;
    for (const Protect& e : kProtect) wr_saved(kCpProtect0 + i++, protect_entry(e.reg, e.len, e.no_read));
    wr_saved(kCpProtect0 + kProtectSlots - 1, protect_entry(kProtectLast.reg, kProtectLast.len, kProtectLast.no_read));
    wr_saved(kCpProtectCntl, kProtectAccessEn | kProtectFaultOnViolation | kProtectLastSpanInfRange);
}

void Gpu::set_ubwc() {
    const ubwc::Regs r = ubwc::regs(io_.platform().ubwc);
    wr_saved(kRbNcModeCntl, r.rb_nc_mode);
    wr_saved(kTpl1NcModeCntl, r.tpl1_nc_mode);
    wr_saved(kSpNcModeCntl, r.sp_nc_mode);
    for (uint32_t pipe = kPipeBr; pipe <= kPipeBv; ++pipe) {
        io_.gpu(kCpApertureCntlHost, aperture_pipe(pipe));
        wr_saved(kGrasNcModeCntl, r.gras_nc_mode, pipe);
    }
    io_.gpu(kCpApertureCntlHost, aperture_pipe(kPipeNone));
    wr_saved(kUcheModeCntl, r.uche_mode);
    io_.gpu(kRbbmNcModeCntl, r.rbbm_nc_mode);
}

void Gpu::build_pwrup_list() {
    // Plain registers as (register, value) pairs in the IFPC and preemption list, per pipe ones as triplets
    uint32_t* w = reinterpret_cast<uint32_t*>(pwrup_.mem.cpu);
    auto put = [&](uint32_t i, uint32_t v) { w[i] = abi::cpu_to_le32(v); };
    uint32_t n = kPwrupHeader, plain = 0, piped = 0;
    for (const RegVal& s : saved_)
        if (!s.pipe && n + 2 <= kPwrupBytes / 4 && plain < 255) put(n++, s.reg), put(n++, s.value), ++plain;
    for (const RegVal& s : saved_)
        if (s.pipe && n + 3 <= kPwrupBytes / 4) put(n++, aperture_pipe(s.pipe)), put(n++, s.reg), put(n++, s.value), ++piped;
    put(0, 0), put(1, 0), put(2, 0);
    put(3, (piped & 0xffffu) << 16 | (plain & 0xffu) << 8); // ifpc_list_len 0, preemption_list_len, dynamic_list_len
    st_.restore_regs = plain + piped;
}

bool Gpu::hw_init() {
    const Platform& p = io_.platform();
    if (!gmu_.set_oob(GmuOob::kGpuSet)) return false;

    io_.gpu(kGbifHalt, 0);
    (void)io_.gpu(kGbifHalt);
    io_.gpu(kRbbmGbifHalt, 0);
    (void)io_.gpu(kRbbmGbifHalt);
    io_.gpu(kRbbmSecvidTsbCntl, 0);
    io_.wr64(Block::kGpu, kRbbmSecvidTsbTrustedBase, 0);
    io_.gpu(kRbbmSecvidTsbTrustedSize, 0);
    // No hardware clock gating tables: the GPU runs with its reset default clock control (more idle power)
    io_.gpu(kRbbmGbifClientQosCntl, kGbifClientQos);
    wr_saved(kUcheGbifGxConfig, kUcheGbifGxConfigVal);
    io_.gpu(kRbbmPerfctrGpuBusyMasked, ~0u);

    wr_saved(kUcheTrapBase, static_cast<uint32_t>(kUcheTrapAddr));
    wr_saved(kUcheTrapBase + 1, static_cast<uint32_t>(kUcheTrapAddr >> 32));
    wr_saved(kUcheWriteThruBase, static_cast<uint32_t>(kUcheTrapAddr));
    wr_saved(kUcheWriteThruBase + 1, static_cast<uint32_t>(kUcheTrapAddr >> 32));
    if (a740_family(chip_)) {
        // GMEM appears at 16 MiB in the UCHE address map
        const uint64_t lo = 16ull << 20, hi = lo + chip_.gmem_bytes - 1;
        wr_saved(kUcheGmemRangeMin, static_cast<uint32_t>(lo));
        wr_saved(kUcheGmemRangeMin + 1, static_cast<uint32_t>(lo >> 32));
        wr_saved(kUcheGmemRangeMax, static_cast<uint32_t>(hi));
        wr_saved(kUcheGmemRangeMax + 1, static_cast<uint32_t>(hi >> 32));
    }
    wr_saved(kUcheCacheWays, kUcheCacheWaysVal);
    io_.gpu(kCpAhbCntl, 1);
    wr_saved(kRbbmPerfctrCntl, 1);
    io_.rmw(Block::kGmu, kGmuPowerCounterSelect1, 0xff, kGmuPowerCounterIfpc);
    io_.gpu(kCpPerfctrCpSel0, kPerfCpAlwaysCount);

    if (!ubwc::valid(p.ubwc)) return false;
    set_ubwc();

    io_.gpu(kRbbmInterfaceHangIntCntl, kHangIntCntl);
    wr_saved(kUcheClientPf, kUcheClientPfVal);
    io_.gmu(kGmuAoGpuCxBusyMask, kCxBusyMask);
    io_.rmw(Block::kGmu, kGmuPowerCounterSelect0, 0xff, kGmuPowerCounterBusy);
    io_.gmu(kGmuPowerCounterEnable, 1);
    set_protect();
    io_.gpu(kUcheCmdqConfig, kUcheCmdqConfigVal);
    io_.gpu(kCpAprivCntl, kAprivMask | kAprivCdRead | kAprivCdWrite);
    io_.gpu(kCpBvAprivCntl, kAprivMask);
    io_.gpu(kCpLpacAprivCntl, kAprivMask);
    if (a750_family(chip_)) {
        io_.rmw(Block::kGpu, kRbCmpDbgEcoCntl, kRbCmpUbwcMergedUfcDis, kRbCmpUbwcMergedUfcDis);
        wr_saved(kTpl1DbgEcoCntl1, kTpl1EcoA750);
    } else {
        io_.rmw(Block::kGpu, kRbCmpDbgEcoCntl, kRbCmpNonUbwcReadNoPass, kRbCmpNonUbwcReadNoPass);
    }
    wr_saved(kRbCmpDbgEcoCntl, io_.gpu(kRbCmpDbgEcoCntl));
    io_.gpu(kRbbmInt0Mask, kIntMask);

    io_.wr64(Block::kGpu, kCpSqeInstrBase, sqe_.iova);
    io_.wr64(Block::kGpu, kCpRbBase, ring_.iova);
    // BUFSZ: log2 of the ring in 8 byte units, BLKSZ: rptr report every 32 bytes
    io_.gpu(kCpRbCntl, ((__builtin_ctz(kRingBytes / 8)) << kRbCntlBufszShift) | (2u << kRbCntlBlkszShift));
    io_.wr64(Block::kGpu, kCpRbRptrAddr, memstore_.iova + kMsRptr);
    io_.wr64(Block::kGpu, kCpBvRbRptrAddr, memstore_.iova + kMsBvRptr);
    ms_set(kMsRptr, 0), ms_set(kMsBvRptr, 0);
    wptr_ = 0;
    cur_ctx_ = ~0u;
    build_pwrup_list();
    io_.barrier();
    io_.gpu(kCpSqeCntl, 1);
    return true;
}

uint32_t Gpu::ring_space() const {
    const uint32_t rptr = ms(kMsRptr) % kRingDwords;
    return (rptr + kRingDwords - wptr_ - 1) % kRingDwords;
}

bool Gpu::reserve(uint32_t dwords) {
    if (dwords >= kRingDwords) return false;
    for (uint32_t i = 0; i < 1000 && ring_space() < dwords; ++i) io_.delay(10);
    return ring_space() >= dwords;
}

void Gpu::emit(uint32_t v) {
    reinterpret_cast<uint32_t*>(ring_.mem.cpu)[wptr_] = abi::cpu_to_le32(v);
    wptr_ = (wptr_ + 1) % kRingDwords;
}

void Gpu::flush() {
    io_.barrier();
    io_.gpu(kCpRbWptr, wptr_);
}

bool Gpu::ring_idle(uint32_t timeout_us) {
    for (uint32_t waited = 0;; waited += 10) {
        if (ms(kMsRptr) == wptr_ && !(io_.gpu(kRbbmStatus) & ~kRbbmStatusCpAhbBusyCxMaster)) return true;
        if (waited >= timeout_us) return false;
        io_.delay(10);
    }
}

bool Gpu::cp_init() {
    if (!reserve(2 + 8)) return false;
    pkt7(kThreadControl, 1);
    emit(kThreadConcurrentBinDisable);
    pkt7(kMeInit, 7);
    emit(kMeInitMask);
    emit(kMeInitContexts);
    emit(kMeInitErrDetect);
    emit(kMeInitOpMode);
    emit64(pwrup_.iova);
    emit(kMeInitRestoreList);
    flush();
    return ring_idle(100000);
}

bool Gpu::start() {
    const Platform& p = io_.platform();
    if (!smmu_attached_) return false;
    if (!gmu_.resume()) {
        st_.phase = GpuPhase::kGmuFailed;
        return false;
    }
    const bool ok = hw_init() && cp_init();
    if (!ok) {
        gmu_.clear_oob(GmuOob::kGpuSet);
        st_.phase = GpuPhase::kCpFailed;
        st_.cp_status = io_.gpu(kCpInterruptStatus), st_.hw_fault = io_.gpu(kCpHwFault);
        return false;
    }
    // Leave secure mode through the zap shader, or directly where the board has none
    const int zap = p.zap_load ? p.zap_load(p.ctx) : 0;
    if (zap < 0) {
        gmu_.clear_oob(GmuOob::kGpuSet);
        st_.phase = GpuPhase::kZapFailed;
        return false;
    }
    st_.secure_zap = zap > 0;
    if (zap > 0) {
        if (!reserve(2)) return false;
        pkt7(kSetSecureMode, 1);
        emit(0);
        flush();
        if (!ring_idle(100000)) {
            gmu_.clear_oob(GmuOob::kGpuSet);
            st_.phase = GpuPhase::kZapFailed;
            return false;
        }
    } else {
        io_.gpu(kRbbmSecvidTrustCntl, 0);
    }
    gmu_.clear_oob(GmuOob::kGpuSet);
    ms_set(kMsFence, seqno_), ms_set(kMsBvFence, seqno_);
    st_.retired = seqno_;
    hang_rptr_ = ~0u;
    st_.phase = GpuPhase::kReady;
    return true;
}

void Gpu::stop() {
    if (st_.phase == GpuPhase::kReady) (void)ring_idle(100000);
    io_.gpu(kRbbmInt0Mask, 0);
    gmu_.suspend(st_.phase != GpuPhase::kReady);
    if (st_.phase == GpuPhase::kReady || st_.phase == GpuPhase::kHung) st_.phase = GpuPhase::kOff;
}

bool Gpu::submit(const Context& c, const Ib* ibs, uint32_t count, uint32_t& seqno) {
    if (st_.phase != GpuPhase::kReady || !c.pt.root_pa()) return false;
    const bool switch_pt = c.id != cur_ctx_;
    // Ring dwords of the sequence below: fixed part, page table switch, one IB packet each
    constexpr uint32_t kFixed = 37, kSwitch = 41, kPerIb = 4;
    if (count > (kRingDwords - kFixed - kSwitch) / kPerIb || !reserve(kFixed + (switch_pt ? kSwitch : 0) + kPerIb * count))
        return false;
    for (uint32_t i = 0; i < count; ++i)
        if (!ibs[i].dwords || ibs[i].dwords > kIbSizeMask) return false;
    const uint32_t s = seqno_ + 1;

    pkt7(kThreadControl, 1);
    emit(kThreadSync | kThreadBr);
    if (switch_pt) {
        // Previous work done, BR/BV synchronisation state reset, then the table switch on BR alone
        pkt7(kWaitTimestamp, 4);
        emit(0);
        emit64(memstore_.iova + kMsFence);
        emit(s - 1);
        pkt7(kThreadControl, 1);
        emit(kThreadSync | kThreadBoth);
        pkt7(kResetContextState, 1);
        emit(kResetOnChipTs | kResetResourceTable | kResetBvBrCounter | kResetGlobalLocalTs);
        pkt7(kThreadControl, 1);
        emit(kThreadSync | kThreadBoth);
        pkt7(kEventWrite7, 1);
        emit(kLrzCacheFlush);
        pkt7(kThreadControl, 1);
        emit(kThreadSync | kThreadBr);
        pkt4(kRbbmPerfctrSramInitCmd, 1);
        emit(1);
        pkt7(kSmmuTableUpdate, 4);
        emit(static_cast<uint32_t>(c.pt.root_pa()));
        emit(static_cast<uint32_t>(c.pt.root_pa() >> 32) | (c.asid << 16));
        emit(0); // CONTEXTIDR
        emit(0); // context bank
        pkt7(kMemWrite, 5);
        emit64(memstore_.iova + kMsTtbr0);
        emit64(c.pt.root_pa());
        emit(c.id);
        pkt7(kThreadControl, 1);
        emit(kThreadSync | kThreadBr);
        // Linux sends 0x31 here (CACHE_INVALIDATE on a6xx, CACHE_CLEAN on a7xx); the a7xx invalidate follows
        pkt7(kEventWrite7, 1);
        emit(kCacheClean);
        pkt7(kEventWrite7, 1);
        emit(kCacheInvalidate7);
        pkt7(kWaitRegMem, 6);
        emit(kWaitEq);
        emit(kRbbmPerfctrSramInitStatus);
        emit(0);
        emit(1);
        emit(1);
        emit(0);
    }
    pkt7(kThreadControl, 1);
    emit(kThreadBoth);
    pkt7(kSetMarker, 1);
    emit(kMarkerIfpcDisable);
    for (uint32_t i = 0; i < count; ++i) {
        pkt7(kIndirectBuffer, 3);
        emit64(ibs[i].iova);
        emit(ibs[i].dwords);
    }
    pkt4(kCpScratch0 + 2, 1);
    emit(s);
    pkt7(kThreadControl, 1);
    emit(kThreadBr);
    pkt7(kEventWrite7, 1);
    emit(kCcuInvalidateDepth);
    pkt7(kEventWrite7, 1);
    emit(kCcuInvalidateColor);
    pkt7(kThreadControl, 1);
    emit(kThreadBv);
    // BV writes its fence first; BR waits for it so that the ring fence covers both pipes
    pkt7(kEventWrite7, 4);
    emit(kCacheClean | kEvWriteEnabled);
    emit64(memstore_.iova + kMsBvFence);
    emit(s);
    pkt7(kThreadControl, 1);
    emit(kThreadBr);
    pkt7(kWaitTimestamp, 4);
    emit(0);
    emit64(memstore_.iova + kMsBvFence);
    emit(s);
    pkt7(kEventWrite7, 4);
    emit(kCacheClean | kEvIrq | kEvWriteEnabled);
    emit64(memstore_.iova + kMsFence);
    emit(s);
    pkt7(kThreadControl, 1);
    emit(kThreadBoth);
    pkt7(kSetMarker, 1);
    emit(kMarkerIfpcEnable);
    flush();

    seqno_ = s, seqno = s;
    cur_ctx_ = c.id;
    ++st_.submitted;
    return true;
}

uint32_t Gpu::retired() const { return st_.phase == GpuPhase::kOff ? st_.retired : ms(kMsFence); }

bool Gpu::wait(uint32_t seqno, uint32_t timeout_us) {
    for (uint32_t waited = 0;; waited += 10) {
        if (static_cast<int32_t>(retired() - seqno) >= 0) return true;
        if (waited >= timeout_us || st_.phase != GpuPhase::kReady) return false;
        io_.delay(10);
    }
}

bool Gpu::irq() {
    const uint32_t s = io_.gpu(kRbbmInt0Status);
    io_.gpu(kRbbmIntClearCmd, s);
    st_.last_irq = s;
    if (s & kIntFault) {
        ++st_.faults;
        st_.cp_status = io_.gpu(kCpInterruptStatus), st_.hw_fault = io_.gpu(kCpHwFault);
        st_.hung_seqno = retired() + 1;
        st_.phase = GpuPhase::kHung;
    }
    const Platform& p = io_.platform();
    SmmuFault f{};
    if (p.smmu_fault && p.smmu_fault(p.ctx, f)) {
        ++st_.faults;
        st_.fault_iova = f.iova;
        st_.hung_seqno = retired() + 1;
        st_.phase = GpuPhase::kHung;
        if (p.smmu_resume) p.smmu_resume(p.ctx, true);
    }
    if (gmu_.irq()) st_.phase = GpuPhase::kHung;
    const uint32_t r = retired();
    const bool done = r != st_.retired;
    st_.retired = r;
    return done || (s & kIntCpCacheFlushTs);
}

bool Gpu::hang_check() {
    if (st_.phase != GpuPhase::kReady) return st_.phase == GpuPhase::kHung;
    const uint32_t r = retired(), rptr = ms(kMsRptr);
    if (r == seqno_) {
        hang_rptr_ = ~0u;
        return false;
    }
    const bool stuck = rptr == hang_rptr_ && r == hang_retired_;
    hang_rptr_ = rptr, hang_retired_ = r;
    if (!stuck) return false;
    ++st_.hangs;
    st_.hung_seqno = r + 1;
    st_.cp_status = io_.gpu(kCpInterruptStatus), st_.hw_fault = io_.gpu(kCpHwFault);
    st_.phase = GpuPhase::kHung;
    return true;
}

bool Gpu::recover() {
    // Halt the SQE, force the GMU and GX off, and come back with an empty ring; pending work retires as failed
    if (gmu_.status().phase == GmuPhase::kReady) io_.gpu(kCpSqeCntl, 3);
    io_.gpu(kRbbmInt0Mask, 0);
    gmu_.suspend(true);
    st_.phase = GpuPhase::kOff;
    st_.retired = seqno_;
    ++st_.recoveries;
    return start();
}

} // namespace fb::adreno
