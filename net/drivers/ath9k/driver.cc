// Atheros AR928X / AR9280 (Merlin 2.0, PCI 168c:002a) PCIe Wi-Fi driver
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "drivers/ath9k/initvals.h"
#include "drivers/ath9k/regs.h"
#include "drivers/nic.h"
#include "wifi/wifi.h"

namespace net {
namespace {

using namespace ath9k;

constexpr uint32_t kRxRing    = 64;
constexpr uint32_t kTxRing    = 32;
constexpr uint32_t kBufStride = 2048;
constexpr uint32_t kRxBufLen  = 2000;

constexpr uint16_t kAr9280Freqs2Ghz[13] = {
    2412, 2417, 2422, 2427, 2432, 2437, 2442, 2447, 2452, 2457, 2462, 2467, 2472
};

struct Ath9kDev {
    uintptr_t mmio = 0;
    uint32_t  srev = 0;
    uint8_t   mac[6]{};
    uint8_t   tx_chainmask = 0x03;
    uint8_t   rx_chainmask = 0x03;
    uint16_t  cur_freq_mhz = 2412;
    bool      radio_on = true;

    volatile Ar5416RxDesc* rx_ring = nullptr;
    uint64_t rx_ring_pa = 0;
    uint8_t* rx_bufs = nullptr;
    uint64_t rx_bufs_pa = 0;
    uint32_t rx_head = 0;
    uint32_t rx_tail = 0;

    volatile Ar5416TxDesc* tx_ring = nullptr;
    uint64_t tx_ring_pa = 0;
    uint8_t* tx_bufs = nullptr;
    uint64_t tx_bufs_pa = 0;
    uint32_t tx_prod = 0;
    uint32_t tx_cons = 0;
    int32_t  tx_last = -1;
};

inline uint32_t r32(uintptr_t b, uintptr_t o) {
    return abi::le32_to_cpu(*reinterpret_cast<const volatile uint32_t*>(b + o));
}
inline void w32(uintptr_t b, uintptr_t o, uint32_t v) {
    *reinterpret_cast<volatile uint32_t*>(b + o) = abi::cpu_to_le32(v);
}

void delay_us(uint32_t us) {
    for (uint32_t i = 0; i < us * 50u; ++i) asm volatile("" ::: "memory");
}

bool wait_reg(uintptr_t b, uintptr_t reg, uint32_t mask, uint32_t val, uint32_t timeout_us) {
    for (uint32_t i = 0; i < timeout_us; i += 10u) {
        if ((r32(b, reg) & mask) == val) return true;
        delay_us(10);
    }
    return (r32(b, reg) & mask) == val;
}

bool ath9k_wakeup(uintptr_t b) {
    w32(b, kArRtcForceWake, kArRtcForceWakeEn | kArRtcForceWakeInt);
    if (wait_reg(b, kArRtcStatus, kArRtcStatusMask, kArRtcStatusOn, 10000u)) return true;
    // Toggle RTC reset if still asleep
    w32(b, kArRtcReset, 0);
    delay_us(100);
    w32(b, kArRtcReset, 1);
    w32(b, kArRtcForceWake, kArRtcForceWakeEn | kArRtcForceWakeInt);
    return wait_reg(b, kArRtcStatus, kArRtcStatusMask, kArRtcStatusOn, 20000u);
}

bool ath9k_chip_reset(uintptr_t b) {
    w32(b, kArIer, kArIerDisable);
    w32(b, kArWa, kAr9280WaDefault);

    // Cold + warm MAC reset via RTC_RC
    w32(b, kArRtcRc, kArRtcRcMacWarm | kArRtcRcMacCold);
    delay_us(500);
    w32(b, kArRtcRc, 0);
    if (!wait_reg(b, kArRtcRc, kArRtcRcMacWarm | kArRtcRcMacCold, 0, 20000u)) return false;

    if (!ath9k_wakeup(b)) return false;

    w32(b, kArRc, kArRcAhb);
    delay_us(50);
    w32(b, kArRc, 0);
    (void)wait_reg(b, kArRc, kArRcAhb, 0, 10000u);

    // Configure endianness swap for descriptors/buffers
    if (abi::is_big_endian()) {
        w32(b, kArCfg, kArCfgSwtd | kArCfgSwtb | kArCfgSwrd | kArCfgSwrb);
    } else {
        w32(b, kArCfg, 0);
    }
    return true;
}

bool ath9k_eeprom_read(uintptr_t b, uint32_t off, uint16_t* out) {
    (void)r32(b, kAr5416EepromOff + (off << 2));
    for (uint32_t i = 0; i < 10000u; ++i) {
        const uint32_t st = r32(b, kArEepromStData);
        if ((st & (kArEepromStBusy | kArEepromStProt)) == 0) {
            if (st & kArEepromStErr) return false;
            *out = static_cast<uint16_t>(st & kArEepromStValMask);
            return true;
        }
        delay_us(5);
    }
    return false;
}

void ath9k_read_eeprom(Ath9kDev* d) {
    uint16_t w0 = 0, w1 = 0, w2 = 0, ver = 0;
    // Try AR9280 EEPROM v14 base (word 0x100): version at 0x102, MAC at 0x106..0x108, masks at 0x10F
    uint32_t base = 0x100u;
    if (ath9k_eeprom_read(d->mmio, 0x102u, &ver) && ((ver >> 12) & 0xFu) == 0xEu) {
        base = 0x100u;
    } else if (ath9k_eeprom_read(d->mmio, 0x042u, &ver) && ((ver >> 12) & 0xFu) == 0xEu) {
        base = 0x040u; // 4K EEPROM layout
    }

    if (ath9k_eeprom_read(d->mmio, base + 6u, &w0) &&
        ath9k_eeprom_read(d->mmio, base + 7u, &w1) &&
        ath9k_eeprom_read(d->mmio, base + 8u, &w2)) {
        d->mac[0] = static_cast<uint8_t>(w0 & 0xFFu);
        d->mac[1] = static_cast<uint8_t>(w0 >> 8);
        d->mac[2] = static_cast<uint8_t>(w1 & 0xFFu);
        d->mac[3] = static_cast<uint8_t>(w1 >> 8);
        d->mac[4] = static_cast<uint8_t>(w2 & 0xFFu);
        d->mac[5] = static_cast<uint8_t>(w2 >> 8);
    }

    // Validate MAC (not all-zero, not all-FF, not multicast)
    bool all0 = true, allf = true;
    for (int i = 0; i < 6; ++i) {
        all0 &= (d->mac[i] == 0x00u);
        allf &= (d->mac[i] == 0xFFu);
    }
    if (all0 || allf || (d->mac[0] & 1u)) {
        // Fallback locally-administered MAC
        d->mac[0] = 0x02; d->mac[1] = 0x03; d->mac[2] = 0x7F;
        d->mac[3] = 0x92; d->mac[4] = 0x80; d->mac[5] = 0x2A;
    }

    // Read TX/RX chainmasks from v14 base header (word base+15: low byte txMask, high byte rxMask)
    uint16_t masks = 0;
    if (ath9k_eeprom_read(d->mmio, base + 15u, &masks)) {
        const uint8_t txm = static_cast<uint8_t>(masks & 0x07u);
        const uint8_t rxm = static_cast<uint8_t>((masks >> 8) & 0x07u);
        if (txm) d->tx_chainmask = txm;
        if (rxm) d->rx_chainmask = rxm;
    }
}

void ath9k_write_table(uintptr_t b, const RegVal* tbl, size_t n) {
    for (size_t i = 0; i < n; ++i) w32(b, tbl[i].reg, tbl[i].val);
}

void ath9k_init_qcu_dcu(uintptr_t b) {
    // Disable all 10 TX queues first
    w32(b, kArQTxd, 0x3FFu);
    delay_us(50);
    // Configure Queue 0 (used for management and data)
    w32(b, kArDQcuMaskBase, 1u); // DCU 0 services QCU 0
    w32(b, kArQMiscBase, kArQMiscFspAsap | kArQMiscCbrIncrDis | kArQMiscTxeReset);
    // CWmin=15, CWmax=1023, AIFS=2
    w32(b, kArDLclIfsBase, (2u << 20) | (1023u << 10) | 15u);
    // Short/Long retry limits
    w32(b, kArDRetryLimBase, (0x20u << 16) | (0x20u << 8) | (7u << 4) | 7u);
    w32(b, kArDChntmBase, 0);
    w32(b, kArDMiscBase, 0x00000002u);
}

void ath9k_clear_keycache(uintptr_t b) {
    for (uint32_t i = 0; i < 128u; ++i) {
        const uintptr_t base = kArKeyTable0 + i * 32u;
        for (uint32_t w = 0; w < 8u; ++w) w32(b, base + w * 4u, 0);
    }
}

void ath9k_set_mac_regs(Ath9kDev* d) {
    const uint32_t lo = static_cast<uint32_t>(d->mac[0]) |
                        (static_cast<uint32_t>(d->mac[1]) << 8) |
                        (static_cast<uint32_t>(d->mac[2]) << 16) |
                        (static_cast<uint32_t>(d->mac[3]) << 24);
    const uint32_t hi = static_cast<uint32_t>(d->mac[4]) |
                        (static_cast<uint32_t>(d->mac[5]) << 8);
    w32(d->mmio, kArStaId0, lo);
    w32(d->mmio, kArStaId1, hi | kArStaId1UseDefAnt);
    // Bypass hardware encryption/decryption so net/wifi software crypto handles WEP/TKIP/CCMP
    w32(d->mmio, kArDiagSw, kArDiagEncryptDis | kArDiagDecryptDis);
    w32(d->mmio, kArBssMskL, 0xFFFFFFFFu);
    w32(d->mmio, kArBssMskU, 0x0000FFFFu);
    w32(d->mmio, kArMcastFil0, 0xFFFFFFFFu);
    w32(d->mmio, kArMcastFil1, 0xFFFFFFFFu);
}

void ath9k_program_synth_2ghz(uintptr_t b, uint16_t freq_mhz) {
    // AR9280 Merlin 2.0 2.4 GHz fractional synthesizer:
    // bMode=1 (bit 29), fracMode=1 (bit 30), aModeRefSel=0, chansel = (freq * 65536) / 15
    const uint32_t chansel = (static_cast<uint32_t>(freq_mhz) << 16) / 15u;
    const uint32_t reg = kArPhySynthFrac | kArPhySynthBmode | (chansel & 0x00FFFFFFu);
    w32(b, kArPhySynthCtrl, reg);
    delay_us(200);
}

void ath9k_init_hw(Ath9kDev* d, uint16_t freq_mhz) {
    const uintptr_t b = d->mmio;
    ath9k_write_table(b, kAr9280PcieSerdes, sizeof(kAr9280PcieSerdes) / sizeof(kAr9280PcieSerdes[0]));
    ath9k_write_table(b, kAr9280Common, sizeof(kAr9280Common) / sizeof(kAr9280Common[0]));
    ath9k_write_table(b, kAr9280Mode2Ghz, sizeof(kAr9280Mode2Ghz) / sizeof(kAr9280Mode2Ghz[0]));

    // Apply EEPROM chainmasks
    w32(b, kArPhyRxChainmask, d->rx_chainmask);
    w32(b, kArPhyCalChainmask, d->rx_chainmask);

    // 2.4 GHz 20 MHz PLL (44 MHz MAC clock on Merlin 2.0)
    w32(b, kArRtcPllCtrl, 0x0000142Cu);
    delay_us(1000);
    w32(b, kArRtcSleepClk, kArRtcForceDerClk);

    // PHY mode: 2.4 GHz OFDM + CCK dynamic
    w32(b, kArPhyMode, kArPhyModeOfdm | kArPhyModeDynamic | kArPhyModeRf2Ghz);
    w32(b, kArPhyTurbo, kArPhyFcShortEn);

    // Program initial channel frequency
    ath9k_program_synth_2ghz(b, freq_mhz);
    d->cur_freq_mhz = freq_mhz;

    // Activate PHY and run AGC + Noise Floor calibration
    w32(b, kArPhyActive, kArPhyActiveEn);
    delay_us(1000);
    w32(b, kArPhyAgcCtrl, r32(b, kArPhyAgcCtrl) | kArPhyAgcCal | kArPhyAgcNf);
    (void)wait_reg(b, kArPhyAgcCtrl, kArPhyAgcCal, 0, 20000u);

    ath9k_clear_keycache(b);
    ath9k_set_mac_regs(d);
    ath9k_init_qcu_dcu(b);

    w32(b, kArRxcfg, kArDmaSz128B);
    w32(b, kArTxcfg, kArDmaSz128B | kArFtrig128B);
    w32(b, kArRxFilter, kArRxFilterUcast | kArRxFilterMcast | kArRxFilterBcast | kArRxFilterBeacon);
}

inline uint32_t rx_desc_pa(const Ath9kDev* d, uint32_t idx) {
    return static_cast<uint32_t>(d->rx_ring_pa + static_cast<uint64_t>(idx) * sizeof(Ar5416RxDesc));
}

inline uint32_t tx_desc_pa(const Ath9kDev* d, uint32_t idx) {
    return static_cast<uint32_t>(d->tx_ring_pa + static_cast<uint64_t>(idx) * sizeof(Ar5416TxDesc));
}

void ath9k_setup_rx_ring(Ath9kDev* d) {
    for (uint32_t i = 0; i < kRxRing; ++i) {
        volatile Ar5416RxDesc& desc = d->rx_ring[i];
        const uint32_t next_pa = (i + 1u < kRxRing) ? rx_desc_pa(d, i + 1u) : 0u;
        const uint32_t buf_pa = static_cast<uint32_t>(d->rx_bufs_pa + static_cast<uint64_t>(i) * kBufStride);
        desc.ds_link = abi::cpu_to_le32(next_pa);
        desc.ds_data = abi::cpu_to_le32(buf_pa);
        desc.ds_ctl[0] = 0;
        desc.ds_ctl[1] = abi::cpu_to_le32(kRxBufLen);
        for (int s = 0; s < 9; ++s) desc.ds_rxstatus[s] = 0;
    }
    d->rx_head = 0;
    d->rx_tail = kRxRing - 1u;
    nic_mb();
    w32(d->mmio, kArRxdp, rx_desc_pa(d, 0));
    w32(d->mmio, kArCr, kArCrRxe);
}

// --- WifiRadio callbacks ---

bool ath9k_set_freq(void* ctx, uint16_t freq_mhz) {
    auto* d = static_cast<Ath9kDev*>(ctx);
    if (freq_mhz < 2412u || freq_mhz > 2472u) return false;
    if (d->cur_freq_mhz == freq_mhz) return true;

    const uintptr_t b = d->mmio;
    // Pause RX while retuning synth
    w32(b, kArDiagSw, r32(b, kArDiagSw) | kArDiagRxDis);
    w32(b, kArCr, kArCrRxd);
    (void)wait_reg(b, kArCr, kArCrRxe, 0, 5000u);

    ath9k_program_synth_2ghz(b, freq_mhz);
    w32(b, kArPhyAgcCtrl, r32(b, kArPhyAgcCtrl) | kArPhyAgcCal | kArPhyAgcNf);
    (void)wait_reg(b, kArPhyAgcCtrl, kArPhyAgcCal, 0, 10000u);
    d->cur_freq_mhz = freq_mhz;

    // Resume RX
    w32(b, kArDiagSw, (r32(b, kArDiagSw) & ~kArDiagRxDis) | kArDiagEncryptDis | kArDiagDecryptDis);
    w32(b, kArRxdp, rx_desc_pa(d, d->rx_head));
    w32(b, kArCr, kArCrRxe);
    return true;
}

void ath9k_set_bssid(void* ctx, const uint8_t bssid[6]) {
    auto* d = static_cast<Ath9kDev*>(ctx);
    const uint32_t lo = static_cast<uint32_t>(bssid[0]) |
                        (static_cast<uint32_t>(bssid[1]) << 8) |
                        (static_cast<uint32_t>(bssid[2]) << 16) |
                        (static_cast<uint32_t>(bssid[3]) << 24);
    const uint32_t hi = static_cast<uint32_t>(bssid[4]) |
                        (static_cast<uint32_t>(bssid[5]) << 8);
    w32(d->mmio, kArBssId0, lo);
    w32(d->mmio, kArBssId1, hi);
}

void ath9k_set_filter(void* ctx, bool promisc_mgmt) {
    auto* d = static_cast<Ath9kDev*>(ctx);
    uint32_t f = kArRxFilterUcast | kArRxFilterMcast | kArRxFilterBcast | kArRxFilterBeacon;
    if (promisc_mgmt) f |= kArRxFilterProm;
    else f |= kArRxFilterMyBeacon;
    w32(d->mmio, kArRxFilter, f);
}

bool ath9k_set_radio(void* ctx, bool on) {
    auto* d = static_cast<Ath9kDev*>(ctx);
    d->radio_on = on;
    if (on) {
        w32(d->mmio, kArPhyActive, kArPhyActiveEn);
        w32(d->mmio, kArDiagSw, kArDiagEncryptDis | kArDiagDecryptDis);
        w32(d->mmio, kArRxdp, rx_desc_pa(d, d->rx_head));
        w32(d->mmio, kArCr, kArCrRxe);
    } else {
        w32(d->mmio, kArCr, kArCrRxd);
        w32(d->mmio, kArDiagSw, kArDiagRxDis | kArDiagEncryptDis | kArDiagDecryptDis);
        w32(d->mmio, kArPhyActive, kArPhyActiveDis);
    }
    return true;
}

void ath9k_reclaim_tx(Ath9kDev* d) {
    while (d->tx_cons != d->tx_prod) {
        const uint32_t st9 = abi::le32_to_cpu(d->tx_ring[d->tx_cons].ds_txstatus[9]);
        if ((st9 & kTxSt9Done) == 0) break;
        if (static_cast<int32_t>(d->tx_cons) == d->tx_last) d->tx_last = -1;
        d->tx_cons = (d->tx_cons + 1u) & (kTxRing - 1u);
    }
}

bool ath9k_tx_80211(void* ctx, const uint8_t* frame, size_t len, bool is_mgmt) {
    auto* d = static_cast<Ath9kDev*>(ctx);
    if (!d->radio_on || !frame || len < 16u || len > kBufStride - 8u) return false;

    ath9k_reclaim_tx(d);
    const uint32_t next = (d->tx_prod + 1u) & (kTxRing - 1u);
    if (next == d->tx_cons) {
        // Wait briefly for a TX slot to complete
        for (uint32_t i = 0; i < 200u && next == d->tx_cons; ++i) {
            delay_us(10);
            ath9k_reclaim_tx(d);
        }
        if (next == d->tx_cons) return false;
    }

    const uint32_t slot = d->tx_prod;
    uint8_t* dst = d->tx_bufs + static_cast<size_t>(slot) * kBufStride;
    nic_fast_copy(dst, frame, len);

    const bool is_bcast = (frame[4] & 1u) != 0; // Addr1 multicast/broadcast bit
    const uint32_t frame_len = static_cast<uint32_t>(len + 4u); // +4 for HW FCS
    const uint32_t rates = (is_mgmt || is_bcast)
                               ? (static_cast<uint32_t>(kRate1M) |
                                  (static_cast<uint32_t>(kRate1M) << 8) |
                                  (static_cast<uint32_t>(kRate1M) << 16) |
                                  (static_cast<uint32_t>(kRate1M) << 24))
                               : (static_cast<uint32_t>(kRate24M) |
                                  (static_cast<uint32_t>(kRate12M) << 8) |
                                  (static_cast<uint32_t>(kRate6M)  << 16) |
                                  (static_cast<uint32_t>(kRate1M)  << 24));
    const uint32_t cm = d->tx_chainmask & 0x07u;
    const uint32_t chain_ctl = (cm << 2) | (cm << 9) | (cm << 16) | (cm << 23);

    volatile Ar5416TxDesc& desc = d->tx_ring[slot];
    desc.ds_link = 0;
    desc.ds_data = abi::cpu_to_le32(static_cast<uint32_t>(d->tx_bufs_pa + static_cast<uint64_t>(slot) * kBufStride));
    desc.ds_ctl[0] = abi::cpu_to_le32((frame_len & 0x0FFFu) | (0x3Fu << 16) | kTxCtl0IntrReq);
    desc.ds_ctl[1] = abi::cpu_to_le32((static_cast<uint32_t>(len) & 0x0FFFu) | (is_bcast ? kTxCtl1NoAck : 0u));
    desc.ds_ctl[2] = abi::cpu_to_le32((7u << 16) | (4u << 20) | (4u << 24) | (4u << 28));
    desc.ds_ctl[3] = abi::cpu_to_le32(rates);
    desc.ds_ctl[4] = 0;
    desc.ds_ctl[5] = 0;
    desc.ds_ctl[6] = 0; // software crypto: EncrType = 0 (clear)
    desc.ds_ctl[7] = abi::cpu_to_le32(chain_ctl);
    desc.ds_ctl[8] = 0;
    desc.ds_ctl[9] = 0;
    desc.ds_ctl[10] = 0;
    desc.ds_ctl[11] = 0;
    for (int s = 0; s < 10; ++s) desc.ds_txstatus[s] = 0;

    nic_mb();
    const uint32_t pa = tx_desc_pa(d, slot);
    if (d->tx_last >= 0) {
        d->tx_ring[static_cast<uint32_t>(d->tx_last)].ds_link = abi::cpu_to_le32(pa);
        nic_mb();
    }
    if ((r32(d->mmio, kArQTxe) & 1u) == 0) {
        w32(d->mmio, kArQTxdpBase, pa);
    }
    w32(d->mmio, kArQTxe, 1u);

    d->tx_last = static_cast<int32_t>(slot);
    d->tx_prod = next;
    return true;
}

bool ath9k_rx_has_pending(void* ctx) {
    auto* d = static_cast<Ath9kDev*>(ctx);
    return (abi::le32_to_cpu(d->rx_ring[d->rx_head].ds_rxstatus[8]) & kRxSt8Done) != 0;
}

void ath9k_rx_repost(void* ctx, uint32_t token) {
    auto* d = static_cast<Ath9kDev*>(ctx);
    const uint32_t slot = token & (kRxRing - 1u);
    volatile Ar5416RxDesc& desc = d->rx_ring[slot];
    desc.ds_link = 0;
    desc.ds_ctl[0] = 0;
    desc.ds_ctl[1] = abi::cpu_to_le32(kRxBufLen);
    for (int s = 0; s < 9; ++s) desc.ds_rxstatus[s] = 0;
    nic_mb();

    const uint32_t pa = rx_desc_pa(d, slot);
    d->rx_ring[d->rx_tail].ds_link = abi::cpu_to_le32(pa);
    d->rx_tail = slot;
    nic_mb();

    // Restart RX DMA if hardware hit EOL
    if (d->radio_on && (r32(d->mmio, kArCr) & kArCrRxe) == 0) {
        w32(d->mmio, kArRxdp, rx_desc_pa(d, d->rx_head));
        w32(d->mmio, kArCr, kArCrRxe);
    }
}

bool ath9k_rx_80211(void* ctx, const uint8_t** frame_out, uint32_t* len_out,
                    int16_t* rssi_dbm_out, uint32_t* token_out) {
    auto* d = static_cast<Ath9kDev*>(ctx);
    for (uint32_t tries = 0; tries < kRxRing; ++tries) {
        const uint32_t slot = d->rx_head;
        volatile Ar5416RxDesc& desc = d->rx_ring[slot];
        const uint32_t st8 = abi::le32_to_cpu(desc.ds_rxstatus[8]);
        if ((st8 & kRxSt8Done) == 0) return false;
        nic_mb();

        const uint32_t st1 = abi::le32_to_cpu(desc.ds_rxstatus[1]);
        const uint32_t st4 = abi::le32_to_cpu(desc.ds_rxstatus[4]);
        d->rx_head = (slot + 1u) & (kRxRing - 1u);

        const uint32_t raw_len = st1 & kRxSt1DataLen;
        const bool ok = (st8 & kRxSt8FrameOk) != 0 &&
                        (st8 & (kRxSt8CrcErr | kRxSt8PhyErr)) == 0 &&
                        (st1 & kRxSt1More) == 0 &&
                        raw_len >= 20u && raw_len <= kRxBufLen;
        if (!ok) {
            ath9k_rx_repost(ctx, slot);
            continue;
        }

        // Strip 4-byte hardware 802.11 FCS
        int16_t rssi = static_cast<int16_t>(static_cast<int8_t>(st4 >> 24)) - 95;
        if (rssi < -100 || rssi > -10) rssi = -65;

        *frame_out = d->rx_bufs + static_cast<size_t>(slot) * kBufStride;
        *len_out = raw_len - 4u;
        *rssi_dbm_out = rssi;
        *token_out = slot;
        return true;
    }
    return false;
}

void ath9k_ack_irq(void* ctx) {
    auto* d = static_cast<Ath9kDev*>(ctx);
    const uint32_t isr = r32(d->mmio, kArIsrRac);
    if (isr & (kArImrRxEol | kArImrRxOrn)) {
        if (d->radio_on) {
            w32(d->mmio, kArRxdp, rx_desc_pa(d, d->rx_head));
            w32(d->mmio, kArCr, kArCrRxe);
        }
    }
}

void ath9k_tx_poll(void* ctx) {
    ath9k_reclaim_tx(static_cast<Ath9kDev*>(ctx));
}

void ath9k_stop(void* ctx) {
    auto* d = static_cast<Ath9kDev*>(ctx);
    if (!d || !d->mmio) return;
    w32(d->mmio, kArIer, kArIerDisable);
    w32(d->mmio, kArImr, 0);
    w32(d->mmio, kArCr, kArCrRxd);
    w32(d->mmio, kArQTxd, 0x3FFu);
    w32(d->mmio, kArPhyActive, kArPhyActiveDis);
}

void ath9k_destroy(void* ctx) {
    if (ctx) usr::free(ctx);
}

} // namespace

NicDev* probe_ath9k_pci(abi::IoRing& ring, const abi::PciDevInfo& pinfo) {
    const uintptr_t mmio = abi::pci_bar_va(pinfo, 0);
    if (!mmio) return nullptr;

    usr::init_heap(&ring);
    auto* d = static_cast<Ath9kDev*>(usr::malloc(sizeof(Ath9kDev)));
    if (!d) return nullptr;
    new (d) Ath9kDev{};
    d->mmio = mmio;

    const uint32_t bdf = abi::pci_encode_bdf(pinfo.bus, pinfo.slot, pinfo.func);
    usr::pci_dma_on(ring, bdf);

    if (!ath9k_wakeup(mmio) || !ath9k_chip_reset(mmio)) {
        usr::KlogLine(ring).s("ath9k: wakeup/reset failed");
        usr::free(d);
        return nullptr;
    }

    d->srev = r32(mmio, kArSrev);
    ath9k_read_eeprom(d);

    wifi::WifiRadio radio{};
    radio.name = "ath9k";
    __builtin_memcpy(radio.mac, d->mac, 6);
    radio.caps = wifi::kWifiCap2Ghz;
    radio.freqs = kAr9280Freqs2Ghz;
    radio.freq_count = sizeof(kAr9280Freqs2Ghz) / sizeof(kAr9280Freqs2Ghz[0]);
    radio.irq = pinfo.irq;
    radio.ctx = d;
    radio.set_freq = ath9k_set_freq;
    radio.set_bssid = ath9k_set_bssid;
    radio.set_filter = ath9k_set_filter;
    radio.set_radio = ath9k_set_radio;
    radio.tx_80211 = ath9k_tx_80211;
    radio.rx_has_pending = ath9k_rx_has_pending;
    radio.rx_80211 = ath9k_rx_80211;
    radio.rx_repost = ath9k_rx_repost;
    radio.ack_irq = ath9k_ack_irq;
    radio.tx_poll = ath9k_tx_poll;
    radio.stop = ath9k_stop;
    radio.destroy = ath9k_destroy;

    NicDev* nic = wifi::wifi_create_nic(ring, radio);
    if (!nic) {
        usr::free(d);
        return nullptr;
    }

    const uintptr_t rx_va = nic_dma_alloc(nic, ring, kRxRing * sizeof(Ar5416RxDesc), &d->rx_ring_pa, kDma32);
    const uintptr_t tx_va = nic_dma_alloc(nic, ring, kTxRing * sizeof(Ar5416TxDesc), &d->tx_ring_pa, kDma32);
    const uintptr_t rxb_va = nic_dma_alloc(nic, ring, kRxRing * kBufStride, &d->rx_bufs_pa, kDma32);
    const uintptr_t txb_va = nic_dma_alloc(nic, ring, kTxRing * kBufStride, &d->tx_bufs_pa, kDma32);
    if (!rx_va || !tx_va || !rxb_va || !txb_va) {
        nic_free(nic);
        usr::free(d);
        return nullptr;
    }
    d->rx_ring = reinterpret_cast<volatile Ar5416RxDesc*>(rx_va);
    d->tx_ring = reinterpret_cast<volatile Ar5416TxDesc*>(tx_va);
    d->rx_bufs = reinterpret_cast<uint8_t*>(rxb_va);
    d->tx_bufs = reinterpret_cast<uint8_t*>(txb_va);

    ath9k_init_hw(d, kAr9280Freqs2Ghz[0]);
    ath9k_setup_rx_ring(d);

    // Enable interrupts
    (void)r32(mmio, kArIsrRac);
    w32(mmio, kArImr, kArImrDefault);
    w32(mmio, kArIer, kArIerEnable);

    usr::KlogLine(ring).s("ath9k: AR928X srev=0x").x(d->srev, 8)
                       .s(" mac=").x(d->mac[0], 2).s(":").x(d->mac[1], 2).s(":").x(d->mac[2], 2)
                       .s(":").x(d->mac[3], 2).s(":").x(d->mac[4], 2).s(":").x(d->mac[5], 2)
                       .s(" chains=").u(d->tx_chainmask).s("/").u(d->rx_chainmask)
                       .s(" irq=").u(pinfo.irq);
    return nic;
}

} // namespace net
