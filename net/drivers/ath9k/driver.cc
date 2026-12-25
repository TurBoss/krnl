// Atheros AR9280 (Merlin 2.0, PCI 168c:002a) PCIe Wi-Fi driver: DMA rings and the net/wifi radio
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "common/klog.h"
#include "drivers/ath9k/hw.h"
#include "drivers/nic.h"
#include "wifi/wifi.h"

namespace net {
namespace {

using namespace ath9k;

constexpr uint32_t kRxRing    = 64;
constexpr uint32_t kTxRing    = 32;
constexpr uint32_t kBufStride = 2048;
constexpr uint32_t kRxBufLen  = 2000;
constexpr uint32_t kCalibrateMs = 30000;
// A descriptor must not cross a 4 KiB page, that holds with 64 and 96 bytes from the start of one.
static_assert(kRxRing * sizeof(Ar5416RxDesc) <= 4096 && kTxRing * sizeof(Ar5416TxDesc) <= 4096);

constexpr uint16_t kFreqs[] = {
    2412, 2417, 2422, 2427, 2432, 2437, 2442, 2447, 2452, 2457, 2462, 2467, 2472,
    5180, 5200, 5220, 5240, 5260, 5280, 5300, 5320,
    5500, 5520, 5540, 5560, 5580, 5600, 5620, 5640, 5660, 5680, 5700,
    5745, 5765, 5785, 5805, 5825
};
constexpr size_t kFreqCount = sizeof(kFreqs) / sizeof(kFreqs[0]), kFreqs2Ghz = 13;

struct Ath9kDev {
    Hw       hw;
    uint8_t  bssid[6]{};
    bool     scanning = true;
    bool     radio_on = true;
    bool     running = false; // on a channel with DMA
    uint32_t calibrated_ms = 0;

    uint32_t rx_ok = 0, rx_crc = 0, rx_phy = 0, rx_other = 0;
    uint32_t tx_sent = 0, tx_acked = 0, tx_failed = 0, resets = 0;

    // Free running counts: [rx_head, rx_armed) belongs to the chip. One descriptor less than the ring
    // has is armed, as the chip reads the link of the last one again to continue.
    volatile Ar5416RxDesc* rx_ring = nullptr;
    uint64_t rx_ring_pa = 0;
    uint8_t* rx_bufs = nullptr;
    uint64_t rx_bufs_pa = 0;
    uint32_t rx_head = 0, rx_armed = kRxRing - 1;

    volatile Ar5416TxDesc* tx_ring = nullptr;
    uint64_t tx_ring_pa = 0;
    uint8_t* tx_bufs = nullptr;
    uint64_t tx_bufs_pa = 0;
    uint32_t tx_prod = 0, tx_cons = 0;

    uint32_t rd(uintptr_t r) const { return r32(hw.mmio, r); }
    void wr(uintptr_t r, uint32_t v) const { w32(hw.mmio, r, v); }
    volatile Ar5416RxDesc& rx(uint32_t n) const { return rx_ring[n % kRxRing]; }
    volatile Ar5416TxDesc& tx(uint32_t n) const { return tx_ring[n % kTxRing]; }
    uint32_t rx_pa(uint32_t n) const { return static_cast<uint32_t>(rx_ring_pa + n % kRxRing * sizeof(Ar5416RxDesc)); }
    uint32_t tx_pa(uint32_t n) const { return static_cast<uint32_t>(tx_ring_pa + n % kTxRing * sizeof(Ar5416TxDesc)); }

    void arm_rx(uint32_t n) const;
    void halt();
    bool restart(uint16_t freq);
    void apply_filter() const;
    void reclaim_tx();
};

inline Ath9kDev* dev(void* ctx) { return static_cast<Ath9kDev*>(ctx); }

// The chip may use the descriptor as soon as the one before links to it.
void Ath9kDev::arm_rx(uint32_t n) const {
    volatile Ar5416RxDesc& d = rx(n);
    d.ds_link = 0;
    d.ds_data = abi::cpu_to_le32(static_cast<uint32_t>(rx_bufs_pa + n % kRxRing * kBufStride));
    d.ds_ctl[0] = 0;
    d.ds_ctl[1] = abi::cpu_to_le32(kRxBufLen);
    for (auto& s : d.ds_rxstatus) s = 0;
    nic_mb();
    rx(n - 1).ds_link = abi::cpu_to_le32(rx_pa(n));
    nic_mb();
}

void Ath9kDev::halt() {
    if (!running) return;
    running = false;
    wr(kArIer, kArIerDisable);
    (void)rd(kArIer);
    wr(kArDiagSw, rd(kArDiagSw) | kArDiagRxDis | kArDiagRxAbort);
    wr(kArCr, kArCrRxd);
    wr(kArQTxd, 0x3FFu);
    for (uint32_t i = 0; i < 1000u && ((rd(kArCr) & kArCrRxe) || (rd(kArQTxe) & 0x3FFu)); ++i) delay_us(10);
    wr(kArQTxd, 0);
}

// A channel needs the full reset. Frames that were queued for the channel before are lost.
bool Ath9kDev::restart(uint16_t freq) {
    halt();
    ++resets;
    if (!hw.set_channel(freq)) return false;
    tx_cons = tx_prod;
    for (uint32_t n = rx_head; n != rx_armed; ++n) arm_rx(n);
    wr(kArRxdp, rx_pa(rx_head));
    wr(kArCr, kArCrRxe);
    // net/wifi does the encryption
    wr(kArDiagSw, (rd(kArDiagSw) & ~(kArDiagRxDis | kArDiagRxAbort)) | kArDiagEncryptDis | kArDiagDecryptDis);
    running = true;
    apply_filter();
    wr(kArImr, kArImrDefault);
    wr(kArImrS0, 1u); // queue 0: done
    wr(kArImrS1, 1u); // and failed
    wr(kArIer, kArIerEnable);
    return true;
}

void Ath9kDev::apply_filter() const {
    wr(kArBssId0, bssid[0] | bssid[1] << 8 | bssid[2] << 16 | static_cast<uint32_t>(bssid[3]) << 24);
    wr(kArBssId1, bssid[4] | static_cast<uint32_t>(bssid[5]) << 8);
    wr(kArRxFilter, kArRxFilterUcast | kArRxFilterMcast | kArRxFilterBcast | (scanning ? kArRxFilterBeacon : kArRxFilterMyBeacon));
}

void Ath9kDev::reclaim_tx() {
    for (; tx_cons != tx_prod; ++tx_cons) {
        volatile Ar5416TxDesc& d = tx(tx_cons);
        if (!(abi::le32_to_cpu(d.ds_txstatus[9]) & kTxSt9Done)) break;
        nic_mb();
        ++(abi::le32_to_cpu(d.ds_txstatus[1]) & kTxSt1Ok ? tx_acked : tx_failed);
    }
}

// --- WifiRadio callbacks ---

bool ath9k_set_freq(void* ctx, uint16_t freq) {
    auto* d = dev(ctx);
    if (freq >= 4800 ? !d->hw.has_5ghz : !d->hw.has_2ghz) return false;
    size_t i = 0;
    while (i < kFreqCount && kFreqs[i] != freq) ++i;
    if (i == kFreqCount) return false;
    if (!d->radio_on) {
        d->hw.freq = freq;
        return true;
    }
    return (d->running && d->hw.freq == freq) || d->restart(freq);
}

void ath9k_set_bssid(void* ctx, const uint8_t bssid[6]) {
    __builtin_memcpy(dev(ctx)->bssid, bssid, 6);
    if (dev(ctx)->running) dev(ctx)->apply_filter();
}

void ath9k_set_filter(void* ctx, bool scanning) {
    dev(ctx)->scanning = scanning;
    if (dev(ctx)->running) dev(ctx)->apply_filter();
}

bool ath9k_set_radio(void* ctx, bool on) {
    auto* d = dev(ctx);
    d->radio_on = on;
    if (on) return d->running || d->restart(d->hw.freq);
    d->halt();
    d->wr(kArPhyActive, kArPhyActiveDis);
    return true;
}

bool ath9k_tx_80211(void* ctx, const uint8_t* frame, size_t len, bool is_mgmt) {
    auto* d = dev(ctx);
    if (!d->running || !frame || len < 16u || len > kBufStride - 8u) return false;
    d->reclaim_tx();
    // The last finished descriptor stays as it is, the chip reads its link again.
    for (uint32_t i = 0; d->tx_prod - d->tx_cons >= kTxRing - 1; ++i) {
        if (i == 200) return false;
        delay_us(10);
        d->reclaim_tx();
    }

    const uint32_t n = d->tx_prod;
    nic_fast_copy(d->tx_bufs + n % kTxRing * kBufStride, frame, len);

    const bool group = frame[4] & 1;
    const uint32_t base = d->hw.freq >= 4800 ? kRate6M : kRate1M;
    const uint32_t rates = is_mgmt || group ? base * 0x01010101u : kRate24M | kRate12M << 8 | kRate6M << 16 | base << 24;
    const uint32_t chains = d->hw.tx_chainmask;

    volatile Ar5416TxDesc& t = d->tx(n);
    t.ds_link = 0;
    t.ds_data = abi::cpu_to_le32(static_cast<uint32_t>(d->tx_bufs_pa + n % kTxRing * kBufStride));
    for (auto& c : t.ds_ctl) c = 0;
    for (auto& s : t.ds_txstatus) s = 0;
    t.ds_ctl[0] = abi::cpu_to_le32(static_cast<uint32_t>(len + 4) | 0x3Fu << 16 | kTxCtl0ClrDestMask | kTxCtl0IntrReq); // with FCS
    t.ds_ctl[1] = abi::cpu_to_le32(static_cast<uint32_t>(len) | (group ? kTxCtl1NoAck : 0u));
    t.ds_ctl[2] = abi::cpu_to_le32(group ? 1u << 16 : 7u << 16 | 4u << 20 | 4u << 24 | 4u << 28); // tries of each rate
    t.ds_ctl[3] = abi::cpu_to_le32(rates);
    t.ds_ctl[7] = abi::cpu_to_le32(chains << 2 | chains << 7 | chains << 12 | chains << 17);
    for (unsigned i = 9; i < 12; ++i) t.ds_ctl[i] = abi::cpu_to_le32(0x3Fu << 24);
    nic_mb();
    d->tx(n - 1).ds_link = abi::cpu_to_le32(d->tx_pa(n));
    nic_mb();
    d->tx_prod = n + 1;
    ++d->tx_sent;

    // An idle queue starts at the first frame that is not done, a busy one reads the link again.
    if (!(d->rd(kArQTxe) & 1u)) {
        d->reclaim_tx();
        if (d->tx_cons == d->tx_prod) return true;
        d->wr(kArQTxdpBase, d->tx_pa(d->tx_cons));
    }
    d->wr(kArQTxe, 1u);
    return true;
}

void ath9k_tx_poll(void* ctx) {
    auto* d = dev(ctx);
    if (!d->running) return;
    d->reclaim_tx();
    if (d->tx_cons == d->tx_prod || (d->rd(kArQTxe) & 1u)) return;
    d->reclaim_tx();
    if (d->tx_cons == d->tx_prod) return;
    d->wr(kArQTxdpBase, d->tx_pa(d->tx_cons));
    d->wr(kArQTxe, 1u);
}

bool ath9k_rx_has_pending(void* ctx) {
    const auto* d = dev(ctx);
    return d->running && (abi::le32_to_cpu(d->rx(d->rx_head).ds_rxstatus[8]) & kRxSt8Done);
}

// net/wifi is done with the frame at rx_head - 1: frames come back one at a time and in order.
void ath9k_rx_repost(void* ctx, uint32_t) {
    auto* d = dev(ctx);
    d->arm_rx(d->rx_armed++);
    if (d->running) d->wr(kArCr, kArCrRxe); // continues at the new link after the end of the list
}

bool ath9k_rx_80211(void* ctx, const uint8_t** frame_out, uint32_t* len_out, int16_t* rssi_dbm_out, uint32_t* token_out) {
    auto* d = dev(ctx);
    for (uint32_t tries = 0; tries < kRxRing && ath9k_rx_has_pending(ctx); ++tries) {
        const uint32_t n = d->rx_head++;
        volatile Ar5416RxDesc& r = d->rx(n);
        nic_mb();
        const uint32_t st1 = abi::le32_to_cpu(r.ds_rxstatus[1]), st8 = abi::le32_to_cpu(r.ds_rxstatus[8]);
        const uint32_t len = st1 & kRxSt1DataLen; // with FCS
        if (st8 & (kRxSt8CrcErr | kRxSt8PhyErr) || st1 & kRxSt1More || len < 20u || len > kRxBufLen) {
            ++(st8 & kRxSt8CrcErr ? d->rx_crc : st8 & kRxSt8PhyErr ? d->rx_phy : d->rx_other);
            ath9k_rx_repost(ctx, n);
            continue;
        }
        ++d->rx_ok;
        const auto snr = static_cast<int8_t>(abi::le32_to_cpu(r.ds_rxstatus[4]) >> 24);
        *frame_out = d->rx_bufs + n % kRxRing * kBufStride;
        *len_out = len - 4u;
        *rssi_dbm_out = static_cast<int16_t>(-95 + (snr == -128 ? 0 : snr)); // -128: not measured
        *token_out = n;
        return true;
    }
    return false;
}

void ath9k_ack_irq(void* ctx) {
    const auto* d = dev(ctx);
    if (!d->running) return;
    uint32_t isr = d->rd(kArIsr);
    if (!isr || isr == 0xFFFFFFFFu) return;
    if (isr & kArIsrTx) {
        d->wr(kArIsrS0, d->rd(kArIsrS0));
        d->wr(kArIsrS1, d->rd(kArIsrS1));
        isr &= ~kArIsrTx;
    }
    d->wr(kArIsr, isr);
    (void)d->rd(kArIsr);
}

void ath9k_maintain(void* ctx, uint32_t now_ms) {
    auto* d = dev(ctx);
    if (!d->running || now_ms - d->calibrated_ms < kCalibrateMs) return;
    d->calibrated_ms = now_ms;
    d->hw.calibrate();
}

void ath9k_diag(void* ctx, char* buf, size_t max_len) {
    const auto* d = dev(ctx);
    if (max_len < 32) return;
    size_t n = 0;
    auto s = [&](const char* p) { while (*p && n + 1 < max_len) buf[n++] = *p++; };
    auto u = [&](uint32_t v) {
        char tmp[10];
        size_t k = 0;
        do { tmp[k++] = static_cast<char>('0' + v % 10u); v /= 10u; } while (v);
        while (k && n + 1 < max_len) buf[n++] = tmp[--k];
    };
    s("rx ok="); u(d->rx_ok); s(" crc="); u(d->rx_crc); s(" phy="); u(d->rx_phy); s(" other="); u(d->rx_other);
    s(" tx="); u(d->tx_sent); s(" acked="); u(d->tx_acked); s(" failed="); u(d->tx_failed);
    s(" resets="); u(d->resets); s(" nf=-"); u(static_cast<uint32_t>(-d->hw.nf[0])); s("/-"); u(static_cast<uint32_t>(-d->hw.nf[1]));
    if (d->hw.cal_failed) s(" calibration failed");
    if (d->hw.has_rfkill() && d->hw.rfkill_blocked()) s(" radio switch off");
    buf[n] = '\0';
}

void ath9k_stop(void* ctx) {
    if (!ctx) return;
    dev(ctx)->halt();
    dev(ctx)->wr(kArImr, 0);
    dev(ctx)->wr(kArPhyActive, kArPhyActiveDis);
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

    const uint32_t bdf = abi::pci_encode_bdf(pinfo.bus, pinfo.slot, pinfo.func);
    usr::pci_dma_on(ring, bdf);
    // The rings are cached memory: DMA has to snoop.
    (void)usr::pci_clear_no_snoop(ring, bdf);

    if (const char* error = d->hw.start(mmio)) {
        usr::KlogLine(ring).s("ath9k: ").s(error).s(", revision ").x(d->hw.srev, 8);
        usr::free(d);
        return nullptr;
    }
    if (!nic_mac_valid(d->hw.mac)) nic_set_fallback_mac(d->hw.mac, 0x2Au);

    wifi::WifiRadio radio{};
    radio.name = "ath9k";
    __builtin_memcpy(radio.mac, d->hw.mac, 6);
    radio.caps = (d->hw.has_2ghz ? wifi::kWifiCap2Ghz : 0u) | (d->hw.has_5ghz ? wifi::kWifiCap5Ghz : 0u);
    radio.freqs = kFreqs + (d->hw.has_2ghz ? 0 : kFreqs2Ghz);
    radio.freq_count = (d->hw.has_5ghz ? kFreqCount : kFreqs2Ghz) - (d->hw.has_2ghz ? 0 : kFreqs2Ghz);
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
    radio.maintain = ath9k_maintain;
    radio.diag = ath9k_diag;
    radio.hears_beacons = true;
    radio.stop = ath9k_stop;
    radio.destroy = ath9k_destroy;

    NicDev* nic = wifi::wifi_create_nic(ring, radio);
    if (!nic) {
        usr::free(d);
        return nullptr;
    }

    d->rx_ring = reinterpret_cast<volatile Ar5416RxDesc*>(nic_dma_alloc(nic, ring, kRxRing * sizeof(Ar5416RxDesc), &d->rx_ring_pa, kDma32));
    d->tx_ring = reinterpret_cast<volatile Ar5416TxDesc*>(nic_dma_alloc(nic, ring, kTxRing * sizeof(Ar5416TxDesc), &d->tx_ring_pa, kDma32));
    d->rx_bufs = reinterpret_cast<uint8_t*>(nic_dma_alloc(nic, ring, kRxRing * kBufStride, &d->rx_bufs_pa, kDma32));
    d->tx_bufs = reinterpret_cast<uint8_t*>(nic_dma_alloc(nic, ring, kTxRing * kBufStride, &d->tx_bufs_pa, kDma32));
    const bool memory = d->rx_ring && d->tx_ring && d->rx_bufs && d->tx_bufs;
    if (!memory || !d->restart(radio.freqs[0])) {
        usr::KlogLine(ring).s("ath9k: ").s(memory ? "calibration failed" : "no memory for the rings");
        nic_free(nic);
        usr::free(d);
        return nullptr;
    }

    const uint8_t* m = d->hw.mac;
    usr::KlogLine(ring).s("ath9k: AR9280 ").x(m[0], 2).s(":").x(m[1], 2).s(":").x(m[2], 2).s(":").x(m[3], 2).s(":").x(m[4], 2).s(":").x(m[5], 2)
                       .s(d->hw.has_2ghz ? ", 2.4 GHz" : "").s(d->hw.has_5ghz ? ", 5 GHz" : "")
                       .s(", chains ").u(d->hw.tx_chainmask).s("/").u(d->hw.rx_chainmask).s(", irq ").u(pinfo.irq)
                       .s(d->hw.has_rfkill() && d->hw.rfkill_blocked() ? ", radio switch is off" : "");
    return nic;
}

} // namespace net
