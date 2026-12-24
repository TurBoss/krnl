// Apple Silicon Multi-Channel Audio (MCA) + Audio DMA (ADMAC) driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "abi/endian.h"
#include "abi/platform.h"
#include "common/hwio.h"
#include "common/klog.h"
#include "common/pci_client.h"
#include "drivers/snd_drv.h"

namespace snd {
namespace {

// Apple ADMAC global registers.
enum AdmacGlobalReg : uint32_t {
    kAdmacTxEn       = 0x0000u, // TX channel enable (write-1-to-set)
    kAdmacTxEnClr    = 0x0004u, // TX channel enable clear
    kAdmacRxEn       = 0x0008u, // RX channel enable (write-1-to-set)
    kAdmacRxEnClr    = 0x000Cu, // RX channel enable clear
    kAdmacIrqStatus  = 0x0030u, // Global IRQ status (output 0)
    kAdmacIrqMask    = 0x0040u, // Global IRQ mask (output 0)
};

// Apple ADMAC per-channel register block (even = TX, odd = RX).
constexpr uint32_t kAdmacChBase     = 0x8000u;
constexpr uint32_t kAdmacChStride   = 0x0200u;
enum AdmacChReg : uint32_t {
    kChCtl           = 0x000u, // Channel control
    kChDescRing      = 0x004u, // Descriptor ring status
    kChReportRing    = 0x008u, // Report ring status
    kChResidue       = 0x00Cu, // Bytes remaining in current descriptor
    kChIntStatus     = 0x020u, // Per-channel interrupt status
    kChIntMask       = 0x024u, // Per-channel interrupt mask
    kChBusWidth      = 0x040u, // Word & frame width config
    kChRingWrite     = 0x070u, // Descriptor FIFO write port (4x u32)
    kChRingRead      = 0x074u, // Descriptor FIFO read port
    kChReportRead    = 0x078u, // Completion report FIFO read port (4x u32)
    kChReportWrite   = 0x07Cu, // Completion report FIFO write port
};

constexpr uint32_t kChCtlResetRings = 1u << 0;
constexpr uint32_t kChCtlResetStat  = 1u << 1;
constexpr uint32_t kRingEmpty       = 1u << 8;
constexpr uint32_t kRingFull        = 1u << 9;
constexpr uint32_t kChIntDescDone   = 1u << 0;
constexpr uint32_t kChIntErr        = 1u << 4;
constexpr uint32_t kChIntAll        = 0x1Fu;

constexpr uint32_t kBusWidth16      = 1u;      // 16-bit bus words
constexpr uint32_t kBusWidth32      = 2u;      // 32-bit bus words
constexpr uint32_t kBusFrame2Words  = 1u << 4; // 2 words per stereo frame
constexpr uint32_t kDescFlagNotify  = 1u << 16;

// Apple MCA per-cluster registers (0x4000 stride per cluster).
constexpr uint32_t kMcaClusterStride     = 0x4000u;
enum McaClusterReg : uint32_t {
    kMcaStatus            = 0x000u,
    kMcaMclkConf          = 0x004u,
    kMcaSyncgenStatus     = 0x100u,
    kMcaSyncgenMclkSel    = 0x104u,
    kMcaSyncgenHiTicks    = 0x108u,
    kMcaSyncgenLoTicks    = 0x10Cu,
    kMcaTxSerdesStatus    = 0x200u,
    kMcaTxSerdesConf      = 0x204u,
    kMcaTxSerdesBitstart  = 0x208u,
    kMcaTxSerdesSlotMask0 = 0x20Cu,
    kMcaTxSerdesSlotMask1 = 0x210u,
    kMcaTxSerdesSlotMask2 = 0x214u,
    kMcaTxSerdesSlotMask3 = 0x218u,
    kMcaTxDmaConf         = 0x300u,
};

constexpr uint32_t kMcaMclkEn       = 1u << 0;
constexpr uint32_t kSyncgenEn       = 1u << 0;
constexpr uint32_t kSyncgenRst      = 1u << 1;
constexpr uint32_t kSerdesEn        = 1u << 0;
constexpr uint32_t kSerdesRst       = 1u << 1;
constexpr uint32_t kSerdesWidth16   = 0u << 4;
constexpr uint32_t kSerdesWidth32   = 3u << 4;
constexpr uint32_t kSerdesBclkPol   = 1u << 10;
constexpr uint32_t kSerdesMsbFirst  = 1u << 12;
constexpr uint32_t kDmaConfEn       = 1u << 0;

constexpr uint32_t kDefaultMclkHz   = 24576000u; // 512 * 48 kHz standard audio MCLK
constexpr size_t   kNumPeriods      = 8u;
constexpr size_t   kPeriodBytes     = 8192u;     // Up to 2048 stereo S16 frames or 1024 stereo S32 frames
constexpr size_t   kDmaTotalBytes   = kNumPeriods * kPeriodBytes;

struct AppleMcaAudio {
    SndDev    base{};
    uintptr_t mca_base = 0;
    uintptr_t admac_base = 0;
    uint32_t  mclk_hz = kDefaultMclkHz;
    uint32_t  admac_irq = 0;
    uint32_t  cluster = 0;
    uint32_t  tx_ch = 0; // ADMAC TX channel (2 * cluster)

    uintptr_t dma_va = 0;
    uint64_t  dma_pa = 0;

    bool      use_s32 = false;  // Output 32-bit PCM words (S32_LE) vs 16-bit (S16_LE)
    bool      tdm_mode = false; // false = I2S (bitstart=1), true = TDM (bitstart=0)
    bool      running = false;
    uint32_t  next_period = 0;
    uint32_t  desc_id = 0;
    uint32_t  in_flight = 0;
    uint32_t  reports_total = 0;

    uintptr_t cluster_base() const { return mca_base + static_cast<uintptr_t>(cluster) * kMcaClusterStride; }
    uintptr_t ch_base() const { return admac_base + kAdmacChBase + static_cast<uintptr_t>(tx_ch) * kAdmacChStride; }

    uint32_t mca_r32(uint32_t off) const { return usr::mmio_le_r32(cluster_base() + off); }
    void     mca_w32(uint32_t off, uint32_t v) const { usr::mmio_le_w32(cluster_base() + off, v); }

    uint32_t admac_r32(uint32_t off) const { return usr::mmio_le_r32(admac_base + off); }
    void     admac_w32(uint32_t off, uint32_t v) const { usr::mmio_le_w32(admac_base + off, v); }

    uint32_t ch_r32(uint32_t off) const { return usr::mmio_le_r32(ch_base() + off); }
    void     ch_w32(uint32_t off, uint32_t v) const { usr::mmio_le_w32(ch_base() + off, v); }

    void stop_hw() {
        admac_w32(kAdmacTxEnClr, 1u << tx_ch);
        mca_w32(kMcaTxSerdesStatus, kSerdesRst);
        mca_w32(kMcaSyncgenStatus, kSyncgenRst);
        ch_w32(kChCtl, kChCtlResetRings | kChCtlResetStat);
        ch_w32(kChCtl, 0u);
        ch_w32(kChIntStatus, kChIntAll);
        running = false;
        in_flight = 0;
    }

    void configure_hw() {
        stop_hw();

        // 1. Configure ADMAC TX channel bus width (16-bit or 32-bit stereo frames) and interrupts.
        const uint32_t width = use_s32 ? kBusWidth32 : kBusWidth16;
        ch_w32(kChBusWidth, width | kBusFrame2Words);
        ch_w32(kChIntStatus, kChIntAll);
        ch_w32(kChIntMask, admac_irq ? (kChIntDescDone | kChIntErr) : 0u);
        if (admac_irq) admac_w32(kAdmacIrqMask, admac_r32(kAdmacIrqMask) | (1u << tx_ch));

        // 2. Program MCA cluster MCLK & SYNCGEN BCLK divider for stereo 2-slot frame.
        const uint32_t slot_bits = use_s32 ? 32u : 16u;
        const uint32_t bclk_hz = base.sample_rate * 2u * slot_bits;
        uint32_t half_ticks = bclk_hz ? (mclk_hz / (2u * bclk_hz)) : 4u;
        if (half_ticks < 1u) half_ticks = 1u;

        mca_w32(kMcaStatus, kMcaMclkEn);
        mca_w32(kMcaSyncgenMclkSel, cluster & 0x0Fu);
        mca_w32(kMcaSyncgenHiTicks, half_ticks - 1u);
        mca_w32(kMcaSyncgenLoTicks, half_ticks - 1u);

        // 3. Configure TX SERDES for stereo I2S (1-bit delay) or TDM (0-bit delay), slots 0 & 1 active.
        const uint32_t serdes_conf =
            1u |                                        // 2 slots (slots - 1)
            (use_s32 ? kSerdesWidth32 : kSerdesWidth16) |
            kSerdesMsbFirst |
            (tdm_mode ? 0u : kSerdesBclkPol) |
            ((cluster & 0x0Fu) << 16);
        mca_w32(kMcaTxSerdesConf, serdes_conf);
        mca_w32(kMcaTxSerdesBitstart, tdm_mode ? 0u : 1u);
        // Active slots have their mask bits cleared (slots 0 & 1 unmasked; 2..127 masked).
        mca_w32(kMcaTxSerdesSlotMask0, ~0x3u);
        mca_w32(kMcaTxSerdesSlotMask1, 0xFFFFFFFFu);
        mca_w32(kMcaTxSerdesSlotMask2, 0xFFFFFFFFu);
        mca_w32(kMcaTxSerdesSlotMask3, 0xFFFFFFFFu);
        mca_w32(kMcaTxDmaConf, kDmaConfEn);

        // 4. Bring SYNCGEN and TX SERDES out of reset and enable clocks.
        mca_w32(kMcaSyncgenStatus, kSyncgenEn);
        mca_w32(kMcaTxSerdesStatus, kSerdesEn);
        usr::io_mb();
    }

    uint32_t drain_reports() {
        uint32_t drained = 0;
        for (uint32_t guard = 0; guard < 32u; ++guard) {
            if (ch_r32(kChReportRing) & kRingEmpty) break;
            // Pop 4x32-bit report record (count, timestamp/aux, flags, id).
            (void)ch_r32(kChReportRead);
            (void)ch_r32(kChReportRead);
            (void)ch_r32(kChReportRead);
            (void)ch_r32(kChReportRead);
            ++drained;
            ++reports_total;
            if (in_flight > 0u) --in_flight;
        }
        const uint32_t ist = ch_r32(kChIntStatus);
        if (ist) ch_w32(kChIntStatus, ist);
        return drained;
    }

    bool submit_period(uint32_t period_idx, uint32_t byte_len) {
        if (ch_r32(kChDescRing) & kRingFull) return false;
        const uint64_t pa = dma_pa + static_cast<uint64_t>(period_idx) * kPeriodBytes;
        const uint32_t id = (desc_id++) & 0xFFu;

        usr::io_mb();
        // Push 4x32-bit ADMAC descriptor: addr_lo, addr_hi, length, flags | id.
        ch_w32(kChRingWrite, static_cast<uint32_t>(pa & 0xFFFFFFFFu));
        ch_w32(kChRingWrite, static_cast<uint32_t>(pa >> 32));
        ch_w32(kChRingWrite, byte_len);
        ch_w32(kChRingWrite, kDescFlagNotify | id);
        ++in_flight;

        if (!running) {
            admac_w32(kAdmacTxEn, 1u << tx_ch);
            running = true;
        }
        return true;
    }
};

AppleMcaAudio g_apple_mca{};

bool mca_set_volume(SndDev* base, uint8_t volume) {
    base->volume = volume > 100u ? 100u : volume;
    return true;
}

uint32_t mca_set_rate(SndDev* base, abi::IoRing& /*ring*/, uint32_t rate) {
    auto& d = *reinterpret_cast<AppleMcaAudio*>(base);
    uint32_t chosen = 48000u;
    if (rate <= 46000u) chosen = 44100u;
    else if (rate >= 72000u) chosen = 96000u;
    if (chosen != base->sample_rate) {
        base->sample_rate = chosen;
        d.configure_hw();
    }
    return base->sample_rate;
}

uint32_t mca_poll(SndDev* base, abi::IoRing& /*ring*/) {
    auto& d = *reinterpret_cast<AppleMcaAudio*>(base);
    d.drain_reports();
    if (d.running && d.in_flight == 0u) {
        d.admac_w32(kAdmacTxEnClr, 1u << d.tx_ch);
        d.running = false;
        return 0u;
    }
    return d.running ? 20u : 0u;
}

int32_t mca_write_pcm(SndDev* base, abi::IoRing& ring, const void* pcm, size_t bytes) {
    auto& d = *reinterpret_cast<AppleMcaAudio*>(base);
    if (!pcm) return abi::kErrInval;

    // Input from snd-srv is interleaved stereo S16_LE (4 bytes/frame).
    constexpr size_t kInFrameBytes = 4u;
    const size_t max_in_bytes = d.use_s32 ? (kPeriodBytes / 2u) : kPeriodBytes;
    const size_t in_bytes = (bytes < max_in_bytes ? bytes : max_in_bytes) & ~(kInFrameBytes - 1u);
    if (in_bytes == 0u) return 0;

    d.drain_reports();
    // Wait until a period slot in the cyclic DMA ring is free.
    for (uint32_t wait = 0; wait < 25u && (d.in_flight >= kNumPeriods - 1u || (d.ch_r32(kChDescRing) & kRingFull)); ++wait) {
        if (d.admac_irq) {
            (void)usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqWait, d.admac_irq, 0, 0, 10u, 271));
        } else {
            usr::sleep_ms(ring, 5u);
        }
        d.drain_reports();
    }
    if (d.in_flight >= kNumPeriods || (d.ch_r32(kChDescRing) & kRingFull)) {
        ++base->underruns;
        return 0;
    }

    const uint32_t period = d.next_period;
    d.next_period = (d.next_period + 1u) % kNumPeriods;
    uint8_t* const dst = reinterpret_cast<uint8_t*>(d.dma_va + static_cast<uintptr_t>(period) * kPeriodBytes);
    const auto* const src = static_cast<const uint8_t*>(pcm);

    // Apply software volume gain and convert S16_LE -> S16_LE or S32_LE cleanly on any host endianness.
    const int32_t gain = static_cast<int32_t>(base->volume);
    const size_t nsamples = in_bytes / 2u;
    uint32_t dma_bytes = 0;

    if (d.use_s32) {
        for (size_t i = 0; i < nsamples; ++i) {
            const int16_t s16 = static_cast<int16_t>(abi::rd_le16(src + i * 2u));
            const int32_t scaled = (static_cast<int32_t>(s16) * gain) / 100;
            const uint32_t s32 = static_cast<uint32_t>(scaled) << 16;
            abi::wr_le32(dst + i * 4u, s32);
        }
        dma_bytes = static_cast<uint32_t>(nsamples * 4u);
    } else {
        for (size_t i = 0; i < nsamples; ++i) {
            const int16_t s16 = static_cast<int16_t>(abi::rd_le16(src + i * 2u));
            const int32_t scaled = (static_cast<int32_t>(s16) * gain) / 100;
            abi::wr_le16(dst + i * 2u, static_cast<uint16_t>(static_cast<int16_t>(scaled)));
        }
        dma_bytes = static_cast<uint32_t>(nsamples * 2u);
    }

    if (!d.submit_period(period, dma_bytes)) {
        ++base->underruns;
        return 0;
    }
    base->frames_played += in_bytes / kInFrameBytes;
    return static_cast<int32_t>(in_bytes);
}

bool cmd_eq(const char* cmd, size_t len, const char* want) {
    size_t i = 0;
    while (want[i] && i < len && cmd[i] == want[i]) ++i;
    return want[i] == '\0' && (i == len || cmd[i] == '\n' || cmd[i] == '\r');
}

int32_t mca_ctl_cmd(SndDev* base, abi::IoRing& /*ring*/, const char* cmd, size_t len) {
    auto& d = *reinterpret_cast<AppleMcaAudio*>(base);
    if (cmd_eq(cmd, len, "fmt s32")) {
        d.use_s32 = true;
        d.configure_hw();
        return abi::kErrOk;
    }
    if (cmd_eq(cmd, len, "fmt s16")) {
        d.use_s32 = false;
        d.configure_hw();
        return abi::kErrOk;
    }
    if (cmd_eq(cmd, len, "mode tdm")) {
        d.tdm_mode = true;
        d.configure_hw();
        return abi::kErrOk;
    }
    if (cmd_eq(cmd, len, "mode i2s")) {
        d.tdm_mode = false;
        d.configure_hw();
        return abi::kErrOk;
    }
    return abi::kErrInval;
}

size_t mca_ctl_status(SndDev* base, char* out, size_t cap) {
    const auto& d = *reinterpret_cast<const AppleMcaAudio*>(base);
    size_t n = 0;
    auto put_s = [&](const char* s) {
        while (*s && n + 1u < cap) out[n++] = *s++;
    };
    auto put_u = [&](uint32_t v) {
        char tmp[12];
        int k = 0;
        do {
            tmp[k++] = static_cast<char>('0' + v % 10u);
            v /= 10u;
        } while (v && k < 11);
        while (k > 0 && n + 1u < cap) out[n++] = tmp[--k];
    };
    put_s("apple-mca cluster=");
    put_u(d.cluster);
    put_s(" mode=");
    put_s(d.tdm_mode ? "tdm" : "i2s");
    put_s(" fmt=");
    put_s(d.use_s32 ? "S32_LE" : "S16_LE");
    put_s(" rate=");
    put_u(base->sample_rate);
    put_s(" inflight=");
    put_u(d.in_flight);
    put_s("\n");
    if (cap > 0u) out[n] = '\0';
    return n;
}

} // namespace

SndDev* probe_apple_mca(abi::IoRing& ring) {
    abi::PlatformDevInfo mca_dev{}, admac_dev{};
    if (!usr::find_platform_dev(ring, abi::kPlatformAppleMca, mca_dev)) return nullptr;
    if (!usr::find_platform_dev(ring, abi::kPlatformAppleAdmac, admac_dev)) return nullptr;
    if (!mca_dev.mmio_va || mca_dev.mmio_size < 0x400u) return nullptr;
    if (!admac_dev.mmio_va || admac_dev.mmio_size < kAdmacChBase + kAdmacChStride) return nullptr;

    uint64_t va = 0, pa = 0;
    abi::Sqe alloc = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, kDmaTotalBytes, 0, 272);
    alloc.aux[0] = reinterpret_cast<uintptr_t>(&pa);
    alloc.aux[1] = reinterpret_cast<uintptr_t>(&va);
    alloc.aux[2] = 0u; // Full 64-bit DMA capable
    if (usr::ring_call(ring, alloc) != 0 || !va) return nullptr;

    g_apple_mca = AppleMcaAudio{};
    auto& d = g_apple_mca;
    d.mca_base   = static_cast<uintptr_t>(mca_dev.mmio_va);
    d.admac_base = static_cast<uintptr_t>(admac_dev.mmio_va);
    d.mclk_hz    = mca_dev.clock_hz ? mca_dev.clock_hz : kDefaultMclkHz;
    d.admac_irq  = admac_dev.irq;
    d.cluster    = 0u;
    d.tx_ch      = 0u;
    d.dma_va     = static_cast<uintptr_t>(va);
    d.dma_pa     = pa;
    d.use_s32    = false;
    d.tdm_mode   = false;

    if (d.admac_irq &&
        usr::ring_call(ring, usr::make_sqe(abi::OpCode::kIrqClaim, d.admac_irq, 0, 0, 0, 273)) != 0) {
        d.admac_irq = 0u;
    }

    d.base.name        = "apple-mca-audio";
    d.base.hw_present  = true;
    d.base.sample_rate = 48000u;
    d.base.channels    = 2u;
    d.base.bits        = 16u;
    d.base.volume      = 80u;
    d.base.write_pcm   = mca_write_pcm;
    d.base.set_volume  = mca_set_volume;
    d.base.set_rate    = mca_set_rate;
    d.base.poll        = mca_poll;
    d.base.ctl_cmd     = mca_ctl_cmd;
    d.base.ctl_status  = mca_ctl_status;

    d.configure_hw();
    usr::KlogLine(ring).s("[snd] Apple MCA + ADMAC audio ready mclk=").u(d.mclk_hz / 1000u)
                       .s("kHz irq=").u(d.admac_irq);
    return &d.base;
}

} // namespace snd
