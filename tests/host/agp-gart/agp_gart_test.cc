// AGP GART chipset entries against register models, one per family, with the accesses Linux 7.3 drivers/char/agp
// makes; each family's checks must fail with the ops of every other entry (mutation). Also the generic negotiation,
// the Table scratch and directory rules and the x86 cache write-back selection.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
#include <array>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "kern/agp.h"
#include "abi/ring.h"
#include "hal/common/x86_cache.h"

namespace kern::agp {
extern const Family kIntel, kAli, kAmdK7, kSis, kVia, kAti, kEfficeon, kNvidia, kServerWorks, kAmd64, kUniNorth;
}

using namespace kern::agp;

namespace {

int g_checks = 0, g_failed = 0;

void check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) ++g_failed, std::printf("FAIL %s\n", what.c_str());
}

// One access as the chipset code made it: config space ('c') or bridge registers ('m', offset from the mapping)
struct W {
    char kind;
    uint32_t reg;
    uint8_t bytes;
    uint32_t v;
    bool operator==(const W&) const = default;
};

std::string str(const std::vector<W>& log) {
    std::string s;
    char b[48];
    for (const W& w : log) std::snprintf(b, sizeof b, " %c%x/%u=%x", w.kind, w.reg, w.bytes, w.v), s += b;
    return s.empty() ? " (none)" : s;
}

uint32_t key(Bdf d) { return uint32_t{d.bus} << 16 | uint32_t{d.slot} << 8 | d.func; }

// Config space of the devices, the bits that clear on a 1, bridge registers; narrow = the bus has 8/16 bit writes
struct Model {
    std::map<uint32_t, std::array<uint32_t, 64>> cfg, w1c;
    std::map<uintptr_t, uint32_t> mmio;
    uintptr_t mapped = 0;
    size_t mapped_len = 0;
    bool narrow = true, quiet = false;
    std::vector<W> log;
    std::function<void(uint32_t off, uint32_t v)> on_mmio_write;
    std::function<void(Bdf d, uint16_t reg)> on_cfg_write;
    std::vector<std::map<uint32_t, uint64_t>> msr; // per CPU
    int fail_cpu = -1;                              // this CPU refuses writes of fail_msr
    uint32_t fail_msr = 0;
    std::map<std::string, uint32_t> revs; // device-rev by device tree node name

    uint32_t& at(Bdf d, uint16_t reg) { return cfg[key(d)][reg / 4u & 63u]; }
    void store(Bdf d, uint16_t reg, uint32_t v) {
        uint32_t& r = at(d, reg);
        const uint32_t clr = w1c[key(d)][reg / 4u & 63u];
        r = (v & ~clr) | (r & clr & ~v);
    }
};
Model* g;

uint32_t m_read(Bdf d, uint16_t reg) { return g->at(d, reg); }
void m_write(Bdf d, uint16_t reg, uint32_t v) {
    if (!g->quiet) g->log.push_back({'c', reg, 4, v});
    g->store(d, reg, v);
    if (g->on_cfg_write) g->on_cfg_write(d, reg);
}
void m_narrow(Bdf d, uint16_t reg, uint32_t v, uint32_t mask, uint8_t bytes, uint32_t w1c) {
    g->log.push_back({'c', reg, bytes, v});
    const uint32_t old = g->at(d, reg & ~3u), shift = (reg & 3u) * 8u;
    if (!g->narrow) return g->store(d, reg & ~3u, narrow_dword(old, reg, v, mask, w1c));
    // a narrow cycle: the other lanes are not written, W1C bits of this lane clear on 1
    const uint32_t clr = g->w1c[key(d)][reg / 4u & 63u] & mask << shift, lane = (v & mask) << shift;
    g->at(d, reg & ~3u) = (old & ~(mask << shift)) | (lane & ~clr) | (old & clr & ~lane);
}
void m_write16(Bdf d, uint16_t reg, uint16_t v, uint32_t w1c) { m_narrow(d, reg, v, 0xffffu, 2, w1c); }
void m_write8(Bdf d, uint16_t reg, uint8_t v, uint32_t w1c) { m_narrow(d, reg, v, 0xffu, 1, w1c); }
bool m_present(Bdf d, uint16_t* vendor, uint16_t* device) {
    auto it = g->cfg.find(key(d));
    if (it == g->cfg.end()) return false;
    *vendor = static_cast<uint16_t>(it->second[0]), *device = static_cast<uint16_t>(it->second[0] >> 16);
    return true;
}
uint32_t m_mmio_read(uintptr_t a, uint8_t bytes) {
    const uint32_t v = g->mmio[a & ~uintptr_t{3}] >> (a & 3u) * 8u;
    return bytes == 4 ? v : v & ((1u << bytes * 8u) - 1u);
}
void m_mmio_write(uintptr_t a, uint8_t bytes, uint32_t v) {
    g->log.push_back({'m', static_cast<uint32_t>(a - g->mapped), bytes, v});
    uint32_t& r = g->mmio[a & ~uintptr_t{3}];
    const uint32_t shift = (a & 3u) * 8u, mask = bytes == 4 ? ~0u : ((1u << bytes * 8u) - 1u) << shift;
    r = (r & ~mask) | (v << shift & mask);
    if (g->on_mmio_write) g->on_mmio_write(static_cast<uint32_t>(a - g->mapped), v);
}
uintptr_t m_map(uint64_t bus, size_t len) { return g->mapped = static_cast<uintptr_t>(bus), g->mapped_len = len, g->mapped; }
void m_unmap(uintptr_t va, size_t len) {
    if (va == g->mapped && len == g->mapped_len) g->mapped = 0;
}
void m_delay(uint32_t us) { g->log.push_back({'d', us, 0, 0}); }
uint32_t m_cpu_count() { return static_cast<uint32_t>(g->msr.size()); }
bool m_msr(uint32_t cpu, uint32_t msr, uint64_t* v, bool write) {
    if (cpu >= g->msr.size()) return false;
    if (!write) return *v = g->msr[cpu][msr], true;
    if (static_cast<int>(cpu) == g->fail_cpu && msr == g->fail_msr) return false;
    return g->msr[cpu][msr] = *v, true;
}
void* m_alloc(size_t bytes) { return std::calloc(1, bytes); }
void m_release(void* p, size_t) { std::free(p); }

uint32_t m_platform_rev(const char* node) {
    const auto it = g->revs.find(node);
    return it == g->revs.end() ? ~0u : it->second;
}

constexpr Hw kHw{m_read, m_write, m_write16, m_write8, m_present, m_mmio_read, m_mmio_write, m_map, m_unmap, m_delay,
                 m_cpu_count, m_msr, m_alloc, m_release, m_platform_rev};

constexpr Bdf kHost{0, 0, 0};
constexpr uint64_t kTable = 0x01230000u, kScratch = 0x00777000u, kSyncPage = 0x5000u, kBoundPage = 0x7654000u;

// A chipset entry's run on its model: probe, enable, flush, page sync, disable; what the case wants of each step
struct Case {
    const char* name;
    const Chipset* row;
    std::function<void(Model&)> setup;
    std::function<void(Ctx&)> fill; // context fields bus enumeration gives (BARs, revision, display device)
    int32_t probe_rc = 0;
    uint64_t aper_bus = 0, aper_size = 0;
    Dir dir = Dir::kNone;
    uint64_t table_reach = 1ull << 32;
    uint32_t errata = 0;
    std::vector<W> enable, flush, sync, disable;
    std::vector<std::pair<uint16_t, uint32_t>> after_enable, after_disable; // config dwords
    uint32_t pte = 0;
    std::vector<W> command; // write_command of kCmd to kCard, when not empty
};

constexpr Bdf kCard{1, 0, 0};
constexpr uint32_t kCmd = 0x07000102u;

// Whether the case holds with the ops and parameters of row; prints what differs only when loud
bool run(const Case& k, const Chipset& row, bool loud) {
    Model m;
    g = &m;
    k.setup(m);
    Ctx c;
    c.hw = &kHw, c.row = &row, c.ops = row.ops, c.dev = kHost, c.agp = kHost, c.cap = 0xa0;
    if (k.fill) k.fill(c);
    bool ok = true;
    auto want = [&](bool cond, const std::string& what) {
        if (!cond && loud) check(false, std::string(k.name) + ": " + what);
        ok = ok && cond;
    };
    const int32_t rc = row.ops->probe(c);
    want(rc == k.probe_rc, "probe " + std::to_string(rc));
    if (rc || k.probe_rc) return ok;
    want(c.geo.aper_bus == k.aper_bus && c.geo.aper_size == k.aper_size, "aperture");
    want(c.geo.entries == k.aper_size / kPage && c.geo.table_entries >= c.geo.first + c.geo.entries, "entries");
    want(c.geo.dir == k.dir && c.geo.table_reach == k.table_reach, "table placement");
    want(c.errata == k.errata, "errata " + std::to_string(c.errata));
    const Ops& o = *c.ops; // probe may pick a variant
    want(o.pte(kBoundPage) == k.pte, "pte");
    if (o.claim) want(o.claim(c) == 0, "claim");
    m.log.clear();
    const uint64_t leaves[1] = {kTable};
    o.enable(c, Tables{kTable, leaves, 1, kScratch});
    want(m.log == k.enable, "enable" + str(m.log));
    for (auto [reg, v] : k.after_enable) want(m.at(kHost, reg) == v, "after enable 0x" + std::to_string(reg));
    m.log.clear();
    o.flush(c);
    want(m.log == k.flush, "flush" + str(m.log));
    m.log.clear();
    if (o.page_sync) o.page_sync(c, kSyncPage);
    want(m.log == k.sync, "page sync" + str(m.log));
    want(!o.page_sync == !o.pa && (!o.pa || o.pa(o.pte(kBoundPage)) == kBoundPage), "pa of pte");
    if (!k.command.empty()) {
        read_version(c);
        m.log.clear();
        write_command(c, kCard, 0x60, kCmd);
        want(m.log == k.command, "command" + str(m.log));
    }
    m.log.clear();
    o.disable(c);
    want(m.log == k.disable, "disable" + str(m.log));
    for (auto [reg, v] : k.after_disable) want(m.at(kHost, reg) == v, "after disable 0x" + std::to_string(reg));
    if (o.unclaim) o.unclaim(c);
    if (c.saved) m_release(c.saved, c.saved_bytes);
    return ok;
}

const Chipset* find(const Family& f, uint16_t device) {
    for (uint32_t i = 0; i < f.n; ++i)
        if (f.rows[i].device == device) return &f.rows[i];
    return nullptr;
}

void bar(Ctx& c, uint32_t i, uint64_t a, uint64_t size) { c.bar[i] = a, c.bar_size[i] = size; }

// Northbridges of K8 nodes 0 .. n-1 with an aperture; their flushes finish at once
void k8_nodes(Model& m, uint32_t n, uint32_t ctl, uint32_t base) {
    for (uint32_t i = 0; i < n; ++i) {
        const Bdf d{0, static_cast<uint8_t>(0x18 + i), 3};
        m.at(d, 0) = 0x11031022u, m.at(d, 0x90) = ctl, m.at(d, 0x94) = base;
    }
    m.on_cfg_write = [&m](Bdf d, uint16_t reg) {
        if (d.slot >= 0x18 && reg == 0x9c) m.at(d, 0x9c) &= ~1u;
    };
}

std::vector<Case> cases() {
    std::vector<Case> v;
    // 440BX as its datasheet: byte APSIZE bits 5:0, AGPCTRL bits but 7 and ATTBASE bits 11:0 stay, a GTLB left on is
    // flushed first; word ERRSTS 0x91 (W1C), the 0x92 write clears its high byte only
    auto bx = [](Model& m) {
        m.at(kHost, 0x00) = 0x71908086u, m.at(kHost, 0x50) = 0xffff0403u, m.at(kHost, 0x90) = 0x00052011u;
        m.w1c[key(kHost)][0x90 / 4] = 0x00ffff00u;
        m.at(kHost, 0x78) = 0x00000038u, m.at(kHost, 0xb0) = 0x0000a080u, m.at(kHost, 0xb4) = 0x0000c0f8u;
        m.at(kHost, 0xb8) = 0x00000a5au;
    };
    v.push_back({
        "intel 440BX", find(kIntel, 0x7190), bx,
        [](Ctx& c) { bar(c, 0, 0xe0000000u, 32u << 20), c.rev = 2; }, 0, 0xe0000000u, 32u << 20, Dir::kNone, 1ull << 32, 0,
        {{'c', 0xb0, 4, 0xa000}, {'c', 0xb8, 4, kTable | 0xa5au}, {'c', 0xb0, 4, 0xa080}, {'c', 0x50, 2, 0x0203},
         {'c', 0x92, 1, 7}},
        {{'c', 0xb0, 4, 0xa000}, {'c', 0xb0, 4, 0xa080}}, {},
        {{'c', 0x50, 2, 0x0003}, {'c', 0xb0, 4, 0xa000}, {'c', 0xb8, 4, 0xa5a}},
        {{0x50, 0xffff0203u}, {0x90, 0x00002011u}, {0xb0, 0xa080u}, {0xb4, 0xc0f8u}, {0xb8, kTable | 0xa5au}},
        {{0x50, 0xffff0003u}, {0xb0, 0xa000u}, {0xb8, 0xa5au}}, 0x7654017u, {}});
    // A-0 stepping with selective auto precharge on: refused (erratum 3); off, or a later stepping: bound
    {
        Case k = v.back();
        k.name = "intel 440BX A-0 auto precharge";
        k.fill = [](Ctx& c) { bar(c, 0, 0xe0000000u, 32u << 20), c.rev = 0; };
        k.probe_rc = abi::kErrNotImpl;
        v.push_back(k);
        k = v[v.size() - 2];
        k.name = "intel 440BX A-0 auto precharge off";
        k.setup = [bx](Model& m) { bx(m), m.at(kHost, 0x78) = 0x00000028u; };
        k.fill = [](Ctx& c) { bar(c, 0, 0xe0000000u, 32u << 20), c.rev = 0; };
        v.push_back(k);
        k.name = "intel 440BX C-1", k.setup = bx;
        k.fill = [](Ctx& c) { bar(c, 0, 0xe0000000u, 32u << 20), c.rev = 3; };
        v.push_back(k);
    }
    // 440LX/GX as Linux: AGPCTRL 0x2280, word APSIZE masked 0xff, ATTBASE written whole
    v.push_back({
        "intel 440LX", find(kIntel, 0x7180),
        [](Model& m) {
            m.at(kHost, 0x00) = 0x71808086u, m.at(kHost, 0x50) = 0xffff0403u, m.at(kHost, 0x90) = 0x00052011u;
            m.w1c[key(kHost)][0x90 / 4] = 0x00ffff00u;
            m.at(kHost, 0xb4) = 0x38u, m.at(kHost, 0xb8) = 0x00000a5au;
        },
        [](Ctx& c) { bar(c, 0, 0xe0000000u, 32u << 20); }, 0, 0xe0000000u, 32u << 20, Dir::kNone, 1ull << 32, 0,
        {{'c', 0xb8, 4, kTable}, {'c', 0xb0, 4, 0x2280}, {'c', 0x50, 2, 0x0203}, {'c', 0x92, 1, 7}},
        {{'c', 0xb0, 4, 0x2200}, {'c', 0xb0, 4, 0x2280}}, {},
        {{'c', 0x50, 2, 0x0003}, {'c', 0xb0, 4, 0x2200}, {'c', 0xb8, 4, 0}},
        {{0x50, 0xffff0203u}, {0x90, 0x00002011u}, {0xb4, 0x38u}, {0xb8, kTable}}, {{0x50, 0xffff0003u}, {0xb8, 0}},
        0x7654017u, {}});
    // 845: byte APSIZE, APCONT byte 0x51, word ERRSTS 0xc8
    v.push_back({
        "intel 845", find(kIntel, 0x1a30),
        [](Model& m) {
            m.at(kHost, 0x00) = 0x1a308086u, m.at(kHost, 0xb4) = 0x30u, m.at(kHost, 0xc8) = 0x0000ffffu, m.at(kHost, 0xb0) = 0x80u;
            m.w1c[key(kHost)][0xc8 / 4] = 0x0000ffffu;
        },
        [](Ctx& c) { bar(c, 0, 0xd0000000u, 64u << 20); }, 0, 0xd0000000u, 64u << 20, Dir::kNone, 1ull << 32, 0,
        {{'c', 0xb8, 4, kTable}, {'c', 0xb0, 4, 0}, {'c', 0x51, 1, 0x02}, {'c', 0xc8, 2, 0x1c}},
        {{'c', 0xb0, 4, 0}, {'c', 0xb0, 4, 0x80}}, {},
        {{'c', 0x50, 2, 0}, {'c', 0xb0, 4, 0}, {'c', 0xb8, 4, 0}},
        {{0x50, 0x00000200u}, {0xc8, 0x0000ffe3u}}, {{0x50, 0}, {0xb8, 0}}, 0x7654017u, {}});
    // 815: APSIZE bit 3, ATTBASE bits 31:29 stay and bound the table
    v.push_back({
        "intel 815", find(kIntel, 0x1130),
        [](Model& m) { m.at(kHost, 0x00) = 0x11308086u, m.at(kHost, 0xb4) = 0x08u, m.at(kHost, 0xb8) = 0xa0000000u; },
        [](Ctx& c) { bar(c, 0, 0xd8000000u, 32u << 20); }, 0, 0xd8000000u, 32u << 20, Dir::kNone, 0x20000000u, 0,
        {{'c', 0xb8, 4, 0xa0000000u | kTable}, {'c', 0xb0, 4, 0}, {'c', 0x51, 1, 0x02}},
        {{'c', 0xb0, 4, 0}, {'c', 0xb0, 4, 0x80}}, {},
        {{'c', 0x50, 2, 0}, {'c', 0xb0, 4, 0}, {'c', 0xb8, 4, 0xa0000000u}},
        {{0xb8, 0xa0000000u | kTable}}, {{0xb8, 0xa0000000u}}, 0x7654017u, {}});
    // 820: no TLB flush register
    v.push_back({
        "intel 820", find(kIntel, 0x2500),
        [](Model& m) {
            m.at(kHost, 0x00) = 0x25008086u, m.at(kHost, 0xb4) = 0x20u, m.at(kHost, 0xc8) = 0x0000ffffu;
            m.w1c[key(kHost)][0xc8 / 4] = 0x0000ffffu;
        },
        [](Ctx& c) { bar(c, 0, 0xc0000000u, 128u << 20); }, 0, 0xc0000000u, 128u << 20, Dir::kNone, 1ull << 32, 0,
        {{'c', 0xb8, 4, kTable}, {'c', 0xb0, 4, 0}, {'c', 0x51, 1, 0x02}, {'c', 0xc8, 2, 0x1c}}, {}, {},
        {{'c', 0x50, 2, 0}, {'c', 0xb0, 4, 0}, {'c', 0xb8, 4, 0}}, {{0xc8, 0x0000ffe3u}}, {}, 0x7654017u, {}});
    // 860: word APCONT, its own ERRSTS bits
    v.push_back({
        "intel 860", find(kIntel, 0x2531),
        [](Model& m) {
            m.at(kHost, 0x00) = 0x25318086u, m.at(kHost, 0xb4) = 0x3cu, m.at(kHost, 0xc8) = 0x0000ffffu;
            m.w1c[key(kHost)][0xc8 / 4] = 0x0000ffffu;
        },
        [](Ctx& c) { bar(c, 0, 0xf0000000u, 16u << 20); }, 0, 0xf0000000u, 16u << 20, Dir::kNone, 1ull << 32, 0,
        {{'c', 0xb8, 4, kTable}, {'c', 0xb0, 4, 0}, {'c', 0x50, 2, 0x0200}, {'c', 0xc8, 2, 0xf700}},
        {{'c', 0xb0, 4, 0}, {'c', 0xb0, 4, 0x80}}, {},
        {{'c', 0x50, 2, 0}, {'c', 0xb0, 4, 0}, {'c', 0xb8, 4, 0}}, {{0xc8, 0x000008ffu}}, {}, 0x7654017u, {}});
    // The other 8xx hubs: word APCONT 0x50, their ERRSTS
    auto hub = [&](const char* name, uint16_t device, uint8_t apsize, uint32_t mib, uint16_t err, uint8_t bytes, uint16_t errval,
                   uint32_t after) {
        Case k{name, find(kIntel, device),
               [=](Model& m) {
                   m.at(kHost, 0x00) = uint32_t{device} << 16 | 0x8086u, m.at(kHost, 0xb4) = apsize;
                   if (err) m.at(kHost, err & ~3u) = 0xffffu << (err & 3u) * 8u, m.w1c[key(kHost)][err / 4u] = 0xffffu << (err & 3u) * 8u;
               },
               [=](Ctx& c) { bar(c, 0, 0xa0000000u, uint64_t{mib} << 20); }, 0, 0xa0000000u, uint64_t{mib} << 20, Dir::kNone, 1ull << 32, 0, {}, {}, {}, {}, {}, {}, 0, {}};
        k.enable = {{'c', 0xb8, 4, kTable}, {'c', 0xb0, 4, 0}, {'c', 0x50, 2, 0x0200}};
        if (err) k.enable.push_back({'c', err, bytes, errval}), k.after_enable = {{static_cast<uint16_t>(err & ~3u), after}};
        k.flush = {{'c', 0xb0, 4, 0}, {'c', 0xb0, 4, 0x80}};
        k.disable = {{'c', 0x50, 2, 0}, {'c', 0xb0, 4, 0}, {'c', 0xb8, 4, 0}};
        k.pte = 0x7654017u;
        v.push_back(k);
    };
    hub("intel 830M", 0x3575, 0x38, 32, 0x92, 2, 0x1c, 0xffe30000u); // ERRSTS word 0x92
    hub("intel 840", 0x1a21, 0x00, 256, 0xc8, 2, 0xc000, 0x00003fffu);
    hub("intel 850", 0x2530, 0x3e, 8, 0xc8, 2, 0x1c, 0x0000ffe3u);
    hub("intel E7505", 0x2550, 0x3f, 4, 0, 0, 0, 0);
    // ALi M1541: the chipset cache flush of a page; ATTBASE bits 11:4 stay
    auto ali = [](Model& m) { m.at(kHost, 0xbc) = 0x00000358u, m.at(kHost, 0xc0) = 0x000000ffu, m.at(kHost, 0xd0) = 0x00042000u; };
    v.push_back({
        "ali M1541", find(kAli, 0x1541), ali, [](Ctx& c) { bar(c, 0, 0xe0000000u, 64u << 20); }, 0, 0xe0000000u, 64u << 20,
        Dir::kNone, 1ull << 32, 0,
        {{'c', 0xbc, 4, 0x350u | kTable | 8u}, {'c', 0xc0, 4, 0x10}, {'c', 0xc0, 4, 0x10}}, {{'c', 0xc4, 4, 0x13}},
        {{'c', 0xd0, 4, 0x47100}}, {{'c', 0xc4, 4, 0x03}, {'c', 0xbc, 4, 0x358}}, {{0xbc, 0x350u | kTable | 8u}},
        {{0xbc, 0x358u}}, 0x7654000u, {}});
    v.push_back({
        "ali M1647", find(kAli, 0x1647), ali, [](Ctx& c) { bar(c, 0, 0xe0000000u, 64u << 20); }, 0, 0xe0000000u, 64u << 20,
        Dir::kNone, 1ull << 32, 0,
        {{'c', 0xbc, 4, 0x350u | kTable | 8u}, {'c', 0xc0, 4, 0x10}, {'c', 0xc0, 4, 0x10}}, {{'c', 0xc4, 4, 0x13}}, {},
        {{'c', 0xc4, 4, 0x03}, {'c', 0xbc, 4, 0x358}}, {}, {}, 0x7654000u, {}});
    // AMD-761 B0: registers in BAR 1, a directory by bus address; errata 44-46
    auto k7 = [](Model& m) {
        m.at(kHost, 0xac) = 0x00000004u, m.at(kHost, 0xb0) = 0x00120000u;
        m.mmio[0xf0000000u] = 0x00030000u; // GART enable word 2 holds bits 0-1
    };
    v.push_back({
        "amd-k7 761 B0", find(kAmdK7, 0x700e), k7,
        [](Ctx& c) {
            bar(c, 0, 0xe0000000u, 128u << 20), bar(c, 1, 0xf0000000u, 4096);
            c.rev = 0x10;
        },
        0, 0xe0000000u, 128u << 20, Dir::kMemAbsolute, 1ull << 32, kErrFastWrite | kErrSideBand | kErr1x,
        {{'m', 4, 4, kTable}, {'c', 0xb0, 1, 0x80}, {'c', 0xb2, 1, 0}, {'m', 2, 2, 7}, {'c', 0xac, 4, 5}, {'m', 0xc, 4, 1}},
        {{'m', 0xc, 4, 1}}, {}, {{'m', 2, 2, 3}, {'c', 0xac, 4, 4}}, {{0xac, 5}, {0xb0, 0x00000080u}}, {{0xac, 4}}, 0x7654001u, {}});
    // Irongate with an nVidia card: 1x only (erratum 20)
    v.push_back({
        "amd-k7 Irongate+nVidia", find(kAmdK7, 0x7006), k7,
        [](Ctx& c) {
            bar(c, 0, 0xe0000000u, 128u << 20), bar(c, 1, 0xf0000000u, 4096);
            c.rev = 0x25, c.display_vendor = 0x10de;
        },
        0, 0xe0000000u, 128u << 20, Dir::kMemAbsolute, 1ull << 32, kErr1x,
        {{'m', 4, 4, kTable}, {'c', 0xb0, 1, 0x80}, {'c', 0xb2, 1, 0}, {'m', 2, 2, 7}, {'c', 0xac, 4, 5}, {'m', 0xc, 4, 1}},
        {{'m', 0xc, 4, 1}}, {}, {{'m', 2, 2, 3}, {'c', 0xac, 4, 4}}, {}, {}, 0x7654001u, {}});
    auto base = [](const char* name, const Chipset* row, uint64_t aper, uint32_t mib) {
        Case k{};
        k.name = name, k.row = row, k.aper_bus = aper, k.aper_size = uint64_t{mib} << 20;
        k.fill = [aper, mib](Ctx& c) { bar(c, 0, aper, uint64_t{mib} << 20); };
        return k;
    };
    // the AGP command of an AGP 2.0 bridge (cap 0xa0) and of an AGP 3.0 one in 3.0 mode: bridge, then card
    const std::vector<W> cmd2{{'c', 0xa8, 4, kCmd}, {'c', 0x68, 4, kCmd}};
    // VIA AGP 2.0: byte APSIZE, GARTCTRL, ATTBASE with its low bits; disable writes the size again
    {
        Case k = base("via MVP3", find(kVia, 0x0598), 0xe0000000u, 32);
        k.setup = [](Model& m) { m.at(kHost, 0xa0) = 0x00200002u, m.at(kHost, 0x84) = 224u; };
        k.enable = {{'c', 0x84, 1, 224}, {'c', 0x80, 4, 0xf}, {'c', 0x88, 4, kTable | 3u}};
        k.flush = {{'c', 0x80, 4, 0x8f}, {'c', 0x80, 4, 0x0f}};
        k.disable = {{'c', 0x84, 1, 224}};
        k.pte = kBoundPage;
        v.push_back(k);
    }
    // VIA AGP 3.0 register set: an AGP 3.0 bridge out of 2.0 mode, and a KT400 with a KT266 ID
    auto via3 = [&](const char* name, uint16_t device, uint32_t hdr, uint16_t subsys) {
        Case k = base(name, find(kVia, device), 0xd0000000u, 32);
        k.setup = [hdr](Model& m) { m.at(kHost, 0xa0) = hdr, m.at(kHost, 0x94) = 0x0f38u, m.at(kHost, 0xfc) = 0x01000000u; };
        k.fill = [subsys](Ctx& c) { bar(c, 0, 0xd0000000u, 32u << 20), c.subsys_device = subsys; };
        k.enable = {{'c', 0x98, 4, kTable}, {'c', 0x90, 4, 0x180}};
        k.flush = {{'c', 0x90, 4, 0x100}, {'c', 0x90, 4, 0x180}};
        k.pte = kBoundPage;
        v.push_back(k);
    };
    via3("via KT400 AGP 3.0", 0x3189, 0x00300002u, 0);
    via3("via KT266 as KT400", 0x3099, 0x00200002u, 0x3189);
    // SiS: byte APSIZE matched without bit 2, the 648/746 wait 10 ms after the bridge's command
    auto sis2 = [&](const char* name, uint16_t device, bool delayed) {
        Case k = base(name, find(kSis, device), 0xe8000000u, 32);
        k.setup = [](Model& m) { m.at(kHost, 0xa0) = 0x00200002u, m.at(kHost, 0x94) = 0x37u; };
        k.enable = {{'c', 0x97, 1, 5}, {'c', 0x90, 4, kTable}, {'c', 0x94, 1, 51}};
        k.flush = {{'c', 0x98, 1, 2}};
        k.disable = {{'c', 0x94, 1, 48}};
        k.pte = kBoundPage;
        k.command = cmd2;
        if (delayed) k.command.insert(k.command.begin() + 1, W{'d', 10000, 0, 0});
        v.push_back(k);
    };
    sis2("sis 735", 0x0735, false);
    sis2("sis 648", 0x0648, true);
    // SiS AGP 3.5: the registers of the AGP 3.0 capability
    auto sis3 = [&](const char* name, uint16_t device, bool delayed) {
        Case k = base(name, find(kSis, device), 0xe0000000u, 64);
        k.setup = [](Model& m) {
            m.at(kHost, 0xa0) = 0x00350002u, m.at(kHost, 0xa4) = 0x1f004e1bu, m.at(kHost, 0xb0) = 0x00000000u, m.at(kHost, 0xb4) = 0x0f30u;
        };
        k.enable = {{'c', 0xb4, 2, 0xf30}, {'c', 0xb8, 4, kTable}, {'c', 0xb0, 4, 0x180}};
        k.flush = {{'c', 0xb0, 4, 0x100}, {'c', 0xb0, 4, 0x180}};
        k.disable = {{'c', 0xb0, 4, 0x080}};
        k.pte = kBoundPage;
        k.command = cmd2;
        if (delayed) k.command.insert(k.command.begin() + 1, W{'d', 10000, 0, 0});
        v.push_back(k);
    };
    sis3("sis 655 AGP 3.5", 0x0655, false);
    sis3("sis 746 AGP 3.5", 0x0746, true);
    // ATI IGP: size and mode in config space, the rest in BAR 1; a directory by bus address
    auto ati = [&](const char* name, uint16_t device, uint16_t apsize, uint16_t mode) {
        Case k = base(name, find(kAti, device), 0xe0000000u, 128);
        k.setup = [apsize](Model& m) { m.at(kHost, apsize) = 0x4u, m.at(kHost, 0x04) = 0x00000006u; };
        k.fill = [](Ctx& c) { bar(c, 0, 0xe0000000u, 128u << 20), bar(c, 1, 0xf0000000u, 4096); };
        k.dir = Dir::kMemAbsolute;
        k.enable = {{'c', apsize, 4, 5}, {'c', mode, 4, 0x20000}, {'m', 0, 4, 0x60000}, {'c', 0x04, 4, 0x4006}, {'m', 4, 4, kTable}};
        k.flush = {{'m', 0xc, 4, 1}};
        k.disable = {{'c', apsize, 4, 4}};
        k.pte = 0x7654001u;
        v.push_back(k);
    };
    ati("ati IGP340", 0xcab2, 0xac, 0xb0);
    ati("ati IGP9100", 0x5830, 0xf8, 0xfc);
    // Efficeon: the leaves in on-chip slots, NBXCFG, the high byte of ERRSTS
    {
        Case k = base("efficeon", find(kEfficeon, 0x0060), 0xe0000000u, 32);
        k.setup = [](Model& m) { m.at(kHost, 0xb4) = 56u, m.at(kHost, 0x50) = 0x00000400u; };
        k.dir = Dir::kOnChip;
        k.enable = {{'c', 0xb8, 4, kTable | 0x100u}, {'c', 0xb0, 4, 0x2280}, {'c', 0x50, 2, 0x0a00}, {'c', 0x92, 1, 7}};
        k.flush = {{'c', 0xb0, 4, 0x2200}, {'c', 0xb0, 4, 0x2280}};
        k.disable = {{'c', 0x50, 2, 0x0800}};
        for (uint32_t i = 0; i < 64; ++i) k.disable.push_back({'c', 0xb8, 4, i});
        k.pte = 0x7654001u;
        v.push_back(k);
    }
    // nForce/nForce2: 32 MiB in the upper half of a 64 KiB directory, the bridge windows, the write-back cache
    auto nforce = [&](const char* name, uint16_t device, uint32_t wbc) {
        Case k = base(name, find(kNvidia, device), 0xe2000000u, 32);
        k.setup = [device, wbc](Model& m) {
            m.at(kHost, 0x00) = uint32_t{device} << 16 | 0x10deu, m.at(kHost, 0x80) = 0x0000000fu;
            m.at({0, 0, 1}, 0) = 0x01eb10deu, m.at({0, 0, 2}, 0) = 0x01ee10deu, m.at({0, 30, 0}, 0) = 0x01e810deu;
            m.msr.resize(2);
            m.on_cfg_write = [&m, wbc](Bdf d, uint16_t reg) {
                if (d.func == 1 && reg == 0xf0) m.at(d, 0xf0) &= ~wbc; // the cache is written back at once
            };
        };
        k.enable = {{'c', 0xd8, 4, 0xe2000000u}, {'c', 0xdc, 4, 0xe3ffffffu}, {'c', 0x50, 4, 0xe2000000u}, {'c', 0x54, 4, 0xe3ffffffu}};
        for (uint32_t i = 0; i < 8; ++i) k.enable.push_back({'c', static_cast<uint32_t>(0xe0 + 4 * i), 4, kTable | 1u});
        k.enable.push_back({'c', 0xd0, 4, 0x11}), k.enable.push_back({'c', 0x80, 4, 0x10f});
        k.flush = {{'c', 0xf0, 4, wbc}};
        k.disable = {{'c', 0x80, 4, 0x0f}, {'c', 0xd0, 4, 0}};
        k.pte = 0x7654001u;
        v.push_back(k);
    };
    nforce("nvidia nForce", 0x01a4, 0x00010000u);
    nforce("nvidia nForce2", 0x01e0, 0x80000000u);
    // ServerWorks: aperture size from the BAR, registers in the next BAR, AGP on function 1, a relative directory
    {
        Case k = base("serverworks HE", find(kServerWorks, 0x0008), 0xe0000000u, 64);
        k.setup = [](Model& m) {
            m.at(kHost, 0x10) = 0xe0000008u;
            const Bdf f1{0, 0, 1};
            m.at(f1, 0x00) = 0x00091166u, m.at(f1, 0x04) = 0x00100000u, m.at(f1, 0x34) = 0xa0u, m.at(f1, 0xa0) = 0x00200002u;
            m.mmio[0xf0000004u] = 0x00000003u;
            m.on_mmio_write = [&m](uint32_t off, uint32_t) {
                if (off == 0x14 || off == 0x0c) m.mmio[0xf0000000u + off] = 0; // flushes finish at once
            };
        };
        k.fill = [](Ctx& c) { bar(c, 0, 0xe0000000u, 64u << 20), bar(c, 1, 0xf0000000u, 4096); };
        k.dir = Dir::kMemRelative;
        k.enable = {{'m', 2, 1, 0xa}, {'m', 4, 4, kTable}, {'m', 4, 2, 4}, {'c', 0x60, 1, 1}, {'m', 0x14, 1, 1}, {'m', 0x0c, 4, 1},
                    {'c', 0x4b, 1, 0}, {'c', 0x68, 1, 0x40}};
        k.flush = {{'m', 0x14, 1, 1}, {'m', 0x0c, 4, 1}};
        k.pte = 0x7654001u;
        v.push_back(k);
    }
    // K8: the northbridge's aperture of every node (here two), the table at bits 39:12 in 31:4, the flush of each node
    {
        Case k = base("amd64 8151, aperture of the northbridges", find(kAmd64, 0x7454), 0xe0000000u, 128);
        k.setup = [](Model& m) {
            m.at(kHost, 0xa0) = 0x00300002u, m.at(kHost, 0xb4) = 0x0f30u; // the bridge's 64 MiB: the larger northbridge's stays
            k8_nodes(m, 2, 0x4u, 0x70u);
        };
        k.table_reach = 1ull << 40;
        for (int n = 0; n < 2; ++n) k.enable.insert(k.enable.end(), {{'c', 0x94, 4, 0x70}, {'c', 0x98, 4, 0x12300}, {'c', 0x90, 4, 0x45}});
        k.flush = {{'c', 0x9c, 4, 1}, {'c', 0x9c, 4, 1}};
        k.enable.insert(k.enable.end(), k.flush.begin(), k.flush.end());
        k.disable = {{'c', 0x90, 4, 0x44}, {'c', 0x90, 4, 0x44}};
        k.pte = 0x7654003u;
        v.push_back(k);
    }
    // K8 with an nForce3 and no aperture in the northbridge: the bridge's, copied into the nForce3's registers
    {
        Case k = base("amd64 nForce3, aperture of the bridge", find(kAmd64, 0x00d1), 0xd0000000u, 128);
        k.setup = [](Model& m) {
            m.at(kHost, 0x10) = 0xd0000008u, m.at(kHost, 0xa0) = 0x00300002u, m.at(kHost, 0xb4) = 0x0f20u;
            m.at({0, 11, 0}, 0) = 0x00e210deu, m.at({0, 11, 0}, 0xa8) = 0x5u;
            k8_nodes(m, 1, 0, 0);
        };
        k.fill = [](Ctx& c) { bar(c, 0, 0xd0000000u, 128u << 20); };
        k.table_reach = 1ull << 40;
        k.enable = {{'c', 0x10, 4, 0xd0000008u}, {'c', 0xa8, 4, 0xc},       {'c', 0x50, 4, 0xd0000000u}, {'c', 0x54, 4, 0xd7ffffffu},
                    {'c', 0xd8, 4, 0xd0000000u}, {'c', 0xdc, 4, 0xd7ffffffu}, {'c', 0x94, 4, 0x68},        {'c', 0x98, 4, 0x12300},
                    {'c', 0x90, 4, 0x45},        {'c', 0x9c, 4, 1}};
        k.flush = {{'c', 0x9c, 4, 1}};
        k.disable = {{'c', 0x90, 4, 0x44}};
        k.pte = 0x7654003u;
        v.push_back(k);
    }
    // K8 with a ULi bridge: the northbridge's aperture copied into its BAR and the partner at device 0 (here itself)
    {
        Case k = base("amd64 ULi, aperture copies", find(kAmd64, 0x1689), 0xe0000000u, 64);
        k.setup = [](Model& m) {
            m.at(kHost, 0x00) = 0x168910b9u, m.at(kHost, 0x10) = 0x00000008u, m.at(kHost, 0xa0) = 0x00300002u, m.at(kHost, 0xb4) = 0xffffu;
            k8_nodes(m, 1, 0x2u, 0x70u);
        };
        k.table_reach = 1ull << 40;
        k.enable = {{'c', 0x10, 4, 0xe0000008u}, {'c', 0x50, 4, 0xe0000000u}, {'c', 0x54, 4, 0xe3ffffffu}, {'c', 0x94, 4, 0x70},
                    {'c', 0x98, 4, 0x12300},     {'c', 0x90, 4, 0x43},        {'c', 0x9c, 4, 1}};
        k.flush = {{'c', 0x9c, 4, 1}};
        k.disable = {{'c', 0x90, 4, 0x42}};
        k.pte = 0x7654003u;
        v.push_back(k);
    }
    // UniNorth/U3: a table at bus address 0 the CPU does not see, flushes with the 2x reset up to revision 3.0, the
    // bridge's command between two of them
    auto uni = [&](const char* name, uint16_t device, const char* node, uint32_t rev, uint32_t ctl, bool reset) {
        Case k = base(name, find(kUniNorth, device), 0, 256);
        k.fill = nullptr;
        k.setup = [node, rev](Model& m) { m.at(kHost, 0xa0) = 0x00200002u, m.revs[node] = rev; };
        const bool u3 = ctl & 0x80000u;
        k.table_reach = u3 ? 1ull << 36 : 1ull << 32;
        std::vector<W> fr{{'c', 0x94, 4, ctl | 1u}, {'c', 0x94, 4, ctl}};
        if (reset) fr.insert(fr.end(), {{'c', 0x94, 4, ctl | 0x10000u}, {'c', 0x94, 4, ctl}});
        k.enable = {{'c', 0x8c, 4, kTable | 64u}, {'c', 0x90, 4, 0}};
        if (u3) k.enable.push_back({'c', 0xa4, 4, kScratch >> 12});
        k.enable.insert(k.enable.end(), fr.begin(), fr.end());
        k.flush = {{'c', 0x94, 4, ctl | 1u}, {'c', 0x94, 4, ctl}};
        k.disable = {{'c', 0x94, 4, ctl | 1u}, {'c', 0x94, 4, 0}};
        if (reset) k.disable.insert(k.disable.end(), {{'c', 0x94, 4, 0x10000u}, {'c', 0x94, 4, 0}});
        k.errata = kErrFastWrite;
        k.pte = u3 ? 0x80007654u : 0x7654001u;
        k.command = fr;
        k.command.insert(k.command.end(), {{'c', 0xa8, 4, kCmd}, {'c', 0x68, 4, kCmd}});
        k.command.insert(k.command.end(), fr.begin(), fr.end());
        v.push_back(k);
    };
    uni("uninorth 2", 0x0034, "uni-n", 0x24, 0x100, true);
    uni("u3", 0x004b, "u3", 0x70, 0x80100, true); // device-rev 0x70: revision 0x30
    uni("u3h", 0x0059, "u3", 0x35, 0x80100, false);
    return v;
}

// Every entry of every family has a case of its ops and parameters, and each case fails with all the others
void entries() {
    const Family* fams[] = {&kIntel, &kAli, &kAmdK7, &kSis, &kVia, &kAmd64, &kUniNorth, &kAti, &kEfficeon, &kNvidia, &kServerWorks};
    const std::vector<Case> all = cases();
    for (const Case& k : all) check(k.row && run(k, *k.row, true), std::string(k.name) + " on its own entry");
    for (const Family* f : fams)
        for (uint32_t i = 0; i < f->n; ++i) {
            const Chipset& r = f->rows[i];
            bool covered = false;
            for (const Case& k : all) covered = covered || (k.row->ops == r.ops && k.row->param == r.param);
            check(covered, std::string(f->name) + " " + r.name + " has a case of its ops");
            check(r.ops && r.ops->probe && r.ops->enable && r.ops->flush && r.ops->disable && r.ops->pte, std::string(r.name) + " ops complete");
            check(r.flags & (kBehindPort | kSameBus | kPeerRoot), std::string(r.name) + " says where the display device sits");
            for (const Family* f2 : fams)
                for (uint32_t j = 0; j < f2->n; ++j)
                    if ((f2 != f || j != i) && f2->rows[j].vendor == r.vendor && f2->rows[j].device == r.device)
                        check(false, std::string(r.name) + " listed twice");
        }
    for (const Case& k : all)
        for (const Family* f : fams)
            for (uint32_t i = 0; i < f->n; ++i) {
                const Chipset& r = f->rows[i];
                if (r.ops == k.row->ops && r.param == k.row->param) continue;
                check(!run(k, r, false), std::string(k.name) + " fails with the ops of " + f->name + " " + r.name);
            }
}

// A bus without narrow writes: the RMW keeps the other W1C status bits
void rmw() {
    const Case k = cases()[0];
    Model m;
    g = &m;
    k.setup(m);
    m.narrow = false;
    Ctx c;
    c.hw = &kHw, c.row = k.row, c.ops = k.row->ops, c.dev = kHost;
    k.fill(c);
    check(c.ops->probe(c) == 0, "rmw probe");
    const uint64_t leaves[1] = {kTable};
    c.ops->enable(c, Tables{kTable, leaves, 1, kScratch});
    check(m.at(kHost, 0x90) == 0x00002011u, "rmw: ERRSTS low byte kept, high byte cleared");
    check(m.at(kHost, 0x50) == 0xffff0203u, "rmw: NBXCFG");
    check(narrow_dword(0x12345678u, 0x52, 0xabcd, 0xffff, 0) == 0xabcd5678u, "narrow_dword word");
    check(narrow_dword(0xffffffffu, 0x91, 0x00, 0xff, 0x00ff0000u) == 0xff0000ffu, "narrow_dword w1c");
}

void negotiation() {
    struct N {
        uint32_t bridge, dev, allowed, want;
        bool mode3;
        uint32_t errata;
    };
    const N ns[] = {
        {0x1f000207, 0x07000203, 0, 0x07000202, false, 0},     // 4x bridge, 2x card
        {0x1f000207, 0x07000213, 0, 0x07000202, false, 0},     // FW only on the card
        {0x1f000217, 0x07000213, 0, 0x07000212, false, 0},     // FW at 2x
        {0x1f000204, 0x07000203, 0, 0x07000202, false, 0},     // bridge reports only 4x
        {0x1f000207, 0x07000207, 1, 0x07000001, false, 0},     // caller allows 1x without SBA
        {0x1f000204, 0x07000200, 0, 0, false, 0},              // no common rate
        {0x1f000217, 0x07000217, 0, 0x07000201, false, kErr1x}, // 1x: no fast writes
        {0x1f000217, 0x07000217, 0, 0x07000014, false, kErrSideBand},
        {0x1f000217, 0x07000217, 0, 0x07000204, false, kErrFastWrite},
        {0x1f004e1b, 0x07006a1b, 0, 0x07006a12, true, 0},      // AGP 3.0: 8x, larger ARQSZ, shorter CAL
        {0x1f004e1b, 0x07006a1b, 1, 0x07006a01, true, 0},      // only 4x allowed, SBA stays
        {0x1f004e19, 0x07006a1a, 0, 0, true, 0},               // 4x bridge, 8x card
    };
    for (const N& n : ns) {
        const uint32_t got = negotiate(n.bridge, n.dev, n.allowed, n.mode3, n.errata);
        char b[96];
        std::snprintf(b, sizeof b, "negotiate %08x %08x %x: %08x want %08x", n.bridge, n.dev, n.allowed, got, n.want);
        check(got == n.want, b);
    }
    // An AGP 3.0 bridge in 2.0 mode: calibration off first, then bridge, then device
    Model m;
    g = &m;
    const Bdf card{1, 0, 0};
    m.at(kHost, 0xa0) = 0x00300002u, m.at(kHost, 0xa4) = 0x1f000a17u, m.at(kHost, 0xb0) = 0x00000c00u;
    Ctx c;
    c.hw = &kHw, c.row = find(kIntel, 0x2570), c.ops = c.row->ops, c.dev = c.agp = kHost, c.cap = 0xa0;
    read_version(c);
    check(c.major == 3 && c.minor == 0 && !c.mode3, "read_version AGP 3.0 in 2.0 mode");
    write_command(c, card, 0x60, 0x07000d12u);
    const std::vector<W> want{{'c', 0xb0, 4, 0x00000e00u}, {'c', 0xa8, 4, 0x07000112u}, {'c', 0x68, 4, 0x07000112u}};
    check(m.log == want, "write_command order" + str(m.log));
}

// Free entries and unused directory entries at the scratch pages; teardown leaves no directory entry valid
void table() {
    const Ops& k7 = *find(kAmdK7, 0x700e)->ops;
    const Ops& in = *find(kIntel, 0x7190)->ops;
    constexpr uint32_t kEntries = 2560; // 10 MiB: three leaves, the last one partly
    std::vector<std::vector<uint32_t>> leaf(3, std::vector<uint32_t>(kLeafEntries, 0xdeadbeefu));
    std::vector<uint32_t*> lp{leaf[0].data(), leaf[1].data(), leaf[2].data()};
    std::vector<uint32_t> tags(kEntries, 99), dir(kLeafEntries, 0xdeadbeefu), scratch_leaf(kLeafEntries, 0xdeadbeefu);
    const uint64_t leaf_pa[3] = {0x100000, 0x101000, 0x102000};
    Table t;
    t.init(&k7, lp.data(), kEntries, 0, kEntries, tags.data(), kScratch);
    bool all = true;
    for (uint32_t i = 0; i < kEntries; ++i) all = all && t.raw(i) == (kScratch | 1u) && !t.tag(i);
    check(all, "table: every entry at the scratch page, untagged");
    t.init_dir(dir.data(), Dir::kMemAbsolute, 0x380, leaf_pa, 3, scratch_leaf.data(), 0x200000);
    all = true;
    for (uint32_t i = 0; i < kLeafEntries; ++i) {
        const uint32_t want = i >= 0x380 && i < 0x383 ? static_cast<uint32_t>(leaf_pa[i - 0x380]) | 1u : 0x200001u;
        all = all && dir[i] == want && scratch_leaf[i] == (kScratch | 1u);
    }
    check(all, "table: directory lists the leaves, the rest the scratch leaf of free entries");
    check(t.in_range(0, kEntries) && !t.in_range(kEntries, 1) && !t.in_range(kEntries - 1, 2) && !t.in_range(0, 0) &&
              !t.in_range(1, 0xffffffffu),
          "table: ranges");
    t.bind(1020, 8, 7, [](uint32_t i) { return 0x40000000ull + i * kPage; });
    check(t.entry(1020) == 0x40000001u && t.entry(1027) == 0x40007001u && t.tag(1024) == 7 && t.raw(1028) == (kScratch | 1u),
          "table: bind across a leaf");
    std::vector<std::pair<uint32_t*, uint32_t>> parts;
    t.pieces(1020, 8, [&](uint32_t* p, uint32_t n) { parts.push_back({p, n}); });
    check(parts.size() == 2 && parts[0].first == &leaf[0][1020] && parts[0].second == 4 && parts[1].first == &leaf[1][0] &&
              parts[1].second == 4,
          "table: pieces per leaf");
    check(!t.unbound(1019, 2) && t.unbound(1028, 4), "table: unbound");
    t.bind(1028, 2, 8, [](uint32_t i) { return 0x50000000ull + i * kPage; });
    t.clear(1022, 8);
    check(t.entry(1021) == 0x40001001u && t.entry(1022) == (kScratch | 1u) && t.entry(1029) == (kScratch | 1u) && t.tag(1029) == 8,
          "table: clear points at scratch, tags stay");
    std::vector<std::pair<uint32_t, uint32_t>> dropped;
    t.untag(1022, 8, [&](uint32_t tag, uint32_t n) { dropped.push_back({tag, n}); });
    check(dropped == std::vector<std::pair<uint32_t, uint32_t>>{{7, 6}, {8, 2}} && t.tag(1021) == 7 && !t.tag(1029), "table: untag runs");
    t.teardown_dir();
    all = true;
    for (uint32_t v : dir) all = all && !v;
    check(all, "table: teardown leaves no directory entry valid");
    // one level with the aperture inside a bigger table: entries around it free as well
    std::vector<uint32_t> one(2048, 0);
    uint32_t* onep[2] = {one.data(), one.data() + kLeafEntries}; // one block in leaf steps
    std::vector<uint32_t> tags1(1024);
    Table u;
    u.init(&in, onep, 2048, 512, 1024, tags1.data(), kScratch);
    u.bind(0, 1, 3, [](uint32_t) { return kBoundPage; });
    check(one[511] == (kScratch | 0x17u) && one[512] == 0x7654017u && one[1536] == (kScratch | 0x17u), "table: first and around");
    u.teardown_dir(); // one level: nothing to tear down
    // big-endian entries as UniNorth's U3 reads them
    Ops be = in;
    be.order = Order::kBig;
    std::vector<uint32_t> bl(1024);
    uint32_t* blp = bl.data();
    Table b;
    b.init(&be, &blp, 1024, 0, 1024, tags1.data(), kScratch);
    check(bl[0] == __builtin_bswap32(kScratch | 0x17u) && b.entry(0) == (kScratch | 0x17u), "table: big-endian entries");
}

// nForce: each CPU's IORR and SYSCFG saved before the first write, the same aperture IORR on every CPU, all back on
// unclaim; a CPU that refuses a write puts every CPU back and refuses the enable
void nforce_iorr() {
    const Chipset& row = *find(kNvidia, 0x01e0);
    static constexpr uint32_t kSys = 0xc0010010u, kB1 = 0xc0010018u, kM1 = 0xc0010019u, kB0 = 0xc0010016u, kM0 = 0xc0010017u;
    auto setup = [](Model& m) {
        m.at(kHost, 0x00) = 0x01e010deu, m.at(kHost, 0x80) = 0x0000000fu;
        m.at({0, 0, 1}, 0) = 0x01eb10deu, m.at({0, 0, 2}, 0) = 0x01ee10deu, m.at({0, 30, 0}, 0) = 0x01e810deu;
        m.msr.resize(2);
        for (uint32_t k = 0; k < 2; ++k) {
            m.msr[k][kSys] = 0x00060601u + k, m.msr[k][kB0] = 0xd0000018u, m.msr[k][kM0] = 0xff0000800ull; // IORR 0 in use
            m.msr[k][kB1] = 0x100u + k, m.msr[k][kM1] = 0x200u + k;
        }
    };
    for (int fail = -1; fail < 3; ++fail) {
        Model m;
        g = &m;
        setup(m);
        const auto before = m.msr;
        if (fail >= 0) m.fail_cpu = 1, m.fail_msr = fail == 0 ? kB1 : fail == 1 ? kM1 : kSys;
        Ctx c;
        c.hw = &kHw, c.row = &row, c.ops = row.ops, c.dev = kHost, c.agp = kHost, c.cap = 0xa0;
        bar(c, 0, 0xe2000000u, 32u << 20);
        const std::string at = fail < 0 ? "nforce iorr" : "nforce iorr, CPU 1 refuses write " + std::to_string(fail);
        check(c.ops->probe(c) == 0, at + ": probe");
        const int32_t rc = c.ops->claim(c);
        if (fail >= 0) {
            check(rc == abi::kErrIo && m.msr == before, at + ": refused, every CPU as before");
        } else {
            bool same = rc == 0;
            for (uint32_t k = 0; k < 2; ++k)
                same = same && m.msr[k][kB1] == 0xe2000018u && m.msr[k][kM1] == 0xffe000800ull &&
                       m.msr[k][kSys] == (before[k].at(kSys) | 0x00100000u) && m.msr[k][kB0] == before[k].at(kB0);
            check(same, at + ": IORR 1 (the free one) and MtrrVarDramEn on both CPUs, IORR 0 untouched");
            c.ops->disable(c);
            c.ops->unclaim(c);
            check(m.msr == before, at + ": each CPU's own values back");
        }
        if (c.saved) m_release(c.saved, c.saved_bytes);
    }
    // No free IORR: busy before any write
    Model m;
    g = &m;
    setup(m);
    for (uint32_t k = 0; k < 2; ++k) m.msr[k][kM1] = 0x800u;
    Ctx c;
    c.hw = &kHw, c.row = &row, c.ops = row.ops, c.dev = kHost, c.agp = kHost;
    bar(c, 0, 0xe2000000u, 32u << 20);
    check(c.ops->probe(c) == abi::kErrBusy, "nforce iorr: none free");
    Hw no_msr = kHw;
    no_msr.msr = nullptr;
    c = Ctx{};
    c.hw = &no_msr, c.row = &row, c.ops = row.ops, c.dev = kHost, c.agp = kHost;
    bar(c, 0, 0xe2000000u, 32u << 20);
    check(c.ops->probe(c) == abi::kErrNotImpl, "nforce iorr: no kernel MSR access, no GART");
}

// K8: a GART already on is refused (never shared with an IOMMU), every node gets the same table, unclaim puts each
// node's own registers back, a flush that never finishes ends
void k8() {
    const Chipset& row = *find(kAmd64, 0x7454);
    auto ctx = [&](Ctx& c) {
        c.hw = &kHw, c.row = &row, c.ops = row.ops, c.dev = kHost, c.agp = kHost, c.cap = 0xa0;
        bar(c, 0, 0xe0000000u, 64u << 20);
    };
    auto setup = [](Model& m, uint32_t nodes) {
        m.at(kHost, 0xa0) = 0x00300002u, m.at(kHost, 0xb4) = 0xffffu;
        k8_nodes(m, nodes, 0x4u, 0x70u);
        for (uint32_t i = 0; i < nodes; ++i) m.at({0, static_cast<uint8_t>(0x18 + i), 3}, 0x98) = 0x100u * (i + 1);
    };
    Model m;
    g = &m;
    setup(m, 3);
    m.at({0, 0x1a, 3}, 0x90) |= 1u;
    Ctx c;
    ctx(c);
    check(row.ops->probe(c) == abi::kErrBusy, "amd64: a GART already translating on any node is refused");
    m = Model{};
    setup(m, 0);
    c = Ctx{}, ctx(c);
    check(row.ops->probe(c) == abi::kErrNoEnt, "amd64: no northbridge, no GART");
    m = Model{};
    setup(m, 3);
    m.at({0, 0x19, 3}, 0x90) = 0x30u, m.at({0, 0x19, 3}, 0x94) = 0x60u; // another size and base, I/O and CPU accesses off
    const auto before = m.cfg;
    c = Ctx{}, ctx(c);
    check(row.ops->probe(c) == 0 && c.geo.aper_bus == 0xe0000000u && c.geo.aper_size == 128u << 20, "amd64: node 0's aperture");
    check(row.ops->claim(c) == 0, "amd64: claim");
    check(row.ops->pte(0x1234567000ull) == 0x34567123u, "amd64: entry bits 39:32 in 11:4");
    const uint64_t leaves[1] = {kTable};
    row.ops->enable(c, Tables{kTable, leaves, 1, kScratch});
    bool same = true;
    for (uint8_t i = 0; i < 3; ++i) {
        const Bdf n{0, static_cast<uint8_t>(0x18 + i), 3};
        same = same && m.at(n, 0x90) == 0x45u && m.at(n, 0x94) == 0x70u && m.at(n, 0x98) == 0x12300u;
    }
    check(same, "amd64: every node the same aperture, table and translation");
    row.ops->disable(c);
    row.ops->unclaim(c);
    check(m.cfg == before, "amd64: each node's registers back after disable");
    m.on_cfg_write = nullptr; // the flush never finishes
    m.log.clear();
    row.ops->flush(c);
    check(m.log.size() > 3 && m.log.size() < 400000, "amd64: a flush that never finishes ends");
    m_release(c.saved, c.saved_bytes);
    // nForce3 with an aperture its registers cannot hold
    m = Model{};
    setup(m, 1);
    m.at({0, 0x18, 3}, 0x90) = 0xcu; // 2 GiB
    m.at({0, 0x18, 3}, 0x94) = 0x40u;
    m.at({0, 11, 0}, 0) = 0x00e210deu;
    const Chipset& nf = *find(kAmd64, 0x00d1);
    c = Ctx{};
    c.hw = &kHw, c.row = &nf, c.ops = nf.ops, c.dev = kHost, c.agp = kHost, c.cap = 0xa0;
    check(nf.ops->probe(c) == abi::kErrNoEnt, "amd64: nForce3 without a size for the aperture");
}

// UniNorth commands: no 4x on revision 0x21, request depth 7 on U3 1.0-2.3; revision 0 without a device tree
void uninorth() {
    auto cmd = [](uint16_t device, const char* node, uint32_t rev, uint32_t hdr, uint32_t* got_rev) {
        Model m;
        g = &m;
        m.at(kHost, 0xa0) = hdr;
        if (node) m.revs[node] = rev;
        const Chipset& row = *find(kUniNorth, device);
        Ctx c;
        c.hw = &kHw, c.row = &row, c.ops = row.ops, c.dev = kHost, c.agp = kHost, c.cap = 0xa0;
        check(row.ops->probe(c) == 0, "uninorth: probe");
        *got_rev = *reinterpret_cast<const uint32_t*>(&c.st);
        return command(c, 0x1f000207u, 0x1f000207u, 0);
    };
    uint32_t rev = 0;
    check((cmd(0x0034, "uni-n", 0x21, 0x00200002u, &rev) & 7u) == 2u, "uninorth: no 4x on revision 0x21");
    check((cmd(0x0034, "uni-n", 0x24, 0x00200002u, &rev) & 7u) == 4u, "uninorth: 4x on revision 0x24");
    check(cmd(0x004b, "u3", 0x31, 0x00300002u, &rev) >> kRqShift == 7u, "uninorth: request depth 7 on U3 2.1");
    check(cmd(0x0059, "u3", 0x35, 0x00300002u, &rev) >> kRqShift == 0x1fu, "uninorth: request depth kept on U3H");
    check((cmd(0x0034, nullptr, 0, 0x00200002u, &rev) & 7u) == 4u && rev == 0, "uninorth: unknown revision: 0 as in Linux");
    cmd(0x0034, "u3", 0x35, 0x00200002u, &rev);
    check(rev == 0, "uninorth: the revision of the uni-n node, not the u3's");
}

// Revoke on a chipset that keeps translating: before its tables are kept, every entry at the scratch page and flushed,
// then every reference dropped; the directory still lists only leaves of scratch entries
void sealed_tables() {
    const Ops& sw = *find(kServerWorks, 0x0008)->ops;
    check(sw.keeps_translation, "sealed: ServerWorks keeps translating");
    constexpr uint32_t kEntries = 2048;
    std::vector<std::vector<uint32_t>> leaf(2, std::vector<uint32_t>(kLeafEntries));
    std::vector<uint32_t*> lp{leaf[0].data(), leaf[1].data()};
    std::vector<uint32_t> tags(kEntries), dir(kLeafEntries), scratch_leaf(kLeafEntries);
    const uint64_t leaf_pa[2] = {0x100000, 0x101000};
    Table t;
    t.init(&sw, lp.data(), kEntries, 0, kEntries, tags.data(), kScratch);
    t.init_dir(dir.data(), Dir::kMemRelative, 0, leaf_pa, 2, scratch_leaf.data(), 0x200000);
    t.bind(10, 5, 7, [](uint32_t i) { return 0x40000000ull + i * kPage; });
    t.bind(1020, 9, 8, [](uint32_t i) { return 0x50000000ull + i * kPage; });
    const uint32_t free = sw.pte(kScratch);
    bool left_named = false, flushed_clean = false, dropped_early = false, flushed = false;
    uint32_t refs = 0;
    t.unbind(0, t.count(), [&](uint32_t, uint32_t) { left_named = t.entry(10) == sw.pte(0x40000000u); },
             [&](uint32_t, uint32_t) {
                 flushed_clean = refs == 0, flushed = true;
                 for (uint32_t i = 0; i < kEntries; ++i) flushed_clean = flushed_clean && t.raw(i) == free;
             },
             [&](uint32_t tag, uint32_t n) { dropped_early = dropped_early || !flushed, refs += tag == 7 || tag == 8 ? n : 0; });
    bool scratch_only = true;
    for (uint32_t i = 0; i < kEntries; ++i) scratch_only = scratch_only && t.raw(i) == free && !t.tag(i);
    check(left_named && flushed_clean && !dropped_early, "sealed: entries at scratch and flushed before any reference goes");
    check(scratch_only && refs == 14, "sealed: after revoke no entry outside scratch, all shm refs released");
    check(dir[0] == sw.pde(leaf_pa[0]) && dir[1] == sw.pde(leaf_pa[1]) && dir[2] == sw.pde(0x200000), "sealed: directory kept");
}

// Revoked tables of a chipset that keeps translating: closed to every pid, binds by nobody, until another enable
void aperture() {
    const Aperture on{0xe0000000u, 64u << 20, 42}, sealed{0xe0000000u, 64u << 20, 0}, blind{0, 0, 42};
    check(!on.closed_to(42, 0xe0001000u, 4096) && on.closed_to(7, 0xe0001000u, 4096) && !on.closed_to(7, 0xd0000000u, 4096),
          "aperture: open to its owner only");
    check(on.closed_to(7, 0xdffff000u, 0x2000) && !on.closed_to(7, 0xe4000000u, 4096), "aperture: edges");
    check(sealed.closed_to(42, 0xe0001000u, 4096) && sealed.closed_to(7, 0xe3fff000u, 4096) && sealed.closed_to(0, 0xe0000000u, 1),
          "aperture: sealed tables closed to every pid");
    check(on.binds(42) && !on.binds(7) && !sealed.binds(42) && !sealed.binds(0), "aperture: binds by the owner only, none sealed");
    check(!blind.closed_to(7, 0, ~0ull) && blind.binds(42), "aperture: no CPU view, nothing to close");
    uint32_t n = 0;
    const Family* const* f = families(&n);
    bool keeps = false;
    for (uint32_t i = 0; i < n; ++i)
        for (uint32_t j = 0; j < f[i]->n; ++j) keeps = keeps || f[i]->rows[j].ops->keeps_translation;
    check(keeps == (n > 1), "aperture: chipsets that keep translating are built");
    check(find(kVia, 0x0598)->ops->keeps_translation && find(kServerWorks, 0x0008)->ops->keeps_translation &&
              !find(kIntel, 0x7190)->ops->keeps_translation && !find(kSis, 0x0735)->ops->keeps_translation,
          "aperture: VIA and ServerWorks keep translating");
    check(find(kServerWorks, 0x0008)->flags & kPeerRoot && !(find(kVia, 0x0598)->flags & kPeerRoot), "kPeerRoot on ServerWorks only");
    check(agp3_sizes().n == 11 && agp3_sizes().find(0xf3f) == 10 && agp3_sizes().find(0xf3d) < 0, "AGP 3.0 sizes");
    Model m;
    g = &m;
    const Bdf d{0, 1, 0};
    m.at(d, 0x04) = 0x00100000u, m.at(d, 0x34) = 0x50u, m.at(d, 0x50) = 0x00006001u, m.at(d, 0x60) = 0x00300002u;
    check(find_cap(kHw, d, kCapIdAgp) == 0x60 && find_cap(kHw, d, 5) == 0, "find_cap walks the list");
    m.at(d, 0x04) = 0;
    check(find_cap(kHw, d, kCapIdAgp) == 0, "find_cap: no list");
}

// x86: CLFLUSH line from CPUID; without it WBINVD, also on the other CPUs
void cache() {
    check(hal::x86::clflush_line_of(0x00000800u, 1u << 19) == 64u, "clflush 64 byte lines");
    check(hal::x86::clflush_line_of(0x00001000u, 1u << 19) == 128u, "clflush 128 byte lines");
    check(hal::x86::clflush_line_of(0, 1u << 19) == 64u, "clflush without a size");
    check(hal::x86::clflush_line_of(0x00000800u, 0) == 0u, "no clflush (K6-III, Pentium II/III)");
    check(hal::x86::cache_wb_cpu_for(0) == hal::x86::wb_cpu && !hal::x86::cache_wb_cpu_for(64), "line 0 selects WBINVD on every CPU");
}

} // namespace

int main() {
    entries();
    rmw();
    negotiation();
    table();
    nforce_iorr();
    sealed_tables();
    k8();
    uninorth();
    aperture();
    cache();
    std::printf("%s: %d checks, %d failed\n", g_failed ? "FAIL" : "PASS", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
