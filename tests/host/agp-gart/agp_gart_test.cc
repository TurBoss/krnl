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
extern const Family kIntel, kAli, kAmdK7;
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

constexpr Hw kHw{m_read, m_write, m_write16, m_write8, m_present, m_mmio_read, m_mmio_write, m_map, m_unmap, m_delay,
                 m_cpu_count, m_msr, m_alloc, m_release, nullptr};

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

std::vector<Case> cases() {
    std::vector<Case> v;
    // 440BX: word ERRSTS 0x91 (W1C), the 0x92 write clears its high byte only
    v.push_back({
        "intel 440BX", find(kIntel, 0x7190),
        [](Model& m) {
            m.at(kHost, 0x00) = 0x71908086u, m.at(kHost, 0x50) = 0xffff0403u, m.at(kHost, 0x90) = 0x00052011u;
            m.w1c[key(kHost)][0x90 / 4] = 0x00ffff00u;
            m.at(kHost, 0xb4) = 0x38u;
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
    return v;
}

// Every entry of every family has a case of its ops and parameters, and each case fails with all the others
void entries() {
    const Family* fams[] = {&kIntel, &kAli, &kAmdK7};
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
    aperture();
    cache();
    std::printf("%s: %d checks, %d failed\n", g_failed ? "FAIL" : "PASS", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
