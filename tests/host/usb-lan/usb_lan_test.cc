// USB Ethernet drivers of the LAN95xx and LAN78xx against models of the chips, from the descriptors to the frames
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <regex>
#include <sstream>

#include "chip_model.h"
#include "drivers/usb-net.h"

namespace {

int g_checks = 0, g_failed = 0;
#define CHECK(c) (++g_checks, (c) ? void() : (++g_failed, void(std::printf("line %d: %s\n", __LINE__, #c))))

std::map<std::string, Bytes> g_files; // of the kernel, by path
std::map<int32_t, std::string> g_open;
int32_t g_next_fd = 3;
Chip* g_chip = nullptr;
bool g_unplugged = false;
Bytes g_config;
uint32_t g_event = 0;

struct Host {
    usb::UsbHcd hcd{};
    usb::UsbDevice dev{};
} *g_host = nullptr;

int32_t control(usb::UsbHcd*, uint8_t, usb::UsbSpeed, uint16_t, const usb::SetupPacket& s, void* data, uint16_t len) {
    const uint16_t index = abi::le16_to_cpu(s.wIndex);
    if (g_unplugged) return -1;
    if (s.bmRequestType == 0x02 && s.bRequest == 1 && !len) return ++g_chip->cleared[static_cast<uint8_t>(index)], 0;
    if (len != 4 || abi::le16_to_cpu(s.wLength) != 4 || s.wValue) return g_chip->fail("unknown request"), -1;
    if (s.bmRequestType == 0xC0 && s.bRequest == 0xA1) {
        Bytes b;
        put32(b, g_chip->read(index));
        std::memcpy(data, b.data(), 4);
    } else if (s.bmRequestType == 0x40 && s.bRequest == 0xA0) g_chip->write(index, get32(static_cast<uint8_t*>(data)));
    else return g_chip->fail("unknown request"), -1;
    return 4;
}

bool pipe_open(usb::UsbHcd*, usb::UsbPipe* p) {
    p->buf_va = reinterpret_cast<uintptr_t>(std::calloc(p->bufs, p->buf_size));
    return p->buf_va != 0;
}
void pipe_close(usb::UsbHcd*, usb::UsbPipe* p) { std::free(reinterpret_cast<void*>(p->buf_va)); }
void pipe_queue(usb::UsbHcd*, usb::UsbPipe*, uint32_t) {}
bool pipe_reset(usb::UsbHcd*, usb::UsbPipe*) { return !g_unplugged; }

Bytes g_out; // transfer that did not end yet
void pipe_poll(usb::UsbHcd*, usb::UsbPipe* p) {
    while (p->done != p->tail) {
        usb::UsbXfer& x = p->slot(p->done);
        if (g_unplugged) {
            x.state = usb::XferState::kError;
        } else if (p->is_intr) {
            if (!g_chip->interrupt()) return;
            Bytes b;
            put32(b, g_chip->interrupt_bit());
            std::memcpy(p->data(x.buf), b.data(), 4);
            x.len = 4, x.state = usb::XferState::kDone;
            g_chip->phy.pending = false; // sent once here, the chip repeats it until the source was read
        } else if (p->is_in) {
            if (g_chip->to_host.empty()) return;
            const Bytes b = g_chip->to_host.front();
            g_chip->to_host.pop_front();
            if (b.size() > x.len) g_chip->fail("babble");
            else std::memcpy(p->data(x.buf), b.data(), b.size());
            x.len = static_cast<uint32_t>(b.size()), x.state = usb::XferState::kDone;
        } else {
            if (x.buf != usb::kNoBuf) g_out.insert(g_out.end(), p->data(x.buf), p->data(x.buf) + x.len);
            if (x.len % p->max_pkt || x.buf == usb::kNoBuf) { // a short packet ends the transfer
                g_chip->transmit(g_out, p->max_pkt);
                g_out.clear();
            }
            x.state = usb::XferState::kDone;
        }
        ++p->done;
    }
}

} // namespace

// The kernel side of the ring
intptr_t abi::sys_ring_enter(IoRing* ring, uintptr_t) {
    for (; ring->sq_head != ring->sq_tail; ++ring->sq_head) {
        const Sqe& q = ring->sq[ring->sq_head & ring->mask];
        int32_t r = kErrOk;
        const auto op = static_cast<OpCode>(q.opcode);
        if (op == OpCode::kOpen) {
            const std::string path(reinterpret_cast<const char*>(q.addr), q.len);
            r = g_files.count(path) ? g_next_fd++ : static_cast<int32_t>(kErrNoEnt);
            if (r >= 0) g_open[r] = path;
        } else if (op == OpCode::kRead) {
            const auto fd = static_cast<int32_t>(q.handle);
            const Bytes& f = g_files[g_open.at(fd)];
            const bool random = g_open.at(fd) == "/dev/random";
            const size_t at = random ? 0 : static_cast<size_t>(q.aux[1]), have = at < f.size() ? f.size() - at : 0;
            r = static_cast<int32_t>(have < q.len ? have : q.len);
            if (r) std::memcpy(reinterpret_cast<void*>(q.addr), f.data() + at, static_cast<size_t>(r));
        } else if (op == OpCode::kClose) g_open.erase(static_cast<int32_t>(q.handle));
        Cqe& c = ring->cq[ring->cq_tail & ring->mask];
        c = Cqe{};
        c.user_data = q.user_data;
        c.result = r;
        ++ring->cq_tail;
    }
    return 0;
}

namespace usr {
void init_heap(abi::IoRing*) {}
abi::IoRing* heap_ring() { return nullptr; }
void* malloc(size_t n) { return std::malloc(n); }
void free(void* p) { std::free(p); }
void* realloc(void* p, size_t n) { return std::realloc(p, n); }
bool str_eq(const char* a, const char* b) { return !std::strcmp(a, b); }
} // namespace usr

namespace usb {
UsbHcd* client_open(const abi::UsbDevInfo& info) {
    g_host = new Host;
    g_host->hcd.remote = true;
    g_host->hcd.max_buf = info.max_buf;
    g_host->hcd.control_xfer = control;
    g_host->hcd.pipe_open = pipe_open, g_host->hcd.pipe_close = pipe_close, g_host->hcd.pipe_queue = pipe_queue;
    g_host->hcd.pipe_poll = pipe_poll, g_host->hcd.pipe_reset = pipe_reset;
    g_host->dev.addr = 3, g_host->dev.vendor = info.vendor, g_host->dev.product = info.product;
    g_host->dev.speed = static_cast<UsbSpeed>(info.speed);
    return &g_host->hcd;
}
void client_close(UsbHcd* hcd) {
    while (hcd->pipes) usb_pipe_close(hcd, hcd->pipes);
    delete g_host;
    g_host = nullptr;
}
const UsbDevice& client_device(const UsbHcd*) { return g_host->dev; }
bool client_read_config(UsbHcd*, uint8_t, usr::Vec<uint8_t>* out) {
    out->clear();
    for (const uint8_t b : g_config) if (!out->push(b)) return false;
    return true;
}
bool client_configure(UsbHcd*, uint8_t value) { return value == 1; }
bool client_claim(UsbHcd*, uint8_t iface, const char*) { return iface == 0; }
const uint32_t* client_event() { return &g_event; }
uint32_t client_arm() { return g_event; }
} // namespace usb

namespace {

Bytes config(uint16_t max_pkt, bool notify = true) {
    const uint8_t lo = static_cast<uint8_t>(max_pkt), hi = static_cast<uint8_t>(max_pkt >> 8);
    Bytes b{9, 2, 0, 0, 1, 1, 0, 0xE0, 1, 9, 4, 0, 0, static_cast<uint8_t>(notify ? 3 : 2), 0xFF, 0, 0xFF, 0,
            7, 5, 0x81, 2, lo, hi, 0, 7, 5, 0x02, 2, lo, hi, 0};
    if (notify) b.insert(b.end(), {7, 5, 0x83, 3, 16, 0, 4});
    b[2] = static_cast<uint8_t>(b.size());
    return b;
}

Bytes text(const std::string& s) { // property of a device tree
    Bytes b(s.begin(), s.end());
    b.push_back(0);
    return b;
}

Bytes frame(size_t n, uint8_t seed) {
    Bytes b(n);
    for (size_t i = 0; i < n; ++i) b[i] = static_cast<uint8_t>(seed + i * 7u);
    return b;
}

struct Rig {
    abi::IoRing ring{};
    std::unique_ptr<Chip> chip;
    net::NicDev* nic = nullptr;
    bool big;

    Rig(bool lan78, uint32_t max_buf = 16384, usb::UsbSpeed speed = usb::UsbSpeed::kHigh, Chip* use = nullptr)
        : chip(use ? use : lan78 ? static_cast<Chip*>(new Lan78xx) : new Lan95xx), big(lan78) {
        usr::ring_init(ring);
        g_chip = chip.get();
        g_unplugged = false;
        g_out.clear();
        info.vendor = 0x0424, info.product = lan78 ? 0x7800 : 0xEC00;
        info.speed = static_cast<uint8_t>(speed), info.max_buf = max_buf;
        info.configs = 1;
        g_config = config(speed == usb::UsbSpeed::kFull ? 64 : 512);
    }
    abi::UsbDevInfo info{};
    ~Rig() {
        if (nic) nic->stop(nic, ring);
        if (nic) net::nic_free(nic);
        for (const std::string& e : chip->errors) std::printf("  model: %s\n", e.c_str());
        CHECK(chip->errors.empty() || expect_errors);
        CHECK(g_open.empty());
        g_chip = nullptr;
    }
    bool expect_errors = false;
    bool probe() {
        static const net::UsbNetFraming* const kAll[] = {&net::kUsbSmsc95xx, &net::kUsbLan78xx};
        nic = net::probe_usb_net(ring, info, kAll, 2);
        return nic != nullptr;
    }
    bool link() { return nic->link_up(nic); }
    void send(const Bytes& f) { nic->tx_frame(nic, ring, f.data(), f.size()); }
    std::vector<Bytes> received() {
        std::vector<Bytes> out;
        const volatile uint8_t* f = nullptr;
        uint32_t len = 0, token = 0;
        while (nic->rx_pop(nic, &f, &len, &token)) {
            out.emplace_back(const_cast<const uint8_t*>(f), const_cast<const uint8_t*>(f) + len);
            nic->rx_repost(nic, token);
        }
        return out;
    }
};

void test_address(bool lan78) {
    const uint8_t tree[] = {0xB8, 0x27, 0xEB, 1, 2, 3}, rom[] = {0x00, 0x80, 0x0F, 4, 5, 6};
    const std::string node = "/soc/usb@7e980000/usb-port@1/ethernet@1", compatible = lan78 ? "usb424,7800" : "usb424,ec00";
    const uint16_t low = lan78 ? 0x11C : 0x108, high = lan78 ? 0x118 : 0x104;
    for (int from = 0; from < 4; ++from) { // 0: tree, 1: EEPROM, 2: generated, 3: the tree names another adapter only
        g_files.clear();
        g_files["/dev/random"] = {0xFF, 2, 3, 4, 5, 6};
        if (from == 0 || from == 3) {
            g_files["/dev/dt/aliases/ethernet0"] = text("/soc/ethernet@7d580000");
            g_files["/dev/dt/soc/ethernet@7d580000/compatible"] = text("brcm,bcm2711-genet-v5");
            g_files["/dev/dt/soc/ethernet@7d580000/local-mac-address"] = {2, 2, 2, 2, 2, 2};
        }
        if (from == 0) {
            g_files["/dev/dt/aliases/ethernet1"] = text(node);
            g_files["/dev/dt" + node + "/compatible"] = text(compatible);
            g_files["/dev/dt" + node + "/local-mac-address"] = Bytes(tree, tree + 6);
        }
        Chip* const c = lan78 ? static_cast<Chip*>(new Lan78xx) : new Lan95xx;
        if (from != 2) {
            std::memcpy(c->eeprom, rom, 6);
            if (lan78) static_cast<Lan78xx*>(c)->reset(); else static_cast<Lan95xx*>(c)->reset();
        }
        Rig r(lan78, 16384, usb::UsbSpeed::kHigh, c);
        if (!r.probe()) return CHECK(!"probe");
        const uint8_t made[] = {0xFE, 2, 3, 4, 5, 6};
        const uint8_t* want = from == 0 ? tree : from == 2 ? made : rom;
        CHECK(!std::memcmp(r.nic->mac, want, 6));
        CHECK(c->regs[low] == get32(want) && (c->regs[high] & 0xFFFFu) == (want[4] | uint32_t{want[5]} << 8));
        if (lan78) CHECK(c->regs[0x404] == get32(want) && c->regs[0x400] == (1u << 31 | want[4] | uint32_t{want[5]} << 8));
        CHECK(c->cleared == (std::map<uint8_t, int>{{0x81, 1}, {0x02, 1}, {0x83, 1}}));
        CHECK(c->resets == 1);
    }
    g_files.clear();
    g_files["/dev/random"] = {2, 2, 3, 4, 5, 6};
}

void test_link(bool lan78) {
    Rig r(lan78);
    if (!r.probe()) return CHECK(!"probe");
    CHECK(!r.link());
    struct Case {
        uint16_t partner, gig;
        uint32_t mbps;
        bool full, pause, pause_rx;
    };
    const Case cases[] = {{0x45E1, 0x0800, 1000, true, true, false}, {0x41E1, 0x0800, 1000, true, false, false}, {0x45E1, 0, 100, true, true, false},
                          {0x49E1, 0, 100, true, false, true}, {0x40A1, 0, 100, false, false, false}, {0x4061, 0, 10, true, false, false},
                          {0x4021, 0, 10, false, false, false}, {0x4DE1, 0, 100, true, true, false}};
    for (const Case& c : cases) {
        if (c.mbps == 1000 && !lan78) continue;
        r.chip->phy.plug(c.partner, c.gig);
        CHECK(r.link());
        if (lan78) {
            const uint32_t mac = r.chip->regs[0x100];
            CHECK((mac & 6u) == (c.mbps == 1000 ? 4u : c.mbps == 100 ? 2u : 0u) && bool(mac & 8u) == c.full && !(mac & 0x21800u) && (mac & 0x80000u));
            const uint32_t flow = r.chip->regs[0x10C];
            CHECK(bool(flow & 1u << 30) == c.pause && bool(flow & 1u << 29) == (c.pause || c.pause_rx));
            CHECK(r.chip->regs[0xD0] == (17u | 2u << 8));
        } else {
            const uint32_t mac = r.chip->regs[0x100];
            CHECK(bool(mac & 1u << 20) == c.full && bool(mac & 1u << 23) != c.full && (mac & 0xCu) == 0xCu);
            CHECK(bool(r.chip->regs[0x11C] & 2u) == (c.pause || c.pause_rx));
            CHECK(r.chip->regs[0x2C] == (c.pause || !c.full ? 0x00F830AFu : 0x00F830A0u));
        }
        r.chip->phy.unplug();
        CHECK(!r.link());
    }
}

void test_frames(bool lan78, uint32_t max_buf, usb::UsbSpeed speed = usb::UsbSpeed::kHigh) {
    Rig r(lan78, max_buf, speed);
    if (!r.probe()) return CHECK(!"probe");
    r.chip->phy.plug(0x45E1, 0x0800);
    CHECK(r.link());
    const uint32_t pkt = speed == usb::UsbSpeed::kFull ? 64 : 512, cap = r.chip->regs[lan78 ? 0x90 : 0x38] * pkt;
    CHECK(cap <= max_buf && cap >= 2048u);
    if (pkt != 512) return; // the models count the burst in packets of high speed

    std::vector<Bytes> want;
    uint32_t bytes = 0;
    for (size_t n = 60; bytes + 1514 + 16 + 4 < cap && want.size() < 40; n = n * 3 / 2 + 1) {
        want.push_back(frame(n > 1514 ? n = 1514 : n, static_cast<uint8_t>(want.size())));
        bytes += static_cast<uint32_t>(want.back().size()) + 18u;
        if (n == 1514) n = 60 + want.size();
    }
    for (int round = 0; round < 200; ++round) { // more transfers than there are buffers
        CHECK(r.chip->receive(want));
        CHECK(r.received() == want);
    }
    // A frame with an error is left out, the ones around it stay.
    std::vector<Bytes> three{frame(61, 1), frame(100, 2), frame(1514 > cap / 4 ? 62 : 1514, 3)};
    CHECK(r.chip->receive(three, {0, lan78 ? 1u << 20 : 1u << 15, 0}));
    CHECK(r.received() == (std::vector<Bytes>{three[0], three[2]}));
    // A length beyond the transfer ends it.
    CHECK(r.chip->receive({frame(80, 9)}));
    r.chip->to_host.back().resize(70);
    CHECK(r.received().empty());
    r.chip->to_host.push_back(Bytes(3, 0xFF));
    CHECK(r.received().empty());

    std::vector<Bytes> out;
    r.chip->sent.clear();
    for (size_t n = 14; n <= 1514; n += 1) {
        Bytes f = frame(n, static_cast<uint8_t>(n));
        r.send(f);
        r.nic->tx_poll(r.nic);
        f.resize(n < 60 ? 60 : n);
        out.push_back(f);
    }
    r.nic->tx_poll(r.nic);
    r.nic->tx_poll(r.nic);
    CHECK(r.chip->sent == out);
}

void test_filter(bool lan78) {
    Rig r(lan78);
    if (!r.probe()) return CHECK(!"probe");
    r.chip->phy.plug(0x45E1, 0x0800);
    CHECK(r.link());
    const uint16_t reg = lan78 ? 0xB0 : 0x100;
    const uint32_t promisc = lan78 ? 0x100u : 1u << 18;
    const uint32_t before = r.chip->regs[reg];
    CHECK(!(before & promisc) && (before & (lan78 ? 0x602u : 1u << 19)) == (lan78 ? 0x602u : 1u << 19));
    CHECK(r.nic->set_promisc(r.nic, r.ring, true) == abi::kErrOk && r.chip->regs[reg] == (before | promisc));
    r.chip->phy.unplug();
    CHECK(!r.link());
    r.chip->phy.plug(0x45E1, 0);
    CHECK(r.link() && (r.chip->regs[reg] & promisc)); // kept over a new link
    CHECK(r.nic->set_promisc(r.nic, r.ring, false) == abi::kErrOk && !(r.chip->regs[reg] & promisc));

    Chip* const c = r.chip.get();
    r.nic->stop(r.nic, r.ring);
    net::nic_free(r.nic);
    r.nic = nullptr;
    if (lan78) CHECK(!(c->regs[0x104] & 1u) && !(c->regs[0x108] & 1u) && !(c->regs[0xC0] >> 31) && !(c->regs[0xC4] >> 31) && !c->regs[0x98]);
    else CHECK(!(c->regs[0x100] & 0xCu) && !c->regs[0x10] && !c->regs[0x68]);
}

void test_failures(bool lan78) {
    {
        Rig r(lan78);
        r.chip->stuck = true;
        CHECK(!r.probe());
    }
    {
        Rig r(lan78);
        g_config = config(512, false);
        CHECK(!r.probe());
    }
    if (lan78) {
        auto* c = new Lan78xx;
        c->id = 0x78010002; // needs an external PHY
        c->reset();
        Rig r(true, 16384, usb::UsbSpeed::kHigh, c);
        CHECK(!r.probe());
    }
    Rig r(lan78);
    if (!r.probe()) return CHECK(!"probe");
    g_unplugged = true;
    CHECK(r.received().empty());
    CHECK(!r.link() && r.nic->removed(r.nic));
    CHECK(r.nic->set_promisc(r.nic, r.ring, true) == abi::kErrReset);
}

// Every device a driver program names is also found by the parser, as its kind.
void test_ids(const char* path, usb::UsbNetKind kind, size_t count) {
    std::ifstream in(path);
    std::stringstream all;
    all << in.rdbuf();
    const std::string s = all.str();
    const std::regex id("KRNL_MATCH_USB\\(\"([0-9a-f]{4}):([0-9a-f]{4})\"\\)");
    size_t n = 0;
    const Bytes cfg = config(512);
    for (std::sregex_iterator i(s.begin(), s.end(), id), end; i != end; ++i, ++n) {
        usb::UsbDevice dev{};
        dev.vendor = static_cast<uint16_t>(std::stoul((*i)[1], nullptr, 16)), dev.product = static_cast<uint16_t>(std::stoul((*i)[2], nullptr, 16));
        usb::UsbNetFunction f{};
        CHECK(usb::parse_net(0xFF, dev, cfg.data(), static_cast<uint16_t>(cfg.size()), &f) && f.kind == kind && f.ep_in == 1 && f.ep_out == 2 && f.ep_notify == 3);
        CHECK(!usb::parse_net(static_cast<uint8_t>(~usb::net_kind_bit(kind)), dev, cfg.data(), static_cast<uint16_t>(cfg.size()), &f));
    }
    CHECK(n == count);
}

// The AX88179 is only taken with its own interface class and room for its link message.
void test_ax88179() {
    usb::UsbDevice dev{};
    dev.vendor = 0x0B95, dev.product = 0x1790;
    for (const int wrong : {0, 1, 2}) {
        Bytes cfg = config(512);
        cfg[15] = wrong == 1 ? 0 : 0xFF, cfg[16] = 0;
        cfg[cfg.size() - 3] = wrong == 2 ? 4 : 8;
        usb::UsbNetFunction f{};
        CHECK(usb::parse_net(0xFF, dev, cfg.data(), static_cast<uint16_t>(cfg.size()), &f) == !wrong);
        CHECK(wrong || f.kind == usb::UsbNetKind::kAx88179);
    }
}

} // namespace

int main() {
    test_ax88179();
    test_ids("net/drivers/usb-smsc95xx/main.cc", usb::UsbNetKind::kSmsc95xx, 20);
    test_ids("net/drivers/usb-lan78xx/main.cc", usb::UsbNetKind::kLan78xx, 2);
    for (const bool lan78 : {false, true}) {
        test_address(lan78);
        test_link(lan78);
        for (const uint32_t max_buf : {4096u, 8192u, 16384u, 65536u}) test_frames(lan78, max_buf);
        test_frames(lan78, 16384, usb::UsbSpeed::kFull);
        test_filter(lan78);
        test_failures(lan78);
    }
    std::printf("%s: %d checks, %d failed\n", g_failed ? "FAIL" : "PASS", g_checks, g_failed);
    return g_failed != 0;
}
