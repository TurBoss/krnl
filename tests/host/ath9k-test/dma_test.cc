// Host test of net/drivers/ath9k/driver.cc: rings, interrupts and channel changes on a model of the DMA engines
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "chip.h"
#include "drivers/ath9k/driver.cc"

namespace {

using Bytes = std::vector<uint8_t>;

// Memory for DMA with bus addresses that are not the virtual ones
constexpr uint32_t kBus = 0x10000000;
alignas(4096) uint8_t g_dma[1 << 20];
size_t g_dma_used = 0;
net::wifi::WifiRadio g_radio;

template <class T> T* bus(uint32_t pa, size_t len = sizeof(T)) {
    CHECK(pa >= kBus && pa - kBus + len <= g_dma_used);
    return reinterpret_cast<T*>(g_dma + (pa - kBus));
}

// The engines read the link of the last descriptor again when they are started without a new pointer.
struct Engine {
    uint32_t next = 0, last = 0;
    bool on = false;
    bool ready() {
        if (!on) return false;
        if (!next && last) next = *bus<uint32_t>(last);
        return next != 0;
    }
};

struct DmaChip : Chip {
    Engine rx, tx;
    std::vector<Bytes> sent;
    std::vector<uint32_t> rates;
    bool ack = true;
    uint32_t doubles = 0;

    uint32_t read(uint32_t r) override {
        switch (r) {
        case 0x0008: return rx.on ? 4 : 0;
        case 0x0840: return tx.on ? 1 : 0;
        case 0x0080: return at(0x80) | (at(0x84) & 1 ? 0x40 : 0) | (at(0x88) & 1 ? 0x100 : 0);
        }
        return Chip::read(r);
    }
    void write(uint32_t r, uint32_t v) override {
        switch (r) {
        case 0x000C: CHECK(!rx.on); rx = {v, 0, false}; return;
        case 0x0008: rx.on = v & 0x20 ? false : rx.on || (v & 4); return;
        case 0x0800: CHECK(!tx.on); tx = {v, 0, false}; return;
        case 0x0840: tx.on = tx.on || (v & 1); return;
        case 0x0880: if (v) tx.on = false; return;
        case 0x0080: at(0x80) &= ~v; return; // the transmit bits follow S0 and S1
        case 0x0084: case 0x0088: at(r) &= ~v; return;
        case 0x7000: if (v & 2) rx = tx = {}; break;
        case 0x7040: if (!v) rx = tx = {}; break;
        }
        Chip::write(r, v);
    }

    // A frame from the air; false if there was no descriptor for it
    bool receive(const Bytes& frame, uint32_t status = 3, uint8_t snr = 40) {
        if (at(0x8048) & (1u << 5 | 1u << 25)) return false;
        if (!rx.ready()) {
            at(0x80) |= 0x10; // end of the list
            return false;
        }
        auto* d = bus<Ar5416RxDesc>(rx.next);
        if (d->ds_rxstatus[8] & 1) ++doubles;
        CHECK(frame.size() + 4 <= (d->ds_ctl[1] & 0xFFF));
        std::memcpy(bus<uint8_t>(d->ds_data, frame.size()), frame.data(), frame.size());
        d->ds_rxstatus[1] = static_cast<uint32_t>(frame.size() + 4);
        d->ds_rxstatus[4] = static_cast<uint32_t>(snr) << 24;
        d->ds_rxstatus[8] = status;
        rx.last = rx.next;
        rx.next = d->ds_link;
        at(0x80) |= 1;
        return true;
    }
    // Sends up to `n` frames
    void transmit(unsigned n) {
        while (n-- && tx.ready()) {
            auto* d = bus<Ar5416TxDesc>(tx.next);
            if (d->ds_txstatus[9] & 1) ++doubles;
            const uint32_t len = d->ds_ctl[1] & 0xFFF;
            CHECK((d->ds_ctl[0] & 0xFFF) == len + 4);
            const auto* p = bus<uint8_t>(d->ds_data, len);
            sent.emplace_back(p, p + len);
            rates.push_back(d->ds_ctl[3]);
            const unsigned chains = reinterpret_cast<const EepromData*>(&eeprom[0x100])->base.tx_mask;
            for (unsigned i = 0; i < 4; ++i) CHECK((d->ds_ctl[7] >> (2 + i * 5) & 7) == chains);
            CHECK(!(d->ds_ctl[7] & 0xF0018C63u)); // 20 MHz, long guard interval, no STBC
            d->ds_txstatus[1] = ack ? 1 : 2;
            d->ds_txstatus[9] = 1;
            tx.last = tx.next;
            tx.next = d->ds_link;
            at(ack ? 0x84 : 0x88) |= 1;
        }
        if (!tx.ready()) tx.on = false;
    }
};

Bytes frame(uint32_t n, size_t len = 60) {
    Bytes f(len, static_cast<uint8_t>(n));
    f[0] = 8;
    f[4] = 0;
    std::memcpy(&f[24], &n, 4);
    return f;
}
uint32_t number(const uint8_t* f) {
    uint32_t n;
    std::memcpy(&n, f + 24, 4);
    return n;
}

} // namespace

intptr_t abi::sys_ring_enter(IoRing* ring, uintptr_t) {
    for (; ring->sq_head != ring->sq_tail; ++ring->sq_head) {
        Cqe& c = ring->cq[ring->cq_tail++ & ring->mask];
        c = Cqe{};
        c.user_data = ring->sq[ring->sq_head & ring->mask].user_data;
        c.result = kErrNotImpl;
    }
    return 0;
}

namespace usr {
void init_heap(abi::IoRing*) {}
abi::IoRing* heap_ring() { return nullptr; }
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
void* realloc(void* p, size_t n) { return std::realloc(p, n); }
} // namespace usr

namespace net {
uintptr_t nic_dma_alloc(NicDev*, abi::IoRing&, uint32_t len, uint64_t* pa, uint64_t limit, bool) {
    CHECK(limit == kDma32);
    *pa = kBus + g_dma_used;
    const auto va = reinterpret_cast<uintptr_t>(g_dma + g_dma_used);
    g_dma_used += (len + 4095) & ~4095u;
    return va;
}
void nic_free(NicDev* n) { std::free(n); }
NicDev* wifi::wifi_create_nic(abi::IoRing&, const WifiRadio& r) {
    g_radio = r;
    return static_cast<NicDev*>(std::calloc(1, sizeof(NicDev)));
}
} // namespace net

int main() {
    DmaChip c;
    make_eeprom(c, 3, 0x16, false, -5);
    g_chip = &c;
    static abi::IoRing ring{};
    ring.mask = sizeof(ring.sq) / sizeof(ring.sq[0]) - 1;
    abi::PciDevInfo pci{};
    pci.vendor = 0x168c;
    pci.bar[0].va = 0x1000;
    pci.bar[0].flags = abi::kPciBarMapped;
    net::NicDev* nic = net::probe_ath9k_pci(ring, pci);
    CHECK(nic);
    if (!nic) return 1;
    net::wifi::WifiRadio& r = g_radio;
    CHECK(r.mac[5] == 3 && r.freq_count == 37);
    CHECK(c.rx.on && !(c.at(0x8048) & (1u << 5 | 1u << 25)) && (c.at(0x8048) & 0x18) == 0x18);

    const uint8_t* f;
    uint32_t len, token;
    int16_t rssi;
    auto pop = [&]() -> int64_t {
        if (!r.rx_80211(r.ctx, &f, &len, &rssi, &token)) return -1;
        const uint32_t n = number(f);
        r.rx_repost(r.ctx, token);
        return n;
    };

    // Reception in bursts of every size, also past the end of the list: none twice, none out of order
    srand(1);
    uint32_t in = 0, out = 0, lost = 0;
    std::vector<uint32_t> expect;
    for (unsigned round = 0; round < 3000; ++round) {
        for (unsigned n = rand() % 90; n--; ++in) {
            if (c.receive(frame(in))) expect.push_back(in);
            else ++lost;
        }
        for (unsigned n = rand() % 90; n--;) {
            const int64_t got = pop();
            if (got < 0) { CHECK(out == expect.size()); break; }
            CHECK(out < expect.size() && got == expect[out]);
            ++out;
        }
        r.ack_irq(r.ctx);
        CHECK(c.read(0x80) == 0);
    }
    while (pop() >= 0) ++out;
    CHECK(out == expect.size() && lost && !c.doubles && len == 60 && rssi == -55);
    // All but one descriptor can be filled.
    unsigned room = 0;
    while (c.receive(frame(in++))) ++room;
    CHECK(room == 63);
    while (pop() >= 0) {}
    // Bad frames are dropped and give their descriptor back.
    for (unsigned i = 0; i < 200; ++i) {
        CHECK(c.receive(frame(1), i & 1 ? 1 | 4 : 1 | 16));
        CHECK(pop() < 0);
    }
    CHECK(c.receive(frame(77)) && pop() == 77);

    // Transmission: each frame once and in order, whatever the engine does in between
    uint32_t queued = 0, refused = 0;
    c.sent.clear();
    c.rates.clear();
    for (unsigned round = 0; round < 3000; ++round) {
        for (unsigned n = rand() % 40; n--;) {
            const Bytes t = frame(queued);
            if (r.tx_80211(r.ctx, t.data(), t.size(), false)) ++queued;
            else ++refused;
        }
        c.transmit(rand() % 40);
        if (rand() % 3 == 0) r.tx_poll(r.ctx);
        if (rand() % 3 == 0) r.ack_irq(r.ctx);
    }
    for (unsigned i = 0; i < 4; ++i) { c.transmit(40); r.tx_poll(r.ctx); }
    CHECK(c.sent.size() == queued && refused && !c.doubles);
    bool order = true;
    for (uint32_t i = 0; i < c.sent.size(); ++i) order &= number(c.sent[i].data()) == i && c.sent[i].size() == 60;
    CHECK(order);
    r.ack_irq(r.ctx);
    CHECK(c.read(0x80) == 0);
    CHECK(c.rates[0] == 0x1B0B0A09u);
    c.ack = false;
    Bytes probe = frame(1);
    r.tx_80211(r.ctx, probe.data(), probe.size(), true);
    c.transmit(1);
    r.tx_poll(r.ctx);
    CHECK(c.rates.back() == 0x1B1B1B1Bu);
    c.ack = true;
    char text[160];
    r.diag(r.ctx, text, sizeof(text));
    CHECK(std::strstr(text, " failed=1 "));

    // A channel change with frames in both rings, also while net/wifi holds a frame
    const uint8_t ap[6]{2, 4, 6, 8, 10, 12};
    r.set_bssid(r.ctx, ap);
    for (unsigned i = 0; i < 100; ++i) {
        for (unsigned n = rand() % 70; n--;) c.receive(frame(5));
        for (unsigned n = rand() % 5; n--;) r.tx_80211(r.ctx, probe.data(), probe.size(), true);
        const bool held = r.rx_80211(r.ctx, &f, &len, &rssi, &token);
        CHECK(r.set_freq(r.ctx, i & 1 ? 2412 : 5180));
        CHECK(c.at(0x8008) == 0x08060402 && c.at(0x800C) == 0x0C0A);
        if (held) r.rx_repost(r.ctx, token);
        CHECK(pop() < 0);
        room = 0;
        while (c.receive(frame(room))) ++room;
        CHECK(room == 63);
        for (unsigned n = 0; n < room; ++n) CHECK(pop() == n);
        c.sent.clear();
        CHECK(r.tx_80211(r.ctx, probe.data(), probe.size(), true));
        c.transmit(5);
        CHECK(c.sent.size() == 1);
    }
    CHECK(!r.set_freq(r.ctx, 2484) && !r.set_freq(r.ctx, 4920));
    CHECK(!c.doubles);

    // Filter, radio switch and the periodic calibration
    CHECK((c.at(0x803C) & 0x210) == 0x10);
    r.set_filter(r.ctx, false);
    CHECK((c.at(0x803C) & 0x210) == 0x200);
    CHECK(r.set_radio(r.ctx, false) && !c.rx.on && !(c.at(0x24) & 1) && !r.tx_80211(r.ctx, probe.data(), 60, true));
    CHECK(r.set_freq(r.ctx, 2437) && !c.rx.on);
    CHECK(r.set_radio(r.ctx, true) && c.rx.on && c.receive(frame(9)) && pop() == 9);
    uint64_t before = c.writes;
    r.maintain(r.ctx, 1000);
    CHECK(c.writes == before);
    r.maintain(r.ctx, 31000);
    CHECK(c.writes != before);
    before = c.writes;
    r.maintain(r.ctx, 40000);
    CHECK(c.writes == before);

    // A calibration that fails leaves the radio silent until a channel works again.
    c.cal_hangs = true;
    CHECK(!r.set_freq(r.ctx, 2462) && !r.tx_80211(r.ctx, probe.data(), 60, true) && !r.rx_has_pending(r.ctx));
    c.cal_hangs = false;
    CHECK(r.set_freq(r.ctx, 2462) && c.receive(frame(4)) && pop() == 4);
    r.stop(r.ctx);
    CHECK(!c.rx.on && !(c.at(0x24) & 1));
    r.destroy(r.ctx);
    std::free(nic);
    std::printf("dma_test: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed != 0;
}
