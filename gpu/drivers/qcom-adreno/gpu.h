// Qualcomm Adreno 7xx GPU core: firmware, hardware init, command processor ring, contexts, fences and recovery
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "common/vec.h"
#include "drivers/qcom-adreno/chip.h"
#include "drivers/qcom-adreno/gmu.h"
#include "drivers/qcom-adreno/io.h"
#include "drivers/qcom-adreno/mmu.h"
#include "drivers/qcom-adreno/pm4.h"

namespace fb::adreno {

// GPU address space: bit 48 selects the global (TTBR1) half that holds the driver's own buffers; processes start at
// 16 MiB in the lower half (Linux adreno_iommu_create_vm / ADRENO_VM_START)
constexpr uint64_t kGlobalVaBase = mmu::kUpperHalf | 0x100000000ull;
constexpr uint64_t kGlobalVaEnd = mmu::kUpperHalf | 0xfffffffff000ull;
constexpr uint64_t kUserVaBase = 16ull << 20;
constexpr uint64_t kUcheTrapAddr = 0x1fffffffff000ull; // the last page of the address space, never mapped

constexpr uint32_t kRingBytes = 32768;
constexpr uint32_t kRingDwords = kRingBytes / 4;

// Memstore words written by the CP
enum MemstoreSlot : uint32_t { kMsRptr = 0, kMsBvRptr = 4, kMsFence = 8, kMsBvFence = 12, kMsTtbr0 = 16, kMsCtx = 24 };

struct GpuBuf {
    DmaBuf mem;
    uint64_t iova = 0;
    uint64_t bytes = 0; // mapped bytes, page aligned
};

// One GPU address space: the TTBR0 half, switched by the CP in the ring
struct Context {
    mmu::PageTable pt;
    uint32_t asid = 0;
    uint32_t id = 0;
};

struct Ib {
    uint64_t iova = 0;
    uint32_t dwords = 0;
};

enum class GpuPhase : uint8_t { kOff, kNoFirmware, kBadFirmware, kNoMemory, kGmuFailed, kCpFailed, kZapFailed, kReady, kHung };
const char* gpu_phase_name(GpuPhase p);

struct GpuStatus {
    GpuPhase phase = GpuPhase::kOff;
    uint32_t submitted = 0, retired = 0;
    uint32_t hangs = 0, recoveries = 0, faults = 0;
    uint32_t last_irq = 0, cp_status = 0, hw_fault = 0;
    uint32_t hung_seqno = 0;
    uint64_t fault_iova = 0;
    bool secure_zap = false;
    uint32_t restore_regs = 0;
};

struct GpuOptions {
    bool ifpc = false; // inter-frame power collapse; needs the register restore list on real hardware first
};

class Gpu {
public:
    Gpu(const ChipInfo& chip, const Platform& p) : chip_(chip), io_(p), gmu_(chip, io_) {}
    Gpu(const Gpu&) = delete;
    Gpu& operator=(const Gpu&) = delete;
    ~Gpu() { release(); }

    // Loads the SQE and GMU firmware, sets up the global address space, the ring and the GMU buffers
    bool init(const GpuOptions& opt = {});
    // GMU up, hardware init, CP start, secure mode off
    bool start();
    void stop();
    void release();

    bool create_context(Context& c);
    void destroy_context(Context& c);
    // Global buffer for the driver: CPU and GPU mapped, flags of mmu::Flag
    bool alloc_global(GpuBuf& b, uint64_t bytes, uint32_t flags);
    void free_global(GpuBuf& b);

    // Queues the IBs in the address space of c; seqno is the fence value that completes them. False when the ring
    // has no room or the GPU is not ready.
    bool submit(const Context& c, const Ib* ibs, uint32_t count, uint32_t& seqno);
    uint32_t retired() const;
    bool wait(uint32_t seqno, uint32_t timeout_us);
    // Interrupt of the GPU; true when fences completed
    bool irq();
    // Called periodically: true when the CP made no progress on pending work since the last call
    bool hang_check();
    // Resets the GPU through the GMU after a hang or fault; the pending submissions fail and retire
    bool recover();

    const GpuStatus& status() const { return st_; }
    const Gmu& gmu() const { return gmu_; }
    Gmu& gmu() { return gmu_; }
    Io& io() { return io_; }
    const GpuBuf& ring() const { return ring_; }
    const GpuBuf& memstore() const { return memstore_; }
    const GpuBuf& sqe() const { return sqe_; }
    const GpuBuf& pwrup() const { return pwrup_; }
    uint32_t wptr() const { return wptr_; }
    mmu::PageTable& global() { return global_; }

private:
    struct RegVal {
        uint32_t reg, value, pipe; // pipe: 0 for a plain register, else the aperture pipe
    };

    bool load_firmware();
    bool hw_init();
    bool cp_init();
    bool ring_idle(uint32_t timeout_us);
    void set_protect();
    void set_ubwc();
    // GX register that the CP restores after IFPC or preemption
    void wr_saved(uint32_t reg, uint32_t v, uint32_t pipe = 0);
    void build_pwrup_list();

    uint32_t ring_space() const;
    bool reserve(uint32_t dwords);
    void emit(uint32_t v);
    void emit64(uint64_t v) { emit(static_cast<uint32_t>(v)), emit(static_cast<uint32_t>(v >> 32)); }
    void pkt7(uint32_t op, uint32_t count) { emit(pm4::type7(op, count)); }
    void pkt4(uint32_t reg, uint32_t count) { emit(pm4::type4(reg, count)); }
    void flush();
    uint32_t ms(uint32_t slot) const;
    void ms_set(uint32_t slot, uint32_t v);

    const ChipInfo& chip_;
    Io io_;
    Gmu gmu_;
    GpuOptions opt_;
    GpuStatus st_;
    mmu::PageTable global_;
    Context kernel_ctx_;
    bool smmu_attached_ = false;
    uint64_t next_global_ = kGlobalVaBase;
    GpuBuf ring_, memstore_, sqe_, pwrup_;
    uint8_t* sqe_fw_ = nullptr;
    size_t sqe_bytes_ = 0;
    uint8_t* gmu_fw_ = nullptr;
    size_t gmu_bytes_ = 0;
    uint32_t wptr_ = 0;
    uint32_t seqno_ = 0;
    uint32_t cur_ctx_ = ~0u;
    uint32_t next_ctx_ = 1;
    uint32_t hang_rptr_ = ~0u, hang_retired_ = 0;
    usr::Vec<RegVal> saved_;
};

} // namespace fb::adreno
