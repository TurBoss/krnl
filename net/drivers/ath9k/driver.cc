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

constexpr uint16_t kAr9280FreqsDual[37] = {
    // 2.4 GHz (ch 1..13)
    2412, 2417, 2422, 2427, 2432, 2437, 2442, 2447, 2452, 2457, 2462, 2467, 2472,
    // 5 GHz (UNII-1, UNII-2A, UNII-2C, UNII-3)
    5180, 5200, 5220, 5240, 5260, 5280, 5300, 5320,
    5500, 5520, 5540, 5560, 5580, 5600, 5620, 5640, 5660, 5680, 5700,
    5745, 5765, 5785, 5805, 5825
};

bool is_valid_5ghz_freq(uint16_t freq_mhz) {
    for (size_t i = 13; i < sizeof(kAr9280FreqsDual) / sizeof(kAr9280FreqsDual[0]); ++i) {
        if (kAr9280FreqsDual[i] == freq_mhz) return true;
    }
    return false;
}

struct Ath9kDev {
    uintptr_t mmio = 0;
    uint32_t  srev = 0;
    uint8_t   mac[6]{};
    uint8_t   tx_chainmask = 0x03;
    uint8_t   rx_chainmask = 0x03;
    bool      has_5ghz = false;
    bool      frac_n_5g = false;
    uint16_t  rf_silent = 0;
    uint16_t  pci_cmd = 0;
    uint32_t  ant_ctrl_common = 0;
    uint32_t  ant_ctrl_chain[2]{};
    uint32_t  ant_ctrl_common_5g = 0;
    uint32_t  ant_ctrl_chain_5g[2]{};
    bool      has_clflush = false;
    uint16_t  cur_freq_mhz = 2412;
    uint8_t   cur_bssid[6]{};
    bool      promisc_mgmt = true;
    bool      radio_on = true;

    // Hardware RX/TX diagnostic counters
    uint32_t  hw_rx_ok = 0;
    uint32_t  hw_rx_crc = 0;
    uint32_t  hw_rx_phy = 0;
    uint32_t  hw_rx_oth = 0;
    uint32_t  hw_tx_sub = 0;
    uint32_t  hw_tx_done = 0;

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
    for (uint32_t i = 0; i < us * 100u; ++i) {
#if defined(__i386__) || defined(__x86_64__)
        asm volatile("pause" ::: "memory");
#else
        asm volatile("" ::: "memory");
#endif
    }
}

bool detect_clflush() {
#if defined(__x86_64__)
    return true;
#elif defined(__i386__)
    uint32_t eax = 1u, ebx = 0, ecx = 0, edx = 0;
    asm volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    return (edx & (1u << 19)) != 0; // CLFSH
#else
    return false;
#endif
}

void dma_clflush_range(const Ath9kDev* d, const volatile void* ptr, size_t len) {
#if defined(__i386__) || defined(__x86_64__)
    if (!d->has_clflush) return;
    uintptr_t p = reinterpret_cast<uintptr_t>(ptr) & ~uintptr_t{63};
    const uintptr_t end = reinterpret_cast<uintptr_t>(ptr) + len;
    asm volatile("mfence" ::: "memory");
    for (; p < end; p += 64u) {
        asm volatile("clflush (%0)" :: "r"(p) : "memory");
    }
    asm volatile("mfence" ::: "memory");
#else
    (void)d; (void)ptr; (void)len;
#endif
}

uint32_t pci_cfg_read32(abi::IoRing& ring, uint32_t bdf, uint32_t reg) {
    uint32_t val = 0;
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&val), sizeof(val), 4, 115);
    q.aux[0] = bdf;
    q.aux[1] = reg;
    return usr::ring_call(ring, q) == 0 ? val : 0xFFFFFFFFu;
}

void pci_cfg_write_masked(abi::IoRing& ring, uint32_t bdf, uint32_t reg, uint32_t mask, uint32_t value) {
    abi::PciCfgWrite w{value, mask};
    abi::Sqe q = usr::make_sqe(abi::OpCode::kDevMap, 0, reinterpret_cast<uintptr_t>(&w), sizeof(w), abi::kDevMapPciCfgWrite, 116);
    q.aux[0] = bdf;
    q.aux[1] = reg;
    (void)usr::ring_call(ring, q);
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

    // Exact Linux ath9k_hw_set_reset_power_on + ath9k_hw_set_reset(WARM) (hw.c:1444-1480):
    w32(b, kArRtcForceWake, kArRtcForceWakeEn | kArRtcForceWakeInt);
    w32(b, kArRc, kArRcAhb);
    w32(b, kArRtcReset, 0);
    delay_us(10);
    w32(b, kArRc, 0);
    w32(b, kArRtcReset, 1);
    if (!wait_reg(b, kArRtcStatus, kArRtcStatusMask, kArRtcStatusOn, 20000u)) return false;

    w32(b, kArRc, kArRcAhb);
    w32(b, kArRtcRc, kArRtcRcMacWarm);
    delay_us(100);
    w32(b, kArRtcRc, 0);
    if (!wait_reg(b, kArRtcRc, kArRtcRcMacWarm | kArRtcRcMacCold, 0, 20000u)) return false;
    w32(b, kArRc, 0);
    w32(b, kArRtcForceWake, kArRtcForceWakeEn | kArRtcForceWakeInt);
    w32(b, kArIntrSyncClr, 0xFFFFFFFFu);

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

    // Read opCapFlags (base+3 low byte: bit 0 = AR5416_OPFLAGS_11A for 5 GHz)
    uint16_t op_misc = 0;
    if (ath9k_eeprom_read(d->mmio, base + 3u, &op_misc)) {
        d->has_5ghz = (op_misc & 0x0001u) != 0;
    }

    // Read TX/RX chainmasks from v14 base header (word base+9: low byte rxMask, high byte txMask)
    // and rfSilent from word base+10. AR9280 is 2T2R (chains 0..1 => mask 0x1..0x3).
    uint16_t masks = 0;
    if (ath9k_eeprom_read(d->mmio, base + 9u, &masks)) {
        const uint8_t rxm = static_cast<uint8_t>(masks & 0x03u);
        const uint8_t txm = static_cast<uint8_t>((masks >> 8) & 0x03u);
        if (rxm) d->rx_chainmask = rxm;
        if (txm) d->tx_chainmask = txm;
    }
    (void)ath9k_eeprom_read(d->mmio, base + 10u, &d->rf_silent);

    // Read 5 GHz modalHeader[0] (base+0x40) and 2.4 GHz modalHeader[1] (base+0x74) antenna controls
    if (base == 0x100u) {
        uint16_t frac_w = 0;
        if (ath9k_eeprom_read(d->mmio, base + 21u, &frac_w)) {
            d->frac_n_5g = (frac_w & 0x00FFu) != 0;
        }
        auto rd32 = [&](uint32_t woff) -> uint32_t {
            uint16_t lo = 0, hi = 0;
            if (!ath9k_eeprom_read(d->mmio, woff, &lo) || !ath9k_eeprom_read(d->mmio, woff + 1u, &hi)) return 0;
            return static_cast<uint32_t>(lo) | (static_cast<uint32_t>(hi) << 16);
        };
        const uint32_t m5g = base + 0x40u;
        d->ant_ctrl_chain_5g[0] = rd32(m5g + 0u);
        d->ant_ctrl_chain_5g[1] = rd32(m5g + 2u);
        d->ant_ctrl_common_5g   = rd32(m5g + 6u);
        const uint32_t m2g = base + 0x74u;
        d->ant_ctrl_chain[0] = rd32(m2g + 0u);
        d->ant_ctrl_chain[1] = rd32(m2g + 2u);
        d->ant_ctrl_common   = rd32(m2g + 6u);
    }
}

void ath9k_write_table(uintptr_t b, const RegVal* tbl, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        uint32_t val = tbl[i].val;
        if (tbl[i].reg == kArAnTop2) val &= ~kArAnTop2PwdClkInd;
        w32(b, tbl[i].reg, val);
        if (tbl[i].reg >= 0x7800u && tbl[i].reg < 0x78A0u) delay_us(100);
    }
}

void ath9k_init_qcu_dcu(uintptr_t b) {
    // Stop any active TX queues, then CLEAR AR_Q_TXD and AR_D_TXPSE so TX can run!
    w32(b, kArQTxd, 0x3FFu);
    (void)wait_reg(b, kArQTxe, 0x3FFu, 0, 2000u);
    w32(b, kArQTxd, 0);
    w32(b, kArDTxpse, 0);

    // Map DCU i -> QCU i (Linux ath9k_hw_init_queues)
    for (uint32_t i = 0; i < 10u; ++i) w32(b, kArDQcuMaskBase + i * 4u, 1u << i);

    // Configure Queue 0 (exact Linux ath9k_hw_resettxqueue for data/mgmt queue)
    w32(b, kArQCbrcfgBase, 0);
    w32(b, kArQRdytimeBase, 0);
    w32(b, kArQMiscBase, 0x00000800u); // AR_Q_MISC_DCU_EARLY_TERM_REQ
    // CWmin=15, CWmax=1023, AIFS=2
    w32(b, kArDLclIfsBase, (2u << 20) | (1023u << 10) | 15u);
    // Short/Long retry limits: FR_SH=7, STA_SH=32, STA_LG=32
    w32(b, kArDRetryLimBase, (32u << 14) | (32u << 8) | 7u);
    w32(b, kArDChntmBase, 0);
    w32(b, kArDMiscBase, 0x00001102u); // AR_D_MISC_CW_BKOFF_EN | AR_D_MISC_FRAG_WAIT_EN | 0x2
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
    w32(d->mmio, kArStaId1, hi | kArStaId1KeySrch | (1u << 23) | (1u << 29)); // KSRCHDIS | RTS_USE_DEF | PRESERVE_SEQNUM
    // Bypass hardware encryption/decryption so net/wifi software crypto handles WEP/TKIP/CCMP
    w32(d->mmio, kArDiagSw, kArDiagDualChain | kArDiagEncryptDis | kArDiagDecryptDis);
    w32(d->mmio, kArBssMskL, 0xFFFFFFFFu);
    w32(d->mmio, kArBssMskU, 0x0000FFFFu);
    w32(d->mmio, kArMcastFil0, 0xFFFFFFFFu);
    w32(d->mmio, kArMcastFil1, 0xFFFFFFFFu);
    w32(d->mmio, kArSelfGenMask, d->tx_chainmask);
}

void ath9k_set_delta_slope(uintptr_t b, uint16_t freq_mhz) {
    // Exact Linux ar5008_hw_set_delta_slope (ar5008_phy.c:853)
    auto calc = [](uint32_t coef_scaled, uint32_t* man, uint32_t* exp) {
        uint32_t ce = 31u;
        for (; ce > 0u; --ce) {
            if ((coef_scaled >> ce) & 1u) break;
        }
        ce = 14u - (ce - 24u);
        uint32_t cm = coef_scaled + (1u << (24u - ce - 1u));
        *man = cm >> (24u - ce);
        *exp = ce - 16u;
    };
    uint32_t man = 0, exp = 0;
    const uint32_t coef = 0x64000000u / static_cast<uint32_t>(freq_mhz);
    calc(coef, &man, &exp);
    uint32_t t3 = r32(b, kArPhyTiming3);
    t3 = (t3 & ~0xFFFFE000u) | ((man & 0x7FFFu) << 17) | ((exp & 0xFu) << 13);
    w32(b, kArPhyTiming3, t3);

    calc((9u * coef) / 10u, &man, &exp);
    uint32_t hg = r32(b, kArPhyHalfGi);
    hg = (hg & ~0x7FFFFu) | ((man & 0x7FFFu) << 4) | (exp & 0xFu);
    w32(b, kArPhyHalfGi, hg);
}

void ath9k_load_nf(uintptr_t b, uint8_t rx_chainmask) {
    // Exact Linux ath9k_hw_loadnf + ath9k_hw_start_nfcal (calib.c:222-359)
    // AR_PHY_CCA_NOM_VAL_9280_2GHZ = -112 => ((-112 << 1) & 0x1ff) = 0x120
    constexpr uint32_t kNfNom = (static_cast<uint32_t>(-112) << 1) & 0x1FFu;
    constexpr uint32_t kNfMax = (static_cast<uint32_t>(-50)  << 1) & 0x1FFu;

    if (rx_chainmask & 1u) w32(b, kArPhyCca,    (r32(b, kArPhyCca)    & ~0x1FFu) | kNfNom);
    if (rx_chainmask & 2u) w32(b, kArPhyCh1Cca, (r32(b, kArPhyCh1Cca) & ~0x1FFu) | kNfNom);

    // Stop any ongoing NF cal, then load nominal NF (-112 dBm) into baseband minCCApwr
    uint32_t agc = r32(b, kArPhyAgcCtrl);
    if (agc & kArPhyAgcNf) {
        w32(b, kArPhyAgcCtrl, agc & ~kArPhyAgcNf);
    }
    agc = (r32(b, kArPhyAgcCtrl) & ~(kArPhyAgcEnableNf | kArPhyAgcNoUpdNf)) | kArPhyAgcNf;
    w32(b, kArPhyAgcCtrl, agc);
    (void)wait_reg(b, kArPhyAgcCtrl, kArPhyAgcNf, 0, 50000u);

    // Restore maxCCAPower = -50 dBm so hardware NF cal is not capped
    if (rx_chainmask & 1u) w32(b, kArPhyCca,    (r32(b, kArPhyCca)    & ~0x1FFu) | kNfMax);
    if (rx_chainmask & 2u) w32(b, kArPhyCh1Cca, (r32(b, kArPhyCh1Cca) & ~0x1FFu) | kNfMax);

    // Start background NF calibration (ath9k_hw_start_nfcal)
    agc = (r32(b, kArPhyAgcCtrl) & ~kArPhyAgcNoUpdNf) | kArPhyAgcEnableNf | kArPhyAgcNf;
    w32(b, kArPhyAgcCtrl, agc);
}

void ath9k_program_synth(Ath9kDev* d, uint16_t freq_mhz) {
    const uintptr_t b = d->mmio;
    // Request RF bus if PHY is already active so synth writes are not ignored
    const bool active = (r32(b, kArPhyActive) & kArPhyActiveEn) != 0;
    if (active) {
        w32(b, kArPhyRfbusReq, kArPhyRfbusReqEn);
        (void)wait_reg(b, kArPhyRfbusGrant, kArPhyRfbusGrantEn, kArPhyRfbusGrantEn, 1000u);
    }

    // Exact Linux ar9002_hw_set_channel (ar9002_phy.c:66-153) for 2.4 GHz & 5 GHz
    const uint32_t prev = r32(b, kArPhySynthCtrl) & 0xC0000000u;
    uint32_t b_mode = 0, frac_mode = 0, amode_ref_sel = 0, chansel = 0;
    if (freq_mhz < 4800u) {
        b_mode = 1u;
        frac_mode = 1u;
        chansel = (static_cast<uint32_t>(freq_mhz) << 16) / 15u;
    } else {
        uint32_t ref_div_a = 24u;
        if (!d->frac_n_5g) {
            if ((freq_mhz % 20u) == 0u) amode_ref_sel = 3u;
            else if ((freq_mhz % 10u) == 0u) amode_ref_sel = 2u;
        }
        if (amode_ref_sel != 0u) {
            const uint32_t ndiv = (static_cast<uint32_t>(freq_mhz) * (ref_div_a >> amode_ref_sel)) / 60u;
            chansel = ((ndiv & 0x1FFu) << 17) | ((ndiv & 0xFFFFFE00u) * 2u);
        } else {
            frac_mode = 1u;
            ref_div_a = 1u;
            chansel = (static_cast<uint32_t>(freq_mhz) << 15) / 15u;
        }
        const uint32_t s9 = (r32(b, kArAnSynth9) & ~kArAnSynth9RefdivaMask) |
                            ((ref_div_a << kArAnSynth9RefdivaShift) & kArAnSynth9RefdivaMask);
        w32(b, kArAnSynth9, s9);
        delay_us(100);
    }
    w32(b, kArPhySynthCtrl,
        prev | (b_mode << 29) | (frac_mode << 28) | (amode_ref_sel << 26) | (chansel & 0x03FFFFFFu));
    delay_us(200);

    if (active) {
        w32(b, kArPhyRfbusReq, 0);
    }
}

void ath9k_init_hw(Ath9kDev* d, uint16_t freq_mhz) {
    const uintptr_t b = d->mmio;
    const bool is_5g = (freq_mhz >= 4800u);
    // Apply AR9280 PCIe workaround AFTER cold reset
    w32(b, kArWa, kAr9280WaDefault);

    // Configure PLL FIRST (ar9002_hw_compute_pll_control for AR9280 rev 2.0):
    // 2.4 GHz: ref_div=5, div=0x2C (44 MHz); 5 GHz: ref_div=10, div=0x50 (40 MHz)
    const uint32_t pll = is_5g ? 0x00002850u : 0x0000142Cu;
    w32(b, kArRtcPllCtrl, pll | kArRtcPllBypass);
    delay_us(200);
    w32(b, kArRtcPllCtrl, pll);
    delay_us(500);
    w32(b, kArRtcSleepClk, kArRtcForceDerClk);
    delay_us(200);

    // PCIe SerDes + JTAG disable (Linux ath9k_hw_reset)
    ath9k_write_table(b, kAr9280PcieSerdes, sizeof(kAr9280PcieSerdes) / sizeof(kAr9280PcieSerdes[0]));
    delay_us(1000);
    w32(b, kArGpioInputEnVal, r32(b, kArGpioInputEnVal) | kArGpioJtagDisable);

    // Exact Linux ar5008_hw_process_ini sequence for AR9280 v2.0 2.4/5 GHz HT20:
    w32(b, kArPhyTest, 0x00000007u);
    w32(b, kArPhyAdcSerCtl, 1u);
    w32(b, kArPhyAdcSerCtl, 0u);
    if (is_5g) {
        ath9k_write_table(b, kAr9280Modes5g, sizeof(kAr9280Modes5g) / sizeof(kAr9280Modes5g[0]));
        ath9k_write_table(b, kAr9280RxGain5g, sizeof(kAr9280RxGain5g) / sizeof(kAr9280RxGain5g[0]));
        ath9k_write_table(b, kAr9280TxGain5g, sizeof(kAr9280TxGain5g) / sizeof(kAr9280TxGain5g[0]));
    } else {
        ath9k_write_table(b, kAr9280Modes2g, sizeof(kAr9280Modes2g) / sizeof(kAr9280Modes2g[0]));
        ath9k_write_table(b, kAr9280RxGain2g, sizeof(kAr9280RxGain2g) / sizeof(kAr9280RxGain2g[0]));
        ath9k_write_table(b, kAr9280TxGain2g, sizeof(kAr9280TxGain2g) / sizeof(kAr9280TxGain2g[0]));
    }
    ath9k_write_table(b, kAr9280Common, sizeof(kAr9280Common) / sizeof(kAr9280Common[0]));

    // ar5008_hw_override_ini
    uint32_t pm2 = r32(b, kArPcuMiscMode2);
    pm2 &= ~((1u << 6) | (1u << 14)); // clear ADHOC_MCAST_KEYID_ENABLE | HWWAR1
    pm2 |= (1u << 23);                 // set CFP_IGNORE
    w32(b, kArPcuMiscMode2, pm2);

    // ar5008_hw_set_channel_regs
    w32(b, kArPhyTurbo, kArPhyFcHt20);
    w32(b, kArGtxto, 25u << 11);
    w32(b, kArCst, 0xFu << 11);

    // Apply EEPROM chainmasks and band-specific RF antenna switch controls
    w32(b, kArPhyRxChainmask, d->rx_chainmask);
    w32(b, kArPhyCalChainmask, d->rx_chainmask);
    w32(b, kArSelfGenMask, d->tx_chainmask);
    const uint32_t sw_com = is_5g ? d->ant_ctrl_common_5g : d->ant_ctrl_common;
    const uint32_t sw_ch0 = is_5g ? d->ant_ctrl_chain_5g[0] : d->ant_ctrl_chain[0];
    const uint32_t sw_ch1 = is_5g ? d->ant_ctrl_chain_5g[1] : d->ant_ctrl_chain[1];
    if (sw_com && sw_com != 0xFFFFFFFFu) w32(b, kArPhySwitchCom, sw_com);
    if (sw_ch0 && sw_ch0 != 0xFFFFFFFFu) w32(b, kArPhySwitchCh0, sw_ch0);
    if (sw_ch1 && sw_ch1 != 0xFFFFFFFFu) w32(b, kArPhySwitchCh1, sw_ch1);

    // ar5008_hw_set_rfmode for AR9280 2.0: 2.4 GHz => DYNAMIC (0x04), 5 GHz => OFDM (0x00)
    w32(b, kArPhyMode, is_5g ? kArPhyModeOfdm : kArPhyModeDynamic);
    ath9k_set_delta_slope(b, freq_mhz);

    // Program initial channel frequency (exact ar9002_hw_set_channel)
    ath9k_program_synth(d, freq_mhz);
    d->cur_freq_mhz = freq_mhz;

    ath9k_clear_keycache(b);
    ath9k_set_mac_regs(d);
    ath9k_init_qcu_dcu(b);

    // ath9k_hw_set_dma
    w32(b, kArRxcfg, kArDmaSz128B);
    w32(b, kArRxFifoCfg, 0x200u);
    w32(b, kArPcuTxbufCtrl, 0x700u);
    w32(b, kArObs, 8u);

    // Activate PHY and run exact Linux ar9002_hw_init_cal (ADC/Filter/AGC + loadnf + start_nfcal)
    w32(b, kArPhyActive, kArPhyActiveEn);
    delay_us(1000);
    w32(b, kArPhyAdcCtl, r32(b, kArPhyAdcCtl) & ~kArPhyAdcOffPwdAdc);
    w32(b, kArPhyAgcCtrl, r32(b, kArPhyAgcCtrl) | kArPhyAgcFltrCal | kArPhyAgcCal);
    (void)wait_reg(b, kArPhyAgcCtrl, kArPhyAgcCal, 0, 50000u);
    w32(b, kArPhyAdcCtl, r32(b, kArPhyAdcCtl) | kArPhyAdcOffPwdAdc);
    w32(b, kArPhyAgcCtrl, r32(b, kArPhyAgcCtrl) & ~kArPhyAgcFltrCal);
    ath9k_load_nf(b, d->rx_chainmask);

    w32(b, kArRxFilter, kArRxFilterUcast | kArRxFilterMcast | kArRxFilterBcast | kArRxFilterBeacon | kArRxFilterProm);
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
    dma_clflush_range(d, d->rx_ring, kRxRing * sizeof(Ar5416RxDesc));
    nic_mb();
    w32(d->mmio, kArRxdp, rx_desc_pa(d, 0));
    w32(d->mmio, kArCr, kArCrRxe);
}

// --- WifiRadio callbacks ---

void ath9k_set_bssid(void* ctx, const uint8_t bssid[6]);
void ath9k_set_filter(void* ctx, bool promisc_mgmt);

bool ath9k_set_freq(void* ctx, uint16_t freq_mhz) {
    auto* d = static_cast<Ath9kDev*>(ctx);
    const bool is_2g = (freq_mhz >= 2412u && freq_mhz <= 2472u);
    const bool is_5g = d->has_5ghz && is_valid_5ghz_freq(freq_mhz);
    if (!is_2g && !is_5g) return false;
    if (d->cur_freq_mhz == freq_mhz) return true;

    const uintptr_t b = d->mmio;
    const bool band_change = (d->cur_freq_mhz >= 4800u) != is_5g;

    if (band_change) {
        // Cross-band switch requires full reset with the target band's PLL, initvals, RF mode, and modalHeader
        if (!ath9k_chip_reset(b)) return false;
        d->tx_prod = 0;
        d->tx_cons = 0;
        d->tx_last = -1;
        ath9k_init_hw(d, freq_mhz);
        ath9k_set_bssid(ctx, d->cur_bssid);
        ath9k_set_filter(ctx, d->promisc_mgmt);
        ath9k_setup_rx_ring(d);
        (void)r32(b, kArIsrRac);
        w32(b, kArImr, kArImrDefault);
        w32(b, kArIer, kArIerEnable);
        return true;
    }

    // Intra-band channel switch: pause RX while retuning synth + delta_slope + NF
    w32(b, kArDiagSw, r32(b, kArDiagSw) | kArDiagRxDis);
    w32(b, kArCr, kArCrRxd);
    (void)wait_reg(b, kArCr, kArCrRxe, 0, 5000u);

    ath9k_program_synth(d, freq_mhz);
    ath9k_set_delta_slope(b, freq_mhz);
    ath9k_load_nf(b, d->rx_chainmask);
    d->cur_freq_mhz = freq_mhz;

    // Resume RX
    w32(b, kArDiagSw, kArDiagDualChain | kArDiagEncryptDis | kArDiagDecryptDis);
    w32(b, kArRxdp, rx_desc_pa(d, d->rx_head));
    w32(b, kArCr, kArCrRxe);
    return true;
}

void ath9k_set_bssid(void* ctx, const uint8_t bssid[6]) {
    auto* d = static_cast<Ath9kDev*>(ctx);
    __builtin_memcpy(d->cur_bssid, bssid, 6);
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
    d->promisc_mgmt = promisc_mgmt;
    uint32_t f = kArRxFilterUcast | kArRxFilterMcast | kArRxFilterBcast;
    if (promisc_mgmt) f |= kArRxFilterBeacon | kArRxFilterProm;
    else f |= kArRxFilterMyBeacon;
    w32(d->mmio, kArRxFilter, f);
}

bool ath9k_set_radio(void* ctx, bool on) {
    auto* d = static_cast<Ath9kDev*>(ctx);
    d->radio_on = on;
    if (on) {
        w32(d->mmio, kArPhyActive, kArPhyActiveEn);
        w32(d->mmio, kArDiagSw, kArDiagDualChain | kArDiagEncryptDis | kArDiagDecryptDis);
        w32(d->mmio, kArRxdp, rx_desc_pa(d, d->rx_head));
        w32(d->mmio, kArCr, kArCrRxe);
    } else {
        w32(d->mmio, kArCr, kArCrRxd);
        w32(d->mmio, kArDiagSw, kArDiagDualChain | kArDiagRxDis | kArDiagEncryptDis | kArDiagDecryptDis);
        w32(d->mmio, kArPhyActive, kArPhyActiveDis);
    }
    return true;
}

void ath9k_reclaim_tx(Ath9kDev* d) {
    while (d->tx_cons != d->tx_prod) {
        dma_clflush_range(d, &d->tx_ring[d->tx_cons], sizeof(Ar5416TxDesc));
        const uint32_t st9 = abi::le32_to_cpu(d->tx_ring[d->tx_cons].ds_txstatus[9]);
        if ((st9 & kTxSt9Done) == 0) break;
        ++d->hw_tx_done;
        if (static_cast<int32_t>(d->tx_cons) == d->tx_last) d->tx_last = -1;
        d->tx_cons = (d->tx_cons + 1u) & (kTxRing - 1u);
    }
    // Recover from ds_link vs AR_Q_TXE race if descriptors are queued while QCU 0 is idle
    if (d->tx_cons != d->tx_prod && d->radio_on && (r32(d->mmio, kArQTxe) & 1u) == 0) {
        w32(d->mmio, kArQTxdpBase, tx_desc_pa(d, d->tx_cons));
        w32(d->mmio, kArQTxe, 1u);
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
    const bool is_5g = (d->cur_freq_mhz >= 4800u);
    const uint8_t base_rate = is_5g ? kRate6M : kRate1M;
    const uint32_t frame_len = static_cast<uint32_t>(len + 4u); // +4 for HW FCS
    const uint32_t rates = (is_mgmt || is_bcast)
                               ? (static_cast<uint32_t>(base_rate) |
                                  (static_cast<uint32_t>(base_rate) << 8) |
                                  (static_cast<uint32_t>(base_rate) << 16) |
                                  (static_cast<uint32_t>(base_rate) << 24))
                               : (static_cast<uint32_t>(kRate24M) |
                                  (static_cast<uint32_t>(kRate12M) << 8) |
                                  (static_cast<uint32_t>(kRate6M)  << 16) |
                                  (static_cast<uint32_t>(base_rate) << 24));
    const uint32_t cm = d->tx_chainmask & 0x07u;
    const uint32_t chain_ctl = (cm << 2) | (cm << 9) | (cm << 16) | (cm << 23);

    volatile Ar5416TxDesc& desc = d->tx_ring[slot];
    desc.ds_link = 0;
    desc.ds_data = abi::cpu_to_le32(static_cast<uint32_t>(d->tx_bufs_pa + static_cast<uint64_t>(slot) * kBufStride));
    desc.ds_ctl[0] = abi::cpu_to_le32((frame_len & 0x0FFFu) | (0x3Fu << 16) | kTxCtl0ClrDestMask | kTxCtl0IntrReq);
    desc.ds_ctl[1] = abi::cpu_to_le32((static_cast<uint32_t>(len) & 0x0FFFu) | (is_bcast ? kTxCtl1NoAck : 0u));
    desc.ds_ctl[2] = abi::cpu_to_le32((7u << 16) | (4u << 20) | (4u << 24) | (4u << 28));
    desc.ds_ctl[3] = abi::cpu_to_le32(rates);
    desc.ds_ctl[4] = 0;
    desc.ds_ctl[5] = 0;
    desc.ds_ctl[6] = 0; // software crypto: EncrType = 0 (clear)
    desc.ds_ctl[7] = abi::cpu_to_le32(chain_ctl);
    desc.ds_ctl[8] = 0;
    desc.ds_ctl[9] = abi::cpu_to_le32(0x3Fu << 24);  // AR_XmitPower1
    desc.ds_ctl[10] = abi::cpu_to_le32(0x3Fu << 24); // AR_XmitPower2
    desc.ds_ctl[11] = abi::cpu_to_le32(0x3Fu << 24); // AR_XmitPower3
    for (int s = 0; s < 10; ++s) desc.ds_txstatus[s] = 0;

    dma_clflush_range(d, dst, len);
    dma_clflush_range(d, &desc, sizeof(Ar5416TxDesc));
    nic_mb();
    const uint32_t pa = tx_desc_pa(d, slot);
    if (d->tx_last >= 0) {
        d->tx_ring[static_cast<uint32_t>(d->tx_last)].ds_link = abi::cpu_to_le32(pa);
        dma_clflush_range(d, &d->tx_ring[static_cast<uint32_t>(d->tx_last)], sizeof(Ar5416TxDesc));
        nic_mb();
    }
    if ((r32(d->mmio, kArQTxe) & 1u) == 0) {
        w32(d->mmio, kArQTxdpBase, pa);
    }
    w32(d->mmio, kArQTxe, 1u);

    d->tx_last = static_cast<int32_t>(slot);
    d->tx_prod = next;
    ++d->hw_tx_sub;
    return true;
}

bool ath9k_rx_has_pending(void* ctx) {
    auto* d = static_cast<Ath9kDev*>(ctx);
    dma_clflush_range(d, &d->rx_ring[d->rx_head], sizeof(Ar5416RxDesc));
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
    dma_clflush_range(d, &desc, sizeof(Ar5416RxDesc));
    nic_mb();

    const uint32_t pa = rx_desc_pa(d, slot);
    d->rx_ring[d->rx_tail].ds_link = abi::cpu_to_le32(pa);
    dma_clflush_range(d, &d->rx_ring[d->rx_tail], sizeof(Ar5416RxDesc));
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
        dma_clflush_range(d, &desc, sizeof(Ar5416RxDesc));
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
            if (st8 & kRxSt8CrcErr) ++d->hw_rx_crc;
            else if (st8 & kRxSt8PhyErr) ++d->hw_rx_phy;
            else ++d->hw_rx_oth;
            ath9k_rx_repost(ctx, slot);
            continue;
        }
        ++d->hw_rx_ok;

        // Strip 4-byte hardware 802.11 FCS
        int16_t rssi = static_cast<int16_t>(static_cast<int8_t>(st4 >> 24)) - 95;
        if (rssi < -100 || rssi > -10) rssi = -65;

        *frame_out = d->rx_bufs + static_cast<size_t>(slot) * kBufStride;
        dma_clflush_range(d, *frame_out, raw_len);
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

void ath9k_diag(void* ctx, char* buf, size_t max_len) {
    auto* d = static_cast<Ath9kDev*>(ctx);
    if (!d || !d->mmio || max_len < 32) return;
    size_t n = 0;
    auto app_s = [&](const char* s) {
        while (*s && n + 1 < max_len) buf[n++] = *s++;
    };
    auto app_u = [&](uint32_t v) {
        char tmp[12];
        size_t k = 0;
        do { tmp[k++] = static_cast<char>('0' + (v % 10u)); v /= 10u; } while (v);
        while (k && n + 1 < max_len) buf[n++] = tmp[--k];
    };
    auto app_x = [&](uint32_t v, int digs) {
        static constexpr char kHex[] = "0123456789abcdef";
        for (int i = digs - 1; i >= 0 && n + 1 < max_len; --i) {
            buf[n++] = kHex[(v >> (i * 4)) & 0xFu];
        }
    };
    const uintptr_t b = d->mmio;
    app_s("obs="); app_x(r32(b, kArObsBus1), 8);
    app_s(" sync="); app_x(r32(b, kArIntrSyncCause), 8);
    app_s(" d4="); app_x(r32(b, kArDmaDbg4), 2);
    app_s(" d7="); app_x(r32(b, kArDmaDbg7), 4);
    app_s(" tf="); app_x(r32(b, kArTfcnt), 6);
    app_s(" rf="); app_x(r32(b, kArRfcnt), 6);
    app_s(" rx="); app_u(d->hw_rx_ok); app_s("/"); app_u(d->hw_rx_crc); app_s("/"); app_u(d->hw_rx_phy);
    app_s(" tx="); app_u(d->hw_tx_sub); app_s("/"); app_u(d->hw_tx_done);
    app_s(" 5g="); app_u(d->has_5ghz ? 1u : 0u);
    buf[n] = '\0';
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
    d->has_clflush = detect_clflush();

    const uint32_t bdf = abi::pci_encode_bdf(pinfo.bus, pinfo.slot, pinfo.func);
    usr::pci_dma_on(ring, bdf);
    d->pci_cmd = static_cast<uint16_t>(pci_cfg_read32(ring, bdf, 0x04u) & 0xFFFFu);

    // Clear PCIe Enable No Snoop (DEVCTL bit 11) so RX/TX DMA is cache-coherent on Atom/x86
    uint16_t devctl_val = 0xFFFFu;
    uint8_t cp = static_cast<uint8_t>(pci_cfg_read32(ring, bdf, 0x34u) & 0xFCu);
    for (uint32_t step = 0; step < 32u && cp >= 0x40u; ++step) {
        const uint32_t cap = pci_cfg_read32(ring, bdf, cp);
        if (cap == 0xFFFFFFFFu) break;
        if ((cap & 0xFFu) == 0x10u) {
            pci_cfg_write_masked(ring, bdf, static_cast<uint32_t>(cp + 8u), 1u << 11, 0u);
            devctl_val = static_cast<uint16_t>(pci_cfg_read32(ring, bdf, static_cast<uint32_t>(cp + 8u)) & 0xFFFFu);
            break;
        }
        const uint8_t next = static_cast<uint8_t>((cap >> 8) & 0xFCu);
        if (next == 0u || next == cp) break;
        cp = next;
    }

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
    radio.caps = wifi::kWifiCap2Ghz | (d->has_5ghz ? wifi::kWifiCap5Ghz : 0u);
    if (d->has_5ghz) {
        radio.freqs = kAr9280FreqsDual;
        radio.freq_count = sizeof(kAr9280FreqsDual) / sizeof(kAr9280FreqsDual[0]);
    } else {
        radio.freqs = kAr9280Freqs2Ghz;
        radio.freq_count = sizeof(kAr9280Freqs2Ghz) / sizeof(kAr9280Freqs2Ghz[0]);
    }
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
    radio.diag = ath9k_diag;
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
                       .s(" 5g=").u(d->has_5ghz ? 1u : 0u)
                       .s(" dc=").x(devctl_val, 4)
                       .s(" rfs=").x(d->rf_silent, 4)
                       .s(" gpio=").x(r32(mmio, kArGpioInOut), 6)
                       .s(" an=").x(r32(mmio, kArAnRf2g1Ch0), 8).s("/").x(r32(mmio, kArAnSynth9), 8).s("/").x(r32(mmio, kArAnTop2), 8)
                       .s(" sw=").x(d->ant_ctrl_common, 8).s("/").x(d->ant_ctrl_chain[0], 8).s("/").x(d->ant_ctrl_chain[1], 8)
                       .s(" clf=").u(d->has_clflush ? 1u : 0u)
                       .s(" irq=").u(pinfo.irq);
    return nic;
}

} // namespace net
