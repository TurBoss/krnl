// Idle states that the firmware describes for the processors
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#include "power/cpu/idle.h"
#include "abi/cpuidle.h"
#include "acpi/core/device.h"

namespace power {

namespace {

using acpi::Reader;
using Item = acpi::Reader::Item;
using Spec = abi::IdleStateSpec;

// Processor capabilities of _PDC and _OSC.
enum : uint32_t {
    kHaltInC1 = 1u << 1, kSmpC1 = 1u << 3, kSmpC2C3 = 1u << 4, kSmpCoordinated = 1u << 6, kNativeC1 = 1u << 8, kNativeC2C3 = 1u << 9,
};
constexpr uint32_t kCaps = kHaltInC1 | kSmpC1 | kSmpC2C3 | kSmpCoordinated | kNativeC1 | kNativeC2C3;
constexpr char kProcessorUuid[] = "4077A616-290C-47BE-9EBD-D87058713953";

void announce(acpi::Client& a, const char* cpu) {
    uint32_t pdc[3] = {1, 1, kCaps};
    acpi::Writer w;
    w.data(abi::kAcpiBuffer, pdc, sizeof(pdc));
    if (a.eval(cpu, "_PDC", &w) != abi::kErrNoEnt) return;
    uint8_t id[16];
    uint32_t words[2] = {0, kCaps};
    acpi::Writer o;
    (void)acpi::uuid(kProcessorUuid, id);
    o.data(abi::kAcpiBuffer, id, sizeof(id)).num(1).num(2).data(abi::kAcpiBuffer, words, sizeof(words));
    (void)a.eval(cpu, "_OSC", &o);
}

// How the state is entered; false for HLT and what this kernel has no way for.
bool entry(const Item& reg, Spec& s) {
    bool ok = false;
    if (reg.type != abi::kAcpiBuffer) return false;
    (void)acpi::each_resource(reg.data, reg.len, [&](const acpi::Resource& r) {
        if (r.kind != acpi::Resource::Kind::kRegister) return;
        s.arg = static_cast<uint32_t>(r.base);
        if (r.space == acpi::kSystemIo) s.method = Spec::kIoPort, ok = r.base != 0;
#if defined(__aarch64__)
        else if (r.space == acpi::kFixedHardware) s.method = Spec::kPsci, ok = true;
#else
        else if (r.space == acpi::kFixedHardware) s.method = Spec::kMwait, ok = r.offset == 2; // class 1 is HLT
#endif
    });
    return ok;
}

void add(abi::IoRing& ring, int32_t fd, const Spec& s, IdleCount& n) {
    ++n.found;
    n.used += usr::ring_call(ring, usr::make_sqe(abi::OpCode::kWrite, static_cast<uint32_t>(fd), reinterpret_cast<uintptr_t>(&s), sizeof(s), 0, 6)) == sizeof(s);
}

uint32_t micro(uint64_t v) { return v < 1'000'000 ? static_cast<uint32_t>(v) : 1'000'000; }

// Package(count, Package(register, type, latency, power)...)
IdleCount from_cst(abi::IoRing& ring, acpi::Client& a, const char* cpu, int32_t fd) {
    if (a.eval(cpu, "_CST") != 0) return {};
    Reader r = a.reply();
    Item all, state, reg;
    uint64_t count = 0, type = 0, latency = 0, power = 0;
    IdleCount added;
    if (!r.next(all) || all.type != abi::kAcpiPackage || !r.next_int(count)) return added;
    for (uint32_t i = 1; i < all.len && r.next(state) && state.type == abi::kAcpiPackage && state.len >= 4; ++i) {
        if (!r.next(reg) || !r.skip(reg) || !r.next_int(type) || !r.next_int(latency) || !r.next_int(power)) break;
        Item rest;
        for (uint32_t k = 4; k < state.len; ++k) if (!r.next(rest) || !r.skip(rest)) return added;
        Spec s{{'C', static_cast<char>('0' + type % 10)}, micro(latency), micro(latency * 2), 0, 0, true};
        if (type >= 2 && entry(reg, s)) add(ring, fd, s, added);
    }
    return added;
}

// Package(revision, level, count, Package(residency, latency, flags, lost context, counter frequency, parent, entry, ..)...)
IdleCount from_lpi(abi::IoRing& ring, acpi::Client& a, const char* cpu, int32_t fd) {
    if (a.eval(cpu, "_LPI") != 0) return {};
    Reader r = a.reply();
    Item all, state, reg;
    uint64_t revision = 0, level = 0, count = 0;
    IdleCount added;
    if (!r.next(all) || all.type != abi::kAcpiPackage || !r.next_int(revision) || !r.next_int(level) || !r.next_int(count)) return added;
    for (uint32_t i = 3; i < all.len && r.next(state) && state.type == abi::kAcpiPackage && state.len >= 7; ++i) {
        uint64_t v[6]{};
        for (uint64_t& x : v) if (!r.next_int(x)) return added;
        Item rest;
        if (!r.next(reg) || !r.skip(reg)) break;
        for (uint32_t k = 7; k < state.len; ++k) if (!r.next(rest) || !r.skip(rest)) return added;
        Spec s{{'L', 'P', 'I', static_cast<char>('0' + (i - 2) % 10)}, micro(v[1]), micro(v[0]), 0, 0, v[3] != 0};
        if ((v[2] & 1) && entry(reg, s)) add(ring, fd, s, added);
    }
    return added;
}

} // namespace

IdleCount add_firmware_idle_states(abi::IoRing& ring, acpi::Client& acpi) {
    usr::Vec<char> all;
    const int32_t fd = usr::p9_open(ring, "/proc/cpuidle", abi::kOpenWrite);
    IdleCount added;
    if (fd < 0 || !acpi.list(all)) return added;
    for (const char* line = all.data(); *line;) {
        const char* end = line;
        while (*end && *end != '\n') ++end;
        const char* tab = line;
        while (tab < end && *tab != '\t') ++tab;
        usr::Vec<char> cpu;
        const bool processor = (tab < end && tab[1] == 'p') || acpi::Client::matches(line, end, "ACPI0007");
        if (processor && acpi::Client::path_of(line, end, cpu)) {
            announce(acpi, cpu.data());
            // The kernel uses one set of states for all CPUs.
            if (!added.found) added = from_cst(ring, acpi, cpu.data(), fd);
            if (!added.found) added = from_lpi(ring, acpi, cpu.data(), fd);
        }
        line = *end ? end + 1 : end;
    }
    (void)usr::ring_call(ring, usr::make_sqe(abi::OpCode::kClose, static_cast<uint32_t>(fd), 0, 0, 0, 7));
    return added;
}

} // namespace power
