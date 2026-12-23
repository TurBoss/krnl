// Host tests of the V3D page table, identification and power sequences
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "drivers/bcm-v3d/ident.h"
#include "drivers/bcm-v3d/mmu.h"
#include "drivers/bcm-v3d/power.h"
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <string>
#include <vector>

using namespace fb::v3d;

static int g_fail = 0;
#define CHECK(c)                                                                 \
    do {                                                                         \
        if (!(c)) ++g_fail, std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); \
    } while (0)

static void test_pte_sizes() {
    std::vector<uint32_t> mem(table_entries(64u << 20));
    PageTable t;
    t.attach(mem.data(), static_cast<uint32_t>(mem.size()));
    CHECK(t.va_bytes() == (65u << 20));
    // 1 MiB aligned on both sides: super pages, then 64 KiB, then 4 KiB at the tail
    const uint64_t bus = 0x3c000000u;
    CHECK(t.map_linear(1u << 20, bus, (2u << 20) + (64u << 10) + 4096u, true));
    CHECK((t.entry(1u << 20) & (pte::kSuper | pte::kValid | pte::kWritable)) == (pte::kSuper | pte::kValid | pte::kWritable));
    CHECK(t.entry((3u << 20) - 4096u) & pte::kSuper);
    CHECK(t.entry(3u << 20) & pte::kBig);
    CHECK(!(t.entry((3u << 20) + (64u << 10)) & (pte::kBig | pte::kSuper)));
    CHECK(!(t.entry((3u << 20) + (68u << 10)) & pte::kValid));
    uint64_t pa = 0;
    bool w = false;
    CHECK(t.translate((1u << 20) + 0x12345u, pa, w) && pa == bus + 0x12345u && w);
    // Every entry holds its own frame
    for (uint64_t va = 1u << 20; va < (3u << 20) + (68u << 10); va += 4096u)
        CHECK(t.translate(va, pa, w) && pa == bus + va - (1u << 20));
    // Misaligned bus: small pages only
    CHECK(t.map_linear(8u << 20, bus + 4096u, 1u << 20, false));
    CHECK(!(t.entry(8u << 20) & (pte::kBig | pte::kSuper)) && !(t.entry(8u << 20) & pte::kWritable));
    // Cutting a super page leaves its rest mapped as small pages
    t.unmap((1u << 20) + (256u << 10), 4096u);
    CHECK(!(t.entry((1u << 20) + (256u << 10)) & pte::kValid));
    CHECK((t.entry(1u << 20) & (pte::kValid | pte::kSuper)) == pte::kValid);
    CHECK(t.translate((1u << 20) + (512u << 10), pa, w) && pa == bus + (512u << 10));
    CHECK(t.entry((2u << 20)) & pte::kSuper); // the next super page stays whole
    // Out of range and unaligned requests fail without writing
    CHECK(!t.map_linear(64u << 20, bus, 2u << 20, true));
    CHECK(!t.map_linear(4097u, bus, 4096u, true));
    CHECK(!t.map_linear(0, pte::kMaxBus - 4096u, 8192u, true));
}

// Scattered pages of a shared buffer: large pages only where frames run on
static void test_scatter() {
    std::mt19937 rng(7);
    std::vector<uint32_t> mem(table_entries(256u << 20));
    PageTable t;
    t.attach(mem.data(), static_cast<uint32_t>(mem.size()));
    for (int round = 0; round < 50; ++round) {
        const uint32_t page = (rng() & 1) ? 4096u : 16384u;
        const uint32_t count = 1 + rng() % 600;
        std::vector<uint64_t> bus(count);
        uint64_t at = uint64_t{rng() % 4096} << 20;
        for (auto& b : bus) {
            b = at;
            at += rng() % 4 ? page : page * (1 + rng() % 8);
        }
        const uint64_t va = uint64_t{rng() % 64} << 20;
        const uint64_t bytes = uint64_t{count} * page;
        if (va + bytes > t.va_bytes()) continue;
        CHECK(t.map(va, bus.data(), count, page, true));
        for (uint64_t off = 0; off < bytes; off += 4096u) {
            uint64_t pa = 0;
            bool w = false;
            const uint64_t want = bus[off / page] + off % page;
            CHECK(t.translate(va + off, pa, w) && pa == want);
            const uint32_t e = t.entry(va + off);
            const uint64_t group = e & pte::kSuper ? pte::kSuperPage : e & pte::kBig ? pte::kBigPage : 0;
            if (group) {
                const uint64_t base = (va + off) / group * group;
                uint64_t pa0 = 0;
                CHECK(t.translate(base, pa0, w) && pa0 % group == 0 && pa == pa0 + (va + off - base));
                CHECK(base >= va && base + group <= va + bytes);
            }
        }
        t.unmap(va, bytes);
        for (uint64_t off = 0; off < bytes; off += 4096u) CHECK(!(t.entry(va + off) & pte::kValid));
    }
    for (uint32_t e : mem) CHECK(e == 0);
}

static void test_sizing() {
    CHECK(table_entries(512u << 20) == (513u << 20) / 4096u);
    CHECK(addr_cap_mpage(512u << 20) == 511u);
    CHECK(addr_cap_mpage(1u << 20) == 0u);
    CHECK(table_entries(1) == 512u);
    // The largest table that one contiguous allocation of 256 pages holds
    CHECK(uint64_t{table_entries((1u << 30) - (1u << 20))} * 4u == 1u << 20);
}

static void test_ident() {
    Ident id;
    // V3D 4.2 as Linux and Mesa decode it: hub TVER 4 REV 2, one core; core VER 4, REV 2, 2 slices x 4 QPUs
    id.hub[1] = 4u | (2u << 4) | (1u << 8) | bit(17);
    id.hub[2] = bit(8);
    id.hub[3] = 0x0104u << 4;
    id.core[0] = 4u << 24;
    id.core[1] = 2u | (2u << 4) | (4u << 8) | (2u << 12) | (4u << 28);
    id.mmu_debug = (6u << 8) | (2u << 4);
    CHECK(decode_ident(id));
    CHECK(id.ver == 42 && id.core_ver == 42 && id.cores == 1 && id.qpus == 8 && id.tmus == 2 && id.tfu && id.mmu);
    CHECK(id.vpm_bytes == 32768u && id.pa_width == 36 && id.va_width == 32);
    Ident none;
    CHECK(!decode_ident(none) && none.ver == 0);
    Ident ones;
    for (auto& r : ones.hub) r = ~0u;
    CHECK(!decode_ident(ones));
    CHECK(soc_of("brcm,2711-v3d")->ver == 42 && soc_of("brcm,2712-v3d")->ver == 71 && !soc_of("brcm,2711"));
}

// Records the accesses of the power sequences; the bridge acknowledges a stop request at once
struct FakeIo {
    std::map<uint32_t, uint32_t> pm, asb, sms;
    std::vector<std::string> log;
    uint64_t t = 0;
    bool ack = true, clock_ok = true;
    uint32_t pm_rd(uint32_t r) { return pm[r]; }
    void pm_wr(uint32_t r, uint32_t v) {
        CHECK((v & 0xff000000u) == pm::kPassword);
        pm[r] = v & 0x00ffffffu;
        log.push_back("pm" + std::to_string(r) + "=" + std::to_string(pm[r]));
    }
    uint32_t asb_rd(uint32_t r) { return asb[r]; }
    void asb_wr(uint32_t r, uint32_t v) {
        CHECK((v & 0xff000000u) == pm::kPassword);
        v &= 0x00ffffffu;
        const bool stop = v & pm::kAsbReqStop;
        asb[r] = ack ? (stop ? v | pm::kAsbAck : v & ~pm::kAsbAck) : v;
        log.push_back(std::string(r == pm::kAsbV3dMaster ? "m" : "s") + (stop ? "stop" : "go"));
    }
    uint32_t sms_rd(uint32_t r) { return sms[r]; }
    void sms_wr(uint32_t r, uint32_t v) {
        sms[r] = v == sms::kPowerOff ? sms::kPowerOffState : sms::kIdle;
        log.push_back("sms" + std::to_string(r));
    }
    bool clock(bool on) {
        log.push_back(on ? "clk1" : "clk0");
        return clock_ok;
    }
    uint64_t now_us() { return t += 7; }
    void delay_us(uint32_t us) { t += us, log.push_back("delay"); }
};

static std::string joined(const std::vector<std::string>& v) {
    std::string s;
    for (const auto& e : v) s += (s.empty() ? "" : ",") + e;
    return s;
}

static void test_power() {
    const Soc& s42 = *soc_of("brcm,2711-v3d");
    FakeIo io;
    io.asb[pm::kAsbV3dMaster] = pm::kAsbReqStop | pm::kAsbAck;
    io.asb[pm::kAsbV3dSlave] = pm::kAsbReqStop | pm::kAsbAck;
    CHECK(power_on(io, s42));
    // Linux bcm2835_asb_power_on: clock pulse, reset released, clock, master then slave bridge
    CHECK(joined(io.log) == "clk1,delay,clk0,pm268=64,clk1,mgo,sgo");
    io.log.clear();
    CHECK(power_off(io, s42));
    CHECK(joined(io.log) == "sstop,mstop,clk0,pm268=0");
    // A bridge that never acknowledges ends the sequence with an error in bounded time
    FakeIo stuck;
    stuck.ack = false;
    stuck.asb[pm::kAsbV3dMaster] = pm::kAsbReqStop | pm::kAsbAck;
    CHECK(!power_on(stuck, s42));
    CHECK(stuck.t < 1000);
    // No firmware clock: nothing else is touched
    FakeIo noclk;
    noclk.clock_ok = false;
    CHECK(!power_on(noclk, s42) && joined(noclk.log) == "clk1");
    // 7.1: no bridge, the sequencer leaves its power off state
    const Soc& s71 = *soc_of("brcm,2712-v3d");
    FakeIo io71;
    CHECK(power_on(io71, s71));
    CHECK(joined(io71.log) == "clk1,delay,clk0,pm772=64,clk1,sms1024");
    io71.log.clear();
    CHECK(power_off(io71, s71) && joined(io71.log) == "sms1024,clk0,pm772=0");
    CHECK(sms_reset(io71));
    // Other bits of the power manager register survive
    FakeIo keep;
    keep.pm[s42.pm_grafx] = 0x1234u & ~pm::kV3dResetN;
    keep.ack = true;
    CHECK(power_on(keep, s42) && keep.pm[s42.pm_grafx] == ((0x1234u & ~pm::kV3dResetN) | pm::kV3dResetN));
}

int main() {
    test_pte_sizes();
    test_scatter();
    test_sizing();
    test_ident();
    test_power();
    if (g_fail) return std::fprintf(stderr, "bcm-v3d device: %d failures\n", g_fail), 1;
    std::printf("bcm-v3d device: all tests passed\n");
    return 0;
}
