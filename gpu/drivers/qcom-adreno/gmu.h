// Qualcomm Adreno 7xx graphics management unit (GMU): firmware load, boot, HFI session and power states
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include "abi/endian.h"
#include "drivers/qcom-adreno/chip.h"
#include "drivers/qcom-adreno/hfi.h"
#include "drivers/qcom-adreno/io.h"
#include "drivers/qcom-adreno/mmu.h"
#include "drivers/qcom-adreno/rpmh.h"

// The sequence follows what Linux does for the a7xx GMU (drm/msm adreno/a6xx_gmu.c): the host loads the Cortex-M3
// firmware into its tightly coupled memories and the cache backing, starts the core, opens the HFI queues, sends the
// power tables and then talks to it through HFI messages and out-of-band (OOB) interrupt handshakes.
namespace fb::adreno {

// GMU firmware image: a sequence of blocks {addr, size in bytes, type, value, data}, all little endian
struct GmuFwBlock {
    uint32_t addr = 0, size = 0, type = 0, value = 0;
    const uint8_t* data = nullptr;
};
constexpr uint32_t kGmuFwBlockHeader = 16;

// Calls fn for each block with data; false on a truncated image
template <class Fn> bool gmu_fw_blocks(const uint8_t* fw, size_t bytes, Fn fn);

// GMU address map: ITCM and DTCM at fixed GMU addresses (written through registers), the rest through the GMU's
// SMMU context (a6xx_gmu.c a6xx_gmu_fw_load / a6xx_gmu_init)
constexpr uint32_t kGmuItcmBase = 0x00000000, kGmuDtcmBase = 0x10004000, kGmuTcmBytes = 16384;
constexpr uint32_t kGmuIcacheIova = 0x00004000, kGmuIcacheBytes = (16u << 20) - 16384;
constexpr uint32_t kGmuDummyIova = 0x60000000, kGmuDummyBytes = 16384;
constexpr uint32_t kGmuDebugIova = 0x60400000, kGmuDebugBytes = 7 * 4096;
// Uncached range of the GMU for buffers without fixed address (0x60001000..0x80000000 in Linux)
constexpr uint32_t kGmuLogIova = 0x60010000, kGmuLogBytes = 16384;
constexpr uint32_t kGmuHfiIova = 0x60020000;
constexpr uint32_t kGmuVaEnd = 0x80000000;

enum class GmuOob : uint8_t { kGpuSet, kPerfcounterSet };

enum class GmuPhase : uint8_t { kOff, kNoFirmware, kBadFirmware, kNoMemory, kPowerFailed, kFwTimeout, kHfiFailed, kReady };
const char* gmu_phase_name(GmuPhase p);

struct GmuStatus {
    GmuPhase phase = GmuPhase::kOff;
    uint32_t fw_version = 0;
    uint32_t init_result = 0;
    uint32_t fw_unmatched = 0; // firmware blocks outside every GMU region
    uint32_t hfi_errors = 0;
    uint32_t last_error_msg = 0, last_error_code = 0;
    uint32_t oob_timeouts = 0;
    uint32_t boots = 0, warm_boots = 0;
    uint32_t perf_index = 0;
    bool acd = false;
};

class Gmu {
public:
    Gmu(const ChipInfo& chip, Io& io) : chip_(chip), io_(io) {}
    Gmu(const Gmu&) = delete;
    Gmu& operator=(const Gmu&) = delete;
    ~Gmu() { release(); }

    // Builds the votes, allocates and maps the GMU buffers and keeps the firmware image
    bool init(const uint8_t* fw, size_t fw_bytes);
    // Power on, firmware start and HFI session; ends with the GPU at the highest perf level
    bool resume();
    // Graceful slumber, or forced off after a fault
    void suspend(bool force);
    bool set_oob(GmuOob o);
    void clear_oob(GmuOob o);
    bool set_perf(uint32_t perf_index);
    // Pending GMU and HFI interrupts: true when the GMU reported a fatal fault (watchdog, CM3 fault)
    bool irq();
    bool idle() const;
    uint64_t always_on() const;
    void release();

    const GmuStatus& status() const { return st_; }
    const rpmh::Votes& votes() const { return votes_; }
    hfi::Queues& queues() { return q_; }
    uint32_t gx_levels() const { return votes_.gx_count; }

    // One HFI command with its acknowledgement; payload is the message without header
    bool send(uint32_t id, uint32_t* msg, uint32_t dwords, uint32_t* reply = nullptr, uint32_t reply_cap = 0);

private:
    bool alloc(DmaBuf& b, uint32_t iova, uint32_t bytes, uint32_t flags);
    void load_fw();
    void rpmh_init();
    bool rpmh_start();
    void rpmh_stop();
    void rpmh_off();
    bool fw_start(bool cold);
    bool hfi_start();
    bool wait_msgq(uint32_t timeout_us);

    const ChipInfo& chip_;
    Io& io_;
    GmuStatus st_;
    rpmh::Votes votes_;
    mmu::PageTable pt_;
    uint32_t smmu_cb_ = 0;
    bool smmu_attached_ = false;
    DmaBuf hfi_mem_, log_, debug_, dummy_, icache_;
    hfi::Queues q_;
    const uint8_t* fw_ = nullptr;
    size_t fw_bytes_ = 0;
    uint32_t seq_ = 0;
    uint32_t acd_mask_ = 0, acd_count_ = 0;
    uint32_t acd_level_[hfi::kPerfGxLevels]{};
    bool powered_ = false;
    bool fw_started_ = false;
    bool pdc_sleep_ = false;
};

template <class Fn> bool gmu_fw_blocks(const uint8_t* fw, size_t bytes, Fn fn) {
    auto le = [&](size_t o) { return abi::rd_le32(fw + o); };
    for (size_t off = 0; off < bytes;) {
        if (bytes - off < kGmuFwBlockHeader) return false;
        GmuFwBlock b{le(off), le(off + 4), le(off + 8), le(off + 12), fw + off + kGmuFwBlockHeader};
        if (b.size > bytes - off - kGmuFwBlockHeader) return false;
        if (b.size && !fn(b)) return false;
        off += kGmuFwBlockHeader + b.size;
    }
    return true;
}

} // namespace fb::adreno
