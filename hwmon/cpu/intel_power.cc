// Energy and idle state counters of Intel CPUs: which ones a model has and how they are read
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "cpu/intel_power.h"

namespace hwmon::intel_power {

namespace {

constexpr Counter kStatesC7[] = {{"c2", 0x60D}, {"c3", 0x3F8}, {"c6", 0x3F9}, {"c7", 0x3FA}, {}};
constexpr Counter kStatesC10[] = {{"c2", 0x60D}, {"c3", 0x3F8}, {"c6", 0x3F9}, {"c7", 0x3FA},
                                  {"c8", 0x630}, {"c9", 0x631}, {"c10", 0x632}, {}};
constexpr Counter kCoreStates[] = {{"c3", 0x3FC}, {"c6", 0x3FD}, {"c7", 0x3FE}, {}};
constexpr Counter kEnergy[] = {{"package", 0x611}, {"cores", 0x639}, {"graphics", 0x641}, {}};
constexpr Counter kEnergyDram[] = {{"package", 0x611}, {"cores", 0x639}, {"graphics", 0x641}, {"dram", 0x619}, {}};

constexpr const char* kLimitsSnb[16] = {"c0", "c2", "c6n", "c6r", "c7", "c7s", nullptr, "unlimited"};
constexpr const char* kLimitsHsw[16] = {"c0", "c2", "c3", "c6", "c7", "c7s", "c8", "c9", "unlimited"};

constexpr PowerModel kModels[] = {
    {0x62A, kStatesC7, kCoreStates, kEnergy, kLimitsSnb},      // Sandy Bridge
    {0x63A, kStatesC7, kCoreStates, kEnergy, kLimitsSnb},      // Ivy Bridge
    {0x63C, kStatesC7, kCoreStates, kEnergyDram, kLimitsHsw},  // Haswell
    {0x645, kStatesC10, kCoreStates, kEnergyDram, kLimitsHsw}, // Haswell ULT
    {0x646, kStatesC7, kCoreStates, kEnergyDram, kLimitsHsw},  // Haswell with Iris Pro
};

struct Out {
    Sink sink;
    void* ctx;

    Out& s(const char* t) {
        size_t n = 0;
        while (t[n]) ++n;
        sink(ctx, t, n);
        return *this;
    }
    Out& u(uint64_t v) {
        char b[20];
        size_t at = sizeof(b);
        do b[--at] = static_cast<char>('0' + v % 10u); while (v /= 10u);
        sink(ctx, b + at, sizeof(b) - at);
        return *this;
    }
    // " demote=c1,c3"
    void names(const char* key, bool c1, bool c3) {
        if (c1 || c3) s(key).s(c1 ? "c1" : "").s(c1 && c3 ? "," : "").s(c3 ? "c3" : "");
    }
};

} // namespace

const PowerModel* find_model(const cpu::CpuModel& m) {
    if (m.vendor != cpu::Vendor::kIntel) return nullptr;
    for (const PowerModel& p : kModels)
        if (p.vfm == m.vfm()) return &p;
    return nullptr;
}

static void format_counters(const Counter* c, const char* prefix, uint64_t mask, ReadMsr read, void* ctx, uint32_t cpu, Out& o) {
    uint64_t v = 0;
    for (; c->name; ++c)
        if (read(ctx, cpu, c->msr, &v) == 0) o.s(" ").s(prefix).s(c->name).s("=").u(v & mask);
}

void format_package(const PowerModel& m, ReadMsr read, void* ctx, uint32_t package, uint32_t cpu, Sink sink, void* out) {
    Out o{sink, out};
    uint64_t v = 0;
    o.s("package=").u(package).s(" cpu=").u(cpu);
    if (read(ctx, cpu, kMsrTsc, &v) == 0) o.s(" tsc=").u(v);
    format_counters(m.states, "", ~uint64_t{0}, read, ctx, cpu, o);
    uint64_t unit = 0;
    if (read(ctx, cpu, kMsrPowerUnit, &unit) == 0 && unit != 0) {
        o.s(" shift=").u((unit >> 8) & 0x1Fu);
        format_counters(m.energy, "e_", 0xFFFFFFFFu, read, ctx, cpu, o);
        if (read(ctx, cpu, kMsrPkgPowerInfo, &v) == 0 && (v & 0x7FFFu) != 0) o.s(" tdp_mw=").u((v & 0x7FFFu) * 1000u >> (unit & 0xFu));
    }
    if (read(ctx, cpu, kMsrPkgCstConfig, &v) == 0) {
        const char* limit = m.limits[v & 0xFu];
        o.s(" limit=").s(limit ? limit : "reserved").s(" locked=").u((v >> 15) & 1u);
        o.names(" demote=", (v >> 26) & 1u, (v >> 25) & 1u);
        o.names(" undemote=", (v >> 28) & 1u, (v >> 27) & 1u);
    }
}

void format_core(const PowerModel& m, ReadMsr read, void* ctx, uint32_t core, uint32_t cpu, Sink sink, void* out) {
    Out o{sink, out};
    uint64_t v = 0;
    o.s("core=").u(core).s(" cpu=").u(cpu);
    if (read(ctx, cpu, kMsrTsc, &v) == 0) o.s(" tsc=").u(v);
    format_counters(m.core_states, "", ~uint64_t{0}, read, ctx, cpu, o);
}

} // namespace hwmon::intel_power
