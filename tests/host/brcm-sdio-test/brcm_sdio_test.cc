// brcmfmac on SDIO against models: BCM4330 on the MSC of the CI20, BCM43455 and BCM43430 on the SDHCI of the Raspberry Pi 4 and 3
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#define KRNL_HOST_TEST
#include "scripts/fake-kernel.h"

#include "abi/platform.h"
#include "common/klog.h"
#include "net/drivers/nic.cc"
#include "net/wifi/wifi.cc"
#include "net/drivers/brcmfmac/sdio_chip.cc"
#include "net/drivers/brcmfmac/sdio_bus.cc"
#include "net/drivers/brcmfmac/fullmac.cc"
#include "net/drivers/brcmfmac/sdio.cc"

#include "host_model.h"

namespace {

constexpr uintptr_t kRegs = 0x50000000u;
HostModel* g_host = nullptr;
std::map<std::string, Bytes> g_files;
std::vector<std::string> g_open;
uint32_t g_random = 1;

void release(net::NicDev* nic, abi::IoRing& ring) {
    if (nic->stop) nic->stop(nic, ring);
    net::nic_free(nic);
}

void klog(const char* t, size_t n) { fake::log.append(t, n) += '\n'; }

bool files(const abi::Sqe& q, int32_t& r) {
    constexpr int32_t kFirst = 100, kRandom = 99;
    auto* at = reinterpret_cast<char*>(static_cast<uintptr_t>(q.addr));
    const auto op = static_cast<abi::OpCode>(q.opcode);
    if (op == abi::OpCode::kOpen) {
        const std::string path(at, q.len);
        if (path == "/dev/random") return r = kRandom, true;
        if (path.rfind("/dev/", 0) == 0) return false;
        if (!g_files.count(path)) return r = abi::kErrNoEnt, true;
        g_open.push_back(path);
        return r = kFirst + int32_t(g_open.size()) - 1, true;
    }
    if (op != abi::OpCode::kRead) return false;
    const int32_t fd = int32_t(q.handle);
    if (fd == kRandom) {
        for (uint32_t i = 0; i < q.len; ++i) at[i] = char((g_random = g_random * 1103515245u + 12345u) >> 16);
        return r = int32_t(q.len), true;
    }
    if (fd < kFirst) return false;
    const Bytes& f = g_files[g_open[size_t(fd - kFirst)]];
    const size_t from = q.aux[1] < f.size() ? size_t(q.aux[1]) : f.size(), n = f.size() - from < q.len ? f.size() - from : q.len;
    std::memcpy(at, f.data() + from, n);
    return r = int32_t(n), true;
}

Bytes pattern(size_t n, uint32_t seed) {
    Bytes b(n);
    for (uint8_t& v : b) v = uint8_t((seed = seed * 69069u + 1u) >> 24);
    return b;
}

struct Board {
    uint16_t chip;
    const char *base, *name, *loaded;
    uint32_t irq, clock_hz;
};
// The Raspberry Pi 4 shares the line with its card slot: none for the driver
constexpr Board kCi20{0x4330, "brcmfmac4330-sdio", "img,ci20", "BCM4330 firmware loaded (223581 bytes, nvram ok)", 36, 24'000'000};
constexpr Board kPi4{0x4345, "brcmfmac43455-sdio", "raspberrypi,4-model-b", "BCM43455 firmware loaded (260003 bytes, nvram ok)", 0, 0};
constexpr Board kPi3{43430, "brcmfmac43430-sdio", "raspberrypi,3-model-b", "BCM43430 firmware loaded (260003 bytes, nvram ok)", 62, 200'000'000};

struct Rig {
    const Board& board;
    ChipModel chip;
    HostModel* host;
    abi::IoRing ring{};
    net::NicDev* nic = nullptr;
    std::vector<Bytes> received;
    std::string dir = "/lib/firmware/brcm/", base;

    explicit Rig(const Board& b, bool with_files = true) : board(b), chip(b.chip) {
        const bool ci20 = &b == &kCi20;
        host = ci20 ? static_cast<HostModel*>(new MscModel(chip)) : new SdhciModel(chip, b.clock_hz);
        base = b.base;
        ring.mask = abi::kRingCapacity - 1u;
        g_host = host;
        g_files.clear();
        g_open.clear();
        fake::log.clear();
        fake::handler = files;
        fake::device = [this] { chip.time_passes(), fake::irq_pending = host->line(); };
        usr::g_klog_sink = klog;
        chip.firmware = pattern(ci20 ? 223581 : 260003, 7);
        if (with_files) add_files();
    }
    ~Rig() {
        if (nic) release(nic, ring);
        for (const std::string& e : chip.errors) std::printf("model: %s\n", e.c_str());
        CHECK(chip.errors.empty());
        fake::device = nullptr;
        g_host = nullptr;
        delete host;
    }

    void add_files() {
        g_files[dir + base + ".bin"] = chip.firmware;
        const std::string text = "# comment\nmanfid=0x2d0\r\n\nboardrev=0x1101 # late\n  sromrev=3\nRAW1=1 2 3\n";
        g_files[dir + base + "." + board.name + ".txt"] = Bytes(text.begin(), text.end());
        const std::string wrong = "wrong=1\n";
        g_files[dir + base + ".txt"] = Bytes(wrong.begin(), wrong.end());
        const char want[] = "manfid=0x2d0\0boardrev=0x1101\0sromrev=3\0"; // and the NUL of the literal
        Bytes nv(want, want + sizeof(want));
        while (nv.size() % 4u) nv.push_back(0);
        const uint32_t words = uint32_t(nv.size() / 4u);
        put32(nv, (~words & 0xFFFFu) << 16 | words);
        chip.nvram = nv;
    }

    bool probe() {
        abi::PlatformDevInfo info{};
        info.kind = abi::kPlatformBcmSdioWifi;
        info.mmio_va = kRegs;
        info.mmio_size = 0x1000;
        info.irq = board.irq;
        info.clock_hz = board.clock_hz;
        std::strcpy(info.compat, &board == &kCi20 ? "ingenic,jz4780-mmc" : board.name);
        nic = net::probe_brcmfmac_sdio(ring, info);
        return nic != nullptr;
    }

    net::WifiStatus status() {
        net::WifiStatus st;
        nic->wifi->status(nic, &st);
        return st;
    }

    // As the network server: receives, then the timers
    void run(uint32_t ms) {
        for (const uint64_t end = fake::now_us + ms * 1000ull; fake::now_us < end; fake::pass(1000)) {
            const volatile uint8_t* f = nullptr;
            uint32_t len = 0, token = 0;
            if (nic->rx_has_pending(nic)) while (nic->rx_pop(nic, &f, &len, &token)) {
                const auto* p = const_cast<const uint8_t*>(f);
                received.emplace_back(p, p + len);
                nic->rx_repost(nic, token);
            }
            (void)nic->wifi->tick(nic, ring, uint32_t(fake::now_us / 1000u));
        }
    }
    bool run_until(net::WifiState state, uint32_t ms) {
        for (uint32_t i = 0; i < ms; ++i) {
            if (status().state == state) return true;
            run(1);
        }
        return false;
    }

    int32_t join(const char* pass) {
        return nic->wifi->join(nic, ring, reinterpret_cast<const uint8_t*>(chip.ssid.data()), chip.ssid.size(), pass, std::strlen(pass));
    }
    bool connect() { return join(chip.pass.c_str()) == 0 && run_until(net::WifiState::kConnected, 200); }

    Bytes frame(const uint8_t* to, const uint8_t* from, size_t len, uint32_t seed) {
        Bytes f;
        append(f, to, 6), append(f, from, 6);
        put16be(f, 0x88B5); // for experiments
        const Bytes p = pattern(len - 14, seed);
        append(f, p.data(), p.size());
        return f;
    }
};

void bring_up(const Board& board) {
    Rig r(board);
    CHECK(r.probe());
    if (!r.nic) return;
    CHECK(r.chip.starts == 1);
    CHECK(std::memcmp(r.nic->mac, r.chip.mac, 6) == 0 && r.nic->mac[5] == 0x33); // that of the chip
    CHECK(r.nic->wifi && !r.nic->link_up(r.nic));
    CHECK(fake::log.find(board.loaded) != std::string::npos);
    CHECK(fake::log.find("model version 5.90") != std::string::npos);
    CHECK(r.nic->irq_id == board.irq || !board.irq);
    CHECK(r.chip.vars["bus:txglom"] == Bytes(4));
    CHECK((r.chip.vars["event_msgs"][69 / 8] >> (69 % 8) & 1) && (r.chip.vars["event_msgs"][0] & 1));
    CHECK(r.chip.max_open_credits <= r.chip.credit_window);
}

void scan(const Board& board) {
    Rig r(board);
    if (!r.probe()) return CHECK(false);
    CHECK(r.nic->wifi->scan(r.nic, r.ring) == 0);
    CHECK(r.status().state == net::WifiState::kScanning);
    r.run(20);
    CHECK(r.status().state == net::WifiState::kIdle);
    net::WifiBss b;
    CHECK(r.nic->wifi->bss(r.nic, 0, &b) && b.ssid_len == 4 && std::memcmp(b.ssid, "open", 4) == 0 && !b.secure);
    CHECK(b.freq_mhz == 5180 && b.channel == 36 && b.signal_dbm == -48);
    CHECK(r.nic->wifi->bss(r.nic, 1, &b) && std::memcmp(b.ssid, "krnl", 4) == 0 && b.sec == net::WifiSec::kWpa2);
    CHECK(b.freq_mhz == 2437 && b.channel == 6 && b.cipher == net::WifiCipher::kCcmp);
    CHECK(!r.nic->wifi->bss(r.nic, 2, &b));
    CHECK(r.chip.vars["mpc"][0] == 1); // saves power again
    CHECK(r.chip.last_scan.size() == 72);
}

void connect(const Board& board) {
    Rig r(board);
    if (!r.probe()) return CHECK(false);
    CHECK(r.connect());
    ChipModel& c = r.chip;
    CHECK(c.m4_seen && c.keys.size() == 2);
    CHECK(abi::rd_le32(c.vars["wpa_auth"].data()) == 0x80 && abi::rd_le32(c.vars["wsec"].data()) == 4 && abi::rd_le32(c.vars["auth"].data()) == 0);
    const Bytes& j = c.vars["join"];
    CHECK(j.size() == 70 && std::memcmp(j.data() + 4, "krnl", 4) == 0 && std::memcmp(j.data() + 56, c.ap, 6) == 0);
    CHECK(abi::rd_le16(j.data() + 68) == (r.chip.cm3 ? 0x2B06 : 0x1006));
    if (c.keys.size() == 2) {
        const Bytes &pair = c.keys[0], &group = c.keys[1];
        CHECK(pair.size() == 164 && std::memcmp(pair.data() + 8, c.ptk + 32, 16) == 0 && std::memcmp(pair.data() + 156, c.ap, 6) == 0);
        CHECK(abi::rd_le32(pair.data() + 112) == 4 && abi::rd_le32(pair.data() + 116) == 2);
        CHECK(std::memcmp(group.data() + 8, c.gtk, 16) == 0 && abi::rd_le32(group.data()) == 1 && abi::rd_le32(group.data() + 116) == 0);
        CHECK(abi::rd_le32(group.data() + 140) == 0x56 && abi::rd_le16(group.data() + 144) == 0x1234); // receive counter
    }
    CHECK(r.nic->link_up(r.nic));
    const net::WifiStatus st = r.status();
    CHECK(st.rssi_dbm == -60 && st.tx_rate_mbps == 65 && st.sec == net::WifiSec::kWpa2 && st.freq_mhz == 2437);

    // a repeated message 3 is answered, but does not install the keys again
    c.m4_seen = false;
    c.message3();
    r.run(5);
    CHECK(c.m4_seen && c.keys.size() == 2);
    // new group key
    std::memset(c.gtk, 0x5A, 16);
    c.gtk_id = 2;
    c.group_message();
    r.run(5);
    CHECK(c.group_answers == 1 && c.keys.size() == 3 && c.keys.back()[8] == 0x5A && c.keys.back()[0] == 2);

    CHECK(r.nic->wifi->leave(r.nic, r.ring) == 0);
    CHECK(!c.associated && abi::rd_le32(c.commands[52].data()) == 3);
    r.run(5);
    CHECK(r.status().state == net::WifiState::kIdle);
}

void data(const Board& board) {
    Rig r(board);
    if (!r.probe() || !r.connect()) return CHECK(false);
    ChipModel& c = r.chip;
    std::vector<Bytes> sent;
    const auto send = [&](size_t len, uint32_t seed) {
        sent.push_back(r.frame(c.ap, r.nic->mac, len, seed));
        r.nic->tx_frame(r.nic, r.ring, sent.back().data(), sent.back().size());
    };
    // the chip grants credits only with frames of its own
    const auto grant_until_sent = [&] {
        for (uint32_t i = 0; i < 400 && c.at_ap.size() < sent.size(); ++i) c.send_eth(r.frame(r.nic->mac, c.ap, 60, i)), r.run(1);
    };
    for (uint32_t i = 0; i < 200; ++i) send(60 + i * 37 % 1455, i);
    grant_until_sent();
    CHECK(c.at_ap == sent && c.max_open_credits <= c.credit_window);

    c.at_ap.clear(), sent.clear();
    c.grant = false;
    for (uint32_t i = 0; i < 40; ++i) send(200, i);
    r.run(10);
    CHECK(c.at_ap.size() <= c.credit_window);
    c.grant = true;
    grant_until_sent();
    CHECK(c.at_ap == sent);

    // best effort held back
    c.at_ap.clear(), sent.clear();
    c.held_priorities = 4;
    c.send_eth(r.frame(r.nic->mac, c.ap, 60, 1));
    r.run(5);
    send(100, 1);
    r.run(10);
    CHECK(c.at_ap.empty());
    c.held_priorities = 0;
    c.send_eth(r.frame(r.nic->mac, c.ap, 60, 1));
    r.run(10);
    CHECK(c.at_ap == sent);

    // lengths up to the largest frame, in bursts that do not fit the queue of the station
    std::vector<Bytes> from_ap;
    r.received.clear();
    for (uint32_t len = 60; len <= 1514; len += 7) from_ap.push_back(r.frame(r.nic->mac, c.ap, len, len));
    for (size_t i = 0; i < from_ap.size(); ++i) {
        c.send_eth(from_ap[i]);
        if (i % 50 == 49) r.run(5);
    }
    r.run(50);
    CHECK(r.received == from_ap);
}

void errors(const Board& board) {
    Rig r(board);
    if (!r.probe() || !r.connect()) return CHECK(false);
    ChipModel& c = r.chip;
    // a data error in the first and in the second part of a frame: the chip repeats it
    for (int part = 0; part < 2; ++part) {
        r.received.clear();
        c.fail_read = part;
        std::vector<Bytes> from_ap;
        for (uint32_t i = 0; i < 5; ++i) from_ap.push_back(r.frame(r.nic->mac, c.ap, 700, i)), c.send_eth(from_ap.back());
        r.run(20);
        CHECK(r.received == from_ap && c.naks == uint32_t(part) + 1);
    }
    // a frame that was not taken is lost, the next one keeps its sequence number
    const Bytes a = r.frame(c.ap, r.nic->mac, 300, 1), b = r.frame(c.ap, r.nic->mac, 300, 2);
    c.fail_write = 0;
    r.nic->tx_frame(r.nic, r.ring, a.data(), a.size());
    r.nic->tx_frame(r.nic, r.ring, b.data(), b.size());
    r.run(10);
    CHECK(c.at_ap.size() == 1 && c.at_ap[0] == b);

    // events are taken from their channel only: anybody can send a data frame like that
    c.send_event(5, 0, 0, {}, 2);
    r.run(5);
    CHECK(r.nic->link_up(r.nic));
    c.send_event(6, 0);
    r.run(5);
    CHECK(!r.nic->link_up(r.nic) && r.status().state == net::WifiState::kError);
    CHECK(r.connect());
}

void refused(const Board& board) {
    Rig r(board);
    if (!r.probe()) return CHECK(false);
    CHECK(r.join("wrong password") == 0);
    CHECK(r.run_until(net::WifiState::kError, 200) && std::strcmp(r.status().error, "bad_psk") == 0);
    CHECK(!r.chip.associated && r.chip.keys.empty());
    r.chip.deny_join = true; // SSID, address and channel instead
    CHECK(r.connect());
    const Bytes& s = r.chip.commands[26];
    CHECK(s.size() == 50 && s[0] == 4 && std::memcmp(s.data() + 36, r.chip.ap, 6) == 0);
}

// The keys wait for message 4, also when it cannot go out at once; every frame needs a credit of its own here.
void slow_answer(const Board& board) {
    Rig r(board);
    r.chip.credit_window = 1;
    r.chip.hold_message4 = true;
    if (!r.probe()) return CHECK(false);
    CHECK(r.connect() && r.chip.keys.size() == 2 && r.chip.max_open_credits == 1);
}

// The interrupt comes on DAT1, also from the BCM4330, whose clock is off while there is no work.
void idle_and_interrupt(const Board& board) {
    Rig r(board);
    if (!r.probe() || !r.connect()) return CHECK(false);
    r.run(300);
    CHECK(!r.host->line() && (r.chip.clock_request() == 0) == (&board == &kCi20));
    const Bytes f = r.frame(r.nic->mac, r.chip.ap, 400, 9);
    r.received.clear();
    r.chip.send_eth(f);
    CHECK(r.host->line());
    r.run(3);
    CHECK(r.received.size() == 1 && r.received[0] == f && !r.host->line());
    CHECK(r.chip.clock_request() != 0);
}

void restart(const Board& board) {
    Rig r(board);
    if (!r.probe() || !r.connect()) return CHECK(false);
    r.chip.halt();
    r.run(10);
    CHECK(r.status().state == net::WifiState::kError && fake::log.find("firmware stopped") != std::string::npos);
    r.run(1500);
    CHECK(r.chip.starts == 2);
    CHECK(r.connect());
}

void late_files(const Board& board) {
    Rig r(board, false);
    CHECK(r.probe());
    if (!r.nic) return;
    CHECK(r.chip.starts == 0 && net::nic_mac_valid(r.nic->mac) && r.nic->mac[5] != 0x33);
    CHECK(fake::log.find("waits for /lib/firmware/brcm/" + r.base + ".bin") != std::string::npos);
    r.run(2000);
    r.add_files();
    r.run(1000);
    CHECK(r.chip.starts == 1 && r.nic->mac[5] == 0x33);
    CHECK(r.connect());
}

} // namespace

uint32_t usr::host_mmio_read(uintptr_t addr, uint32_t bytes) { return g_host->read(uint32_t(addr - kRegs), bytes); }
void usr::host_mmio_write(uintptr_t addr, uint32_t bytes, uint32_t val) { g_host->write(uint32_t(addr - kRegs), bytes, val); }

int main() {
    for (const Board* b : {&kCi20, &kPi4, &kPi3}) {
        bring_up(*b);
        scan(*b);
        connect(*b);
        data(*b);
        errors(*b);
        refused(*b);
        restart(*b);
        late_files(*b);
        slow_answer(*b);
    }
    idle_and_interrupt(kCi20);
    idle_and_interrupt(kPi3);
    return fake::result("brcm_sdio_test");
}
