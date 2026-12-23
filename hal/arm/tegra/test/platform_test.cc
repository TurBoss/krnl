// Host test of the Tegra HAL: device tree configuration and models of TIMERUS/TMR1, ictlr, UART, PL310, PMC
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "../platform.h"
#include "hal/fdt_lookup.h"

using namespace hal::tegra;

int g_checks = 0, g_failed = 0;

void expect(const char* what, uint64_t got, uint64_t want) {
    ++g_checks;
    if (got == want) return;
    ++g_failed;
    std::printf("FAIL %s: 0x%llx, expected 0x%llx\n", what, static_cast<unsigned long long>(got),
                static_cast<unsigned long long>(want));
}

std::vector<uint8_t> load(const char* path) {
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

struct Dev {
    std::string compat;
    uint64_t phys;
    uint32_t size, irq, node;
    uint32_t clock_khz;
};

std::vector<Dev> parse(const std::vector<uint8_t>& blob, Config& cfg, bool& ok) {
    hal::fdt::FdtView fdt;
    hal::PlatformDevice devs[24];
    size_t n = 0;
    ok = hal::fdt::FdtView::parse(reinterpret_cast<uintptr_t>(blob.data()), fdt, blob.size()) &&
         parse_fdt(fdt, cfg, devs, 24, n);
    expect("no device dropped", hal::fdt::g_platform_dropped, 0);
    std::vector<Dev> out;
    for (size_t i = 0; i < n; ++i) {
        expect("device kind", devs[i].kind, abi::kPlatformTegra);
        expect("device has its node", devs[i].fdt_node != 0, 1);
        out.push_back({devs[i].compat, devs[i].phys, devs[i].size, devs[i].irq, devs[i].fdt_node - 1u, devs[i].clock_khz});
        bool mac = false;
        for (uint8_t b : devs[i].mac) mac |= b != 0;
        expect("no board data in mac", mac, 0);
    }
    return out;
}

const Dev* find(const std::vector<Dev>& v, const char* compat, uint64_t phys) {
    for (const Dev& d : v)
        if (d.compat == compat && d.phys == phys) return &d;
    return nullptr;
}

// What the GPU driver reads from the nodes of its blocks (kDevMapDtProp, kDevMapDtPhandle)
void test_ouya_props(const hal::fdt::FdtView& fdt, const std::vector<Dev>& devs) {
    const Dev* dc[2] = {find(devs, "nvidia,tegra30-dc", 0x54200000u), find(devs, "nvidia,tegra30-dc", 0x54240000u)};
    const Dev* hdmi = find(devs, "nvidia,tegra30-hdmi", 0x54280000u);
    const Dev* car = find(devs, "nvidia,tegra30-car", 0x60006000u);
    expect("ouya dc1", dc[1] != nullptr, 1);
    if (!dc[0] || !dc[1] || !hdmi || !car) return;
    for (uint32_t head = 0; head < 2; ++head) {
        const uint8_t* d = nullptr;
        uint32_t n = 0;
        expect("ouya dc nvidia,head", hal::fdt::node_prop(fdt, dc[head]->node, "nvidia,head", d, n) == hal::fdt::Lookup::kOk &&
               n == 4 && abi::rd_be32(d) == head, 1);
        hal::fdt::PhandleTarget t{};
        expect("ouya dc clock 0", hal::fdt::node_phandle(fdt, dc[head]->node, "clocks", "#clock-cells", 0, t) ==
               hal::fdt::Lookup::kOk, 1);
        expect("ouya dc clock is the CAR", t.node, car->node);
        expect("ouya dc clock CAR address", t.reg_phys, 0x60006000u);
        expect("ouya dc clock DISP1/DISP2", t.cell_count == 1 ? abi::rd_be32(t.cells) : 0, head ? 26u : 27u);
    }
    hal::fdt::PhandleTarget t{};
    expect("ouya hdmi ddc bus", hal::fdt::node_phandle(fdt, hdmi->node, "nvidia,ddc-i2c-bus", nullptr, 0, t) ==
           hal::fdt::Lookup::kOk, 1);
    expect("ouya hdmi ddc bus address", t.reg_phys, 0x7000c700u);
    const Dev* ddc = find(devs, "nvidia,tegra30-i2c", 0x7000c700u);
    expect("ouya ddc bus is the exported i2c", ddc && t.node == ddc->node, 1);
    expect("ouya hdmi hpd gpio", hal::fdt::node_phandle(fdt, hdmi->node, "nvidia,hpd-gpio", "#gpio-cells", 0, t) ==
           hal::fdt::Lookup::kOk, 1);
    expect("ouya hdmi hpd gpio controller", t.reg_phys, 0x6000d000u);
    const Dev* gpio = find(devs, "nvidia,tegra30-gpio", 0x6000d000u);
    expect("ouya hpd controller is the exported gpio", gpio && t.node == gpio->node, 1);
    expect("ouya hdmi hpd gpio N7, active high", t.cell_count == 2 ? (abi::rd_be32(t.cells) << 8) | abi::rd_be32(t.cells + 4) : 0,
           (13u * 8u + 7u) << 8);
}

void test_ouya(const char* path) {
    const auto blob = load(path);
    if (blob.empty()) {
        std::printf("FAIL no %s\n", path);
        ++g_failed;
        return;
    }
    Config cfg;
    bool ok = false;
    const auto devs = parse(blob, cfg, ok);
    expect("ouya parsed", ok, 1);
    expect("ouya tegra30", cfg.tegra30, 1);
    expect("ouya ram base", cfg.ram_base, 0x80000000u);
    expect("ouya ram size", cfg.ram_size, 0x40000000u);
    expect("ouya uart (serial0 = UART D)", cfg.uart, 0x70006300u);
    expect("ouya uart irq", cfg.uart_irq, 32u + 0x5au);
    expect("ouya ictlr banks", cfg.ictlr_banks, 5);
    expect("ouya timer irq", cfg.timer_irq, 32u);
    expect("ouya gicd", cfg.gicd, 0x50041000u);
    expect("ouya gicc", cfg.gicc, 0x50040100u);
    expect("ouya trusted foundations", cfg.trusted_foundations, 1);
    const Dev* h = find(devs, "nvidia,tegra30-host1x", 0x50000000u);
    expect("ouya host1x", h != nullptr, 1);
    if (h) expect("ouya host1x size", h->size, 0x24000u), expect("ouya host1x syncpt irq", h->irq, 32u + 0x41u);
    expect("ouya gr2d", find(devs, "nvidia,tegra30-gr2d", 0x54140000u) != nullptr, 1);
    expect("ouya gr3d", find(devs, "nvidia,tegra30-gr3d", 0x54180000u) != nullptr, 1);
    const Dev* dc = find(devs, "nvidia,tegra30-dc", 0x54200000u);
    expect("ouya dc0", dc != nullptr, 1);
    if (dc) expect("ouya dc0 irq", dc->irq, 32u + 0x49u);
    expect("ouya hdmi", find(devs, "nvidia,tegra30-hdmi", 0x54280000u) != nullptr, 1);
    expect("ouya car", find(devs, "nvidia,tegra30-car", 0x60006000u) != nullptr, 1);
    expect("ouya pmc", find(devs, "nvidia,tegra30-pmc", 0x7000e400u) != nullptr, 1);
    expect("ouya mc", find(devs, "nvidia,tegra30-mc", 0x7000f000u) != nullptr, 1);
    // HDMI wiring: DDC on I2C4 at 100 kHz, hotplug on PN7 active high
    const Dev* ddc = find(devs, "nvidia,tegra30-i2c", 0x7000c700u);
    expect("ouya ddc i2c", ddc != nullptr, 1);
    if (ddc) expect("ouya ddc clock", ddc->clock_khz, 100);
    expect("ouya only the ddc i2c", find(devs, "nvidia,tegra30-i2c", 0x7000d000u) == nullptr, 1);
    const Dev* gpio = find(devs, "nvidia,tegra30-gpio", 0x6000d000u);
    expect("ouya hpd gpio", gpio != nullptr, 1);
    for (const Dev& d : devs) expect("ouya device in a 32-bit window", d.phys + d.size <= 0x100000000ull, 1);
    hal::fdt::FdtView fdt;
    (void)hal::fdt::FdtView::parse(reinterpret_cast<uintptr_t>(blob.data()), fdt, blob.size());
    test_ouya_props(fdt, devs);
    uint64_t start = 0x80200000u, end = 0xB0000000u;
    clip_reserved(fdt, start, end);
    expect("ouya direct map clear of reservations", end, 0xB0000000u);
    end = 0xC0000000u;
    clip_reserved(fdt, start, end);
    expect("ouya ramoops below the end of RAM", end, 0xBFDF0000u);
    expect("ouya start unchanged", start, 0x80200000u);
}

void test_tegra20(const char* path) {
    const auto blob = load(path);
    if (blob.empty()) {
        std::printf("skip tegra20: no %s\n", path);
        return;
    }
    Config cfg;
    bool ok = false;
    const auto devs = parse(blob, cfg, ok);
    expect("t20 parsed", ok, 1);
    expect("t20 not tegra30", cfg.tegra30, 0);
    expect("t20 ram base", cfg.ram_base, 0);
    expect("t20 ictlr banks", cfg.ictlr_banks, 4);
    expect("t20 gicd", cfg.gicd, 0x50041000u);
    expect("t20 host1x", find(devs, "nvidia,tegra20-host1x", 0x50000000u) != nullptr, 1);
    expect("t20 gart", find(devs, "nvidia,tegra20-mc-gart", 0x7000f000u) != nullptr, 1);
    expect("t20 car", find(devs, "nvidia,tegra20-car", 0x60006000u) != nullptr, 1);
    const Dev* ddc = find(devs, "nvidia,tegra20-i2c", 0x7000c400u);
    expect("t20 ddc i2c", ddc != nullptr, 1);
    if (ddc) expect("t20 ddc clock", ddc->clock_khz, 100);
    const Dev* gpio = find(devs, "nvidia,tegra20-gpio", 0x6000d000u);
    expect("t20 hpd gpio", gpio != nullptr, 1);
    const Dev* hdmi = find(devs, "nvidia,tegra20-hdmi", 0x54280000u);
    expect("t20 hdmi", hdmi != nullptr, 1);
    if (!hdmi || !gpio) return;
    hal::fdt::FdtView fdt;
    (void)hal::fdt::FdtView::parse(reinterpret_cast<uintptr_t>(blob.data()), fdt, blob.size());
    hal::fdt::PhandleTarget t{};
    expect("t20 hdmi hpd gpio", hal::fdt::node_phandle(fdt, hdmi->node, "nvidia,hpd-gpio", "#gpio-cells", 0, t) ==
           hal::fdt::Lookup::kOk, 1);
    expect("t20 hpd controller is the exported gpio", t.node, gpio->node);
    expect("t20 hpd pin N7", t.cell_count == 2 ? abi::rd_be32(t.cells) : 0, 13u * 8u + 7u);
}

// Register model: plain memory plus the side effects the HAL relies on
struct Model {
    std::map<uintptr_t, uint32_t> regs;
    std::vector<std::pair<uintptr_t, uint32_t>> writes;
    uint32_t us = 0;
    uint32_t l2_busy_reads = 0;
    std::vector<uint32_t> smc;
};
Model* g_model = nullptr;

struct Io {
    uint32_t r32(uintptr_t a) const {
        Model& m = *g_model;
        if (a == kTimerPhys + 0x10) return m.us;
        if (a == kPl310Phys + l2::kCleanInvWay && m.l2_busy_reads) {
            --m.l2_busy_reads;
            return m.regs[a];
        }
        if (a == kPl310Phys + l2::kCleanInvWay) return 0;
        return m.regs[a];
    }
    void w32(uintptr_t a, uint32_t v) const {
        g_model->writes.push_back({a, v});
        g_model->regs[a] = v;
    }
};

void test_tables() {
    expect("hidrev t20", static_cast<uint32_t>(chip_of_hidrev(0x00012014u)), 0x20);
    expect("hidrev t30", static_cast<uint32_t>(chip_of_hidrev(0x00023013u)), 0x30);
    expect("hidrev other", static_cast<uint32_t>(chip_of_hidrev(0x00004013u)), 0);
    expect("t20 osc 12 MHz", osc_hz(Chip::kTegra20, 2u << 30), 12000000u);
    expect("t20 osc 26 MHz", osc_hz(Chip::kTegra20, 3u << 30), 26000000u);
    expect("t30 osc 12 MHz", osc_hz(Chip::kTegra30, 8u << 28), 12000000u);
    expect("t30 osc 26 MHz", osc_hz(Chip::kTegra30, 12u << 28), 26000000u);
    expect("t30 osc unlisted", osc_hz(Chip::kTegra30, 2u << 28), 0);
    // every listed oscillator divides to 1 MHz: hz * (bits 15:8 + 1) / (bits 7:0 + 1)
    for (uint32_t hz : {12000000u, 12800000u, 13000000u, 16800000u, 19200000u, 26000000u, 38400000u, 48000000u}) {
        const uint32_t c = usec_cfg(hz);
        expect("usec cfg divides to 1 MHz", uint64_t{hz} * (((c >> 8) & 0xFFu) + 1u), uint64_t{1000000u} * ((c & 0xFFu) + 1u));
    }
    expect("usec cfg unknown", usec_cfg(27000000u), 0);
    expect("dev_va host1x", dev_va(0x50000000u), kHostVirt);
    expect("dev_va gic cpu", dev_va(0x50040100u), kHostVirt + 0x40100u);
    expect("dev_va timer", dev_va(kTimerPhys), kPpsbVirt + 0x5000u);
    expect("dev_va uart d", dev_va(0x70006300u), kApbVirt + 0x6300u);
    expect("dev_va outside", dev_va(0x54200000u), 0);
}

void test_timer() {
    Model m;
    g_model = &m;
    Timer<Io> t{Io{}, kTimerPhys};
    m.us = 0xFFFFFF00u;
    t.init(0x19);
    expect("timer usec cfg written", m.regs[kTimerPhys + 0x14], 0x19);
    expect("timer stopped at init", m.regs[kTimerPhys + 0x0], 0);
    expect("timer now", t.now(), 0xFFFFFF00u);
    m.us = 0x10;
    expect("timer wraps into the high word", t.now(), 0x100000010ull);
    m.us = 0x20;
    expect("timer monotonic after wrap", t.now(), 0x100000020ull);
    t.set_next(0x100000020ull + 1000);
    expect("timer one-shot ticks n+1", m.regs[kTimerPhys + 0x0], (1u << 31) | 999u);
    t.set_next(0x100000020ull - 5);
    expect("timer deadline passed fires next tick", m.regs[kTimerPhys + 0x0], (1u << 31) | 0u);
    t.set_next(0x100000020ull + (uint64_t{1} << 40));
    expect("timer clamps to 29 bits", m.regs[kTimerPhys + 0x0], (1u << 31) | 0x1FFFFFFFu);
    t.ack();
    expect("timer ack clears interrupt", m.regs[kTimerPhys + 0x4], 1u << 30);
    expect("timer ack stops", m.regs[kTimerPhys + 0x0], 0);
    Timer<Io> keep{Io{}, kTimerPhys};
    m.regs[kTimerPhys + 0x14] = 0x0B;
    keep.init(0);
    expect("timer keeps firmware usec cfg without a known oscillator", m.regs[kTimerPhys + 0x14], 0x0B);
}

void test_ictlr() {
    Model m;
    g_model = &m;
    Ictlr<Io> ic{Io{}, kIctlrPhys, 5};
    ic.init();
    for (uint32_t b = 0; b < 5; ++b) {
        expect("ictlr bank masked", m.regs[kIctlrPhys + b * 0x100 + 0x28], ~0u);
        expect("ictlr bank to IRQ", m.regs[kIctlrPhys + b * 0x100 + 0x2C], 0);
    }
    expect("ictlr enable spi 90", ic.enable(90), 1);
    expect("ictlr spi 90 in bank 2", m.regs[kIctlrPhys + 2 * 0x100 + 0x24], 1u << 26);
    expect("ictlr spi beyond banks", ic.enable(160), 0);
}

void test_uart() {
    Model m;
    g_model = &m;
    Uart<Io> u{Io{}, 0x70006300u};
    m.regs[0x70006300u + 0x14] = 1u << 5;
    u.putc('K');
    expect("uart thr", m.regs[0x70006300u], 'K');
    Uart<Io> none{Io{}, 0};
    none.putc('x');
    expect("uart without base writes nothing", m.writes.size(), 1);
}

void test_l2_pmc() {
    Model m;
    g_model = &m;
    m.regs[kPl310Phys + l2::kCtrl] = 1;
    m.regs[kPl310Phys + l2::kAux] = l2::kAux16Way;
    m.l2_busy_reads = 3;
    std::vector<uint32_t> smc;
    l2::disable(Io{}, kPl310Phys, true, [&](uint32_t a, uint32_t b, uint32_t c) { smc = {a, b, c}; });
    expect("l2 clean+invalidate all 16 ways", m.writes.at(0).first, kPl310Phys + l2::kCleanInvWay);
    expect("l2 way mask", m.writes.at(0).second, 0xFFFFu);
    expect("l2 sync before disable", m.writes.at(1).first, kPl310Phys + l2::kSync);
    expect("l2 monitor call", smc.size(), 3);
    if (smc.size() == 3) {
        expect("l2 TF cache maint", smc[0], 0xFFFFF100u);
        expect("l2 TF disable", smc[1], 2);
        expect("l2 TF ways", smc[2], 0xFFFFu);
    }
    expect("l2 control not written from the non-secure world", m.regs[kPl310Phys + l2::kCtrl], 1);
    Model s;
    g_model = &s;
    s.regs[kPl310Phys + l2::kCtrl] = 1;
    l2::disable(Io{}, kPl310Phys, false, [](uint32_t, uint32_t, uint32_t) { ++g_failed; });
    expect("l2 secure: 8 ways", s.writes.at(0).second, 0xFFu);
    expect("l2 secure: control cleared", s.regs[kPl310Phys + l2::kCtrl], 0);
    s.regs[kPmcPhys] = 0x100;
    reboot(Io{}, kPmcPhys);
    expect("pmc main reset", s.regs[kPmcPhys], 0x110);
}

int main(int argc, char** argv) {
    test_tables();
    test_timer();
    test_ictlr();
    test_uart();
    test_l2_pmc();
    test_ouya(argc > 1 ? argv[1] : "tegra30-ouya.dtb");
    if (argc > 2) test_tegra20(argv[2]);
    std::printf("%s: %d checks, %d failed\n", g_failed ? "FAIL" : "PASS", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
