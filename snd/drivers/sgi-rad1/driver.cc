// SGI RAD and RADICAL PCI Audio driver (PCI 10a9:0005)
// Analog DAC/ADC (Mic/Line), AES/IEC958 TX/RX (CS8412 rate detect & IEC-958 subcodes),
// and 8-channel ADAT Lightpipe TX/RX (IRIX recovery state machine & 14-bit MSC clock check).
// Copyright (C) 2008-2026 René Rebe <rene@exactco.de>
// Copyright (C) 2004-2007 Stanislaw Skowronek <skylark@unaligned.org>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "drivers/snd_drv.h"
#include "usr/usr.h"

namespace snd {
namespace {

// Pipe indices (match hardware descriptor RAM & running descriptor slots).
constexpr uint32_t kPipeAdatRx     = 0u;
constexpr uint32_t kPipeAesRx      = 1u;
constexpr uint32_t kPipeAdc        = 2u;
constexpr uint32_t kPipeAdatTx     = 5u;
constexpr uint32_t kPipeAesTx      = 6u;
constexpr uint32_t kPipeDac        = 7u;
constexpr uint32_t kPipeCount      = 9u;

// SGI RAD1 / RADICAL MMIO register offsets (BAR0, little-endian 32-bit registers).
constexpr uintptr_t kRegAdatRxMscUst  = 0x0004u;
constexpr uintptr_t kRegChipStatus1   = 0x0038u;
constexpr uintptr_t kRegChipStatus0   = 0x003Cu;
constexpr uintptr_t kRegAdatRxCtrl    = 0x0044u;
constexpr uintptr_t kRegAesRxCtrl     = 0x0048u;
constexpr uintptr_t kRegAdcCtrl       = 0x004Cu;
constexpr uintptr_t kRegAdatTxCtrl    = 0x0050u;
constexpr uintptr_t kRegAesTxCtrl     = 0x0054u;
constexpr uintptr_t kRegDacCtrl       = 0x0058u;
constexpr uintptr_t kRegMiscCtrl      = 0x0070u;
constexpr uintptr_t kRegPciHoldoff    = 0x0074u;
constexpr uintptr_t kRegPciArbCtrl    = 0x0078u;
constexpr uintptr_t kRegVolumeCtrl    = 0x007Cu; // RAD: 4x8-bit attenuation; RADICAL: master-clock mux
constexpr uintptr_t kRegReset         = 0x0080u;
constexpr uintptr_t kRegGpio0         = 0x0084u;
constexpr uintptr_t kRegGpio1         = 0x0088u;
constexpr uintptr_t kRegGpio2         = 0x008Cu;
constexpr uintptr_t kRegGpio3         = 0x0090u;
constexpr uintptr_t kRegClockgenIctl  = 0x00A0u;
constexpr uintptr_t kRegClockgenRem   = 0x00A4u;
constexpr uintptr_t kRegFreqSynthMux  = 0x00A8u; // [0..3], indexed as [3 - cg]
constexpr uintptr_t kRegMpll0Lock     = 0x00B8u;
constexpr uintptr_t kRegMpll1Lock     = 0x00BCu;

constexpr uintptr_t kRegPciDescrBase  = 0x0400u; // 16 x {loadr, hiadr, control} (12 bytes each)
constexpr uintptr_t kRegPciLcBase     = 0x04C0u; // 9 x {loadr, control} (8 bytes each)
constexpr uintptr_t kRegPciHiadrBase  = 0x0508u; // 9 x hiadr (4 bytes each)

constexpr uintptr_t kRegAdatSubTxa    = 0x1000u; // 30 dwords (120 bytes)
constexpr uintptr_t kRegAdatSubTxb    = 0x1080u; // 30 dwords (120 bytes)
constexpr uintptr_t kRegAesSubTxaLu   = 0x1100u;
constexpr uintptr_t kRegAesSubTxaLc   = 0x1118u;
constexpr uintptr_t kRegAesSubTxaLv   = 0x1130u;
constexpr uintptr_t kRegAesSubTxaRu   = 0x1148u;
constexpr uintptr_t kRegAesSubTxaRc   = 0x1160u;
constexpr uintptr_t kRegAesSubTxaRv0  = 0x1178u;
constexpr uintptr_t kRegAesSubTxbLu   = 0x1180u;
constexpr uintptr_t kRegAesSubTxbLc   = 0x1198u;
constexpr uintptr_t kRegAesSubTxbLv   = 0x11B0u;
constexpr uintptr_t kRegAesSubTxbRu   = 0x11C8u;
constexpr uintptr_t kRegAesSubTxbRc   = 0x11E0u;
constexpr uintptr_t kRegAesSubTxbRv0  = 0x11F8u;
constexpr uintptr_t kRegAesSubTxaRv2  = 0x1200u;
constexpr uintptr_t kRegAesSubTxbRv2  = 0x1210u;
constexpr size_t    kRad1MinBarBytes  = 0x1224u;

constexpr uint32_t kDmaEnable         = 1u << 0;
constexpr uint32_t kRxOptical         = 1u << 3;
constexpr uint32_t kOpticalMask       = 3u << 9;
constexpr uint32_t kOpticalAdat       = 1u << 10;
constexpr uint32_t kAdatRxCondition   = 1u << 6;
constexpr uint32_t kAdatRxHold        = 1u << 6;
constexpr uint32_t kAdatRxReset       = 1u << 7;
constexpr uint32_t kDmaCountMask      = 0xFFFFFF80u;
constexpr uint32_t kMscMask           = 0x3FFFu;
constexpr uint32_t kAdcMicControl     = 0x03000000u;
constexpr uint32_t kAdcLineControl    = 0x05000000u;
constexpr uint8_t  kRevRad            = 12u;
constexpr uint8_t  kRevRadical        = 13u;

constexpr uint32_t kPipeRingBytes     = 65536u; // 128-byte aligned DMA ring per pipe (S24 in 32-bit words)

enum class AdatRxState : uint8_t {
    kUnchecked = 0,
    kReady     = 1,
    kRecovering = 2,
};

struct RadPipe {
    int32_t* va = nullptr;
    uint64_t pa = 0;
    uint32_t control = 0;      // Control register without kDmaEnable
    uint32_t sw_pos = 0;       // Producer (TX) or consumer (RX) byte offset in DMA ring
    uint32_t last_hw_pos = 0;  // Last observed hardware byte offset
    uint32_t buffered = 0;     // Unplayed DMA bytes remaining (TX)
    bool     running = false;
};

struct RadChip;

struct RadEndpoint {
    SndDev   base{};
    RadChip* chip = nullptr;
    uint32_t tx_pipe = kPipeCount;
    uint32_t rx_pipe = kPipeCount;
    bool     is_adat = false;
    bool     is_aes = false;
};

struct RadChip {
    uintptr_t   mmio = 0;
    uint8_t     rev_major = 0;
    uint32_t    reset = 0;
    uint32_t    misc = 0;
    uint32_t    attenuation = 0xD6D6D6D6u;
    uint32_t    radical_mux = 0;
    uint8_t     cap_vol = 84u; // ~0xD6 / 255
    AdatRxState adat_rx_state = AdatRxState::kUnchecked;
    uint64_t    adat_retry_us = 0;
    uint32_t    adat_msc = 0;
    uint64_t    adat_time_us = 0;
    RadPipe     pipes[kPipeCount]{};
    RadEndpoint endpoints[3]{}; // [0]=Analog (RAD only), [1]=AES, [2]=ADAT
    size_t      endpoint_count = 0;

    bool has_analog() const { return rev_major == kRevRad; }
};

RadChip g_chip{};

inline uint32_t r32(const RadChip& c, uintptr_t off) {
    return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(c.mmio + off));
}
inline void w32(const RadChip& c, uintptr_t off, uint32_t v) {
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    *reinterpret_cast<volatile uint32_t*>(c.mmio + off) = abi::cpu_to_le32(v);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

uintptr_t pipe_ctrl_off(uint32_t pipe_id) {
    switch (pipe_id) {
    case kPipeAdc:    return kRegAdcCtrl;
    case kPipeDac:    return kRegDacCtrl;
    case kPipeAesRx:  return kRegAesRxCtrl;
    case kPipeAesTx:  return kRegAesTxCtrl;
    case kPipeAdatRx: return kRegAdatRxCtrl;
    case kPipeAdatTx: return kRegAdatTxCtrl;
    default:          return 0;
    }
}

int clockgen_id(const RadChip& c, uint32_t pipe_id) {
    switch (pipe_id) {
    case kPipeAdc:    return 0;
    case kPipeDac:    return 1;
    case kPipeAesTx:  return c.has_analog() ? 2 : 0;
    case kPipeAdatTx: return c.has_analog() ? 3 : 1;
    default:          return -1; // Digital inputs use recovered clocks.
    }
}

uint32_t rad1_gcd(uint32_t x, uint32_t y) {
    if (x < y) { const uint32_t t = x; x = y; y = t; }
    while (y) { const uint32_t t = y; y = x % y; x = t; }
    return x;
}

void rad1_reduce_fraction(uint32_t& n, uint32_t& d, uint32_t max_val) {
    const uint32_t g = rad1_gcd(n, d);
    if (!g) return;
    n /= g;
    d /= g;
    while (n > max_val || d > max_val) {
        n >>= 1;
        d >>= 1;
    }
}

void rad1_set_clock(RadChip& c, uint32_t cg, uint32_t rate) {
    if (rate < 32000u) rate = 32000u;
    if (rate > 48000u) rate = 48000u;
    uint32_t base = (176400u % rate == 0u) ? 176400u : 192000u;
    const uint32_t muxsel = (base == 192000u) ? 1u : 0u;
    rad1_reduce_fraction(base, rate, 0xFFFFu);
    const uint32_t div = base / rate;
    uint32_t rem = base % rate;
    rad1_reduce_fraction(rem, rate, 0xFFFFu);
    const uint32_t flags = (rem * 2u < rate) ? 0x600u : 0x200u;

    c.reset |= (1u << (8u + cg));
    w32(c, kRegReset, c.reset);
    if (!c.has_analog()) {
        // RADICAL aliases offset 0x7c to its master-clock mux rather than analog volume.
        const uint32_t synth_shift  = cg ? 2u : 0u;
        const uint32_t source_shift = cg ? 6u : 4u;
        c.radical_mux &= ~((3u << synth_shift) | (3u << source_shift));
        c.radical_mux |= (cg << synth_shift);
        w32(c, kRegVolumeCtrl, c.radical_mux);
    }
    w32(c, kRegFreqSynthMux + static_cast<uintptr_t>(3u - cg) * 4u, muxsel);
    w32(c, kRegClockgenRem, (rem << 16) | ((0x10000u - rate) & 0xFFFFu));
    w32(c, kRegClockgenIctl, flags | (1u << (28u + cg)) | (div - 1u));
    c.reset &= ~(1u << (8u + cg));
    w32(c, kRegReset, c.reset);
}

void rad1_write_aes_tx_subcode(const RadChip& c, const uint8_t sub_lc[24], const uint8_t sub_rc[24]) {
    uint32_t lc[6]{}, rc[6]{};
    for (uint32_t i = 0; i < 6u; ++i) {
        for (uint32_t j = 0; j < 4u; ++j) {
            lc[i] |= static_cast<uint32_t>(sub_lc[i * 4u + j]) << (j * 8u);
            rc[i] |= static_cast<uint32_t>(sub_rc[i * 4u + j]) << (j * 8u);
        }
    }
    for (uint32_t i = 0; i < 6u; ++i) {
        const uintptr_t o = static_cast<uintptr_t>(i) * 4u;
        w32(c, kRegAesSubTxaLu + o, 0u);
        w32(c, kRegAesSubTxaLc + o, lc[i]);
        w32(c, kRegAesSubTxaLv + o, 0u);
        w32(c, kRegAesSubTxaRu + o, 0u);
        w32(c, kRegAesSubTxaRc + o, rc[i]);
        w32(c, kRegAesSubTxbLu + o, 0u);
        w32(c, kRegAesSubTxbLc + o, lc[i]);
        w32(c, kRegAesSubTxbLv + o, 0u);
        w32(c, kRegAesSubTxbRu + o, 0u);
        w32(c, kRegAesSubTxbRc + o, rc[i]);
    }
    for (uint32_t i = 0; i < 2u; ++i) {
        w32(c, kRegAesSubTxaRv0 + static_cast<uintptr_t>(i) * 4u, 0u);
        w32(c, kRegAesSubTxbRv0 + static_cast<uintptr_t>(i) * 4u, 0u);
    }
    for (uint32_t i = 0; i < 4u; ++i) {
        w32(c, kRegAesSubTxaRv2 + static_cast<uintptr_t>(i) * 4u, 0u);
        w32(c, kRegAesSubTxbRv2 + static_cast<uintptr_t>(i) * 4u, 0u);
    }
}

void rad1_set_aes_tx_subcode(const RadChip& c, uint32_t rate) {
    uint8_t lc[24]{}, rc[24]{};
    lc[0] = rc[0] = 0x04u; // PRO=0, !AUDIO=0, COPY=1, PRE=000, MODE=00
    lc[1] = rc[1] = 0x01u; // Laser Optical, CD IEC-908
    lc[2] = 0x10u;         // SOURCE=0, CHANNEL=1
    rc[2] = 0x20u;         // SOURCE=0, CHANNEL=2
    uint8_t fs = 0x10u;    // Level III fallback
    if (rate == 32000u)      fs = 0x0Cu; // Level I, 32 kHz
    else if (rate == 44100u) fs = 0x00u; // Level I, 44.1 kHz
    else if (rate == 48000u) fs = 0x04u; // Level I, 48 kHz
    lc[3] = rc[3] = fs;
    rad1_write_aes_tx_subcode(c, lc, rc);
}

uint32_t rad1_aes_rx_rate(const RadChip& c) {
    // IRIX rad_cs8412_rate_table, including the 44,056 Hz pull-down code.
    static constexpr uint32_t kCs8412Rates[8] = {
        0u, 48000u, 44100u, 32000u, 48000u, 44100u, 44056u, 32000u,
    };
    const uint32_t code = (r32(c, kRegChipStatus0) >> 24) & 7u;
    return kCs8412Rates[code];
}

bool rad1_adat_route(const RadChip& c, bool playback) {
    return playback ? ((c.misc & kOpticalAdat) != 0u)
                    : ((c.pipes[kPipeAdatRx].control & kRxOptical) != 0u);
}

int32_t rad1_set_route(RadChip& c, bool playback, bool adat) {
    const uint32_t aes = playback ? kPipeAesTx : kPipeAesRx;
    const uint32_t ad  = playback ? kPipeAdatTx : kPipeAdatRx;
    if (adat == rad1_adat_route(c, playback)) return 0;
    if (c.pipes[aes].running || c.pipes[ad].running) return abi::kErrBusy;
    if (playback) {
        c.misc &= ~kOpticalMask;
        if (adat) c.misc |= kOpticalAdat;
        w32(c, kRegMiscCtrl, c.misc);
    } else {
        c.pipes[aes].control &= ~kRxOptical;
        c.pipes[ad].control  &= ~kRxOptical;
        if (adat) c.pipes[ad].control  |= kRxOptical;
        else      c.pipes[aes].control |= kRxOptical;
        w32(c, pipe_ctrl_off(aes), c.pipes[aes].control);
        w32(c, pipe_ctrl_off(ad),  c.pipes[ad].control);
    }
    return 1;
}

uint32_t rad1_adat_msc(const RadChip& c) {
    return r32(c, kRegAdatRxMscUst) >> 18;
}

bool rad1_adat_rate_matches(uint32_t rate, uint32_t frames, uint64_t us) {
    if (us < 20000ULL || us > 250000ULL) return false;
    const uint64_t measured = (static_cast<uint64_t>(frames) * 1000000ULL) / us;
    return measured >= rate - rate / 100u && measured <= rate + rate / 100u;
}

// IRIX rad_check_adat_rx: hold bit 6, pulse bit 7 every 100 ms, release when condition clears.
void rad1_adat_recover(RadChip& c, abi::IoRing& ring, uint32_t status) {
    const bool bad = (status & kAdatRxCondition) != 0u;
    const uint64_t now = usr::clock_us(ring);
    if (c.adat_rx_state == AdatRxState::kReady && bad) {
        c.adat_rx_state = AdatRxState::kUnchecked;
    }
    if (c.adat_rx_state == AdatRxState::kUnchecked) {
        if (!bad) {
            c.adat_rx_state = AdatRxState::kReady;
            return;
        }
        w32(c, kRegReset, c.reset | kAdatRxHold | kAdatRxReset);
        c.reset |= kAdatRxHold;
        w32(c, kRegReset, c.reset);
        c.adat_rx_state = AdatRxState::kRecovering;
        c.adat_retry_us = now + 100000ULL;
    } else if (c.adat_rx_state == AdatRxState::kRecovering) {
        if (!bad) {
            c.reset &= ~kAdatRxHold;
            w32(c, kRegReset, c.reset);
            c.adat_rx_state = AdatRxState::kReady;
        } else if (now >= c.adat_retry_us) {
            w32(c, kRegReset, c.reset | kAdatRxReset);
            w32(c, kRegReset, c.reset);
            c.adat_retry_us = now + 100000ULL;
        }
    }
}

uint32_t rad1_position(const RadChip& c, uint32_t pipe_id) {
    const uint32_t ctrl = r32(c, kRegPciLcBase + static_cast<uintptr_t>(pipe_id) * 8u + 4u);
    const uint32_t pos = kPipeRingBytes + (ctrl & kDmaCountMask);
    return (pos < kPipeRingBytes) ? pos : 0u;
}

void rad1_setup_dma(RadChip& c, uint32_t pipe_id) {
    RadPipe& p = c.pipes[pipe_id];
    const uint32_t lo = static_cast<uint32_t>(p.pa & 0xFFFFFFFFULL);
    const uint32_t hi = static_cast<uint32_t>(p.pa >> 32);
    const uint32_t count = ((0u - kPipeRingBytes) & kDmaCountMask) | (pipe_id << 3);

    const uintptr_t dbase = kRegPciDescrBase + static_cast<uintptr_t>(pipe_id) * 12u;
    w32(c, dbase + 4u, hi);
    w32(c, dbase + 0u, lo);
    w32(c, dbase + 8u, count);

    w32(c, kRegPciHiadrBase + static_cast<uintptr_t>(pipe_id) * 4u, hi);
    w32(c, kRegPciLcBase + static_cast<uintptr_t>(pipe_id) * 8u + 0u, lo);
    w32(c, kRegPciLcBase + static_cast<uintptr_t>(pipe_id) * 8u + 4u, count);

    p.sw_pos = 0u;
    p.last_hw_pos = 0u;
    p.buffered = 0u;
}

void rad1_run_pipe(RadChip& c, uint32_t pipe_id, bool start) {
    const uintptr_t reg = pipe_ctrl_off(pipe_id);
    if (!reg) return;
    RadPipe& p = c.pipes[pipe_id];
    p.running = start;
    w32(c, reg, p.control | (start ? kDmaEnable : 0u));
    (void)r32(c, reg);
    if (!start) (void)r32(c, reg);
}

bool rad1_alloc_pipe_dma(RadPipe& p, abi::IoRing& ring) {
    if (p.va) return true;
    abi::Sqe sqe = usr::make_sqe(abi::OpCode::kDmaAlloc, 0, 0, kPipeRingBytes, 0, 240);
    sqe.aux[0] = 0xFFFFFFFFULL; // 32-bit direct DMA safe on IP30 Bridge & 32-bit PCI hosts
    uint64_t pa = 0;
    sqe.offset = reinterpret_cast<uintptr_t>(&pa);
    const int64_t va = usr::ring_call(ring, sqe);
    if (va <= 0 || pa == 0 || (pa & 0x7Fu) != 0u) return false;
    p.va = reinterpret_cast<int32_t*>(static_cast<uintptr_t>(va));
    p.pa = pa;
    __builtin_memset(p.va, 0, kPipeRingBytes);
    return true;
}

void rad1_hw_init(RadChip& c, abi::IoRing& ring) {
    w32(c, kRegReset, 0xFFFFFFFFu);
    usr::sleep_ms(ring, 2);
    w32(c, kRegReset, 0xFFE3CFFEu);
    w32(c, kRegPciHoldoff, 0x08000010u);
    w32(c, kRegPciArbCtrl, 0x00FAC688u);

    c.pipes[kPipeAdc].control    = kAdcMicControl;
    c.pipes[kPipeDac].control    = 0x20000000u;
    c.pipes[kPipeAesRx].control  = 0x00000018u;
    c.pipes[kPipeAdatRx].control = 0xA0000000u;
    c.pipes[kPipeAesTx].control  = c.has_analog() ? 0x40000000u : 0u;
    c.pipes[kPipeAdatTx].control = c.has_analog() ? 0x60000000u : 0x20000000u;

    static constexpr uint32_t kPcmPipes[] = {
        kPipeAdc, kPipeDac, kPipeAesRx, kPipeAesTx, kPipeAdatRx, kPipeAdatTx
    };
    for (uint32_t pid : kPcmPipes) w32(c, pipe_ctrl_off(pid), c.pipes[pid].control);

    if (!c.has_analog()) {
        w32(c, kRegGpio0, 0u);
        w32(c, kRegGpio1, 0u);
        w32(c, kRegGpio2, 0u);
        w32(c, kRegGpio3, 0u);
        w32(c, kRegVolumeCtrl, 0u);
    } else {
        w32(c, kRegGpio3, 2u);
    }
    w32(c, kRegMiscCtrl, 0x1500u);
    w32(c, kRegMpll0Lock, 0x9FFFFFFFu);
    w32(c, kRegMpll1Lock, 0x9FFFFFFFu);
    w32(c, kRegReset, 0xFFE3C0FEu);
    usr::sleep_ms(ring, 2);
    w32(c, kRegClockgenIctl, 0x02000001u);
    w32(c, kRegReset, 0xFFE24070u);
    usr::sleep_ms(ring, 2);
    c.reset = 0xFFE20000u;
    w32(c, kRegReset, c.reset);

    if (c.has_analog()) {
        w32(c, kRegGpio2, 2u);
        c.attenuation = 0xD6D6D6D6u;
        w32(c, kRegVolumeCtrl, c.attenuation);
    }
    usr::sleep_ms(ring, 2);

    // Baseline RAD misc control; bits [10:9] select optical TX (0 = IEC958, BIT(10) = ADAT).
    c.misc = 0x1040u;
    w32(c, kRegMiscCtrl, c.misc);

    const uint32_t cg_count = c.has_analog() ? 4u : 2u;
    for (uint32_t cg = 0; cg < cg_count; ++cg) rad1_set_clock(c, cg, 48000u);
    rad1_set_aes_tx_subcode(c, 48000u);

    // Clear both 120-byte ADAT TX subcode banks.
    for (uint32_t i = 0; i < 30u; ++i) {
        w32(c, kRegAdatSubTxa + static_cast<uintptr_t>(i) * 4u, 0u);
        w32(c, kRegAdatSubTxb + static_cast<uintptr_t>(i) * 4u, 0u);
    }
    if (c.has_analog()) w32(c, kRegGpio1, 3u);
    usr::sleep_ms(ring, 10);
}

// --- SndDev Callbacks ---

bool rad_set_volume(SndDev* self, uint8_t vol) {
    auto* ep = reinterpret_cast<RadEndpoint*>(self);
    RadChip& c = *ep->chip;
    if (!c.has_analog()) return false;
    if (vol > 100u) vol = 100u;
    ep->base.volume = vol;
    const uint32_t gain = (static_cast<uint32_t>(vol) * 255u) / 100u;
    c.attenuation = (c.attenuation & 0x0000FFFFu) | (gain << 16) | (gain << 24);
    w32(c, kRegVolumeCtrl, c.attenuation);
    return true;
}

uint32_t rad_set_rate(SndDev* self, abi::IoRing& /*ring*/, uint32_t rate) {
    auto* ep = reinterpret_cast<RadEndpoint*>(self);
    RadChip& c = *ep->chip;
    if (ep->is_aes || ep->is_adat) {
        // Digital TX supports discrete 32000, 44100, and 48000 Hz.
        if (rate <= 38000u)      rate = 32000u;
        else if (rate <= 46000u) rate = 44100u;
        else                     rate = 48000u;
    } else {
        if (rate < 32000u) rate = 32000u;
        if (rate > 48000u) rate = 48000u;
    }
    const int cg = clockgen_id(c, ep->tx_pipe);
    if (cg >= 0) rad1_set_clock(c, static_cast<uint32_t>(cg), rate);
    if (ep->tx_pipe == kPipeAesTx) rad1_set_aes_tx_subcode(c, rate);
    ep->base.sample_rate = rate;
    return rate;
}

void rad_update_tx_progress(RadChip& c, uint32_t pipe_id) {
    RadPipe& p = c.pipes[pipe_id];
    if (!p.running) return;
    const uint32_t hw = rad1_position(c, pipe_id);
    const uint32_t consumed = (hw + kPipeRingBytes - p.last_hw_pos) % kPipeRingBytes;
    p.last_hw_pos = hw;
    if (consumed >= p.buffered) p.buffered = 0u;
    else                        p.buffered -= consumed;
}

int32_t rad_write_pcm(SndDev* self, abi::IoRing& ring, const void* pcm, size_t bytes) {
    auto* ep = reinterpret_cast<RadEndpoint*>(self);
    RadChip& c = *ep->chip;
    if (ep->tx_pipe >= kPipeCount || !pcm || bytes == 0) return 0;

    // Auto-route optical TX to ADAT when playing on ADAT endpoint.
    if (ep->is_adat && !rad1_adat_route(c, true)) {
        if (rad1_set_route(c, true, true) < 0) return abi::kErrBusy;
    }

    RadPipe& p = c.pipes[ep->tx_pipe];
    if (!rad1_alloc_pipe_dma(p, ring)) return abi::kErrNoMem;

    if (!p.running) {
        __builtin_memset(p.va, 0, kPipeRingBytes);
        rad1_setup_dma(c, ep->tx_pipe);
    } else {
        rad_update_tx_progress(c, ep->tx_pipe);
    }

    // Input is S16LE (2 bytes/sample); hardware DMA is native 32-bit S24 words (4 bytes/sample).
    const uint32_t free_dma = (kPipeRingBytes > p.buffered + 512u) ? (kPipeRingBytes - p.buffered - 512u) : 0u;
    const uint32_t frame_s16 = static_cast<uint32_t>(ep->base.channels) * 2u;
    const uint32_t max_in = (free_dma / 2u) / frame_s16 * frame_s16;
    if (max_in == 0u) return 0;

    size_t take = (bytes > max_in) ? max_in : bytes;
    take = (take / frame_s16) * frame_s16;
    if (take == 0) return 0;

    const auto* src = static_cast<const uint8_t*>(pcm);
    const size_t samples = take / 2u;
    uint32_t word_idx = (p.sw_pos / 4u) % (kPipeRingBytes / 4u);
    const uint32_t ring_words = kPipeRingBytes / 4u;
    for (size_t i = 0; i < samples; ++i) {
        const int16_t s16 = static_cast<int16_t>(
            static_cast<uint16_t>(src[i * 2u]) | (static_cast<uint16_t>(src[i * 2u + 1u]) << 8));
        // Native 32-bit S24 word: Xtalk Bridge word-value DMA (no byte-swap) preserves BE CPU values.
        p.va[word_idx] = static_cast<int32_t>(s16) << 8;
        if (++word_idx >= ring_words) word_idx = 0u;
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    p.sw_pos = word_idx * 4u;
    p.buffered += static_cast<uint32_t>(samples * 4u);

    if (!p.running) {
        rad1_run_pipe(c, ep->tx_pipe, true);
    }
    ep->base.frames_played += take / frame_s16;
    return static_cast<int32_t>(take);
}

int32_t rad_read_pcm(SndDev* self, abi::IoRing& ring, void* pcm, size_t bytes) {
    auto* ep = reinterpret_cast<RadEndpoint*>(self);
    RadChip& c = *ep->chip;
    if (ep->rx_pipe >= kPipeCount || !pcm || bytes == 0) return 0;

    RadPipe& p = c.pipes[ep->rx_pipe];
    if (!p.running) {
        if (ep->rx_pipe == kPipeAdc) {
            // Apply Mic (input 0) vs Line (input 1) capture routing + capture clock.
            p.control = (ep->base.input == 1u) ? kAdcLineControl : kAdcMicControl;
            rad1_set_clock(c, 0u, ep->base.sample_rate);
        } else if (ep->rx_pipe == kPipeAesRx) {
            if (rad1_aes_rx_rate(c) == 0u) return abi::kErrIo;
        } else if (ep->rx_pipe == kPipeAdatRx) {
            if (!rad1_adat_route(c, false) && rad1_set_route(c, false, true) < 0) return abi::kErrBusy;
            uint32_t st = r32(c, kRegChipStatus1);
            for (uint32_t tries = 0; tries < 10u && (st & kAdatRxCondition) != 0u; ++tries) {
                rad1_adat_recover(c, ring, st);
                usr::sleep_ms(ring, 20);
                st = r32(c, kRegChipStatus1);
            }
            if ((st & kAdatRxCondition) != 0u) return abi::kErrIo;
            c.adat_msc = rad1_adat_msc(c);
            c.adat_time_us = usr::clock_us(ring);
        }
        if (!rad1_alloc_pipe_dma(p, ring)) return abi::kErrNoMem;
        __builtin_memset(p.va, 0, kPipeRingBytes);
        rad1_setup_dma(c, ep->rx_pipe);
        rad1_run_pipe(c, ep->rx_pipe, true);
    }

    if (ep->rx_pipe == kPipeAdatRx) {
        const uint32_t st = r32(c, kRegChipStatus1);
        rad1_adat_recover(c, ring, st);
        if ((st & kAdatRxCondition) != 0u) {
            rad1_run_pipe(c, kPipeAdatRx, false);
            return abi::kErrIo;
        }
        const uint64_t now = usr::clock_us(ring);
        const uint64_t interval = now - c.adat_time_us;
        if (interval >= 100000ULL) {
            const uint32_t msc = rad1_adat_msc(c);
            const bool rate_ok = (interval > 250000ULL) ||
                rad1_adat_rate_matches(ep->base.sample_rate, (msc - c.adat_msc) & kMscMask, interval);
            c.adat_msc = msc;
            c.adat_time_us = now;
            if (!rate_ok) {
                rad1_run_pipe(c, kPipeAdatRx, false);
                return abi::kErrIo;
            }
        }
    }

    const uint32_t hw = rad1_position(c, ep->rx_pipe);
    const uint32_t avail_dma = (hw + kPipeRingBytes - p.sw_pos) % kPipeRingBytes;
    const uint32_t frame_s16 = static_cast<uint32_t>(ep->base.channels) * 2u;
    const uint32_t max_out = (avail_dma / 2u) / frame_s16 * frame_s16;
    if (max_out == 0u) return 0;

    size_t take = (bytes > max_out) ? max_out : bytes;
    take = (take / frame_s16) * frame_s16;
    if (take == 0) return 0;

    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    auto* dst = static_cast<uint8_t*>(pcm);
    const size_t samples = take / 2u;
    uint32_t word_idx = (p.sw_pos / 4u) % (kPipeRingBytes / 4u);
    const uint32_t ring_words = kPipeRingBytes / 4u;
    for (size_t i = 0; i < samples; ++i) {
        const int16_t s16 = static_cast<int16_t>(p.va[word_idx] >> 8);
        dst[i * 2u]      = static_cast<uint8_t>(static_cast<uint16_t>(s16) & 0xFFu);
        dst[i * 2u + 1u] = static_cast<uint8_t>(static_cast<uint16_t>(s16) >> 8);
        if (++word_idx >= ring_words) word_idx = 0u;
    }
    p.sw_pos = word_idx * 4u;
    ep->base.frames_recorded += take / frame_s16;
    return static_cast<int32_t>(take);
}

void rad_stop_capture(SndDev* self, abi::IoRing& /*ring*/) {
    auto* ep = reinterpret_cast<RadEndpoint*>(self);
    if (ep->rx_pipe < kPipeCount) rad1_run_pipe(*ep->chip, ep->rx_pipe, false);
}

uint32_t rad_poll(SndDev* self, abi::IoRing& ring) {
    auto* ep = reinterpret_cast<RadEndpoint*>(self);
    RadChip& c = *ep->chip;
    bool active = false;
    if (ep->tx_pipe < kPipeCount && c.pipes[ep->tx_pipe].running) {
        rad_update_tx_progress(c, ep->tx_pipe);
        if (c.pipes[ep->tx_pipe].buffered == 0u) {
            rad1_run_pipe(c, ep->tx_pipe, false);
        } else {
            active = true;
        }
    }
    if (ep->rx_pipe == kPipeAdatRx && c.pipes[kPipeAdatRx].running) {
        rad1_adat_recover(c, ring, r32(c, kRegChipStatus1));
        active = true;
    }
    return active ? 10u : 0u;
}

int32_t rad_ctl_cmd(SndDev* self, abi::IoRing& /*ring*/, const char* cmd, size_t len) {
    auto* ep = reinterpret_cast<RadEndpoint*>(self);
    RadChip& c = *ep->chip;
    while (len > 0 && (cmd[len - 1] == '\n' || cmd[len - 1] == '\r')) --len;
    if (usr::starts_with(cmd, len, "capvol ")) {
        if (!c.has_analog()) return abi::kErrNotImpl;
        uint32_t v = 0;
        for (size_t i = 7; i < len && cmd[i] >= '0' && cmd[i] <= '9'; ++i) v = v * 10u + static_cast<uint32_t>(cmd[i] - '0');
        if (v > 100u) v = 100u;
        c.cap_vol = static_cast<uint8_t>(v);
        const uint32_t gain = (v * 255u) / 100u;
        c.attenuation = (c.attenuation & 0xFFFF0000u) | gain | (gain << 8);
        w32(c, kRegVolumeCtrl, c.attenuation);
        return static_cast<int32_t>(len);
    }
    if (usr::str_eq(cmd, len, "optical_tx adat")) return rad1_set_route(c, true, true) >= 0 ? static_cast<int32_t>(len) : abi::kErrBusy;
    if (usr::str_eq(cmd, len, "optical_tx aes"))  return rad1_set_route(c, true, false) >= 0 ? static_cast<int32_t>(len) : abi::kErrBusy;
    if (usr::str_eq(cmd, len, "optical_rx adat")) return rad1_set_route(c, false, true) >= 0 ? static_cast<int32_t>(len) : abi::kErrBusy;
    if (usr::str_eq(cmd, len, "optical_rx aes"))  return rad1_set_route(c, false, false) >= 0 ? static_cast<int32_t>(len) : abi::kErrBusy;
    return abi::kErrInval;
}

size_t rad_ctl_status(SndDev* self, char* out, size_t cap) {
    auto* ep = reinterpret_cast<RadEndpoint*>(self);
    const RadChip& c = *ep->chip;
    const uint32_t aes_rx = rad1_aes_rx_rate(c);
    const char* adat_st = (c.adat_rx_state == AdatRxState::kReady) ? "ready"
                        : (c.adat_rx_state == AdatRxState::kRecovering) ? "recovering"
                        : ((r32(c, kRegChipStatus1) & kAdatRxCondition) ? "nolink" : "ok");
    return usr::fmt_buf(
        out, cap, "rad=%s optical_tx=%s optical_rx=%s aes_rx_hz=%u adat_rx=%s capvol=%u\n",
        c.has_analog() ? "RAD" : "RADICAL",
        rad1_adat_route(c, true) ? "adat" : "aes",
        rad1_adat_route(c, false) ? "adat" : "aes",
        aes_rx, adat_st, static_cast<unsigned>(c.cap_vol));
}

} // namespace

size_t probe_rad1_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo, SndDev** out, size_t max_cards) {
    const uintptr_t mmio = abi::pci_bar_va(pinfo, 0);
    if (pinfo.vendor != abi::kPciVendSgi || pinfo.device != abi::kPciDevSgiRad1 || mmio == 0) return 0;
    if (pinfo.bar[0].map_size < kRad1MinBarBytes || max_cards == 0) return 0;

    const uint8_t rev_major = static_cast<uint8_t>(pinfo.rev >> 4);
    if (rev_major != kRevRad && rev_major != kRevRadical) {
        usr::KlogLine(ring).s("[sgi-rad1] unsupported RAD revision 0x").x(pinfo.rev, 2);
        return 0;
    }

    g_chip = RadChip{};
    g_chip.mmio      = mmio;
    g_chip.rev_major = rev_major;

    rad1_hw_init(g_chip, ring);
    usr::pci_dma_on(ring, pinfo);

    size_t added = 0;
    auto add_ep = [&](const char* name, uint32_t tx_p, uint32_t rx_p, uint16_t ch,
                      bool analog_vol, bool is_aes, bool is_adat) {
        if (added >= max_cards || g_chip.endpoint_count >= 3u) return;
        RadEndpoint& ep = g_chip.endpoints[g_chip.endpoint_count++];
        ep = RadEndpoint{};
        ep.chip             = &g_chip;
        ep.tx_pipe          = tx_p;
        ep.rx_pipe          = rx_p;
        ep.is_aes           = is_aes;
        ep.is_adat          = is_adat;
        ep.base.name        = name;
        ep.base.hw_present  = true;
        ep.base.sample_rate = 48000u;
        ep.base.channels    = ch;
        ep.base.bits        = 16u;
        ep.base.volume      = 84u;
        ep.base.write_pcm   = rad_write_pcm;
        ep.base.read_pcm    = rad_read_pcm;
        ep.base.stop_capture = rad_stop_capture;
        ep.base.set_rate    = rad_set_rate;
        ep.base.poll        = rad_poll;
        ep.base.ctl_cmd     = rad_ctl_cmd;
        ep.base.ctl_status  = rad_ctl_status;
        if (analog_vol) {
            ep.base.set_volume = rad_set_volume;
            (void)ep.base.inputs.push(SndDev::Input{0u, 1u, true});  // Mic (0x03000000)
            (void)ep.base.inputs.push(SndDev::Input{1u, 1u, false}); // Line (0x05000000)
        }
        out[added++] = &ep.base;
    };

    if (g_chip.has_analog()) {
        add_ep("sgi-rad1-analog", kPipeDac, kPipeAdc, 2u, true, false, false);
    }
    add_ep(g_chip.has_analog() ? "sgi-rad1-aes"  : "sgi-radical-aes",  kPipeAesTx,  kPipeAesRx,  2u, false, true,  false);
    add_ep(g_chip.has_analog() ? "sgi-rad1-adat" : "sgi-radical-adat", kPipeAdatTx, kPipeAdatRx, 8u, false, false, true);

    usr::KlogLine(ring).s("[sgi-rad1] SGI ").s(g_chip.has_analog() ? "RAD" : "RADICAL")
        .s(" rev 0x").x(pinfo.rev, 2).s(" ready (").u(added).s(" PCM endpoints: ")
        .s(g_chip.has_analog() ? "analog+AES+ADAT8)" : "AES+ADAT8)");
    return added;
}

} // namespace snd
